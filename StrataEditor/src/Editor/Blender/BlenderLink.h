#pragma once

#include <Strata/Asset/ModelClipFiles.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	// A file as looking at it tells: when it differs, the file may have changed.
	struct BlenderFileStamp
	{
		uint64_t Size = 0;
		int64_t Time = 0;

		bool operator==(const BlenderFileStamp&) const = default;
	};

	// A version of an action in a Blender file.
	struct BlenderActionVersion
	{
		std::string Key; // The clip it belongs to
		std::string Action;
		std::string Fingerprint;

		bool operator==(const BlenderActionVersion&) const = default;
	};

	// A clip of the last look at a Blender file that waits for the person's word.
	struct BlenderWaitingClip
	{
		BlenderActionVersion Version;
		std::string Name;
		bool New = false;     // The model has no such clip yet
		bool Small = false;   // It differs by no more than an export and an import do, and nothing tells whether the person did it
		float Degrees = 0.0f; // By how much, for a small one

		bool operator==(const BlenderWaitingClip&) const = default;
	};

	// A clip asked for with New Animation, until a save brings it.
	struct BlenderPlannedClip
	{
		std::string Key;
		std::string Name;
		std::string Mirror; // The name of the mirrored clip that comes with it; empty: none
		std::string Use;    // blender.newClip's `use`
		// How it was asked for, to ask for it again when Blender closed without a save.
		std::string From;
		double Seconds = 0.0;
		uint32_t Frames = 0;
		bool Saved = false; // The file has it; the clip waits for the person's word

		bool operator==(const BlenderPlannedClip&) const = default;
	};

	// What this machine knows about a model and its Blender file: kept in the project's own folder that is not committed
	// (ModelClipEdit::GetLocalDirectory). Everything in it can be lost: Strata then compares with wider tolerances, or asks.
	struct BlenderLinkState
	{
		static constexpr const char* c_FileName = "State.json";
		static constexpr const char* c_BaselineFolder = "Baseline";

		// A clip of Strata's own first export of the file it prepared: what later exports are compared with.
		struct Baseline
		{
			BlenderActionVersion Version;
			std::string File; // In c_BaselineFolder
			std::string Of;   // The fingerprint of the version from Blender it was made of; empty: of the model's own clip

			bool operator==(const Baseline&) const = default;
		};

		std::string Blend; // The file all this is about, a whole path
		std::string Link;  // What the clips' file calls it (ModelClipFile::Blend): the same when the whole project moved
		bool Own = false;  // The person's own file, which was linked; not one Strata made
		bool OtherRest = false; // Its bones rest elsewhere than the model's joints: only what its clips key holds
		std::string Sha256; // Of the last version that was settled
		BlenderFileStamp Seen; // Of the last version that was looked at: it is not looked at again
		std::vector<Baseline> Baselines;
		std::vector<BlenderActionVersion> Same; // Versions whose motion turned out to be what Strata has
		std::vector<BlenderPlannedClip> Planned;
		std::vector<std::pair<std::string, std::string>> Uses; // {clip key: use} of the clips New Animation brought
		std::vector<std::pair<std::string, std::string>> Lost; // {clip key: name} of clips an import lost while something uses them
		std::optional<double> KeptRate; // The file's frame rate for which the clips keep their speed
		bool WarnedAboutScript = false; // About new actions Blender drops from a file saved without Strata's script

		// What waits in the Asset tab until it is settled.
		bool Changed = false;             // The file changed and was not taken by itself
		bool ChangedInWindow = false;     // From a window Strata opened: the person turned taking every save off
		std::optional<double> AskedRate;  // The file runs at this rate now, and the clips keep their speed or not
		std::vector<BlenderWaitingClip> Waiting;
		std::vector<BlenderActionVersion> WholeObject; // Actions that move the object and not its bones; they belong to no clip
		std::vector<std::string> Missing;     // Keys of clips from Blender whose action is gone
		// Of these two, what the person leaves as it is: until the action changes, or is there again.
		std::vector<BlenderActionVersion> WholeObjectLeft;
		std::vector<std::string> MissingLeft;
		std::string Problem;                  // Why the last look failed, a sentence

		bool operator==(const BlenderLinkState&) const = default;

		nlohmann::json ToJson() const;
		// What a file holds; what is damaged is left out. File names that are paths are not taken.
		static BlenderLinkState FromJson(const nlohmann::json& json);

		const Baseline* FindBaseline(std::string_view key) const;
		// Whether the clip is still the version a baseline was made of.
		static bool IsPresent(const Baseline& baseline, const ModelClipFile& file);
		// The "known" list of strata_export.py: the versions nothing has to be exported for. `wanted`: keys of clips the person asked
		// for, which are exported though they wait or were declined.
		nlohmann::json MakeKnown(const ModelClipFile& file, std::span<const std::string> wanted) const;
		// Forgets the last look but for the clips that wait: another look takes its place.
		void ClearReport();
		// The state of another file, of which nothing is known yet: what is about the model's clips and not about their file stays.
		BlenderLinkState StartOver(std::string blend, std::string link) const;
	};

	// The files Strata and the script in the person's window (Blender/strata_session.py) leave for each other, in a private folder:
	// whoever can write there could make Strata take a file by itself. Any thread, one caller at a time for a window.
	namespace BlenderWindow
	{

		// A person's folder for every model's window. Empty where the system has no per-user directory.
		std::filesystem::path GetDirectory();
		// The folder of a model's window; another project's model of the same handle (a copied project) has its own.
		std::filesystem::path GetFolder(const std::filesystem::path& projectDirectory, uint64_t model);

		struct State
		{
			bool Open = false;     // The window's process runs, and it shows the file
			uint32_t Process = 0;  // While it is open
			int64_t Answered = -1; // The last request, or job, it answered
			std::string Problem;   // What went wrong with it
		};
		State ReadState(const std::filesystem::path& folder, const std::filesystem::path& blend);

		// The last save from the window.
		struct Saved
		{
			std::string Sha256;
			std::vector<std::string> Opened; // Keys of the clips the window showed until then
		};
		std::optional<Saved> ReadSaved(const std::filesystem::path& folder, const std::filesystem::path& blend);

		// A file the clips' file cannot name (ModelClipFile::ResolveLink): on another drive than the project, for one.
		std::string ReadElsewhere(const std::filesystem::path& folder);

		// Writes a file for the window ("job.json", "request.json", "taken.json", "link.json").
		bool Write(const std::filesystem::path& folder, std::string_view name, const nlohmann::json& content, std::string* outError = nullptr);

	}

	namespace Blender
	{

		// "StrafeLeft", "StrafeLeft and StrafeRight", "Idle, Walking and 3 more".
		std::string ListNames(std::span<const std::string> names, size_t most = 4);
		// 24 as "24", 29.97 as "29.97".
		std::string ToString(double frameRate);

	}

}
