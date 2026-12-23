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

		inline std::string DescribeWholeObject(const std::vector<std::string>& actions)
		{
			return fmt::format("{} {} the whole object, not its bones. Press Ctrl+Tab for Pose Mode.", Blender::ListNames(actions), actions.size() == 1 ? "moves" : "move");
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
		AssetHandle PoseClip = UUID::Null(); // Whose numbers go to the window
		Ref<AnimationClip> Pose;
		Ref<Background<nlohmann::json>> Numbers;
		Ref<std::optional<BlenderJobResult>> Prepared;
		std::string PreparedName;
		Ref<Background<Placed>> PlacedFile;
		Ref<std::optional<ModelClipEditQueue::Outcome>> Linked;
		Ref<Background<bool>> Sent;
		std::string NewKey;
		std::string Action;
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
		std::vector<ModelOwnClip> Own;
		Ref<Skeleton> Joints;
		float Scale = 1.0f;
		double Rate = c_DefaultRate;     // The clips'
		double FileRate = c_DefaultRate; // The file's
		std::optional<double> LinkRate;
		std::vector<Clip> Clips;
		std::vector<std::string> Missing;
		std::vector<std::string> WholeObject;
		std::string RestsElsewhere; // Which bones, when the file rests elsewhere than the model
		std::vector<std::string> NewlyWaiting;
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
		std::string LinkText;          // ModelClipFile::Blend as the last import found it
		bool Loaded = false;           // The state was read
		bool Relink = false;           // The link changed since
		BlenderLinkState State;
		std::filesystem::path Blend;   // Empty: none
		BlenderWindow::State Window;
		Clock::time_point WindowSeen; // When it was last open: a save just before it closed is its own
		std::optional<BlenderFileStamp> Stamp;
		Process Program;               // The window this editor opened
		Scope<EditWork> Editing;
		Ref<SyncWork> Syncing;
		std::deque<Scope<EditWork>> NextEdits;
		std::deque<std::pair<SyncRequest, Ref<BlenderTask>>> NextSyncs;
		uint64_t Notification = 0;
		std::map<std::string, std::string> Clips; // {key: name} of the last import
		std::map<std::string, std::string> Lost;  // Clips an import lost while something uses them

		// Notes, and what they were made of.
		std::vector<BlenderNote> Notes;
		std::vector<AssetHandle> Unused;
		bool Dirty = true;
		uint64_t AssetsVersion = 0;
		uint64_t SceneVersion = 0;
		const Scene* NotesScene = nullptr;
		Clock::time_point NextNotes;

		bool IsLinked() const { return !Blend.empty(); }
	};

	struct BlenderBridge::Poll
	{
		struct Item
		{
			AssetHandle Handle = UUID::Null();
			std::filesystem::path Folder;
			std::filesystem::path Private;
			std::filesystem::path ModelFolder;
			std::string LinkText;
			bool Load = false;
			std::filesystem::path Blend; // Unless Load
			// Answers.
			std::optional<BlenderLinkState> State;
			std::optional<BlenderFileStamp> Stamp;
			BlenderWindow::State Window;
		};

		std::vector<Item> Items;
		std::atomic<bool> Done = false;
	};

	struct BlenderBridge::WriteJob
	{
		std::atomic<bool> Done = false;
		JobHandle Handle;
	};

}
