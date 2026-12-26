#include "Editor/PrefabSync.h"

#include "Editor/AssetEdit.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneEdit.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/PrefabOverrides.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace Strata
{

	namespace
	{

		// How close an instance root's Scale must be to a model's import scale to be taken for it (relative).
		constexpr float c_ImportScaleTolerance = 1.0e-5f;

		// The Scale of a template root in a snapshot (its Transform's), or nullopt when the snapshot lacks it.
		std::optional<glm::vec3> FindTemplateRootScale(const nlohmann::json& snapshot, UUID templateRoot)
		{
			const nlohmann::json* entities = JsonUtils::Find(snapshot, "Entities");
			if (!entities || !entities->is_array())
				return std::nullopt;
			for (const nlohmann::json& entity : *entities)
			{
				const nlohmann::json* id = JsonUtils::Find(entity, "ID");
				if (!id || UUIDFromJson(*id) != std::optional<UUID>(templateRoot))
					continue;
				const nlohmann::json* components = JsonUtils::Find(entity, "Components");
				const nlohmann::json* transform = components ? JsonUtils::Find(*components, "Transform") : nullptr;
				const nlohmann::json* scale = transform ? JsonUtils::Find(*transform, "Scale") : nullptr;
				if (!scale || !scale->is_array() || scale->size() != 3 || !(*scale)[0].is_number() || !(*scale)[1].is_number() || !(*scale)[2].is_number())
					return glm::vec3(1.0f); // The Transform's default
				return glm::vec3((*scale)[0].get<float>(), (*scale)[1].get<float>(), (*scale)[2].get<float>());
			}
			return std::nullopt;
		}

		bool IsNear(float value, float expected)
		{
			return std::abs(value - expected) <= c_ImportScaleTolerance * std::abs(expected);
		}

	}

	namespace PrefabSyncUtils
	{

		std::optional<nlohmann::json> ReadTemplate(const EditorContext& context, AssetHandle prefab, std::string* outError)
		{
			auto fail = [outError](std::string message) -> std::optional<nlohmann::json>
			{
				if (outError)
					*outError = std::move(message);
				return std::nullopt;
			};

			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return fail("No project is open");
			const AssetType type = assets->GetAssetType(prefab);
			const char* key = type == AssetType::Prefab ? "Prefab" : type == AssetType::Model ? "Model" : nullptr;
			if (!key)
				return fail(fmt::format("{} is no prefab or model of the project", prefab.ToString()));
			std::vector<uint8_t> data;
			std::string error;
			// A prefab is read as it is being saved (what a save in flight writes into its file), so that the sync never takes
			// the older file for a change, and not while the edited scene's save writes it from its snapshot. A model's file is
			// its import's source, which no save writes.
			if (type == AssetType::Prefab ? !AssetEdit::ReadDocument(context, prefab, data, &error) : !assets->ReadStoredData(prefab, data, &error))
				return fail(error);
			std::optional<nlohmann::json> document = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), &error);
			const nlohmann::json* snapshot = document ? JsonUtils::Find(*document, key) : nullptr;
			const nlohmann::json* entities = snapshot ? JsonUtils::Find(*snapshot, "Entities") : nullptr;
			if (!entities || !entities->is_array())
				return fail(fmt::format("The {} cannot be read: {}", AssetTypeToString(type), error.empty() ? std::string("it has no entity list") : error));
			return *snapshot;
		}

	}

	void PrefabSync::Reset()
	{
		m_Baselines.clear();
		m_Watched.clear();
		m_WatchedChanges = UINT64_MAX;
		m_WatchedLinks = SIZE_MAX;
		m_Marks.clear();
		m_BaselineVersion++;
	}

	Scope<PrefabSync::ParkedState> PrefabSync::Park(EditorContext& context, AssetHandle edited)
	{
		// What the sync knows is of the edited scene (Update has not looked at a scene that just replaced another yet).
		if (m_Scene.lock() != context.GetEditScene())
		{
			Reset();
			m_Scene = context.GetEditScene();
			m_Assets = context.GetAssetManager();
		}
		FindBaseline(context, edited);
		Scope<ParkedState> parked = CreateScope<ParkedState>();
		parked->Scene = m_Scene;
		parked->Baselines = std::move(m_Baselines);
		Reset();
		m_Scene.reset();
		return parked;
	}

	void PrefabSync::Resume(EditorContext& context, Scope<ParkedState> parked, AssetHandle changed)
	{
		const Ref<Scene>& scene = context.GetEditScene();
		EditorAssetManager* assets = context.GetAssetManager();
		if (!parked || !assets || !scene || parked->Scene.lock() != scene || !parked->Baselines.contains(changed))
		{
			OnSceneOpened(context);
			return;
		}
		Reset();
		m_Scene = scene;
		m_Assets = assets;
		m_Baselines = std::move(parked->Baselines);
		Watch(context);
		for (auto& [prefab, baseline] : m_Baselines)
		{
			const uint64_t revision = assets->GetSourceRevisions(prefab).Current;
			if (revision == 0 || (prefab != changed && revision == baseline.SourceRevision))
				continue;
			baseline.SourceRevision = revision;
			std::string error;
			std::optional<nlohmann::json> snapshot = PrefabSyncUtils::ReadTemplate(context, prefab, &error);
			if (!snapshot)
			{
				ST_WARN("The prefab {} changed but cannot be read, so its instances keep their values: {}", prefab.ToString(), error);
				continue;
			}
			if (*snapshot == baseline.Snapshot)
				continue;
			nlohmann::json previous = std::move(baseline.Snapshot);
			baseline.Snapshot = *snapshot;
			baseline.PartVersions.Clear();
			baseline.Parts.Clear();
			m_BaselineVersion++;
			if (!previous.is_null())
				Propagate(context, prefab, previous, *snapshot);
		}
	}

	bool PrefabSync::AreEditsContinuing(uint64_t changes) const
	{
		// A change Update has not seen yet (made in this frame) continues a run when the last change it saw was recent.
		if (changes != m_SeenChanges)
			return m_LastChangeFrame != 0 && m_Frame - m_LastChangeFrame < c_SettleFrames;
		return m_PreviousChangeFrame != 0 && m_LastChangeFrame - m_PreviousChangeFrame < c_SettleFrames && m_Frame - m_LastChangeFrame < c_SettleFrames;
	}

	void PrefabSync::Watch(EditorContext& context)
	{
		Scene& scene = *context.GetEditScene();
		const auto* links = std::as_const(scene.GetRegistry()).storage<PrefabInstanceComponent>();
		const size_t linkCount = links ? links->size() : 0;
		const uint64_t changes = context.GetUndoStack().GetVersion();
		// Links that come or go are found at once; edits that may have replaced links once they pause.
		if (linkCount == m_WatchedLinks && (changes == m_WatchedChanges || AreEditsContinuing(changes)))
			return;
		m_WatchScanCount++;
		m_WatchedChanges = changes;
		m_WatchedLinks = linkCount;
		std::set<AssetHandle> prefabs;
		if (links)
		{
			for (const PrefabInstanceComponent& link : *links)
				prefabs.insert(link.Prefab);
		}
		m_Watched.assign(prefabs.begin(), prefabs.end());
	}

	void PrefabSync::Update(EditorContext& context)
	{
		// The frames of the history's changes, for AreEditsContinuing (the first count seen is no change).
		m_Frame++;
		const uint64_t changes = context.GetUndoStack().GetVersion();
		if (changes != m_SeenChanges)
		{
			if (m_SeenChanges != UINT64_MAX)
			{
				m_PreviousChangeFrame = m_LastChangeFrame;
				m_LastChangeFrame = m_Frame;
			}
			m_SeenChanges = changes;
		}

		EditorAssetManager* assets = context.GetAssetManager();
		const Ref<Scene>& scene = context.GetEditScene();
		if (!assets || !scene)
		{
			if (m_Assets)
				Reset();
			m_Assets = nullptr;
			return;
		}
		if (m_Scene.lock() != scene || m_Assets != assets)
		{
			Reset();
			m_Scene = scene;
			m_Assets = assets;
		}
		Watch(context);

		bool readOne = false;
		for (const AssetHandle prefab : m_Watched)
		{
			const uint64_t revision = assets->GetSourceRevisions(prefab).Current;
			if (revision == 0)
				continue; // No asset of the project (deleted, a built-in)
			auto found = m_Baselines.find(prefab);
			if (found == m_Baselines.end())
			{
				// The template instances are compared with when the prefab changes, read before it does (one per frame).
				if (readOne)
					continue;
				readOne = true;
				std::optional<nlohmann::json> snapshot = PrefabSyncUtils::ReadTemplate(context, prefab);
				found = m_Baselines.emplace(prefab, Baseline { snapshot ? std::move(*snapshot) : nlohmann::json(), revision }).first;
			}
			// Once per prefab and scene, with the first look at it: instances that missed a change of it while their scene was
			// closed.
			if (!found->second.CaughtUp)
			{
				found->second.CaughtUp = true;
				if (!found->second.Snapshot.is_null())
					CatchUp(context, prefab, found->second, PrefabInstances::FindInstanceRoots(*scene, prefab));
			}
			if (found->second.SourceRevision == revision)
				continue;
			found->second.SourceRevision = revision;
			std::string error;
			std::optional<nlohmann::json> snapshot = PrefabSyncUtils::ReadTemplate(context, prefab, &error);
			if (!snapshot)
			{
				ST_WARN("The prefab {} changed but cannot be read, so its instances keep their values: {}", prefab.ToString(), error);
				continue;
			}
			// The editor's own writes (prefab.apply and its undo) set the baseline before the file's revision follows.
			if (*snapshot == found->second.Snapshot)
				continue;
			nlohmann::json previous = std::move(found->second.Snapshot);
			found->second.Snapshot = *snapshot;
			found->second.PartVersions.Clear();
			found->second.Parts.Clear();
			m_BaselineVersion++;
			if (!previous.is_null())
				Propagate(context, prefab, previous, *snapshot);
		}
	}

	void PrefabSync::OnSceneOpened(EditorContext& context)
	{
		Reset();
		EditorAssetManager* assets = context.GetAssetManager();
		const Ref<Scene>& scene = context.GetEditScene();
		m_Scene = scene;
		m_Assets = assets;
		if (!assets || !scene)
			return;
		Watch(context);
		// Every prefab at once rather than one per frame (Update): bounded by the prefabs the scene uses, in the frame that
		// swaps the scene in anyway. The instance roots of all of them are found in one pass over the links.
		const std::unordered_map<AssetHandle, std::vector<UUID>> rootsByPrefab = PrefabInstances::FindInstanceRootsByPrefab(*scene);
		for (const AssetHandle prefab : m_Watched)
		{
			const uint64_t revision = assets->GetSourceRevisions(prefab).Current;
			if (revision == 0)
				continue; // No asset of the project (deleted, a built-in)
			std::optional<nlohmann::json> snapshot = PrefabSyncUtils::ReadTemplate(context, prefab);
			Baseline& baseline = m_Baselines.insert_or_assign(prefab, Baseline { snapshot ? std::move(*snapshot) : nlohmann::json(), revision }).first->second;
			baseline.CaughtUp = true;
			const auto found = rootsByPrefab.find(prefab);
			if (baseline.Snapshot.is_null() || found == rootsByPrefab.end())
				continue;
			// Resolved now: updating the instances of a prefab before may have removed some (instances nested in its instances).
			std::vector<Entity> roots;
			roots.reserve(found->second.size());
			for (const UUID id : found->second)
			{
				const Entity root = scene->GetEntityByUUID(id);
				if (root && PrefabInstances::IsInstanceRoot(root) && PrefabInstances::GetPrefab(root) == prefab)
					roots.push_back(root);
			}
			CatchUp(context, prefab, baseline, roots);
		}
	}

	void PrefabSync::Propagate(EditorContext& context, AssetHandle prefab, const nlohmann::json& previous, const nlohmann::json& snapshot)
	{
		Scene& scene = *context.GetEditScene();
		// A model whose root Scale changed from a to b (an import made before the import scale was baked into the content, or
		// a document someone wrote): every instance root's Scale is multiplied by b / a per axis, so that instances keep the
		// size the model gives them now instead of taking the scale twice.
		const bool model = context.GetAssetManager()->GetAssetType(prefab) == AssetType::Model;
		const std::vector<Entity> roots = PrefabInstances::FindInstanceRoots(scene, prefab);
		std::vector<RootRescale> rescaled;
		for (const Entity root : roots)
		{
			if (!model)
				continue;
			const UUID templateRoot = root.GetComponent<PrefabInstanceComponent>().PrefabEntityID;
			const std::optional<glm::vec3> before = FindTemplateRootScale(previous, templateRoot);
			const std::optional<glm::vec3> after = FindTemplateRootScale(snapshot, templateRoot);
			if (!before || !after || *before == *after || before->x == 0.0f || before->y == 0.0f || before->z == 0.0f)
				continue;
			rescaled.push_back(RootRescale { root, root.GetComponent<TransformComponent>().Scale * (*after / *before) });
		}
		// Every instance takes what changed, except where it overrides it.
		UpdateInstances(context, prefab, {}, roots, &previous, snapshot, rescaled);
	}

	void PrefabSync::UpdateInstances(EditorContext& context, AssetHandle prefab, const std::vector<Entity>& replaced, const std::vector<Entity>& propagated,
		const nlohmann::json* previous, const nlohmann::json& snapshot, const std::vector<RootRescale>& rescaled)
	{
		if (replaced.empty() && propagated.empty() && rescaled.empty())
			return;
		Scene& scene = *context.GetEditScene();
		const std::optional<AssetMetadata> metadata = context.GetAssetManager()->GetMetadata(prefab);
		const bool model = metadata && metadata->Type == AssetType::Model;
		SceneEditTransaction transaction(scene, fmt::format("Update Instances of {}", metadata ? metadata->Name : prefab.ToString()), {});
		for (const Entity root : replaced)
			transaction.TrackSubtree(root.GetUUID());
		// The roots' Scale first: Replace keeps a root's transform.
		bool rescaledAny = false;
		for (const RootRescale& rescale : rescaled)
		{
			Entity root = scene.GetEntityByUUID(rescale.Root.GetUUID());
			if (!root)
				continue;
			rescaledAny = true;
			transaction.Track(root.GetUUID());
			root.GetComponent<TransformComponent>().Scale = rescale.Scale;
			root.MarkModified<TransformComponent>();
		}
		const uint64_t propagationsBefore = m_PropagationCount;
		// Replaced instances whose values came out as they were (their content hash is the one they last took): the version
		// and hash they took, and the ones they had.
		struct UnchangedInstance
		{
			UUID Root;
			uint64_t PrefabVersion = 0;
			uint64_t SyncedHash = 0;
			uint64_t PreviousVersion = 0;
			uint64_t PreviousHash = 0;
		};
		std::vector<UnchangedInstance> unchanged;
		for (const Entity root : replaced)
		{
			const UUID id = root.GetUUID();
			std::vector<UUID> created;
			std::string error;
			const Entity current = scene.GetEntityByUUID(id);
			const uint64_t previousVersion = current ? current.GetComponent<PrefabInstanceComponent>().PrefabVersion : 0;
			const uint64_t previousHash = current ? current.GetComponent<PrefabInstanceComponent>().SyncedHash : 0;
			if (!current || !PrefabInstances::Replace(scene, current, snapshot, &created, &error))
			{
				ST_WARN("An instance of {} could not take its new values: {}", metadata ? metadata->Path : prefab.ToString(), error);
				continue;
			}
			for (const UUID entity : created)
				transaction.TrackCreated(entity);
			// Replaced instances are unmodified since their last sync (CatchUp), so their content hash then (SyncedHash) is
			// their values before Replace, and the one Replace gave them is their values now: equal hashes, nothing changed.
			const Entity after = scene.GetEntityByUUID(id);
			const PrefabInstanceComponent* replacedLink = after ? after.TryGetComponent<PrefabInstanceComponent>() : nullptr;
			if (replacedLink && created.empty() && previousHash != 0 && replacedLink->SyncedHash == previousHash)
			{
				unchanged.push_back({ id, replacedLink->PrefabVersion, replacedLink->SyncedHash, previousVersion, previousHash });
				continue;
			}
			m_PropagationCount++;
		}
		// Instances of one prefab mostly share a few parts: each is extracted and hashed once.
		PrefabOverrides::PartChangeCache parts(previous, snapshot);
		size_t movedApart = 0; // Parts of a model that hang elsewhere in the scene than in its new file, in a catch-up
		for (const Entity instance : propagated)
		{
			const Entity root = scene.GetEntityByUUID(instance.GetUUID());
			if (!root)
				continue;
			const UUID templateRoot = root.GetComponent<PrefabInstanceComponent>().PrefabEntityID;
			const PrefabOverrides::PartChangeCache::Parts& part = parts.Get(templateRoot);
			// Without the previous snapshot (a catch-up), the instance as it is stands for it: what differs from the new part
			// and is not overridden takes the new values.
			std::unordered_map<UUID, UUID> ids;
			const nlohmann::json instancePart = previous ? nlohmann::json() : PrefabInstances::MakeTemplate(scene, root, nullptr, nullptr, ids);
			// Nor does it say who moved an entity below another parent, the prefab or the instance: it stays where it is, except in a
			// model whose ids name other parts than before (exported over by a version that numbered them by the file's order).
			const bool moveEntities = previous || (model && PrefabOverrides::IsRenumbered(instancePart, part.Next, root.GetComponent<PrefabInstanceComponent>().Overrides));
			if (!moveEntities && model)
				movedApart += PrefabOverrides::CountMoved(instancePart, part.Next);
			PrefabOverrides::PropagateResult result;
			std::string error;
			if (!PrefabOverrides::Propagate(scene, root, previous ? part.Previous : instancePart, part.Next, result,
				[&transaction](UUID id) { transaction.Track(id); }, &error, moveEntities))
			{
				ST_WARN("An instance of {} could not take its new values: {}", metadata ? metadata->Path : prefab.ToString(), error);
				continue;
			}
			for (const UUID entity : result.Created)
				transaction.TrackCreated(entity);
			// It took this version of the prefab (its overrides aside): not outdated. An instance whose values the change does
			// not reach (its overrides shield it, or the prefab's document only gained a property at the value the instance
			// has, as when a component gains a field) takes the version without an undo step: recording the bookkeeping alone
			// would mark a scene changed that its person never edited, each time it opens.
			const bool changed = !result.Changed.empty() || !result.Created.empty();
			if (changed)
				transaction.Track(root.GetUUID());
			PrefabInstances::MarkSynced(root, part.NextVersion, result.ContentHash);
			if (changed)
				m_PropagationCount++;
		}
		if (movedApart > 0)
		{
			ST_WARN("{} changed while the scene was closed, and {} of its parts in this scene {} below another part than in the file. They stay there, "
				"in case you moved them: Revert All in the Inspector puts them where the file has them", metadata->Path, movedApart,
				movedApart == 1 ? "hangs" : "hang");
		}
		// A prefab version that reaches none of the replaced instances' values (a document that gained or lost a field they
		// hold at that value, as when a newer editor imports a model again) would record a step of the links' bookkeeping alone,
		// marking the scene changed each time it opens. When nothing else changes, they keep their old version within the step,
		// which then records nothing, and take the new one after it. When the step records anyway (another instance changed, a
		// root was rescaled, or Replace changed what the hash leaves out, such as the order of children), they take it within
		// the step, so that redoing it gives it back.
		bool syncAfterCommit = false;
		if (!unchanged.empty() && m_PropagationCount == propagationsBefore && !rescaledAny)
		{
			for (const UnchangedInstance& instance : unchanged)
				PrefabInstances::MarkSynced(scene.GetEntityByUUID(instance.Root), instance.PreviousVersion, instance.PreviousHash);
			syncAfterCommit = !transaction.HasChanges();
			if (!syncAfterCommit)
			{
				for (const UnchangedInstance& instance : unchanged)
					PrefabInstances::MarkSynced(scene.GetEntityByUUID(instance.Root), instance.PrefabVersion, instance.SyncedHash);
			}
		}
		// Every list is current: Replace remakes an instance with its prefab's values (and no list), Propagate works it out, and a
		// rescaled root's transform is its own, never an override.
		context.CommitEdit(transaction, EditorContext::OverrideUpkeep::Current);
		if (syncAfterCommit)
		{
			for (const UnchangedInstance& instance : unchanged)
				PrefabInstances::MarkSynced(scene.GetEntityByUUID(instance.Root), instance.PrefabVersion, instance.SyncedHash);
		}
		context.PruneSelection();
	}

	void PrefabSync::CatchUp(EditorContext& context, AssetHandle prefab, Baseline& baseline, const std::vector<Entity>& roots)
	{
		// An instance whose part of the prefab is another version than the one it last took (MarkSynced), and whose values
		// are still the ones it had then, missed the prefab's change; one modified since keeps its values (IsOutdated says so).
		// Each part's version is worked out once, however many instances there are; an instance's values are hashed only when
		// its version is out of date.
		Scene& scene = *context.GetEditScene();
		// Without the previous snapshot, a model instance placed before the import scale was baked into the content is known by
		// its root: outdated, with the model's import Scale setting as its Scale while the new template root has Scale 1. It
		// gets Scale 1, or it would take the scale twice.
		EditorAssetManager& assets = *context.GetAssetManager();
		std::optional<float> importScale;
		if (assets.GetAssetType(prefab) == AssetType::Model)
		{
			const nlohmann::json settings = assets.GetImportSettings(prefab);
			const nlohmann::json* scale = JsonUtils::Find(settings, "Scale");
			if (scale && scale->is_number() && scale->get<float>() > 0.0f && scale->get<float>() != 1.0f)
				importScale = scale->get<float>();
		}
		std::vector<Entity> missed;
		std::vector<Entity> overridden;
		std::vector<RootRescale> rescaled;
		for (const Entity root : roots)
		{
			m_CatchUpCheckCount++;
			if (!PrefabInstances::IsOutdated(root, baseline.Snapshot, baseline.PartVersions))
				continue;
			// An instance whose overrides are known takes the new version except them; one without a list takes it only
			// when unmodified since it last synced.
			if (!root.GetComponent<PrefabInstanceComponent>().Overrides.empty())
				overridden.push_back(root);
			else if (PrefabInstances::IsUnchangedSinceSync(scene, root))
				missed.push_back(root);
			if (!importScale)
				continue;
			const glm::vec3 scale = root.GetComponent<TransformComponent>().Scale;
			const std::optional<glm::vec3> templateScale = FindTemplateRootScale(baseline.Snapshot, root.GetComponent<PrefabInstanceComponent>().PrefabEntityID);
			if (templateScale == std::optional<glm::vec3>(glm::vec3(1.0f)) && IsNear(scale.x, *importScale) && IsNear(scale.y, *importScale) && IsNear(scale.z, *importScale))
				rescaled.push_back(RootRescale { root, glm::vec3(1.0f) });
		}
		if (!rescaled.empty())
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(prefab);
			ST_INFO("{} instance{} of {} kept {} size: the import scale is now part of the model", rescaled.size(), rescaled.size() == 1 ? "" : "s",
				metadata ? metadata->Name : prefab.ToString(), rescaled.size() == 1 ? "its" : "their");
		}
		UpdateInstances(context, prefab, missed, overridden, nullptr, baseline.Snapshot, rescaled);
	}

	PrefabSync::Baseline* PrefabSync::FindBaseline(EditorContext& context, AssetHandle prefab)
	{
		auto found = m_Baselines.find(prefab);
		if (found == m_Baselines.end())
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return nullptr;
			std::optional<nlohmann::json> snapshot = PrefabSyncUtils::ReadTemplate(context, prefab);
			if (!snapshot)
				return nullptr;
			found = m_Baselines.emplace(prefab, Baseline { std::move(*snapshot), assets->GetSourceRevisions(prefab).Current }).first;
		}
		return found->second.Snapshot.is_null() ? nullptr : &found->second;
	}

	const nlohmann::json* PrefabSync::GetBaseline(EditorContext& context, AssetHandle prefab)
	{
		const Baseline* baseline = FindBaseline(context, prefab);
		return baseline ? &baseline->Snapshot : nullptr;
	}

	const PrefabOverrides::IndexedPart* PrefabSync::GetBaselinePart(EditorContext& context, AssetHandle prefab, UUID templateRoot)
	{
		Baseline* baseline = FindBaseline(context, prefab);
		return baseline ? &baseline->Parts.Get(baseline->Snapshot, templateRoot) : nullptr;
	}

	void PrefabSync::SetBaseline(EditorContext& context, AssetHandle prefab, nlohmann::json snapshot)
	{
		EditorAssetManager* assets = context.GetAssetManager();
		const auto found = m_Baselines.find(prefab);
		const bool caughtUp = found != m_Baselines.end() && found->second.CaughtUp;
		m_Baselines[prefab] = Baseline { std::move(snapshot), assets ? assets->GetSourceRevisions(prefab).Current : 0, caughtUp };
		m_BaselineVersion++;
	}

	bool PrefabSync::IsModified(EditorContext& context, Entity root)
	{
		if (!root || !PrefabInstances::IsInstanceRoot(root))
			return false;
		// Edits and baselines both change what an instance is compared with. A new baseline renews the mark at once; edits do
		// once they pause (a mark worked out before a run of edits stays during it).
		const uint64_t changes = context.GetUndoStack().GetVersion();
		auto [it, added] = m_Marks.try_emplace(root.GetUUID());
		ModifiedMark& mark = it->second;
		if (!added && mark.BaselineVersion == m_BaselineVersion && (mark.Changes == changes || AreEditsContinuing(changes)))
			return mark.Modified;
		Baseline* baseline = FindBaseline(context, PrefabInstances::GetPrefab(root));
		// The instance's override list says so; only instances without one (scenes from before, unmodified ones) are compared.
		if (!root.GetComponent<PrefabInstanceComponent>().Overrides.empty())
		{
			mark.Modified = true;
		}
		else
		{
			m_CompareCount++;
			mark.Modified = baseline && !PrefabInstances::Compare(*root.GetScene(), root, baseline->Snapshot).IsEmpty();
		}
		mark.Outdated = baseline && PrefabInstances::IsOutdated(root, baseline->Snapshot, baseline->PartVersions);
		mark.Changes = changes;
		mark.BaselineVersion = m_BaselineVersion;
		return mark.Modified;
	}

	bool PrefabSync::IsOutdated(EditorContext& context, Entity root)
	{
		if (!root || !PrefabInstances::IsInstanceRoot(root))
			return false;
		IsModified(context, root);
		return m_Marks.at(root.GetUUID()).Outdated;
	}

}
