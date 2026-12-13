#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/UUID.h"
#include "Strata/Renderer/SceneRenderData.h"

#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class Scene;
	struct DecalComponent;

	// The decals of a scene (DecalComponent) as the forward pass projects them (RenderScene owns one and syncs it): a record per
	// decal that can draw (active, with a material, a finite transform and a box of some size), kept from component signals and
	// the scene's world transform changes like the light records, in drawing order: by SortOrder, then by the entity's ID, so
	// the decals that lie on top come last. Each record names its material's slot of the render scene, which the decal holds
	// while it has the record. A renderer takes the records in view each frame (SceneRenderer::CollectDecals) and compares
	// GetVersion to know when they changed. Main thread.
	// A sync costs what changed plus, when records come, go or change places in the order, one pass over the records: removed
	// records stay as holes (GetEntity null) until the next sync, and new or reordered ones are sorted among themselves and
	// merged in once, so loading or unloading thousands of decals (a scene, a world cell) never shifts the arrays per decal.
	class RenderDecals
	{
	public:
		static constexpr uint32_t c_InvalidIndex = ~0u;

		// The render scene's material slots, which records take and give back (RenderScene lends its own).
		class MaterialSlots
		{
		public:
			virtual ~MaterialSlots() = default;
			virtual uint32_t Acquire(AssetHandle material) = 0;
			virtual void Release(uint32_t slot) = 0;
		};

		// A decal's data from its world transform and component values (also what Validate compares with), and its bounding
		// sphere (xyz: world center, w: radius). False when it cannot draw: a transform or value that is not finite, or a box
		// of no volume.
		static bool MakeData(const glm::mat4& world, const DecalComponent& decal, uint32_t materialSlot, RenderData::DecalData& outData,
			glm::vec4& outBounds);
		// The texture coordinates per meter along the box's longer side (its X or Z), before the material's tiling: where a texel
		// spreads over the most pixels, which decides the level its textures stream (as the sparsest surfaces of a mesh do).
		static float GetTextureUnitsPerMeter(const RenderData::DecalData& data);
		// Whether a decal's data changes what it covers: some switch on (c_DecalAffects*) and an opacity above 0.
		static bool ChangesSurfaces(const RenderData::DecalData& data);
		// How much of a decal lies on a surface point, as the forward pass's decal forms weigh it before the material's alpha
		// (Include/Decals.slang): 0 outside its box, else its opacity times its normal, edge and distance fades. `normal` is
		// the surface's, facing the viewer; `distance` the point's from the camera. What picking in the editor compares.
		static float GetCoverage(const RenderData::DecalData& data, const glm::vec3& position, const glm::vec3& normal, float distance);
		// Whether decal `a` lies under decal `b` (draws before it): a lower SortOrder, then a lower entity ID.
		static bool LiesUnder(int32_t sortOrderA, UUID idA, int32_t sortOrderB, UUID idB);

		// Listens to the registry's decal components (the connections last as long as the registry: see RenderScene).
		void Connect(entt::registry& registry);
		// Queues every decal the registry has (a new render scene's first sync reads them).
		void QueueAll(const entt::registry& registry);

		// Gives back the slots of decals destroyed since the last sync, reads the queued decals, then the decals of
		// `transformChanges` (entities whose world transform or activity changed), or every decal when `allTransforms`, then,
		// when `drawnChanged`, those of the scene's interpolated set. A decal is placed where the scene draws its entity
		// (Scene::FindDrawnTransform), else at its world transform. Returns the number of records added, changed or removed.
		uint32_t Sync(const Scene& scene, std::span<const entt::entity> transformChanges, bool allTransforms, bool drawnChanged, MaterialSlots& slots);

		// The records, in drawing order (the lowest SortOrder first), and parallel to them their bounding spheres (xyz: world
		// center, w: radius), entities and material handles. A record whose decal was destroyed since the last sync is a hole
		// until then: its entity is entt::null (skip it), its data what it was.
		uint32_t GetCount() const { return static_cast<uint32_t>(m_Data.size()); }
		std::span<const RenderData::DecalData> GetData() const { return m_Data; }
		std::span<const glm::vec4> GetBounds() const { return m_Bounds; }
		entt::entity GetEntity(uint32_t record) const { return m_Entries[record].Entity; }
		AssetHandle GetMaterial(uint32_t record) const { return m_Entries[record].Material; }
		// The record of an entity's decal, or c_InvalidIndex (records move when decals before them come or go).
		uint32_t Find(entt::entity entity) const;
		// Changes with every change of a record (added, removed, moved in the order or changed).
		uint64_t GetVersion() const { return m_Version; }

		// Compares the records with what the scene's components and drawn transforms give (also their order and slots). Returns
		// false with the first difference.
		bool Validate(const Scene& scene, std::string* outError) const;
	private:
		struct Entry
		{
			entt::entity Entity;
			UUID ID;
			int32_t SortOrder = 0;
			AssetHandle Material = UUID::Null();
			uint32_t MaterialSlot = c_InvalidIndex;
		};

		// Where an entity's record is during a sync: among the ordered records, or among those added since (Pending).
		struct Location
		{
			uint32_t Index = c_InvalidIndex;
			bool Pending = false;

			bool IsValid() const { return Index != c_InvalidIndex; }
		};
		// m_ByEntityIndex's mark of a pending record (the rest of the value is its index among them).
		static constexpr uint32_t c_PendingBit = 0x80000000u;

		void OnDecalChanged(entt::registry& registry, entt::entity entity);
		void OnDecalDestroyed(entt::registry& registry, entt::entity entity);
		void Queue(entt::entity entity);
		Location Locate(entt::entity entity) const;
		// Brings an entity's record up to date with the registry: added, changed, moved or removed. True when it changed.
		bool UpdateRecord(const Scene& scene, entt::entity entity, MaterialSlots& slots);
		// What the entity's decal draws with now: false when it has no record (no component, inactive or unable to draw).
		bool ComputeRecord(const Scene& scene, entt::entity entity, Entry& outEntry, RenderData::DecalData& outData, glm::vec4& outBounds) const;
		// Turns the record at `location` into a hole (dropped at the end of the sync); its slot goes to m_ReleasedSlots.
		void Remove(const Location& location);
		// Adds a record among the pending ones (ordered and merged in at the end of the sync).
		void AddPending(const Entry& entry, const RenderData::DecalData& data, const glm::vec4& bounds);
		// Drops the holes and merges the pending records into the order, then renumbers m_ByEntityIndex: one pass.
		void Settle();
		static bool SortsBefore(const Entry& a, const Entry& b);
	private:
		std::vector<RenderData::DecalData> m_Data;
		std::vector<glm::vec4> m_Bounds;
		std::vector<Entry> m_Entries;
		uint32_t m_Holes = 0;                  // Records whose entity is entt::null (removed since the last sync)
		// Records added or moved in the order during a sync, unordered until Settle (Entity null: removed again meanwhile).
		std::vector<Entry> m_PendingEntries;
		std::vector<RenderData::DecalData> m_PendingData;
		std::vector<glm::vec4> m_PendingBounds;
		std::vector<uint32_t> m_PendingOrder;  // Settle's scratch: the pending records by drawing order
		std::vector<Entry> m_MergedEntries;    // Settle's scratch, swapped with the records
		std::vector<RenderData::DecalData> m_MergedData;
		std::vector<glm::vec4> m_MergedBounds;
		std::vector<uint32_t> m_ByEntityIndex; // Per entity index: its record, c_PendingBit | its pending index, or c_InvalidIndex
		std::vector<uint32_t> m_ReleasedSlots; // Slots of records removed, given back at the end of the (next) sync

		std::vector<entt::entity> m_Queued;
		std::vector<uint8_t> m_QueuedFlags;    // Per entity index: queued
		uint64_t m_Version = 0;
	};

}
