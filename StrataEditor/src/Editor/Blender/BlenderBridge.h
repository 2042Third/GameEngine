#pragma once

#include "Editor/Blender/BlenderLink.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorNotifications.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;

	// Something about a model's clips that the person can settle, or should know, until it is settled: a line of the model's Asset
	// tab and of blender.status, with the commands that settle it.
	struct BlenderNote
	{
		struct Button
		{
			std::string ID;
			std::string Label;
			std::string Tooltip;
			std::string Command;
			nlohmann::json Parameters;
			bool Primary = false;
		};

		std::string ID; // "unused", "changed", "rate"...
		NotificationLevel Level = NotificationLevel::Info;
		std::string Text;
		std::vector<Button> Buttons;
	};

	// What a command asked of the bridge: the command waits for it, and it goes on without the command.
	struct BlenderTask
	{
		std::string Step; // What it does now: "Preparing RobotExpressive for Blender..."
		std::optional<EditorCommandResult> Result; // Once it ended
	};

	// The way between a model's clips and Blender. It makes the .blend a person poses in (or links theirs), opens their Blender on a
	// clip, watches the file, and takes the clips a save changed into the file beside the model (ModelClipFile), which imports them
	// alone. Blender runs in the background for that on a copy of the file; the file itself is only ever written by the person.
	//
	// A save is taken by itself only when the file is exactly what a window Strata opened saved (BlenderWindow::ReadSaved); every other
	// change waits for the person. So do clips the window never showed, a changed frame rate, and differences too small to tell.
	// All of that, and new clips nothing uses yet, are the model's notes. Owned by the EditorContext. Main thread only.
	class BlenderBridge
	{
	public:
		BlenderBridge();
		~BlenderBridge();

		BlenderBridge(const BlenderBridge&) = delete;
		BlenderBridge& operator=(const BlenderBridge&) = delete;

		// Once per frame.
		void Update(EditorContext& context);
		// The project closes: what is under way ends, and what is known is written.
		void Close();
		// Whether something is under way that the person waits for: the editor then keeps its busy rate in the background.
		bool IsBusy() const;

		// Why the model cannot be animated in Blender, a sentence; empty when it can (whether or not there is a Blender).
		static std::string DescribeUnavailable(const EditorContext& context, AssetHandle model);

		struct NewClip
		{
			std::string Name;
			std::string Use;    // Kept for whoever builds the clip into a graph (GetUse)
			std::string From;   // The clip whose first pose it starts and ends with (a key); empty: the rest pose
			uint32_t Frames = 0; // 0: a second
			std::string Mirror; // Also the mirrored clip, by this name; empty: none
		};
		struct EditRequest
		{
			AssetHandle Model = UUID::Null();
			std::string Clip;            // Its key; empty: whatever the file shows
			std::optional<double> Frame; // From the clip's start
			std::optional<double> Seconds; // Likewise, instead of Frame
			bool Open = true;            // false: only the file is made
			bool Detach = false;         // A mirrored clip may become a clip of its own
			std::optional<NewClip> Create;
		};
		// Opens Blender on a model, making its file first where there is none.
		Ref<BlenderTask> Edit(EditorContext& context, EditRequest request);

		struct SyncRequest
		{
			AssetHandle Model = UUID::Null();
			std::vector<std::string> Clips; // Keys of clips to take whatever else holds them back
			bool All = false;               // Every clip that changed
			std::vector<std::string> Leave; // Keys of waiting clips the person does not want
			std::optional<bool> KeepSpeed;  // The answer to the frame rate's question
			// A file to link: nothing is taken of it yet. Empty text: no file any more.
			std::optional<std::string> Link;
		};
		Ref<BlenderTask> Sync(EditorContext& context, SyncRequest request);

		// The model's Blender file; empty without one, and while its project is being looked through.
		std::filesystem::path GetBlendFile(AssetHandle model) const;
		// A file of the person's own, not the one Strata makes beside the model.
		bool IsOwnFile(AssetHandle model) const;
		bool IsWindowOpen(AssetHandle model) const;
		// What New Animation said a clip is for (blender.newClip's `use`); empty for other clips.
		std::string GetUse(AssetHandle model, std::string_view key) const;
		// The model's clips from Blender, and mirrored ones, that nothing uses; as of a moment ago.
		const std::vector<AssetHandle>& GetUnusedClips(EditorContext& context, AssetHandle model);
		const std::vector<BlenderNote>& GetNotes(EditorContext& context, AssetHandle model);
		// The model's file, window, waiting clips and notes, for blender.status.
		nlohmann::json Describe(EditorContext& context, AssetHandle model);
		// Changes with the notes of any model.
		uint64_t GetVersion() const { return m_Version; }
	private:
		struct Model;
		struct EditWork;
		struct SyncWork;
		struct Poll;

		Model* Find(AssetHandle model) const;
		Model& Ensure(const EditorContext& context, AssetHandle model);
		void Discover(EditorContext& context);
		// Clips an import of a model's file lost while something uses them.
		void FindLostClips(EditorContext& context, Model& model);
		void UpdatePoll(EditorContext& context);
		void ApplyPoll(EditorContext& context);
		void UpdateEdit(EditorContext& context, Model& model);

		// Taking a save, or a look at a file to link: a step after another, each when the one before it is done.
		void StartSync(EditorContext& context, Model& model, SyncRequest request, bool automatic, Ref<BlenderTask> task);
		void UpdateSync(EditorContext& context, Model& model);
		void Snapshot(const EditorContext& context, const Model& model, SyncWork& work);
		void Export(EditorContext& context, Model& model, SyncWork& work);
		void ReadExport(EditorContext& context, Model& model, SyncWork& work);
		void Compare(const Model& model, SyncWork& work);
		void Decide(EditorContext& context, Model& model, SyncWork& work);
		void Take(EditorContext& context, Model& model, SyncWork& work);
		void FinishTake(EditorContext& context, Model& model, SyncWork& work);
		void Link(EditorContext& context, Model& model, SyncWork& work, const std::filesystem::path& blend);
		void Leave(EditorContext& context, Model& model, SyncWork& work);
		void Fail(EditorContext& context, Model& model, std::string error, bool cancelled = false);
		// `text`: what the open window is told of its save.
		void EndSync(Model& model, const std::string* text);
		void SetWindowRate(const Model& model, double rate);

		static nlohmann::json DescribeModel(const Model& model);
		void Tell(EditorContext& context, Model& model, NotificationLevel level, std::string text);
		void SaveState(const Model& model);
		void UpdateWrites(bool wait);
		void RebuildNotes(EditorContext& context, Model& model);
	private:
		struct Write
		{
			std::filesystem::path Path;
			std::string Text;
		};
		struct WriteJob;

		std::map<AssetHandle, Scope<Model>> m_Models;
		std::deque<AssetHandle> m_ToLookAt; // Models whose import records are read next
		uint64_t m_AssetsVersion = 0;
		std::chrono::steady_clock::time_point m_NextDiscovery;
		Ref<Poll> m_Poll;
		std::chrono::steady_clock::time_point m_NextPoll;
		std::deque<Write> m_Writes;
		Ref<WriteJob> m_WriteJob;
		uint64_t m_Version = 1;
	};

}
