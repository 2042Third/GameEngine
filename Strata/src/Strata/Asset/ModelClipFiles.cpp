#include "stpch.h"
#include "Strata/Asset/ModelClipFiles.h"

#include "Strata/Core/BinaryStream.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Hash.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/StringUtils.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_Magic = 0x594B5453; // "STKY"
		constexpr uint32_t c_VersionWithoutDrafts = 1;

		struct ClipFileHeader
		{
			uint32_t Magic;
			uint32_t Version;
			uint32_t IndexSize;
			uint32_t IndexChecksum;
		};

		bool Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		}

		void StopFollowing(ModelClip& clip)
		{
			clip.MirrorOf.clear();
			clip.DraftOf.clear();
			clip.Draft = {};
		}

		// An entry that is there only because a removed clip's version is declined: the model has no such clip.
		bool IsRemoved(const ModelClip& clip, std::span<const ModelOwnClip> own)
		{
			return clip.Origin == ModelClipOrigin::Model && !ModelClipFile::IsOwn(clip.Key, own);
		}

		const ModelOwnClip* FindOwn(std::string_view key, std::span<const ModelOwnClip> own)
		{
			const auto it = std::find_if(own.begin(), own.end(), [key](const ModelOwnClip& clip) { return clip.Key == key; });
			return it != own.end() ? &*it : nullptr;
		}

		constexpr size_t c_NumberRoom = 16; // For a number after a text, or the repair of a character that a cut split

		// Text as the file can hold it: valid UTF-8 of about `limit` bytes at most. Made valid first, because that can lengthen
		// it, and again where the cut splits a character.
		std::string CleanText(const std::string& text, size_t limit)
		{
			return StringUtils::MakeValidUTF8(StringUtils::MakeValidUTF8(text).substr(0, limit));
		}

		// `name`, or "name 2", "name 3"..., whichever `taken` does not hold.
		std::string MakeUnique(const std::string& name, const std::unordered_set<std::string>& taken)
		{
			if (!taken.contains(name))
				return name;
			const std::string base = CleanText(name, ModelClipFile::c_MaxNameLength - 2 * c_NumberRoom);
			std::string candidate = name;
			for (uint32_t number = 2; taken.contains(candidate); number++)
				candidate = fmt::format("{} {}", base, number);
			return candidate;
		}

		bool IsControlCharacter(char character)
		{
			return static_cast<unsigned char>(character) < 0x20 || character == 0x7F;
		}

		// The names people see, but for one clip's.
		std::unordered_set<std::string> GetShownNames(const ModelClipFile& file, std::span<const ModelOwnClip> own, std::string_view except)
		{
			std::unordered_set<std::string> names;
			for (ModelClipFile::ListedClip& clip : file.List(own))
			{
				if (clip.Key != except)
					names.insert(std::move(clip.Name));
			}
			return names;
		}

		std::string MakeUniqueKey(const ModelClipFile& file, std::span<const ModelOwnClip> own, const std::string& name)
		{
			std::unordered_set<std::string> keys;
			for (const ModelClip& clip : file.Clips)
				keys.insert(clip.Key);
			for (const ModelOwnClip& clip : own)
				keys.insert(clip.Key);
			return MakeUnique(name, keys);
		}

		// Without the blanks around it.
		std::string Trim(const std::string& text)
		{
			const size_t first = text.find_first_not_of(' ');
			return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(' ') - first + 1);
		}

		// Text of an action as a clip's name: one line, never empty, half the limit at most, so that numbers after it fit.
		std::string CleanName(const std::string& text)
		{
			std::string name = text;
			std::replace_if(name.begin(), name.end(), IsControlCharacter, ' ');
			name = Trim(CleanText(Trim(name), ModelClipFile::c_MaxNameLength / 2));
			return name.empty() ? std::string("Clip") : name;
		}

		ModelClip MakeOwnEntry(const ModelOwnClip& own)
		{
			ModelClip clip;
			clip.Key = own.Key;
			clip.Name = own.Name;
			clip.Action = CleanName(own.Name); // As TakeActions reads an action's name
			return clip;
		}

		// An entry that says nothing the model's own file does not.
		bool IsRedundant(const ModelClip& clip, std::span<const ModelOwnClip> own)
		{
			const ModelOwnClip* original = FindOwn(clip.Key, own);
			return original && clip.Origin == ModelClipOrigin::Model && clip.Declined.empty() && clip.Name == original->Name
				&& (clip.Action.empty() || clip.Action == CleanName(original->Name));
		}

		bool CheckName(const ModelClipFile& file, std::span<const ModelOwnClip> own, std::string_view key, const std::string& name, std::string* outError)
		{
			if (name.empty())
				return Fail(outError, "A clip needs a name");
			if (std::any_of(name.begin(), name.end(), IsControlCharacter))
				return Fail(outError, "A clip's name is one line, without tabs or other control characters");
			if (name.size() > ModelClipFile::c_MaxNameLength)
				return Fail(outError, fmt::format("The name is longer than {} bytes", ModelClipFile::c_MaxNameLength));
			if (StringUtils::MakeValidUTF8(name) != name)
				return Fail(outError, "The name is not valid UTF-8");
			for (const std::string& other : GetShownNames(file, own, key))
			{
				// In a list people cannot tell them apart.
				if (StringUtils::EqualsIgnoreCase(other, name))
					return Fail(outError, fmt::format("The model already has a clip named '{}'", other));
			}
			return true;
		}

	}

	const char* ModelClipOriginToString(ModelClipOrigin origin)
	{
		switch (origin)
		{
			case ModelClipOrigin::Model:   return "Model";
			case ModelClipOrigin::Blender: return "Blender";
			case ModelClipOrigin::Mirror:  return "Mirror";
			case ModelClipOrigin::Draft:   return "Draft";
		}
		return "Model";
	}

	std::optional<ModelClipOrigin> ModelClipOriginFromString(std::string_view text)
	{
		for (ModelClipOrigin origin : { ModelClipOrigin::Model, ModelClipOrigin::Blender, ModelClipOrigin::Mirror, ModelClipOrigin::Draft })
		{
			if (text == ModelClipOriginToString(origin))
				return origin;
		}
		return std::nullopt;
	}

	std::filesystem::path GetModelClipFilePath(const std::filesystem::path& modelPath)
	{
		std::filesystem::path path = modelPath;
		path += ModelClipFile::c_Extension;
		return path;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Storing
	////////////////////////////////////////////////////////////////////////////////

	std::vector<uint8_t> ModelClipFile::Serialize() const
	{
		nlohmann::json clips = nlohmann::json::array();
		uint64_t offset = 0;
		for (const ModelClip& clip : Clips)
		{
			nlohmann::json entry = { { "Key", clip.Key }, { "Name", clip.Name }, { "Origin", ModelClipOriginToString(clip.Origin) } };
			auto add = [&entry](const char* name, const std::string& value)
			{
				if (!value.empty())
					entry[name] = value;
			};
			add("Action", clip.Action);
			add("MirrorOf", clip.MirrorOf);
			add("DraftOf", clip.DraftOf);
			if (clip.Origin == ModelClipOrigin::Draft)
				entry["Draft"] = { { "Turn", clip.Draft.Turn }, { "Stride", clip.Draft.Stride }, { "HipTurn", clip.Draft.HipTurn } };
			add("Fingerprint", clip.Fingerprint);
			add("Declined", clip.Declined);
			if (!clip.Keys.empty())
			{
				entry["Keys"] = { { "Offset", offset }, { "Size", clip.Keys.size() }, { "Checksum", Hash::CRC32C(clip.Keys) } };
				offset += clip.Keys.size();
			}
			clips.push_back(std::move(entry));
		}
		const std::string index = JsonUtils::Dump({ { "Blend", Blend }, { "FrameRate", FrameRate }, { "Clips", std::move(clips) } });
		const std::span<const uint8_t> indexBytes(reinterpret_cast<const uint8_t*>(index.data()), index.size());
		BinaryWriter writer;
		const bool drafts = std::any_of(Clips.begin(), Clips.end(), [](const ModelClip& clip) { return clip.Origin == ModelClipOrigin::Draft; });
		writer.Write(ClipFileHeader { c_Magic, drafts ? c_Version : c_VersionWithoutDrafts, static_cast<uint32_t>(index.size()), Hash::CRC32C(indexBytes) });
		writer.WriteBytes(index.data(), index.size());
		for (const ModelClip& clip : Clips)
			writer.WriteBytes(clip.Keys.data(), clip.Keys.size());
		return writer.TakeData();
	}

	std::optional<ModelClipFile> ModelClipFile::Deserialize(std::span<const uint8_t> data, std::string* outError, std::vector<std::string>* outDamaged)
	{
		auto fail = [outError](std::string message) -> std::optional<ModelClipFile>
		{
			Fail(outError, std::move(message));
			return std::nullopt;
		};

		BinaryReader reader(data);
		const ClipFileHeader header = reader.Read<ClipFileHeader>();
		if (!reader.IsValid() || header.Magic != c_Magic)
			return fail("it is no clip file");
		if (header.Version == 0 || header.Version > c_Version)
			return fail(fmt::format("it was written by a newer version of Strata (format {}, this one reads {})", header.Version, c_Version));
		if (header.IndexSize > c_MaxIndexSize || header.IndexSize > data.size() - sizeof(ClipFileHeader))
			return fail("it is cut short");
		const std::span<const uint8_t> indexBytes = data.subspan(sizeof(ClipFileHeader), header.IndexSize);
		const std::span<const uint8_t> keys = data.subspan(sizeof(ClipFileHeader) + header.IndexSize);
		if (Hash::CRC32C(indexBytes) != header.IndexChecksum)
			return fail("its list of clips is damaged");
		const std::optional<nlohmann::json> index = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(indexBytes.data()), indexBytes.size()));
		const nlohmann::json* clips = index && index->is_object() ? JsonUtils::Find(*index, "Clips") : nullptr;
		if (!clips || !clips->is_array() || clips->size() > c_MaxClips)
			return fail("its list of clips cannot be read");

		ModelClipFile file;
		file.Blend = JsonUtils::GetString(*index, "Blend");
		if (!file.Blend.empty() && !IsLink(file.Blend))
		{
			ST_CORE_WARN("A clip file names a Blender file that is no relative path to a .blend; it is ignored");
			file.Blend.clear();
		}
		if (const nlohmann::json* rate = JsonUtils::Find(*index, "FrameRate"); rate && rate->is_number())
			file.FrameRate = rate->get<double>();
		if (!std::isfinite(file.FrameRate) || file.FrameRate < 0.0)
			file.FrameRate = 0.0;
		std::unordered_set<std::string> known;
		for (const nlohmann::json& entry : *clips)
		{
			if (!entry.is_object())
				return fail("its list of clips cannot be read");
			ModelClip clip;
			clip.Key = JsonUtils::GetString(entry, "Key");
			clip.Name = JsonUtils::GetString(entry, "Name");
			clip.Action = JsonUtils::GetString(entry, "Action");
			clip.MirrorOf = JsonUtils::GetString(entry, "MirrorOf");
			clip.DraftOf = JsonUtils::GetString(entry, "DraftOf");
			clip.Fingerprint = JsonUtils::GetString(entry, "Fingerprint");
			clip.Declined = JsonUtils::GetString(entry, "Declined");
			const std::optional<ModelClipOrigin> origin = ModelClipOriginFromString(JsonUtils::GetString(entry, "Origin"));
			if (clip.Key.empty() || clip.Name.empty() || !origin || (*origin == ModelClipOrigin::Mirror && clip.MirrorOf.empty())
				|| (*origin == ModelClipOrigin::Draft && clip.DraftOf.empty()))
				return fail("a clip in it lacks its key, name or origin");
			for (const std::string* text : { &clip.Key, &clip.Name, &clip.Action, &clip.MirrorOf, &clip.DraftOf, &clip.Fingerprint, &clip.Declined })
			{
				if (text->size() > c_MaxNameLength)
					return fail("a clip in it has a name that is too long");
			}
			if (!known.insert(clip.Key).second)
				return fail(fmt::format("it holds the clip '{}' twice", clip.Key));
			clip.Origin = *origin;
			if (const nlohmann::json* draft = JsonUtils::Find(entry, "Draft"); clip.Origin == ModelClipOrigin::Draft && draft && draft->is_object())
			{
				clip.Draft.Turn = JsonUtils::GetFloat(*draft, "Turn", clip.Draft.Turn);
				clip.Draft.Stride = JsonUtils::GetFloat(*draft, "Stride", clip.Draft.Stride);
				clip.Draft.HipTurn = JsonUtils::GetFloat(*draft, "HipTurn", clip.Draft.HipTurn);
				if (!clip.Draft.IsValid())
					return fail(fmt::format("the draft '{}' has settings out of range", clip.Name));
			}
			if (clip.Origin == ModelClipOrigin::Blender)
			{
				const nlohmann::json* stored = JsonUtils::Find(entry, "Keys");
				const uint64_t offset = stored && stored->is_object() ? JsonUtils::GetUInt(*stored, "Offset", UINT64_MAX) : UINT64_MAX;
				const uint64_t size = stored && stored->is_object() ? JsonUtils::GetUInt(*stored, "Size", 0) : 0;
				const bool inside = size > 0 && offset <= keys.size() && size <= keys.size() - offset;
				const std::span<const uint8_t> bytes = inside ? keys.subspan(static_cast<size_t>(offset), static_cast<size_t>(size)) : std::span<const uint8_t>();
				if (inside && Hash::CRC32C(bytes) == JsonUtils::GetUInt(*stored, "Checksum", UINT64_MAX))
					clip.Keys.assign(bytes.begin(), bytes.end());
				else if (outDamaged)
					outDamaged->push_back(clip.Name);
			}
			file.Clips.push_back(std::move(clip));
		}
		return file;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Clips
	////////////////////////////////////////////////////////////////////////////////

	bool ModelClipFile::IsLink(std::string_view text)
	{
		constexpr std::string_view c_BlendExtension = ".blend";
		if (text.empty() || text.size() > c_MaxLinkLength || text.front() == '/' || text.find_first_of("\\:") != std::string_view::npos)
			return false;
		if (std::any_of(text.begin(), text.end(), IsControlCharacter) || StringUtils::MakeValidUTF8(text) != text)
			return false;
		for (size_t start = 0; start < text.size();)
		{
			const size_t end = std::min(text.find('/', start), text.size());
			if (FileSystem::IsReservedDeviceName(text.substr(start, end - start)))
				return false;
			start = end + 1;
		}
		const std::string_view name = text.substr(text.rfind('/') + 1); // All of it without a '/': npos + 1 is 0
		return name.size() > c_BlendExtension.size() && StringUtils::EqualsIgnoreCase(name.substr(name.size() - c_BlendExtension.size()), c_BlendExtension);
	}

	std::filesystem::path ModelClipFile::ResolveLink(std::string_view link, const std::filesystem::path& folder)
	{
		if (!IsLink(link))
			return {};
		const std::filesystem::path relative = FileSystem::FromUTF8(link).lexically_normal();
		const std::filesystem::path base = FileSystem::RemoveTrailingSeparators(folder.lexically_normal());
		const std::filesystem::path below = base.relative_path();
		const auto climbs = std::count(relative.begin(), relative.end(), std::filesystem::path(".."));
		if (climbs > 0 && climbs >= std::distance(below.begin(), below.end()))
			return {};
		return (base / relative).lexically_normal();
	}

	const ModelClip* ModelClipFile::Find(std::string_view key) const
	{
		const auto it = std::find_if(Clips.begin(), Clips.end(), [key](const ModelClip& clip) { return clip.Key == key; });
		return it != Clips.end() ? &*it : nullptr;
	}

	bool ModelClipFile::IsOwn(std::string_view key, std::span<const ModelOwnClip> own)
	{
		return FindOwn(key, own) != nullptr;
	}

	std::vector<ModelClipFile::ListedClip> ModelClipFile::List(std::span<const ModelOwnClip> own) const
	{
		std::unordered_map<std::string_view, const ModelClip*> entries;
		for (const ModelClip& clip : Clips)
			entries.emplace(clip.Key, &clip);
		std::vector<ListedClip> list;
		list.reserve(own.size() + Clips.size());
		std::unordered_set<std::string_view> listed;
		for (const ModelOwnClip& clip : own)
		{
			listed.insert(clip.Key);
			const auto found = entries.find(clip.Key);
			if (found == entries.end())
				list.push_back({ clip.Key, clip.Name, ModelClipOrigin::Model, nullptr });
			else
				list.push_back({ clip.Key, found->second->Name, found->second->Origin, found->second });
		}
		for (const ModelClip& clip : Clips)
		{
			// Neither the model's nor anyone else's: only its declined version is remembered.
			if (clip.Origin != ModelClipOrigin::Model && !listed.contains(clip.Key))
				list.push_back({ clip.Key, clip.Name, clip.Origin, &clip });
		}
		return list;
	}

	std::vector<ModelClipFile::ActionReport> ModelClipFile::TakeActions(std::span<const Action> reported, std::span<const ModelOwnClip> own)
	{
		// As they are stored: a name is what the clip file can hold, everywhere the same.
		struct NamedAction
		{
			std::string Name;
			std::string Key;
			std::string Fingerprint;
			const std::vector<uint8_t>* Keys;
		};
		std::vector<NamedAction> actions;
		actions.reserve(reported.size());
		for (const Action& action : reported)
			actions.push_back({ CleanName(action.Name), CleanText(action.Key, c_MaxNameLength - c_NumberRoom),
				CleanText(action.Fingerprint, c_MaxNameLength - c_NumberRoom), &action.Keys });

		// Every clip an action can belong to: the model's own ones too, whose names in the file are what Blender's import made
		// of them. Entries that say nothing are dropped again at the end.
		for (const ModelOwnClip& clip : own)
		{
			if (!Find(clip.Key) && Clips.size() < c_MaxClips)
				Clips.push_back(MakeOwnEntry(clip));
			else if (auto it = std::find_if(Clips.begin(), Clips.end(), [&clip](const ModelClip& entry) { return entry.Key == clip.Key; });
				it != Clips.end() && it->Action.empty() && it->Origin == ModelClipOrigin::Model)
				it->Action = CleanName(clip.Name);
		}

		constexpr size_t c_None = SIZE_MAX;
		std::vector<size_t> clipOf(actions.size(), c_None);
		std::unordered_map<size_t, size_t> actionOf; // By clip
		auto assign = [&](size_t action, size_t clip)
		{
			clipOf[action] = clip;
			actionOf.emplace(clip, action);
		};

		std::unordered_set<std::string_view> actionNames;
		for (const NamedAction& action : actions)
			actionNames.insert(action.Name);

		// By the key an action carries.
		for (size_t clip = 0; clip < Clips.size(); clip++)
		{
			size_t first = c_None;
			size_t byName = c_None;
			size_t byFingerprint = c_None;
			for (size_t action = 0; action < actions.size(); action++)
			{
				if (actions[action].Key != Clips[clip].Key)
					continue;
				first = std::min(first, action);
				if (!Clips[clip].Action.empty() && actions[action].Name == Clips[clip].Action)
					byName = std::min(byName, action);
				if (!Clips[clip].Fingerprint.empty() && actions[action].Fingerprint == Clips[clip].Fingerprint)
					byFingerprint = std::min(byFingerprint, action);
			}
			const size_t found = byName != c_None ? byName : byFingerprint != c_None ? byFingerprint : first;
			if (found != c_None)
				assign(found, clip);
		}
		// By name, then by fingerprint where the clip's own action is gone (a rename in a file whose actions carry no keys).
		for (size_t action = 0; action < actions.size(); action++)
		{
			for (size_t clip = 0; clip < Clips.size() && clipOf[action] == c_None; clip++)
			{
				if (!actionOf.contains(clip) && Clips[clip].Action == actions[action].Name && !Clips[clip].Action.empty())
					assign(action, clip);
			}
		}
		for (size_t action = 0; action < actions.size(); action++)
		{
			for (size_t clip = 0; clip < Clips.size() && clipOf[action] == c_None && !actions[action].Fingerprint.empty(); clip++)
			{
				if (!actionOf.contains(clip) && Clips[clip].Fingerprint == actions[action].Fingerprint && !actionNames.contains(Clips[clip].Action))
					assign(action, clip);
			}
		}

		std::vector<ActionReport> report;
		report.reserve(actions.size());
		for (size_t index = 0; index < actions.size(); index++)
		{
			const NamedAction& action = actions[index];
			const std::string& name = action.Name;
			ActionReport entry;
			if (clipOf[index] == c_None)
			{
				// An action that is only listed has no keys to make a clip of.
				if (action.Keys->empty() || Clips.size() >= c_MaxClips)
				{
					entry.Name = name;
					report.push_back(std::move(entry));
					continue;
				}
				const bool keyIsFree = !action.Key.empty() && !Find(action.Key);
				ModelClip clip;
				clip.Key = keyIsFree ? action.Key : MakeUniqueKey(*this, own, name);
				clip.Name = MakeUnique(name, GetShownNames(*this, own, {}));
				clip.Action = action.Name;
				clip.Origin = ModelClipOrigin::Blender;
				clip.Fingerprint = action.Fingerprint;
				clip.Keys = *action.Keys;
				entry.Key = clip.Key;
				entry.Name = clip.Name;
				entry.Result = ActionResult::Added;
				report.push_back(std::move(entry));
				Clips.push_back(std::move(clip));
				continue;
			}

			ModelClip& clip = Clips[clipOf[index]];
			entry.Key = clip.Key;
			const bool wasRemoved = IsRemoved(clip, own);
			if (action.Name != clip.Action)
			{
				// Named by the person in Strata, it keeps that name.
				if (clip.Name == clip.Action)
				{
					const std::string renamed = MakeUnique(name, GetShownNames(*this, own, clip.Key));
					if (!wasRemoved)
						entry.RenamedFrom = clip.Name;
					clip.Name = renamed;
				}
				clip.Action = action.Name;
			}
			const bool same = !action.Fingerprint.empty() && action.Fingerprint == clip.Fingerprint && clip.Origin == ModelClipOrigin::Blender
				&& !clip.Keys.empty();
			if (!action.Fingerprint.empty() && action.Fingerprint == clip.Declined)
			{
				entry.Result = ActionResult::Declined;
			}
			else if (!action.Keys->empty() && !same)
			{
				entry.Result = wasRemoved ? ActionResult::Added : ActionResult::Changed;
				clip.Origin = ModelClipOrigin::Blender;
				StopFollowing(clip);
				clip.Fingerprint = action.Fingerprint;
				clip.Declined.clear();
				clip.Keys = *action.Keys;
				if (wasRemoved)
					clip.Name = MakeUnique(clip.Name, GetShownNames(*this, own, clip.Key));
			}
			entry.Name = clip.Name;
			report.push_back(std::move(entry));
		}
		for (size_t clip = 0; clip < Clips.size(); clip++)
		{
			const bool taken = std::any_of(report.begin(), report.end(), [&](const ActionReport& entry) { return entry.Key == Clips[clip].Key; });
			if (!taken && Clips[clip].Origin == ModelClipOrigin::Blender)
			{
				ActionReport entry;
				entry.Key = Clips[clip].Key;
				entry.Name = Clips[clip].Name;
				entry.Result = ActionResult::Missing;
				report.push_back(std::move(entry));
			}
		}
		std::erase_if(Clips, [&](const ModelClip& clip) { return IsRedundant(clip, own); });
		return report;
	}

	bool ModelClipFile::Rename(std::string_view key, const std::string& newName, std::span<const ModelOwnClip> own, std::string* outError)
	{
		const std::string name = Trim(newName);
		auto it = std::find_if(Clips.begin(), Clips.end(), [key](const ModelClip& clip) { return clip.Key == key; });
		const ModelOwnClip* original = FindOwn(key, own);
		if (it == Clips.end() ? !original : IsRemoved(*it, own))
			return Fail(outError, fmt::format("The model has no clip '{}'", key));
		if (!CheckName(*this, own, key, name, outError))
			return false;
		if (it == Clips.end())
		{
			if (Clips.size() >= c_MaxClips)
				return Fail(outError, fmt::format("A model keeps at most {} clips beside it", c_MaxClips));
			Clips.push_back(MakeOwnEntry(*original));
			it = Clips.end() - 1;
		}
		it->Name = name;
		if (IsRedundant(*it, own))
			Clips.erase(it);
		return true;
	}

	std::string ModelClipFile::FindKeyForNewClip(const std::string& name, std::span<const ModelOwnClip> own, std::string* outError) const
	{
		const std::string trimmed = Trim(name);
		return CheckName(*this, own, {}, trimmed, outError) ? MakeUniqueKey(*this, own, trimmed) : std::string();
	}

	void ModelClipFile::Decline(const std::string& key, const std::string& action, const std::string& fingerprint, std::span<const ModelOwnClip> own)
	{
		auto it = std::find_if(Clips.begin(), Clips.end(), [&key](const ModelClip& clip) { return clip.Key == key; });
		if (it == Clips.end())
		{
			if (Clips.size() >= c_MaxClips)
				return;
			const ModelOwnClip* original = FindOwn(key, own);
			it = Clips.insert(Clips.end(), original ? MakeOwnEntry(*original) : ModelClip { CleanText(key, c_MaxNameLength - c_NumberRoom), CleanName(action), CleanName(action) });
		}
		it->Declined = CleanText(fingerprint, c_MaxNameLength - c_NumberRoom);
	}

	std::string ModelClipFile::AddMirror(std::string_view key, const std::string& newName, std::span<const ModelOwnClip> own, std::string* outError)
	{
		const std::string name = Trim(newName);
		const std::vector<ListedClip> list = List(own);
		const auto find = [&list](std::string_view wanted) { return std::find_if(list.begin(), list.end(), [wanted](const ListedClip& clip) { return clip.Key == wanted; }); };
		const auto source = find(key);
		if (source == list.end())
			Fail(outError, fmt::format("The model has no clip '{}'", key));
		else if (source->Origin == ModelClipOrigin::Mirror)
		{
			const auto original = find(source->Entry->MirrorOf);
			Fail(outError, fmt::format("'{}' is itself a mirrored clip: mirror '{}' instead", source->Name, original != list.end() ? original->Name : source->Entry->MirrorOf));
		}
		else if (Clips.size() >= c_MaxClips)
			Fail(outError, fmt::format("A model keeps at most {} clips beside it", c_MaxClips));
		else if (CheckName(*this, own, {}, name, outError))
		{
			ModelClip clip;
			clip.Key = MakeUniqueKey(*this, own, name);
			clip.Name = name;
			clip.Origin = ModelClipOrigin::Mirror;
			clip.MirrorOf = key;
			Clips.push_back(clip);
			return clip.Key;
		}
		return {};
	}

	std::string ModelClipFile::AddDraft(std::string_view key, const std::string& newName, const ClipDraftSettings& settings, std::span<const ModelOwnClip> own,
		std::string* outError)
	{
		const std::string name = Trim(newName);
		const std::vector<ListedClip> list = List(own);
		const auto find = [&list](std::string_view wanted) { return std::find_if(list.begin(), list.end(), [wanted](const ListedClip& clip) { return clip.Key == wanted; }); };
		const auto source = find(key);
		if (source == list.end())
			Fail(outError, fmt::format("The model has no clip '{}'", key));
		else if (source->Entry && source->Entry->FollowsClip())
		{
			// A mirror image of a draft: what the draft was made from.
			auto original = find(source->Entry->GetSource());
			if (original != list.end() && original->Entry && original->Entry->FollowsClip())
				original = find(original->Entry->GetSource());
			Fail(outError, fmt::format("'{}' is itself made from another clip: draft from '{}' instead", source->Name,
				original != list.end() ? original->Name : source->Entry->GetSource()));
		}
		else if (!settings.IsValid())
			Fail(outError, "The draft's settings are out of range");
		else if (Clips.size() >= c_MaxClips)
			Fail(outError, fmt::format("A model keeps at most {} clips beside it", c_MaxClips));
		else if (CheckName(*this, own, {}, name, outError))
		{
			ModelClip clip;
			clip.Key = MakeUniqueKey(*this, own, name);
			clip.Name = name;
			clip.Origin = ModelClipOrigin::Draft;
			clip.DraftOf = key;
			clip.Draft = settings;
			Clips.push_back(clip);
			return clip.Key;
		}
		return {};
	}

	bool ModelClipFile::SetDraft(std::string_view key, const ClipDraftSettings& settings, std::string* outError)
	{
		const auto it = std::find_if(Clips.begin(), Clips.end(), [key](const ModelClip& clip) { return clip.Key == key; });
		if (it == Clips.end() || it->Origin != ModelClipOrigin::Draft)
			return Fail(outError, fmt::format("The model has no draft '{}'", key));
		if (!settings.IsValid())
			return Fail(outError, "The draft's settings are out of range");
		it->Draft = settings;
		return true;
	}

	bool ModelClipFile::Remove(std::string_view key, std::span<const ModelOwnClip> own, std::string* outError)
	{
		const auto it = std::find_if(Clips.begin(), Clips.end(), [key](const ModelClip& clip) { return clip.Key == key; });
		const bool isOwn = IsOwn(key, own);
		if (it == Clips.end() ? !isOwn : IsRemoved(*it, own))
			return Fail(outError, fmt::format("The model has no clip '{}'", key));
		if (it == Clips.end() || it->Origin == ModelClipOrigin::Model)
		{
			const std::string& there = FindOwn(key, own)->Name;
			const std::string& name = it == Clips.end() ? there : it->Name;
			return Fail(outError, fmt::format("'{}' belongs to the model's own file{} and stays. Clips you do not use do no harm", name,
				name == there ? std::string() : fmt::format(" (there: '{}')", there)));
		}
		if (!isOwn)
		{
			for (const ModelClip& clip : Clips)
			{
				if (clip.FollowsClip() && clip.GetSource() == key)
					return Fail(outError, fmt::format("'{}' is made from '{}': remove it first", clip.Name, it->Name));
			}
		}
		if (it->Origin == ModelClipOrigin::Blender && !it->Fingerprint.empty())
			it->Declined = std::exchange(it->Fingerprint, {});
		it->Origin = ModelClipOrigin::Model;
		StopFollowing(*it);
		it->Fingerprint.clear();
		it->Keys.clear();
		if (IsRedundant(*it, own) || (!isOwn && it->Declined.empty()))
			Clips.erase(it);
		return true;
	}

	bool ModelClipFile::GoBack(const ModelClip& earlier)
	{
		const auto it = std::find_if(Clips.begin(), Clips.end(), [&earlier](const ModelClip& clip) { return clip.Key == earlier.Key; });
		if (it == Clips.end() || earlier.Keys.empty())
			return false;
		if (!it->Fingerprint.empty() && it->Fingerprint != earlier.Fingerprint)
			it->Declined = it->Fingerprint;
		it->Origin = ModelClipOrigin::Blender;
		StopFollowing(*it);
		it->Fingerprint = earlier.Fingerprint;
		it->Keys = earlier.Keys;
		return true;
	}

}
