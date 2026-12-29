#pragma once

#include "Editor/UndoStack.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Asset/EditorAssetManager.h>

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace Strata
{

	class EditorContext;

	// The files lighting.bakeProbes makes for reflection probes (captures and rooms' light by place), and those it replaces,
	// while the edited scene's history lasts. A bake is a step of the scene: it, its undo and its redo only change what the
	// probes name, and every file stays where it is, since the scene on the disk names the earlier ones until its next save and
	// the recovery journal the ones it was written with. So whatever ends the session, the saved scene and what is recovered
	// find their files. Once a save is written, those that nothing uses any more go to the trash; one that a step of the
	// history then makes used again, by an entity, a document (a prefab, another scene) or the project, comes back from there.
	//
	// Main thread. Nothing is looked at between saves until a file is in the trash; a save looks through the scene only when a
	// bake came before it.
	class BakedProbeFiles final : public UndoStackObserver
	{
	public:
		explicit BakedProbeFiles(EditorContext& context);

		// A bake made this file, or replaced it: it goes to the trash with the save after which nothing uses it.
		void Track(AssetHandle file);
		// "<stem>", or "<stem> (n)": the name (without its extension) of a new HDR file in this folder of the asset directory.
		// Free there, and not a trashed file's, so that a step that brings that one back finds its place empty.
		std::string MakeName(const std::string& directory, const std::string& stem) const;
		// Whether an asset (its path in the asset directory) is a bake's file: its name is a probe's ID, which tells a person
		// nothing.
		static bool IsBakedPath(std::string_view path);

		// The edited scene (or prefab, or world) was saved: Update moves what nothing uses to the trash.
		void OnSceneSaved() { m_SweepDue = true; }
		// Once per frame, after the saves were published. It waits (never blocking) until what the disk names is known, and
		// moves many files over several frames.
		void Update();
		// Whether Update still has something to look at or to move (tests wait for it).
		bool IsSweepDue() const { return m_SweepDue || m_LookDue || !m_Unused.empty(); }
		// The edited scene goes away, before anything of it does. What neither it nor its file names goes to the trash; what its
		// unsaved changes name stays, for they are kept as recovery data. With `everything` its history was the last that could
		// name a trashed file again (not when a scene is parked behind an edited prefab): nothing is followed any more. While
		// what the disk names is not known, nothing moves and Update ends this under the next scene.
		void OnSceneGoes(bool everything);
		// The project closes, after its scene went and while its assets are still there. What Update did not get to stays in the
		// project, and so does what may be used again: nothing waits here.
		void OnProjectCloses();

		// UndoStackObserver: a step that makes something use a trashed file again brings the file back.
		void OnApplied(const EditorAction& action, bool undone, bool merged) override;
	private:
		struct TrashedFile
		{
			TrashedAssets Assets; // One file (TrashUnused)
			bool Reported = false; // That it could not be brought back: said once, tried again whenever something names it
		};

		// Whether the project's assets say now what the documents on the disk name: no save still writes one, and none that was
		// written by someone else is still searched for it.
		bool IsDiskKnown() const;
		// Moves files of m_Unused to the trash: all of them, or as many as fit in a frame's share.
		void TrashUnused(bool all);
		std::vector<AssetHandle> GetTrashed() const;
		// Brings back the trashed files that are among `used`. `user` says in a warning who names them.
		void Restore(const std::unordered_set<AssetHandle>& used, std::string_view user);
		void RestoreUsedOnDisk();
	private:
		EditorContext& m_Context;
		std::vector<AssetHandle> m_Files;
		std::vector<AssetHandle> m_Unused; // Those a sweep found unused and has not moved yet; empty when it must look again
		std::vector<TrashedFile> m_Trashed;
		bool m_SweepDue = false;
		bool m_LookDue = false; // Documents may name trashed files again
	};

}
