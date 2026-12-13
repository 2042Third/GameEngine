#include <doctest/doctest.h>

#include "Editor/AssetEdit.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/DocumentSaver.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "Editor/PrefabSync.h"
#include "Editor/SaveTestUtils.h"
#include "Editor/WorldProjectUtils.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Scene/Prefab.h>
#include <Strata/Scene/Scene.h>
#include <Strata/World/WorldAsset.h>

#include <algorithm>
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

		size_t HistorySize() { return Context.GetUndoStack().GetHistory().size(); }

		// Notifications that say a save of the material failed.
		size_t CountFailures() const
		{
			size_t count = 0;
			for (const EditorNotification& notification : Context.GetNotifications().GetActive())
			{
				if (notification.Level == NotificationLevel::Error && notification.Title == "Saving 'Materials/Red.stmat' failed")
					count += notification.Count;
			}
			return count;
		}
	};

	// Makes the material's folder a file until Restore (or the end of the scope): a write into it fails.
	class BrokenFolder
	{
	public:
		explicit BrokenFolder(const std::filesystem::path& folder)
			: m_Folder(folder), m_Moved(folder.parent_path() / "MovedAway")
		{
			std::error_code error;
			std::filesystem::rename(m_Folder, m_Moved, error);
			REQUIRE_FALSE(error);
			REQUIRE(FileSystem::WriteText(m_Folder, "not a folder"));
		}

		~BrokenFolder()
		{
			Restore();
		}

		BrokenFolder(const BrokenFolder&) = delete;
		BrokenFolder& operator=(const BrokenFolder&) = delete;

		void Restore()
		{
			if (m_Restored)
				return;
			m_Restored = true;
			std::error_code error;
			std::filesystem::remove(m_Folder, error);
			CHECK_FALSE(error);
			std::filesystem::rename(m_Moved, m_Folder, error);
			CHECK_FALSE(error);
		}
	private:
		std::filesystem::path m_Folder;
		std::filesystem::path m_Moved;
		bool m_Restored = false;
	};

	// Waits until the save that writes now has written (or failed) and waits for the frame to publish it.
	void WaitUntilWritten(const DocumentSaver& saver, std::chrono::minutes timeout)
	{
		REQUIRE(WaitUntil([&]()
		{
			const std::vector<DocumentSaveStatus> statuses = saver.GetActiveStatuses();
			return !statuses.empty() && statuses.front().State == DocumentSaveState::Publishing;
		}, timeout));
	}

	const PropertyInfo& FindMaterialProperty(std::string_view name)
	{
		const std::vector<PropertyInfo>& properties = Material::GetPropertyInfos();
		const auto it = std::find_if(properties.begin(), properties.end(), [name](const PropertyInfo& property) { return property.Name == name; });
		REQUIRE(it != properties.end());
		return *it;
	}

	// An editor with a copy of the feature project open: its clip setups and animation controllers.
	struct FeatureSaves
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		FeatureSaves()
		{
			const std::filesystem::path projectFile = CopyFeatureProject(CreateTemporaryDirectory("AssetSaveFeature") / "Project");
			Run("project.open", { { "path", FileSystem::ToUTF8(projectFile) } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		void FinishSaves()
		{
			REQUIRE(WaitUntil([&]()
			{
				Context.Update(Timestep(1.0f / 60.0f));
				return !Context.HasSavesInFlight();
			}, c_AssetSaveTimeout));
		}

		std::vector<uint8_t> ReadFile(const char* asset) const
		{
			const std::filesystem::path path = Context.GetAssetManager()->GetAbsolutePath(*UUIDFromJson(nlohmann::json(asset)));
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(path);
			REQUIRE(bytes.has_value());
			return *bytes;
		}

		std::string Pending(const char* asset) const
		{
			const std::string* document = Context.GetDocumentSaver().FindPendingDocument(*UUIDFromJson(nlohmann::json(asset)));
			return document ? *document : std::string();
		}
	};

	// The feature project's Swing clip setup, its version 1 arm controller and its graph controller.
	constexpr const char* c_SwingSetup = "F7A0000000000014";
	constexpr const char* c_ArmController = "F7A000000000000C";
	constexpr const char* c_ArmGraph = "F7A0000000000013";

	// The IDs of the events of a clip setup's track as clip.info describes them (what is being saved).
	std::vector<std::string> ListEvents(FeatureSaves& editor, std::string_view track)
	{
		std::vector<std::string> ids;
		const nlohmann::json info = editor.Run("clip.info", { { "clip", c_SwingSetup } });
		for (const nlohmann::json& described : info["setup"]["Tracks"])
		{
			if (described["Name"] != track)
				continue;
			for (const nlohmann::json& event : described["Events"])
			{
				if (event.contains("ID"))
					ids.push_back(event["ID"].get<std::string>());
			}
		}
		return ids;
	}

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

	TEST_CASE("An asset save that fails takes the change back, says so once in a notification, and its undo writes nothing")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveFailure");
		const std::vector<uint8_t> before = AssetSaves::ReadNow(editor.RedFile);
		std::optional<BrokenFolder> broken;
		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			CHECK(editor.Loaded().Roughness == 0.9f);
			// The material's folder is a file by the time the save writes.
			broken.emplace(editor.RedFile.parent_path());
		}
		// Written (and failed), not published yet: the folder comes back before the frame takes the outcome.
		WaitUntilWritten(editor.Context.GetDocumentSaver(), c_AssetSaveTimeout);
		broken->Restore();
		editor.FinishSaves();

		bool toast = false;
		for (const EditorNotification& notification : editor.Context.GetNotifications().GetActive())
		{
			if (notification.Level == NotificationLevel::Error && notification.Title == "Saving 'Materials/Red.stmat' failed")
			{
				toast = true;
				CHECK(notification.ShowConsole);
				CHECK(notification.Asset == editor.Red);
				// What became of the change, and what to do.
				CHECK_MESSAGE(notification.Message.find("The change was taken back in the editor") == 0, notification.Message);
				CHECK_MESSAGE(notification.Message.find("then make the change again") != std::string::npos, notification.Message);
			}
		}
		CHECK(toast);
		CHECK(editor.CountFailures() == 1);
		REQUIRE(WaitUntil([&]()
		{
			editor.Context.Update(Timestep(1.0f / 60.0f));
			const Ref<Material> material = editor.Context.GetAssetManager()->PeekLoadedAsset<Material>(editor.Red);
			return material && material->GetProperties().Roughness == 0.5f;
		}, c_AssetSaveTimeout));
		CHECK(AssetSaves::ReadNow(editor.RedFile) == before);

		// The step stays: its undo finds the file holding its state before and writes nothing (no second failure), and its
		// redo writes the change again, now that the file can be written.
		CHECK(editor.Context.GetUndoStack().GetUndoName() == "Edit Red Roughness");
		editor.Run("edit.undo");
		CHECK_FALSE(editor.Context.HasSavesInFlight());
		CHECK(editor.Loaded().Roughness == 0.5f);
		editor.Run("edit.redo");
		CHECK(editor.Loaded().Roughness == 0.9f);
		editor.FinishSaves();
		CHECK(Material::Deserialize(AssetSaves::ReadNow(editor.RedFile))->GetProperties().Roughness == 0.9f);
		CHECK(editor.CountFailures() == 1);
	}

	TEST_CASE("An asset save that fails while a newer save of it waits leaves the newer edit loaded and says nothing of the older")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveFailureQueued");
		std::optional<BrokenFolder> broken;
		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			// Queued behind the first, and holding it (an edit starts from what is being saved).
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Metallic", 1.0 } } } });
			CHECK(editor.Context.GetDocumentSaver().GetActiveStatuses().size() == 2);
			broken.emplace(editor.RedFile.parent_path());
		}
		WaitUntilWritten(editor.Context.GetDocumentSaver(), c_AssetSaveTimeout);
		broken->Restore();
		editor.FinishSaves();
		// No reload of the older file over the newer edit, which is written.
		CHECK(editor.Loaded().Roughness == 0.9f);
		CHECK(editor.Loaded().Metallic == 1.0f);
		const Ref<Material> written = Material::Deserialize(AssetSaves::ReadNow(editor.RedFile));
		REQUIRE(written);
		CHECK(written->GetProperties().Roughness == 0.9f);
		CHECK(written->GetProperties().Metallic == 1.0f);
		CHECK(editor.CountFailures() == 0);
	}

	TEST_CASE("A written asset edit publishes a content change, so that what is derived from its file follows it")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveContentChange");
		REQUIRE(AssetManager::LoadAssetSync<Material>(editor.Red));
		AssetManagerBase& assets = *editor.Context.GetAssetManager();
		uint64_t published = 0;
		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			// The edit published its object now; caches keyed by the file (thumbnails) took that change while the file was old.
			editor.Context.Update(Timestep(1.0f / 60.0f));
			published = assets.GetContentVersion();
		}
		editor.FinishSaves();
		std::vector<AssetHandle> changed;
		REQUIRE(assets.GetContentChanges(published, changed));
		CHECK(std::find(changed.begin(), changed.end(), editor.Red) != changed.end());
	}

	TEST_CASE("Moving, deleting and finding the uses of assets wait for asset edits being saved")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveMove");
		const AssetHandle blue = *UUIDFromJson(editor.Run("material.create", { { "path", "Materials/Blue.stmat" } })["asset"]);
		const std::string crate = editor.Run("entity.create", { { "name", "Crate" } })["id"].get<std::string>();
		const AssetHandle prefab = *UUIDFromJson(editor.Run("prefab.create", { { "entities", { crate } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]);
		const std::string light = editor.Run("entity.create", { { "name", "Light" }, { "parent", crate }, { "components", { { "MeshRenderer",
			{ { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) }, { "Material", UUIDToJson(blue) } } } } } })["id"].get<std::string>();
		std::vector<uint8_t> edited;
		{
			BackgroundGate gate;
			// The prefab's new entity uses Blue, recorded once the prefab is written; the scene's own use goes.
			editor.Run("prefab.apply", { { "entity", crate } });
			editor.Run("entity.delete", { { "entities", { light } } });
			EditorCommandResult found = editor.Commands.Execute(editor.Context, "asset.findReferences", { { "asset", "Materials/Blue.stmat" } });
			EditorCommandResult deleted = editor.Commands.Execute(editor.Context, "asset.delete", { { "asset", "Materials/Blue.stmat" } });
			// The material's file is held by its save: the move waits instead of failing on it.
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			edited = editor.LoadedDocument();
			EditorCommandResult moved = editor.Commands.Execute(editor.Context, "asset.move", { { "asset", "Materials/Red.stmat" }, { "path", "Art/Red.stmat" } });
			EditorCommandResult folder = editor.Commands.Execute(editor.Context, "asset.moveFolder", { { "path", "Prefabs" }, { "to", "Art/Prefabs" } });
			REQUIRE(found.IsPending());
			REQUIRE(deleted.IsPending());
			REQUIRE(moved.IsPending());
			REQUIRE(folder.IsPending());
			editor.Context.Update(Timestep(1.0f / 60.0f));
			CHECK_FALSE(PollCommandResult(moved, editor.Context));
			gate.Open();
			found = CompleteCommand(editor.Context, std::move(found));
			deleted = CompleteCommand(editor.Context, std::move(deleted));
			moved = CompleteCommand(editor.Context, std::move(moved));
			folder = CompleteCommand(editor.Context, std::move(folder));
			REQUIRE(found.Success);
			REQUIRE(found.Value["referencedBy"].size() == 1);
			CHECK(found.Value["referencedBy"][0]["asset"] == UUIDToJson(prefab));
			CHECK_FALSE(deleted.Success);
			CHECK_MESSAGE(deleted.Error.find("Crate") != std::string::npos, deleted.Error);
			INFO(moved.Error);
			CHECK(moved.Success);
			INFO(folder.Error);
			CHECK(folder.Success);
		}
		CHECK(editor.Context.GetAssetManager()->IsHandleValid(blue));
		CHECK(editor.Context.GetAssetManager()->GetMetadata(editor.Red)->Path == "Art/Red.stmat");
		CHECK(AssetSaves::ReadNow(editor.Context.GetAssetManager()->GetAbsolutePath(editor.Red)) == edited);
		CHECK(editor.Context.GetAssetManager()->GetMetadata(prefab)->Path == "Art/Prefabs/Crate.stprefab");
		// Waiting makes them refused in a batch, which runs within its frame.
		CHECK_FALSE(CompleteCommand(editor.Context, editor.Commands.Execute(editor.Context, "editor.batch",
			{ { "steps", { { { "command", "asset.move" }, { "parameters", { { "asset", "Art/Red.stmat" }, { "path", "Red.stmat" } } } } } } })).Success);
	}

	TEST_CASE("While a prefab's save is in flight, instances read the prefab as it is being saved")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSavePrefabReads");
		const std::string crate = editor.Run("entity.create", { { "name", "Crate" } })["id"].get<std::string>();
		const AssetHandle prefab = *UUIDFromJson(editor.Run("prefab.create", { { "entities", { crate } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]);
		const std::string other = editor.Run("prefab.instantiate", { { "prefab", UUIDToJson(prefab) } })["id"].get<std::string>();
		editor.Run("entity.create", { { "name", "Light" }, { "parent", crate } });
		{
			BackgroundGate gate;
			editor.Run("prefab.apply", { { "entity", crate } });
			const std::optional<nlohmann::json> stored = PrefabSyncUtils::ReadTemplate(editor.Context, prefab);
			REQUIRE(stored.has_value());
			CHECK((*stored)["Entities"].size() == 2);
			// The applied instance, the other one (which took the change) and a new one match the prefab being saved.
			CHECK(editor.Run("prefab.status", { { "entity", crate } })["modified"] == false);
			const std::string added = editor.Run("prefab.instantiate", { { "prefab", UUIDToJson(prefab) } })["id"].get<std::string>();
			for (int frame = 0; frame < 3; frame++)
				editor.Context.Update(Timestep(1.0f / 60.0f));
			const nlohmann::json status = editor.Run("prefab.status", { { "entity", added } });
			CHECK(status["modified"] == false);
			CHECK(status["outdated"] == false);
			CHECK(editor.Run("prefab.status", { { "entity", other } })["modified"] == false);
			CHECK(editor.Context.GetUndoStack().GetHistory().size() >= 2);
			editor.Run("edit.undo");
			// The instantiation is undone, and the apply is the step below it, not a sync that reverted the instances.
			CHECK(editor.Context.GetUndoStack().GetUndoName() == "Apply Prefab Crate");
		}
		editor.FinishSaves();
		CHECK(Prefab::Deserialize(AssetSaves::ReadNow(editor.Context.GetAssetManager()->GetAbsolutePath(prefab)))->GetSnapshot()["Entities"].size() == 2);
	}

	TEST_CASE("An edit that only returns a preview to what is being saved saves nothing and records no step")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveUnchanged");
		BackgroundGate gate;
		editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
		editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.3 } } }, { "save", false } });
		CHECK(editor.Loaded().Roughness == 0.3f);
		const size_t saves = editor.Context.GetDocumentSaver().GetActiveStatuses().size();
		const size_t history = editor.HistorySize();
		editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
		CHECK(editor.Loaded().Roughness == 0.9f);
		CHECK(editor.Context.GetDocumentSaver().GetActiveStatuses().size() == saves);
		CHECK(editor.HistorySize() == history);
	}

	TEST_CASE("A drag that saves every step keeps one request queued and is one undo step back to the file before it")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveDrag");
		const std::vector<uint8_t> before = AssetSaves::ReadNow(editor.RedFile);
		const PropertyInfo& roughness = FindMaterialProperty("Roughness");
		const size_t history = editor.HistorySize();
		{
			BackgroundGate gate;
			std::string error;
			for (int step = 0; step < 60; step++)
			{
				REQUIRE_MESSAGE(AssetEdit::SetMaterialProperty(editor.Context, editor.Red, roughness, PropertyValue(step / 120.0f), false, &error), error);
				// The one that writes and one queued, which each newer step replaces.
				CHECK(editor.Context.GetDocumentSaver().GetActiveStatuses().size() <= 2);
			}
			editor.Context.GetUndoStack().BreakMerge();
		}
		editor.FinishSaves();
		CHECK(Material::Deserialize(AssetSaves::ReadNow(editor.RedFile))->GetProperties().Roughness == 59.0f / 120.0f);
		CHECK(editor.HistorySize() == history + 1);
		editor.Run("edit.undo");
		editor.FinishSaves();
		CHECK(AssetSaves::ReadNow(editor.RedFile) == before);
	}

	TEST_CASE("An asset edit's published object stays loaded until its file is written")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveResidency");
		AssetManagerBase& assets = *editor.Context.GetAssetManager();
		const auto trim = [&]()
		{
			for (int frame = 0; frame < 3; frame++)
				editor.Context.Update(Timestep(1.0f / 60.0f));
			return assets.TrimUnused(0);
		};
		{
			BackgroundGate gate;
			editor.Run("material.set", { { "material", "Materials/Red.stmat" }, { "properties", { { "Roughness", 0.9 } } } });
			// Nothing else holds it: a trim would evict it, and a load read the older file.
			trim();
			CHECK(assets.GetAssetState(editor.Red) == AssetState::Ready);
			CHECK(editor.Loaded().Roughness == 0.9f);
		}
		editor.FinishSaves();
		// Once written, it is an asset like any other: the same trim evicts it.
		trim();
		CHECK(assets.GetAssetState(editor.Red) == AssetState::Unloaded);
	}

	TEST_CASE("A step of a closed project, and reads of an asset the scene's save writes, refuse")
	{
		GatedJobSystem jobs;
		AssetSaves editor("AssetSaveRefusals");
		std::vector<uint8_t> document = AssetSaves::ReadNow(editor.RedFile);
		std::string error;

		// The scene's save writes it from a snapshot: there are no bytes of it to start an edit from.
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		const AssetHandle scene = editor.Context.GetSceneHandle();
		{
			BackgroundGate gate;
			REQUIRE(editor.Commands.Execute(editor.Context, "scene.save", { { "wait", false } }).Success);
			std::vector<uint8_t> bytes;
			CHECK_FALSE(AssetEdit::ReadDocument(editor.Context, scene, bytes, &error));
			CHECK_MESSAGE(error.find("'Scenes/Main.stscene' is being saved") != std::string::npos, error);
		}
		editor.FinishSaves();

		// A step kept past its project, whose manager lives on: another project is open, and the step changes nothing in it.
		AssetDocumentAction step(editor.Context, editor.Red, "Edit Red", document, document);
		const Ref<AssetManagerBase> old = editor.Context.GetAssetManager()->shared_from_this();
		editor.Run("project.close", { { "force", true } });
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(editor.Directory.parent_path() / "Other") }, { "name", "Other" } });
		error.clear();
		CHECK_FALSE(step.Execute(&error));
		CHECK_MESSAGE(error.find("closed") != std::string::npos, error);
		CHECK_FALSE(editor.Context.HasSavesInFlight());
	}

	TEST_CASE("Clip setups and animation controllers edited while their save is in flight start from what is being saved")
	{
		GatedJobSystem jobs;
		FeatureSaves editor;
		const std::vector<uint8_t> setupBefore = editor.ReadFile(c_SwingSetup);
		const std::vector<uint8_t> controllerBefore = editor.ReadFile(c_ArmController);
		const std::vector<uint8_t> graphBefore = editor.ReadFile(c_ArmGraph);
		const size_t nodes = editor.Run("animgraph.info", { { "controller", c_ArmGraph } })["nodeCount"].get<size_t>();
		const nlohmann::json states = editor.Run("animation.info", { { "asset", c_ArmController } })["controller"]["States"];
		REQUIRE(states.size() >= 2);
		{
			BackgroundGate gate;
			// Two events: the second's setup holds the first.
			editor.Run("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "start", 0.4 }, { "id", "Early" } });
			editor.Run("clip.addEvent", { { "clip", c_SwingSetup }, { "track", "Steps" }, { "start", 0.6 }, { "id", "Late" } });
			CHECK(editor.ReadFile(c_SwingSetup) == setupBefore);
			std::vector<std::string> events = ListEvents(editor, "Steps");
			CHECK(std::find(events.begin(), events.end(), "Early") != events.end());
			CHECK(std::find(events.begin(), events.end(), "Late") != events.end());
			// The second's undo keeps the first.
			editor.Run("edit.undo");
			events = ListEvents(editor, "Steps");
			CHECK(std::find(events.begin(), events.end(), "Early") != events.end());
			CHECK(std::find(events.begin(), events.end(), "Late") == events.end());
			CHECK(editor.Pending(c_SwingSetup).find("Early") != std::string::npos);
			CHECK(editor.Pending(c_SwingSetup).find("Late") == std::string::npos);

			// A version 1 controller: a state's speed, then another's; the second's undo keeps the first.
			nlohmann::json first = states;
			first[0]["Speed"] = 2.5;
			nlohmann::json second = first;
			second[1]["Speed"] = 1.5;
			editor.Run("animation.setController", { { "controller", c_ArmController }, { "states", first } });
			editor.Run("animation.setController", { { "controller", c_ArmController }, { "states", second } });
			editor.Run("edit.undo");
			const nlohmann::json undone = editor.Run("animation.info", { { "asset", c_ArmController } })["controller"]["States"];
			CHECK(undone[0]["Speed"].get<double>() == doctest::Approx(2.5));
			CHECK(undone[1]["Speed"] == states[1]["Speed"]);
			CHECK(editor.ReadFile(c_ArmController) == controllerBefore);
			CHECK_FALSE(editor.Pending(c_ArmController).empty());

			// A graph: two nodes added, the second's undo keeps the first.
			editor.Run("animgraph.addNode", { { "controller", c_ArmGraph }, { "type", "ReferencePose" }, { "name", "SaveTestA" }, { "position", { 0, 300 } } });
			editor.Run("animgraph.addNode", { { "controller", c_ArmGraph }, { "type", "ReferencePose" }, { "name", "SaveTestB" }, { "position", { 0, 400 } } });
			CHECK(editor.Run("animgraph.info", { { "controller", c_ArmGraph } })["nodeCount"] == nodes + 2);
			editor.Run("edit.undo");
			CHECK(editor.ReadFile(c_ArmGraph) == graphBefore);
			CHECK(editor.Pending(c_ArmGraph).find("SaveTestA") != std::string::npos);
			CHECK(editor.Pending(c_ArmGraph).find("SaveTestB") == std::string::npos);
		}
		editor.FinishSaves();
		const std::vector<uint8_t> setupBytes = editor.ReadFile(c_SwingSetup);
		const std::string setup(setupBytes.begin(), setupBytes.end());
		CHECK(setup.find("Early") != std::string::npos);
		CHECK(setup.find("Late") == std::string::npos);
		CHECK(editor.ReadFile(c_ArmController) != controllerBefore);
		CHECK(editor.Run("animation.info", { { "asset", c_ArmController } })["controller"]["States"][0]["Speed"].get<double>() == doctest::Approx(2.5));
		const std::vector<uint8_t> graph = editor.ReadFile(c_ArmGraph);
		CHECK(std::string(graph.begin(), graph.end()).find("SaveTestA") != std::string::npos);
		CHECK(editor.Run("animgraph.info", { { "controller", c_ArmGraph } })["nodeCount"] == nodes + 1);
	}

	TEST_CASE("world.setLayers answers once the world's document is written, world.info reads what is being saved, and a failed write takes the change back")
	{
		GatedJobSystem jobs;
		GridWorldProject project("AssetSaveWorld", 2);
		const std::string world = UUIDToJson(project.World).get<std::string>();
		const nlohmann::json farther = { { { "id", 1 }, { "name", "Ground" }, { "streamingDistance", 64.0 } } };
		const auto distance = [&]() { return project.Run("world.info", { { "world", world } })["layers"][0]["streamingDistance"].get<double>(); };
		const std::filesystem::path worldFile = project.Context.GetAssetManager()->GetAbsolutePath(project.World);
		const size_t history = project.Context.GetUndoStack().GetHistory().size();

		{
			BackgroundGate gate;
			EditorCommandResult set = project.Commands.Execute(project.Context, "world.setLayers", { { "world", world }, { "layers", farther } });
			REQUIRE(set.IsPending());
			project.Context.Update(Timestep(1.0f / 60.0f));
			CHECK_FALSE(PollCommandResult(set, project.Context));
			CHECK(project.Context.GetUndoStack().GetHistory().size() == history);
			CHECK(distance() == doctest::Approx(64.0));
			gate.Open();
			set = CompleteCommand(project.Context, std::move(set));
			REQUIRE_MESSAGE(set.Success, set.Error);
		}
		CHECK(project.Context.GetUndoStack().GetHistory().size() == history + 1);
		CHECK(project.ReadWorld()->GetData().Layers[0].StreamingDistance == doctest::Approx(64.0f));

		// Undo and redo save in the background; world.info answers with what they save.
		{
			BackgroundGate gate;
			project.Run("edit.undo");
			CHECK(distance() == doctest::Approx(48.0));
			CHECK(project.Context.GetDocumentSaver().FindPendingDocument(project.World) != nullptr);
		}
		CHECK(project.ReadWorld()->GetData().Layers[0].StreamingDistance == doctest::Approx(48.0f));

		// A write that fails: the layers are as before, the command fails and records nothing.
		const std::vector<uint8_t> stored = *FileSystem::ReadBytes(worldFile);
		const size_t position = project.Context.GetUndoStack().GetPosition();
		const std::string redo = project.Context.GetUndoStack().GetRedoName();
		REQUIRE_FALSE(redo.empty());
		std::optional<BrokenFolder> broken;
		EditorCommandResult failed;
		{
			BackgroundGate gate;
			failed = project.Commands.Execute(project.Context, "world.setLayers", { { "world", world }, { "layers", farther } });
			REQUIRE(failed.IsPending());
			broken.emplace(worldFile.parent_path());
		}
		WaitUntilWritten(project.Context.GetDocumentSaver(), c_AssetSaveTimeout);
		broken->Restore();
		failed = CompleteCommand(project.Context, std::move(failed));
		CHECK_FALSE(failed.Success);
		CHECK_MESSAGE(failed.Error.find("taken back") != std::string::npos, failed.Error);
		CHECK(distance() == doctest::Approx(48.0));
		CHECK(*FileSystem::ReadBytes(worldFile) == stored);
		CHECK(project.Context.GetUndoStack().GetPosition() == position);
		CHECK(project.Context.GetUndoStack().GetRedoName() == redo);
	}
}
