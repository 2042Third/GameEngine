#include <doctest/doctest.h>

#include "Editor/AssetEdit.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/DocumentSaver.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "Editor/SaveTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Scene/Prefab.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// How long a save may take before a test gives up on it (a hang, never a slow machine).
	constexpr std::chrono::minutes c_AssetSaveTimeout { 5 };

	// An editor with a project holding the material "Materials/Red.stmat" (Roughness 0.5, Metallic 0).
	struct AssetSaves
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Directory;
		AssetHandle Red = UUID::Null();
		std::filesystem::path RedFile;

		explicit AssetSaves(const std::string& name)
			: Directory(CreateTemporaryDirectory(name) / "Game")
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(Directory) }, { "name", "Game" } });
			Red = *UUIDFromJson(Run("material.create", { { "path", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.5 } } } })["asset"]);
			RedFile = Context.GetAssetManager()->GetAbsolutePath(Red);
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		// Updates the editor (as frames do) until no save is in flight.
		void FinishSaves()
		{
			REQUIRE(WaitUntil([&]()
			{
				Context.Update(Timestep(1.0f / 60.0f));
				return !Context.HasSavesInFlight();
			}, c_AssetSaveTimeout));
		}

		// The bytes of a file now, whatever is in flight.
		static std::vector<uint8_t> ReadNow(const std::filesystem::path& file)
		{
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(file);
			REQUIRE(bytes.has_value());
			return *bytes;
		}

		// The loaded material, as the renderer gets it.
		MaterialProperties Loaded() const
		{
			const Ref<Material> material = Context.GetAssetManager()->PeekLoadedAsset<Material>(Red);
			REQUIRE(material);
			return material->GetProperties();
		}

		// The canonical document of the loaded material: what an edit saves.
		std::vector<uint8_t> LoadedDocument() const
		{
			const Ref<Material> material = Context.GetAssetManager()->PeekLoadedAsset<Material>(Red);
			REQUIRE(material);
			const std::string text = JsonUtils::Dump(material->Serialize(), 1, '\t') + "\n";
			return std::vector<uint8_t>(text.begin(), text.end());
		}

		// The bytes the newest save in flight writes into the material's file (empty when none does).
		std::vector<uint8_t> Pending() const
		{
			const std::string* document = Context.GetDocumentSaver().FindPendingDocument(Red);
			return document ? std::vector<uint8_t>(document->begin(), document->end()) : std::vector<uint8_t>();
		}
	};

}

TEST_SUITE("Editor.Saves")
{
	TEST_CASE("An asset edit returns before its file is written, which then holds the document, and undo and redo write through the saver")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveEdit");
		const std::vector<uint8_t> before = AssetSaves::ReadNow(editor.RedFile);
		REQUIRE(AssetManager::LoadAssetSync<Material>(editor.Red));

		std::vector<uint8_t> after;
		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			// Shown at once, written later: the frame wrote nothing.
			CHECK(editor.Loaded().Roughness == 0.9f);
			CHECK(AssetSaves::ReadNow(editor.RedFile) == before);
			CHECK(editor.Context.HasSavesInFlight());
			CHECK(editor.Context.GetDocumentSaver().IsSaving(editor.Red));
			after = editor.LoadedDocument();
			CHECK(editor.Pending() == after);
			const nlohmann::json saving = editor.Run("editor.status")["saving"];
			REQUIRE(saving.size() == 1);
			CHECK(saving[0]["label"] == "Materials/Red.stmat");
			// What is being saved counts as saved.
			CHECK(editor.Run("material.get", { { "material", "Materials/Red.stmat" } })["saved"] == true);
			CHECK_FALSE(editor.Context.IsSceneModified());
		}
		editor.FinishSaves();
		CHECK(AssetSaves::ReadNow(editor.RedFile) == after);
		CHECK(editor.Loaded().Roughness == 0.9f);

		// Undo publishes the old document at once and writes its bytes back through the saver.
		{
			BackgroundGate gate;
			editor.Run("edit.undo");
			CHECK(editor.Loaded().Roughness == 0.5f);
			CHECK(AssetSaves::ReadNow(editor.RedFile) == after);
			CHECK(editor.Pending() == before);
		}
		editor.FinishSaves();
		CHECK(AssetSaves::ReadNow(editor.RedFile) == before);

		{
			BackgroundGate gate;
			editor.Run("edit.redo");
			CHECK(editor.Loaded().Roughness == 0.9f);
			CHECK(AssetSaves::ReadNow(editor.RedFile) == before);
		}
		editor.FinishSaves();
		CHECK(AssetSaves::ReadNow(editor.RedFile) == after);
		CHECK_FALSE(editor.Context.IsSceneModified());
	}

	TEST_CASE("An edit made while an asset's save is in flight starts from what that save writes")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveStacked");
		const std::vector<uint8_t> before = AssetSaves::ReadNow(editor.RedFile);
		std::vector<uint8_t> first;
		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			first = editor.LoadedDocument();
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Metallic", 1.0 } } } });
			CHECK(editor.Loaded().Roughness == 0.9f);
			CHECK(editor.Loaded().Metallic == 1.0f);
			CHECK(AssetSaves::ReadNow(editor.RedFile) == before);
			// The second step's state before is the first edit's document, not the file: undoing it keeps the first edit.
			editor.Run("edit.undo");
			CHECK(editor.Loaded().Roughness == 0.9f);
			CHECK(editor.Loaded().Metallic == 0.0f);
			CHECK(editor.Pending() == first);
		}
		editor.FinishSaves();
		CHECK(AssetSaves::ReadNow(editor.RedFile) == first);
		editor.Run("edit.undo");
		editor.FinishSaves();
		CHECK(AssetSaves::ReadNow(editor.RedFile) == before);
		CHECK(editor.Loaded().Roughness == 0.5f);
	}

	TEST_CASE("An asset edit of a material that is not loaded is published until its file is written")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveUnloaded");
		editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
		editor.FinishSaves();
		AssetManagerBase& assets = *editor.Context.GetAssetManager();
		{
			BackgroundGate gate;
			editor.Run("edit.undo");
			assets.UnloadAsset(editor.Red);
			editor.Run("edit.redo");
			// A load now would read the older file: the edit is the loaded object instead.
			CHECK(assets.GetAssetState(editor.Red) == AssetState::Ready);
			CHECK(editor.Loaded().Roughness == 0.9f);
		}
		editor.FinishSaves();
		CHECK(Material::Deserialize(AssetSaves::ReadNow(editor.RedFile))->GetProperties().Roughness == 0.9f);
	}

	TEST_CASE("A prefab applied from an instance is published at once and its file written in the background")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSavePrefab");
		const std::string crate = editor.Run("entity.create", { { "name", "Crate" } })["id"].get<std::string>();
		const nlohmann::json created = editor.Run("prefab.create", { { "entities", { crate } }, { "path", "Prefabs/Crate.stprefab" } });
		const AssetHandle prefab = *UUIDFromJson(created["asset"]);
		const std::filesystem::path prefabFile = editor.Context.GetAssetManager()->GetAbsolutePath(prefab);
		const std::vector<uint8_t> before = AssetSaves::ReadNow(prefabFile);
		editor.Run("entity.create", { { "name", "Light" }, { "parent", crate } });
		{
			BackgroundGate gate;
			editor.Run("prefab.apply", { { "entity", crate } });
			CHECK(AssetSaves::ReadNow(prefabFile) == before);
			CHECK(editor.Context.GetDocumentSaver().IsSaving(prefab));
			const Ref<Prefab> loaded = AssetManager::LoadAssetSync<Prefab>(prefab);
			REQUIRE(loaded);
			CHECK(loaded->GetSnapshot()["Entities"].size() == 2);
		}
		editor.FinishSaves();
		const Ref<Prefab> written = Prefab::Deserialize(AssetSaves::ReadNow(prefabFile));
		REQUIRE(written);
		CHECK(written->GetSnapshot()["Entities"].size() == 2);

		// The step's undo writes the prefab's old bytes back.
		editor.Run("edit.undo");
		editor.FinishSaves();
		CHECK(AssetSaves::ReadNow(prefabFile) == before);
		CHECK(AssetManager::LoadAssetSync<Prefab>(prefab)->GetSnapshot()["Entities"].size() == 1);
	}

	TEST_CASE("Quitting and closing the project with an asset save in flight wait for it")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveQuit");
		std::vector<uint8_t> after;
		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			after = editor.LoadedDocument();
			EditorCommandResult quit = editor.Commands.Execute(editor.Context, "editor.quit", { { "force", true } });
			REQUIRE(quit.IsPending());
			editor.Context.Update(Timestep(1.0f / 60.0f));
			REQUIRE_FALSE(PollCommandResult(quit, editor.Context));
			CHECK_FALSE(editor.Context.IsQuitRequested());
			gate.Open();
			quit = CompleteCommand(editor.Context, std::move(quit));
			REQUIRE(quit.Success);
			CHECK(editor.Context.IsQuitRequested());
		}
		CHECK(AssetSaves::ReadNow(editor.RedFile) == after);

		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.25 } } } });
			after = editor.LoadedDocument();
			EditorCommandResult close = editor.Commands.Execute(editor.Context, "project.close", { { "force", true } });
			REQUIRE(close.IsPending());
			editor.Context.Update(Timestep(1.0f / 60.0f));
			REQUIRE_FALSE(PollCommandResult(close, editor.Context));
			CHECK(editor.Context.HasProject());
			gate.Open();
			close = CompleteCommand(editor.Context, std::move(close));
			REQUIRE(close.Success);
		}
		CHECK_FALSE(editor.Context.HasProject());
		CHECK(AssetSaves::ReadNow(editor.RedFile) == after);
	}

	TEST_CASE("An asset save that fails says so in a notification, and the loaded asset follows the file again")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveFailure");
		const std::filesystem::path folder = editor.RedFile.parent_path();
		const std::filesystem::path moved = folder.parent_path() / "MovedAway";
		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			CHECK(editor.Loaded().Roughness == 0.9f);
			// The material's folder is a file by the time the save writes.
			std::error_code error;
			std::filesystem::rename(folder, moved, error);
			REQUIRE_FALSE(error);
			REQUIRE(FileSystem::WriteText(folder, "not a folder"));
		}
		// Written (and failed), not published yet: the folder comes back before the frame takes the outcome.
		REQUIRE(WaitUntil([&]()
		{
			const std::vector<DocumentSaveStatus> statuses = editor.Context.GetDocumentSaver().GetActiveStatuses();
			return !statuses.empty() && statuses.front().State == DocumentSaveState::Publishing;
		}, c_AssetSaveTimeout));
		std::error_code error;
		REQUIRE(std::filesystem::remove(folder, error));
		std::filesystem::rename(moved, folder, error);
		REQUIRE_FALSE(error);
		editor.FinishSaves();

		bool toast = false;
		for (const EditorNotification& notification : editor.Context.GetNotifications().GetActive())
		{
			if (notification.Level == NotificationLevel::Error && notification.Title == "Saving 'Materials/Red.stmat' failed")
			{
				toast = true;
				CHECK(notification.ShowConsole);
				CHECK(notification.Asset == editor.Red);
			}
		}
		CHECK(toast);
		REQUIRE(WaitUntil([&]()
		{
			editor.Context.Update(Timestep(1.0f / 60.0f));
			const Ref<Material> material = editor.Context.GetAssetManager()->PeekLoadedAsset<Material>(editor.Red);
			return material && material->GetProperties().Roughness == 0.5f;
		}, c_AssetSaveTimeout));
	}
}
