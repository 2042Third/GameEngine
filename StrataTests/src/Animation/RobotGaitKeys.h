#pragma once

#include "Animation/WalkerTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/Base64.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Strata::Tests
{

	// Appends floats to a glTF document, in a buffer of their own; the accessor.
	inline size_t AddGltfAccessor(nlohmann::json& document, const std::vector<float>& values, const char* type, size_t components)
	{
		const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(values.data()), values.size() * sizeof(float));
		document["buffers"].push_back({ { "byteLength", bytes.size() }, { "uri", "data:application/octet-stream;base64," + Base64::Encode(bytes) } });
		document["bufferViews"].push_back({ { "buffer", document["buffers"].size() - 1 }, { "byteLength", bytes.size() } });
		nlohmann::json accessor = { { "bufferView", document["bufferViews"].size() - 1 }, { "componentType", 5126 }, { "count", values.size() / components }, { "type", type } };
		if (components == 1)
		{
			accessor["min"] = { values.front() };
			accessor["max"] = { values.back() };
		}
		document["accessors"].push_back(std::move(accessor));
		return document["accessors"].size() - 1;
	}

	// The Third-Person sample's robot stepping on the spot as a clip from Blender: its feet, which are not children of its
	// shins, go through the gait (in the robot's units; it stands 4.4 of them tall and faces +z). One that travels takes all of
	// it along.
	inline ModelClip CreateRobotGait(const std::string& name, const GaitOptions& options)
	{
		nlohmann::json document = { { "asset", { { "version", "2.0" } } }, { "scenes", { { { "nodes", { 0 } } } } } };
		document["nodes"] = { { { "name", "RobotArmature" }, { "children", { 1 } }, { "rotation", { -0.70710678, 0.0, 0.0, 0.70710678 } }, { "scale", { 100.0, 100.0, 100.0 } } },
			{ { "name", "Bone" }, { "children", { 2, 3 } }, { "translation", { 0.0, 0.0019505, 0.0 } }, { "rotation", { 0.70710678, 0.0, 0.0, 0.70710678 } } },
			{ { "name", "Foot.L" } }, { { "name", "Foot.R" } } };
		std::vector<float> times;
		std::vector<float> left;
		std::vector<float> right;
		std::vector<float> body;
		const int keys = static_cast<int>(std::lround(options.Duration * 30.0f));
		for (int key = 0; key <= static_cast<int>(static_cast<float>(keys) * options.Cut); key++)
		{
			const float time = options.Duration * static_cast<float>(key) / static_cast<float>(keys);
			times.push_back(time);
			body.insert(body.end(), { options.Velocity.x * time * 0.01f, 0.0019505f - options.Velocity.y * time * 0.01f, 0.0f });
			for (const bool isLeft : { true, false })
			{
				// The armature's scale of a hundred and the two rotations leave the model's axes in hundredths.
				const glm::vec3 position = glm::vec3(isLeft ? 0.0063672f : -0.0063672f, 0.0003058f, 0.0005701f) + GetGaitOffset(options, time, isLeft) * 0.01f;
				std::vector<float>& values = isLeft ? left : right;
				values.insert(values.end(), { position.x, position.y, position.z });
			}
		}
		const size_t input = AddGltfAccessor(document, times, "SCALAR", 1);
		const size_t outputs[] = { AddGltfAccessor(document, left, "VEC3", 3), AddGltfAccessor(document, right, "VEC3", 3) };
		nlohmann::json animation = { { "name", name }, { "samplers", nlohmann::json::array() }, { "channels", nlohmann::json::array() } };
		for (size_t foot = 0; foot < 2; foot++)
		{
			animation["samplers"].push_back({ { "input", input }, { "output", outputs[foot] }, { "interpolation", "LINEAR" } });
			animation["channels"].push_back({ { "sampler", foot }, { "target", { { "node", foot + 2 }, { "path", "translation" } } } });
		}
		if (options.Travels)
		{
			animation["samplers"].push_back({ { "input", input }, { "output", AddGltfAccessor(document, body, "VEC3", 3) }, { "interpolation", "LINEAR" } });
			animation["channels"].push_back({ { "sampler", 2 }, { "target", { { "node", 1 }, { "path", "translation" } } } });
		}
		document["animations"] = nlohmann::json::array({ std::move(animation) });

		const std::string text = JsonUtils::Dump(document);
		ModelClip clip;
		clip.Key = name;
		clip.Name = name;
		clip.Action = name;
		clip.Origin = ModelClipOrigin::Blender;
		clip.Fingerprint = "1";
		clip.Keys.assign(text.begin(), text.end());
		return clip;
	}

	inline ModelClip CreateMirroredClip(const std::string& name, const std::string& source)
	{
		ModelClip clip;
		clip.Key = name;
		clip.Name = name;
		clip.Origin = ModelClipOrigin::Mirror;
		clip.MirrorOf = source;
		return clip;
	}

	// Turns a copy of the Third-Person sample into one made with 0.10.0, whose robot does not strafe: its graph blends by speed,
	// no clips lie beside its model, its player always turns to where it walks and the project has no action Aim.
	inline void MakeOlderThirdPerson(const std::filesystem::path& sample)
	{
		const std::filesystem::path older = FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "StrataTests" / "Editor" / "Fixtures" / "ThirdPerson-0.10.0";
		for (const auto& [name, place] : { std::pair("Robot.stanimator", "Assets/Animations"), std::pair("ThirdPersonPlayer.h", "Scripts"), std::pair("ThirdPersonPlayer.cpp", "Scripts") })
		{
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(older / name);
			REQUIRE(bytes);
			REQUIRE(FileSystem::WriteBytes(sample / FileSystem::FromUTF8(place) / name, *bytes));
		}
		REQUIRE(FileSystem::Remove(sample / "Assets" / "Models" / "Robot" / "RobotExpressive.glb.stkeys"));
		const std::filesystem::path project = sample / "ThirdPerson.stproj";
		const std::optional<std::string> text = FileSystem::ReadText(project);
		std::optional<nlohmann::json> document = text ? JsonUtils::Parse(*text) : std::nullopt;
		REQUIRE(document);
		size_t removed = 0;
		for (nlohmann::json& map : document->at("Settings").at("Input.Actions").at("Value").at("Maps"))
			removed += std::erase_if(map.at("Actions").get_ref<nlohmann::json::array_t&>(), [](const nlohmann::json& action) { return action.at("Name") == "Aim"; });
		REQUIRE(removed == 1);
		REQUIRE(FileSystem::WriteText(project, JsonUtils::Dump(*document, 1, '\t')));
	}

	// Adds clips to those the sample's robot has beside it.
	inline void AddRobotClips(const std::filesystem::path& sample, std::vector<ModelClip> clips)
	{
		const std::filesystem::path path = sample / "Assets" / "Models" / "Robot" / "RobotExpressive.glb.stkeys";
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(path);
		REQUIRE(bytes);
		std::optional<ModelClipFile> file = ModelClipFile::Deserialize(*bytes);
		REQUIRE(file);
		for (ModelClip& clip : clips)
			file->Clips.push_back(std::move(clip));
		REQUIRE(FileSystem::WriteBytes(path, file->Serialize()));
	}

	// Takes the clip setups of the robot's own walk and run away, as a downloaded character comes: their steps are marked nowhere.
	inline void RemoveRobotMarks(const std::filesystem::path& sample)
	{
		for (const char* name : { "Robot.Walk.stclip", "Robot.Walk.stclip.meta", "Robot.Run.stclip", "Robot.Run.stclip.meta" })
			REQUIRE(FileSystem::Remove(sample / "Assets" / "Animations" / name));
	}

	// Puts clips beside the robot of a copy of the Third-Person sample, in place of all it has there.
	inline void WriteRobotClips(const std::filesystem::path& sample, std::vector<ModelClip> clips)
	{
		ModelClipFile file;
		file.Clips = std::move(clips);
		REQUIRE(FileSystem::WriteBytes(sample / "Assets" / "Models" / "Robot" / "RobotExpressive.glb.stkeys", file.Serialize()));
	}

}
