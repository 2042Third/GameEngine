#include <doctest/doctest.h>

#include "Editor/BakedProbeFiles.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorWorld.h"
#include "Editor/HarnessEditor.h"
#include "Editor/SceneRecovery.h"
#include "Editor/WorldProjectUtils.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/ImageWriter.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Which files of reflection probes' bakes stay in the project and which go to the trash (BakedProbeFiles). The bakes here are
// lighting.bakeProbes' last step without its pictures, which need a GPU (GPU.Editor.Lighting runs the command itself).

using namespace Strata;

namespace
{

	// Bakes of probes in an editor's project.
	struct Baking
	{
		EditorContext& Context;
		const EditorCommandRegistry& Commands;

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorAssetManager& Assets() { return *Context.GetAssetManager(); }

		std::string CreateProbe(const nlohmann::json& translation = { 0, 0, 0 })
		{
			return Run("entity.create", { { "name", "Probe" }, { "components", { { "Transform", { { "Translation", translation } } },
				{ "ReflectionProbe", { { "Extents", { 2, 2, 2 } } } } } } })["id"].get<std::string>();
		}

		// What the probe shows, with the light by place that was baked with it.
		std::string GetCapture(const std::string& probe)
		{
			const nlohmann::json values = Run("component.get", { { "entity", probe }, { "component", "ReflectionProbe" } })["values"];
			const std::string capture = values["Capture"].get<std::string>();
			if (const auto light = s_Lights.find(capture); light != s_Lights.end())
				CHECK(values["RoomLight"] == light->second);
			return capture;
		}

		// A new HDR file in the project, under the name a bake would give it.
		AssetHandle ImportFile(const std::string& stem)
		{
			return ImportFileAs(Context.GetBakedProbeFiles().MakeName(c_Directory, stem) + ".hdr");
		}

		AssetHandle ImportFileAs(const std::string& name)
		{
			const std::string directory = c_Directory;
			const std::optional<std::vector<uint8_t>> image = ImageWriter::EncodeHDR(2, 1, { 0.2f, 0.3f, 0.6f, 0.2f, 0.3f, 0.6f });
			REQUIRE(image);
			const std::filesystem::path staging = Tests::CreateTemporaryDirectory("BakedProbeStaging") / name;
			REQUIRE(FileSystem::WriteBytes(staging, *image));
			std::string error;
			const AssetHandle file = Assets().ImportExternalFile(staging, directory, &error);
			REQUIRE_MESSAGE(file.IsValid(), error);
			REQUIRE(Assets().GetMetadata(file)->Path == directory + "/" + name); // The name it asked for: free
			return file;
		}

		// A bake of a probe: a capture and a light by place, what they replaced followed, and one step that names them. The
		// capture, by which these tests know both files.
		std::string Bake(const std::string& probe)
		{
			BakedProbeFiles& baked = Context.GetBakedProbeFiles();
			const AssetHandle capture = ImportFile(probe);
			const AssetHandle light = ImportFile(probe + " light");
			const nlohmann::json before = Run("component.get", { { "entity", probe }, { "component", "ReflectionProbe" } })["values"];
			Show(probe, capture.ToString(), light.ToString());
			for (const AssetHandle file : { capture, light, *UUIDFromJson(before["Capture"]), *UUIDFromJson(before["RoomLight"]) })
				baked.Track(file);
			s_Lights[capture.ToString()] = light.ToString();
			return capture.ToString();
		}

		// One step that has the probe show these files.
		void Show(const std::string& probe, const std::string& capture, const std::string& light)
		{
			Run("component.set", { { "entity", probe }, { "component", "ReflectionProbe" }, { "values", { { "Capture", capture }, { "RoomLight", light } } } });
		}

		void Save()
		{
			Run("scene.save");
			FinishSweep();
		}

		// Editor frames until what nothing uses any more went to the trash, and what is used again came back.
		void FinishSweep()
		{
			REQUIRE(Tests::WaitUntil([this]()
			{
				Context.Update(Timestep(1.0f / 60.0f));
				return !Context.GetBakedProbeFiles().IsSweepDue();
			}, std::chrono::minutes(1)));
		}

		bool HasFile(const std::string& asset)
		{
			const std::optional<AssetMetadata> metadata = Assets().GetMetadata(*UUIDFromJson(nlohmann::json(asset)));
			if (metadata)
				CHECK(FileSystem::Exists(Assets().GetAssetDirectory() / FileSystem::FromUTF8(metadata->Path)));
			return metadata.has_value();
		}

		// Whether the capture and its light are in the project, with their files (all of it or nothing).
		bool IsThere(const std::string& capture)
		{
			const bool there = HasFile(capture);
			CHECK(HasFile(s_Lights.at(capture)) == there);
			return there;
		}

		// The bakes whose files are in the project.
		size_t CountBakes()
		{
			size_t captures = 0;
			size_t lights = 0;
			std::error_code error;
			for (std::filesystem::directory_iterator it(Assets().GetAssetDirectory() / "Lighting/Hall", error), end; !error && it != end; it.increment(error))
			{
				if (it->path().extension() == ".hdr")
					(FileSystem::ToUTF8(it->path().stem()).find(" light") == std::string::npos ? captures : lights)++;
			}
			CHECK(lights == captures);
			return captures;
		}

		// A scene's file as another program leaves it: one probe that shows these files (none for empty names). The editor is told,
		// as its file watcher would, and looks up what the file names only later.
		void RewriteScene(const std::string& path, const std::string& capture)
		{
			Scene rewritten("Rewritten");
			ReflectionProbeComponent& probe = rewritten.CreateEntity("Probe").AddComponent<ReflectionProbeComponent>();
			if (!capture.empty())
			{
				probe.Capture = *UUIDFromJson(nlohmann::json(capture));
				probe.RoomLight = *UUIDFromJson(nlohmann::json(s_Lights.at(capture)));
			}
			const AssetHandle scene = Assets().FindAssetByPath(path);
			REQUIRE(FileSystem::WriteText(Assets().GetAbsolutePath(scene), JsonUtils::Dump(SceneSerializer::Serialize(rewritten))));
			std::string error;
			REQUIRE_MESSAGE(Assets().ReimportAssetInBackground(scene, &error), error);
			REQUIRE(Assets().HasPendingReferenceSearches());
		}
	private:
		static constexpr const char* c_Directory = "Lighting/Hall";
		// The light baked with each capture. Editors of one test share projects, and handles are unique.
		static inline std::map<std::string, std::string> s_Lights;
	};

	struct BakeEditor
	{
		EditorContext EditedContext { EditorContextSpecification { false } };
		EditorCommandRegistry EditorCommands;
	};

	struct BakeHarness : BakeEditor, Baking
	{
		std::filesystem::path Project;
		std::string Probe;

		// A new project with a probe in its scene, saved as Scenes/Hall.stscene unless `save` is false; or the project there.
		explicit BakeHarness(const std::filesystem::path& project, bool create = true, bool save = true)
			: Baking { EditedContext, EditorCommands }, Project(project)
		{
			if (!create)
			{
				Run("project.open", { { "path", FileSystem::ToUTF8(Project) } });
				return;
			}
			Run("project.create", { { "directory", FileSystem::ToUTF8(Project) }, { "name", "Game" } });
			Probe = CreateProbe();
			if (save)
				Run("scene.saveAs", { { "path", "Scenes/Hall.stscene" } });
		}

		using Baking::Bake;
		using Baking::GetCapture;
		std::string Bake() { return Bake(Probe); }
		std::string GetCapture() { return GetCapture(Probe); }

		// Another scene in the project, which names no file of a bake; Hall is the edited one again.
		void AddOtherScene()
		{
			Run("scene.new", { { "name", "Other" } });
			Run("scene.saveAs", { { "path", "Scenes/Other.stscene" } });
			Run("scene.open", { { "scene", "Scenes/Hall.stscene" } });
		}
	};

}

TEST_SUITE("Editor.BakedProbeFiles")
{
	TEST_CASE("A bake's files are known by their path, whichever of the probe's they are, and nothing a person named is")
	{
		for (const char* path : { "Lighting/Level/0F3A9C5D7E1B2468.hdr", "Lighting/Level/0F3A9C5D7E1B2468 light.hdr", "Lighting/Level/0F3A9C5D7E1B2468 light (2).hdr" })
			CHECK_MESSAGE(BakedProbeFiles::IsBakedPath(path), path);
		for (const char* path : { "", "Lighting/Level/Sky.hdr", "Textures/0F3A9C5D7E1B2468.hdr", "Lighting/Level/0F3A9C5D7E1B2468.png", "Lighting/Level/0F3A9C5D7E1B24689.hdr",
			"Lighting/Level/0F3A9C5D7E1B246.hdr", "Lighting/.hdr" })
			CHECK_MESSAGE(!BakedProbeFiles::IsBakedPath(path), path);
	}

	TEST_CASE("The Inspector calls a bake's files Baked, says which file it is, and tells files apart in its list")
	{
		Tests::HarnessEditor editor({}, Tests::WithFeatureProject("BakedLabel"));
		editor.Frames(2);
		editor.Run("scene.new", { { "force", true } });
		Baking baking { editor.Context(), editor.Layer->GetCommands() };
		const std::string probe = baking.CreateProbe();
		const std::string capture = baking.Bake(probe);
		const std::string path = baking.Assets().GetMetadata(*UUIDFromJson(nlohmann::json(capture)))->Path;
		CHECK(BakedProbeFiles::IsBakedPath(path));
		editor.Context().Select(*UUIDFromJson(nlohmann::json(probe)));
		editor.Frames(3);
		const auto textOf = [](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			return item ? item->Text : std::string("<not drawn>");
		};
		CHECK(textOf("Inspector.ReflectionProbe.Capture") == "Baked");
		CHECK(textOf("Inspector.ReflectionProbe.RoomLight") == "Baked");
		const UI::ItemProbe::Item field = *UI::ItemProbe::Find("Inspector.ReflectionProbe.Capture");
		editor.Harness.MoveMouse(ImVec2((field.Min.x + field.Max.x) * 0.5f, (field.Min.y + field.Max.y) * 0.5f));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Inspector.ReflectionProbe.Capture.Tooltip").has_value(); }));
		CHECK(textOf("Inspector.ReflectionProbe.Capture.Tooltip") == "The last bake wrote it: " + path);

		// The list is where one is chosen among files: each with its own path.
		REQUIRE(editor.Click("Inspector.ReflectionProbe.Capture"));
		editor.Frames(2);
		editor.Harness.TypeText(probe);
		editor.Frames(2);
		CHECK(textOf("Inspector.ReflectionProbe.Capture.PickerRow.1").starts_with("Lighting/"));
		CHECK(textOf("Inspector.ReflectionProbe.Capture.PickerRow.2").starts_with("Lighting/"));
		CHECK(textOf("Inspector.ReflectionProbe.Capture.PickerRow.1") != textOf("Inspector.ReflectionProbe.Capture.PickerRow.2"));
	}

	TEST_CASE("Baked again and left without saving, the saved scene finds the light it names")
	{
		const std::filesystem::path project = Tests::CreateTemporaryDirectory("BakedProbesLeft") / "Game";
		std::string probe;
		std::string first;
		std::string second;
		{
			BakeHarness harness(project);
			probe = harness.Probe;
			first = harness.Bake();
			harness.Save();
			second = harness.Bake();
			CHECK(first != second);
			CHECK(harness.GetCapture() == second);
			CHECK(harness.IsThere(first));
			// An export or another editor reads the scene from the disk now, too.
			harness.Run("project.close", { { "force", true } });
		}

		BakeHarness harness(project, false);
		harness.Run("scene.open", { { "scene", "Scenes/Hall.stscene" } });
		CHECK(harness.GetCapture(probe) == first);
		CHECK(harness.IsThere(first));
		// What was discarded can still be recovered, with its light.
		harness.Run("scene.recover", { { "scene", "Scenes/Hall.stscene" }, { "action", "apply" } });
		CHECK(harness.GetCapture(probe) == second);
		CHECK(harness.IsThere(second));
		harness.Run("edit.undo");
		CHECK(harness.GetCapture(probe) == first);
		CHECK(harness.IsThere(first));
	}

	TEST_CASE("A crash after a bake leaves the saved scene's light and the recovered one's")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("BakedProbesCrash");
		BakeHarness harness(directory / "Game");
		const std::string first = harness.Bake();
		harness.Save();
		const std::string second = harness.Bake();
		harness.Context.GetRecovery().Flush(*harness.Context.GetEditScene(), harness.Context.IsSceneModified());
		harness.Context.GetRecovery().Wait();

		// The project as a crash leaves it now, its journal of an editor that is gone (another start time of the process).
		const std::filesystem::path crashed = directory / "Crashed";
		std::error_code error;
		std::filesystem::copy(harness.Project, crashed, std::filesystem::copy_options::recursive, error);
		REQUIRE_FALSE(error);
		size_t journals = 0;
		for (std::filesystem::directory_iterator it(crashed / ".strata" / SceneRecovery::c_DirectoryName, error), end; !error && it != end; it.increment(error))
		{
			if (FileSystem::ToUTF8(it->path().extension()) != SceneRecovery::c_FileExtension)
				continue;
			const std::optional<std::string> text = FileSystem::ReadText(it->path());
			REQUIRE(text);
			const size_t line = text->find('\n');
			std::optional<nlohmann::json> header = JsonUtils::Parse(std::string_view(*text).substr(0, line));
			REQUIRE(header);
			(*header)["Owner"]["ProcessStartTime"] = (*header)["Owner"]["ProcessStartTime"].get<uint64_t>() + 1;
			REQUIRE(FileSystem::WriteText(it->path(), JsonUtils::Dump(*header) + text->substr(line)));
			journals++;
		}
		REQUIRE(journals == 1);

		BakeHarness after(crashed, false);
		after.Run("scene.open", { { "scene", "Scenes/Hall.stscene" } });
		CHECK(after.GetCapture(harness.Probe) == first);
		CHECK(after.IsThere(first));
		after.Run("scene.recover", { { "scene", "Scenes/Hall.stscene" }, { "action", "apply" } });
		CHECK(after.GetCapture(harness.Probe) == second);
		CHECK(after.IsThere(second));
	}

	TEST_CASE("A save trashes what earlier bakes made and nothing names, and a step that names it again brings it back")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesSaves") / "Game");
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const std::string first = harness.Bake();
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		harness.Save();
		CHECK(harness.IsThere(first));

		// Undo and redo between saves move no file.
		const std::string second = harness.Bake();
		harness.Run("edit.undo");
		CHECK(harness.GetCapture() == first);
		CHECK(harness.IsThere(second));
		harness.Run("edit.redo");
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));

		harness.Save();
		CHECK_FALSE(harness.IsThere(first));
		CHECK(harness.IsThere(second));

		// Before the save: the saved scene still names the second one, so both are there.
		harness.Run("edit.undo");
		CHECK(harness.GetCapture() == first);
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));
		// Saved like this, only the first is used; the redo brings the second back.
		harness.Save();
		CHECK(harness.IsThere(first));
		CHECK_FALSE(harness.IsThere(second));
		harness.Run("edit.redo");
		CHECK(harness.GetCapture() == second);
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));

		// A new bake never takes the name of a trashed file, whose place stays free for it.
		harness.Save();
		CHECK_FALSE(harness.IsThere(first));
		const std::string third = harness.Bake();
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK(harness.GetCapture() == first);
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(third));
	}

	TEST_CASE("Several bakes before one save leave the last one's file, and undo reaches each of them")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesSeveral") / "Game");
		std::vector<std::string> captures;
		for (int bake = 0; bake < 4; bake++)
			captures.push_back(harness.Bake());
		CHECK(harness.CountBakes() == 4);
		harness.Save();
		CHECK(harness.CountBakes() == 1);
		CHECK(harness.IsThere(captures[3]));
		for (size_t bake = 3; bake > 0; bake--)
		{
			harness.Run("edit.undo");
			CHECK(harness.GetCapture() == captures[bake - 1]);
			CHECK(harness.IsThere(captures[bake - 1]));
		}
		harness.Save();
		CHECK(harness.CountBakes() == 1);
		CHECK(harness.IsThere(captures[0]));

		// A probe deleted takes its file with the save, and brings it back.
		harness.Run("entity.delete", { { "entities", { harness.Probe } } });
		CHECK(harness.IsThere(captures[0]));
		harness.Save();
		CHECK(harness.CountBakes() == 0);
		harness.Run("edit.undo");
		CHECK(harness.GetCapture() == captures[0]);
		CHECK(harness.IsThere(captures[0]));
	}

	TEST_CASE("Saved under another name after a bake, both scenes keep their light")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesSaveAs") / "Game");
		const std::string first = harness.Bake();
		harness.Save();
		const std::string second = harness.Bake();
		harness.Run("scene.saveAs", { { "path", "Scenes/Night.stscene" } });
		harness.FinishSweep();
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));
		const std::string third = harness.Bake();
		harness.Save();
		CHECK(harness.IsThere(first));
		CHECK_FALSE(harness.IsThere(second));
		CHECK(harness.IsThere(third));
		harness.Run("scene.open", { { "scene", "Scenes/Hall.stscene" } });
		CHECK(harness.GetCapture() == first);
		CHECK(harness.IsThere(first));
	}

	TEST_CASE("A scene never saved keeps what its probes name, also as recovery data, and takes the rest with it")
	{
		const std::filesystem::path project = Tests::CreateTemporaryDirectory("BakedProbesUntitled") / "Game";
		std::string probe;
		std::string first;
		std::string second;
		{
			BakeHarness harness(project, true, false);
			probe = harness.Probe;
			first = harness.Bake();
			second = harness.Bake();
			CHECK(harness.IsThere(first));
			CHECK(harness.IsThere(second));
			harness.Run("scene.new", { { "name", "Another" }, { "force", true } });
			// The first bake's file could only come back with the history, which is gone.
			CHECK_FALSE(harness.IsThere(first));
			CHECK(harness.IsThere(second));
			harness.Context.GetRecovery().Wait();
		}
		BakeHarness harness(project, false);
		const nlohmann::json entries = harness.Run("scene.recoveryStatus")["entries"];
		REQUIRE(entries.size() == 1);
		harness.Run("scene.recover", { { "scene", entries[0]["id"] }, { "action", "apply" } });
		CHECK(harness.GetCapture(probe) == second);
		CHECK(harness.IsThere(second));
		// Saved for the first time after a bake
		const std::string third = harness.Bake(probe);
		harness.Run("scene.saveAs", { { "path", "Scenes/Hall.stscene" } });
		harness.FinishSweep();
		CHECK_FALSE(harness.IsThere(second));
		CHECK(harness.IsThere(third));
	}

	TEST_CASE("A bake undone and left leaves no file of it behind")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesUndone") / "Game");
		const std::string first = harness.Bake();
		harness.Save();
		const std::string second = harness.Bake();
		harness.Run("edit.undo");
		REQUIRE_FALSE(harness.Context.IsSceneModified());
		harness.Run("scene.new");
		CHECK(harness.IsThere(first));
		CHECK_FALSE(harness.IsThere(second));
	}

	TEST_CASE("Editing a prefab alone keeps the parked scene's bakes, and a prefab's own go as a scene's do")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesPrefab") / "Game");
		const std::string lamp = harness.CreateProbe();
		harness.Run("prefab.create", { { "entities", { lamp } }, { "path", "Prefabs/Lamp.stprefab" } });
		const std::string first = harness.Bake();
		harness.Save();
		const std::string second = harness.Bake();

		harness.Run("prefab.edit", { { "prefab", "Prefabs/Lamp.stprefab" } });
		const std::string inside = harness.Run("entity.find", { { "name", "Probe" } })["entities"][0].get<std::string>();
		const std::string own = harness.Bake(inside);
		harness.Save();
		const std::string later = harness.Bake(inside);
		harness.Save();
		// The saved scene names the first, its unsaved changes the second.
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));
		CHECK_FALSE(harness.IsThere(own));
		CHECK(harness.IsThere(later));
		const std::string left = harness.Bake(inside);
		harness.Run("edit.undo");
		harness.Run("prefab.endEdit");
		CHECK_FALSE(harness.IsThere(left));
		CHECK(harness.IsThere(later));

		// The scene's history goes on over the files it names.
		CHECK(harness.GetCapture() == second);
		harness.Save();
		CHECK_FALSE(harness.IsThere(first));
		CHECK(harness.IsThere(second));
		CHECK(harness.IsThere(later));
		while (harness.GetCapture() != first)
			harness.Run("edit.undo");
		CHECK(harness.IsThere(first));
	}

	TEST_CASE("Saves that overlap keep the light of the scene the last one writes")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesOverlap") / "Game");
		const std::string first = harness.Bake();
		harness.Save();
		const std::string second = harness.Bake();
		// The first save writes the second bake, the next one, which waits for it, the first; what is edited is the second again.
		EditorCommandResult earlier = harness.Commands.Execute(harness.Context, "scene.save", nlohmann::json::object());
		REQUIRE(earlier.IsPending());
		REQUIRE(harness.Commands.Execute(harness.Context, "edit.undo", nlohmann::json::object()).Success);
		EditorCommandResult later = harness.Commands.Execute(harness.Context, "scene.save", nlohmann::json::object());
		REQUIRE(later.IsPending());
		REQUIRE(harness.Commands.Execute(harness.Context, "edit.redo", nlohmann::json::object()).Success);
		CHECK(Tests::CompleteCommand(harness.Context, std::move(earlier)).Success);
		CHECK(Tests::CompleteCommand(harness.Context, std::move(later)).Success);
		harness.FinishSweep();
		CHECK(harness.GetCapture() == second);
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));
		harness.Run("scene.open", { { "scene", "Scenes/Hall.stscene" }, { "force", true } });
		CHECK(harness.GetCapture() == first);
		CHECK(harness.IsThere(first));
	}

	TEST_CASE("A scene another program just wrote is searched before a file it may name goes")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesSearched") / "Game");
		harness.AddOtherScene();
		const std::string first = harness.Bake();
		harness.Save();
		const std::string second = harness.Bake();
		harness.RewriteScene("Scenes/Other.stscene", first);
		harness.Run("scene.save");
		harness.Context.Update(Timestep(1.0f / 60.0f));
		CHECK(harness.IsThere(first));
		harness.FinishSweep();
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));

		// Written again without it: the next save's sweep waits too, and then takes it.
		harness.Bake();
		harness.RewriteScene("Scenes/Other.stscene", {});
		harness.Save();
		CHECK_FALSE(harness.IsThere(first));
		CHECK_FALSE(harness.IsThere(second));
		CHECK(harness.CountBakes() == 1);
	}

	TEST_CASE("A scene left while another file is searched takes its unused files with it once that is known")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesLeftSearching") / "Game");
		harness.AddOtherScene();
		const std::string first = harness.Bake();
		harness.Save();
		const std::string second = harness.Bake();
		harness.Run("edit.undo");
		harness.RewriteScene("Scenes/Other.stscene", {});
		harness.Run("scene.new");
		harness.FinishSweep();
		CHECK(harness.IsThere(first));
		CHECK_FALSE(harness.IsThere(second));
	}

	TEST_CASE("The project closed while a file is searched that names a trashed bake again keeps it")
	{
		const std::filesystem::path project = Tests::CreateTemporaryDirectory("BakedProbesClosed") / "Game";
		std::string first;
		{
			BakeHarness harness(project);
			harness.AddOtherScene();
			first = harness.Bake();
			harness.Save();
			harness.Bake();
			harness.Save();
			CHECK_FALSE(harness.IsThere(first));
			harness.RewriteScene("Scenes/Other.stscene", first);
			harness.Run("project.close");
		}
		BakeHarness harness(project, false);
		CHECK(harness.IsThere(first));
	}

	TEST_CASE("Undoing an apply to a prefab brings back the light its file names again")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesApplied") / "Game");
		const std::string first = harness.Bake();
		harness.Run("prefab.create", { { "entities", { harness.Probe } }, { "path", "Prefabs/Room.stprefab" } });
		harness.Save();
		const std::string second = harness.Bake();
		harness.Save();
		CHECK(harness.IsThere(first)); // The prefab's
		harness.Run("prefab.apply", { { "entity", harness.Probe } });
		harness.Save();
		CHECK_FALSE(harness.IsThere(first));

		// The instance keeps the second, as its own again; only the prefab's file names the first.
		harness.Run("edit.undo");
		harness.FinishSweep();
		CHECK(harness.GetCapture() == second);
		CHECK(harness.IsThere(first));
		harness.Save();
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));
		const std::string instance = harness.Run("prefab.instantiate", { { "prefab", "Prefabs/Room.stprefab" } })["id"].get<std::string>();
		CHECK(harness.GetCapture(instance) == first);
	}

	TEST_CASE("Undoing the delete of a scene brings back the light it names")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesDeleted") / "Game");
		const std::string first = harness.Bake();
		harness.Save();
		harness.Run("scene.saveAs", { { "path", "Scenes/Night.stscene" } });
		const std::string second = harness.Bake();
		harness.Run("asset.delete", { { "asset", "Scenes/Hall.stscene" }, { "force", true } });
		harness.Save();
		CHECK_FALSE(harness.IsThere(first));
		harness.Run("edit.undo");
		harness.FinishSweep();
		CHECK(harness.IsThere(first));
		harness.Run("scene.open", { { "scene", "Scenes/Hall.stscene" }, { "force", true } });
		CHECK(harness.GetCapture() == first);
		CHECK(harness.IsThere(first));
		CHECK(harness.IsThere(second));
	}

	TEST_CASE("A bake's file stays while another probe, another component or the project names it")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesShared") / "Game");
		const std::string first = harness.Bake();
		const std::string light = harness.Run("component.get", { { "entity", harness.Probe }, { "component", "ReflectionProbe" } })["values"]["RoomLight"].get<std::string>();
		const std::string none = UUID::Null().ToString();
		const std::string roof = harness.CreateProbe();
		harness.Show(roof, first, light);
		harness.Bake();
		harness.Save();
		CHECK(harness.IsThere(first));
		harness.Show(roof, none, none);
		harness.Save();
		CHECK_FALSE(harness.IsThere(first));
		harness.Run("edit.undo");
		CHECK(harness.GetCapture(roof) == first);
		CHECK(harness.IsThere(first));

		// As a sky's picture, too: the step that names it again brings it back.
		const std::string sky = harness.Run("entity.create", { { "name", "Sky" }, { "components", { { "SkyLight", { { "Source", "EnvironmentMap" }, { "EnvironmentMap", first } } } } } })["id"].get<std::string>();
		harness.Show(roof, none, none);
		harness.Save();
		CHECK(harness.HasFile(first));
		CHECK_FALSE(harness.HasFile(light));
		harness.Run("component.set", { { "entity", sky }, { "component", "SkyLight" }, { "values", { { "EnvironmentMap", none } } } });
		harness.Save();
		CHECK_FALSE(harness.HasFile(first));
		harness.Run("edit.undo");
		CHECK(harness.HasFile(first));

		// The project's settings count as the scenes do.
		harness.Context.GetProject()->GetConfig().Game.Icon = *UUIDFromJson(nlohmann::json(first));
		harness.Run("edit.redo");
		harness.Save();
		CHECK(harness.HasFile(first));
		harness.Context.GetProject()->GetConfig().Game.Icon = UUID::Null();
		harness.Save();
		CHECK_FALSE(harness.HasFile(first));
	}

	TEST_CASE("Without a trash to go to a file stays until the next save, and one gone from there is reported once")
	{
		BakeHarness harness(Tests::CreateTemporaryDirectory("BakedProbesTrash") / "Game");
		const std::filesystem::path trash = harness.Context.GetProject()->GetIntermediateDirectory() / "Trash";
		const std::string first = harness.Bake();
		harness.Save();
		REQUIRE(FileSystem::Remove(trash));
		REQUIRE(FileSystem::WriteText(trash, "Not a folder"));
		harness.Bake();
		uint64_t logged = Log::GetBuffer().GetLatestSequence();
		harness.Save();
		CHECK(harness.IsThere(first));
		CHECK(Tests::CountLogMessages(logged, "stays in the project") == 2); // The capture and its light, once
		REQUIRE(FileSystem::Remove(trash));
		harness.Run("entity.create", { { "name", "Lamp" } });
		harness.Save();
		CHECK_FALSE(harness.IsThere(first));

		// Something else is where they were: said once, however often the probe is edited, and tried again with each step.
		const AssetHandle inTheWay = harness.ImportFileAs(harness.Probe + ".hdr");
		logged = Log::GetBuffer().GetLatestSequence();
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		const auto edit = [&](float extent)
		{
			harness.Run("component.set", { { "entity", harness.Probe }, { "component", "ReflectionProbe" }, { "values", { { "Extents", { extent, 2, 2 } } } } });
			harness.Context.GetUndoStack().BreakMerge();
			harness.FinishSweep();
		};
		for (const float extent : { 3.0f, 4.0f, 5.0f })
			edit(extent);
		CHECK(harness.GetCapture() == first);
		CHECK_FALSE(harness.HasFile(first));
		CHECK(Tests::CountLogMessages(logged, "could not be brought back") == 1);
		harness.Run("asset.delete", { { "asset", UUIDToJson(inTheWay) } });
		edit(6.0f);
		CHECK(harness.IsThere(first));

		// The trash emptied by hand: the scene stays as the undo leaves it, editable.
		harness.Bake();
		harness.Save();
		CHECK_FALSE(harness.IsThere(first));
		REQUIRE(FileSystem::Remove(trash));
		logged = Log::GetBuffer().GetLatestSequence();
		harness.Run("edit.undo");
		edit(7.0f);
		edit(8.0f);
		CHECK(harness.GetCapture() == first);
		CHECK_FALSE(harness.IsThere(first));
		CHECK(Tests::CountLogMessages(logged, "could not be brought back") == 2);
	}

	TEST_CASE("A world's save takes what its cells no longer name, and keeps what a cell that is not loaded does")
	{
		Tests::GridWorldProject project("BakedProbesWorld", 5);
		Baking baking { project.Context, project.Commands };
		const auto lookFrom = [&](float place)
		{
			project.Run("camera.set", { { "position", { place, 10.0, place } }, { "target", { place, 0.0, place - 10.0f } } });
			const auto settled = [&]()
			{
				project.Context.Update(Timestep(1.0f / 60.0f));
				const nlohmann::json status = project.Run("world.status");
				return !status["world"].is_null() && status["cells"]["loading"] == 0 && status["cells"]["unloading"] == 0;
			};
			// Twice: a load that finished may start another.
			REQUIRE(Tests::WaitUntil(settled, std::chrono::minutes(1)));
			REQUIRE(Tests::WaitUntil(settled, std::chrono::minutes(1)));
		};
		project.Run("scene.open", { { "scene", UUIDToJson(project.Persistent) } });
		lookFrom(14.0f);
		project.Run("world.edit", { { "editLayer", "Ground" } });
		const std::string probe = baking.CreateProbe({ 14, 1, 14 });
		const std::string first = baking.Bake(probe);
		REQUIRE(project.Context.GetWorld()->IsCellDirty(project.GetCell(0, 0)));
		baking.Save();
		CHECK(baking.IsThere(first));
		const std::string second = baking.Bake(probe);
		baking.Save();
		CHECK_FALSE(baking.IsThere(first));
		CHECK(baking.IsThere(second));

		// The probe's cell unloads: only its file names the second one.
		project.Context.ClearSelection();
		lookFrom(140.0f);
		REQUIRE_FALSE(project.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(nlohmann::json(probe))));
		project.Run("world.edit", { { "editLayer", "Persistent" } });
		project.Run("entity.create", { { "name", "Lamp" } });
		baking.Save();
		CHECK(baking.IsThere(second));
		project.Run("edit.undo");
		project.Context.ClearSelection();
		lookFrom(14.0f);
		project.Run("edit.undo");
		CHECK(baking.GetCapture(probe) == first);
		CHECK(baking.IsThere(first));
		CHECK(baking.IsThere(second));
	}
}
