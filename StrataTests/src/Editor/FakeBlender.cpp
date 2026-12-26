#include "Editor/FakeBlender.h"

#include "Editor/Blender/BlenderJob.h"
#include "Editor/Blender/BlenderLink.h"
#include "TestHelpers.h"

#include <Strata/Core/Base64.h>
#include <Strata/Core/Crypto.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Hash.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Platform.h>

#include <doctest/doctest.h>
#include <spdlog/fmt/fmt.h>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <system_error>
#include <thread>

namespace Strata::Tests
{

	namespace
	{

		std::filesystem::path GetPath(const nlohmann::json& object, const char* key)
		{
			return FileSystem::FromUTF8(JsonUtils::GetString(object, key));
		}

		int Answer(const nlohmann::json& result)
		{
			std::printf("Fake Blender\n%s%s\n", std::string(Blender::c_ResultPrefix).c_str(), JsonUtils::Dump(result).c_str());
			std::fflush(stdout);
			return 0;
		}

		// For a reader in another process, which may hold the file for a moment.
		void WriteSoon(const std::filesystem::path& path, const nlohmann::json& content)
		{
			WaitUntil([&]() { return FileSystem::WriteText(path, JsonUtils::Dump(content)); }, std::chrono::milliseconds(5000));
		}

		nlohmann::json List(const nlohmann::json& object, const char* key)
		{
			const nlohmann::json* list = JsonUtils::Find(object, key);
			return list && list->is_array() ? *list : nlohmann::json::array();
		}

		// A clip of 24 frames a second as an export at another rate writes it: the same frames at other times.
		std::string PlayAt(const std::string& clip, double rate)
		{
			std::optional<nlohmann::json> document = rate != 24.0 ? JsonUtils::Parse(clip) : std::nullopt;
			if (!document)
				return clip;
			std::set<size_t> times; // The accessors
			for (const nlohmann::json& animation : List(*document, "animations"))
			{
				for (const nlohmann::json& sampler : List(animation, "samplers"))
					times.insert(sampler.value("input", size_t(0)));
			}
			constexpr std::string_view c_Prefix = "data:application/octet-stream;base64,";
			std::map<size_t, std::vector<uint8_t>> buffers;
			for (size_t index : times)
			{
				nlohmann::json& accessor = (*document)["accessors"][index];
				const nlohmann::json& view = (*document)["bufferViews"][accessor["bufferView"].get<size_t>()];
				const size_t buffer = view["buffer"].get<size_t>();
				if (!buffers.contains(buffer))
					buffers[buffer] = Base64::Decode((*document)["buffers"][buffer]["uri"].get<std::string>().substr(c_Prefix.size())).value();
				const size_t offset = view.value("byteOffset", size_t(0)) + accessor.value("byteOffset", size_t(0));
				for (size_t key = 0; key < accessor["count"].get<size_t>(); key++)
				{
					float time = 0.0f;
					std::memcpy(&time, buffers[buffer].data() + offset + key * sizeof(float), sizeof(float));
					time = static_cast<float>(time * 24.0 / rate);
					std::memcpy(buffers[buffer].data() + offset + key * sizeof(float), &time, sizeof(float));
				}
				for (const char* limit : { "min", "max" })
				{
					if (accessor.contains(limit))
						accessor[limit][0] = static_cast<float>(accessor[limit][0].get<double>() * 24.0 / rate);
				}
			}
			for (const auto& [index, bytes] : buffers)
				(*document)["buffers"][index]["uri"] = std::string(c_Prefix) + Base64::Encode(bytes);
			return JsonUtils::Dump(*document);
		}

		// strata_export.py; `reason`: why it refuses.
		nlohmann::json Export(const FakeBlend& blend, const nlohmann::json& job, std::string& reason)
		{
			const nlohmann::json* wantedRate = JsonUtils::Find(job, "rate");
			const double rate = wantedRate && wantedRate->is_number() ? wantedRate->get<double>() : blend.Rate;
			if (List(job, "joints").empty())
			{
				reason = "The job does not say which bones the model has."; // Else a rig's own would come along
				return nullptr;
			}
			nlohmann::json wholeObject = nlohmann::json::array();
			for (const std::string& action : blend.WholeObject)
				wholeObject.push_back({ { "action", action.substr(0, action.find('=')) }, { "fingerprint", action } });
			nlohmann::json clips = nlohmann::json::array();
			const bool all = JsonUtils::GetBool(job, "all", false);
			for (size_t index = 0; index < blend.Actions.size(); index++)
			{
				const FakeAction& action = blend.Actions[index];
				const auto carriers = std::count_if(blend.Actions.begin(), blend.Actions.end(), [&action](const FakeAction& other) { return other.Key == action.Key; });
				bool changed = true;
				for (const nlohmann::json& known : List(job, "known"))
				{
					const bool alone = !action.Key.empty() && carriers == 1 && JsonUtils::GetString(known, "key") == action.Key;
					if (JsonUtils::GetString(known, "fingerprint") == action.Fingerprint && (alone || JsonUtils::GetString(known, "action") == action.Name))
						changed = false;
				}
				nlohmann::json clip = { { "action", action.Name }, { "key", action.Key }, { "fingerprint", action.Fingerprint }, { "cyclic", false },
					{ "frames", { 0, 24 } }, { "changed", changed } };
				if (changed || all)
				{
					// As the real one, which compares the skeleton once it has something to compare.
					const bool restsWrong = !blend.RestsElsewhere.empty() && !JsonUtils::GetBool(job, "otherRest", false);
					if (!blend.Refuse.empty() || restsWrong)
					{
						reason = restsWrong ? blend.RestsElsewhere : blend.Refuse;
						return nullptr;
					}
					const std::filesystem::path file = GetPath(job, "folder") / fmt::format("{}.glb", index);
					const std::string written = PlayAt(action.Clip, rate);
					FileSystem::WriteText(file, written);
					clip["file"] = FileSystem::ToUTF8(file);
					clip["bytes"] = written.size();
				}
				clips.push_back(std::move(clip));
			}
			return { { "rate", rate }, { "fileRate", blend.Rate }, { "savedBy", { 5, 3, 1 } },
				{ "clips", std::move(clips) }, { "wholeObject", std::move(wholeObject) }, { "restsElsewhere", blend.RestsElsewhere }, { "leftOut", nlohmann::json::array() } };
		}

		int RunExport(const nlohmann::json& job)
		{
			const std::optional<FakeBlend> blend = FakeBlend::Read(GetPath(job, "source"));
			if (!blend)
				return Answer({ { "refused", "The file is no Blender file." } });
			if (!blend->Wait.empty())
				WaitUntil([&blend]() { return FileSystem::Exists(FileSystem::FromUTF8(blend->Wait)); }, std::chrono::milliseconds(60000));
			std::string reason;
			const nlohmann::json result = Export(*blend, job, reason);
			return Answer(reason.empty() ? result : nlohmann::json { { "refused", reason } });
		}

		// A file with the model's animations, and an action for each clip that comes as numbers.
		int RunPrepare(const nlohmann::json& job)
		{
			const std::string source = FileSystem::ReadText(GetPath(job, "source")).value_or(std::string());
			const std::optional<nlohmann::json> document = JsonUtils::Parse(source);
			if (!document)
				return Answer({ { "refused", "The model cannot be read." } });
			FakeBlend blend;
			for (const nlohmann::json& animation : List(*document, "animations"))
			{
				const std::string name = JsonUtils::GetString(animation, "name");
				blend.Actions.push_back({ name, name, name + " as it was", source });
			}
			for (const nlohmann::json& clip : List(job, "create"))
			{
				FakeAction action = FakeAction::Turn(JsonUtils::GetString(clip, "name"), 30.0f, JsonUtils::GetString(clip, "key"));
				action.Fingerprint = fmt::format("{:X}", Hash::FNV1a(JsonUtils::Dump(clip)));
				blend.Set(std::move(action));
			}
			if (!blend.Write(GetPath(job, "target")))
				return 4;
			std::string reason;
			nlohmann::json result = { { "file", JsonUtils::GetString(job, "target") }, { "rate", blend.Rate }, { "leftOut", nlohmann::json::array() } };
			if (const nlohmann::json* exported = JsonUtils::Find(job, "export"))
				result["export"] = Export(blend, *exported, reason);
			return Answer(reason.empty() ? result : nlohmann::json { { "refused", reason } });
		}

		// The window: it shows what it is asked, and never saves by itself. The tests save for it.
		int RunSession(const nlohmann::json& job)
		{
			const std::filesystem::path folder = GetPath(job, "folder");
			const std::filesystem::path stateFile = folder / "state.json";
			const auto serve = [&](const nlohmann::json& request)
			{
				WriteSoon(folder / "asked.json", request);
				const std::optional<FakeBlend> blend = FakeBlend::Read(GetPath(job, "file"));
				const std::string clip = JsonUtils::GetString(request, "clip");
				std::set<std::string> known;
				nlohmann::json created = nlohmann::json::object();
				for (const FakeAction& action : blend ? blend->Actions : std::vector<FakeAction>())
					known.insert(action.Key.empty() ? action.Name : action.Key);
				for (const nlohmann::json& create : List(request, "create"))
				{
					known.insert(JsonUtils::GetString(create, "key"));
					created[JsonUtils::GetString(create, "key")] = JsonUtils::GetString(create, "name");
				}
				const std::string problem = clip.empty() || known.contains(clip) ? std::string() : fmt::format("The Blender file has no clip called {}.", clip);
				const nlohmann::json* id = JsonUtils::Find(request, "id");
				WriteSoon(stateFile, { { "process", Platform::GetProcessID() }, { "file", JsonUtils::GetString(job, "file") },
					{ "answered", id && id->is_number_unsigned() ? id->get<uint64_t>() : 0 }, { "problem", problem }, { "created", created } });
			};
			FileSystem::Remove(folder / "quit"); // Meant for an earlier window
			serve(job);
			// An earlier window's request is not for this one.
			std::string last = FileSystem::ReadText(folder / "request.json").value_or(std::string());
			const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			while (std::chrono::steady_clock::now() < end && !FileSystem::Exists(folder / "quit"))
			{
				const std::string text = FileSystem::ReadText(folder / "request.json").value_or(last);
				if (const std::optional<nlohmann::json> request = text != last ? JsonUtils::Parse(text) : std::nullopt)
				{
					last = text;
					serve(*request);
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
			FileSystem::Remove(stateFile);
			return 0;
		}

	}

	FakeAction FakeAction::Turn(const std::string& name, float degrees, const std::string& key, float seconds)
	{
		std::vector<float> values;
		const int frames = static_cast<int>(std::lround(seconds * 24.0f));
		for (int frame = 0; frame <= frames; frame++)
			values.push_back(static_cast<float>(frame) / 24.0f);
		for (int frame = 0; frame <= frames; frame++)
		{
			const float phase = static_cast<float>(frame) / static_cast<float>(frames);
			const glm::quat rotation = glm::angleAxis(glm::radians(degrees * (1.0f - std::abs(1.0f - 2.0f * phase))), glm::vec3(0.0f, 0.0f, 1.0f));
			values.insert(values.end(), { rotation.x, rotation.y, rotation.z, rotation.w });
		}
		const size_t keys = static_cast<size_t>(frames) + 1;
		const size_t bytes = values.size() * sizeof(float);
		const std::vector<uint8_t> buffer(reinterpret_cast<const uint8_t*>(values.data()), reinterpret_cast<const uint8_t*>(values.data()) + bytes);
		const nlohmann::json document = {
			{ "asset", { { "version", "2.0" } } },
			{ "nodes", nlohmann::json::array({ { { "name", "Elbow" } } }) },
			{ "animations", nlohmann::json::array({ { { "name", name },
				{ "samplers", nlohmann::json::array({ { { "input", 0 }, { "output", 1 }, { "interpolation", "LINEAR" } } }) },
				{ "channels", nlohmann::json::array({ { { "sampler", 0 }, { "target", { { "node", 0 }, { "path", "rotation" } } } } }) } } }) },
			{ "accessors", nlohmann::json::array({
				{ { "bufferView", 0 }, { "componentType", 5126 }, { "count", keys }, { "type", "SCALAR" }, { "min", { 0.0 } }, { "max", { values[keys - 1] } } },
				{ { "bufferView", 1 }, { "componentType", 5126 }, { "count", keys }, { "type", "VEC4" } } }) },
			{ "bufferViews", nlohmann::json::array({
				{ { "buffer", 0 }, { "byteOffset", 0 }, { "byteLength", keys * sizeof(float) } },
				{ { "buffer", 0 }, { "byteOffset", keys * sizeof(float) }, { "byteLength", keys * 4 * sizeof(float) } } }) },
			{ "buffers", nlohmann::json::array({ { { "byteLength", bytes }, { "uri", "data:application/octet-stream;base64," + Base64::Encode(buffer) } } }) } };
		FakeAction action { name, key, {}, JsonUtils::Dump(document) };
		action.Fingerprint = fmt::format("{:X}", Hash::FNV1a(action.Clip));
		return action;
	}

	std::optional<FakeBlend> FakeBlend::Read(const std::filesystem::path& path)
	{
		const std::optional<std::string> text = FileSystem::ReadText(path);
		const std::optional<nlohmann::json> json = text ? JsonUtils::Parse(*text) : std::nullopt;
		if (!json || !json->is_object())
			return std::nullopt;
		FakeBlend blend;
		blend.Rate = json->value("rate", 24.0);
		blend.WholeObject = json->value("wholeObject", std::vector<std::string>());
		blend.Refuse = JsonUtils::GetString(*json, "refuse");
		blend.RestsElsewhere = JsonUtils::GetString(*json, "restsElsewhere");
		blend.Wait = JsonUtils::GetString(*json, "wait");
		for (const nlohmann::json& action : List(*json, "actions"))
		{
			blend.Actions.push_back({ JsonUtils::GetString(action, "name"), JsonUtils::GetString(action, "key"), JsonUtils::GetString(action, "fingerprint"),
				JsonUtils::GetString(action, "clip") });
		}
		return blend;
	}

	bool FakeBlend::Write(const std::filesystem::path& path) const
	{
		nlohmann::json json = { { "rate", Rate }, { "wholeObject", WholeObject }, { "refuse", Refuse }, { "restsElsewhere", RestsElsewhere }, { "wait", Wait }, { "actions", nlohmann::json::array() } };
		for (const FakeAction& action : Actions)
			json["actions"].push_back({ { "name", action.Name }, { "key", action.Key }, { "fingerprint", action.Fingerprint }, { "clip", action.Clip } });
		// As Blender saves: a new file beside it, then the old one becomes the backup and the new one takes its name.
		std::filesystem::path written = path;
		written += "@";
		std::filesystem::path backup = path;
		backup += "1";
		if (!FileSystem::WriteText(written, JsonUtils::Dump(json)))
			return false;
		std::error_code error;
		if (FileSystem::Exists(path))
			std::filesystem::rename(path, backup, error);
		if (!error)
			std::filesystem::rename(written, path, error);
		return !error;
	}

	FakeAction* FakeBlend::Find(std::string_view name)
	{
		const auto found = std::find_if(Actions.begin(), Actions.end(), [name](const FakeAction& action) { return action.Name == name; });
		return found != Actions.end() ? &*found : nullptr;
	}

	void FakeBlend::Set(FakeAction action)
	{
		FakeAction* present = Find(action.Name);
		if (!present)
		{
			Actions.push_back(std::move(action));
			return;
		}
		if (action.Key.empty())
			action.Key = present->Key;
		*present = std::move(action);
	}

	Ref<const BlenderMachine> MakeFakeBlenderMachine(bool hasBlender)
	{
		return CreateRef<const BlenderMachine>(BlenderMachine { [hasBlender]() { return hasBlender ? std::vector { GetTestExecutablePath() } : std::vector<std::filesystem::path>(); },
			[](const std::filesystem::path& program, const std::atomic<bool>&)
			{
				BlenderInstallation installation;
				installation.Program = program;
				installation.Version = Blender::ParseVersion("Blender 5.3.1");
				return installation;
			} });
	}

	void ChangeFakeBlend(const std::filesystem::path& path, const std::function<void(FakeBlend& blend)>& change)
	{
		std::optional<FakeBlend> blend = FakeBlend::Read(path);
		REQUIRE(blend);
		change(*blend);
		REQUIRE(blend->Write(path));
	}

	void SaveInFakeWindow(const std::filesystem::path& folder, const std::filesystem::path& blend, const std::function<void(FakeBlend& blend)>& change,
		const std::vector<std::string>& opened)
	{
		ChangeFakeBlend(blend, change);
		const std::vector<uint8_t> bytes = FileSystem::ReadBytes(blend).value();
		Sha256 hash;
		hash.Update(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
		std::string error;
		REQUIRE_MESSAGE(BlenderWindow::Write(folder, "saved.json", { { "file", FileSystem::ToUTF8(blend) }, { "sha256", Crypto::ToHex(hash.Finalize()) },
			{ "size", bytes.size() }, { "opened", opened } }, &error), error);
	}

	void CloseFakeWindow(const std::filesystem::path& folder)
	{
		if (!FileSystem::Exists(folder / "state.json"))
			return;
		FileSystem::WriteText(folder / "quit", "");
		WaitUntil([&folder]() { return !FileSystem::Exists(folder / "state.json"); }, std::chrono::milliseconds(15000));
	}

	std::optional<nlohmann::json> ReadAsked(const std::filesystem::path& folder)
	{
		const std::optional<std::string> text = FileSystem::ReadText(folder / "asked.json");
		return text ? JsonUtils::Parse(*text) : std::nullopt;
	}

	std::optional<int> RunFakeBlenderScript(std::string_view script, const nlohmann::json& job)
	{
		if (script == "strata_prepare.py")
			return RunPrepare(job);
		if (script == "strata_export.py")
			return RunExport(job);
		if (script == "strata_session.py")
			return RunSession(job);
		return std::nullopt;
	}

}
