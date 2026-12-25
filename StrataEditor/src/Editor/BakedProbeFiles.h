#pragma once

#include "Editor/UndoStack.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Asset/EditorAssetManager.h>

#include <string>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;

	// The files lighting.bakeProbes makes for reflection probes (captures and rooms' light by place), and those it replaces,
	// while the edited scene's history lasts. A bake is a step of the scene: it, its undo and its redo only change what the
	// probes name, and every file stays where it is, since the scene on the disk names the earlier ones until its next save and
	// the recovery journal the ones it was written with. So whatever ends the session, the saved scene and what is recovered
	// find their files. Once a save is written, those that nothing uses any more go to the trash; one that a step of the
	// history then names again comes back from there.
	//
	// Main thread. Nothing is looked at between saves; a save looks through the scene only when a bake came before it.
	class BakedProbeFiles final : public UndoStackObserver
	{
	public:
		explicit BakedProbeFiles(EditorContext& context);

		// A bake made this file, or replaced it: it goes to the trash with the save after which nothing uses it.
		void Track(AssetHandle file);
		// "<stem>", or "<stem> (n)": the name (without its extension) of a new HDR file in this folder of the asset directory.
		// Free there, and not a trashed file's, so that a step that brings that one back finds its place empty.
		std::string MakeName(const std::string& directory, const std::string& stem) const;

		// The edited scene (or prefab, or world) was saved: Update moves what nothing uses to the trash.
		void OnSceneSaved() { m_SweepDue = true; }
		// Once per frame, after the saves were published. It waits (never blocking) until what the disk names is known.
		void Update();
		// The edited scene goes away, before anything of it does. What neither it nor its file names goes to the trash; what its
		// unsaved changes name stays, for they are kept as recovery data. With `everything` its history was the last that could
		// name a trashed file again (not when a scene is parked behind an edited prefab): nothing is followed any more.
		void OnSceneGoes(bool everything);

		// UndoStackObserver: a step that names a trashed file again brings it back.
		void OnApplied(const EditorAction& action, bool undone, bool merged) override;
	private:
		// Whether the project's assets say now what the documents on the disk name: no save still writes one, and none that was
		// written by someone else is still searched for it.
		bool IsDiskKnown() const;
		void TrashUnused();
	private:
		EditorContext& m_Context;
		std::vector<AssetHandle> m_Files;
		std::vector<TrashedAssets> m_Trashed;
		bool m_SweepDue = false;
	};

}
