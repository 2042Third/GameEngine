#include "Editor/Blender/BlenderLink.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Hash.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Platform.h>
#include <Strata/Network/EditorSession.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <system_error>

namespace Strata
{

	namespace
	{

		constexpr size_t c_MaxSessionFile = size_t(4) << 20;
		// How much later than a file its writer may seem to have started: file systems keep times to two seconds at worst.
		constexpr double c_ClockSlack = 10.0;

		std::string GetText(const nlohmann::json& object, std::string_view key)
		{
			return JsonUtils::GetString(object, key);
		}

		uint64_t GetCount(const nlohmann::json& object, std::string_view key)
		{
			const nlohmann::json* value = JsonUtils::Find(object, key);
			return value && value->is_number_unsigned() ? value->get<uint64_t>() : 0;
		}

		std::optional<double> GetRate(const nlohmann::json& object, std::string_view key)
		{
			const nlohmann::json* value = JsonUtils::Find(object, key);
			if (!value || !value->is_number() || !std::isfinite(value->get<double>()) || value->get<double>() <= 0.0)
				return std::nullopt;
			return value->get<double>();
		}

		// Calls `read` with every object of an array.
		template<typename Function>
		void ForEachObject(const nlohmann::json& object, std::string_view key, Function&& read)
		{
			const nlohmann::json* list = JsonUtils::Find(object, key);
			if (!list || !list->is_array())
				return;
			for (const nlohmann::json& entry : *list)
			{
				if (entry.is_object())
					read(entry);
			}
		}

		nlohmann::json PairsToJson(const std::vector<std::pair<std::string, std::string>>& pairs, const char* second)
		{
			nlohmann::json list = nlohmann::json::array();
			for (const auto& [key, value] : pairs)
				list.push_back({ { "Key", key }, { second, value } });
			return list;
		}

		std::vector<std::pair<std::string, std::string>> GetPairs(const nlohmann::json& object, std::string_view key, std::string_view second)
		{
			std::vector<std::pair<std::string, std::string>> pairs;
			ForEachObject(object, key, [&](const nlohmann::json& entry) { pairs.emplace_back(GetText(entry, "Key"), GetText(entry, second)); });
			return pairs;
		}

		// Whether the process that runs under an id now can have written a file: ids are given again, and a window that was killed
		// leaves its file behind.
		bool CanHaveWritten(uint32_t process, const std::filesystem::path& path)
		{
			if (process == 0 || !Platform::IsProcessAlive(process))
				return false;
			std::error_code error;
			const std::filesystem::file_time_type written = std::filesystem::last_write_time(path, error);
			const std::optional<double> age = Platform::GetProcessAge(process);
			if (error || !age)
				return true; // Nothing speaks against it
			return *age + c_ClockSlack >= std::chrono::duration<double>(std::filesystem::file_time_type::clock::now() - written).count();
		}

		std::vector<std::string> GetTexts(const nlohmann::json& object, std::string_view key)
		{
			std::vector<std::string> texts;
			if (const nlohmann::json* list = JsonUtils::Find(object, key); list && list->is_array())
			{
				for (const nlohmann::json& entry : *list)
				{
					if (entry.is_string())
						texts.push_back(entry.get<std::string>());
				}
			}
			return texts;
		}

		nlohmann::json ToJson(const BlenderActionVersion& version)
		{
			return { { "Key", version.Key }, { "Action", version.Action }, { "Fingerprint", version.Fingerprint } };
		}

		BlenderActionVersion ReadVersion(const nlohmann::json& object)
		{
			return { GetText(object, "Key"), GetText(object, "Action"), GetText(object, "Fingerprint") };
		}

		std::optional<nlohmann::json> ReadObject(const std::filesystem::path& path)
		{
			const std::optional<std::string> text = Platform::ReadRegularFile(path, c_MaxSessionFile);
			std::optional<nlohmann::json> json = text ? JsonUtils::Parse(*text) : std::nullopt;
			return json && json->is_object() ? std::move(json) : std::nullopt;
		}

		bool IsAbout(const nlohmann::json& content, const std::filesystem::path& blend)
		{
			const std::filesystem::path file = FileSystem::FromUTF8(GetText(content, "file"));
			return !file.empty() && (file.lexically_normal() == blend.lexically_normal() || FileSystem::IsSameFile(file, blend));
		}

	}

	nlohmann::json BlenderLinkState::ToJson() const
	{
		nlohmann::json json = { { "Version", 1 }, { "Blend", Blend }, { "Link", Link }, { "Own", Own }, { "SHA256", Sha256 }, { "Size", Seen.Size }, { "Time", Seen.Time },
			{ "OtherRest", OtherRest }, { "WarnedAboutScript", WarnedAboutScript }, { "Changed", Changed }, { "ChangedInWindow", ChangedInWindow }, { "Missing", Missing },
			{ "MissingLeft", MissingLeft }, { "Problem", Problem }, { "Uses", PairsToJson(Uses, "Use") }, { "Lost", PairsToJson(Lost, "Name") } };
		if (KeptRate)
			json["KeptRate"] = *KeptRate;
		if (AskedRate)
			json["AskedRate"] = *AskedRate;
		for (const char* list : { "Baselines", "Same", "Planned", "Waiting", "WholeObject", "WholeObjectLeft" })
			json[list] = nlohmann::json::array();
		for (const Baseline& baseline : Baselines)
		{
			json["Baselines"].push_back(Strata::ToJson(baseline.Version));
			json["Baselines"].back().update({ { "File", baseline.File }, { "Of", baseline.Of } });
		}
		for (const BlenderActionVersion& version : Same)
			json["Same"].push_back(Strata::ToJson(version));
		for (const BlenderActionVersion& version : WholeObject)
			json["WholeObject"].push_back(Strata::ToJson(version));
		for (const BlenderActionVersion& version : WholeObjectLeft)
			json["WholeObjectLeft"].push_back(Strata::ToJson(version));
		for (const BlenderPlannedClip& clip : Planned)
		{
			json["Planned"].push_back({ { "Key", clip.Key }, { "Name", clip.Name }, { "Mirror", clip.Mirror }, { "Use", clip.Use }, { "From", clip.From },
				{ "Seconds", clip.Seconds }, { "Frames", clip.Frames }, { "Saved", clip.Saved } });
		}
		for (const BlenderWaitingClip& clip : Waiting)
		{
			nlohmann::json entry = Strata::ToJson(clip.Version);
			entry.update({ { "Name", clip.Name }, { "New", clip.New }, { "Small", clip.Small }, { "Degrees", clip.Degrees } });
			json["Waiting"].push_back(std::move(entry));
		}
		return json;
	}

	BlenderLinkState BlenderLinkState::FromJson(const nlohmann::json& json)
	{
		BlenderLinkState state;
		if (!json.is_object())
			return state;
		state.Blend = GetText(json, "Blend");
		state.Link = GetText(json, "Link");
		state.Own = JsonUtils::GetBool(json, "Own", false);
		state.Sha256 = GetText(json, "SHA256");
		state.Seen.Size = GetCount(json, "Size");
		if (const nlohmann::json* time = JsonUtils::Find(json, "Time"); time && time->is_number_integer())
			state.Seen.Time = time->get<int64_t>();
		ForEachObject(json, "Baselines", [&state](const nlohmann::json& entry)
		{
			Baseline baseline { ReadVersion(entry), GetText(entry, "File"), GetText(entry, "Of") };
			// The project may come from someone else: a name leads nowhere but into the folder.
			if (!baseline.File.empty() && baseline.File.find_first_of("/\\:") == std::string::npos && baseline.File.find("..") == std::string::npos
				&& !FileSystem::IsReservedDeviceName(baseline.File))
			{
				state.Baselines.push_back(std::move(baseline));
			}
		});
		for (const auto& [name, list] : { std::pair("Same", &state.Same), std::pair("WholeObject", &state.WholeObject), std::pair("WholeObjectLeft", &state.WholeObjectLeft) })
			ForEachObject(json, name, [versions = list](const nlohmann::json& entry) { versions->push_back(ReadVersion(entry)); });
		ForEachObject(json, "Planned", [&state](const nlohmann::json& entry)
		{
			state.Planned.push_back({ GetText(entry, "Key"), GetText(entry, "Name"), GetText(entry, "Mirror"), GetText(entry, "Use"), GetText(entry, "From"),
				GetRate(entry, "Seconds").value_or(0.0), static_cast<uint32_t>(std::min<uint64_t>(GetCount(entry, "Frames"), UINT32_MAX)), JsonUtils::GetBool(entry, "Saved", false) });
		});
		state.Uses = GetPairs(json, "Uses", "Use");
		state.Lost = GetPairs(json, "Lost", "Name");
		ForEachObject(json, "Waiting", [&state](const nlohmann::json& entry)
		{
			state.Waiting.push_back({ ReadVersion(entry), GetText(entry, "Name"), JsonUtils::GetBool(entry, "New", false), JsonUtils::GetBool(entry, "Small", false),
				JsonUtils::GetFloat(entry, "Degrees", 0.0f) });
		});
		state.KeptRate = GetRate(json, "KeptRate");
		state.AskedRate = GetRate(json, "AskedRate");
		state.OtherRest = JsonUtils::GetBool(json, "OtherRest", false);
		state.WarnedAboutScript = JsonUtils::GetBool(json, "WarnedAboutScript", false);
		state.Changed = JsonUtils::GetBool(json, "Changed", false);
		state.ChangedInWindow = JsonUtils::GetBool(json, "ChangedInWindow", false);
		state.Missing = GetTexts(json, "Missing");
		state.MissingLeft = GetTexts(json, "MissingLeft");
		state.Problem = GetText(json, "Problem");
		return state;
	}

	const BlenderLinkState::Baseline* BlenderLinkState::FindBaseline(std::string_view key) const
	{
		const auto found = std::find_if(Baselines.begin(), Baselines.end(), [key](const Baseline& baseline) { return baseline.Version.Key == key; });
		return found != Baselines.end() ? &*found : nullptr;
	}

	nlohmann::json BlenderLinkState::MakeKnown(const ModelClipFile& file, std::span<const std::string> wanted) const
	{
		nlohmann::json known = nlohmann::json::array();
		auto add = [&known](const std::string& key, const std::string& action, const std::string& fingerprint)
		{
			if (!fingerprint.empty())
				known.push_back({ { "key", key }, { "action", action }, { "fingerprint", fingerprint } });
		};
		auto isWanted = [wanted](const std::string& key) { return std::find(wanted.begin(), wanted.end(), key) != wanted.end(); };
		for (const ModelClip& clip : file.Clips)
		{
			if (clip.Origin == ModelClipOrigin::Blender && !clip.Keys.empty())
				add(clip.Key, clip.Action, clip.Fingerprint);
			if (!isWanted(clip.Key))
				add(clip.Key, clip.Action, clip.Declined);
		}
		for (const Baseline& baseline : Baselines)
		{
			// Once a clip has other keys, the first version is a change like any other.
			if (IsPresent(baseline, file))
				add(baseline.Version.Key, baseline.Version.Action, baseline.Version.Fingerprint);
		}
		for (const BlenderActionVersion& version : Same)
			add(version.Key, version.Action, version.Fingerprint);
		for (const BlenderWaitingClip& clip : Waiting)
		{
			if (!isWanted(clip.Version.Key))
				add(clip.Version.Key, clip.Version.Action, clip.Version.Fingerprint);
		}
		return known;
	}

	bool BlenderLinkState::IsPresent(const Baseline& baseline, const ModelClipFile& file)
	{
		const ModelClip* clip = file.Find(baseline.Version.Key);
		if (!clip || clip->Origin == ModelClipOrigin::Model)
			return baseline.Of.empty();
		return clip->Origin == ModelClipOrigin::Blender && !baseline.Of.empty() && clip->Fingerprint == baseline.Of;
	}

	BlenderLinkState BlenderLinkState::StartOver(std::string blend, std::string link) const
	{
		BlenderLinkState state;
		state.Blend = std::move(blend);
		state.Link = std::move(link);
		state.Uses = Uses;
		state.Lost = Lost;
		return state;
	}

	void BlenderLinkState::ClearReport()
	{
		Changed = ChangedInWindow = false;
		AskedRate.reset();
		WholeObject.clear();
		Missing.clear();
		Problem.clear();
	}

	namespace BlenderWindow
	{

		std::filesystem::path GetDirectory()
		{
			if (const std::optional<std::filesystem::path> session = EditorSession::GetSessionDirectoryOverride())
				return *session / "BlenderWindows";
			const std::optional<std::filesystem::path> directory = Platform::FindUserDataDirectory("Strata");
			return directory ? *directory / "BlenderWindows" : std::filesystem::path();
		}

		std::filesystem::path GetFolder(const std::filesystem::path& projectDirectory, uint64_t model)
		{
			const std::filesystem::path directory = GetDirectory();
			if (directory.empty())
				return {};
			const std::string about = fmt::format("{}|{:016X}", FileSystem::ToUTF8(projectDirectory.lexically_normal()), model);
			return directory / fmt::format("{:016X}", Hash::FNV1a(about));
		}

		State ReadState(const std::filesystem::path& folder, const std::filesystem::path& blend)
		{
			State state;
			const std::filesystem::path path = folder / "state.json";
			const std::optional<nlohmann::json> content = ReadObject(path);
			if (!content || !IsAbout(*content, blend))
				return state;
			const uint64_t process = GetCount(*content, "process");
			state.Open = process <= UINT32_MAX && CanHaveWritten(static_cast<uint32_t>(process), path);
			state.Process = state.Open ? static_cast<uint32_t>(process) : 0;
			if (JsonUtils::Find(*content, "answered"))
				state.Answered = static_cast<int64_t>(std::min<uint64_t>(GetCount(*content, "answered"), INT64_MAX));
			state.Problem = GetText(*content, "problem");
			return state;
		}

		std::optional<Saved> ReadSaved(const std::filesystem::path& folder, const std::filesystem::path& blend)
		{
			const std::optional<nlohmann::json> content = ReadObject(folder / "saved.json");
			if (!content || !IsAbout(*content, blend))
				return std::nullopt;
			return Saved { GetText(*content, "sha256"), GetTexts(*content, "opened") };
		}

		std::string ReadElsewhere(const std::filesystem::path& folder)
		{
			const std::optional<nlohmann::json> content = ReadObject(folder / "link.json");
			return content ? GetText(*content, "blend") : std::string();
		}

		bool Write(const std::filesystem::path& folder, std::string_view name, const nlohmann::json& content, std::string* outError)
		{
			std::error_code error;
			std::filesystem::create_directories(folder.parent_path(), error); // EnsurePrivateDirectory says why when that failed
			return Platform::EnsurePrivateDirectory(folder.parent_path(), outError) && Platform::EnsurePrivateDirectory(folder, outError)
				&& Platform::WritePrivateFile(folder / FileSystem::FromUTF8(name), JsonUtils::Dump(content), outError);
		}

	}

	namespace Blender
	{

		std::string ListNames(std::span<const std::string> names, size_t most)
		{
			std::string text;
			const size_t shown = names.size() > most ? most - 1 : names.size();
			for (size_t index = 0; index < shown; index++)
				text += fmt::format("{}{}", index == 0 ? "" : (index + 1 == names.size() ? " and " : ", "), names[index]);
			if (shown < names.size())
				text += fmt::format(" and {} more", names.size() - shown);
			return text;
		}

		std::string ToString(double frameRate)
		{
			return std::abs(frameRate - std::round(frameRate)) < 0.005 ? fmt::format("{:.0f}", frameRate) : fmt::format("{:.2f}", frameRate);
		}

	}

}
