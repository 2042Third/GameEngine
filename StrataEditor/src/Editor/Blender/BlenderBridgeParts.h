#pragma once

#include "Editor/Blender/BlenderBridge.h"
#include "Editor/Blender/BlenderJob.h"
#include "Editor/Blender/BlenderLink.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/Blender/ClipPoses.h"
#include "Editor/EditorContext.h"
#include "Editor/ModelClipEdit.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/Crypto.h>
#include <Strata/Core/FileReader.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Process.h>
#include <Strata/Core/StringUtils.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// What the three sources of BlenderBridge share; nothing else includes it.
namespace Strata
{

	namespace BlenderBridgeParts
	{

		using Clock = std::chrono::steady_clock;

		inline constexpr std::chrono::minutes c_JobLimit { 5 };
		// How long the window may take to say that the file on disk is a save of its own (it reads the file for its hash), and how long
		// after it was last seen one still counts.
		inline constexpr std::chrono::seconds c_WaitForWord { 5 };
		inline constexpr std::chrono::seconds c_WindowLasts { 10 };
		inline constexpr double c_DefaultRate = 24.0;

		// Work on an I/O thread whose outcome the main thread polls.
		template<typename T>
		struct Background
		{
			T Result;
			std::string Error;
			std::atomic<bool> Done = false;

			bool IsDone() const { return Done.load(std::memory_order_acquire); }
		};

		template<typename T, typename Work>
		inline Ref<Background<T>> RunInBackground(Work work)
		{
			const Ref<Background<T>> background = CreateRef<Background<T>>();
			JobSystem::SubmitIO([background, work = std::move(work)]() mutable
			{
				try
				{
					work(background->Result, background->Error);
				}
				catch (const std::exception& exception)
				{
					background->Error = exception.what();
				}
				background->Done.store(true, std::memory_order_release);
			});
			return background;
		}

		inline std::string GetModelName(const EditorAssetManager& assets, AssetHandle model)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(model);
			return metadata ? metadata->Name : std::string("The model");
		}

		inline AssetHandle GetClipHandle(AssetHandle model, std::string_view key)
		{
			return DeriveSubAssetHandle(model, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, key));
		}

		inline std::string GetFileName(const std::filesystem::path& path)
		{
			return FileSystem::ToUTF8(path.filename());
		}

		inline std::optional<BlenderFileStamp> GetStamp(const std::filesystem::path& path)
		{
			const std::optional<uint64_t> size = FileSystem::GetFileSize(path);
			const std::optional<int64_t> time = FileSystem::GetLastWriteTime(path);
			return size && time ? std::optional(BlenderFileStamp { *size, *time }) : std::nullopt;
		}

		// The SHA-256 of a file, copying it on the way when `copy` names a file; nothing when it cannot be read or written. Through
		// FileReader, which lets a save move the file away meanwhile: with a plain stream, Windows would fail the person's Ctrl+S.
		inline std::optional<std::string> HashFile(const std::filesystem::path& path, const std::filesystem::path& copy = {})
		{
			const Scope<FileReader> input = FileReader::Open(path);
			std::ofstream output;
			if (!copy.empty())
				output.open(copy, std::ios::binary | std::ios::trunc);
			if (!input || (!copy.empty() && !output))
				return std::nullopt;
			Sha256 hash;
			std::vector<uint8_t> block(size_t(1) << 20);
			for (uint64_t offset = 0; offset < input->GetSize(); offset += block.size())
			{
				block.resize(static_cast<size_t>(std::min<uint64_t>(block.size(), input->GetSize() - offset)));
				if (!input->ReadAt(offset, block))
					return std::nullopt;
				const char* text = reinterpret_cast<const char*>(block.data());
				hash.Update(std::string_view(text, block.size()));
				if (!copy.empty() && !output.write(text, static_cast<std::streamsize>(block.size())))
					return std::nullopt;
			}
			if (!copy.empty() && !output.flush())
				return std::nullopt;
			const Sha256Digest digest = hash.Finalize();
			return Crypto::ToHex(digest);
		}

		// What the clips' file calls a .blend: its path from the model's folder. Spelled as the folders are on the disk, where that names
		// the same file from the folder (one reached through a link may not); empty: on another drive, or below the top of this one only.
		inline std::string MakeLink(const std::filesystem::path& blend, const std::filesystem::path& folder)
		{
			std::error_code error;
			const std::filesystem::path spelled = std::filesystem::relative(blend, folder, error);
			for (const std::filesystem::path& relative : { error ? std::filesystem::path() : spelled, blend.lexically_normal().lexically_relative(folder.lexically_normal()) })
			{
				const std::string link = FileSystem::ToUTF8(relative);
				if (const std::filesystem::path file = ModelClipFile::ResolveLink(link, folder); !file.empty() && FileSystem::IsSameFile(file, blend))
					return link;
			}
			return {};
		}

		inline bool ReadClipFile(const EditorAssetManager::CompanionFile& companion, ModelClipFile& outFile, std::string& outError)
		{
			std::optional<std::vector<uint8_t>> bytes;
			if (!companion.Read(bytes, &outError))
				return false;
			outFile = ModelClipFile();
			if (!bytes)
				return true;
			std::string reason;
			std::optional<ModelClipFile> file = ModelClipFile::Deserialize(*bytes, &reason);
			if (!file)
			{
				outError = fmt::format("'{}' cannot be read ({}); bring it back from version control or delete it", GetFileName(companion.GetPath()), reason);
				return false;
			}
			outFile = std::move(*file);
			return true;
		}

		inline float GetImportScale(const EditorAssetManager& assets, AssetHandle model)
		{
			const float scale = JsonUtils::GetFloat(assets.GetImportSettings(model), "Scale", 1.0f);
			return std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
		}

		// A person reads what is missing and where to get it.
		inline constexpr const char* c_NoBlender = "Strata found no Blender on this machine. It is free: install Blender 4.5 or newer from blender.org, or name yours in Preferences > Blender";

		// The Blender to run once it is known: an empty path with an error when there is none. Nothing while Strata still looks.
		inline std::optional<std::filesystem::path> FindProgram(EditorContext& context, std::string& outError)
		{
			BlenderPrograms& programs = context.GetBlenderPrograms();
			if (!programs.HasSearched())
			{
				if (!programs.IsSearching())
					programs.Search();
				return std::nullopt;
			}
			if (programs.IsSearching())
				return std::nullopt;
			const std::optional<BlenderInstallation> program = programs.GetProgram();
			if (!program)
				outError = c_NoBlender;
			else if (!program->IsUsable())
				outError = fmt::format("Strata cannot use '{}': {} Choose another one in Preferences > Blender", FileSystem::ToUTF8(program->Program), program->Problem);
			else
				return program->Program;
			return std::filesystem::path();
		}

		inline Ref<BlenderTask> MakeTask(std::string step)
		{
			const Ref<BlenderTask> task = CreateRef<BlenderTask>();
			task->Step = std::move(step);
			return task;
		}

		inline void Finish(const Ref<BlenderTask>& task, EditorCommandResult result)
		{
			if (!task)
				return;
			task->Step.clear();
			task->Result = std::move(result);
		}

		inline std::string DescribeOutcome(const BlenderJobResult& result)
		{
			return result.Message.empty() ? std::string("Blender gave no answer") : result.Message;
		}

		inline nlohmann::json MakeJointsOf(const Ref<Skeleton>& skeleton, float scale)
		{
			return skeleton ? ClipPoses::MakeJoints(*skeleton, scale) : nlohmann::json::array();
		}

		inline std::string DescribeWholeObject(const std::vector<BlenderActionVersion>& actions)
		{
			std::vector<std::string> names;
			for (const BlenderActionVersion& action : actions)
				names.push_back(action.Action);
			const std::string listed = Blender::ListNames(names);
			return fmt::format("{} {} the whole object, not its bones. In Blender, press Ctrl+Tab for Pose Mode, pose the bones there, and delete {}.", listed,
				names.size() == 1 ? "moves" : "move", listed);
		}

		inline bool Contains(const std::vector<std::string>& texts, std::string_view text)
		{
			return std::find(texts.begin(), texts.end(), text) != texts.end();
		}

		// Whether a file is there and as it was hashed: only then it is still the one Strata made.
		inline bool IsUnchanged(const std::filesystem::path& path, const std::string& sha256)
		{
			return !sha256.empty() && HashFile(path) == sha256;
		}

	}

	using namespace BlenderBridgeParts;

	struct BlenderBridge::EditWork
	{
		enum class Phase : uint8_t
		{
			Program = 0, // Which Blender
			Look,        // The files, on a job
			Load,        // The skeleton, and a clip whose numbers go to Blender
			Numbers,     // The clips for a new file, on a job
			Prepare,     // Blender makes the file
			Place,       // The file goes beside the model
			Link,        // The clips' file names it
			Send,        // What the window is to show, on a job
			Answer       // The window shows it
		};

		struct Files
		{
			bool Exists = false;      // The .blend
			ModelClipFile Clips;
			BlenderWindow::State Window;
		};
		struct Placed
		{
			std::string Sha256;
			BlenderFileStamp Stamp;
			std::vector<BlenderLinkState::Baseline> Baselines;
		};

		EditRequest Request;
		Ref<BlenderTask> Task;
		Phase At = Phase::Program;
		std::filesystem::path Program;
		std::filesystem::path Blend;
		std::vector<ModelOwnClip> Own;
		Ref<Background<Files>> Looked;
		Ref<Skeleton> Joints;
		bool SendsNumbers = false; // The window gets the new action's poses as numbers; else it copies them from an action of the file
		AssetHandle PoseClip = UUID::Null(); // Whose numbers; null: the rest pose's
		Ref<AnimationClip> Pose;
		Ref<Background<nlohmann::json>> Numbers;
		Ref<std::optional<BlenderJobResult>> Prepared;
		std::string PreparedName;
		Ref<Background<Placed>> PlacedFile;
		BlenderLinkState NewState; // The model's, once the clips' file names the file
		std::string Link;
		Ref<std::optional<ModelClipEditQueue::Outcome>> Linked;
		Ref<Background<bool>> Sent;
		std::string NewKey;
		std::string Action;
		uint64_t Notification = 0; // "Opening Walking in Blender..."
		int64_t RequestID = 0;
		bool Made = false; // The file
		bool Launched = false;
		Clock::time_point Deadline;
	};

	struct BlenderBridge::SyncWork
	{
		enum class Phase : uint8_t
		{
			Snapshot = 0, // The files, on a job
			Program,
			Export,       // Blender
			Load,         // What the clips are compared with
			Compare,      // On a job
			Take          // The clips' file is written, and imported
		};

		struct Files
		{
			bool Gone = false;
			bool Moving = false; // Written while it was read
			std::string Sha256;
			BlenderFileStamp Stamp;
			std::optional<BlenderWindow::Saved> Saved;
			ModelClipFile Clips;
			std::string Link; // To the file, from the model's folder (MakeLink). For a file to link
		};
		// An action of the export that means something to the model.
		struct Clip
		{
			ModelClipFile::Action Action;
			std::filesystem::path File; // What Blender wrote of it; empty for an action that is only listed
			std::string Key;
			std::string Name;
			ModelClipFile::ActionResult Result = ModelClipFile::ActionResult::Unchanged;
			bool Same = false;
			bool Small = false;
			float Degrees = 0.0f;
			bool Taken = false;
		};
		struct TakenClips
		{
			std::vector<std::string> Added;
			std::vector<std::string> Changed;
			std::vector<std::string> Renamed; // "Kick is now HighKick"
			std::vector<std::string> Problems;
			std::vector<std::pair<std::string, std::string>> Keys; // {planned key: the clip's}
			std::vector<std::pair<std::string, std::string>> Mirrors; // {planned key: the mirrored clip's}
		};

		SyncRequest Request;
		bool Automatic = false; // A save was noticed: nobody waits
		bool Links = false;     // Only looks at a file that is linked now
		Ref<BlenderTask> Task;
		Phase At = Phase::Snapshot;
		std::filesystem::path Program;
		std::filesystem::path Blend;
		std::filesystem::path Source; // What Blender reads: the file, or a copy of it
		std::filesystem::path Folder; // For the copy and what Blender writes
		uint32_t Attempts = 0;
		Clock::time_point NextAttempt;
		std::optional<Clock::time_point> WaitsUntil; // For the window's word, see c_WaitForWord
		Ref<Background<std::optional<BlenderWindow::Saved>>> Word;
		Ref<Background<Files>> Looked; // Null for a request that needs no file
		std::vector<std::string> Opened;
		bool FromWindow = false;
		Ref<std::optional<BlenderJobResult>> Exported;
		// The model's, once the clips' file says the same, with what it is about.
		std::optional<BlenderLinkState> NewState;
		std::optional<std::filesystem::path> NewBlend; // Set by a link
		std::string NewLink;
		std::vector<ModelOwnClip> Own;
		Ref<Skeleton> Joints;
		float Scale = 1.0f;
		double Rate = c_DefaultRate;     // The clips'
		double FileRate = c_DefaultRate; // The file's
		std::optional<double> LinkRate;
		std::vector<Clip> Clips;
		std::vector<std::string> Missing;
		std::vector<BlenderActionVersion> WholeObject;
		std::string RestsElsewhere; // Which bones, when the file rests elsewhere than the model
		std::vector<std::string> NewlyWaiting;
		std::vector<std::string> NewlySmall; // Of them, those that differ only a little
		bool NewlyWholeObject = false;
		std::map<std::string, Ref<AnimationClip>> OwnClips; // By key; null: it cannot be loaded
		Ref<Background<std::vector<Clip>>> Compared;
		Ref<TakenClips> Taken;
		Ref<std::optional<ModelClipEditQueue::Outcome>> Written;
	};

	struct BlenderBridge::Model
	{
		AssetHandle Handle = UUID::Null();
		std::filesystem::path Default; // The file Strata makes
		std::filesystem::path Folder;  // On this machine, of the project
		std::filesystem::path Private; // Of the person, for the window
		std::string LinkText;          // ModelClipFile::Blend as the last import, or this editor, left it
		bool Loaded = false;           // The state was read
		bool Relink = false;           // The link, or the model's folder, changed since
		uint64_t LinkVersion = 0;      // Changes with every link: a look that began before says nothing
		BlenderLinkState State;
		std::filesystem::path Blend;   // Empty: none
		BlenderWindow::State Window;
		Clock::time_point WindowSeen; // When it was last open: a save just before it closed is its own
		std::optional<BlenderFileStamp> Stamp;
		std::optional<Clock::time_point> GoneSince; // No file there: Blender replaces it when it saves, so not for a moment
		int64_t LastRequest = 0;       // To the window
		Process Program;               // The window this editor opened
		Scope<EditWork> Editing;
		Ref<SyncWork> Syncing;
		std::deque<Scope<EditWork>> NextEdits;
		std::deque<std::pair<SyncRequest, Ref<BlenderTask>>> NextSyncs;
		uint64_t Notification = 0;
		std::map<std::string, std::string> Clips; // {key: name} of the last import

		// Notes, and what they were made of.
		std::vector<BlenderNote> Notes;
		std::vector<AssetHandle> Made;   // Clips from Blender and mirrored ones that no asset uses, the newest first
		std::vector<AssetHandle> Unused; // Of them, those the scene does not use either
		bool Dirty = true;
		uint64_t AssetsVersion = 0;
		std::weak_ptr<const Scene> UsesScene; // What Unused was looked up in
		uint64_t UsesVersion = 0;
		Clock::time_point NextNotes;

		bool IsLinked() const { return !Blend.empty(); }
		bool IsOwn() const { return IsLinked() && State.Own; }
		// What is known is about the file the model has now.
		bool IsReady() const { return Loaded && !Relink; }
	};

	struct BlenderBridge::PollItem
	{
		AssetHandle Handle = UUID::Null();
		std::filesystem::path Folder;
		std::filesystem::path Private;
		std::filesystem::path Default;
		std::string LinkText;
		uint64_t LinkVersion = 0;
		bool Load = false;   // The state
		bool Follow = false; // The link
		std::filesystem::path Blend; // Unless Follow
		// Answers.
		std::optional<BlenderLinkState> State;
		bool Own = false; // The link names another file than the one Strata makes
		std::optional<BlenderFileStamp> Stamp;
		BlenderWindow::State Window;
	};

	struct BlenderBridge::Poll
	{
		std::vector<PollItem> Items;
		std::atomic<bool> Done = false;
	};

	struct BlenderBridge::WriteJob
	{
		Write Content;
		bool Written = false; // Read once Done
		std::atomic<bool> Done = false;
		JobHandle Handle;
	};

}
