#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/PrefabOverrides.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class EditorAssetManager;
	class EditorContext;
	class Scene;

	namespace PrefabSyncUtils
	{

		// The entity snapshot ({"Entities": [...]}) of a prefab or model of the context's project as stored now: the prefab's
		// file, or what a save in flight writes into it (prefab.apply and its undo save in the background:
		// AssetEdit::ReadDocument), a model's imported document. Fails without a project, for other assets, for unreadable
		// data and while the edited scene's save writes the prefab from its snapshot (nothing to read yet).
		std::optional<nlohmann::json> ReadTemplate(const EditorContext& context, AssetHandle prefab, std::string* outError = nullptr);

	}

	// Keeps the prefab instances of the edited scene in step with their prefabs (EditorContext::Update, in edit mode): when a
	// prefab's file changes (a reimport, a change on disk, an undo of prefab.apply goes with its own instances), every
	// instance takes what changed except where it overrides it (PrefabOverrides::Propagate), in one undo step. prefab.apply updates the other instances itself and tells
	// the sync the new snapshot (SetBaseline), so they are not updated twice. A prefab that changed while the scene was
	// closed (applied from another scene, changed on disk) is caught up with once the scene is open, the first time the sync
	// looks at the prefab: instances whose recorded version of their part (PrefabInstances::MarkSynced) differs from the
	// prefab's and whose values still have the recorded hash take its values, in one undo step; modified ones are outdated
	// (IsOutdated). It also answers whether an instance is modified or outdated for the Hierarchy's marks, cached until the
	// edits or the prefab change. A scene the editor opens is caught up with at once (OnSceneOpened), before scene.open
	// answers, so that nothing that runs after the open sees instances that missed their prefab's changes.
	//
	// Comparing an instance serializes its entities, and finding the prefabs walks every link: work for an edit, not for every
	// frame of a run of edits (a gizmo drag records a step each frame). An edit after a pause is looked at at once; while
	// edits follow each other within c_SettleFrames frames, the marks and the watched prefabs stay as they were until the
	// edits pause.
	class PrefabSync
	{
	public:
		static constexpr uint64_t c_SettleFrames = 12;

		// Once per frame in edit mode while no scene is being opened (the edited scene is read-only then): looks at the source
		// revisions of the prefabs the scene's instances use (a few lookups; the set is found again only when links change or
		// edits pause) and updates instances of the ones that changed.
		void Update(EditorContext& context);
		// Once an opened scene replaced the edited one (EditorContext, in the frame it does): reads the template of every
		// prefab its instances use, one file each, and catches their instances up (CatchUp), so that commands in the frame of
		// the open (command scripts, pipelined requests) already see their values.
		void OnSceneOpened(EditorContext& context);
		// The snapshot instances of the prefab are compared with: its template when the sync last looked (read on first use).
		const nlohmann::json* GetBaseline(EditorContext& context, AssetHandle prefab);
		// One root's part of the baseline with its entities' places (PrefabOverrides::IndexedPart), extracted once per baseline:
		// what the override lists are kept against, edit after edit. Null when the baseline cannot be read.
		const PrefabOverrides::IndexedPart* GetBaselinePart(EditorContext& context, AssetHandle prefab, UUID templateRoot);
		// After the editor wrote a prefab (prefab.apply): instances were updated with it, so it is the baseline now.
		void SetBaseline(EditorContext& context, AssetHandle prefab, nlohmann::json snapshot);
		// Whether an instance root differs from its prefab as stored now (cached per root until the edits or the prefab change;
		// during a run of edits, as it was before them).
		bool IsModified(EditorContext& context, Entity root);
		// Whether an instance root was made from (or last took) another version of its part of the prefab than the one stored
		// now without taking the newer one (PrefabInstances::IsOutdated): applying it would write older values back. Cached
		// like IsModified.
		bool IsOutdated(EditorContext& context, Entity root);
		// Forgets every baseline and mark (another scene or project).
		void Reset();

		// What the sync knows of a scene set aside while another is edited (prefab edit mode parks the edited scene): its
		// baselines. Only Park makes one and only Resume reads it.
		struct ParkedState;
		// Takes what the sync knows of the edited scene out, as the scene is parked (the sync then starts afresh, Reset). The
		// baseline of `edited` (the prefab edited meanwhile) is read first if the sync has none yet: Resume propagates from it.
		Scope<ParkedState> Park(EditorContext& context, AssetHandle edited);
		// The parked scene is edited again: the sync knows it as it did, and its instances of prefabs that changed meanwhile take
		// the change except what they override (Propagate from the kept baseline, one undo step per prefab), reading only those
		// prefabs: `changed` (the prefab just edited, which may have been written without its revision moving yet) and those
		// whose source revision moved. Without a parked state, or without a baseline of `changed`, it catches up as when a scene
		// opens (OnSceneOpened).
		void Resume(EditorContext& context, Scope<ParkedState> parked, AssetHandle changed);

		// How many instances the sync updated after prefab changes (tests).
		uint64_t GetPropagationCount() const { return m_PropagationCount; }
		// How many instance roots the catch-up after a scene opened looked at (tests: once per instance and scene).
		uint64_t GetCatchUpCheckCount() const { return m_CatchUpCheckCount; }
		// How often an instance was compared for its mark, and the links walked for the watched prefabs (tests).
		uint64_t GetCompareCount() const { return m_CompareCount; }
		uint64_t GetWatchScanCount() const { return m_WatchScanCount; }
	private:
		struct Baseline
		{
			nlohmann::json Snapshot;
			uint64_t SourceRevision = 0;
			bool CaughtUp = false; // The scene's instances that missed changes of the prefab were looked at
			// The versions of the snapshot's parts, worked out once for all its instances (cleared with a new snapshot).
			PrefabInstances::PartVersionCache PartVersions;
			PrefabOverrides::IndexedPartCache Parts; // Its parts as the override lists are kept against (cleared with it)
		};
		struct ModifiedMark
		{
			uint64_t Changes = UINT64_MAX; // The undo history's change count and the baseline version it was worked out at
			uint64_t BaselineVersion = 0;
			bool Modified = false;
			bool Outdated = false;
		};

		// Updates the instances of a prefab whose file changed from the baseline to `snapshot`.
		void Propagate(EditorContext& context, AssetHandle prefab, const nlohmann::json& previous, const nlohmann::json& snapshot);
		// Updates the instances (`roots`, of the prefab) that missed a change of it while their scene was closed.
		void CatchUp(EditorContext& context, AssetHandle prefab, Baseline& baseline, const std::vector<Entity>& roots);
		// The baseline of a prefab, its template read on first use; null when it cannot be read.
		Baseline* FindBaseline(EditorContext& context, AssetHandle prefab);
		// An instance root whose Scale changes with an update (a model's import scale moving into its content).
		struct RootRescale
		{
			Entity Root;
			glm::vec3 Scale = glm::vec3(1.0f); // The root's new Scale
		};
		// In one undo step: the rescaled roots their new Scale, `replaced` roots the snapshot's values (Replace), and
		// `propagated` roots what changed from `previous` to `snapshot` except where they override it
		// (PrefabOverrides::Propagate; without `previous`, the instance as it is stands for it), tracking only what changed.
		void UpdateInstances(EditorContext& context, AssetHandle prefab, const std::vector<Entity>& replaced, const std::vector<Entity>& propagated,
			const nlohmann::json* previous, const nlohmann::json& snapshot, const std::vector<RootRescale>& rescaled);
		void Watch(EditorContext& context);
		// Whether the history's change count (`changes`) is part of a run of edits that has not paused yet.
		bool AreEditsContinuing(uint64_t changes) const;
	private:
		std::weak_ptr<Scene> m_Scene;
		const EditorAssetManager* m_Assets = nullptr;
		std::unordered_map<AssetHandle, Baseline> m_Baselines;
		std::vector<AssetHandle> m_Watched; // The prefabs the scene's instances use
		uint64_t m_WatchedChanges = UINT64_MAX; // The undo history's change count and the link count when they were found
		size_t m_WatchedLinks = SIZE_MAX;
		uint64_t m_BaselineVersion = 0;     // Changes with every baseline
		std::unordered_map<UUID, ModifiedMark> m_Marks;
		uint64_t m_PropagationCount = 0;
		uint64_t m_CatchUpCheckCount = 0;
		uint64_t m_CompareCount = 0;
		uint64_t m_WatchScanCount = 0;
		// Frames (Update calls), the change count Update saw last, and the frames of the last two changes it saw (0: none).
		uint64_t m_Frame = 0;
		uint64_t m_SeenChanges = UINT64_MAX;
		uint64_t m_LastChangeFrame = 0;
		uint64_t m_PreviousChangeFrame = 0;
	};

	struct PrefabSync::ParkedState
	{
		std::weak_ptr<Strata::Scene> Scene;
		std::unordered_map<AssetHandle, Baseline> Baselines;
	};

}
