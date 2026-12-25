#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Editor/CommandJournal.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorNotifications.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/PrefabSync.h"
#include "Editor/SaveTestUtils.h"
#include "Editor/SceneRecovery.h"
#include "Editor/UndoStack.h"
#include "Editor/VFXPreview.h"
#include "EditorLayer.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/SceneHierarchyPanel.h"
#include "Panels/ViewportPanel.h"
#include "UI/EditorPanelRegistry.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Events/ApplicationEvent.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <glm/glm.hpp>

#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Prefab edit mode (prefab.edit, prefab.endEdit; EditorContext::BeginEditPrefab): a prefab edited alone while the scene waits
// behind it, parked with its history, selection and unsaved changes, and the breadcrumb, menus and keys that lead in and out.

using namespace Strata;

namespace
{

	// Adds a delta to a value.
	class CountAction final : public EditorAction
	{
	public:
		CountAction(int& value, int delta)
			: m_Value(value), m_Delta(delta)
		{
		}

		const std::string& GetName() const override { return m_Name; }
		bool Execute(std::string*) override { m_Value += m_Delta; return true; }
		bool Undo(std::string*) override { m_Value -= m_Delta; return true; }
	private:
		int& m_Value;
		int m_Delta;
		std::string m_Name = "Count";
	};

	// An editor on a new basic3d project, whose saved start scene is Scenes/Main.stscene.
	struct EditHarness
	{
		std::filesystem::path Directory;
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		explicit EditHarness(const std::string& name, bool create = true)
			: EditHarness(Tests::CreateTemporaryDirectory(name) / "Game", create)
		{
		}

		EditHarness(const std::filesystem::path& directory, bool create)
			: Directory(directory)
		{
			if (create)
				Run("project.create", { { "directory", FileSystem::ToUTF8(Directory) }, { "name", "Game" }, { "template", "basic3d" } });
			else
				Run("project.open", { { "path", FileSystem::ToUTF8(Directory) } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		// A command run to its end that must fail: its result.
		EditorCommandResult Fail(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			CHECK_FALSE(result.Success);
			return result;
		}

		void Frames(int count)
		{
			for (int frame = 0; frame < count; frame++)
				Context.Update(Timestep(1.0f / 60.0f));
		}

		std::string Create(const std::string& name, const nlohmann::json& parent = nullptr, float intensity = 1.0f)
		{
			nlohmann::json parameters = { { "name", name }, { "components", { { "PointLight", { { "Intensity", intensity } } } } } };
			if (!parent.is_null())
				parameters["parent"] = parent;
			return Run("entity.create", parameters)["id"].get<std::string>();
		}

		// The edited scene's entity of that name (the prefab's while it is edited).
		std::string Find(const std::string& name)
		{
			const Entity entity = Context.GetEditScene()->FindEntityByName(name);
			REQUIRE_MESSAGE(entity, "No entity named ", name);
			return entity.GetUUID().ToString();
		}

		double Intensity(const std::string& entity)
		{
			return Run("entity.get", { { "entity", entity } })["components"]["PointLight"]["Intensity"].get<double>();
		}

		void SetIntensity(const std::string& entity, float value)
		{
			Run("component.set", { { "entity", entity }, { "component", "PointLight" }, { "values", { { "Intensity", value } } } });
		}

		std::vector<std::string> History() { return Run("edit.history")["history"].get<std::vector<std::string>>(); }

		// The prefab's file as stored, once the saves in flight are written.
		nlohmann::json ReadPrefab(const std::string& path)
		{
			Context.GetDocumentSaver().FinishAll();
			const std::optional<std::string> text = FileSystem::ReadText(Directory / "Assets" / FileSystem::FromUTF8(path));
			REQUIRE(text);
			const std::optional<nlohmann::json> document = JsonUtils::Parse(*text);
			REQUIRE(document);
			return *document;
		}

		nlohmann::json ReadPrefabEntity(const std::string& path, const std::string& name)
		{
			const nlohmann::json document = ReadPrefab(path);
			for (const nlohmann::json& entity : document["Prefab"]["Entities"])
			{
				if (entity["Components"]["Name"]["Name"] == name)
					return entity;
			}
			FAIL("The prefab has no entity named ", name);
			return nullptr;
		}

		// The recovery entry of that path, if one is offered.
		std::optional<nlohmann::json> FindOffer(const std::string& path)
		{
			const nlohmann::json status = Run("scene.recoveryStatus");
			for (const nlohmann::json& entry : status["entries"])
			{
				if (entry["scenePath"] == path)
					return entry;
			}
			return std::nullopt;
		}
	};

	// The recovery journals an editor of the project holds now, as a crash would leave them: read while it runs (its clean
	// shutdown writes them again), put back after it is gone with another process start time (its process is gone).
	class CrashSnapshot
	{
	public:
		explicit CrashSnapshot(EditHarness& harness)
			: m_Directory(harness.Directory / ".strata" / SceneRecovery::c_DirectoryName)
		{
			const Ref<Scene>& scene = harness.Context.GetEditScene();
			harness.Context.GetRecovery().Flush(*scene, harness.Context.IsSceneModified());
			harness.Context.GetRecovery().Wait();
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(m_Directory))
			{
				if (FileSystem::ToUTF8(entry.path().extension()) != SceneRecovery::c_FileExtension)
					continue;
				const std::optional<std::string> text = FileSystem::ReadText(entry.path());
				REQUIRE(text);
				m_Journals.emplace_back(entry.path(), *text);
			}
		}

		// After the editor is gone: only the journals it held, each as its crashed process left it.
		void Restore() const
		{
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(m_Directory))
			{
				if (FileSystem::ToUTF8(entry.path().extension()) == SceneRecovery::c_FileExtension)
					REQUIRE(FileSystem::Remove(entry.path()));
			}
			for (const auto& [path, text] : m_Journals)
			{
				const size_t end = text.find('\n');
				std::optional<nlohmann::json> header = JsonUtils::Parse(std::string_view(text).substr(0, end));
				REQUIRE(header);
				(*header)["Owner"]["ProcessStartTime"] = (*header)["Owner"]["ProcessStartTime"].get<uint64_t>() + 1;
				REQUIRE(FileSystem::WriteText(path, JsonUtils::Dump(*header) + "\n" + text.substr(end + 1)));
			}
		}

		size_t GetCount() const { return m_Journals.size(); }
	private:
		std::filesystem::path m_Directory;
		std::vector<std::pair<std::filesystem::path, std::string>> m_Journals;
	};

	// Adds a delta to a value; merges with the next one of the same value (a drag).
	class MergingCountAction final : public EditorAction
	{
	public:
		MergingCountAction(int& value, int delta)
			: m_Value(value), m_Delta(delta)
		{
		}

		const std::string& GetName() const override { return m_Name; }
		bool Execute(std::string*) override { m_Value += m_Delta; return true; }
		bool Undo(std::string*) override { m_Value -= m_Delta; return true; }
		bool MergeWith(const EditorAction& next) override
		{
			const MergingCountAction* other = dynamic_cast<const MergingCountAction*>(&next);
			if (!other || &other->m_Value != &m_Value)
				return false;
			m_Delta += other->m_Delta;
			return true;
		}
	private:
		int& m_Value;
		int m_Delta;
		std::string m_Name = "Merging Count";
	};

	// Counts what an UndoStack tells its observers.
	struct CountingObserver final : UndoStackObserver
	{
		int Applied = 0;
		void OnApplied(const EditorAction&, bool, bool) override { Applied++; }
	};

	// A lamp with a bulb below it, saved as Prefabs/Lamp.stprefab and instantiated twice in the saved Main scene: the second
	// instance overrides the lamp's intensity. The scene keeps the lamp selected and one unsaved change ("Unsaved").
	struct LampScene
	{
		std::string Lamp, Prefab, Plain, Overriding, Unsaved;
		std::vector<std::string> History;

		explicit LampScene(EditHarness& harness)
		{
			Lamp = harness.Create("Lamp", nullptr, 2.0f);
			harness.Create("Bulb", Lamp, 3.0f);
			Prefab = harness.Run("prefab.create", { { "entities", { Lamp } }, { "path", "Prefabs/Lamp.stprefab" } })["asset"].get<std::string>();
			Plain = harness.Run("prefab.instantiate", { { "prefab", Prefab } })["id"].get<std::string>();
			Overriding = harness.Run("prefab.instantiate", { { "prefab", Prefab } })["id"].get<std::string>();
			harness.SetIntensity(Overriding, 4.0f);
			harness.Run("scene.save");
			Unsaved = harness.Run("entity.create", { { "name", "Unsaved" } })["id"].get<std::string>();
			harness.Run("selection.set", { { "entities", { Plain } } });
			History = harness.History();
			REQUIRE(harness.Run("scene.info")["modified"] == true);
		}
	};

}

TEST_SUITE("Editor.PrefabEdit")
{
	TEST_CASE("UndoStack hands its history over and takes it back whole, as a new generation, without telling observers")
	{
		UndoStack stack;
		int value = 0;
		REQUIRE(stack.Execute(CreateScope<CountAction>(value, 1)));
		REQUIRE(stack.Execute(CreateScope<CountAction>(value, 1)));
		stack.MarkSaved();
		REQUIRE(stack.Execute(CreateScope<CountAction>(value, 1)));
		REQUIRE(stack.Undo());
		CHECK(value == 2);
		const UndoStack::SavePoint before = stack.GetSavePoint();

		CountingObserver observer;
		stack.AddObserver(&observer);

		UndoStack::ParkedHistory parked;
		REQUIRE(stack.TakeHistory(parked));
		CHECK_FALSE(stack.CanUndo());
		CHECK_FALSE(stack.CanRedo());
		CHECK(stack.GetSavePoint().Generation != before.Generation);
		CHECK(observer.Applied == 0);
		int other = 0;
		REQUIRE(stack.Execute(CreateScope<CountAction>(other, 5)));
		CHECK(observer.Applied == 1);
		// A save of the other history (the prefab's) that ends once this one is back marks nothing of it saved.
		const UndoStack::SavePoint otherPoint = stack.GetSavePoint();

		REQUIRE(stack.RestoreHistory(std::move(parked)));
		CHECK(observer.Applied == 1);
		CHECK(stack.GetSavePoint().Generation != otherPoint.Generation);
		CHECK(stack.GetPosition() == 2);
		CHECK_FALSE(stack.IsModified());
		REQUIRE(stack.Execute(CreateScope<CountAction>(value, 1)));
		stack.MarkSaved(otherPoint);
		CHECK(stack.IsModified());
		REQUIRE(stack.Undo());
		CHECK_FALSE(stack.IsModified());
		stack.RemoveObserver(&observer);
		CHECK(stack.CanRedo());
		REQUIRE(stack.Redo());
		CHECK(value == 3);
		CHECK(stack.IsModified());
		REQUIRE(stack.Undo());
		REQUIRE(stack.Undo());
		REQUIRE(stack.Undo());
		CHECK(value == 0);
		CHECK_FALSE(stack.CanUndo());
		CHECK(other == 5);

		// The first step after a restore is a step of its own, never merged into the restored top step.
		int merged = 0;
		UndoStack mergeStack;
		REQUIRE(mergeStack.Execute(CreateScope<MergingCountAction>(merged, 1)));
		UndoStack::ParkedHistory mergeParked;
		REQUIRE(mergeStack.TakeHistory(mergeParked));
		REQUIRE(mergeStack.RestoreHistory(std::move(mergeParked)));
		REQUIRE(mergeStack.Execute(CreateScope<MergingCountAction>(merged, 1)));
		CHECK(mergeStack.GetPosition() == 2);
		CHECK(merged == 2);

		// Not while steps are grouped: the group would end in another history.
		REQUIRE(stack.BeginGroup("Group"));
		UndoStack::ParkedHistory grouped;
		CHECK_FALSE(stack.TakeHistory(grouped));
		CHECK(stack.CancelGroup());
	}

	TEST_CASE("prefab.edit opens the prefab alone; the scene waits with its history, selection and unsaved changes")
	{
		EditHarness harness("PrefabEditParks");
		const LampScene setup(harness);

		const nlohmann::json opened = harness.Run("prefab.edit", { { "prefab", "Prefabs/Lamp.stprefab" } });
		CHECK(opened["prefab"] == setup.Prefab);
		CHECK(opened["path"] == "Prefabs/Lamp.stprefab");
		CHECK(opened["name"] == "Lamp");
		CHECK(opened["entities"] == 2);
		CHECK(opened["modified"] == false);
		CHECK(opened["discardedChanges"] == false);
		CHECK(opened["outerScene"]["name"] == "Main");
		CHECK(opened["outerScene"]["modified"] == true);
		CHECK(harness.Context.IsEditingPrefab());
		CHECK(harness.Context.GetEditScene()->GetEntityCount() == 2);
		CHECK_FALSE(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));
		CHECK(harness.History().empty());
		CHECK(harness.Context.GetSelection().empty());
		const nlohmann::json status = harness.Run("editor.status");
		CHECK(status["prefabEdit"]["prefab"] == setup.Prefab);
		CHECK(status["prefabEdit"]["outerScene"]["modified"] == true);
		CHECK(status["scene"]["name"] == "Lamp");

		// The prefab's entities keep the IDs its instances name.
		const std::string lamp = harness.Find("Lamp");
		CHECK(lamp == harness.Context.GetParkedScene()->GetEntityByUUID(*UUIDFromJson(nlohmann::json(setup.Plain)))
			.GetComponent<PrefabInstanceComponent>().PrefabEntityID.ToString());

		// Edits are the prefab's, with an undo history of their own; scene.save writes the prefab, without links.
		harness.SetIntensity(lamp, 7.0f);
		CHECK(harness.History().size() == 1);
		CHECK(harness.Run("scene.info")["modified"] == true);
		harness.Run("scene.save");
		CHECK(harness.Run("scene.info")["modified"] == false);
		const nlohmann::json stored = harness.ReadPrefabEntity("Prefabs/Lamp.stprefab", "Lamp");
		CHECK(stored["Components"]["PointLight"]["Intensity"] == 7.0);
		CHECK(stored["ID"] == lamp);
		CHECK_FALSE(stored["Components"].contains("PrefabInstance"));
		CHECK(harness.ReadPrefab("Prefabs/Lamp.stprefab")["Strata"]["Format"] == "Prefab");

		// Back: the scene as it was left, whose instances took the change except where they override it, in one step on top.
		const nlohmann::json back = harness.Run("prefab.endEdit");
		CHECK(back["prefab"] == setup.Prefab);
		CHECK(back["name"] == "Main");
		CHECK(back["saved"] == false);
		CHECK(back["discardedChanges"] == false);
		CHECK_FALSE(harness.Context.IsEditingPrefab());
		CHECK(harness.Run("editor.status")["prefabEdit"].is_null());
		CHECK(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));
		CHECK(harness.Context.GetSelection() == std::vector<UUID> { *UUIDFromJson(nlohmann::json(setup.Plain)) });
		CHECK(harness.Intensity(setup.Plain) == 7.0);
		CHECK(harness.Intensity(setup.Overriding) == 4.0);
		std::vector<std::string> expected = setup.History;
		expected.push_back("Update Instances of Lamp");
		CHECK(harness.History() == expected);
		CHECK(harness.Run("scene.info")["modified"] == true);

		// The scene's own history goes on below it.
		harness.Run("edit.undo");
		CHECK(harness.Intensity(setup.Plain) == 2.0);
		harness.Run("edit.undo");
		CHECK_FALSE(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));
		CHECK(harness.Run("scene.info")["modified"] == false);

		// The loaded prefab took the written version: a new instance is made of it.
		const std::string fresh = harness.Run("prefab.instantiate", { { "prefab", setup.Prefab } })["id"].get<std::string>();
		CHECK(harness.Intensity(fresh) == 7.0);
	}

	TEST_CASE("Import settings changed while a prefab is edited make the scene's own step of them leave, never the steps before it")
	{
		EditHarness harness("PrefabEditImportSettings");
		REQUIRE(FileSystem::WriteBytes(harness.Directory / "Assets" / "Brick.png", Tests::CreateSolidPNG(8, 8, 200, 60, 30)));
		harness.Context.GetAssetManager()->Scan();
		const LampScene setup(harness);
		auto setMaxSize = [&](int size) { harness.Run("asset.setImportSettings", { { "asset", "Brick.png" }, { "settings", { { "MaxSize", size } } } }); };
		setMaxSize(512);
		CHECK(harness.History().size() == setup.History.size() + 1);

		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
		setMaxSize(256);
		CHECK(harness.History() == std::vector<std::string> { "Set Max Size of 'Brick.png'" });
		harness.Run("prefab.endEdit");

		const std::string error = harness.Fail("edit.undo").Error;
		CHECK_MESSAGE(error.find("'Brick.png' changed since: Max Size (MaxSize) is 256 and was 512. This step left the history: undo again for the one before it") != std::string::npos, error);
		CHECK(harness.Run("asset.info", { { "asset", "Brick.png" } })["importSettings"]["MaxSize"] == 256);
		CHECK(harness.History() == setup.History);
		harness.Run("edit.undo");
		CHECK_FALSE(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));
		CHECK(harness.Run("scene.info")["modified"] == false);
	}

	TEST_CASE("Prefab edit mode refuses models, play, Save As, the prefab inside itself and leaving with unsaved changes")
	{
		EditHarness harness("PrefabEditRefusals");
		const LampScene setup(harness);
		REQUIRE(FileSystem::CreateDirectories(harness.Directory / "Assets" / "Models"));
		REQUIRE(FileSystem::WriteBytes(harness.Directory / "Assets" / "Models" / "Arm.gltf", Tests::CreateSkinnedArmGltf()));
		harness.Context.GetAssetManager()->Scan();
		REQUIRE(harness.Context.GetAssetManager()->FindAssetByPath("Models/Arm.gltf").IsValid());

		CHECK(harness.Fail("prefab.edit", { { "prefab", "Models/Arm.gltf" } }).Error.find("imported model") != std::string::npos);
		CHECK(harness.Fail("prefab.edit", { { "prefab", "Scenes/Main.stscene" } }).Error.find("not a prefab") != std::string::npos);
		harness.Fail("prefab.edit");
		harness.Fail("prefab.edit", { { "prefab", setup.Prefab }, { "entity", setup.Plain } });
		harness.Fail("prefab.edit", { { "entity", setup.Unsaved } });
		CHECK(harness.Fail("prefab.endEdit").Error.find("No prefab") != std::string::npos);
		CHECK_FALSE(harness.Context.IsEditingPrefab());
		harness.Run("play.start");
		CHECK(harness.Fail("prefab.edit", { { "prefab", setup.Prefab } }).Error.find("play.stop") != std::string::npos);
		harness.Run("play.stop");
		CHECK_FALSE(harness.Context.IsEditingPrefab());

		// An instance's entity names its prefab; asking again for the same prefab changes nothing.
		harness.Run("prefab.edit", { { "entity", setup.Overriding } });
		REQUIRE(harness.Context.IsEditingPrefab());
		harness.SetIntensity(harness.Find("Lamp"), 5.0f);
		CHECK(harness.Run("prefab.edit", { { "prefab", setup.Prefab } })["modified"] == true);
		CHECK(harness.History().size() == 1);

		CHECK(harness.Fail("play.start").Error.find("prefab") != std::string::npos);
		CHECK(harness.Fail("play.simulate").Error.find("prefab") != std::string::npos);
		CHECK_FALSE(harness.Context.IsPlaying());
		CHECK(harness.Fail("scene.saveAs", { { "path", "Scenes/Copy.stscene" } }).Error.find("prefab") != std::string::npos);
		CHECK(harness.Fail("prefab.instantiate", { { "prefab", setup.Prefab } }).Error.find("itself") != std::string::npos);
		const std::string placed = harness.Fail("asset.place", { { "asset", setup.Prefab }, { "point", { 0, 0, 0 } } }).Error;
		CHECK_MESSAGE(placed.find("itself") != std::string::npos, placed);
		CHECK(harness.Context.GetEditScene()->GetEntityCount() == 2);

		// Leaving with unsaved changes needs save or force; scene.new names both documents and leaves nothing changed.
		CHECK(harness.Fail("prefab.endEdit").Error.find("unsaved changes") != std::string::npos);
		const std::string refused = harness.Fail("scene.new").Error;
		CHECK(refused.find("prefab 'Lamp'") != std::string::npos);
		CHECK(refused.find("scene 'Main'") != std::string::npos);
		CHECK(harness.Context.IsEditingPrefab());

		// save: the prefab is written, then the scene comes back.
		const nlohmann::json back = harness.Run("prefab.endEdit", { { "save", true } });
		CHECK(back["saved"] == true);
		CHECK(back["discardedChanges"] == false);
		CHECK_FALSE(harness.Context.IsEditingPrefab());
		CHECK(harness.ReadPrefabEntity("Prefabs/Lamp.stprefab", "Lamp")["Components"]["PointLight"]["Intensity"] == 5.0);
		CHECK(harness.Intensity(setup.Plain) == 5.0);
		CHECK(harness.Intensity(setup.Overriding) == 4.0);
	}

	TEST_CASE("Forced away, a prefab's changes are kept as recovery data, which reopens prefab edit mode")
	{
		EditHarness harness("PrefabEditForced");
		const LampScene setup(harness);
		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
		harness.SetIntensity(harness.Find("Lamp"), 6.0f);

		const nlohmann::json back = harness.Run("prefab.endEdit", { { "force", true } });
		CHECK(back["discardedChanges"] == true);
		CHECK(harness.ReadPrefabEntity("Prefabs/Lamp.stprefab", "Lamp")["Components"]["PointLight"]["Intensity"] == 2.0);
		CHECK(harness.Intensity(setup.Plain) == 2.0);
		CHECK(harness.History() == setup.History);

		const std::optional<nlohmann::json> offer = harness.FindOffer("Prefabs/Lamp.stprefab");
		REQUIRE(offer);
		CHECK((*offer)["applicable"] == true);
		// Applying it edits the prefab again: the scene with its unsaved changes is parked, not discarded.
		const nlohmann::json recovered = harness.Run("scene.recover", { { "scene", "Prefabs/Lamp.stprefab" }, { "action", "apply" } });
		CHECK(recovered["discardedChanges"] == false);
		REQUIRE(harness.Context.IsEditingPrefab());
		CHECK(harness.Intensity(harness.Find("Lamp")) == 6.0);
		CHECK(harness.Run("scene.info")["modified"] == true);
		CHECK(harness.Context.IsParkedSceneModified());
		harness.Run("edit.undo");
		CHECK(harness.Intensity(harness.Find("Lamp")) == 2.0);
	}

	TEST_CASE("Another prefab gives way only once its changes are saved or forced away; the scene stays parked")
	{
		EditHarness harness("PrefabEditSwitch");
		const LampScene setup(harness);
		const std::string crate = harness.Create("Crate");
		const std::string cratePrefab = harness.Run("prefab.create", { { "entities", { crate } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]
			.get<std::string>();
		const std::vector<std::string> history = harness.History();

		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
		harness.SetIntensity(harness.Find("Lamp"), 8.0f);
		CHECK(harness.Fail("prefab.edit", { { "prefab", cratePrefab } }).Error.find("unsaved changes") != std::string::npos);
		CHECK(harness.Context.GetEditedPrefab() == *UUIDFromJson(nlohmann::json(setup.Prefab)));

		const nlohmann::json opened = harness.Run("prefab.edit", { { "prefab", cratePrefab }, { "force", true } });
		CHECK(opened["discardedChanges"] == true);
		CHECK(opened["name"] == "Crate");
		CHECK(harness.History().empty());
		CHECK(harness.FindOffer("Prefabs/Lamp.stprefab"));

		harness.Run("prefab.endEdit");
		CHECK_FALSE(harness.Context.IsEditingPrefab());
		CHECK(harness.Context.GetEditScene()->GetName() == "Main");
		CHECK(harness.History() == history);
		CHECK(harness.Intensity(setup.Plain) == 2.0);
	}

	TEST_CASE("A scene command in prefab edit mode brings the parked scene back first; forced, both kinds of changes are recoverable")
	{
		EditHarness harness("PrefabEditSceneNew");
		const LampScene setup(harness);
		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });

		// Only the parked scene has unsaved changes: they are named.
		CHECK(harness.Fail("scene.open", { { "scene", "Scenes/Main.stscene" } }).Error.find("parked") != std::string::npos);
		harness.SetIntensity(harness.Find("Lamp"), 3.0f);
		const nlohmann::json created = harness.Run("scene.new", { { "force", true } });
		CHECK(created["discardedChanges"] == true);
		CHECK_FALSE(harness.Context.IsEditingPrefab());
		CHECK(harness.Context.GetEditScene()->GetEntityCount() == 0);
		CHECK(harness.History().empty());
		CHECK(harness.FindOffer("Prefabs/Lamp.stprefab"));
		CHECK(harness.FindOffer("Scenes/Main.stscene"));

		// The parked scene's changes come back into it.
		harness.Run("scene.recover", { { "scene", "Scenes/Main.stscene" }, { "action", "apply" } });
		CHECK_FALSE(harness.Context.IsEditingPrefab());
		CHECK(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));
	}

	TEST_CASE("What a crash in prefab edit mode left is offered as the prefab's, and applying it edits the prefab with it")
	{
		const std::filesystem::path project = Tests::CreateTemporaryDirectory("PrefabEditCrash") / "Game";
		std::filesystem::path journal;
		nlohmann::json header;
		std::string body;
		{
			EditHarness harness(project, true);
			const LampScene setup(harness);
			harness.Run("scene.save");
			harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
			harness.Run("entity.create", { { "name", "Crashed" }, { "parent", harness.Find("Lamp") } });
			harness.Context.GetRecovery().Flush(*harness.Context.GetEditScene(), harness.Context.IsSceneModified());
			harness.Context.GetRecovery().Wait();
			const std::filesystem::path directory = project / ".strata" / SceneRecovery::c_DirectoryName;
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory))
			{
				if (FileSystem::ToUTF8(entry.path().extension()) == SceneRecovery::c_FileExtension)
					journal = entry.path();
			}
			REQUIRE_FALSE(journal.empty());
			const std::optional<std::string> text = FileSystem::ReadText(journal);
			REQUIRE(text);
			const std::optional<nlohmann::json> parsed = JsonUtils::Parse(std::string_view(*text).substr(0, text->find('\n')));
			REQUIRE(parsed);
			header = *parsed;
			body = text->substr(text->find('\n') + 1);
			CHECK(header["ScenePath"] == "Prefabs/Lamp.stprefab");
		}

		// As a crash leaves it: its process is gone (another start time).
		header["Owner"]["ProcessStartTime"] = header["Owner"]["ProcessStartTime"].get<uint64_t>() + 1;
		REQUIRE(FileSystem::WriteText(journal, JsonUtils::Dump(header) + "\n" + body));
		EditHarness harness(project, false);
		const std::optional<nlohmann::json> offer = harness.FindOffer("Prefabs/Lamp.stprefab");
		REQUIRE(offer);
		CHECK((*offer)["applicable"] == true);
		harness.Run("scene.recover", { { "scene", (*offer)["id"] }, { "action", "apply" } });
		REQUIRE(harness.Context.IsEditingPrefab());
		CHECK(harness.Context.GetEditScene()->FindEntityByName("Crashed"));
		CHECK(harness.Context.GetParkedScene()->GetName() == "Main");
		harness.Run("prefab.endEdit", { { "save", true } });
		CHECK(harness.ReadPrefab("Prefabs/Lamp.stprefab")["Prefab"]["Entities"].size() == 3);
	}

	TEST_CASE("Prefab edit mode refuses what a prefab cannot store: instances, linked prefabs, scene settings, nothing at all")
	{
		EditHarness harness("PrefabEditNesting");
		const LampScene setup(harness);
		const std::string crate = harness.Create("Crate");
		const std::string cratePrefab = harness.Run("prefab.create", { { "entities", { crate } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]
			.get<std::string>();
		const nlohmann::json copied = harness.Run("entity.copy", { { "entities", { crate } } })["data"];
		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
		const std::string lamp = harness.Find("Lamp");

		// Prefabs do not nest yet: an instance of another prefab or a model, a pasted instance and a linked new prefab are refused.
		CHECK(harness.Fail("prefab.instantiate", { { "prefab", cratePrefab } }).Error.find("do not nest") != std::string::npos);
		CHECK(harness.Fail("asset.place", { { "asset", cratePrefab }, { "point", { 0, 0, 0 } } }).Error.find("do not nest") != std::string::npos);
		CHECK(harness.Fail("entity.paste", { { "data", copied } }).Error.find("do not nest") != std::string::npos);
		CHECK(harness.Fail("prefab.create", { { "entities", { lamp } }, { "path", "Prefabs/Pole.stprefab" } }).Error.find("do not nest")
			!= std::string::npos);
		CHECK_FALSE(FileSystem::Exists(harness.Directory / "Assets" / "Prefabs" / "Pole.stprefab"));
		// Without the link only a file is written.
		harness.Run("prefab.create", { { "entities", { lamp } }, { "path", "Prefabs/Pole.stprefab" }, { "link", false } });
		CHECK(FileSystem::Exists(harness.Directory / "Assets" / "Prefabs" / "Pole.stprefab"));
		// A prefab has no scene settings.
		CHECK(harness.Fail("scene.setSettings", { { "gravity", { 0, -5, 0 } } }).Error.find("scene settings") != std::string::npos);
		CHECK(harness.Context.GetEditScene()->GetEntityCount() == 2);
		CHECK(harness.Run("scene.info")["modified"] == false);

		// A link that got in anyway (a document written by hand, a script) is not saved away silently: the save names it.
		harness.SetIntensity(lamp, 6.0f);
		Entity bulb = harness.Context.GetEditScene()->FindEntityByName("Bulb");
		PrefabInstanceComponent& link = bulb.AddComponent<PrefabInstanceComponent>();
		link.Prefab = *UUIDFromJson(nlohmann::json(cratePrefab));
		link.PrefabEntityID = *UUIDFromJson(nlohmann::json(crate));
		const std::string nested = harness.Fail("scene.save").Error;
		CHECK_MESSAGE(nested.find("'Bulb'") != std::string::npos, nested);
		CHECK(nested.find("Unpack") != std::string::npos);
		CHECK(harness.ReadPrefabEntity("Prefabs/Lamp.stprefab", "Lamp")["Components"]["PointLight"]["Intensity"] == 2.0);
		bulb.RemoveComponent<PrefabInstanceComponent>();
		harness.Run("scene.save");
		CHECK(harness.ReadPrefabEntity("Prefabs/Lamp.stprefab", "Lamp")["Components"]["PointLight"]["Intensity"] == 6.0);

		// Nor is a prefab without entities, which no instance could be made of.
		harness.Run("entity.delete", { { "entities", { lamp } } });
		CHECK(harness.Context.GetEditScene()->GetEntityCount() == 0);
		CHECK(harness.Fail("scene.save").Error.find("no entities") != std::string::npos);
		CHECK(harness.ReadPrefab("Prefabs/Lamp.stprefab")["Prefab"]["Entities"].size() == 2);
		harness.Run("edit.undo");
		harness.Run("prefab.endEdit");
		CHECK(harness.Intensity(setup.Plain) == 6.0);
	}

	TEST_CASE("The scene parked behind a prefab is still open: its file is not deleted, its uses count, and export waits for it")
	{
		EditHarness harness("PrefabEditParkedOpen");
		const LampScene setup(harness);
		// An unsaved instance of the crate in Main: only the parked scene uses the crate.
		const std::string crate = harness.Create("Crate");
		const std::string cratePrefab = harness.Run("prefab.create", { { "entities", { crate } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]
			.get<std::string>();
		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });

		const std::string scene = harness.Fail("asset.delete", { { "asset", "Scenes/Main.stscene" }, { "force", true } }).Error;
		CHECK_MESSAGE(scene.find("behind the prefab") != std::string::npos, scene);
		CHECK(harness.Fail("asset.deleteFolder", { { "path", "Scenes" }, { "force", true } }).Error.find("behind the prefab") != std::string::npos);
		CHECK(harness.Fail("asset.delete", { { "asset", setup.Prefab }, { "force", true } }).Error.find("prefab edit mode") != std::string::npos);
		CHECK(FileSystem::Exists(harness.Directory / "Assets" / "Scenes" / "Main.stscene"));
		// The crate is used by the parked scene's unsaved entities.
		const nlohmann::json references = harness.Run("asset.findReferences", { { "asset", cratePrefab } });
		CAPTURE(references.dump());
		bool parkedUse = false;
		for (const nlohmann::json& referencer : references["referencedBy"])
			parkedUse |= referencer.value("path", "") == "Scenes/Main.stscene" && !referencer["entities"].empty();
		CHECK(parkedUse);
		harness.Fail("asset.delete", { { "asset", cratePrefab } });
		CHECK(FileSystem::Exists(harness.Directory / "Assets" / "Prefabs" / "Crate.stprefab"));

		const std::filesystem::path output = harness.Directory.parent_path() / "Build";
		CHECK(harness.Fail("project.export", { { "directory", FileSystem::ToUTF8(output) }, { "includeRuntime", false } }).Error.find("parked")
			!= std::string::npos);
	}

	TEST_CASE("Back gives the parked scene its views, cursor, inspected asset, hidden entities and resident assets back")
	{
		EditHarness harness("PrefabEditViews");
		const LampScene setup(harness);
		const AssetHandle prefab = *UUIDFromJson(nlohmann::json(setup.Prefab));
		const uint32_t pins = harness.Context.GetAssetManager()->GetPinCount(prefab);
		const AssetHandle material = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/Red.stmat" } })["asset"]);
		harness.Context.SetInspectedAsset(material);
		harness.Run("viewport.setCursor", { { "position", { 1, 2, 3 } } });
		harness.Context.GetViewport().GetCamera().SetTarget(glm::vec3(4.0f, 5.0f, 6.0f));
		harness.Frames(2);

		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
		harness.Frames(2);
		// What the scene uses and was resident stays so while it waits.
		CHECK(harness.Context.GetAssetManager()->GetPinCount(prefab) == pins + 1);
		harness.Context.GetViewport().GetCamera().SetTarget(glm::vec3(-7.0f));
		harness.Run("viewport.setCursor", { { "position", { 9, 9, 9 } } });
		harness.Run("prefab.endEdit");
		harness.Frames(2);
		CHECK(harness.Context.GetAssetManager()->GetPinCount(prefab) == pins);
		CHECK(harness.Run("viewport.getCursor")["position"] == nlohmann::json { 1.0, 2.0, 3.0 });
		CHECK(harness.Context.GetViewport().GetCamera().GetTarget() == glm::vec3(4.0f, 5.0f, 6.0f));
		CHECK(harness.Context.GetInspectedAsset() == material);

		// An untitled scene keeps its hidden entities under no handle: they are parked with it.
		harness.Run("scene.new", { { "force", true } });
		harness.Run("prefab.instantiate", { { "prefab", setup.Prefab } });
		const std::string hidden = harness.Run("entity.create", { { "name", "Hidden" } })["id"].get<std::string>();
		harness.Run("viewport.hide", { { "entities", { hidden } } });
		harness.Frames(2);
		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
		harness.Frames(2);
		CHECK(harness.Run("viewport.getHidden")["hidden"].empty());
		harness.Run("prefab.endEdit");
		harness.Frames(2);
		CHECK(harness.Run("viewport.getHidden")["hidden"] == nlohmann::json { hidden });
	}

	TEST_CASE("A crash in prefab edit mode offers the parked scene's unsaved changes too, also those made after Back")
	{
		for (const bool afterBack : { false, true })
		{
			CAPTURE(afterBack);
			const std::filesystem::path project = Tests::CreateTemporaryDirectory(afterBack ? "PrefabEditCrashBack" : "PrefabEditCrashParked") / "Game";
			std::optional<CrashSnapshot> snapshot;
			{
				EditHarness harness(project, true);
				const LampScene setup(harness); // Main has an unsaved entity, "Unsaved"
				harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
				harness.Run("entity.create", { { "name", "InPrefab" }, { "parent", harness.Find("Lamp") } });
				if (afterBack)
				{
					harness.Run("prefab.endEdit", { { "save", true } });
					harness.Run("entity.create", { { "name", "AfterBack" } });
				}
				snapshot.emplace(harness);
				CHECK(snapshot->GetCount() >= 1);
			}
			snapshot->Restore();

			EditHarness harness(project, false);
			CHECK(harness.FindOffer("Prefabs/Lamp.stprefab").has_value() == !afterBack);
			const std::optional<nlohmann::json> offer = harness.FindOffer("Scenes/Main.stscene");
			REQUIRE(offer);
			CHECK((*offer)["applicable"] == true);
			// After Back the reopened scene's instances took the prefab's saved change (an unsaved step): force replaces it.
			harness.Run("scene.recover", { { "scene", (*offer)["id"] }, { "action", "apply" }, { "force", true } });
			CHECK_FALSE(harness.Context.IsEditingPrefab());
			CHECK(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));
			CHECK(static_cast<bool>(harness.Context.GetEditScene()->FindEntityByName("AfterBack")) == afterBack);
		}
	}

	TEST_CASE("A prefab that cannot be read leaves the scene as it was; one being read keeps the scene read-only until it is open or cancelled")
	{
		Tests::GatedJobSystem jobs;
		EditHarness harness("PrefabEditLoad");
		const LampScene setup(harness);
		const std::string crate = harness.Create("Crate");
		const std::string cratePrefab = harness.Run("prefab.create", { { "entities", { crate } }, { "path", "Prefabs/Crate.stprefab" } })["asset"]
			.get<std::string>();
		const std::vector<std::string> history = harness.History();

		// Garbage bytes: the load fails, nothing was parked.
		const std::filesystem::path crateFile = harness.Directory / "Assets" / "Prefabs" / "Crate.stprefab";
		const std::optional<std::string> crateText = FileSystem::ReadText(crateFile);
		REQUIRE(crateText);
		REQUIRE(FileSystem::WriteText(crateFile, crateText->substr(0, crateText->size() / 2)));
		CHECK_FALSE(harness.Fail("prefab.edit", { { "prefab", cratePrefab } }).Error.empty());
		CHECK_FALSE(harness.Context.IsEditingPrefab());
		CHECK_FALSE(harness.Context.IsSceneLoading());
		CHECK(harness.History() == history);
		CHECK(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));
		REQUIRE(FileSystem::WriteText(crateFile, *crateText));

		// While the prefab is read the scene is read-only and is not saved; another scene being opened cancels it.
		harness.Context.GetDocumentSaver().FinishAll();
		{
			Tests::IOGate gate;
			EditorCommandResult edit = harness.Commands.Execute(harness.Context, "prefab.edit", { { "prefab", setup.Prefab } });
			REQUIRE(edit.IsPending());
			CHECK(harness.Context.IsSceneLoading());
			CHECK(harness.Fail("entity.create", { { "name", "Late" } }).Error.find("being opened") != std::string::npos);
			CHECK(harness.Fail("scene.save").Error.find("being opened") != std::string::npos);
			EditorCommandResult open = harness.Commands.Execute(harness.Context, "scene.open", { { "scene", "Scenes/Main.stscene" }, { "force", true } });
			gate.Open();
			edit = Tests::CompleteCommand(harness.Context, std::move(edit));
			CHECK_FALSE(edit.Success);
			CHECK(edit.ErrorKind == EditorCommandError::Cancelled);
			open = Tests::CompleteCommand(harness.Context, std::move(open));
			CHECK_MESSAGE(open.Success, open.Error);
		}
		CHECK_FALSE(harness.Context.IsEditingPrefab());
		CHECK_FALSE(harness.Context.GetEditScene()->FindEntityByName("Unsaved"));

		// Tools wait for a prefab's load as for a scene's.
		REQUIRE(harness.Context.BeginEditPrefab(*UUIDFromJson(nlohmann::json(setup.Prefab))));
		REQUIRE(harness.Context.WaitForSceneLoad());
		CHECK(harness.Context.IsEditingPrefab());
		CHECK(harness.Context.GetEditScene()->GetName() == "Lamp");
	}

	TEST_CASE("The particle preview previews the edited document: the prefab's own in the mode, the scene's again after Back")
	{
		EditHarness harness("PrefabEditVFXPreview");
		const LampScene setup(harness);
		const VFXPreview* scenePreview = harness.Context.FindVFXPreview();
		REQUIRE(scenePreview);
		CHECK(&scenePreview->GetScene() == harness.Context.GetEditScene().get());

		harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
		REQUIRE(harness.Context.IsEditingPrefab());
		const VFXPreview* prefabPreview = harness.Context.FindVFXPreview();
		REQUIRE(prefabPreview);
		CHECK(prefabPreview != scenePreview);
		CHECK(&prefabPreview->GetScene() == harness.Context.GetEditScene().get());
		harness.Frames(2);

		// Back puts the scene's own preview back with the scene.
		harness.Run("prefab.endEdit", { { "force", true } });
		REQUIRE_FALSE(harness.Context.IsEditingPrefab());
		CHECK(harness.Context.FindVFXPreview() == scenePreview);
		CHECK(&harness.Context.FindVFXPreview()->GetScene() == harness.Context.GetEditScene().get());
		harness.Frames(2);
	}

	TEST_CASE("A world parked behind a prefab hears none of the prefab's edits, and follows its own again after Back")
	{
		EditHarness harness("PrefabEditWorld");
		const std::string lamp = harness.Create("Lamp");
		const std::string prefab = harness.Run("prefab.create", { { "entities", { lamp } }, { "path", "Prefabs/Lamp.stprefab" } })["asset"]
			.get<std::string>();
		harness.Run("scene.save");
		harness.Run("world.create", { { "path", "Worlds/Island" } });
		harness.Run("world.edit", { { "editLayer", "Props" } });
		harness.Frames(5);
		REQUIRE_FALSE(harness.Run("world.status")["world"].is_null());
		REQUIRE(harness.Run("world.status")["cells"]["dirty"] == 0);
		const bool persistentDirty = harness.Run("world.status")["persistentDirty"].get<bool>();

		harness.Run("prefab.edit", { { "prefab", prefab } });
		CHECK(harness.Run("world.status")["world"].is_null());
		harness.SetIntensity(harness.Find("Lamp"), 5.0f);
		harness.Run("entity.create", { { "name", "Extra" }, { "components", { { "Transform", { { "Translation", { 10.0, 0.0, 10.0 } } } } } } });
		harness.Run("prefab.endEdit", { { "force", true } });
		harness.Frames(5);
		nlohmann::json status = harness.Run("world.status");
		REQUIRE_FALSE(status["world"].is_null());
		CHECK(status["cells"]["dirty"] == 0);
		CHECK(status["persistentDirty"] == persistentDirty);

		// Its own edits reach its cells again.
		harness.Run("entity.create", { { "name", "Rock" }, { "components", { { "Transform", { { "Translation", { 10.0, 0.0, 10.0 } } } } } } });
		harness.Frames(2);
		status = harness.Run("world.status");
		CHECK(status["cells"]["dirty"] == 1);
	}

	TEST_CASE("Forced scene replacements report the changes of the scene parked behind the prefab as discarded")
	{
		for (const std::string_view command : { "project.close", "project.open" })
		{
			CAPTURE(command);
			EditHarness harness(command == "project.close" ? "PrefabEditDiscardClose" : "PrefabEditDiscardOpen");
			const LampScene setup(harness);
			harness.Run("prefab.edit", { { "prefab", setup.Prefab } });
			CHECK(harness.Run("scene.info")["modified"] == false);
			nlohmann::json parameters = nlohmann::json::object();
			if (command == "project.open")
				parameters["path"] = FileSystem::ToUTF8(harness.Directory);
			CHECK(harness.Fail(command, parameters).Error.find("parked") != std::string::npos);
			parameters["force"] = true;
			CHECK(harness.Run(command, parameters)["discardedChanges"] == true);
			CHECK_FALSE(harness.Context.IsEditingPrefab());
		}
	}
}

namespace
{

	// The editor's UI on a new basic3d project with the lamp scene.
	struct EditEditor : Tests::HarnessEditor
	{
		EditEditor(const std::string& name)
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory(name) / "Game") }, { "name", "Game" },
				{ "template", "basic3d" } });
			Lamp = *UUIDFromJson(Run("entity.create", { { "name", "Lamp" }, { "components", { { "PointLight", { { "Intensity", 2.0 } } } } } })["id"]);
			Prefab = *UUIDFromJson(Run("prefab.create", { { "entities", { UUIDToJson(Lamp) } }, { "path", "Prefabs/Lamp.stprefab" } })["asset"]);
			Run("scene.save");
			Frames(3);
		}

		bool WaitForMode(bool editing)
		{
			return FramesUntil([this, editing]() { return Context().IsEditingPrefab() == editing && !Context().IsSceneLoading(); });
		}

		UUID Lamp;
		AssetHandle Prefab;
	};

}

TEST_SUITE("Editor.UI.Hierarchy.PrefabEdit")
{
	TEST_CASE("The Inspector's Edit opens the prefab; the breadcrumb names both, saves, and Back asks about unsaved changes")
	{
		EditEditor editor("PrefabEditUIBack");
		editor.Run("selection.set", { { "entities", { UUIDToJson(editor.Lamp) } } });
		editor.Frames(3);
		REQUIRE(editor.Click("Inspector.Prefab.Edit"));
		REQUIRE(editor.WaitForMode(true));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Hierarchy.Prefab.Name").has_value());
		CHECK(UI::ItemProbe::Find("Hierarchy.Prefab.Name")->Text == "Lamp");
		REQUIRE(UI::ItemProbe::Find("Hierarchy.Prefab.Scene").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Hierarchy.Prefab.Save")->Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("Toolbar.Play")->Enabled);

		const std::string lamp = editor.Context().GetEditScene()->FindEntityByName("Lamp").GetUUID().ToString();
		editor.Run("component.set", { { "entity", lamp }, { "component", "PointLight" }, { "values", { { "Intensity", 9.0 } } } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Hierarchy.Prefab.Name")->Text == "Lamp*");
		CHECK(UI::ItemProbe::Find("Hierarchy.Prefab.Save")->Enabled);

		// Back with unsaved changes asks; Cancel stays, Don't Save goes back and leaves the file as it was.
		REQUIRE(editor.Click("Hierarchy.Prefab.Back"));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("UnsavedChanges.Cancel").has_value());
		REQUIRE(editor.Click("UnsavedChanges.Cancel"));
		editor.Frames(2);
		CHECK(editor.Context().IsEditingPrefab());
		REQUIRE(editor.Click("Hierarchy.Prefab.Back"));
		editor.Frames(2);
		REQUIRE(editor.Click("UnsavedChanges.DontSave"));
		REQUIRE(editor.WaitForMode(false));
		CHECK(editor.Context().GetEditScene()->GetEntityByUUID(editor.Lamp).GetComponent<PointLightComponent>().Intensity == 2.0f);
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Hierarchy.Prefab.Name").has_value());

		// Again, with Save in the breadcrumb: the scene's instance takes the change once it is back.
		editor.Run("selection.set", { { "entities", { UUIDToJson(editor.Lamp) } } });
		editor.Frames(2);
		const std::vector<std::string> before = editor.Run("edit.history")["history"].get<std::vector<std::string>>();
		REQUIRE(editor.Click("Inspector.Prefab.Edit"));
		REQUIRE(editor.WaitForMode(true));
		const std::string again = editor.Context().GetEditScene()->FindEntityByName("Lamp").GetUUID().ToString();
		editor.Run("component.set", { { "entity", again }, { "component", "PointLight" }, { "values", { { "Intensity", 5.0 } } } });
		editor.Frames(2);
		REQUIRE(editor.Click("Hierarchy.Prefab.Save"));
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneModified() && !editor.Context().HasSavesInFlight(); }));
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Hierarchy.Prefab.Name")->Text == "Lamp");
		REQUIRE(editor.Click("Hierarchy.Prefab.Scene"));
		REQUIRE(editor.WaitForMode(false));
		CHECK(editor.Context().GetEditScene()->GetEntityByUUID(editor.Lamp).GetComponent<PointLightComponent>().Intensity == 5.0f);
		// The change reached the scene once: one step on top of its history, and nothing more once the sync has settled.
		const uint64_t propagations = editor.Context().GetPrefabSync().GetPropagationCount();
		editor.Frames(static_cast<int>(PrefabSync::c_SettleFrames) + 2);
		CHECK(editor.Context().GetPrefabSync().GetPropagationCount() == propagations);
		const std::vector<std::string> after = editor.Run("edit.history")["history"].get<std::vector<std::string>>();
		REQUIRE(after.size() == before.size() + 1);
		CHECK(after.back() == "Update Instances of Lamp");
	}

	TEST_CASE("The mode shows outside the Hierarchy: the Scene view's chip, the status bar, the title and the Inspector")
	{
		EditEditor editor("PrefabEditUIShows");
		editor.Host->Window = true;
		editor.Run("entity.create", { { "name", "Unsaved" } });
		editor.Run("prefab.edit", { { "prefab", UUIDToJson(editor.Prefab) } });
		editor.Frames(3);
		const std::optional<UI::ItemProbe::Item> chip = UI::ItemProbe::Find("Viewport.PrefabEdit");
		REQUIRE(chip);
		CHECK(chip->Text == "Prefab: Lamp");
		REQUIRE(UI::ItemProbe::Find("Status.PlayState"));
		CHECK(UI::ItemProbe::Find("Status.PlayState")->Text.find("Editing prefab") != std::string::npos);
		CHECK(editor.Host->WindowTitle.find("Main > Lamp (prefab) *") != std::string::npos);
		// Nothing selected: the prefab is named a prefab, without scene settings.
		REQUIRE(UI::ItemProbe::Find("Inspector.SceneSettings.Prefab"));
		// The root: what of it reaches the instances.
		editor.Run("selection.set", { { "entities", { editor.Context().GetEditScene()->FindEntityByName("Lamp").GetUUID().ToString() } } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Inspector.PrefabRootNote"));
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.SceneSettings.Prefab"));

		// The chip goes back; the prefab has no changes to ask about.
		REQUIRE(editor.Click("Viewport.PrefabEdit"));
		REQUIRE(editor.WaitForMode(false));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.PrefabEdit"));
		CHECK(editor.Host->WindowTitle.find("(prefab)") == std::string::npos);
		CHECK(editor.Host->WindowTitle.find("Main *") != std::string::npos);
	}

	TEST_CASE("The breadcrumb's buttons never cover the names: they go under a name too long to leave room")
	{
		EditEditor editor("PrefabEditUICrumb");
		const UUID entity = *UUIDFromJson(editor.Run("entity.create", { { "name", "A Lamp Post With A Name Much Too Long For The Panel" } })["id"]);
		const AssetHandle prefab = *UUIDFromJson(editor.Run("prefab.create", { { "entities", { UUIDToJson(entity) } },
			{ "path", "Prefabs/Long.stprefab" } })["asset"]);
		for (const AssetHandle edited : { editor.Prefab, prefab })
		{
			editor.Run("prefab.edit", { { "prefab", UUIDToJson(edited) }, { "force", true } });
			editor.Frames(3);
			const std::optional<UI::ItemProbe::Item> name = UI::ItemProbe::Find("Hierarchy.Prefab.Name");
			REQUIRE(name);
			ImGuiWindow* window = editor.FindPanelWindow(EditorPanels::c_Hierarchy);
			REQUIRE(window);
			for (const char* button : { "Hierarchy.Prefab.Save", "Hierarchy.Prefab.Back" })
			{
				CAPTURE(button);
				const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(button);
				REQUIRE(item);
				const bool apart = item->Min.x >= name->Max.x || item->Min.y >= name->Max.y;
				CHECK(apart);
				CHECK(item->Max.x <= window->Pos.x + window->Size.x);
			}
		}
	}

	TEST_CASE("Closing the window in prefab edit mode asks about the scene parked behind the prefab")
	{
		EditEditor editor("PrefabEditUIClose");
		editor.Run("entity.create", { { "name", "Unsaved" } });
		editor.Run("prefab.edit", { { "prefab", UUIDToJson(editor.Prefab) } });
		editor.Frames(2);
		REQUIRE_FALSE(editor.Context().IsSceneModified());
		WindowCloseEvent close;
		editor.Layer->OnEvent(close);
		CHECK(close.Handled);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UnsavedChanges.Cancel").has_value(); }));
		CHECK(editor.Host->Running);
		editor.Frames(2);
		REQUIRE(editor.Click("UnsavedChanges.Cancel"));
		editor.Frames(2);
		CHECK(editor.Host->Running);
		CHECK(editor.Context().GetEditScene()->FindEntityByName("Unsaved"));
	}

	TEST_CASE("Replacing the scene in prefab edit mode asks about the prefab, then about the scene; Save in the first goes on to the second")
	{
		for (const bool save : { true, false })
		{
			CAPTURE(save);
			EditEditor editor(save ? "PrefabEditUIChainSave" : "PrefabEditUIChainDiscard");
			editor.Run("entity.create", { { "name", "Unsaved" } });
			editor.Run("prefab.edit", { { "prefab", UUIDToJson(editor.Prefab) } });
			const std::string lamp = editor.Context().GetEditScene()->FindEntityByName("Lamp").GetUUID().ToString();
			editor.Run("component.set", { { "entity", lamp }, { "component", "PointLight" }, { "values", { { "Intensity", 8.0 } } } });
			editor.Frames(2);
			bool replaced = false;
			editor.Layer->RequestDiscardChanges([&replaced]() { replaced = true; });

			// First the prefab.
			REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UnsavedChanges.Save").has_value(); }));
			editor.Frames(2);
			CHECK(editor.Context().IsEditingPrefab());
			REQUIRE(editor.Click(save ? "UnsavedChanges.Save" : "UnsavedChanges.DontSave"));
			// Then the scene, back from the prefab.
			REQUIRE(editor.FramesUntil([&editor]()
			{
				return !editor.Context().IsEditingPrefab() && UI::ItemProbe::Find("UnsavedChanges.Cancel").has_value();
			}));
			editor.Frames(2);
			CHECK_FALSE(replaced);
			CHECK(editor.Context().GetEditScene()->FindEntityByName("Unsaved"));
			const float expected = save ? 8.0f : 2.0f;
			CHECK(editor.Context().GetEditScene()->GetEntityByUUID(editor.Lamp).GetComponent<PointLightComponent>().Intensity == expected);
			if (save)
			{
				REQUIRE(editor.Click("UnsavedChanges.Cancel"));
				editor.Frames(2);
				CHECK_FALSE(replaced);
				CHECK(editor.Context().IsSceneModified());
			}
			else
			{
				const uint64_t version = editor.Context().GetUndoStack().GetVersion();
				REQUIRE(editor.Click("UnsavedChanges.DontSave"));
				editor.Frames(2);
				CHECK(editor.Context().GetUndoStack().GetVersion() == version);
				CHECK_FALSE(UI::ItemProbe::Find("UnsavedChanges.Changed"));
				REQUIRE(editor.FramesUntil([&replaced]() { return replaced; }));
				// The prefab's discarded changes are kept as recovery data.
				bool offered = false;
				const nlohmann::json status = editor.Run("scene.recoveryStatus");
				for (const nlohmann::json& entry : status["entries"])
					offered |= entry["scenePath"] == "Prefabs/Lamp.stprefab";
				CHECK(offered);
			}
		}
	}

	TEST_CASE("A question about the prefab closes unanswered when an agent goes back meanwhile, and its answer reaches no other document")
	{
		EditEditor editor("PrefabEditUIStaleQuestion");
		editor.Run("entity.create", { { "name", "Unsaved" } });
		editor.Run("prefab.edit", { { "prefab", UUIDToJson(editor.Prefab) } });
		const std::string lamp = editor.Context().GetEditScene()->FindEntityByName("Lamp").GetUUID().ToString();
		editor.Run("component.set", { { "entity", lamp }, { "component", "PointLight" }, { "values", { { "Intensity", 8.0 } } } });
		editor.Frames(2);
		bool replaced = false;
		editor.Layer->RequestDiscardChanges([&replaced]() { replaced = true; });
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("UnsavedChanges.Save").has_value(); }));

		// An agent saves the prefab and goes back while the person reads the question about the prefab.
		editor.Run("prefab.endEdit", { { "save", true } });
		REQUIRE_FALSE(editor.Context().IsEditingPrefab());
		REQUIRE(editor.Context().IsSceneModified());
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("UnsavedChanges.Save").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("UnsavedChanges.DontSave").has_value());
		bool told = false;
		for (const EditorNotification& notification : editor.Context().GetNotifications().GetActive())
			told |= notification.Group == "editor.unsavedChangesQuestion";
		CHECK(told);
		// Nothing happened to the scene now edited: its changes stay, and what was asked for did not run.
		editor.Frames(5);
		CHECK_FALSE(replaced);
		CHECK(editor.Context().IsSceneModified());
		CHECK(editor.Context().GetEditScene()->FindEntityByName("Unsaved"));
	}

	TEST_CASE("Tab over the Scene view enters and leaves the selection's prefab in the Blender preset, and never moves the focus; Strata's leaves Tab alone")
	{
		EditEditor editor("PrefabEditUITab");
		const UUID plain = *UUIDFromJson(editor.Run("entity.create", { { "name", "Bench" } })["id"]);
		editor.Run("selection.set", { { "entities", { UUIDToJson(editor.Lamp) } } });
		editor.Layer->GetPanels().Focus(EditorPanels::c_Viewport);
		editor.Frames(2);
		ImGuiWindow* view = editor.FindPanelWindow(EditorPanels::c_Viewport);
		REQUIRE(view);
		editor.Harness.MoveMouse(ImVec2(view->Pos.x + view->Size.x * 0.5f, view->Pos.y + view->Size.y * 0.5f));
		editor.Frames(2);
		auto pressTab = [&editor]()
		{
			editor.Harness.SetKey(ImGuiKey_Tab, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Tab, false);
			editor.Frames(2);
		};
		// Strata's keys: the press starts no prefab.edit (the command would be journaled at once).
		auto editsStarted = [&editor]()
		{
			size_t count = 0;
			for (const CommandJournalEntry& entry : editor.Context().GetJournal().GetEntries())
				count += entry.Command == "prefab.edit" ? 1 : 0;
			return count;
		};
		pressTab();
		CHECK(editsStarted() == 0);
		CHECK_FALSE(editor.Context().IsSceneLoading());

		editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		// A plain entity selected: nothing to edit, said so; the key moved no focus (no text field took it) and the next Tab works.
		editor.Run("selection.set", { { "entities", { UUIDToJson(plain) } } });
		editor.Frames(2);
		pressTab();
		CHECK(editsStarted() == 0);
		CHECK(ImGui::GetActiveID() == 0);
		CHECK_FALSE(ImGui::GetIO().WantTextInput);
		bool told = false;
		for (const EditorNotification& notification : editor.Context().GetNotifications().GetActive())
			told |= notification.Title == "No prefab to edit";
		CHECK(told);
		editor.Run("selection.set", { { "entities", { UUIDToJson(editor.Lamp) } } });
		editor.Frames(2);
		pressTab();
		REQUIRE(editor.WaitForMode(true));
		CHECK(editor.Context().GetEditedPrefab() == editor.Prefab);
		editor.Frames(2);
		pressTab();
		REQUIRE(editor.WaitForMode(false));
		CHECK(editor.Context().GetSelection() == std::vector<UUID> { editor.Lamp });
	}

	TEST_CASE("A prefab's tile opens it in prefab edit mode on a double click")
	{
		EditEditor editor("PrefabEditUITile");
		editor.Layer->GetPanels().Focus(EditorPanels::c_ContentBrowser);
		ContentBrowserPanel* browser = editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		REQUIRE(browser);
		browser->SetCurrentDirectory("Prefabs");
		editor.Frames(3);
		const std::optional<ContentBrowserPanel::ItemRect> rect = browser->FindItemRect(editor.Prefab);
		REQUIRE(rect.has_value());
		editor.Harness.MoveMouse(ImVec2((rect->Min.x + rect->Max.x) * 0.5f, (rect->Min.y + rect->Max.y) * 0.5f));
		editor.Frames(1);
		for (int click = 0; click < 2; click++)
		{
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(1);
		}
		REQUIRE(editor.WaitForMode(true));
		CHECK(editor.Context().GetEditedPrefab() == editor.Prefab);
	}

	TEST_CASE("A prefab's tile dragged into the Scene view twice in quick succession is placed twice: a press after a drag is no double click")
	{
		EditEditor editor("PrefabEditUITileDrags");
		ContentBrowserPanel* browser = editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		ViewportPanel* viewport = editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
		REQUIRE(browser);
		REQUIRE(viewport);
		editor.Layer->GetPanels().Focus(EditorPanels::c_ContentBrowser);
		browser->SetCurrentDirectory("Prefabs");
		editor.Frames(3);
		const std::optional<ContentBrowserPanel::ItemRect> rect = browser->FindItemRect(editor.Prefab);
		REQUIRE(rect.has_value());
		const ImVec2 tile((rect->Min.x + rect->Max.x) * 0.5f, (rect->Min.y + rect->Max.y) * 0.5f);
		const ViewportImageArea& image = viewport->GetImageArea();
		REQUIRE(image.Size.x > 0.0f);
		const ImVec2 drop(std::floor(image.Min.x + image.Size.x * 0.4f), std::floor(image.Min.y + image.Size.y * 0.6f));
		const size_t entities = editor.Context().GetEditScene()->GetEntityCount();
		// The second press lands on the tile a few frames after the first drag's release, well within ImGui's double-click time
		// (0.3 s at the harness's 1/60 s frames), where ImGui counts it as the second click of a double click.
		constexpr int c_DragSteps = 4;
		for (int drag = 0; drag < 2; drag++)
		{
			editor.Harness.MoveMouse(tile);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			editor.Frames(1);
			for (int step = 1; step <= c_DragSteps; step++)
			{
				const float t = static_cast<float>(step) / static_cast<float>(c_DragSteps);
				editor.Harness.MoveMouse(ImVec2(tile.x + (drop.x - tile.x) * t, tile.y + (drop.y - tile.y) * t));
				editor.Frames(1);
			}
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(2);
		}
		REQUIRE(editor.FramesUntil([&editor, entities]() { return editor.Context().GetEditScene()->GetEntityCount() == entities + 2; }));
		CHECK_FALSE(editor.Context().IsEditingPrefab());
		CHECK_FALSE(editor.Context().IsSceneLoading());
	}

	TEST_CASE("The ways in: the tile's menu, the Asset tab and the Hierarchy's row menu; in the mode Add to Scene and Create Prefab are off")
	{
		EditEditor editor("PrefabEditUIWays");
		ContentBrowserPanel* browser = editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		REQUIRE(browser);
		auto openTileMenu = [&editor, browser]()
		{
			editor.Layer->GetPanels().Focus(EditorPanels::c_ContentBrowser);
			browser->SetCurrentDirectory("Prefabs");
			editor.Frames(3);
			const std::optional<ContentBrowserPanel::ItemRect> rect = browser->FindItemRect(editor.Prefab);
			REQUIRE(rect.has_value());
			editor.Harness.MoveMouse(ImVec2((rect->Min.x + rect->Max.x) * 0.5f, (rect->Min.y + rect->Max.y) * 0.5f));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			editor.Frames(2);
			REQUIRE(UI::ItemProbe::Find("ContentBrowser.Menu.EditPrefab"));
		};

		// The tile's menu.
		openTileMenu();
		CHECK(UI::ItemProbe::Find("ContentBrowser.Menu.AddToScene")->Enabled);
		REQUIRE(editor.Click("ContentBrowser.Menu.EditPrefab"));
		REQUIRE(editor.WaitForMode(true));
		openTileMenu();
		CHECK_FALSE(UI::ItemProbe::Find("ContentBrowser.Menu.EditPrefab")->Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("ContentBrowser.Menu.AddToScene")->Enabled);
		ImGui::ClosePopupsExceptModals();
		// The Hierarchy's Create Prefab: off, the entities would become an instance inside the prefab.
		const UUID root = editor.Context().GetEditScene()->FindEntityByName("Lamp").GetUUID();
		editor.Context().Select(root);
		editor.Frames(3);
		SceneHierarchyPanel* hierarchy = editor.Layer->GetPanels().Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		auto openRowMenu = [&editor, hierarchy](UUID id)
		{
			const std::optional<SceneHierarchyPanel::RowRect> row = hierarchy->FindRowRect(id);
			REQUIRE(row.has_value());
			editor.Harness.MoveMouse(ImVec2((row->Min.x + row->Max.x) * 0.5f, (row->Min.y + row->Max.y) * 0.5f));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			editor.Frames(2);
		};
		openRowMenu(root);
		REQUIRE(UI::ItemProbe::Find("Hierarchy.Prefab.Create"));
		CHECK_FALSE(UI::ItemProbe::Find("Hierarchy.Prefab.Create")->Enabled);
		ImGui::ClosePopupsExceptModals();
		editor.Frames(1);

		// The Asset tab: Edit Prefab is off for the prefab edited, and so is Add to Scene.
		editor.Context().SetInspectedAsset(editor.Prefab);
		editor.Frames(3);
		REQUIRE(UI::ItemProbe::Find("AssetInspector.EditPrefab"));
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.EditPrefab")->Enabled);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.AddToScene")->Enabled);
		editor.Run("prefab.endEdit");
		editor.Frames(3);
		REQUIRE(editor.Click("AssetInspector.EditPrefab"));
		REQUIRE(editor.WaitForMode(true));
		editor.Run("prefab.endEdit");
		editor.Frames(2);

		// The Hierarchy's row menu on an instance.
		openRowMenu(editor.Lamp);
		REQUIRE(UI::ItemProbe::Find("Hierarchy.Prefab.Edit"));
		REQUIRE(editor.Click("Hierarchy.Prefab.Edit"));
		REQUIRE(editor.WaitForMode(true));
		CHECK(editor.Context().GetEditedPrefab() == editor.Prefab);
	}
}
