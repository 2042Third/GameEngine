#include "Editor/PrefabEditMode.h"

#include "Editor/BakedProbeFiles.h"
#include "Editor/CommandJournal.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Assert.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Scene/EntitySink.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/SceneDocumentReader.h>
#include <Strata/Scene/SceneWorkBudget.h>

#include <chrono>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// The instances a refused prefab save names (the rest are counted).
		constexpr size_t c_MaxNamedNestedInstances = 3;

	}

	Ref<Scene> EditorContext::GetParkedScene() const
	{
		return m_ParkedScene ? m_ParkedScene->Scene : nullptr;
	}

	AssetHandle EditorContext::GetParkedSceneHandle() const
	{
		return m_ParkedScene ? m_ParkedScene->Handle : UUID::Null();
	}

	bool EditorContext::IsParkedSceneModified() const
	{
		return m_ParkedScene && m_ParkedScene->Modified;
	}

	bool EditorContext::IsOpenScene(AssetHandle handle) const
	{
		return handle.IsValid() && (handle == m_SceneHandle || handle == GetParkedSceneHandle());
	}

	bool EditorContext::CheckNoPrefabLoad(std::string* outError) const
	{
		if (!m_PrefabLoad)
			return true;
		if (outError)
		{
			*outError = fmt::format("The prefab '{}' is being opened in prefab edit mode (scene.loadStatus): save the scene it sets aside before "
				"prefab.edit or once you are back (prefab.endEdit), and the prefab once it is open", m_PrefabLoad->Name);
		}
		return false;
	}

	bool EditorContext::CheckPrefabWritable(std::string* outError) const
	{
		const std::string& name = m_EditScene->GetName();
		// Instantiating a prefab without entities fails, and its instances would lose theirs.
		if (m_EditScene->GetEntityCount() == 0)
		{
			if (outError)
			{
				*outError = fmt::format("The prefab '{}' has no entities, and a prefab needs at least one: undo the deletions (edit.undo), or go back "
					"(prefab.endEdit) and delete the prefab file (asset.delete)", name);
			}
			return false;
		}
		const std::unordered_map<AssetHandle, std::vector<UUID>> instances = PrefabInstances::FindInstanceRootsByPrefab(*m_EditScene);
		if (instances.empty())
			return true;
		std::string names;
		size_t count = 0;
		for (const auto& [placed, roots] : instances)
		{
			for (const UUID root : roots)
			{
				if (count++ < c_MaxNamedNestedInstances)
					names += fmt::format("{}'{}'", names.empty() ? "" : ", ", m_EditScene->GetEntityByUUID(root).GetName());
			}
		}
		if (count > c_MaxNamedNestedInstances)
			names += fmt::format(" and {} more", count - c_MaxNamedNestedInstances);
		if (outError)
		{
			*outError = fmt::format("The prefab '{}' holds instances of other prefabs or models ({}), which a prefab cannot store: prefabs do not nest yet. "
				"Unpack them first (prefab.unpack, or Unpack in the Hierarchy's menu), then save", name, names);
		}
		return false;
	}

	bool EditorContext::BeginEditPrefab(AssetHandle prefab, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};

		if (!m_AssetManager)
			return fail("No project is open");
		if (IsPlaying())
			return fail("Stop play mode first (play.stop): prefab edit mode replaces the edited scene");
		if (m_UndoStack.IsGrouping())
			return fail("Prefab edit mode cannot begin inside a batch of steps (editor.batch)");
		const std::optional<AssetMetadata> metadata = m_AssetManager->GetMetadata(prefab);
		if (!metadata || metadata->Type == AssetType::None)
			return fail(fmt::format("{} is no asset of the project", prefab.ToString()));
		if (metadata->Type == AssetType::Model)
		{
			return fail(fmt::format("'{}' is an imported model: its content comes from its file, so it cannot be edited here. Change the source "
				"file and reimport it, or make a prefab of an instance (prefab.create) and edit that", metadata->Path));
		}
		if (metadata->Type != AssetType::Prefab)
			return fail(fmt::format("'{}' is a {} asset, not a prefab", metadata->Path, AssetTypeToString(metadata->Type)));
		if (metadata->IsBuiltin() || metadata->IsSubAsset())
			return fail(fmt::format("'{}' is not a prefab file of the project", metadata->Path));

		// A load under way is replaced, as BeginOpenScene replaces one.
		CancelSceneLoad();
		m_PrefabLoad = CreateScope<PrefabLoad>();
		m_PrefabLoad->Prefab = prefab;
		// Its file's name ("Lamp" of Prefabs/Lamp.stprefab), as scenes are named after theirs.
		m_PrefabLoad->Name = metadata->Name.empty() ? FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).stem()) : metadata->Name;
		m_PrefabLoad->Prepare = GetScenePreparation(true);
		m_PrefabLoad->RequestedBy = m_Journal->GetOutermostRunningId();
		m_SceneLoadStatus = EditorSceneLoadStatus();
		m_SceneLoadStatus.ID = m_NextSceneLoadID++;
		m_SceneLoadStatus.Scene = prefab;
		m_SceneLoadStatus.Prefab = true;
		m_SceneLoadStatus.State = SceneLoadState::LoadingScene;
		m_SceneLoadStatus.Started = std::chrono::steady_clock::now();
		StartPrefabRead();
		return true;
	}

	void EditorContext::StartPrefabRead()
	{
		PrefabLoad& load = *m_PrefabLoad;
		if (load.Reading)
			load.Reading->Cancelled = true;
		load.Revision = m_AssetManager->GetSourceRevisions(load.Prefab).Current;
		Ref<PrefabLoad::Read> read = CreateRef<PrefabLoad::Read>();
		load.Reading = read;
		JobSystem::SubmitIO([read, file = m_AssetManager->GetAbsolutePath(load.Prefab), name = load.Name]()
		{
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(file);
			if (!bytes)
			{
				read->Error = fmt::format("The prefab file '{}' could not be read", FileSystem::ToUTF8(file));
				read->Done.store(true, std::memory_order_release);
				return;
			}
			// The prefab's entities keep their IDs, which its instances name (PrefabInstanceComponent::PrefabEntityID).
			Ref<Scene> scene = CreateRef<Scene>();
			std::vector<std::string> warnings;
			SceneBuilder builder(*scene, &warnings);
			SceneReadOptions options;
			options.IsCancelled = [read]() { return read->Cancelled.load(std::memory_order_relaxed); };
			std::string error;
			const std::string_view text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
			if (!SceneDocumentReader::Read(text, SceneDocumentKind::Prefab, builder, options, nullptr, &error))
			{
				read->Error = fmt::format("The prefab '{}' cannot be read: {}", FileSystem::ToUTF8(file), error);
			}
			else
			{
				// A prefab document names no scene: the edited scene takes the prefab's name.
				scene->SetName(name);
				for (const std::string& warning : warnings)
					ST_WARN("Prefab '{}': {}", name, warning);
				read->Scene = std::move(scene);
			}
			read->Done.store(true, std::memory_order_release);
		});
	}

	void EditorContext::UpdatePrefabLoad(SceneWorkBudget* budget)
	{
		PrefabLoad& load = *m_PrefabLoad;
		auto finish = [this](SceneLoadState state, std::string error)
		{
			m_SceneLoadStatus.State = state;
			m_SceneLoadStatus.Error = std::move(error);
			m_SceneLoadStatus.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_SceneLoadStatus.Started).count();
		};

		if (!load.Prepared)
		{
			if (!load.Reading->Done.load(std::memory_order_acquire))
				return;
			// A prefab whose file was not there (moved, deleted) or changed while it was read is read again as it is now.
			const std::optional<AssetMetadata> metadata = m_AssetManager->GetMetadata(load.Prefab);
			if (!metadata || metadata->Type != AssetType::Prefab)
			{
				finish(SceneLoadState::Failed, fmt::format("The prefab {} is no longer in the project", load.Prefab.ToString()));
				m_PrefabLoad.reset();
				return;
			}
			if (m_AssetManager->GetSourceRevisions(load.Prefab).Current != load.Revision)
			{
				StartPrefabRead();
				return;
			}
			if (!load.Reading->Scene)
			{
				finish(SceneLoadState::Failed, load.Reading->Error);
				m_PrefabLoad.reset();
				return;
			}
			load.Prepared = std::move(load.Reading->Scene);
			load.Reading.reset();
			m_SceneLoadStatus.State = SceneLoadState::Preparing;
			m_SceneLoadStatus.Progress = 0.5f;
		}
		// Its render proxies are built over frames before it is shown, as for an opened scene.
		if (load.Prepare)
		{
			SceneWorkBudget unlimited = SceneWorkBudget::ForFrame(load.Prepared->GetSettings(), 1000.0);
			if (!load.Prepare(*load.Prepared, budget ? *budget : unlimited))
				return;
		}
		// Entering the mode happens between frames and is the work of the command that asked for it (who discarded a prefab's
		// unsaved changes, the parked scene's).
		const uint64_t requestedBy = load.RequestedBy;
		const bool resumed = m_Journal->Resume(requestedBy);
		Ref<Scene> scene = std::move(load.Prepared);
		const AssetHandle prefab = load.Prefab;
		m_PrefabLoad.reset();
		EnterPrefabEdit(std::move(scene), prefab);
		if (resumed)
			m_Journal->Suspend(requestedBy);
		m_SceneLoadStatus.Progress = 1.0f;
		finish(SceneLoadState::Ready, {});
	}

	void EditorContext::EnterPrefabEdit(Ref<Scene> scene, AssetHandle prefab)
	{
		Stop();
		// A prefab edited already gives way; the scene parked behind it stays parked.
		if (m_ParkedScene)
		{
			DropPrefabScene(DiscardNotice::Recoverable);
			m_PrefabSync.Reset();
		}
		else
		{
			ParkEditedScene(prefab);
		}
		m_EditScene = std::move(scene);
		AdoptProjectLayers(*m_EditScene, prefab);
		m_SceneHandle = prefab;
		CreateAnimationPreview();
		m_VFXPreview = CreateScope<VFXPreview>(*m_EditScene);
		m_Viewport.RestoreSceneCursor(prefab);
		const auto [file, path] = GetSceneFile(prefab);
		m_Recovery->BeginScene(*m_EditScene, prefab, file, path);
		RestoreOrFrameViews(prefab);
		ST_INFO("Editing the prefab '{}' (prefab edit mode)", path);
	}

	void EditorContext::ParkEditedScene(AssetHandle prefab)
	{
		// Changes of the parked scene name where it is now, also when it moved in this frame.
		FollowSceneMoves();
		Scope<ParkedScene> parked = CreateScope<ParkedScene>();
		parked->Modified = IsSceneModified();
		if (m_SceneHandle.IsValid())
		{
			for (const AssetHandle member : m_AssetManager->GetDependencyClosure(m_SceneHandle, AssetClosureScope::Load))
			{
				if (member != m_SceneHandle && m_AssetManager->PeekLoadedAsset(member))
					parked->Pins.push_back(m_AssetManager->Pin(member, AssetPriority::Normal));
			}
		}
		else
		{
			parked->Visibility = m_Viewport.GetVisibility().TakeUntitledSets();
		}
		parked->Sync = m_PrefabSync.Park(*this, prefab);
		parked->Journal = m_Recovery->ParkScene(*m_EditScene, parked->Modified);
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
			parked->Cameras[slot - 1] = m_Viewport.GetView(slot).GetCamera();
		parked->Cursor = m_Viewport.GetCursor();
		m_Viewport.StoreSceneCamera(m_SceneHandle);
		m_PendingFrame.reset();
		parked->Preview = std::move(m_AnimationPreview);
		parked->Effects = std::move(m_VFXPreview);
		if (m_World)
		{
			m_UndoStack.RemoveObserver(m_World.get());
			parked->World = std::move(m_World);
		}
		parked->Selection = m_Selection;
		parked->InspectedAsset = m_InspectedAsset;
		ClearSelection();
		const bool taken = m_UndoStack.TakeHistory(parked->History);
		ST_CORE_VERIFY(taken, "Prefab edit mode began while undo steps were being grouped");
		parked->Scene = std::move(m_EditScene);
		parked->Handle = m_SceneHandle;
		m_ParkedScene = std::move(parked);
	}

	void EditorContext::DropPrefabScene(DiscardNotice notice)
	{
		std::string lostReason;
		const DiscardOutcome discarded = m_Recovery->EndScene(*m_EditScene, IsSceneModified(), &lostReason);
		if (discarded != DiscardOutcome::Unmodified && notice != DiscardNotice::None)
			NotifyDiscardedChanges(m_EditScene->GetName(), discarded, lostReason, notice);
		m_BakedProbes->OnSceneGoes(false);
		m_Viewport.StoreSceneCamera(m_SceneHandle);
		m_Viewport.GetVisibility().Prune(*m_EditScene, m_SceneHandle);
		m_PendingFrame.reset();
		m_AnimationPreview.reset(); // Of the scene that goes, which it refers to
		m_VFXPreview.reset();        // Likewise
		ClearSelection();
		m_UndoStack.Clear();
		Scene::ReleaseInBackground(std::exchange(m_EditScene, CreateRef<Scene>()));
	}

	Scope<PrefabSync::ParkedState> EditorContext::RestoreParkedScene(DiscardNotice notice)
	{
		DropPrefabScene(notice);
		Scope<ParkedScene> parked = std::move(m_ParkedScene);
		Scene::ReleaseInBackground(std::exchange(m_EditScene, std::move(parked->Scene)));
		m_SceneHandle = parked->Handle;
		const bool restored = m_UndoStack.RestoreHistory(std::move(parked->History));
		ST_CORE_VERIFY(restored, "The parked scene's history could not be restored");
		m_AnimationPreview = std::move(parked->Preview);
		if (!m_AnimationPreview)
			CreateAnimationPreview();
		m_VFXPreview = std::move(parked->Effects);
		if (!m_VFXPreview)
			m_VFXPreview = CreateScope<VFXPreview>(*m_EditScene);
		m_World = std::move(parked->World);
		if (m_World)
			m_UndoStack.AddObserver(m_World.get());
		m_Recovery->ResumeScene(std::move(parked->Journal));
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
			m_Viewport.GetView(slot).GetCamera() = parked->Cameras[slot - 1];
		m_Viewport.GetCursor() = parked->Cursor;
		SetSelection(std::move(parked->Selection));
		if (parked->InspectedAsset.IsValid() && AssetManager::IsHandleValid(parked->InspectedAsset))
			SetInspectedAsset(parked->InspectedAsset);
		if (!m_SceneHandle.IsValid())
			m_Viewport.GetVisibility().RestoreUntitledSets(std::move(parked->Visibility));
		// The project's collision layers and fixed step may have changed while it was parked (they reached the prefab's scene).
		m_EditScene->ApplyProjectLayers();
		m_EditScene->ApplyProjectTiming();
		m_PrefabSync.Reset();
		// The scene's place may have changed while it was parked (asset.move): the journal follows it.
		m_SceneMetadataVersion = UINT64_MAX;
		FollowSceneMoves();
		return std::move(parked->Sync);
	}

	bool EditorContext::EndEditPrefab(bool* outDiscarded, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};

		if (outDiscarded)
			*outDiscarded = false;
		if (!m_ParkedScene)
			return fail("No prefab is open in prefab edit mode (prefab.edit opens one)");
		if (!CheckSceneEditable(outError))
			return false;
		if (outDiscarded)
			*outDiscarded = IsSceneModified();
		const AssetHandle prefab = m_SceneHandle;
		Scope<PrefabSync::ParkedState> sync = RestoreParkedScene(DiscardNotice::Recoverable);
		// Instances of the prefab (and of any other) that changed while the scene was parked take the change, except what they
		// override: one undo step per prefab on top of the scene's history, reading only the prefabs that changed.
		m_PrefabSync.Resume(*this, std::move(sync), prefab);
		return true;
	}

}
