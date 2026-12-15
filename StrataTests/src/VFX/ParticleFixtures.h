#pragma once

// Fixtures of the VFX tests, shared by the streams that build on the contract: effect documents (one that uses every
// registered module and value kind), small effects for bookkeeping tests, and a pool filled on the CPU in the GPU layouts,
// which the renderer's tests upload until the GPU simulation fills pools itself.

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/VFX/ParticleModules.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleWorld.h"

#include <doctest/doctest.h>
#include <glm/gtc/packing.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Strata::Tests::VFX
{

	// Handles of the fixtures' textures (they need not exist: documents only reference them).
	constexpr uint64_t c_FlipbookTexture = 0x7E57F11B0000001ull;
	constexpr uint64_t c_NormalTexture = 0x7E57F11B0000002ull;

	// A document ("ParticleSystem" content) whose emitters use every built-in module and every value kind (constants, ranges,
	// curves with and without tangents, curve ranges, parameters; colors, gradients, random gradients, temperatures as a
	// constant, a range and a curve), with sub-emitters on birth and death.
	inline nlohmann::json MakeEveryModuleContent()
	{
		return nlohmann::json::parse(R"({
			"Seed": 77,
			"Bounds": { "Center": [0, 1.5, 0], "Extents": [1.5, 2.5, 1.5] },
			"LODDistance": 40, "CullDistance": 150,
			"Parameters": [ { "Name": "Intensity", "Type": "Float", "Default": 1 },
				{ "Name": "Glow", "Type": "Color", "Default": [1, 0.8, 0.6, 1] },
				{ "Name": "Wind", "Type": "Vector3", "Default": [1, 0, 0, 0] } ],
			"Emitters": [
				{ "Name": "Flames", "Enabled": true, "Capacity": 0,
					"Simulation": { "Duration": 2, "Looping": true, "Prewarm": true, "StartDelay": 0, "Space": "World", "Speed": 1 },
					"Modules": [
						{ "Type": "Spawn", "Rate": { "Constant": 40, "Parameter": "Intensity" }, "RateOverDistance": 2,
							"Bursts": [ { "Time": 0.5, "Count": { "Range": [10, 20] }, "Cycles": 2, "Interval": 0.25, "Probability": 0.9 } ] },
						{ "Type": "Shape", "Shape": "Cone", "EmitFrom": "Base", "Radius": 0.25, "Angle": 10, "Rotation": [0, 45, 0] },
						{ "Type": "Initial", "Lifetime": { "Range": [0.6, 1.0] }, "Speed": { "Range": [0.6, 1.2] }, "Size": { "Range": [0.35, 0.5] },
							"Rotation": { "Range": [0, 360] }, "AngularVelocity": { "Curve": [[0, 0], [1, 90]] },
							"Color": { "Temperature": { "Range": [1500, 1900] } } },
						{ "Type": "Velocity", "LinearY": { "CurveRange": [[[0, 0], [1, 1]], [[0, 0.5], [1, 2]]] }, "OrbitalY": 30, "Radial": 0.1,
							"InheritVelocity": 0.2, "LimitSpeed": true, "SpeedLimit": 6, "Dampen": 0.4 },
						{ "Type": "Forces", "Gravity": -0.4, "Drag": 1.5, "Force": [0.2, 0, 0], "DragBySize": true },
						{ "Type": "Noise", "Strength": { "Curve": [[0, 0.2, 0, 1], [1, 0.8, 1, 0, "Locked"]] }, "Frequency": 1.5, "Octaves": 2,
							"ScrollSpeed": 0.8, "PositionAmount": 0.1, "Quality": "Low" },
						{ "Type": "ColorOverLife", "Color": { "Temperature": { "Curve": [[0, 1900], [1, 1200]] }, "Parameter": "Glow" },
							"Alpha": { "Curve": [[0, 0], [0.15, 1], [1, 0]] } },
						{ "Type": "SizeOverLife", "Size": { "Curve": [[0, 0.6], [0.4, 1], [1, 0.4]] }, "SeparateAxes": true, "SizeY": 1.5 },
						{ "Type": "RotationOverLife", "AngularVelocity": { "Range": [-30, 30] } },
						{ "Type": "Flipbook", "Columns": 8, "Rows": 8, "Mode": "OverLife", "Cycles": 1, "StartFrame": { "Range": [0, 4] }, "Blend": true },
						{ "Type": "SubEmitters", "Entries": [
							{ "Trigger": "Death", "Emitter": "Embers", "Count": 2, "Probability": 0.5, "InheritVelocity": 0.5, "InheritColor": true },
							{ "Trigger": "Birth", "Emitter": "Smoke", "Count": 1, "InheritSize": true, "InheritRotation": true } ] },
						{ "Type": "Light", "Color": [1, 0.6, 0.3], "Intensity": { "Range": [400, 600] }, "Range": 8, "Offset": [0, 1, 0],
							"Flicker": 0.25, "FlickerRate": 5, "FadeIn": 0.5, "FadeOut": 1, "CastShadows": true, "ShadowFilterRadius": 2 }
					],
					"Renderer": { "Mode": "Billboard", "Texture": "07E57F11B0000001", "Blend": 0.15, "Lighting": "Unlit", "Emission": 15000,
						"SoftDistance": 0.3, "CameraFade": [0.3, 1.0], "MaxScreenSize": 0.5, "SortBias": 1 } },
				{ "Name": "Embers", "Capacity": 256,
					"Simulation": { "Duration": 1, "Looping": true, "Space": "Local" },
					"Modules": [
						{ "Type": "Initial", "Lifetime": 1.5, "Size": 0.02, "Color": { "RandomFromGradient": { "Colors": [[0, 1, 0.5, 0.1], [1, 1, 0.2, 0]] } } },
						{ "Type": "Collision", "Planes": [ { "Normal": [0, 1, 0], "Height": 0, "Space": "World" } ], "Colliders": true, "LayerMask": 3,
							"Bounce": { "Range": [0.2, 0.4] }, "Friction": 0.2, "LifetimeLoss": 0.1, "KillBelowSpeed": 0.05 },
						{ "Type": "ColorOverLife", "Color": { "Gradient": { "Colors": [[0, 1, 1, 1], [1, 1, 0.3, 0.1]], "Alphas": [[0, 1], [1, 0]] } } }
					],
					"Renderer": { "Mode": "Stretched", "Blend": 1, "Emission": 50000, "StretchSeconds": 0.02 } },
				{ "Name": "Smoke", "Capacity": 512,
					"Simulation": { "Duration": 4 },
					"Modules": [
						{ "Type": "Initial", "Lifetime": 3, "Size": 0.8, "Color": [0.6, 0.6, 0.6, 0.5] },
						{ "Type": "Flipbook", "Columns": 4, "Rows": 4, "Mode": "FramesPerSecond", "FramesPerSecond": 12 }
					],
					"Renderer": { "Mode": "Vertical", "Texture": "07E57F11B0000001", "NormalMap": "07E57F11B0000002", "Lighting": "Lit",
						"Albedo": [0.6, 0.6, 0.6], "AmbientScale": 0.8, "Curvature": 0.7 } },
				{ "Name": "Dust", "Enabled": false,
					"Modules": [
						{ "Type": "Spawn", "Rate": { "Curve": [[0, 10], [1, 0]] } },
						{ "Type": "Shape", "Shape": "Box", "Scale": [2, 0.1, 2] },
						{ "Type": "Flipbook", "Mode": "BySpeed", "SpeedRange": [0, 3] }
					],
					"Renderer": { "Mode": "Horizontal", "Pivot": [0, 0.5], "MinScreenSize": 0.01 } }
			]
		})");
	}

	// The whole document of a content object.
	inline nlohmann::json MakeDocument(const nlohmann::json& content)
	{
		return { { "Strata", { { "Format", "ParticleSystem" }, { "Version", 1 } } }, { "ParticleSystem", content } };
	}

	inline std::vector<uint8_t> ToBytes(const nlohmann::json& json)
	{
		const std::string text = JsonUtils::Dump(json);
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// An effect of one emitter: `rate` particles a second (with a Spawn module only when rate > 0), lifetime `lifetime`,
	// looping or a one-shot of `duration` seconds; `modules` are added as they are.
	inline nlohmann::json MakeSimpleContent(float rate, float lifetime, bool looping = true, float duration = 1.0f, nlohmann::json modules = nlohmann::json::array())
	{
		if (rate > 0.0f)
			modules.push_back({ { "Type", "Spawn" }, { "Rate", rate } });
		modules.push_back({ { "Type", "Initial" }, { "Lifetime", lifetime } });
		return { { "Emitters", nlohmann::json::array({ { { "Name", "Main" }, { "Simulation", { { "Duration", duration }, { "Looping", looping } } },
			{ "Modules", modules }, { "Renderer", nlohmann::json::object() } } }) } };
	}

	inline Ref<ParticleSystemAsset> CreateEffect(const nlohmann::json& content, std::vector<std::string>* outWarnings = nullptr)
	{
		std::string error;
		Ref<ParticleSystemAsset> asset = ParticleSystemAsset::FromJson(MakeDocument(content), ParticleModuleRegistry::GetProcessRegistry(), &error, outWarnings);
		INFO("Error: ", error);
		REQUIRE(asset);
		return asset;
	}

	// A resolver over one asset by its handle.
	inline ParticleAssetResolver ResolveOnly(AssetHandle handle, Ref<const ParticleSystemAsset> asset)
	{
		return [handle, asset](AssetHandle asked) -> Ref<const ParticleSystemAsset> { return asked == handle ? asset : nullptr; };
	}

	// The spawns a step recorded for one GPU emitter.
	inline uint32_t CountSpawns(const ParticleStepRecord& record, uint32_t emitter)
	{
		uint32_t count = 0;
		for (const ParticleGPU::GPUSpawnRecord& spawn : record.Spawns)
		{
			if (spawn.Emitter == emitter)
				count += spawn.Count;
		}
		return count;
	}

	// Makes a manager the active one for its scope (and none afterwards, also when a check fails).
	class ActiveAssetManagerScope
	{
	public:
		explicit ActiveAssetManagerScope(const Ref<AssetManagerBase>& manager) { AssetManager::SetActive(manager); }
		~ActiveAssetManagerScope() { AssetManager::SetActive(nullptr); }
		ActiveAssetManagerScope(const ActiveAssetManagerScope&) = delete;
		ActiveAssetManagerScope& operator=(const ActiveAssetManagerScope&) = delete;
	};

	// A scene's particle state filled on the CPU in the GPU layouts: what the GPU simulation's buffers hold
	// (ParticleSceneBuffers), for renderer tests that upload it themselves. Emitter 0 of instance 0 holds the particles
	// added; its parameters are the given emitter's (Unlit billboards by default).
	struct ParticlePoolFixture
	{
		std::vector<ParticleGPU::GPUParticle> Particles;
		std::vector<ParticleGPU::GPUEmitter> Emitters;
		std::vector<ParticleGPU::GPUEmitterParams> Params;
		std::vector<ParticleGPU::GPUInstance> Instances;
		std::vector<glm::vec4> Parameters;
		std::vector<float> Curves;
		std::vector<glm::vec4> Gradients;

		explicit ParticlePoolFixture(uint32_t capacity = ParticleGPU::c_PoolAlignment, const glm::vec3& origin = glm::vec3(0.0f))
		{
			Particles.resize(capacity);
			ParticleGPU::GPUEmitter emitter;
			emitter.Capacity = capacity;
			emitter.Flags = ParticleGPU::c_EmitterActive;
			emitter.Seed = 1;
			Emitters.push_back(emitter);
			Params.emplace_back();
			ParticleGPU::GPUInstance instance;
			instance.Origin = origin;
			instance.Seed = 1;
			Instances.push_back(instance);
			Parameters.assign(ParticleGPU::c_MaxParameters, glm::vec4(1.0f));
		}

		// Writes a live particle into the next free slot (relative to the instance's origin), returning its slot.
		uint32_t AddParticle(const glm::vec3& position, float size, const glm::vec4& color, const glm::vec3& velocity = glm::vec3(0.0f), float age = 0.0f,
			float lifetime = 1.0f, float rotation = 0.0f)
		{
			REQUIRE(m_Next < Particles.size());
			ParticleGPU::GPUParticle& particle = Particles[m_Next];
			particle.Position = position;
			particle.PreviousPosition = position;
			particle.Age = age;
			particle.Lifetime = lifetime;
			particle.Velocity = velocity;
			particle.SpawnIndex = m_Next;
			particle.Size = glm::packHalf2x16(glm::vec2(size));
			particle.Rotation = glm::packHalf2x16(glm::vec2(rotation, 0.0f));
			particle.ColorRG = glm::packHalf2x16(glm::vec2(color.r, color.g));
			particle.ColorBA = glm::packHalf2x16(glm::vec2(color.b, color.a));
			particle.Emitter = 0;
			return m_Next++;
		}

	private:
		uint32_t m_Next = 0;
	};

}
