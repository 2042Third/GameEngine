#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Asset/AssetTestUtils.h"
#include "Editor/CommandTestUtils.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/ClipDrafts.h"
#include "Editor/ClipPlayback.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "Editor/ModelClipEdit.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The feature project's arm (Models/Arm.gltf) and its Wave clip.
	constexpr const char* c_WaveClip = "149C5DE55254DA1F";

	struct ModelClipHarness
	{
		ScopedJobSystem Jobs { 2, 1 }; // The clips are read and written on its I/O thread
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path ProjectFile;
		std::filesystem::path Clips; // The file beside the arm
		AssetHandle Model = UUID::Null();

		ModelClipHarness()
		{
			ProjectFile = CopyFeatureProject(CreateTemporaryDirectory("EditorModelClip") / "Project");
			// The arm starts with the clips of its own file only.
			Clips = ProjectFile.parent_path() / "Assets" / "Models" / "Arm.gltf.stkeys";
			REQUIRE(FileSystem::Remove(Clips));
			Run("project.open", { { "path", FileSystem::ToUTF8(ProjectFile) } });
			Model = GetAssets().FindAssetByPath("Models/Arm.gltf");
			REQUIRE(Model.IsValid());
		}

		EditorAssetManager& GetAssets() { return *Context.GetAssetManager(); }

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Try(std::string_view name, const nlohmann::json& parameters)
		{
			return CompleteCommand(Context, Commands.Execute(Context, name, parameters));
		}

		void Settle()
		{
			CHECK(WaitUntil([&]() { Context.Update(0.016f); return !Context.HasSavesInFlight() && !GetAssets().IsImportPending(Model); }, std::chrono::milliseconds(15000)));
		}

		// Adds a clip from Blender (the arm's Wave under another name) to the file beside the arm; its asset.
		AssetHandle AddBlenderClip(const std::string& name)
		{
			nlohmann::json document = CreateSkinnedArmDocument();
			document.erase("meshes");
			document.erase("skins");
			document["nodes"][0] = { { "name", "Arm" } };
			document["animations"] = nlohmann::json::array({ document["animations"][0] });
			const std::string text = JsonUtils::Dump(document);
			const std::optional<EditorAssetManager::CompanionFile> companion = GetAssets().GetCompanion(Model, ModelClipFile::c_Extension);
			std::optional<std::vector<uint8_t>> bytes;
			REQUIRE(companion);
			REQUIRE(companion->Read(bytes));
			ModelClipFile file = bytes ? ModelClipFile::Deserialize(*bytes).value() : ModelClipFile();
			ModelClip& clip = file.Clips.emplace_back();
			clip.Key = name;
			clip.Name = name;
			clip.Action = name;
			clip.Origin = ModelClipOrigin::Blender;
			clip.Fingerprint = "v1";
			clip.Keys.assign(text.begin(), text.end());
			std::string error;
			REQUIRE_MESSAGE(GetAssets().WriteCompanion(Model, ModelClipFile::c_Extension, file.Serialize(), bytes, &error), error);
			Settle();
			return DeriveSubAssetHandle(Model, "Animation/" + name);
		}

		// The messages of the notifications about saves that failed.
		std::vector<std::string> GetSaveFailures()
		{
			std::vector<std::string> messages;
			for (const EditorNotification& notification : Context.GetNotifications().GetActive())
			{
				if (notification.Title.find("failed") != std::string::npos)
					messages.push_back(notification.Message);
			}
			return messages;
		}

		std::string GetName(AssetHandle clip)
		{
			const std::optional<AssetMetadata> metadata = GetAssets().GetMetadata(clip);
			return metadata ? metadata->Name : std::string();
		}

		bool Undo()
		{
			const bool undone = Context.GetUndoStack().Undo();
			Settle();
			return undone;
		}

		bool Redo()
		{
			const bool redone = Context.GetUndoStack().Redo();
			Settle();
			return redone;
		}
	};

	ModelClip MakeClip(const std::string& key, const std::string& name)
	{
		ModelClip clip;
		clip.Key = key;
		clip.Name = name;
		clip.Origin = ModelClipOrigin::Blender;
		clip.Keys = { 1 };
		return clip;
	}

}

TEST_SUITE("Editor.ClipFiles")
{
	TEST_CASE("clip.rename names a clip beside its model, keeps its handle and undoes in one step")
	{
		ModelClipHarness harness;
		const AssetHandle wave = *UUIDFromJson(nlohmann::json(c_WaveClip));
		const std::string original = harness.GetName(wave);
		const size_t history = harness.Context.GetUndoStack().GetHistory().size();
		const nlohmann::json result = harness.Run("clip.rename", { { "clip", c_WaveClip }, { "name", "Greeting" } });
		CHECK(result["name"] == "Greeting");
		CHECK(result["key"] == original);
		CHECK(result["exists"] == true);
		CHECK(result["origin"] == "Model");
		CHECK(result["path"] == "Models/Arm.gltf");
		CHECK(FileSystem::Exists(harness.Clips));
		CHECK(harness.GetName(wave) == "Greeting");
		CHECK(AssetManager::LoadAssetSync<AnimationClip>(wave)->GetName() == "Greeting");
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == history + 1);
		CHECK_FALSE(harness.Context.IsSceneModified());

		REQUIRE(harness.Undo());
		CHECK(harness.GetName(wave) == original);
		// Nothing left to say about the model's clips: no file.
		CHECK_FALSE(FileSystem::Exists(harness.Clips));
		REQUIRE(harness.Redo());
		CHECK(harness.GetName(wave) == "Greeting");

		// The same name again is no step. Refused: names that are taken or empty, and what is no model's clip.
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		harness.Run("clip.rename", { { "clip", c_WaveClip }, { "name", "Greeting" } });
		const nlohmann::json clips = harness.Run("animation.info", { { "asset", "Models/Arm.gltf" } })["clips"];
		REQUIRE(clips.size() >= 2);
		CHECK(clips[0]["origin"] == "Model");
		const std::string other = clips[clips[0]["name"] == "Greeting" ? 1 : 0]["name"].get<std::string>();
		for (const nlohmann::json& parameters : { nlohmann::json { { "clip", c_WaveClip }, { "name", other } }, nlohmann::json { { "clip", c_WaveClip }, { "name", "" } },
			nlohmann::json { { "clip", "Models/Arm.gltf" }, { "name", "A" } }, nlohmann::json { { "clip", c_WaveClip } } })
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult refused = harness.Try("clip.rename", parameters);
			CHECK_FALSE(refused.Success);
			CHECK(refused.ErrorKind == EditorCommandError::InvalidParameters);
		}
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);
		CHECK(harness.GetName(wave) == "Greeting");
	}

	TEST_CASE("clip.remove takes a clip from Blender away unless something uses it, and undo brings it back")
	{
		ModelClipHarness harness;
		const AssetHandle strafe = harness.AddBlenderClip("Strafe");
		REQUIRE(harness.GetName(strafe) == "Strafe");
		const nlohmann::json parameters = { { "clip", UUIDToJson(strafe) } };

		// Used by a clip setup.
		harness.Run("clip.create", { { "path", "Strafe.stclip" }, { "source", UUIDToJson(strafe) } });
		const EditorCommandResult used = harness.Try("clip.remove", parameters);
		CHECK_FALSE(used.Success);
		CHECK_MESSAGE(used.Error.find("'Strafe' is used by") != std::string::npos, used.Error);
		CHECK(used.ErrorData.contains("referencedBy"));
		CHECK(harness.GetName(strafe) == "Strafe");
		harness.Run("asset.delete", { { "asset", "Strafe.stclip" } });

		const nlohmann::json result = harness.Run("clip.remove", parameters);
		CHECK(result["exists"] == false);
		CHECK(result["name"].is_null());
		CHECK_FALSE(harness.GetAssets().GetMetadata(strafe));
		// Its version is declined.
		const std::optional<ModelClipFile> file = ModelClipFile::Deserialize(FileSystem::ReadBytes(harness.Clips).value());
		REQUIRE(file);
		REQUIRE(file->Clips.size() == 1);
		CHECK(file->Clips[0].Declined == "v1");
		CHECK(file->Clips[0].Keys.empty());

		REQUIRE(harness.Undo());
		CHECK(harness.GetName(strafe) == "Strafe");
		CHECK(AssetManager::LoadAssetSync<AnimationClip>(strafe) != nullptr);
		// Redo checks again what uses it.
		harness.Run("clip.create", { { "path", "Strafe2.stclip" }, { "source", UUIDToJson(strafe) } });
		CHECK_FALSE(harness.Context.GetUndoStack().Redo());

		// Clips of the model's own file stay.
		const EditorCommandResult own = harness.Try("clip.remove", { { "clip", c_WaveClip } });
		CHECK_FALSE(own.Success);
		CHECK(own.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(own.Error.find("model's own file") != std::string::npos);
	}

	TEST_CASE("clip.mirror adds a clip that follows another one, in one undo step")
	{
		ModelClipHarness harness;
		const nlohmann::json result = harness.Run("clip.mirror", { { "clip", c_WaveClip }, { "name", "Wave Left" } });
		CHECK(result["name"] == "Wave Left");
		CHECK(result["origin"] == "Mirror");
		CHECK(result["mirrorOf"] == c_WaveClip);
		const AssetHandle mirrored = *UUIDFromJson(result["clip"]);
		CHECK(AssetManager::LoadAssetSync<AnimationClip>(mirrored) != nullptr);
		// Refused without a trace: a taken name, a mirror of a mirror.
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		const std::vector<uint8_t> bytes = FileSystem::ReadBytes(harness.Clips).value();
		for (const nlohmann::json& parameters : { nlohmann::json { { "clip", c_WaveClip }, { "name", "wave left" } },
			nlohmann::json { { "clip", result["clip"] }, { "name", "Again" } } })
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult refused = harness.Try("clip.mirror", parameters);
			CHECK_FALSE(refused.Success);
			CHECK(refused.ErrorKind == EditorCommandError::InvalidParameters);
		}
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == bytes);
		REQUIRE(harness.Undo());
		CHECK_FALSE(harness.GetAssets().GetMetadata(mirrored));
	}

	TEST_CASE("clip.derive drafts a strafe from a walk, with its mirrored clip, in one undo step, and changes its settings")
	{
		// The feature project's figure with whole legs.
		ModelClipHarness harness;
		harness.Clips = harness.ProjectFile.parent_path() / "Assets" / "Models" / "Strider.gltf.stkeys";
		harness.Model = harness.GetAssets().FindAssetByPath("Models/Strider.gltf");
		REQUIRE(harness.Model.IsValid());
		const auto get = [&](const std::string& key) { return DeriveSubAssetHandle(harness.Model, "Animation/" + key); };
		const nlohmann::json walk = UUIDToJson(get("Walk"));

		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		const nlohmann::json result = harness.Run("clip.derive", { { "clip", walk }, { "name", "StrafeLeft" }, { "mirror", "StrafeRight" } });
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps + 1);
		CHECK(result["name"] == "StrafeLeft");
		CHECK(result["origin"] == "Draft");
		CHECK(result["draftOf"] == walk);
		CHECK(result["turn"] == 90.0f);
		CHECK(result["stride"] == 0.65f);
		CHECK(result["hipTurn"] == 20.0f);
		CHECK(result["direction"] == "left");
		CHECK(result["groundSpeed"].get<float>() == doctest::Approx(0.9f * 0.65f).epsilon(0.03));
		CHECK(result["mirror"] == UUIDToJson(get("StrafeRight")));
		// What the import made is what the command told.
		const nlohmann::json measured = harness.Run("clip.analyze", { { "clip", result["clip"] } });
		CHECK(measured["groundSpeed"].get<float>() == doctest::Approx(result["groundSpeed"].get<float>()).epsilon(0.001));
		CHECK(harness.Run("clip.analyze", { { "clip", result["mirror"] } })["direction"] == "right");

		// Its settings: those that are not given stay.
		const nlohmann::json changed = harness.Run("clip.derive", { { "clip", result["clip"] }, { "stride", 0.5 } });
		CHECK(changed["clip"] == result["clip"]);
		CHECK(changed["name"] == "StrafeLeft");
		CHECK(changed["turn"] == 90.0f);
		CHECK(changed["stride"] == 0.5f);
		CHECK(changed["groundSpeed"].get<float>() == doctest::Approx(0.45f).epsilon(0.03));
		CHECK(changed["mirror"].is_null());
		REQUIRE(harness.Undo());
		CHECK(harness.Run("clip.analyze", { { "clip", result["clip"] } })["groundSpeed"].get<float>() == doctest::Approx(0.9f * 0.65f).epsilon(0.03));
		CHECK(harness.Run("clip.derive", { { "clip", walk }, { "name", "Back" }, { "direction", "back" } })["stride"] == 0.9f);
		REQUIRE(harness.Undo());

		// Refused without a trace.
		const size_t before = harness.Context.GetUndoStack().GetHistory().size();
		const std::vector<uint8_t> bytes = FileSystem::ReadBytes(harness.Clips).value();
		const auto refuse = [&](const nlohmann::json& parameters, std::string_view reason)
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult refused = harness.Try("clip.derive", parameters);
			CHECK_FALSE(refused.Success);
			CHECK_MESSAGE(refused.Error.find(reason) != std::string::npos, refused.Error);
		};
		refuse({ { "clip", walk } }, "name");
		refuse({ { "clip", walk }, { "name", "strafeleft" } }, "already");
		refuse({ { "clip", walk }, { "name", "Other" }, { "mirror", "Other" } }, "The mirrored clip: ");
		refuse({ { "clip", walk }, { "name", "Other" }, { "direction", "up" } }, "'direction'");
		refuse({ { "clip", walk }, { "name", "Other" }, { "direction", "left" }, { "turn", 90 } }, "not both");
		refuse({ { "clip", walk }, { "name", "Other" }, { "turn", 181 } }, "'turn' must be between -180 and 180");
		refuse({ { "clip", walk }, { "name", "Other" }, { "stride", 0.1 } }, "'stride' must be between");
		refuse({ { "clip", walk }, { "name", "Other" }, { "hipTurn", "far" } }, "'hipTurn' must be a number");
		refuse({ { "clip", result["mirror"] }, { "name", "Other" } }, "'StrafeRight' is itself made from another clip: draft from 'Walk' instead");
		refuse({ { "clip", result["clip"] }, { "name", "Other" } }, "is a draft");
		refuse({ { "clip", c_WaveClip }, { "name", "Other" } }, "No draft of 'Wave' can be made. ");
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == before);
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == bytes);

		// The walk stays while a draft follows it, and the draft while its mirror image does.
		const EditorCommandResult kept = harness.Try("clip.remove", { { "clip", result["clip"] } });
		CHECK_FALSE(kept.Success);
		REQUIRE(harness.Undo());
		CHECK_FALSE(harness.GetAssets().GetMetadata(get("StrafeLeft")));
		CHECK_FALSE(harness.GetAssets().GetMetadata(get("StrafeRight")));
	}

	TEST_CASE("A clip setup starts with what the clip's feet do and follows the clip, until somebody changes an event")
	{
		// The feature project's figure with whole legs.
		ModelClipHarness harness;
		harness.Model = harness.GetAssets().FindAssetByPath("Models/Strider.gltf");
		REQUIRE(harness.Model.IsValid());
		const nlohmann::json walk = UUIDToJson(DeriveSubAssetHandle(harness.Model, "Animation/Walk"));
		const nlohmann::json analyzed = harness.Run("clip.analyze", { { "clip", walk } });
		REQUIRE(analyzed["steps"] == true);
		CHECK(analyzed["stored"] == true);
		const auto listFeet = [](const nlohmann::json& described)
		{
			std::vector<std::pair<std::string, double>> list;
			for (const nlohmann::json& event : described["setup"]["Tracks"][0]["Events"])
				list.emplace_back(event["Foot"].get<std::string>(), event["Start"].get<double>());
			return list;
		};

		const nlohmann::json created = harness.Run("clip.create", { { "path", "Animations/Walk.stclip" }, { "source", walk } });
		const nlohmann::json setup = created["asset"];
		REQUIRE(created["setup"]["Tracks"].size() == 2);
		CHECK(created["setup"]["Tracks"][0]["Name"] == "Feet");
		CHECK(created["setup"]["Tracks"][0]["Measured"] == true);
		CHECK(created["setup"]["Tracks"][0]["Sync"] == true);
		CHECK(created["setup"]["Tracks"][1]["Name"] == "Footsteps");
		CHECK(created["setup"]["Tracks"][1]["Measured"] == true);
		const std::vector<std::pair<std::string, double>> feet = listFeet(created);
		REQUIRE(feet.size() == analyzed["feet"].size());
		for (size_t index = 0; index < feet.size(); index++)
		{
			CHECK(analyzed["feet"][index]["phase"] == feet[index].first);
			CHECK(feet[index].second == doctest::Approx(analyzed["feet"][index]["time"].get<double>()));
		}
		// None where none are asked for, and for clips whose feet do not step.
		CHECK(harness.Run("clip.create", { { "path", "Animations/Bare.stclip" }, { "source", walk }, { "tracks", nlohmann::json::array() } })["setup"]["Tracks"].empty());
		CHECK(harness.Run("clip.create", { { "path", "Animations/Wave.stclip" }, { "source", c_WaveClip } })["setup"]["Tracks"].empty());
		// Events of one's own stay as they are given, and are then no measured ones; the clip's own are.
		nlohmann::json given = created["setup"]["Tracks"];
		CHECK(harness.Run("clip.create", { { "path", "Animations/Same.stclip" }, { "source", walk }, { "tracks", given } })["setup"]["Tracks"] == given);
		given[0]["Events"][0]["Duration"] = given[0]["Events"][0]["Duration"].get<double>() * 0.5;
		const nlohmann::json own = harness.Run("clip.create", { { "path", "Animations/Own.stclip" }, { "source", walk }, { "tracks", given } })["setup"]["Tracks"];
		CHECK_FALSE(own[0].contains("Measured"));
		CHECK(own[0]["Events"].size() == given[0]["Events"].size());
		CHECK(own[0]["Events"][0]["Duration"].get<double>() == doctest::Approx(given[0]["Events"][0]["Duration"].get<double>()));
		CHECK(own[1]["Measured"] == true);
		const nlohmann::json refused = { { "path", "Animations/Bad.stclip" }, { "source", c_WaveClip },
			{ "tracks", { { { "Name", "Feet" }, { "Type", "Foot" }, { "Measured", true } } } } };
		CHECK_MESSAGE(harness.Try("clip.create", refused).Error.find("has no steps to measure") != std::string::npos, harness.Try("clip.create", refused).Error);

		// The walk is exported again, stepping with the other foot first: the model's keys with the sides' names exchanged.
		const std::filesystem::path model = harness.ProjectFile.parent_path() / "Assets" / "Models" / "Strider.gltf";
		const auto exportWalk = [&](bool exchanged)
		{
			nlohmann::json document = JsonUtils::Parse(FileSystem::ReadText(model).value()).value();
			document.erase("meshes");
			document.erase("skins");
			for (nlohmann::json& node : document["nodes"])
			{
				node.erase("mesh");
				node.erase("skin");
				std::string name = node.value("name", std::string());
				if (exchanged && name.ends_with(".L"))
					node["name"] = name.substr(0, name.size() - 1) + "R";
				else if (exchanged && name.ends_with(".R"))
					node["name"] = name.substr(0, name.size() - 1) + "L";
			}
			const std::string text = JsonUtils::Dump(document);
			const std::optional<EditorAssetManager::CompanionFile> companion = harness.GetAssets().GetCompanion(harness.Model, ModelClipFile::c_Extension);
			std::optional<std::vector<uint8_t>> bytes;
			REQUIRE(companion);
			REQUIRE(companion->Read(bytes));
			ModelClipFile file = bytes ? ModelClipFile::Deserialize(*bytes).value() : ModelClipFile();
			std::erase_if(file.Clips, [](const ModelClip& clip) { return clip.Key == "Walk"; });
			ModelClip& clip = file.Clips.emplace_back();
			clip.Key = clip.Name = clip.Action = "Walk";
			clip.Origin = ModelClipOrigin::Blender;
			clip.Fingerprint = exchanged ? "exchanged" : "same";
			clip.Keys.assign(text.begin(), text.end());
			std::string error;
			REQUIRE_MESSAGE(harness.GetAssets().WriteCompanion(harness.Model, ModelClipFile::c_Extension, file.Serialize(), bytes, &error), error);
			harness.Settle();
		};
		const AssetHandle handle = UUIDFromJson(setup).value();
		const std::optional<std::vector<uint8_t>> stored = FileSystem::ReadBytes(harness.GetAssets().GetAbsolutePath(handle));
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		exportWalk(true);
		const nlohmann::json followed = harness.Run("clip.info", { { "clip", setup } });
		const std::vector<std::pair<std::string, double>> other = listFeet(followed);
		REQUIRE(other.size() == feet.size());
		CHECK(other != feet);
		CHECK(harness.Run("clip.analyze", { { "clip", walk } })["feet"][0]["phase"] == other[0].first);
		CHECK(followed["syncTrack"][0]["id"] == other[0].first);
		// It is no edit: the file and the undo steps are as they were.
		CHECK(FileSystem::ReadBytes(harness.GetAssets().GetAbsolutePath(handle)) == stored);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);

		// Changing an event makes its track somebody's; the other one goes on following.
		const nlohmann::json moved = harness.Run("clip.setEvents", { { "clip", setup }, { "tracks", [&]()
		{
			nlohmann::json tracks = followed["setup"]["Tracks"];
			tracks[0]["Events"][0]["Duration"] = tracks[0]["Events"][0]["Duration"].get<double>() * 0.5;
			return tracks;
		}() } });
		CHECK_FALSE(moved["setup"]["Tracks"][0].contains("Measured"));
		CHECK(moved["setup"]["Tracks"][1]["Measured"] == true);
		exportWalk(false);
		const nlohmann::json kept = harness.Run("clip.info", { { "clip", setup } });
		CHECK(kept["setup"]["Tracks"][0] == moved["setup"]["Tracks"][0]);
		CHECK(kept["setup"]["Tracks"][1]["Measured"] == true);
		// A command that names an event of a measured track ends its following too.
		const nlohmann::json removed = harness.Run("clip.removeEvent", { { "clip", setup }, { "track", "Footsteps" }, { "event", 0 } });
		CHECK_FALSE(removed["setup"]["Tracks"][1].contains("Measured"));
		// Asked for again: "Measured" without events.
		const nlohmann::json again = harness.Run("clip.setEvents", { { "clip", setup }, { "tracks", { { { "Name", "Feet" }, { "Type", "Foot" }, { "Sync", true }, { "Measured", true } } } } });
		CHECK(listFeet(again) == feet);
		CHECK(again["setup"]["Tracks"][0]["Measured"] == true);

		// Another clip whose feet do not step: the events stay and follow nothing.
		const nlohmann::json options = harness.Run("clip.setOptions", { { "clip", setup }, { "source", c_WaveClip } });
		CHECK_FALSE(options["setup"]["Tracks"][0].contains("Measured"));
	}

	TEST_CASE("clip.setBody names the feet of a rig whose joints say nothing, and its clips are measured then")
	{
		ModelClipHarness harness;
		const std::filesystem::path models = harness.ProjectFile.parent_path() / "Assets" / "Models";
		std::string text = FileSystem::ReadText(models / "Strider.gltf").value();
		for (const auto& [name, plain] : { std::pair("\"Foot.L\"", "\"Bone.012\""), std::pair("\"Foot.R\"", "\"Bone.013\"") })
		{
			for (size_t at = text.find(name); at != std::string::npos; at = text.find(name, at))
				text.replace(at, std::string_view(name).size(), plain);
		}
		const std::filesystem::path outside = CreateTemporaryDirectory("EditorModelClipBody") / "Nameless.gltf";
		REQUIRE(FileSystem::WriteText(outside, text));
		const nlohmann::json model = harness.Run("asset.import", { { "file", FileSystem::ToUTF8(outside) }, { "directory", "Models" } })["asset"];
		harness.Model = UUIDFromJson(model).value();
		const nlohmann::json walk = UUIDToJson(DeriveSubAssetHandle(harness.Model, "Animation/Walk"));
		const nlohmann::json before = harness.Run("clip.analyze", { { "clip", walk } });
		CHECK(before["steps"] == false);
		CHECK_MESSAGE(before["reason"].get<std::string>().find("Left Foot and Right Foot name them") != std::string::npos, before["reason"]);

		const auto refuse = [&](const std::string& left, const std::string& right, std::string_view expected)
		{
			const EditorCommandResult result = harness.Try("clip.setBody", { { "model", model }, { "leftFoot", left }, { "rightFoot", right } });
			CHECK_FALSE(result.Success);
			CHECK_MESSAGE(result.Error.find(expected) != std::string::npos, result.Error);
		};
		refuse("Bone.012", "Bone.099", "The model has no joint 'Bone.099'. Its joints near the ground at rest: ");
		refuse("Bone.012", "Bone.099", "Bone.013");
		refuse("Bone.012", "", "Name both feet");
		refuse("Bone.012", "Bone.012", "Both feet are the same joint");
		refuse("Bone.012", "Shin.L", "hangs from the other one");
		CHECK(harness.GetAssets().GetImportSettings(harness.Model)["LeftFoot"] == "");

		const nlohmann::json named = harness.Run("clip.setBody", { { "model", model }, { "leftFoot", "Bone.012" }, { "rightFoot", "Bone.013" } });
		const auto item = std::find_if(named["clips"].begin(), named["clips"].end(), [&](const nlohmann::json& clip) { return clip["clip"] == walk; });
		REQUIRE(item != named["clips"].end());
		CHECK((*item)["steps"] == true);
		CHECK((*item)["direction"] == "forward");
		const nlohmann::json after = harness.Run("clip.analyze", { { "clip", walk } });
		CHECK(after["steps"] == true);
		CHECK(after["stored"] == true);
		CHECK(after["groundSpeed"].get<float>() == doctest::Approx(0.9f).epsilon(0.03));
		// One undo step, which imports in the background as the command does; the same names again are none.
		const auto getSteps = [&]() { return harness.Context.GetUndoStack().GetHistory().size(); };
		const size_t steps = getSteps();
		CHECK(harness.Context.GetUndoStack().GetUndoName() == "Set Feet of 'Nameless.gltf'");
		harness.Run("clip.setBody", { { "model", model }, { "leftFoot", "Bone.012" }, { "rightFoot", "Bone.013" } });
		CHECK(getSteps() == steps);
		const auto finishImport = [&]()
		{
			return WaitUntil([&]() { harness.Context.Update(0.016f); return !harness.GetAssets().IsImportPending(harness.Model); }, std::chrono::milliseconds(15000));
		};
		harness.Run("edit.undo");
		REQUIRE(finishImport());
		CHECK(harness.GetAssets().GetImportSettings(harness.Model)["LeftFoot"] == "");
		CHECK(harness.Run("clip.analyze", { { "clip", walk } })["steps"] == false);
		harness.Run("edit.redo");
		REQUIRE(finishImport());
		CHECK(harness.GetAssets().GetImportSettings(harness.Model)["RightFoot"] == "Bone.013");
		CHECK(harness.Run("clip.analyze", { { "clip", walk } })["steps"] == true);
		// Nobody's any more.
		const nlohmann::json forgotten = harness.Run("clip.setBody", { { "model", model }, { "leftFoot", "" }, { "rightFoot", "" } });
		CHECK(forgotten["clips"][0]["steps"] == false);
	}

	TEST_CASE("A draft plays on the scene's character before it is a clip, another version in its place at the same moment")
	{
		ModelClipHarness harness;
		EditorContext& context = harness.Context;
		const AssetHandle strider = harness.GetAssets().FindAssetByPath("Models/Strider.gltf");
		REQUIRE(strider.IsValid());
		const AssetHandle walk = DeriveSubAssetHandle(strider, "Animation/Walk");
		// The model's walk is found by its name, never the draft made of it.
		std::optional<ClipDrafts::Walk> found;
		CHECK(WaitUntil([&]() { context.Update(0.016f); found = ClipDrafts::FindWalk(harness.GetAssets(), strider); return found.has_value(); }, std::chrono::milliseconds(15000)));
		REQUIRE(found);
		CHECK(found->Clip == walk);
		CHECK(WaitUntil([&]() { context.Update(0.016f); found = ClipDrafts::FindWalk(harness.GetAssets(), harness.Model); return found.has_value(); }, std::chrono::milliseconds(15000)));
		REQUIRE(found);
		CHECK_FALSE(found->Clip.IsValid());
		CHECK_FALSE(found->HasFeet); // It is an arm

		context.NewScene();
		harness.Run("asset.place", { { "asset", "Models/Strider.gltf" }, { "point", { 0, 0, 0 } } });
		const uint64_t steps = context.GetUndoStack().GetHistory().size();
		const uint64_t assets = harness.GetAssets().GetChangeVersion();
		ClipDraftPreview preview;
		const ClipPlayback& playback = context.GetClipPlayback();
		ClipDraftSettings settings;
		const auto show = [&](const std::function<bool()>& condition)
		{
			return WaitUntil([&]() { preview.Show(context, walk, "StrafeLeft", settings); context.Update(0.016f); return condition(); }, std::chrono::milliseconds(15000));
		};
		REQUIRE(show([&]() { return playback.GetUnsaved() != nullptr; }));
		CHECK(preview.GetProblem().empty());
		CHECK(preview.GetSettings() == settings);
		CHECK(preview.GetUnseen().empty());
		// The character has the pose of the clip that is no asset yet, not that of the walk it stands in for.
		const Ref<Skeleton> skeleton = AssetManager::LoadAssetSync<Skeleton>(DeriveSubAssetHandle(strider, "Skeleton"));
		const Ref<AnimationClip> walking = AssetManager::LoadAssetSync<AnimationClip>(walk);
		REQUIRE(skeleton);
		REQUIRE(walking);
		const auto checkPose = [&]()
		{
			const auto requests = context.GetAnimationPreview().GetRequests();
			REQUIRE(requests.size() == 1);
			SkeletonPose shown;
			REQUIRE(context.GetAnimationPreview().GetPose(requests[0].first, shown));
			REQUIRE(shown.Joints.size() == skeleton->GetJointCount());
			const auto findDistance = [&](const AnimationClip& clip)
			{
				std::vector<JointPose> pose(skeleton->GetRestPose().begin(), skeleton->GetRestPose().end());
				clip.Sample(clip.Bind(*skeleton), std::fmod(requests[0].second.Time, clip.GetDuration()), pose);
				std::vector<glm::mat4> model(pose.size());
				skeleton->ComputeModelTransforms(pose, model);
				float most = 0.0f;
				for (const char* foot : { "Foot.L", "Foot.R" })
				{
					const JointIndex joint = skeleton->FindJoint(foot);
					REQUIRE(joint != c_NoJoint);
					most = std::max(most, glm::length(glm::vec3(model[joint][3] - shown.Joints[joint][3])));
				}
				return most;
			};
			CHECK(findDistance(*requests[0].second.Unsaved) < 1.0e-3f);
			CHECK(findDistance(*walking) > 0.03f);
		};
		context.Update(0.2f);
		checkPose();
		CHECK(playback.GetClip() == walk);
		CHECK(playback.GetUnsaved()->GetName() == "StrafeLeft");
		REQUIRE(preview.GetFacts());
		CHECK(preview.GetFacts()->GroundVelocity.x == doctest::Approx(0.585f).epsilon(0.03));
		const auto getRequest = [&context]() { const auto requests = context.GetAnimationPreview().GetRequests(); REQUIRE(requests.size() == 1); return requests[0].second; };
		CHECK(getRequest().Unsaved == playback.GetUnsaved());
		context.Update(0.3f);
		const float time = getRequest().Time;
		CHECK(time >= 0.3f);

		// Other settings: the version before plays on until the next is made.
		const Ref<const AnimationClip> first = playback.GetUnsaved();
		settings.Stride = 0.4f;
		REQUIRE(show([&]() { return playback.GetUnsaved() != first; }));
		CHECK(getRequest().Time >= time);
		CHECK(preview.GetFacts()->GroundVelocity.x == doctest::Approx(0.36f).epsilon(0.03));
		context.Update(0.016f);
		checkPose();
		// Settings without a draft: says why, and the last one plays on.
		settings.Stride = 5.0f;
		REQUIRE(show([&]() { return !preview.GetProblem().empty(); }));
		CHECK(preview.GetSettings()->Stride == 5.0f); // What the problem is about, whatever is asked for next
		CHECK(playback.IsPlaying());
		settings.Stride = 0.4f;
		REQUIRE(show([&]() { return preview.GetProblem().empty(); }));
		CHECK(preview.GetSettings() == settings);
		// The usual stride in place of the settings', which is not made again once it is what is asked for.
		const auto ask = [&](bool usual, const std::function<bool()>& condition)
		{
			return WaitUntil([&]() { preview.Show(context, walk, "StrafeLeft", settings, usual); context.Update(0.016f); return condition(); }, std::chrono::milliseconds(15000));
		};
		REQUIRE(ask(true, [&]() { return preview.GetSettings()->Stride != 0.4f; }));
		CHECK(preview.GetSettings()->Stride == doctest::Approx(0.65f));
		const Ref<const AnimationClip> usual = playback.GetUnsaved();
		settings = *preview.GetSettings();
		for (int update = 0; update < 30; update++)
			ask(false, []() { return true; });
		CHECK(playback.GetUnsaved() == usual);
		CHECK(harness.GetAssets().GetChangeVersion() == assets);
		// The walk is another one: so is the draft.
		harness.Run("asset.reimport", { { "asset", "Models/Strider.gltf" } });
		CHECK(ask(false, [&]() { return playback.GetUnsaved() != usual; }));
		const uint64_t imported = harness.GetAssets().GetChangeVersion();
		preview.Stop(context);
		CHECK_FALSE(playback.IsPlaying());
		CHECK(playback.GetUnsaved() == nullptr);
		CHECK(context.GetAnimationPreview().GetRequests().empty());

		// What someone else plays meanwhile is not stopped.
		REQUIRE(show([&]() { return playback.GetUnsaved() != nullptr; }));
		harness.Run("clip.play", { { "clip", UUIDToJson(walk) } });
		CHECK(playback.GetUnsaved() == nullptr);
		preview.Stop(context);
		CHECK(playback.IsPlaying());
		CHECK(context.GetUndoStack().GetHistory().size() == steps);
		CHECK(harness.GetAssets().GetChangeVersion() == imported);

		// Without a character there is a draft, and what is missing.
		context.NewScene();
		REQUIRE(show([&]() { return !preview.GetUnseen().empty(); }));
		CHECK_MESSAGE(preview.GetUnseen().find("no character") != std::string::npos, preview.GetUnseen());
		CHECK(preview.GetProblem().empty());
	}

	TEST_CASE("blender.restore puts an earlier version back and declines the present one")
	{
		ModelClipHarness harness;
		const AssetHandle strafe = harness.AddBlenderClip("Strafe");
		const nlohmann::json parameters = { { "clip", UUIDToJson(strafe) } };
		EditorCommandResult refused = harness.Try("blender.restore", parameters);
		CHECK_FALSE(refused.Success);
		CHECK_MESSAGE(refused.Error.find("No earlier version of Strafe") != std::string::npos, refused.Error);

		// A save in Blender: the version it replaces is kept.
		ModelClipEditQueue::Request save;
		save.Model = harness.Model;
		save.Edit = [](ModelClipFile& file, std::span<const ModelOwnClip>, std::string&)
		{
			ModelClip& clip = file.Clips[0];
			clip.Fingerprint = "v2";
			clip.Keys.push_back(' ');
			return true;
		};
		harness.Context.GetModelClipEdits().Submit(harness.Context, std::move(save));
		harness.Settle();
		const std::vector<uint8_t> second = FileSystem::ReadBytes(harness.Clips).value();

		CHECK(harness.Run("blender.restore", parameters)["name"] == "Strafe");
		ModelClipFile file = ModelClipFile::Deserialize(FileSystem::ReadBytes(harness.Clips).value()).value();
		CHECK(file.Clips[0].Fingerprint == "v1");
		CHECK(file.Clips[0].Declined == "v2");
		REQUIRE(harness.Undo());
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == second);

		// Refused without a trace: more steps than there are versions, and a clip of the model's own.
		refused = harness.Try("blender.restore", { { "clip", UUIDToJson(strafe) }, { "version", 5 } });
		CHECK_FALSE(refused.Success);
		CHECK_MESSAGE(refused.Error.find("Only 1 earlier version of Strafe is kept") != std::string::npos, refused.Error);
		CHECK_FALSE(harness.Try("blender.restore", { { "clip", c_WaveClip } }).Success);
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == second);
	}

	TEST_CASE("clip.play plays a clip on the scene's character without changing the scene")
	{
		ModelClipHarness harness;
		EditorContext& context = harness.Context;
		const nlohmann::json play = { { "clip", c_WaveClip } };
		context.NewScene();
		const EditorCommandResult nobody = harness.Try("clip.play", play);
		CHECK_FALSE(nobody.Success);
		CHECK_MESSAGE(nobody.Error.find("no character to play") != std::string::npos, nobody.Error);

		harness.Run("asset.place", { { "asset", "Models/Arm.gltf" }, { "point", { 0, 0, 0 } } });
		context.ClearSelection();
		const uint64_t steps = context.GetUndoStack().GetHistory().size();
		const nlohmann::json shown = harness.Run("clip.play", play);
		CHECK(shown["playing"] == true);
		CHECK(shown["duration"].get<float>() == doctest::Approx(1.0f));
		const ClipPlayback& playback = context.GetClipPlayback();
		const Entity character = context.GetEditScene()->GetEntityByUUID(playback.GetEntity());
		REQUIRE(character);
		CHECK(character.HasComponent<AnimatorComponent>());
		const auto readTime = [&context]() { const auto requests = context.GetAnimationPreview().GetRequests(); return requests.empty() ? -1.0f : requests[0].second.Time; };
		// Over and over.
		const float before = readTime();
		for (int frame = 0; frame < 3; frame++)
			context.Update(0.3f);
		CHECK(readTime() == doctest::Approx(std::fmod(before + 0.9f, 1.0f)).epsilon(0.01));
		context.Update(0.5f);
		CHECK(readTime() < 1.0f);
		CHECK(playback.IsPlaying());
		CHECK(context.GetUndoStack().GetHistory().size() == steps);

		// Someone else poses the character: theirs stays.
		harness.Run("animation.preview", { { "entity", UUIDToJson(playback.GetEntity()) }, { "clip", c_WaveClip }, { "time", 0.25 } });
		CHECK_FALSE(playback.IsPlaying());
		CHECK(readTime() == doctest::Approx(0.25f));
		// Stopping shows it again.
		harness.Run("clip.play", play);
		harness.Run("clip.play", { { "stop", true } });
		CHECK_FALSE(playback.IsPlaying());
		CHECK(readTime() == doctest::Approx(0.25f));

		// The game ends it, and it does not start beside the game.
		harness.Run("clip.play", play);
		std::string error;
		REQUIRE_MESSAGE(context.Play(&error), error);
		context.Update(0.016f);
		CHECK_FALSE(playback.IsPlaying());
		CHECK_FALSE(harness.Try("clip.play", play).Success);
		context.Stop();
		// On one character of several.
		const std::string floor = harness.Run("entity.create", { { "name", "Floor" } })["id"].get<std::string>();
		harness.Run("asset.place", { { "asset", "Models/Arm.gltf" }, { "point", { 300, 0, 0 } } });
		UUID second = UUID::Null();
		for (const entt::entity handle : context.GetEditScene()->GetRegistry().view<AnimatorComponent>())
		{
			if (const UUID id = Entity(handle, context.GetEditScene().get()).GetUUID(); id != character.GetUUID())
				second = id;
		}
		REQUIRE(second.IsValid());
		context.ClearSelection();
		CHECK(harness.Run("clip.play", { { "clip", c_WaveClip }, { "entity", UUIDToJson(second) } })["entity"] == UUIDToJson(second));
		// The Scene view turns to it only when asked.
		const glm::vec3 elsewhere = context.GetViewport().GetActiveView().GetCamera().GetPosition();
		harness.Run("clip.play", { { "clip", c_WaveClip }, { "entity", UUIDToJson(second) } });
		CHECK(context.GetViewport().GetActiveView().GetCamera().GetPosition() == elsewhere);
		harness.Run("clip.play", { { "clip", c_WaveClip }, { "entity", UUIDToJson(second) }, { "show", true } });
		const glm::vec3 there = context.GetViewport().GetActiveView().GetCamera().GetPosition();
		CHECK(glm::distance(there, glm::vec3(300.0f, 0.0f, 0.0f)) < 30.0f);
		// It stays when it shows the character well already.
		harness.Run("clip.play", { { "clip", c_WaveClip }, { "entity", UUIDToJson(second) }, { "show", true } });
		CHECK(context.GetViewport().GetActiveView().GetCamera().GetPosition() == there);
		harness.Run("clip.play", { { "stop", true } });

		// Refused: what is no clip, an entity without an animator, stop with a clip.
		for (const nlohmann::json& parameters : { nlohmann::json { { "clip", "Models/Arm.gltf" } }, nlohmann::json { { "clip", c_WaveClip }, { "stop", true } },
			nlohmann::json { { "clip", c_WaveClip }, { "entity", floor } }, nlohmann::json::object() })
		{
			CAPTURE(parameters.dump());
			CHECK_FALSE(harness.Try("clip.play", parameters).Success);
		}
		harness.Run("clip.play", play);
		context.NewScene();
		context.Update(0.016f);
		CHECK_FALSE(playback.IsPlaying());
	}

	TEST_CASE("Clips beside a model are never written over when they are damaged, and undo refuses what changed since")
	{
		ModelClipHarness harness;
		const AssetHandle strafe = harness.AddBlenderClip("Strafe");
		harness.Run("clip.rename", { { "clip", UUIDToJson(strafe) }, { "name", "Sidestep" } });
		std::vector<uint8_t> bytes = FileSystem::ReadBytes(harness.Clips).value();

		// Another change of the same clip, by version control: undoing the rename would lose it. The file is read in the background,
		// so undo itself succeeds and a notification says why nothing changed.
		ModelClipFile file = ModelClipFile::Deserialize(bytes).value();
		file.Clips[0].Fingerprint = "v2";
		REQUIRE(FileSystem::WriteBytes(harness.Clips, file.Serialize()));
		REQUIRE(harness.Undo());
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == file.Serialize());
		REQUIRE(harness.GetSaveFailures().size() == 1);
		CHECK_MESSAGE(harness.GetSaveFailures()[0].find("'Sidestep' was changed since") != std::string::npos, harness.GetSaveFailures()[0]);
		// The history went on; with the file as it was, redo finds nothing to do and undo works again.
		REQUIRE(FileSystem::WriteBytes(harness.Clips, bytes));
		REQUIRE(harness.Redo());
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == bytes);
		REQUIRE(harness.Undo());
		CHECK(harness.GetName(strafe) == "Strafe");
		REQUIRE(harness.Redo());
		REQUIRE(FileSystem::ReadBytes(harness.Clips).value() == bytes);

		// A damaged file.
		bytes.back() ^= 0xFF;
		REQUIRE(FileSystem::WriteBytes(harness.Clips, bytes));
		const EditorCommandResult result = harness.Try("clip.rename", { { "clip", c_WaveClip }, { "name", "Greeting" } });
		CHECK_FALSE(result.Success);
		CHECK(result.ErrorKind == EditorCommandError::Failed);
		CHECK_MESSAGE(result.Error.find("damaged") != std::string::npos, result.Error);
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == bytes);
	}

	TEST_CASE("Undo and redo of a clip's change touch no file on the main thread, and answer before the file is written")
	{
		ModelClipHarness harness;
		harness.Run("clip.rename", { { "clip", c_WaveClip }, { "name", "Greeting" } });
		const AssetHandle wave = *UUIDFromJson(nlohmann::json(c_WaveClip));
		for (const bool undo : { true, false })
		{
			CAPTURE(undo);
			const uint64_t operations = FileSystem::GetThreadOperationCount();
			CHECK((undo ? harness.Context.GetUndoStack().Undo() : harness.Context.GetUndoStack().Redo()));
			CHECK(FileSystem::GetThreadOperationCount() == operations);
			// What replaces the scene or quits waits for it, as for a save.
			CHECK(harness.Context.HasSavesInFlight());
			CHECK(WaitUntil([&]() { harness.Context.Update(0.016f); return !harness.Context.HasSavesInFlight(); }, std::chrono::seconds(15)));
			CHECK(FileSystem::GetThreadOperationCount() == operations);
			harness.Settle();
			CHECK((harness.GetName(wave) == "Greeting") == !undo);
		}
	}

	TEST_CASE("Undone and redone at once, and edited twice at once, a model's clips end where the last step leaves them")
	{
		ModelClipHarness harness;
		const AssetHandle strafe = harness.AddBlenderClip("Strafe");
		harness.Run("clip.rename", { { "clip", UUIDToJson(strafe) }, { "name", "Sidestep" } });
		harness.Run("clip.rename", { { "clip", c_WaveClip }, { "name", "Greeting" } });
		// Without waiting for any of them.
		UndoStack& history = harness.Context.GetUndoStack();
		REQUIRE(history.Undo());
		REQUIRE(history.Undo());
		REQUIRE(history.Redo());
		harness.Settle();
		CHECK(harness.GetSaveFailures().empty());
		CHECK(harness.GetName(strafe) == "Sidestep");
		CHECK(harness.GetName(*UUIDFromJson(nlohmann::json(c_WaveClip))) == "Wave");

		EditorCommandResult first = harness.Commands.Execute(harness.Context, "clip.rename", { { "clip", UUIDToJson(strafe) }, { "name", "One" } });
		EditorCommandResult second = harness.Commands.Execute(harness.Context, "clip.rename", { { "clip", c_WaveClip }, { "name", "Two" } });
		first = CompleteCommand(harness.Context, std::move(first));
		second = CompleteCommand(harness.Context, std::move(second));
		CHECK_MESSAGE(first.Success, first.Error);
		CHECK_MESSAGE(second.Success, second.Error);
		CHECK(harness.GetName(strafe) == "One");
		CHECK(harness.GetName(*UUIDFromJson(nlohmann::json(c_WaveClip))) == "Two");
	}

	TEST_CASE("clip.remove gives the model its own clip back while something uses it, and refuses what a mirror follows")
	{
		ModelClipHarness harness;
		const AssetHandle wave = harness.AddBlenderClip("Wave");
		REQUIRE(wave == *UUIDFromJson(nlohmann::json(c_WaveClip)));
		const auto getOrigin = [&]() { return harness.Run("clip.rename", { { "clip", c_WaveClip }, { "name", "Wave" } })["origin"]; };
		REQUIRE(getOrigin() == "Blender");
		harness.Run("clip.create", { { "path", "Wave.stclip" }, { "source", c_WaveClip } });
		const nlohmann::json result = harness.Run("clip.remove", { { "clip", c_WaveClip } });
		CHECK(result["exists"] == true);
		CHECK(result["origin"] == "Model");
		REQUIRE(harness.Undo());
		CHECK(getOrigin() == "Blender");

		// A mirrored clip of Strafe, written beside the model as the editor would.
		const AssetHandle strafe = harness.AddBlenderClip("Strafe");
		std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(harness.Clips);
		ModelClipFile file = ModelClipFile::Deserialize(bytes.value()).value();
		REQUIRE_FALSE(file.AddMirror("Strafe", "Strafe Right", {}).empty());
		REQUIRE(harness.GetAssets().WriteCompanion(harness.Model, ModelClipFile::c_Extension, file.Serialize(), bytes));
		harness.Settle();
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		const EditorCommandResult refused = harness.Try("clip.remove", { { "clip", UUIDToJson(strafe) } });
		CHECK_FALSE(refused.Success);
		CHECK(refused.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK_MESSAGE(refused.Error.find("Strafe Right") != std::string::npos, refused.Error);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);
		CHECK(harness.GetName(strafe) == "Strafe");
	}

	TEST_CASE("While the game plays a model's clips are renamed, removed and brought back")
	{
		ModelClipHarness harness;
		const AssetHandle strafe = harness.AddBlenderClip("Strafe");
		harness.Run("play.start");
		REQUIRE(harness.Context.IsPlaying());
		harness.Run("clip.rename", { { "clip", UUIDToJson(strafe) }, { "name", "Sidestep" } });
		CHECK(harness.GetName(strafe) == "Sidestep");
		harness.Run("clip.remove", { { "clip", UUIDToJson(strafe) } });
		CHECK_FALSE(harness.GetAssets().GetMetadata(strafe));
		harness.Run("edit.undo");
		harness.Settle();
		CHECK(harness.GetName(strafe) == "Sidestep");
		harness.Run("edit.undo");
		harness.Settle();
		CHECK(harness.GetName(strafe) == "Strafe");
		CHECK(harness.Context.IsPlaying());
		harness.Run("play.stop");
	}

	TEST_CASE("Closing the project ends a clip command that waits, and finishes an undo that was asked for")
	{
		ModelClipHarness harness;
		harness.Run("clip.rename", { { "clip", c_WaveClip }, { "name", "Greeting" } });
		// The command waits for the model's import, which nothing applies before the project closes.
		REQUIRE(harness.GetAssets().ReimportAssetInBackground(harness.Model));
		EditorCommandResult waiting = harness.Commands.Execute(harness.Context, "clip.rename", { { "clip", c_WaveClip }, { "name", "Late" } });
		REQUIRE(waiting.IsPending());
		harness.Context.CloseProject();
		waiting = CompleteCommand(harness.Context, std::move(waiting));
		CHECK_FALSE(waiting.Success);
		CHECK(waiting.ErrorKind == EditorCommandError::Cancelled);
		CHECK(ModelClipFile::Deserialize(FileSystem::ReadBytes(harness.Clips).value())->Clips[0].Name == "Greeting");

		harness.Run("project.open", { { "path", FileSystem::ToUTF8(harness.ProjectFile) } });
		harness.Run("clip.rename", { { "clip", c_WaveClip }, { "name", "Again" } });
		REQUIRE(harness.Context.GetUndoStack().Undo());
		harness.Context.CloseProject();
		CHECK(ModelClipFile::Deserialize(FileSystem::ReadBytes(harness.Clips).value())->Clips[0].Name == "Greeting");
	}

	TEST_CASE("Files of clips alone cannot be placed, and asset.info says what they hold instead of a size")
	{
		ModelClipHarness harness;
		nlohmann::json document = CreateSkinnedArmDocument();
		document.erase("meshes");
		document.erase("skins");
		document["nodes"][0] = { { "name", "Arm" } };
		const std::filesystem::path file = CreateTemporaryDirectory("EditorModelClipAlone") / "Moves.gltf";
		REQUIRE(FileSystem::WriteText(file, JsonUtils::Dump(document)));
		std::string error;
		const AssetHandle clips = harness.GetAssets().ImportExternalFile(file, "Models", &error);
		REQUIRE_MESSAGE(clips.IsValid(), error);
		const size_t steps = harness.Context.GetUndoStack().GetHistory().size();
		for (const auto& [command, parameters] : { std::pair<const char*, nlohmann::json> { "prefab.instantiate", { { "prefab", UUIDToJson(clips) } } },
			{ "asset.place", { { "asset", UUIDToJson(clips) }, { "ray", { { "origin", { 0, 5, 0 } }, { "direction", { 0, -1, 0 } } } } } } })
		{
			CAPTURE(command);
			const EditorCommandResult refused = harness.Try(command, parameters);
			CHECK_FALSE(refused.Success);
			CHECK_MESSAGE(refused.Error.find("Moves holds only animations") != std::string::npos, refused.Error);
		}
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == steps);
		const nlohmann::json info = harness.Run("asset.info", { { "asset", UUIDToJson(clips) } });
		CHECK(info["animationsOnly"] == 2);
		CHECK_FALSE(info.contains("bounds"));
		CHECK_FALSE(harness.Run("asset.info", { { "asset", UUIDToJson(harness.Model) } }).contains("animationsOnly"));

		// With a camera it is worth placing.
		document["cameras"] = nlohmann::json::array({ { { "type", "perspective" }, { "perspective", { { "yfov", 0.8 }, { "znear", 0.1 } } } } });
		document["nodes"][0]["camera"] = 0;
		REQUIRE(FileSystem::WriteText(harness.Clips.parent_path() / "Moves.gltf", JsonUtils::Dump(document)));
		REQUIRE(harness.GetAssets().ReimportAsset(clips));
		CHECK_FALSE(harness.Run("asset.info", { { "asset", UUIDToJson(clips) } }).contains("animationsOnly"));
		CHECK(harness.Try("prefab.instantiate", { { "prefab", UUIDToJson(clips) } }).Success);
	}

	TEST_CASE("A change of a clip file holds what differs and applies both ways, beside other changes")
	{
		ModelClipFile before;
		before.Blend = "Robot.blend";
		before.Clips = { MakeClip("A", "A"), MakeClip("B", "B"), MakeClip("C", "C") };
		ModelClipFile after = before;
		after.FrameRate = 30.0;
		after.Clips.erase(after.Clips.begin());
		after.Clips[0].Name = "Bee";
		after.Clips.push_back(MakeClip("D", "D"));
		const ModelClipChange change = ModelClipChange::Find(before, after);
		CHECK(change.Entries.size() == 3);
		CHECK_FALSE(change.IsEmpty());
		CHECK(ModelClipChange::Find(before, before).IsEmpty());
		std::string error;
		ModelClipFile file = after;
		REQUIRE_MESSAGE(change.Apply(file, true, &error), error);
		CHECK(file == before);
		REQUIRE_MESSAGE(change.Apply(file, false, &error), error);
		CHECK(file == after);

		// Another clip's change stays; a change of one of these is a conflict, and nothing is applied.
		file.Clips[1].Name = "Sea";
		REQUIRE(change.Apply(file, true, &error));
		CHECK(file.Find("C")->Name == "Sea");
		CHECK(file.Find("A"));
		file = after;
		file.Clips[2].Name = "Dee";
		const ModelClipFile changed = file;
		CHECK_FALSE(change.Apply(file, true, &error));
		CHECK(error.find("'D' was changed since") != std::string::npos);
		CHECK(file == changed);
		file.Clips.erase(file.Clips.begin());
		CHECK_FALSE(change.Apply(file, true, &error));
		CHECK_MESSAGE(error.find("is no longer there") != std::string::npos, error);
		// What is as it should become stays: an undo that could not be written leaves its redo nothing to do.
		file = after;
		CHECK(change.Apply(file, false, &error));
		CHECK(file == after);

		// A rename holds the keys once.
		ModelClipFile renamed = before;
		renamed.Clips[0].Name = "Ay";
		const ModelClipChange rename = ModelClipChange::Find(before, renamed);
		REQUIRE(rename.Entries.size() == 1);
		CHECK(rename.Entries[0].SameKeys);
		CHECK(rename.Entries[0].After->Keys.empty());
		CHECK(rename.Entries[0].Get(true) == renamed.Clips[0]);
		file = before;
		REQUIRE(rename.Apply(file, false, &error));
		CHECK(file == renamed);
	}
}
