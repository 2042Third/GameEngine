#pragma once

#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/TransientLights.h"

#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class Scene;

	// The point, spot and rect lights of a scene as records the GPU culls into the light clusters (RenderScene owns one and
	// syncs it; RenderSceneGPU mirrors the records). A record per light component (an entity with a PointLightComponent and a
	// SpotLightComponent has two), kept from component signals and the scene's world transform changes like the mesh
	// proxies, with a change log the mirror follows. Records of inactive or unlit lights stay, marked not drawn
	// (RenderData::c_LightRecordDrawn), so that lights switched on and off cost no allocation. Besides them it keeps a record
	// per transient light (TransientLightRegistry: lights no component holds, such as effects'), read again at every sync
	// and logged when they changed; their records name no entity. Main thread.
	// How a light record that casts shadows (RenderData::c_LightRecordShadowed) is shadowed: its component's settings, finite
	// and within their ranges.
	struct LightShadowSettings
	{
		float Bias = 1.0f;
		float NormalBias = 1.5f;
		float FilterRadius = 1.5f;

		bool operator==(const LightShadowSettings&) const = default;
	};

	class RenderLights
	{
	public:
		static constexpr uint32_t c_InvalidIndex = ~0u;
		// Changes kept for readers of the log (GetChanges); more since a reader's version and it reads everything.
		static constexpr size_t c_MaxChanges = 65536;

		// A light's record from its world transform and component values (also what the CPU path draws a light with): the
		// region it reaches (its bounding sphere) and the values shaders light with. Not drawn when it is inactive, unlit, has
		// no range or a value that is not finite. `sourceRadius` (meters, highlights only) is kept within [0,
		// PointLightComponent::c_MaxSourceRadius], 0 when not finite.
		static RenderData::LightRecord MakeRecord(const glm::mat4& world, bool active, const glm::vec3& color, float intensity, float range, uint32_t type,
			float innerDegrees, float outerDegrees, float sourceRadius);
		// A rect light's record (RenderData::c_LightRect): AreaLights::MakeRecord's face, radiance and bounds in the record's
		// fields (RenderData::LightRecord). `luminance` in nits (AreaLights::GetLuminance converts lumens); `halfExtents` along
		// the transform's X and Y before its scale. Not drawn where AreaLights::MakeRecord's is not, or when 1 / range^2 is not
		// finite.
		static RenderData::LightRecord MakeAreaRecord(const glm::mat4& world, bool active, const glm::vec3& color, float luminance, const glm::vec2& halfExtents,
			float range, bool twoSided);
		// The smallest sphere around the region a spot light reaches (apex `position`, unit `direction`): the part of its range
		// sphere inside the cone.
		static glm::vec4 GetSpotBounds(const glm::vec3& position, const glm::vec3& direction, float range, float cosOuter, float sinOuter);

		// Listens to the registry's light components (the connections last as long as the registry: see RenderScene).
		void Connect(entt::registry& registry);
		// Queues every light component the registry has (a new render scene's first sync reads them).
		void QueueAll(const entt::registry& registry);

		// Reads the queued lights, then the lights of `transformChanges` (entities whose world transform or activity changed),
		// or every light when `allTransforms`, then, when `drawnChanged` (the scene's drawn transforms version changed), the
		// lights of the scene's interpolated set. A light is placed where the scene draws its entity (Scene::FindDrawnTransform,
		// after Scene::UpdateDrawnTransforms), else at its world transform. Then the transient lights
		// (TransientLightRegistry::Gather): records for new keys, updates of changed ones, freed records for keys that went.
		// Returns the number of records updated.
		uint32_t Sync(const Scene& scene, std::span<const entt::entity> transformChanges, bool allTransforms, bool drawnChanged);

		// Records below GetCapacity (free ones are not drawn); the lights the scene has, transient ones included.
		uint32_t GetCapacity() const { return static_cast<uint32_t>(m_Records.size()); }
		uint32_t GetCount() const { return m_Count; }
		// Where the scene is seen from, for the transient lights' cap (TransientLightRegistry::c_MaxLightsPerScene): the lights
		// whose reach is nearest it are kept, a light kept at the previous sync counting c_TransientKeepRatio nearer (so that two
		// lights near the cut do not trade places every frame). The first focus of a device frame (`frame`,
		// Renderer::GetFrameNumber) holds for its syncs: views of one scene in one frame do not take turns. Without a focus the
		// smallest keys are kept.
		void SetFocus(const glm::dvec3& position, uint64_t frame);
		static constexpr float c_TransientKeepRatio = 1.25f;
		// The transient lights' records (in GetCount), and how many the latest sync left out for the scene's cap (the first
		// time a sync leaves some out, it logs a warning).
		uint32_t GetTransientCount() const { return static_cast<uint32_t>(m_Transient.size()); }
		uint32_t GetDroppedTransientCount() const { return m_DroppedTransient; }
		// The record of a transient light's key, or c_InvalidIndex.
		uint32_t FindTransient(uint64_t key) const;
		// Which light a record is, the same as long as the light exists (local shadows keep their slots by it): its entity and
		// type, or its transient key. Distinct for every record in use.
		uint64_t GetShadowKey(uint32_t record) const;
		// The luminous intensity (luminance of color times intensity) local shadows rank a record's light by: its record's, or
		// a transient light's without its flicker (TransientLight::SteadyIntensity).
		float GetShadowRankLuminance(uint32_t record) const;
		std::span<const RenderData::LightRecord> GetRecords() const { return m_Records; }
		// The records of a type (RenderData::c_LightPoint, c_LightSpot or c_LightRect), drawn or not: the scene's entities with
		// that light component and a world transform, also the inactive ones and those without light.
		uint32_t GetTypeCount(uint32_t type) const { return type < RenderData::c_LightTypeCount ? m_TypeCounts[type] : 0u; }
		// The record of an entity's point (RenderData::c_LightPoint), spot or rect light, or c_InvalidIndex (transient lights
		// have no entity: null).
		uint32_t Find(entt::entity entity, uint32_t type) const;
		entt::entity GetEntity(uint32_t record) const { return m_Entities[record]; }
		uint32_t GetType(uint32_t record) const { return m_Types[record]; }
		// The records of drawn lights that cast shadows (SpotAngles.w is RenderData::c_LightRecordShadowed), in no particular
		// order, and a record's shadow settings (those of a record that casts none are the defaults).
		std::span<const uint32_t> GetShadowedRecords() const { return m_Shadowed; }
		const LightShadowSettings& GetShadowSettings(uint32_t record) const { return m_ShadowSettings[record]; }

		// Changes with every change of a record. Readers take it to read the changes after it later (GetChanges).
		uint64_t GetVersion() const { return m_Version; }
		// Appends the records that changed after version `sinceVersion` (a record may appear more than once). Returns false,
		// appending nothing, when more than c_MaxChanges changes happened since: then any record may have changed.
		bool GetChanges(uint64_t sinceVersion, std::vector<uint32_t>& outRecords) const;

		// Compares every component light's record with what the scene's components and drawn transforms give, and the
		// transient lights' with what they were given at the latest sync. Returns false with the first difference.
		bool Validate(const Scene& scene, std::string* outError) const;
	private:
		template<typename Component>
		void OnLightChanged(entt::registry& registry, entt::entity entity);
		template<typename Component>
		void OnLightDestroyed(entt::registry& registry, entt::entity entity);

		void Queue(entt::entity entity, uint32_t type);
		// Brings an entity's record of `type` up to date with the registry: created, updated or freed.
		bool UpdateRecord(const Scene& scene, entt::entity entity, uint32_t type);
		bool ComputeRecord(const Scene& scene, entt::entity entity, uint32_t type, RenderData::LightRecord& outRecord,
			LightShadowSettings& outShadow) const;
		void Free(entt::entity entity, uint32_t type);
		// A free record (reused or appended), without a light yet.
		uint32_t AllocateRecord();
		void ReleaseRecord(uint32_t record);
		// The transient lights of the scene's sources against their records.
		uint32_t SyncTransient(const Scene& scene);
		// Leaves c_MaxLightsPerScene of m_Gathered, nearest the focus (SetFocus), in key order.
		void CapTransient();
		static RenderData::LightRecord MakeTransientRecord(const TransientLight& light, LightShadowSettings& outShadow);
		// Keeps m_Shadowed in step with a record's SpotAngles.w.
		void UpdateShadowed(uint32_t record);
		void LogChange(uint32_t record);
		static size_t GetKey(entt::entity entity, uint32_t type);
	private:
		std::vector<RenderData::LightRecord> m_Records;
		std::vector<entt::entity> m_Entities;  // Per record (null: free)
		std::vector<uint32_t> m_Types;         // Per record
		std::vector<LightShadowSettings> m_ShadowSettings; // Per record
		std::vector<uint32_t> m_Shadowed;      // The records that cast shadows
		std::vector<uint32_t> m_ShadowedIndex; // Per record: its place in m_Shadowed, or c_InvalidIndex
		std::vector<uint32_t> m_FreeRecords;
		std::vector<uint32_t> m_ByKey;         // Per entity index and type (GetKey): its record
		std::vector<uint64_t> m_TransientKeys; // Per record: its transient light's key (0: none)
		std::vector<float> m_RankLuminance;    // Per record: a transient light's GetShadowRankLuminance
		// The transient lights' records by key (sorted), what they were given at the latest sync, and its scratch.
		std::vector<std::pair<uint64_t, uint32_t>> m_Transient;
		std::vector<TransientLight> m_TransientLights;
		std::vector<TransientLight> m_Gathered;
		std::vector<std::pair<uint64_t, uint32_t>> m_TransientScratch;
		struct TransientRank
		{
			float Distance = 0.0f; // From the focus to its reach, divided by c_TransientKeepRatio for a light kept
			uint32_t Index = 0;    // In m_Gathered (key order)
		};
		std::vector<TransientRank> m_TransientRanks;
		glm::dvec3 m_Focus = glm::dvec3(0.0);
		uint64_t m_FocusFrame = 0;
		bool m_HasFocus = false;
		uint32_t m_DroppedTransient = 0;
		bool m_WarnedDropped = false;
		uint32_t m_Count = 0;                  // Records in use, transient ones included
		std::array<uint32_t, RenderData::c_LightTypeCount> m_TypeCounts = {}; // Per type: its records

		// Entities whose light components were signaled since the last sync, each once per type.
		struct QueuedLight
		{
			entt::entity Entity;
			uint32_t Type = 0;
		};
		std::vector<QueuedLight> m_Queued;
		std::vector<uint8_t> m_QueuedKeys;     // Per GetKey: queued

		struct Change
		{
			uint64_t Version = 0;
			uint32_t Record = 0;
		};
		std::vector<Change> m_Changes;         // From m_ChangesStart on: the latest changes, at most c_MaxChanges
		size_t m_ChangesStart = 0;
		uint64_t m_ChangesFloor = 0;           // Readers from before this version read everything
		uint64_t m_Version = 0;
	};

}
