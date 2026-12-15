#include <doctest/doctest.h>

#include "VFX/ParticleFixtures.h"
#include "VFX/ParticleRenderFixtures.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleWorld.h"

#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	// The std430 layout of Include/ParticleLayouts.slang's structs as slangc lays out structured buffer elements (no scalar
	// layout: CMake/StrataShaders.cmake): scalars 4 bytes, float2 8 aligned to 8, float3 12 and float4 16 aligned to 16, a
	// struct aligned to its largest member and padded to it, array elements at their element's padded size.
	struct SlangMember
	{
		std::string Name;
		uint32_t Offset = 0;
	};

	struct SlangStruct
	{
		std::vector<SlangMember> Members;
		uint32_t Size = 0;
		uint32_t Alignment = 4;
	};

	std::map<std::string, SlangStruct> ParseParticleLayouts(const std::string& source)
	{
		std::map<std::string, uint32_t> defines;
		const std::regex define(R"(#define\s+(ST_\w+)\s+(\d+)u)");
		for (auto match = std::sregex_iterator(source.begin(), source.end(), define); match != std::sregex_iterator(); ++match)
			defines[(*match)[1].str()] = static_cast<uint32_t>(std::stoul((*match)[2].str()));

		std::map<std::string, SlangStruct> structs;
		const std::regex structBlock(R"(struct\s+(\w+)\s*\{([^}]*)\};)");
		const std::regex member(R"(^\s*(\w+)\s+(\w+)\s*(?:\[\s*(\w+)\s*\])?\s*;)");
		for (auto block = std::sregex_iterator(source.begin(), source.end(), structBlock); block != std::sregex_iterator(); ++block)
		{
			SlangStruct layout;
			std::istringstream lines((*block)[2].str());
			std::string line;
			uint32_t offset = 0;
			while (std::getline(lines, line))
			{
				std::smatch parts;
				if (!std::regex_search(line, parts, member))
					continue;
				const std::string type = parts[1].str();
				uint32_t size = 4;
				uint32_t alignment = 4;
				if (type == "float2" || type == "uint2" || type == "int2")
					size = alignment = 8;
				else if (type == "float3" || type == "uint3" || type == "int3")
				{
					size = 12;
					alignment = 16;
				}
				else if (type == "float4" || type == "uint4" || type == "int4")
					size = alignment = 16;
				else if (type != "float" && type != "uint" && type != "int")
				{
					const auto nested = structs.find(type);
					REQUIRE_MESSAGE(nested != structs.end(), "unknown member type ", type);
					size = nested->second.Size;
					alignment = nested->second.Alignment;
				}
				uint32_t count = 1;
				if (parts[3].matched)
				{
					const std::string length = parts[3].str();
					const auto value = defines.find(length);
					count = value != defines.end() ? value->second : static_cast<uint32_t>(std::stoul(length));
					size = (size + alignment - 1) / alignment * alignment;
				}
				offset = (offset + alignment - 1) / alignment * alignment;
				layout.Members.push_back({ parts[2].str(), offset });
				offset += size * count;
				layout.Alignment = std::max(layout.Alignment, alignment);
			}
			layout.Size = (offset + layout.Alignment - 1) / layout.Alignment * layout.Alignment;
			structs[(*block)[1].str()] = layout;
		}
		return structs;
	}

	struct CppMember
	{
		const char* Name;
		size_t Offset;
	};

#define ST_TEST_MEMBER(Type, Member) CppMember { #Member, offsetof(ParticleGPU::Type, Member) }

	// The members other than padding (named Padding... on both sides, split differently), in order; the sizes cover padding.
	void CheckMembers(const SlangStruct& slang, const std::vector<CppMember>& cpp)
	{
		std::vector<SlangMember> members;
		for (const SlangMember& member : slang.Members)
		{
			if (member.Name.rfind("Padding", 0) != 0)
				members.push_back(member);
		}
		REQUIRE(members.size() == cpp.size());
		for (size_t index = 0; index < cpp.size(); index++)
		{
			CAPTURE(cpp[index].Name);
			CHECK(members[index].Name == cpp[index].Name);
			CHECK(members[index].Offset == cpp[index].Offset);
		}
	}

	// The constants a Slang file mirrors from ParticleGPU, by name: `#define ST_... <value>` (ParticleLayouts.slang) or
	// `static const uint c_... = <value>;` (ParticleData.slang), values written Nu, 0xNu or (1u << N).
	std::map<std::string, uint32_t> ParseSlangConstants(const std::string& source, bool defines)
	{
		std::map<std::string, uint32_t> constants;
		const std::regex pattern(defines ? R"(#define\s+(ST_PARTICLE_\w+)\s+([^\n/]+))" : R"(static\s+const\s+uint\s+(c_\w+)\s*=\s*([^;]+);)");
		const std::regex number(R"(^\s*\(?\s*(0x[0-9A-Fa-f]+|\d+)u?\s*(?:<<\s*(\d+)u?\s*)?\)?\s*$)");
		for (auto match = std::sregex_iterator(source.begin(), source.end(), pattern); match != std::sregex_iterator(); ++match)
		{
			const std::string name = (*match)[1].str();
			const std::string expression = (*match)[2].str();
			std::smatch parts;
			if (!std::regex_match(expression, parts, number))
				continue; // Not an integer constant (ST_PARTICLE_MIN_PIXELS and the like live elsewhere)
			uint32_t value = static_cast<uint32_t>(std::stoul(parts[1].str(), nullptr, 0));
			if (parts[2].matched)
				value <<= std::stoul(parts[2].str());
			constants[name] = value;
		}
		return constants;
	}

	template<typename T>
	constexpr uint32_t Value(T value)
	{
		return static_cast<uint32_t>(value);
	}

	// Every integer constant of `file` has an expected value, and each value is ParticleGPU's.
	void CheckMirroredConstants(const char* file, bool defines, const std::map<std::string, uint32_t>& expected)
	{
		CAPTURE(file);
		const std::optional<std::string> source = FileSystem::ReadText(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Strata" / "shaders" / "Include" / file);
		REQUIRE(source);
		const std::map<std::string, uint32_t> constants = ParseSlangConstants(*source, defines);
		CHECK(constants.size() >= expected.size());
		for (const auto& [name, value] : constants)
		{
			CAPTURE(name);
			const auto found = expected.find(name);
			// A new mirrored constant gets its C++ value in this test's table.
			REQUIRE(found != expected.end());
			CHECK(value == found->second);
		}
		for (const auto& entry : expected)
		{
			CAPTURE(entry.first);
			CHECK(constants.count(entry.first) == 1);
		}
	}

}

TEST_SUITE("VFX.Contract")
{
	TEST_CASE("Both Slang mirrors of the particle constants hold ParticleGPU's values: modules, modes, flags and random streams")
	{
		using namespace ParticleGPU;
		// The renderer's mirror (Include/ParticleLayouts.slang, which the draw's modules over life read).
		CheckMirroredConstants("ParticleLayouts.slang", true, {
			{ "ST_PARTICLE_CURVE_SAMPLES", c_CurveSamples },
			{ "ST_PARTICLE_MAX_PARAMETERS", c_MaxParameters },
			{ "ST_PARTICLE_MAX_SUB_EMITTERS", c_MaxSubEmitters },
			{ "ST_PARTICLE_MAX_COLLISION_PLANES", c_MaxCollisionPlanes },
			{ "ST_PARTICLE_NO_PARAMETER", c_NoParameter },
			{ "ST_PARTICLE_NO_ROW", c_NoRow },
			{ "ST_PARTICLE_VALUE_CONSTANT", Value(ValueMode::Constant) },
			{ "ST_PARTICLE_VALUE_RANGE", Value(ValueMode::Range) },
			{ "ST_PARTICLE_VALUE_CURVE", Value(ValueMode::Curve) },
			{ "ST_PARTICLE_VALUE_CURVE_RANGE", Value(ValueMode::CurveRange) },
			{ "ST_PARTICLE_COLOR_CONSTANT", Value(ColorMode::Constant) },
			{ "ST_PARTICLE_COLOR_GRADIENT", Value(ColorMode::Gradient) },
			{ "ST_PARTICLE_COLOR_RANDOM_FROM_GRADIENT", Value(ColorMode::RandomFromGradient) },
			{ "ST_PARTICLE_SPACE_WORLD", Value(SimulationSpace::World) },
			{ "ST_PARTICLE_SPACE_LOCAL", Value(SimulationSpace::Local) },
			{ "ST_PARTICLE_RENDER_BILLBOARD", Value(RenderMode::Billboard) },
			{ "ST_PARTICLE_RENDER_STRETCHED", Value(RenderMode::Stretched) },
			{ "ST_PARTICLE_RENDER_HORIZONTAL", Value(RenderMode::Horizontal) },
			{ "ST_PARTICLE_RENDER_VERTICAL", Value(RenderMode::Vertical) },
			{ "ST_PARTICLE_UNLIT", Value(LightingMode::Unlit) },
			{ "ST_PARTICLE_LIT", Value(LightingMode::Lit) },
			{ "ST_PARTICLE_MODULE_COLOR_OVER_LIFE", c_ModuleColorOverLife },
			{ "ST_PARTICLE_MODULE_SIZE_OVER_LIFE", c_ModuleSizeOverLife },
			{ "ST_PARTICLE_MODULE_FLIPBOOK", c_ModuleFlipbook },
			{ "ST_PARTICLE_SIZE_SEPARATE_AXES", c_SizeSeparateAxes },
			{ "ST_PARTICLE_FLIPBOOK_OVER_LIFE", Value(FlipbookMode::OverLife) },
			{ "ST_PARTICLE_FLIPBOOK_FRAMES_PER_SECOND", Value(FlipbookMode::FramesPerSecond) },
			{ "ST_PARTICLE_FLIPBOOK_BY_SPEED", Value(FlipbookMode::BySpeed) },
			{ "ST_PARTICLE_FLIPBOOK_BLEND", c_FlipbookBlend },
			{ "ST_PARTICLE_EMITTER_MASK", c_ParticleEmitterMask },
			{ "ST_PARTICLE_EMITTER_ACTIVE", c_EmitterActive },
			{ "ST_PARTICLE_STREAM_COLOR_OVER_LIFE", Value(RandomStream::ColorOverLife) },
			{ "ST_PARTICLE_STREAM_ALPHA_OVER_LIFE", Value(RandomStream::AlphaOverLife) },
			{ "ST_PARTICLE_STREAM_SIZE_OVER_LIFE", Value(RandomStream::SizeOverLife) },
			{ "ST_PARTICLE_STREAM_SIZE_Y_OVER_LIFE", Value(RandomStream::SizeYOverLife) },
			{ "ST_PARTICLE_STREAM_START_FRAME", Value(RandomStream::StartFrame) }
		});
		// The simulation's mirror (Include/ParticleData.slang).
		CheckMirroredConstants("ParticleData.slang", false, {
			{ "c_CurveSamples", c_CurveSamples },
			{ "c_MaxParameters", c_MaxParameters },
			{ "c_MaxSubEmitters", c_MaxSubEmitters },
			{ "c_MaxCollisionPlanes", c_MaxCollisionPlanes },
			{ "c_NoParameter", c_NoParameter },
			{ "c_NoRow", c_NoRow },
			{ "c_ModuleShape", c_ModuleShape },
			{ "c_ModuleVelocity", c_ModuleVelocity },
			{ "c_ModuleForces", c_ModuleForces },
			{ "c_ModuleNoise", c_ModuleNoise },
			{ "c_ModuleCollision", c_ModuleCollision },
			{ "c_ModuleColorOverLife", c_ModuleColorOverLife },
			{ "c_ModuleSizeOverLife", c_ModuleSizeOverLife },
			{ "c_ModuleRotationOverLife", c_ModuleRotationOverLife },
			{ "c_ModuleSubEmitters", c_ModuleSubEmitters },
			{ "c_SimulationLooping", c_SimulationLooping },
			{ "c_ShapeFromSurface", c_ShapeFromSurface },
			{ "c_ShapeConeFromBase", c_ShapeConeFromBase },
			{ "c_InitialSeparateAxes", c_InitialSeparateAxes },
			{ "c_VelocityLimit", c_VelocityLimit },
			{ "c_ForcesDragBySize", c_ForcesDragBySize },
			{ "c_CollisionPlanes", c_CollisionPlanes },
			{ "c_CollisionPrimitives", c_CollisionPrimitives },
			{ "c_CollisionKill", c_CollisionKill },
			{ "c_SizeSeparateAxes", c_SizeSeparateAxes },
			{ "c_InheritColor", c_InheritColor },
			{ "c_InheritSize", c_InheritSize },
			{ "c_InheritRotation", c_InheritRotation },
			{ "c_ParticleCollided", c_ParticleCollided },
			{ "c_ParticleDied", c_ParticleDied },
			{ "c_ParticleBorn", c_ParticleBorn },
			{ "c_ParticleSpawned", c_ParticleSpawned },
			{ "c_ParticleEmitterMask", c_ParticleEmitterMask },
			{ "c_ParticleFlagMask", c_ParticleFlagMask },
			{ "c_ParticleCycleShift", c_ParticleCycleShift },
			{ "c_ParticleCycleMax", c_ParticleCycleMax },
			{ "c_EmitterActive", c_EmitterActive },
			{ "c_InstanceClear", c_InstanceClear },
			{ "c_ValueConstant", Value(ValueMode::Constant) },
			{ "c_ValueRange", Value(ValueMode::Range) },
			{ "c_ValueCurve", Value(ValueMode::Curve) },
			{ "c_ValueCurveRange", Value(ValueMode::CurveRange) },
			{ "c_ColorGradient", Value(ColorMode::Gradient) },
			{ "c_ColorRandomFromGradient", Value(ColorMode::RandomFromGradient) },
			{ "c_SpaceLocal", Value(SimulationSpace::Local) },
			{ "c_ShapePoint", Value(ShapeType::Point) },
			{ "c_ShapeSphere", Value(ShapeType::Sphere) },
			{ "c_ShapeHemisphere", Value(ShapeType::Hemisphere) },
			{ "c_ShapeCone", Value(ShapeType::Cone) },
			{ "c_ShapeBox", Value(ShapeType::Box) },
			{ "c_ShapeCircle", Value(ShapeType::Circle) },
			{ "c_ShapeEdge", Value(ShapeType::Edge) },
			{ "c_NoiseHigh", Value(NoiseQuality::High) },
			{ "c_TriggerBirth", Value(SubEmitterTrigger::Birth) },
			{ "c_PrimitiveSphere", Value(CollisionPrimitiveKind::Sphere) },
			{ "c_PrimitiveCapsule", Value(CollisionPrimitiveKind::Capsule) },
			{ "c_PrimitiveBox", Value(CollisionPrimitiveKind::Box) },
			{ "c_StreamLifetime", Value(RandomStream::Lifetime) },
			{ "c_StreamSpeed", Value(RandomStream::Speed) },
			{ "c_StreamSize", Value(RandomStream::Size) },
			{ "c_StreamSizeY", Value(RandomStream::SizeY) },
			{ "c_StreamRotation", Value(RandomStream::Rotation) },
			{ "c_StreamAngularVelocity", Value(RandomStream::AngularVelocity) },
			{ "c_StreamMass", Value(RandomStream::Mass) },
			{ "c_StreamColor", Value(RandomStream::Color) },
			{ "c_StreamShapeA", Value(RandomStream::ShapeA) },
			{ "c_StreamShapeB", Value(RandomStream::ShapeB) },
			{ "c_StreamShapeC", Value(RandomStream::ShapeC) },
			{ "c_StreamShapeDirectionA", Value(RandomStream::ShapeDirectionA) },
			{ "c_StreamShapeDirectionB", Value(RandomStream::ShapeDirectionB) },
			{ "c_StreamVelocityX", Value(RandomStream::VelocityX) },
			{ "c_StreamVelocityY", Value(RandomStream::VelocityY) },
			{ "c_StreamVelocityZ", Value(RandomStream::VelocityZ) },
			{ "c_StreamOrbitalX", Value(RandomStream::OrbitalX) },
			{ "c_StreamOrbitalY", Value(RandomStream::OrbitalY) },
			{ "c_StreamOrbitalZ", Value(RandomStream::OrbitalZ) },
			{ "c_StreamRadial", Value(RandomStream::Radial) },
			{ "c_StreamSpeedLimit", Value(RandomStream::SpeedLimit) },
			{ "c_StreamGravityMultiplier", Value(RandomStream::GravityMultiplier) },
			{ "c_StreamDrag", Value(RandomStream::Drag) },
			{ "c_StreamNoiseStrength", Value(RandomStream::NoiseStrength) },
			{ "c_StreamBounce", Value(RandomStream::Bounce) },
			{ "c_StreamColorOverLife", Value(RandomStream::ColorOverLife) },
			{ "c_StreamAlphaOverLife", Value(RandomStream::AlphaOverLife) },
			{ "c_StreamSizeOverLife", Value(RandomStream::SizeOverLife) },
			{ "c_StreamSizeYOverLife", Value(RandomStream::SizeYOverLife) },
			{ "c_StreamRotationOverLife", Value(RandomStream::RotationOverLife) },
			{ "c_StreamSubEmitter", Value(RandomStream::SubEmitter) }
		});
	}

	TEST_CASE("The particle buffers' Slang layouts match the frozen C++ layouts")
	{
		const std::optional<std::string> source = FileSystem::ReadText(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Strata" / "shaders" / "Include" / "ParticleLayouts.slang");
		REQUIRE(source);
		const std::map<std::string, SlangStruct> structs = ParseParticleLayouts(*source);
		const std::map<std::string, size_t> sizes = {
			{ "ParticleValue", sizeof(ParticleGPU::GPUValue) },
			{ "ParticleColorValue", sizeof(ParticleGPU::GPUColorValue) },
			{ "ParticleSimulation", sizeof(ParticleGPU::GPUSimulation) },
			{ "ParticleShape", sizeof(ParticleGPU::GPUShape) },
			{ "ParticleInitial", sizeof(ParticleGPU::GPUInitial) },
			{ "ParticleVelocity", sizeof(ParticleGPU::GPUVelocity) },
			{ "ParticleForces", sizeof(ParticleGPU::GPUForces) },
			{ "ParticleNoise", sizeof(ParticleGPU::GPUNoise) },
			{ "ParticleCollision", sizeof(ParticleGPU::GPUCollision) },
			{ "ParticleColorOverLife", sizeof(ParticleGPU::GPUColorOverLife) },
			{ "ParticleSizeOverLife", sizeof(ParticleGPU::GPUSizeOverLife) },
			{ "ParticleRotationOverLife", sizeof(ParticleGPU::GPURotationOverLife) },
			{ "ParticleFlipbook", sizeof(ParticleGPU::GPUFlipbook) },
			{ "ParticleSubEmitter", sizeof(ParticleGPU::GPUSubEmitter) },
			{ "ParticleSubEmitters", sizeof(ParticleGPU::GPUSubEmitters) },
			{ "ParticleRendererParams", sizeof(ParticleGPU::GPURenderer) },
			{ "ParticleEmitterParams", sizeof(ParticleGPU::GPUEmitterParams) },
			{ "Particle", sizeof(ParticleGPU::GPUParticle) },
			{ "ParticleEmitter", sizeof(ParticleGPU::GPUEmitter) },
			{ "ParticleInstance", sizeof(ParticleGPU::GPUInstance) },
		};
		for (const auto& [name, size] : sizes)
		{
			CAPTURE(name);
			const auto layout = structs.find(name);
			REQUIRE(layout != structs.end());
			CHECK(layout->second.Size == size);
		}

		// What the renderer reads, member by member: a swap of two members of one size keeps the sizes.
		CheckMembers(structs.at("Particle"), { ST_TEST_MEMBER(GPUParticle, Position), ST_TEST_MEMBER(GPUParticle, Age),
			ST_TEST_MEMBER(GPUParticle, PreviousPosition), ST_TEST_MEMBER(GPUParticle, Lifetime), ST_TEST_MEMBER(GPUParticle, Velocity),
			ST_TEST_MEMBER(GPUParticle, SpawnIndex), ST_TEST_MEMBER(GPUParticle, Size), ST_TEST_MEMBER(GPUParticle, Rotation),
			ST_TEST_MEMBER(GPUParticle, ColorRG), ST_TEST_MEMBER(GPUParticle, ColorBA), ST_TEST_MEMBER(GPUParticle, Emitter),
			ST_TEST_MEMBER(GPUParticle, RibbonPrevious), ST_TEST_MEMBER(GPUParticle, RibbonPreviousSpawn),
			ST_TEST_MEMBER(GPUParticle, RibbonDistance) });
		CheckMembers(structs.at("ParticleEmitter"), { ST_TEST_MEMBER(GPUEmitter, FirstSlot), ST_TEST_MEMBER(GPUEmitter, Capacity),
			ST_TEST_MEMBER(GPUEmitter, Params), ST_TEST_MEMBER(GPUEmitter, Instance), ST_TEST_MEMBER(GPUEmitter, CurveBase),
			ST_TEST_MEMBER(GPUEmitter, GradientBase), ST_TEST_MEMBER(GPUEmitter, Seed), ST_TEST_MEMBER(GPUEmitter, Flags),
			ST_TEST_MEMBER(GPUEmitter, FirstChild) });
		CheckMembers(structs.at("ParticleInstance"), { ST_TEST_MEMBER(GPUInstance, Origin), ST_TEST_MEMBER(GPUInstance, Seed),
			ST_TEST_MEMBER(GPUInstance, Rotation), ST_TEST_MEMBER(GPUInstance, Scale), ST_TEST_MEMBER(GPUInstance, SizeScale),
			ST_TEST_MEMBER(GPUInstance, Tint), ST_TEST_MEMBER(GPUInstance, Brightness), ST_TEST_MEMBER(GPUInstance, Time),
			ST_TEST_MEMBER(GPUInstance, StepSeconds), ST_TEST_MEMBER(GPUInstance, Flags), ST_TEST_MEMBER(GPUInstance, OriginShift),
			ST_TEST_MEMBER(GPUInstance, ParameterBase), ST_TEST_MEMBER(GPUInstance, Velocity), ST_TEST_MEMBER(GPUInstance, Index) });
		CheckMembers(structs.at("ParticleRendererParams"), { ST_TEST_MEMBER(GPURenderer, Mode), ST_TEST_MEMBER(GPURenderer, Lighting),
			ST_TEST_MEMBER(GPURenderer, Flags), ST_TEST_MEMBER(GPURenderer, SortBias), ST_TEST_MEMBER(GPURenderer, Albedo),
			ST_TEST_MEMBER(GPURenderer, Blend), ST_TEST_MEMBER(GPURenderer, Emission), ST_TEST_MEMBER(GPURenderer, AmbientScale),
			ST_TEST_MEMBER(GPURenderer, SoftDistance), ST_TEST_MEMBER(GPURenderer, Curvature), ST_TEST_MEMBER(GPURenderer, CameraFade),
			ST_TEST_MEMBER(GPURenderer, ScreenSize), ST_TEST_MEMBER(GPURenderer, Pivot), ST_TEST_MEMBER(GPURenderer, StretchSeconds),
			ST_TEST_MEMBER(GPURenderer, EmissionHeadroom) });
		const SlangStruct& params = structs.at("ParticleEmitterParams");
		REQUIRE(!params.Members.empty());
		CHECK(params.Members.back().Name == "Renderer");
		CHECK(params.Members.back().Offset == offsetof(ParticleGPU::GPUEmitterParams, Renderer));
	}

	TEST_CASE("The simulation's Slang layouts (ParticleData.slang) match the frozen C++ layouts")
	{
		const std::optional<std::string> source = FileSystem::ReadText(FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Strata" / "shaders" / "Include" / "ParticleData.slang");
		REQUIRE(source);
		const std::map<std::string, SlangStruct> structs = ParseParticleLayouts(*source);
		const std::map<std::string, size_t> sizes = {
			{ "GPUValue", sizeof(ParticleGPU::GPUValue) },
			{ "GPUColorValue", sizeof(ParticleGPU::GPUColorValue) },
			{ "GPUSimulation", sizeof(ParticleGPU::GPUSimulation) },
			{ "GPUShape", sizeof(ParticleGPU::GPUShape) },
			{ "GPUInitial", sizeof(ParticleGPU::GPUInitial) },
			{ "GPUVelocity", sizeof(ParticleGPU::GPUVelocity) },
			{ "GPUForces", sizeof(ParticleGPU::GPUForces) },
			{ "GPUNoise", sizeof(ParticleGPU::GPUNoise) },
			{ "GPUCollision", sizeof(ParticleGPU::GPUCollision) },
			{ "GPUColorOverLife", sizeof(ParticleGPU::GPUColorOverLife) },
			{ "GPUSizeOverLife", sizeof(ParticleGPU::GPUSizeOverLife) },
			{ "GPURotationOverLife", sizeof(ParticleGPU::GPURotationOverLife) },
			{ "GPUFlipbook", sizeof(ParticleGPU::GPUFlipbook) },
			{ "GPUSubEmitter", sizeof(ParticleGPU::GPUSubEmitter) },
			{ "GPUSubEmitters", sizeof(ParticleGPU::GPUSubEmitters) },
			{ "GPURenderer", sizeof(ParticleGPU::GPURenderer) },
			{ "GPUEmitterParams", sizeof(ParticleGPU::GPUEmitterParams) },
			{ "GPUParticle", sizeof(ParticleGPU::GPUParticle) },
			{ "GPUEmitter", sizeof(ParticleGPU::GPUEmitter) },
			{ "GPUPose", sizeof(ParticleGPU::GPUPose) },
			{ "GPUInstance", sizeof(ParticleGPU::GPUInstance) },
			{ "GPUSpawnRecord", sizeof(ParticleGPU::GPUSpawnRecord) },
			{ "GPUInstanceStep", sizeof(ParticleGPU::GPUInstanceStep) },
			{ "GPUCollisionPrimitive", sizeof(ParticleGPU::GPUCollisionPrimitive) }
		};
		for (const auto& [name, size] : sizes)
		{
			CAPTURE(name);
			const auto layout = structs.find(name);
			REQUIRE(layout != structs.end());
			CHECK(layout->second.Size == size);
		}

		// The structs the simulation writes and the renderer reads, member by member.
		CheckMembers(structs.at("GPUParticle"), { ST_TEST_MEMBER(GPUParticle, Position), ST_TEST_MEMBER(GPUParticle, Age),
			ST_TEST_MEMBER(GPUParticle, PreviousPosition), ST_TEST_MEMBER(GPUParticle, Lifetime), ST_TEST_MEMBER(GPUParticle, Velocity),
			ST_TEST_MEMBER(GPUParticle, SpawnIndex), ST_TEST_MEMBER(GPUParticle, Size), ST_TEST_MEMBER(GPUParticle, Rotation),
			ST_TEST_MEMBER(GPUParticle, ColorRG), ST_TEST_MEMBER(GPUParticle, ColorBA), ST_TEST_MEMBER(GPUParticle, Emitter),
			ST_TEST_MEMBER(GPUParticle, RibbonPrevious), ST_TEST_MEMBER(GPUParticle, RibbonPreviousSpawn),
			ST_TEST_MEMBER(GPUParticle, RibbonDistance) });
		CheckMembers(structs.at("GPUEmitter"), { ST_TEST_MEMBER(GPUEmitter, FirstSlot), ST_TEST_MEMBER(GPUEmitter, Capacity),
			ST_TEST_MEMBER(GPUEmitter, Params), ST_TEST_MEMBER(GPUEmitter, Instance), ST_TEST_MEMBER(GPUEmitter, CurveBase),
			ST_TEST_MEMBER(GPUEmitter, GradientBase), ST_TEST_MEMBER(GPUEmitter, Seed), ST_TEST_MEMBER(GPUEmitter, Flags),
			ST_TEST_MEMBER(GPUEmitter, FirstChild) });
		CheckMembers(structs.at("GPUInstance"), { ST_TEST_MEMBER(GPUInstance, Origin), ST_TEST_MEMBER(GPUInstance, Seed),
			ST_TEST_MEMBER(GPUInstance, Rotation), ST_TEST_MEMBER(GPUInstance, Scale), ST_TEST_MEMBER(GPUInstance, SizeScale),
			ST_TEST_MEMBER(GPUInstance, Tint), ST_TEST_MEMBER(GPUInstance, Brightness), ST_TEST_MEMBER(GPUInstance, Time),
			ST_TEST_MEMBER(GPUInstance, StepSeconds), ST_TEST_MEMBER(GPUInstance, Flags), ST_TEST_MEMBER(GPUInstance, OriginShift),
			ST_TEST_MEMBER(GPUInstance, ParameterBase), ST_TEST_MEMBER(GPUInstance, Velocity), ST_TEST_MEMBER(GPUInstance, Index) });
		CheckMembers(structs.at("GPURenderer"), { ST_TEST_MEMBER(GPURenderer, Mode), ST_TEST_MEMBER(GPURenderer, Lighting),
			ST_TEST_MEMBER(GPURenderer, Flags), ST_TEST_MEMBER(GPURenderer, SortBias), ST_TEST_MEMBER(GPURenderer, Albedo),
			ST_TEST_MEMBER(GPURenderer, Blend), ST_TEST_MEMBER(GPURenderer, Emission), ST_TEST_MEMBER(GPURenderer, AmbientScale),
			ST_TEST_MEMBER(GPURenderer, SoftDistance), ST_TEST_MEMBER(GPURenderer, Curvature), ST_TEST_MEMBER(GPURenderer, CameraFade),
			ST_TEST_MEMBER(GPURenderer, ScreenSize), ST_TEST_MEMBER(GPURenderer, Pivot), ST_TEST_MEMBER(GPURenderer, StretchSeconds),
			ST_TEST_MEMBER(GPURenderer, EmissionHeadroom) });
	}

#undef ST_TEST_MEMBER
}

TEST_SUITE("VFX.World")
{
	TEST_CASE("Instances are drawn between their latest step's poses by the step alpha")
	{
		ParticleScene particles(MakeEffect(nlohmann::json::object(), nlohmann::json::array(), "Local"));
		ParticleWorld& world = *particles.World;
		const uint32_t slot = world.FindStep(world.GetLatestStep())->Instances[0].Index;
		ParticlePose end;
		end.Position = glm::vec3(4.0f, 0.0f, -2.0f);
		end.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		end.Scale = glm::vec3(3.0f);
		REQUIRE(world.SetPose(particles.Instance, end));
		world.Step(2, c_FixtureStep, ResolveOnly(c_FixtureEffect, particles.Asset));

		ParticlePose pose;
		REQUIRE(world.GetDrawnPose(slot, 0.5f, pose));
		CHECK(pose.Position.x == doctest::Approx(2.0f));
		CHECK(pose.Position.z == doctest::Approx(-1.0f));
		CHECK(pose.Scale.x == doctest::Approx(2.0f));
		CHECK(glm::degrees(glm::angle(pose.Rotation)) == doctest::Approx(45.0f).epsilon(0.001));
		REQUIRE(world.GetDrawnPose(slot, 1.0f, pose));
		CHECK(pose.Position == end.Position);
		REQUIRE(world.GetDrawnPose(slot, 0.0f, pose));
		CHECK(pose.Position == glm::vec3(0.0f));
		// A step that did not move it draws it still, and an alpha out of range is clamped.
		world.Step(3, c_FixtureStep, ResolveOnly(c_FixtureEffect, particles.Asset));
		REQUIRE(world.GetDrawnPose(slot, 7.0f, pose));
		CHECK(pose.Position == end.Position);
		REQUIRE(world.GetDrawnPose(slot, 0.0f, pose));
		CHECK(pose.Position == end.Position);
		CHECK_FALSE(world.GetDrawnPose(slot + 1, 0.5f, pose));
	}

	TEST_CASE("A moving world-space effect is culled by bounds that hold its trail for a lifetime")
	{
		// Bounds of extents 4 (a radius of 4 * sqrt(3)); its particles live up to a second (60 steps).
		const float radius = 4.0f * std::sqrt(3.0f);
		for (const bool local : { false, true })
		{
			CAPTURE(local);
			ParticleScene particles(MakeEffect(nlohmann::json::object(), nlohmann::json::array(), local ? "Local" : "World"));
			ParticleWorld& world = *particles.World;
			const uint32_t slot = world.FindStep(world.GetLatestStep())->Instances[0].Index;
			uint64_t step = 1;
			auto moveTo = [&](float x)
			{
				ParticlePose pose;
				pose.Position = glm::vec3(x, 0.0f, 0.0f);
				REQUIRE(world.SetPose(particles.Instance, pose));
				world.Step(++step, c_FixtureStep, ResolveOnly(c_FixtureEffect, particles.Asset));
			};
			// 50 m in ten steps: the bounds reach back to the start for world-space particles, not for local ones.
			for (int move = 1; move <= 10; move++)
				moveTo(5.0f * static_cast<float>(move));
			ParticleCullBounds bounds;
			REQUIRE(world.GetCullBounds(slot, bounds));
			if (local)
			{
				CHECK(bounds.Center.x == doctest::Approx(50.0f));
				CHECK(bounds.Radius == doctest::Approx(radius));
			}
			else
			{
				CHECK(bounds.Center.x - bounds.Radius <= -radius + 1e-3f);
				CHECK(bounds.Center.x + bounds.Radius >= 50.0f + radius - 1e-3f);
			}

			// Held still for two lifetimes, a world-space effect's bounds shrink back to where it is.
			for (int still = 0; still < 125; still++)
				moveTo(50.0f);
			REQUIRE(world.GetCullBounds(slot, bounds));
			CHECK(bounds.Center.x == doctest::Approx(50.0f));
			CHECK(bounds.Radius == doctest::Approx(radius));

			// A teleport leaves no trail behind.
			ParticlePose far;
			far.Position = glm::vec3(1000.0f, 0.0f, 0.0f);
			REQUIRE(world.SetPose(particles.Instance, far, true));
			world.Step(++step, c_FixtureStep, ResolveOnly(c_FixtureEffect, particles.Asset));
			REQUIRE(world.GetCullBounds(slot, bounds));
			CHECK(bounds.Center.x == doctest::Approx(1000.0f));
			CHECK(bounds.Radius == doctest::Approx(radius));
		}
	}
}
