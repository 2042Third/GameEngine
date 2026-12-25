#include <doctest/doctest.h>

#include "Editor/BakedProbeFiles.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneRecovery.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/ImageWriter.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Which files of reflection probes' bakes stay in the project and which go to the trash (BakedProbeFiles). The bakes here are
// lighting.bakeProbes' last step without its pictures, which need a GPU (GPU.Editor.Lighting runs the command itself).

using namespace Strata;

namespace
{

	struct BakeHarness
	{
		std::filesystem::path Project;
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::string Probe;

		// A new project with a probe in its scene, saved as Scenes/Hall.stscene unless `save` is false; or the project there.
		explicit BakeHarness(const std::filesystem::path& project, bool create = true, bool save = true)
			: Project(project)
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

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorAssetManager& Assets() { return *Context.GetAssetManager(); }

		std::string CreateProbe()
		{
			return Run("entity.create", { { "name", "Probe" }, { "components", { { "ReflectionProbe", { { "Extents", { 2, 2, 2 } } } } } } })["id"].get<std::string>();
		}

		std::string GetCapture(const std::string& probe)
		{
			return Run("component.get", { { "entity", probe }, { "component", "ReflectionProbe" } })["values"]["Capture"].get<std::string>();
		}
		std::string GetCapture() { return GetCapture(Probe); }

		// A bake of a probe: a new file, what it replaced followed, and one step that names it. The new file's asset.
		std::string Bake(const std::string& probe)
		{
			BakedProbeFiles& baked = Context.GetBakedProbeFiles();
			const std::string directory = "Lighting/Hall";
			const std::string name = baked.MakeName(directory, probe) + ".hdr";
			const std::optional<std::vector<uint8_t>> image = ImageWriter::EncodeHDR(2, 1, { 0.2f, 0.3f, 0.6f, 0.2f, 0.3f, 0.6f });
			REQUIRE(image);
			const std::filesystem::path staging = Tests::CreateTemporaryDirectory("BakedProbeStaging") / name;
			REQUIRE(FileSystem::WriteBytes(staging, *image));
			std::string error;
			const AssetHandle file = Assets().ImportExternalFile(staging, directory, &error);
			REQUIRE_MESSAGE(file.IsValid(), error);
			REQUIRE(Assets().GetMetadata(file)->Path == directory + "/" + name); // The name it asked for: free
			const AssetHandle previous = *UUIDFromJson(nlohmann::json(GetCapture(probe)));
			Run("component.set", { { "entity", probe }, { "component", "ReflectionProbe" }, { "values", { { "Capture", UUIDToJson(file) } } } });
			baked.Track(file);
			baked.Track(previous);
			return file.ToString();
		}
		std::string Bake() { return Bake(Probe); }

		void Save()
		{
			Run("scene.save");
			Context.Update(Timestep(1.0f / 60.0f));
		}

		// Whether the asset is in the project, with its file (both or neither).
		bool IsThere(const std::string& capture)
		{
			const std::optional<AssetMetadata> metadata = Assets().GetMetadata(*UUIDFromJson(nlohmann::json(capture)));
			if (metadata)
				CHECK(FileSystem::Exists(Assets().GetAssetDirectory() / FileSystem::FromUTF8(metadata->Path)));
			return metadata.has_value();
		}

		size_t CountBakedFiles()
		{
			size_t count = 0;
			std::error_code error;
			for (std::filesystem::directory_iterator it(Assets().GetAssetDirectory() / "Lighting/Hall", error), end; !error && it != end; it.increment(error))
			{
				if (it->path().extension() == ".hdr")
					count++;
			}
			return count;
		}
	};

}

TEST_SUITE("Editor.BakedProbeFiles")
{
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
		CHECK(harness.CountBakedFiles() == 4);
		harness.Save();
		CHECK(harness.CountBakedFiles() == 1);
		CHECK(harness.IsThere(captures[3]));
		for (size_t bake = 3; bake > 0; bake--)
		{
			harness.Run("edit.undo");
			CHECK(harness.GetCapture() == captures[bake - 1]);
			CHECK(harness.IsThere(captures[bake - 1]));
		}
		harness.Save();
		CHECK(harness.CountBakedFiles() == 1);
		CHECK(harness.IsThere(captures[0]));

		// A probe deleted takes its file with the save, and brings it back.
		harness.Run("entity.delete", { { "entities", { harness.Probe } } });
		CHECK(harness.IsThere(captures[0]));
		harness.Save();
		CHECK(harness.CountBakedFiles() == 0);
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
		harness.Context.Update(Timestep(1.0f / 60.0f));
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
		harness.Context.Update(Timestep(1.0f / 60.0f));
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
}
