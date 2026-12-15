#pragma once

// Particle renderer fixtures (GPU.VFX.Render, PerfGPU.VFX): effects of one emitter that spawns nothing by itself, and a
// stand-in for the GPU simulation that fills the scene's particle buffers from its world's tables and particles the test
// writes, as the simulation keeps them.

#include "Renderer/SceneRendererTestUtils.h"
#include "VFX/ParticleFixtures.h"
#include "Strata/Asset/TextureImporter.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/VFX/ParticleRenderer.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleWorld.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Strata::Tests::VFX
{

	inline const AssetHandle c_FixtureEffect = UUID(0x7E57EFFEC7000001ull);
	constexpr float c_FixtureStep = 1.0f / 60.0f;

	// The indices of the world's emitter table that hold an emitter, in table order.
	inline std::vector<uint32_t> FindActiveEmitters(const ParticleWorld& world)
	{
		std::vector<uint32_t> active;
		const std::vector<ParticleGPU::GPUEmitter>& emitters = world.GetEmitters();
		for (uint32_t index = 0; index < emitters.size(); index++)
		{
			if ((emitters[index].Flags & ParticleGPU::c_EmitterActive) != 0)
				active.push_back(index);
		}
		return active;
	}

	inline std::string FormatHandle(AssetHandle handle)
	{
		return fmt::format("{:016X}", static_cast<uint64_t>(handle));
	}

	// An effect of one emitter that spawns nothing by itself (the test writes its particles), drawn with `renderer`'s fields
	// over these defaults: unlit billboards of 100 nits, alpha blended, no soft fade, camera fade or screen size limit.
	inline nlohmann::json MakeEffect(const nlohmann::json& renderer, const nlohmann::json& modules = nlohmann::json::array(), const std::string& space = "World")
	{
		// Emission as given, whatever the exposure: tests of the roll-off turn it on.
		nlohmann::json fields = { { "Mode", "Billboard" }, { "Blend", 0.0 }, { "Emission", 100.0 }, { "RollOffEmission", false }, { "SoftDistance", 0.0 },
			{ "CameraFade", { 0.0, 0.0 } }, { "MaxScreenSize", 1.0 } };
		for (auto field = renderer.begin(); field != renderer.end(); ++field)
			fields[field.key()] = field.value();
		nlohmann::json stack = modules;
		stack.push_back({ { "Type", "Initial" }, { "Lifetime", 1.0 } });
		return { { "Bounds", { { "Center", { 0, 0, 0 } }, { "Extents", { 4, 4, 4 } } } },
			{ "Emitters", nlohmann::json::array({ { { "Name", "Main" }, { "Capacity", 256 }, { "Simulation", { { "Duration", 1.0 }, { "Looping", true }, { "Space", space } } },
				{ "Modules", stack }, { "Renderer", fields } } }) } };
	}

	// The scene's particle buffers filled from its world's tables and particles the test writes: what V1's simulation keeps.
	class FixtureSimulation final : public IParticleSimulation
	{
	public:
		std::vector<ParticleGPU::GPUParticle> Particles; // The pool, by slot
		uint32_t Calls = 0;

		const ParticleGPU::ParticleSceneBuffers* Simulate(Scene&, const ParticleWorld& world, uint64_t, nvrhi::ICommandList* commandList,
			uint32_t& outSimulatedSteps) override
		{
			Calls++;
			outSimulatedSteps = 0;
			const ParticleStepRecord* record = world.FindStep(world.GetLatestStep());
			CHECK(record);
			if (!record)
				return nullptr;
			std::vector<ParticleGPU::GPUInstance> instances;
			for (const ParticleGPU::GPUInstance& instance : record->Instances)
			{
				if (instances.size() <= instance.Index)
					instances.resize(instance.Index + 1);
				instances[instance.Index] = instance;
			}
			std::vector<glm::vec4> parameters = record->Parameters;
			if (parameters.empty())
				parameters.assign(ParticleGPU::c_MaxParameters, glm::vec4(1.0f));
			std::vector<float> curves = world.GetCurveRows();
			if (curves.empty())
				curves.push_back(0.0f);
			std::vector<glm::vec4> gradients = world.GetGradientRows();
			if (gradients.empty())
				gradients.push_back(glm::vec4(0.0f));
			Particles.resize(std::max<size_t>(Particles.size(), world.GetPoolSize()));
			// Called inside the renderer's frame: failures are checked and end the frame's particles, never thrown through it.
			if (!Upload(commandList, m_Particles, Particles, "Particles") || !Upload(commandList, m_Emitters, world.GetEmitters(), "Emitters")
				|| !Upload(commandList, m_Params, world.GetParams(), "Params") || !Upload(commandList, m_Instances, instances, "Instances")
				|| !Upload(commandList, m_Parameters, parameters, "Parameters") || !Upload(commandList, m_Curves, curves, "Curves")
				|| !Upload(commandList, m_Gradients, gradients, "Gradients"))
				return nullptr;
			m_Buffers.Particles = m_Particles;
			m_Buffers.Emitters = m_Emitters;
			m_Buffers.Params = m_Params;
			m_Buffers.Instances = m_Instances;
			m_Buffers.Parameters = m_Parameters;
			m_Buffers.Curves = m_Curves;
			m_Buffers.Gradients = m_Gradients;
			m_Buffers.PoolCapacity = static_cast<uint32_t>(Particles.size());
			m_Buffers.EmitterCount = static_cast<uint32_t>(world.GetEmitters().size());
			m_Buffers.ParamCount = static_cast<uint32_t>(world.GetParams().size());
			m_Buffers.InstanceCount = static_cast<uint32_t>(instances.size());
			m_Buffers.CurveRows = static_cast<uint32_t>(curves.size() / ParticleGPU::c_CurveSamples);
			m_Buffers.GradientRows = static_cast<uint32_t>(gradients.size() / ParticleGPU::c_CurveSamples);
			m_Buffers.SimulatedStep = world.GetLatestStep();
			return &m_Buffers;
		}

	private:
		template<typename T>
		bool Upload(nvrhi::ICommandList* commandList, nvrhi::BufferHandle& buffer, const std::vector<T>& data, const char* name)
		{
			const uint64_t bytes = std::max<uint64_t>(data.size(), 1) * sizeof(T);
			if (!buffer || buffer->getDesc().byteSize < bytes)
			{
				buffer = Renderer::GetDevice()->createBuffer(nvrhi::BufferDesc().setByteSize(bytes).setStructStride(sizeof(T))
					.setInitialState(nvrhi::ResourceStates::ShaderResource).setKeepInitialState(true).setDebugName(std::string("Tests.Fixture.") + name));
				CHECK(buffer);
				if (!buffer)
					return false;
			}
			if (!data.empty())
				commandList->writeBuffer(buffer, data.data(), data.size() * sizeof(T));
			return true;
		}

		nvrhi::BufferHandle m_Particles;
		nvrhi::BufferHandle m_Emitters;
		nvrhi::BufferHandle m_Params;
		nvrhi::BufferHandle m_Instances;
		nvrhi::BufferHandle m_Parameters;
		nvrhi::BufferHandle m_Curves;
		nvrhi::BufferHandle m_Gradients;
		ParticleGPU::ParticleSceneBuffers m_Buffers;
	};

	// Makes the fixture every renderer's simulation for its scope.
	class ScopedSimulation
	{
	public:
		explicit ScopedSimulation(IParticleSimulation& simulation) { ParticleRenderer::SetSimulation(&simulation); }
		~ScopedSimulation() { ParticleRenderer::SetSimulation(nullptr); }
		ScopedSimulation(const ScopedSimulation&) = delete;
		ScopedSimulation& operator=(const ScopedSimulation&) = delete;
	};

	// A scene with one playing instance of an effect at `position`, stepped once so that its world has bound it; particles
	// are added in world space.
	struct ParticleScene
	{
		Scene SceneData;
		ParticleWorld* World = nullptr;
		Ref<ParticleSystemAsset> Asset;
		EffectInstanceID Instance = 0;
		FixtureSimulation Simulation;
		uint32_t Emitter = 0; // Its index in the world's emitter table
		uint32_t NextParticle = 0;
		glm::vec3 Position = glm::vec3(0.0f); // The instance's

		ParticleScene(const nlohmann::json& content, const glm::vec3& position = glm::vec3(0.0f), bool neutral = true)
			: Position(position)
		{
			if (neutral)
				AddNeutralPostProcess(SceneData);
			Asset = CreateEffect(content);
			Asset->Handle = c_FixtureEffect;
			World = &ParticleWorld::Ensure(SceneData);
			ParticleInstanceSettings settings;
			settings.Effect = c_FixtureEffect;
			ParticlePose pose;
			pose.Position = position;
			Instance = World->Create(settings, pose, true);
			REQUIRE(Instance != 0);
			World->Step(1, c_FixtureStep, ResolveOnly(c_FixtureEffect, Asset));
			REQUIRE(World->FindStep(1));
			const std::vector<uint32_t> emitters = FindActiveEmitters(*World);
			REQUIRE(emitters.size() == 1);
			Emitter = emitters[0];
		}

		// A live particle at the world position (its color linear, its alpha its coverage), returning its slot.
		uint32_t Add(const glm::vec3& position, float size, const glm::vec4& color, const glm::vec3& velocity = glm::vec3(0.0f), float age = 0.0f,
			float lifetime = 1.0f)
		{
			const glm::vec3 origin = World->FindStep(World->GetLatestStep())->Instances[0].Origin;
			return AddRelative(position - origin, size, color, velocity, age, lifetime);
		}

		// A live particle at an offset from the instance's origin (world-space effects) or in its frame (local ones): what the
		// simulation stores, exactly.
		uint32_t AddRelative(const glm::vec3& offset, float size, const glm::vec4& color, const glm::vec3& velocity = glm::vec3(0.0f), float age = 0.0f,
			float lifetime = 1.0f)
		{
			const ParticleGPU::GPUEmitter& emitter = World->GetEmitters()[Emitter];
			REQUIRE(NextParticle < emitter.Capacity);
			const uint32_t slot = emitter.FirstSlot + NextParticle++;
			Simulation.Particles.resize(std::max<size_t>(Simulation.Particles.size(), std::max<size_t>(World->GetPoolSize(), slot + 1)));
			ParticleGPU::GPUParticle& particle = Simulation.Particles[slot];
			particle.Position = offset;
			particle.PreviousPosition = particle.Position;
			particle.Age = age;
			particle.Lifetime = lifetime;
			particle.Velocity = velocity;
			particle.SpawnIndex = slot;
			particle.Size = glm::packHalf2x16(glm::vec2(size));
			particle.ColorRG = glm::packHalf2x16(glm::vec2(color.r, color.g));
			particle.ColorBA = glm::packHalf2x16(glm::vec2(color.b, color.a));
			particle.Emitter = Emitter;
			return slot;
		}
	};


	// A texture file imported as the editor imports it (its .meta's settings) and added to `assets`: the handle its .meta gives
	// it (as documents reference it) and the one it has here.
	inline std::pair<std::string, AssetHandle> AddTextureFile(SceneTestAssets& assets, const std::filesystem::path& file)
	{
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(file);
		REQUIRE_MESSAGE(bytes, FileSystem::ToUTF8(file));
		std::filesystem::path metaPath = file;
		metaPath += ".meta";
		const std::optional<std::string> metaText = FileSystem::ReadText(metaPath);
		REQUIRE_MESSAGE(metaText, FileSystem::ToUTF8(metaPath));
		const std::optional<nlohmann::json> meta = JsonUtils::Parse(*metaText);
		REQUIRE(meta);
		REQUIRE(meta->contains("Handle"));
		REQUIRE(meta->contains("ImportSettings"));
		const TextureImportSettings settings = TextureImportSettings::FromJson((*meta)["ImportSettings"]);
		std::string error;
		const Ref<Texture> texture = TextureImporter::Decode(*bytes, settings, FileSystem::ToUTF8(file.filename()), &error);
		REQUIRE_MESSAGE(texture, error);
		return { (*meta)["Handle"].get<std::string>(), assets.Add(texture, FileSystem::ToUTF8(file.stem())) };
	}

	// Turns the textures and normal maps of an effect's emitters that `textures` names (AddTextureFile's pairs) into their
	// handles here; returns how many it turned.
	inline uint32_t ReplaceTextureHandles(nlohmann::json& content, const std::vector<std::pair<std::string, AssetHandle>>& textures)
	{
		uint32_t replaced = 0;
		for (nlohmann::json& emitter : content["Emitters"])
		{
			nlohmann::json& renderer = emitter["Renderer"];
			for (const char* field : { "Texture", "NormalMap" })
			{
				if (!renderer.contains(field))
					continue;
				for (const auto& [stored, handle] : textures)
				{
					if (renderer[field].get<std::string>() == stored)
					{
						renderer[field] = FormatHandle(handle);
						replaced++;
					}
				}
			}
		}
		return replaced;
	}

}
