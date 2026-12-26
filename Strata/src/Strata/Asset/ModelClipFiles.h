#pragma once

#include "Strata/Animation/ClipDraft.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// Where a clip of a model's clip file comes from.
	enum class ModelClipOrigin : uint8_t
	{
		Model = 0, // The model's own file: the entry only renames the clip, or remembers what was declined
		Blender,   // Its keys lie in the clip file, as Blender's glTF exporter wrote them
		Mirror,    // Made by the import from another clip (MirrorOf), left and right swapped
		Draft      // Made by the import from a clip that walks (DraftOf), going another way (ClipDerivation)
	};

	// A clip as a model's clip file describes it. It has three names: Key, which never changes and makes the clip's asset
	// handle ("Animation/<Key>"), Name, which people see, and Action, what the clip is called in Blender.
	struct ModelClip
	{
		std::string Key;
		std::string Name;
		std::string Action; // Empty until Blender's file held the clip once
		ModelClipOrigin Origin = ModelClipOrigin::Model;
		std::string MirrorOf;      // Mirror: the key of the clip it follows
		std::string DraftOf;       // Draft: the key of the clip it follows
		ClipDraftSettings Draft;   // Draft
		std::string Fingerprint;   // Blender: of the action the keys were made from, as the exporting script computes it
		std::string Declined;      // The action's fingerprint that was removed or gone back from: it is not taken again
		std::vector<uint8_t> Keys; // Blender: a .glb with the clip's animation and the nodes it moves, without meshes

		// Whether the import makes it from another clip, and that one's key (empty for every other clip).
		bool FollowsClip() const { return Origin == ModelClipOrigin::Mirror || Origin == ModelClipOrigin::Draft; }
		const std::string& GetSource() const { return Origin == ModelClipOrigin::Draft ? DraftOf : MirrorOf; }

		bool operator==(const ModelClip&) const = default;
	};

	// A clip of a model's own file: its key, the name in the file (or its index where that is not unique), and its name.
	struct ModelOwnClip
	{
		std::string Key;
		std::string Name;

		bool operator==(const ModelOwnClip&) const = default;
	};

	// The clips kept beside a model: "<model file>.stkeys" ("RobotExpressive.glb.stkeys"), which holds what was made for the
	// model outside its own file and is never made again from it, so it is committed with the model. It is no asset: the
	// model's import reads it and merges it into the model's own clips (GltfImporter), and it moves, is copied and goes to
	// the trash with the model (AssetImporter::GetCompanionExtensions). Without it the model has its own clips.
	//
	// The operations change the file in memory; EditorAssetManager::WriteCompanion stores it. `own` is always what the model's
	// own file has (GltfImporter::FindOwnClips).
	//
	// Format, little-endian: the magic "STKY", the version, the size and CRC-32C of the index, the index as JSON (every field
	// but the keys, whose offset, size and CRC-32C it holds), then the keys. Files are untrusted input: Deserialize
	// validates everything.
	class ModelClipFile
	{
	public:
		static constexpr std::string_view c_Extension = ".stkeys";
		static constexpr std::string_view c_SubAssetPrefix = "Animation/"; // A clip's sub-asset key is this and its Key
		static constexpr uint32_t c_Version = 2; // 2: drafts. A file without them stays readable by the Stratas that knew only 1
		static constexpr size_t c_MaxClips = 4096;
		static constexpr size_t c_MaxNameLength = 1024;
		static constexpr size_t c_MaxIndexSize = 16u << 20;
		static constexpr size_t c_MaxLinkLength = 4096;

		std::string Blend; // The Blender file the clips come from, relative to the model's folder (IsLink); empty: none
		double FrameRate = 0.0; // Of that file, frames per second; 0: unknown
		std::vector<ModelClip> Clips; // Unique keys

		bool operator==(const ModelClipFile&) const = default;

		std::vector<uint8_t> Serialize() const;
		// Nothing, with the reason, for a damaged or newer file. A clip whose keys alone are damaged keeps its entry without
		// them and is named in outDamaged: whoever writes the file again would lose the keys for good.
		static std::optional<ModelClipFile> Deserialize(std::span<const uint8_t> data, std::string* outError = nullptr,
			std::vector<std::string>* outDamaged = nullptr);

		// Whether a text can be Blend: a relative path to a .blend with '/' separators. A project may come from someone else, and the
		// editor looks at the file: no other machine, drive or root can be named. The folder above the project can ("../../Art/Robot.blend"),
		// where people keep their work files.
		static bool IsLink(std::string_view text);
		// The whole path of a link in a model's folder. Empty for what is no link, and for one that climbs to the top of the drive: what
		// lies there differs between machines, and on some systems it names others ("/net/<host>").
		static std::filesystem::path ResolveLink(std::string_view link, const std::filesystem::path& folder);

		const ModelClip* Find(std::string_view key) const;

		// A clip the model has with this file: its own ones first, each at its place in `own`, then the others in the file's order.
		struct ListedClip
		{
			std::string Key;
			std::string Name;
			ModelClipOrigin Origin = ModelClipOrigin::Model;
			const ModelClip* Entry = nullptr; // Null for a clip only the model's file knows
		};
		std::vector<ListedClip> List(std::span<const ModelOwnClip> own) const;

		// An action of the Blender file, as the exporting script reports it.
		struct Action
		{
			std::string Name;
			std::string Key; // The key the script stored in the action (a copied action carries its source's); empty: none
			std::string Fingerprint;
			std::vector<uint8_t> Keys; // Empty: not exported, the action is only listed
		};
		enum class ActionResult : uint8_t
		{
			Unchanged = 0,
			Added,
			Changed,
			Declined, // Its present version was removed or gone back from
			Missing   // The file has a clip from Blender whose action is gone: kept as it is
		};
		struct ActionReport
		{
			std::string Key;
			std::string Name;
			ActionResult Result = ActionResult::Unchanged;
			std::string RenamedFrom; // The earlier name, when the action's rename renamed the clip
		};
		// Takes what a saved Blender file holds, every action of it: one entry of the report per action, in order, then the
		// missing clips. An action belongs to the clip whose key it carries (of several, the one the clip knows by name, then by
		// fingerprint, then the first; the others are copies), else to the clip that knows it by name, else by fingerprint;
		// the rest are new clips. A rename in Blender renames the clip unless a person gave it another name in Strata.
		std::vector<ActionReport> TakeActions(std::span<const Action> reported, std::span<const ModelOwnClip> own);

		// Gives a clip another name, without the blanks around it. False, with the reason, for unknown clips and for names that are
		// empty, too long, hold control characters or that another clip has (upper and lower case count as the same).
		bool Rename(std::string_view key, const std::string& newName, std::span<const ModelOwnClip> own, std::string* outError = nullptr);
		// The key a new clip of this name gets, the name without the blanks around it where that is free. Empty, with the reason, for a
		// name Rename would refuse.
		std::string FindKeyForNewClip(const std::string& name, std::span<const ModelOwnClip> own, std::string* outError = nullptr) const;
		// Remembers that a person does not want an action's version: TakeActions leaves the clip as it is until the action changes
		// again. For a key the model has no clip of, that clip is not added until then.
		void Decline(const std::string& key, const std::string& action, const std::string& fingerprint, std::span<const ModelOwnClip> own);
		// Adds a clip that follows another one, left and right swapped. Returns its key; empty, with the reason, when the clip
		// is unknown or itself a mirror, or the name cannot be used.
		std::string AddMirror(std::string_view key, const std::string& newName, std::span<const ModelOwnClip> own, std::string* outError = nullptr);
		// Adds a clip drafted from another one of the model's own or from Blender, or gives a draft other settings. AddDraft returns its
		// key; empty, with the reason, as AddMirror.
		std::string AddDraft(std::string_view key, const std::string& newName, const ClipDraftSettings& settings, std::span<const ModelOwnClip> own,
			std::string* outError = nullptr);
		bool SetDraft(std::string_view key, const ClipDraftSettings& settings, std::string* outError = nullptr);
		// Removes a clip that came from Blender, a mirror or a draft; its action's present version is declined, so that the next save
		// does not bring it back. A clip the model's file has too is the model's again. False, with the reason, for unknown
		// clips, those of the model's file, and those a mirror or a draft follows.
		bool Remove(std::string_view key, std::span<const ModelOwnClip> own, std::string* outError = nullptr);
		// Whether the model still has the clip after Remove: its own file has it too.
		static bool IsOwn(std::string_view key, std::span<const ModelOwnClip> own);
		// Puts an earlier version of a clip from Blender back (its keys and fingerprint); the present one is declined. False
		// when the file has no such clip or the earlier version no keys.
		bool GoBack(const ModelClip& earlier);
	};

	const char* ModelClipOriginToString(ModelClipOrigin origin);
	std::optional<ModelClipOrigin> ModelClipOriginFromString(std::string_view text);

	// "Models/Robot.glb" -> "Models/Robot.glb.stkeys".
	std::filesystem::path GetModelClipFilePath(const std::filesystem::path& modelPath);

}
