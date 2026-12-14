#pragma once

#include "Editor/EditorContext.h"
#include "Editor/EditorVisibility.h"
#include "Editor/EditorWorld.h"
#include "Editor/PrefabSync.h"
#include "Editor/SceneRecovery.h"
#include "Editor/UndoStack.h"
#include "Editor/VFXPreview.h"

#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Asset/AssetResidency.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Scene/Scene.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// The state of prefab edit mode (EditorContext::BeginEditPrefab). Only EditorContext's sources include this header: the
// context's header names the structs alone, so that its users do not see the recovery journal's and the world's types.

namespace Strata
{

	// A prefab being opened in prefab edit mode.
	struct EditorContext::PrefabLoad
	{
		// What the I/O job that reads the prefab's file shares with the main thread: Scene and Error are written by the job
		// before Done.
		struct Read
		{
			std::atomic<bool> Done = false;
			std::atomic<bool> Cancelled = false;
			Ref<Strata::Scene> Scene;
			std::string Error;
		};

		AssetHandle Prefab = UUID::Null();
		std::string Name;
		// The prefab's source revision when its file was read: a change since (an Apply from an instance) reads it again.
		uint64_t Revision = 0;
		Ref<Read> Reading;
		// The read scene while it is prepared for the viewport (render proxies over frames, EditorContext::GetScenePreparation).
		Ref<Scene> Prepared;
		std::function<bool(Scene&, SceneWorkBudget&)> Prepare;
		// The journal entry of the command that started it (prefab.edit, scene.recover): entering the mode happens between
		// frames and is that command's work.
		uint64_t RequestedBy = 0;
	};

	// The scene set aside while a prefab is edited, as it was left.
	struct EditorContext::ParkedScene
	{
		Ref<Strata::Scene> Scene;
		AssetHandle Handle = UUID::Null();
		bool Modified = false;
		UndoStack::ParkedHistory History;
		std::vector<UUID> Selection;
		AssetHandle InspectedAsset = UUID::Null();
		Scope<AnimationPreview> Preview;
		// The particle preview of the scene (its pinned effects, Play All, speed): it refers to the scene, as Preview does.
		Scope<VFXPreview> Effects;
		// Not an observer of the undo stack while it is parked.
		Scope<EditorWorld> World;
		Scope<SceneRecovery::ParkedJournal> Journal;
		// Every view's camera and the 3D cursor: also those of a scene that was never saved, which the per-scene memory of the
		// viewport (keyed by asset) cannot hold.
		std::array<EditorCamera, EditorViewport::c_MaxViews> Cameras;
		SceneCursor Cursor;
		// An untitled scene's hidden and locked entities (a scene asset's stay under its handle).
		EditorVisibility::UntitledSets Visibility;
		// What the prefab sync knows of it (its baselines): Back propagates only what changed meanwhile.
		Scope<PrefabSync::ParkedState> Sync;
		// What its saved form uses and was resident when it was parked stays resident while it waits (a budget's eviction or a
		// trim would otherwise let it go, and Back would show it loading again).
		std::vector<AssetPin> Pins;
	};

}
