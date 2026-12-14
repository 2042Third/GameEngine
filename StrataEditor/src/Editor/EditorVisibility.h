#pragma once

#include "Editor/SceneRaycast.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>
#include <Strata/Renderer/ProxyVisibility.h>
#include <Strata/Scene/Entity.h>

#include <entt/entity/entity.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Strata
{

	class Scene;

	// What every editor ray that knows no view leaves out: entities hidden for editing (placement, the 3D cursor, dropping
	// to the ground, surface snapping).
	inline SceneQueryFilter MakeHiddenFilter()
	{
		return SceneQueryFilter { ProxyVisibilityFilter { ProxyVisibilityBits::EditorHidden, 0 }, {} };
	}

	// What the editor leaves out of its Scene views for editing, never out of the game (Blender's H, local view and the
	// outliner's selectability): entities hidden in every Scene view, entities locked against picking in the views (still
	// drawn; the Hierarchy and the Inspector still select them), and per view (slot 1 to 4) a local view that shows only
	// what it isolates. Hiding, locking and isolating take an entity with its descendants. The hidden and locked sets are
	// the edited scene's, kept per scene asset in the project's editor state (EditorViewport::ToJson) and never in the
	// scene; local views end with the scene.
	//
	// The Scene views and their captures draw through GetViewFilter: Sync marks the active scene's entities with visibility
	// bits (RenderScene::SetVisibilityBits: ProxyVisibilityBits::EditorHidden, InLocalView(slot - 1)), which the renderer
	// honours in the view, its shadows and entity IDs, and the editor's rays and queries through the same filter
	// (MakeQueryFilter, which also leaves locked entities out). The Game view, game captures, thumbnails and games filter
	// nothing. Hidden lights still light and GI and reflection probes still see hidden things: only their shapes go. Owned by
	// EditorViewport. Main thread only.
	class EditorVisibility
	{
	public:
		static constexpr uint32_t c_Views = ProxyVisibilityBits::LocalViewCount;

		// Why Sync ended a view's local view (TakeLocalViewEnds): another scene came (the view's stored camera belongs to the
		// scene that went), or none of the entities it isolated is left in the edited scene (Blender leaves local view then).
		enum class LocalViewEnd : uint8_t
		{
			None = 0,
			SceneChanged,
			Emptied
		};

		// The edited scene's sets, sorted by UUID: what was hidden or locked itself (not the descendants that go with it).
		const std::vector<UUID>& GetHidden() const;
		const std::vector<UUID>& GetLocked() const;
		bool IsHidden(UUID entity) const;
		bool IsLocked(UUID entity) const;
		// Hides or shows, locks or unlocks the entities (invalid UUIDs and repeats are skipped). Returns those whose state
		// changed, in the order given.
		std::vector<UUID> SetHidden(std::span<const UUID> entities, bool hidden);
		std::vector<UUID> SetLocked(std::span<const UUID> entities, bool locked);
		// Shows every hidden entity (Alt+H): those that were hidden, sorted.
		std::vector<UUID> RevealAll();

		// View `slot`'s local view (1 to c_Views; others assert): the entities it isolates, sorted (empty: not in local view).
		bool IsLocalView(uint32_t slot) const;
		const std::vector<UUID>& GetLocalView(uint32_t slot) const;
		// Isolates the entities in view `slot` (invalid UUIDs are skipped; none ends the local view). False for an invalid
		// slot.
		bool SetLocalView(uint32_t slot, std::span<const UUID> entities);
		void ClearLocalViews();
		// The local views Sync ended since the last call, and why (index: slot - 1); the views' owner restores or drops the
		// cameras they stored.
		std::array<LocalViewEnd, c_Views> TakeLocalViewEnds() { return std::exchange(m_LocalViewEnds, {}); }

		// Changes whenever a set or a local view changes (UI caches, tests).
		uint64_t GetVersion() const { return m_Version; }

		// What view `slot` leaves out (its SceneRenderOptions::ExcludeProxyBits and RequireProxyBits): what is hidden, and
		// what its local view does not isolate. Every Scene view passes it, also while nothing is hidden (it then costs
		// nothing).
		ProxyVisibilityFilter GetViewFilter(uint32_t slot) const;
		// The view's filter with locked entities left out too (a predicate on the last Sync's marks): what picking, box
		// selection, placement rays, the 3D cursor and snapping pass to SceneQuery and SceneRaycast. `andExclude` (optional)
		// leaves out more (what is being placed). Valid while this object lives.
		SceneQueryFilter MakeQueryFilter(uint32_t slot, SceneQueryExclude andExclude = {}) const;

		// Whether an entity of the synced scene is hidden or locked, itself or with an ancestor (as of the last Sync).
		bool IsHiddenInScene(Entity entity) const;
		bool IsLockedInScene(Entity entity) const;
		// Entities of the synced scene hidden themselves or with an ancestor (what the Hierarchy's chip counts).
		uint32_t GetHiddenEntityCount() const { return m_HiddenEntityCount; }

		// Once per frame, before the views render: marks the active scene's entities when it, the edited scene asset, the
		// sets or its hierarchy changed (entities made again by undo or a prefab sync are marked again; a new active scene
		// first loses every mark). A scene asset saved under a new handle (Save As) keeps its sets; another scene ends the
		// local views. `editScene` is the edited scene (the active one is its running copy while playing).
		//
		// While editing with a view in local view, what is made in it joins it, as Blender adds what is made in a local view:
		// entities new since the last Sync that are selected (what duplicating, pasting, placing and creating select), with
		// those of their descendants that are new too, join the local view of `activeSlot` (the view the person works in) when
		// it is in one. A local view none of whose entities is left in the edited scene ends (TakeLocalViewEnds).
		void Sync(const Ref<Scene>& active, const Ref<Scene>& editScene, AssetHandle sceneHandle, std::span<const UUID> selection = {},
			uint32_t activeSlot = 0);
		// Forgets the entities of the edited scene's sets that `scene` does not have (deleted ones): when the scene closes or
		// the state is saved, never while it is edited (undo may bring them back), and never for a world, whose cells that are
		// not loaded hold entities `scene` does not have (EditorContext skips it there).
		void Prune(const Scene& scene, AssetHandle sceneHandle);
		// No sets, no local views, no marks (another project).
		void Reset();
		// The hidden and locked entities of an untitled scene (kept under no handle, which Sync drops when another scene comes):
		// prefab edit mode takes them out with the scene it parks and puts them back when the scene returns. A scene asset's
		// sets stay under its handle meanwhile.
		struct UntitledSets
		{
			std::vector<UUID> Hidden;
			std::vector<UUID> Locked;
		};
		UntitledSets TakeUntitledSets();
		void RestoreUntitledSets(UntitledSets sets);

		// {"<scene handle>": {"Hidden": [ids], "Locked": [ids]}} of the scene assets with any (an untitled scene's are not
		// kept). FromJson validates first and changes nothing on error.
		nlohmann::json ToJson() const;
		bool FromJson(const nlohmann::json& json, std::string* outError = nullptr);
	private:
		struct SceneSets
		{
			std::vector<UUID> Hidden;
			std::vector<UUID> Locked;
		};

		const SceneSets* FindSets() const;
		SceneSets& GetSets();
		void Changed() { m_Version++; }
		// Ends every local view, noting why.
		void EndLocalViews(LocalViewEnd reason);
		// Sync's upkeep of the local views while the edited scene is edited: what was made joins, emptied views end.
		void UpdateLocalViews(Scene& editScene, std::span<const UUID> selection, uint32_t activeSlot);
		// Marks the synced scene's entities again (RenderScene bits, the locked entities).
		void Mark(Scene& scene);
	private:
		std::map<AssetHandle, SceneSets> m_Scenes;
		AssetHandle m_SceneHandle = UUID::Null();
		std::array<std::vector<UUID>, c_Views> m_LocalViews;
		std::array<LocalViewEnd, c_Views> m_LocalViewEnds {};
		uint64_t m_Version = 1;

		// While a view is in local view: the edited scene's entities at its last hierarchy version (sorted), to find what is new.
		std::vector<UUID> m_KnownEntities;
		bool m_KnownValid = false;
		uint64_t m_KnownHierarchy = 0;

		// What the last Sync marked, and of which scene.
		std::weak_ptr<Scene> m_SyncedScene;
		const Scene* m_SyncedScenePointer = nullptr;
		std::weak_ptr<Scene> m_SyncedEditScene;
		uint64_t m_SyncedVersion = 0;
		uint64_t m_SyncedHierarchy = 0;
		std::vector<std::pair<entt::entity, uint32_t>> m_Marks; // Sorted by entity: the bits set on it
		std::vector<entt::entity> m_LockedEntities;             // Sorted
		uint32_t m_HiddenEntityCount = 0;
		// Mark's scratch, kept so that a game that changes its hierarchy every frame while something is hidden allocates nothing.
		std::vector<std::pair<entt::entity, uint32_t>> m_MarkScratch;
		std::vector<std::pair<entt::entity, uint32_t>> m_LockedScratch;
	};

}
