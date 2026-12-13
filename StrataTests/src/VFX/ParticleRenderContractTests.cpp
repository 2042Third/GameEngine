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

}

TEST_SUITE("VFX.Contract")
{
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
			ST_TEST_MEMBER(GPURenderer, ScreenSize), ST_TEST_MEMBER(GPURenderer, Pivot), ST_TEST_MEMBER(GPURenderer, StretchSeconds) });
		const SlangStruct& params = structs.at("ParticleEmitterParams");
		REQUIRE(!params.Members.empty());
		CHECK(params.Members.back().Name == "Renderer");
		CHECK(params.Members.back().Offset == offsetof(ParticleGPU::GPUEmitterParams, Renderer));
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
