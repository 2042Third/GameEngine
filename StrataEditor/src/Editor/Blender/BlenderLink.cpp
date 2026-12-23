#include "Editor/Blender/BlenderLink.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Hash.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Platform.h>
#include <Strata/Network/EditorSession.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <system_error>

namespace Strata
{

	namespace
	{

		constexpr size_t c_MaxSessionFile = size_t(4) << 20;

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
		nlohmann::json json = { { "Version", 1 }, { "Blend", Blend }, { "Own", Own }, { "SHA256", Sha256 }, { "Size", Seen.Size }, { "Time", Seen.Time },
			{ "OtherRest", OtherRest }, { "WarnedAboutScript", WarnedAboutScript }, { "Changed", Changed }, { "ChangedInWindow", ChangedInWindow }, { "WholeObject", WholeObject },
			{ "Missing", Missing }, { "Problem", Problem } };
		if (KeptRate)
			json["KeptRate"] = *KeptRate;
		if (AskedRate)
			json["AskedRate"] = *AskedRate;
		for (const char* list : { "Baselines", "Same", "Planned", "Uses", "Waiting" })
			json[list] = nlohmann::json::array();
		for (const Baseline& baseline : Baselines)
		{
			json["Baselines"].push_back(Strata::ToJson(baseline.Version));
			json["Baselines"].back()["File"] = baseline.File;
		}
		for (const BlenderActionVersion& version : Same)
			json["Same"].push_back(Strata::ToJson(version));
		for (const BlenderPlannedClip& clip : Planned)
			json["Planned"].push_back({ { "Key", clip.Key }, { "Name", clip.Name }, { "Mirror", clip.Mirror }, { "Use", clip.Use } });
		for (const auto& [key, use] : Uses)
			json["Uses"].push_back({ { "Key", key }, { "Use", use } });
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
		state.Own = JsonUtils::GetBool(json, "Own", false);
		state.Sha256 = GetText(json, "SHA256");
		state.Seen.Size = GetCount(json, "Size");
		if (const nlohmann::json* time = JsonUtils::Find(json, "Time"); time && time->is_number_integer())
			state.Seen.Time = time->get<int64_t>();
		ForEachObject(json, "Baselines", [&state](const nlohmann::json& entry)
		{
			Baseline baseline { ReadVersion(entry), GetText(entry, "File") };
			// The project may come from someone else: a name leads nowhere but into the folder.
			if (!baseline.File.empty() && baseline.File.find_first_of("/\\:") == std::string::npos && baseline.File.find("..") == std::string::npos)
				state.Baselines.push_back(std::move(baseline));
		});
		ForEachObject(json, "Same", [&state](const nlohmann::json& entry) { state.Same.push_back(ReadVersion(entry)); });
		ForEachObject(json, "Planned", [&state](const nlohmann::json& entry)
		{
			state.Planned.push_back({ GetText(entry, "Key"), GetText(entry, "Name"), GetText(entry, "Mirror"), GetText(entry, "Use") });
		});
		ForEachObject(json, "Uses", [&state](const nlohmann::json& entry) { state.Uses.emplace_back(GetText(entry, "Key"), GetText(entry, "Use")); });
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
		state.WholeObject = GetTexts(json, "WholeObject");
		state.Missing = GetTexts(json, "Missing");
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
			const ModelClip* clip = file.Find(baseline.Version.Key);
			if (!clip || clip->Origin == ModelClipOrigin::Model)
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
			const std::optional<nlohmann::json> content = ReadObject(folder / "state.json");
			if (!content || !IsAbout(*content, blend))
				return state;
			const uint64_t process = GetCount(*content, "process");
			state.Open = process != 0 && process <= UINT32_MAX && Platform::IsProcessAlive(static_cast<uint32_t>(process));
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
