#pragma once

#include "Strata/Asset/Asset.h"
#include "Strata/Core/Base.h"
#include "Strata/VFX/ParticleModules.h"
#include "Strata/VFX/ParticleSceneGPU.h"

#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// The type of a user parameter of an effect (scripts set them: IParticleControl::SetParameter).
	enum class ParticleParameterType : uint8_t
	{
		Float = 0, // Multiplies values that name it ("Parameter")
		Vector3,
		Color      // Multiplies colors that name it
	};

	const char* ParticleParameterTypeToString(ParticleParameterType type);
	std::optional<ParticleParameterType> ParticleParameterTypeFromString(std::string_view text);

	struct ParticleParameter
	{
		std::string Name;
		ParticleParameterType Type = ParticleParameterType::Float;
		glm::vec4 Default = glm::vec4(1.0f); // Float: x; Vector3: xyz; Color: rgba (linear)

		bool operator==(const ParticleParameter&) const = default;
	};

	// An emitter as documents hold it: its sections and its modules in the registry's order, each type at most once.
	struct ParticleEmitterData
	{
		std::string Name; // Unique in the asset
		bool Enabled = true;
		uint32_t Capacity = 0; // Particles alive at once; 0: derived from its spawn settings (ParticleSystemAsset::GetCapacity)
		ParticleModuleData Simulation;
		ParticleModuleData Renderer;
		std::vector<ParticleModuleData> Modules;

		bool operator==(const ParticleEmitterData&) const = default;

		// The module of a type (enabled or not), or null.
		const ParticleModuleData* FindModule(std::string_view type) const;
		ParticleModuleData* FindModule(std::string_view type);
	};

	// Everything a particle system asset holds, as plain data (commands, the editor and tests build it; Create validates it).
	struct ParticleSystemData
	{
		uint32_t Seed = 0; // Mixed into every instance's seed
		glm::vec3 BoundsCenter = glm::vec3(0.0f, 1.0f, 0.0f); // The effect's bounds in its frame: culling, collision gathering
		glm::vec3 BoundsExtents = glm::vec3(1.0f);
		float LODDistance = 50.0f;   // Meters: beyond it spawn rates fall off toward CullDistance
		float CullDistance = 200.0f; // Meters from a view to its bounds beyond which it is not drawn (still simulated; the component may override)
		std::vector<ParticleParameter> Parameters;
		std::vector<ParticleEmitterData> Emitters;

		bool operator==(const ParticleSystemData&) const = default;
	};

	// A burst of an emitter's spawn settings (the CPU fires them).
	struct ParticleBurst
	{
		float Time = 0.0f;
		ParticleGPU::GPUValue Count; // Rows in the asset's curve rows; curves over the cycle
		uint32_t Cycles = 1;         // 0: every Interval until the cycle ends
		float Interval = 1.0f;
		float Probability = 1.0f;
	};

	// What the CPU needs of an emitter to count its spawns and to know whether it lives (ParticleWorld).
	struct ParticleEmitterSpawn
	{
		bool Enabled = true;
		bool Child = false;       // Spawned only by sub-emitter events (its Spawn module is not used)
		bool Looping = true;
		bool Prewarm = false;
		bool Local = false;       // Simulates in the effect's frame
		float Duration = 5.0f;    // Seconds of its time
		float StartDelay = 0.0f;  // Seconds of the effect's time
		float Speed = 1.0f;       // Times the effect's time
		ParticleGPU::GPUValue Rate;
		ParticleGPU::GPUValue RateOverDistance;
		std::vector<ParticleBurst> Bursts;
		float MaxLifetime = 0.0f; // Seconds of its time: the longest a particle lives
		// Seconds of the effect's time its particles, and the children they start, live after its last spawn.
		float TrailingSeconds = 0.0f;
		uint32_t Capacity = 0;        // Its pool range (a multiple of c_PoolAlignment)
		uint32_t DerivedCapacity = 0; // What its spawn settings keep alive at most, rounded up
		AssetHandle Texture = UUID::Null();
		AssetHandle NormalMap = UUID::Null();
	};

	// An emitter's Light module as the CPU evaluates it (ParticleWorld): one point light per effect instance, at Offset in the
	// effect's frame, while the emitter spawns (fading in and out), its intensity over the emitter's cycle times a flicker.
	struct ParticleEmitterLight
	{
		bool Enabled = false;     // The emitter has an enabled Light module (and spawns by itself)
		glm::vec3 Color = glm::vec3(1.0f);  // Linear
		ParticleGPU::GPUValue Intensity;    // Candela; rows in the asset's curve rows, curves over the cycle
		float Range = 10.0f;      // Meters
		glm::vec3 Offset = glm::vec3(0.0f); // In the effect's frame, meters
		float SourceRadius = 0.0f;
		float Flicker = 0.0f;     // The flicker's depth: the intensity varies by up to this share
		float FlickerRate = 0.0f; // Changes per second of the effect's time
		float FadeIn = 0.0f;      // Seconds of the effect's time to full intensity once spawning starts
		float FadeOut = 0.0f;     // Seconds to none once spawning ends
		bool CastShadows = false;
		float ShadowBias = 1.0f;
		float ShadowNormalBias = 1.5f;
		float ShadowFilterRadius = 1.5f;
	};

	// A particle effect (".stparticles", AssetType::ParticleSystem): user parameters and emitters, each with its simulation
	// settings, an ordered stack of modules (ParticleModuleRegistry) and a renderer. A small engine-native JSON document:
	//   { "Strata": { "Format": "ParticleSystem", "Version": 1 },
	//     "ParticleSystem": { "Seed": 0, "Bounds": { "Center": [x, y, z], "Extents": [x, y, z] }, "LODDistance": m, "CullDistance": m,
	//       "Parameters": [ { "Name", "Type": "Float" | "Vector3" | "Color", "Default": [x, y, z, w] or a number } ],
	//       "Emitters": [ { "Name", "Enabled": true, "Capacity": 0, "Simulation": { fields }, "Modules": [ { "Type", "Enabled",
	//         fields } ], "Renderer": { fields } } ] } }
	// Fields are the registry's (values: ParticleValueJson). Fields left out take their defaults, members and fields this
	// engine does not know are warnings (GetWarnings), never errors, so documents of a newer engine still load; wrong types,
	// out-of-range counts, names taken twice and sub-emitter cycles are errors.
	//
	// Loading bakes it for the GPU (ParticleSceneGPU.h): every emitter's GPUEmitterParams, the curve and gradient rows its
	// values use (ParticleGPU::c_CurveSamples samples each, indices relative to the asset's rows), and the CPU's spawn and
	// light settings. A loaded asset is immutable: edits publish a new one (AssetManager::ReplaceLoadedAsset), with a new GetBakeID.
	class ParticleSystemAsset : public Asset
	{
	public:
		static AssetType GetStaticType() { return AssetType::ParticleSystem; }
		AssetType GetType() const override { return GetStaticType(); }

		static constexpr uint32_t c_FormatVersion = 1;
		static constexpr uint32_t c_MaxNameLength = 64;
		// An emitter's pool range at most (the scene's whole particle budget by default).
		static constexpr uint32_t c_MaxCapacity = 1u << 20;
		// Rate over distance has no peak of its own: derived capacities assume emitters move at most this fast.
		static constexpr float c_AssumedEmitterSpeed = 10.0f;

		// Validates and bakes (null with the first problem): every module's fields of their types, then the data through its
		// JSON form, read strictly (refusing what is not finite and clamping ranges and counts as documents are). Modules are
		// kept in the registry's order. Warnings (an override capacity below the derived one, a child emitter's unused Spawn
		// module) go to outWarnings.
		static Ref<ParticleSystemAsset> Create(ParticleSystemData data, const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry(),
			std::string* outError = nullptr, std::vector<std::string>* outWarnings = nullptr);

		// The document's content object ("ParticleSystem") and back. Unknown members and fields go to outWarnings (with it
		// null they are errors: commands refuse what they do not know).
		static std::optional<ParticleSystemData> DataFromJson(const nlohmann::json& content, const ParticleModuleRegistry& registry,
			std::vector<std::string>* outWarnings, std::string* outError = nullptr);
		static nlohmann::json DataToJson(const ParticleSystemData& data, const ParticleModuleRegistry& registry);
		static nlohmann::json EmitterToJson(const ParticleEmitterData& emitter, const ParticleModuleRegistry& registry);

		// A whole document (with its "Strata" header); the loader logs the warnings with the asset's name.
		static Ref<ParticleSystemAsset> FromJson(const nlohmann::json& document, const ParticleModuleRegistry& registry, std::string* outError = nullptr,
			std::vector<std::string>* outWarnings = nullptr);
		static Ref<ParticleSystemAsset> Deserialize(std::span<const uint8_t> data, std::string* outError = nullptr, std::vector<std::string>* outWarnings = nullptr);
		// The assets a stored document references: its emitters' textures (every Asset field of its modules).
		static bool CollectReferences(const nlohmann::json& document, std::vector<AssetHandle>& outReferences, std::string* outError = nullptr);
		nlohmann::json Serialize() const;

		AssetMemoryUsage GetMemoryUsage() const override;

		const ParticleSystemData& GetData() const { return m_Data; }
		const std::vector<std::string>& GetWarnings() const { return m_Warnings; }
		// Unique per created asset object, so that a scene notices a replaced (edited, reloaded) asset.
		uint64_t GetBakeID() const { return m_BakeID; }

		// The baked form: one entry per emitter, in the document's order.
		const std::vector<ParticleGPU::GPUEmitterParams>& GetEmitterParams() const { return m_Params; }
		const std::vector<ParticleEmitterSpawn>& GetEmitterSpawns() const { return m_Spawns; }
		// One per emitter (Enabled where it has a Light module).
		const std::vector<ParticleEmitterLight>& GetEmitterLights() const { return m_Lights; }
		const std::vector<float>& GetCurveRows() const { return m_CurveRows; }        // GetCurveRowCount() * c_CurveSamples
		const std::vector<glm::vec4>& GetGradientRows() const { return m_GradientRows; } // GetGradientRowCount() * c_CurveSamples
		uint32_t GetCurveRowCount() const { return static_cast<uint32_t>(m_CurveRows.size() / ParticleGPU::c_CurveSamples); }
		uint32_t GetGradientRowCount() const { return static_cast<uint32_t>(m_GradientRows.size() / ParticleGPU::c_CurveSamples); }
		// The sum of the emitters' capacities.
		uint32_t GetTotalCapacity() const { return m_TotalCapacity; }
		// The longest particles of any emitter (with the children they start) live, in the effect's seconds.
		float GetMaxLifetime() const { return m_MaxLifetime; }

		// A parameter's slot (its index), or nullopt.
		std::optional<uint32_t> FindParameter(std::string_view name) const;
		std::optional<uint32_t> FindEmitter(std::string_view name) const;

	private:
		// Names, counts and module types (Create and the document reader's data alike).
		static bool CheckStructure(const ParticleSystemData& data, const ParticleModuleRegistry& registry, std::string* outError);
		// Bakes data whose fields are valid (Create's or the document reader's).
		static Ref<ParticleSystemAsset> Build(ParticleSystemData data, const ParticleModuleRegistry& registry, std::string* outError,
			std::vector<std::string>* outWarnings);
		bool Bake(const ParticleModuleRegistry& registry, std::vector<std::string>* outWarnings, std::string* outError);

	private:
		ParticleSystemData m_Data;
		std::vector<std::string> m_Warnings;
		std::vector<ParticleGPU::GPUEmitterParams> m_Params;
		std::vector<ParticleEmitterSpawn> m_Spawns;
		std::vector<ParticleEmitterLight> m_Lights;
		std::vector<float> m_CurveRows;
		std::vector<glm::vec4> m_GradientRows;
		uint32_t m_TotalCapacity = 0;
		float m_MaxLifetime = 0.0f;
		uint64_t m_BakeID = 0;
	};

}
