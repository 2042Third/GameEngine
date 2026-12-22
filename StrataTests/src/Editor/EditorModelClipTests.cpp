#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Editor/CommandTestUtils.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ModelClipEdit.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/PropertyJson.h>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The feature project's arm (Models/Arm.gltf) and its Wave clip.
	constexpr const char* c_WaveClip = "149C5DE55254DA1F";

	struct ModelClipHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Clips; // The file beside the arm
		AssetHandle Model = UUID::Null();

		ModelClipHarness()
		{
			const std::filesystem::path projectFile = CopyFeatureProject(CreateTemporaryDirectory("EditorModelClip") / "Project");
			// The arm starts with the clips of its own file only.
			Clips = projectFile.parent_path() / "Assets" / "Models" / "Arm.gltf.stkeys";
			REQUIRE(FileSystem::Remove(Clips));
			Run("project.open", { { "path", FileSystem::ToUTF8(projectFile) } });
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
			CHECK(WaitUntil([&]() { Context.Update(0.016f); return !GetAssets().IsImportPending(Model); }, std::chrono::milliseconds(15000)));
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

	TEST_CASE("Clips beside a model are never written over when they are damaged, and undo refuses what changed since")
	{
		ModelClipHarness harness;
		const AssetHandle strafe = harness.AddBlenderClip("Strafe");
		harness.Run("clip.rename", { { "clip", UUIDToJson(strafe) }, { "name", "Sidestep" } });
		std::vector<uint8_t> bytes = FileSystem::ReadBytes(harness.Clips).value();

		// Another change of the same clip, by version control: undoing the rename would lose it.
		ModelClipFile file = ModelClipFile::Deserialize(bytes).value();
		file.Clips[0].Fingerprint = "v2";
		REQUIRE(FileSystem::WriteBytes(harness.Clips, file.Serialize()));
		CHECK_FALSE(harness.Context.GetUndoStack().Undo());
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == file.Serialize());

		// A damaged file.
		bytes.back() ^= 0xFF;
		REQUIRE(FileSystem::WriteBytes(harness.Clips, bytes));
		const EditorCommandResult result = harness.Try("clip.rename", { { "clip", c_WaveClip }, { "name", "Greeting" } });
		CHECK_FALSE(result.Success);
		CHECK(result.ErrorKind == EditorCommandError::Failed);
		CHECK_MESSAGE(result.Error.find("damaged") != std::string::npos, result.Error);
		CHECK(FileSystem::ReadBytes(harness.Clips).value() == bytes);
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
	}
}
