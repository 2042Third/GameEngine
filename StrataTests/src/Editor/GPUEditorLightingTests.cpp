#include <doctest/doctest.h>

#include "Asset/SyntheticSky.h"
#include "Editor/BakedProbeFiles.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ProbeBake.h"
#include "Editor/ProjectTemplates.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "Editor/SaveTestUtils.h"
#include "Renderer/GPUTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Base64.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Math/Math.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/ImageWriter.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <stb_image.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

using namespace Strata;

namespace
{

	struct LightingGPUHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		EditorCommandRunner Runner;
		Tests::GPUContext* DeviceFrames = nullptr;

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			return result.Value;
		}

		// Through the runner, one editor frame at a time inside device frames, as the editor runs it; the frames it took.
		// `betweenFrames` runs after each frame the command did not finish in (what a person does meanwhile).
		EditorCommandResult RunFrames(std::string_view name, const nlohmann::json& parameters, int* outFrames = nullptr,
			const std::function<void()>& betweenFrames = {})
		{
			auto completed = std::make_shared<std::optional<EditorCommandResult>>();
			Runner.Run(Context, Commands, name, parameters, [completed](const EditorCommandResult& result) { *completed = result; });
			int frames = 0;
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10); // By the clock: slow or busy machines take long, and a bake that never ends still fails
			for (; !*completed && std::chrono::steady_clock::now() < deadline; frames++)
			{
				REQUIRE(DeviceFrames->GetDevice().BeginFrame());
				Renderer::BeginFrame();
				Context.Update(Timestep(1.0f / 60.0f));
				Runner.Update(Context);
				DeviceFrames->GetDevice().EndFrame();
				if (!*completed && betweenFrames)
					betweenFrames();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			REQUIRE(*completed);
			if (outFrames)
				*outFrames = frames;
			return **completed;
		}

		nlohmann::json Bake(const nlohmann::json& parameters = nlohmann::json::object())
		{
			int frames = 0;
			const EditorCommandResult result = RunFrames("lighting.bakeProbes", parameters, &frames);
			INFO(result.Error);
			REQUIRE(result.Success);
			CHECK(frames >= 2); // Rendered, read back, written and imported over later frames, never inside the command
			return result.Value;
		}

		std::filesystem::path GetAssetPath(const std::string& path) const
		{
			return Context.GetProject()->GetAssetDirectory() / FileSystem::FromUTF8(path);
		}

		std::string GetCapture(const std::string& entity)
		{
			return Run("component.get", { { "entity", entity }, { "component", "ReflectionProbe" } })["values"]["Capture"].get<std::string>();
		}

		// The probe's room light by place, or empty without one.
		std::string GetRoomLight(const std::string& entity)
		{
			const nlohmann::json value = Run("component.get", { { "entity", entity }, { "component", "ReflectionProbe" } })["values"]["RoomLight"];
			return value.is_string() ? value.get<std::string>() : std::string();
		}

		// The files under a folder of the project (recursively; 0 when it does not exist): what bakes write and trash.
		size_t CountFiles(const std::filesystem::path& folder) const
		{
			std::error_code error;
			if (!std::filesystem::is_directory(folder, error))
				return 0;
			size_t count = 0;
			for (auto it = std::filesystem::recursive_directory_iterator(folder, error); !error && it != std::filesystem::recursive_directory_iterator();
				it.increment(error))
			{
				if (it->is_regular_file(error))
					count++;
			}
			return count;
		}

		// Saves the scene, with frames until the bakes' files that nothing uses any more went to the trash (BakedProbeFiles).
		void Save()
		{
			Run("scene.save");
			REQUIRE(Tests::WaitUntil([this]()
			{
				Context.Update(Timestep(1.0f / 60.0f));
				return !Context.GetBakedProbeFiles().IsSweepDue();
			}, std::chrono::minutes(1)));
		}

		std::filesystem::path GetTrash() const { return Context.GetProject()->GetIntermediateDirectory() / "Trash"; }
	};

	// A bake result's entry of a probe.
	const nlohmann::json& FindProbe(const nlohmann::json& bake, const std::string& entity)
	{
		for (const nlohmann::json& probe : bake["probes"])
		{
			if (probe["entity"] == entity)
				return probe;
		}
		FAIL("The bake did not report probe ", entity);
		return bake;
	}

	// The linear RGB of a texel of a Radiance file of `size` texels (a capture's by default).
	glm::vec3 ReadHDRTexel(const std::filesystem::path& path, int x, int y, const glm::ivec2& size = { 1024, 512 })
	{
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(path);
		REQUIRE(bytes);
		int width = 0;
		int height = 0;
		int channels = 0;
		float* pixels = stbi_loadf_from_memory(bytes->data(), static_cast<int>(bytes->size()), &width, &height, &channels, 3);
		REQUIRE(pixels != nullptr);
		REQUIRE(width == size.x);
		REQUIRE(height == size.y);
		const size_t index = (static_cast<size_t>(y) * width + x) * 3;
		const glm::vec3 texel(pixels[index], pixels[index + 1], pixels[index + 2]);
		stbi_image_free(pixels);
		return texel;
	}

	// The brightness a baked light by place holds at a point of its grid (`cell`) for the surfaces that face the way `axis` counts
	// (+X, -X, +Y, -Y, +Z, -Z), or at the box's center when `cell` is none (its layout: IBL/RoomLight.comp.slang).
	float ReadRoomLight(const std::filesystem::path& path, const std::optional<glm::uvec3>& cell, uint32_t axis)
	{
		const glm::uvec3 grid = RenderData::c_RoomLightGrid;
		const glm::uvec2 texel(axis * grid.x + (cell ? cell->x : 0u), cell ? cell->z * grid.y + cell->y : grid.z * grid.y);
		return ReadHDRTexel(path, static_cast<int>(texel.x), static_cast<int>(texel.y), { RenderData::c_RoomLightWidth, RenderData::c_RoomLightHeight }).g;
	}

	// A room of 8 x 8 x 3 m inside, 0.3 m walls of plaster (albedo 0.5), under the atmosphere and a 100,000 lux sun, its only
	// opening a 2 x 1.2 m window in the east wall, in a saved scene: without a probe the walls are lit by the open sky's
	// environment as though they stood outdoors.
	void BuildSealedRoom(LightingGPUHarness& harness, const char* name, bool door = false)
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory(name) / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		harness.Run("entity.create", { { "name", "Sky" }, { "components", { { "SkyLight", { { "Source", "Atmosphere" } } } } } });
		harness.Run("entity.create", { { "name", "Sun" }, { "components", { { "Transform", { { "Rotation", { -40, -60, 0 } } } },
			{ "DirectionalLight", { { "Intensity", 100000 } } } } } });
		const std::string plaster = harness.Run("material.create", { { "path", "Materials/Plaster.stmat" },
			{ "properties", { { "BaseColor", { 0.5, 0.5, 0.5, 1 } }, { "Roughness", 0.9 } } } })["asset"].get<std::string>();
		const auto addBox = [&harness, &plaster](const char* box, const glm::vec3& low, const glm::vec3& high)
		{
			const glm::vec3 center = 0.5f * (low + high);
			const glm::vec3 size = high - low;
			harness.Run("entity.create", { { "name", box }, { "components", {
				{ "Transform", { { "Translation", { center.x, center.y, center.z } }, { "Scale", { size.x, size.y, size.z } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) }, { "Material", plaster } } } } } });
		};
		addBox("Floor", { -4.3f, -0.3f, -4.3f }, { 4.3f, 0.0f, 4.3f });
		addBox("Ceiling", { -4.3f, 3.0f, -4.3f }, { 4.3f, 3.3f, 4.3f });
		addBox("West", { -4.3f, 0.0f, -4.3f }, { -4.0f, 3.0f, 4.3f });
		if (door)
		{
			// A doorway 1 m wide and 2.1 m high, closed by a 0.12 m door in the middle of the wall's thickness.
			addBox("North West", { -4.0f, 0.0f, -4.3f }, { -0.5f, 3.0f, -4.0f });
			addBox("North East", { 0.5f, 0.0f, -4.3f }, { 4.0f, 3.0f, -4.0f });
			addBox("Lintel", { -0.5f, 2.1f, -4.3f }, { 0.5f, 3.0f, -4.0f });
			addBox("Door", { -0.5f, 0.0f, -4.21f }, { 0.5f, 2.1f, -4.09f });
		}
		else
		{
			addBox("North", { -4.0f, 0.0f, -4.3f }, { 4.0f, 3.0f, -4.0f });
		}
		addBox("South", { -4.0f, 0.0f, 4.0f }, { 4.0f, 3.0f, 4.3f });
		addBox("East Low", { 4.0f, 0.0f, -4.0f }, { 4.3f, 1.0f, 4.0f });
		addBox("East High", { 4.0f, 2.2f, -4.0f }, { 4.3f, 3.0f, 4.0f });
		addBox("East North", { 4.0f, 1.0f, -4.0f }, { 4.3f, 2.2f, -1.0f });
		addBox("East South", { 4.0f, 1.0f, 1.0f }, { 4.3f, 2.2f, 4.0f });
		harness.Run("scene.saveAs", { { "path", "Scenes/Room.stscene" } });
	}

	// The median exposure of the surfaces the editor camera sees (the luminance view's p50), once nothing it shows is pending
	// (by the clock: slow machines take many frames).
	float MeasureView(LightingGPUHarness& harness)
	{
		nlohmann::json capture;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		do
		{
			const EditorCommandResult result = harness.RunFrames("viewport.capture", { { "width", 128 }, { "height", 128 }, { "overlays", false },
				{ "debugView", "luminance" } });
			INFO(result.Error);
			REQUIRE(result.Success);
			capture = result.Value;
		} while ((capture["pendingAssets"] != 0 || capture["debugView"]["lightingPending"] != false) && std::chrono::steady_clock::now() < deadline);
		REQUIRE(capture["pendingAssets"] == 0);
		REQUIRE(capture["debugView"]["lightingPending"] == false);
		const nlohmann::json& lighting = capture["debugView"]["lighting"];
		REQUIRE(lighting["surfaceEv100"]["p50"].is_number());
		return lighting["surfaceEv100"]["p50"].get<float>();
	}

	// The median exposure of the surfaces seen from the room's south end toward the north wall.
	float MeasureRoomWalls(LightingGPUHarness& harness)
	{
		harness.Run("camera.set", { { "position", { 0.0, 1.5, 3.0 } }, { "target", { 0.0, 1.5, -4.0 } }, { "fov", 70.0 } });
		return MeasureView(harness);
	}

	// A bake until settled's report: settled within its bakes, the last change under 1%.
	void CheckSettled(const nlohmann::json& bake)
	{
		CAPTURE(bake.dump());
		CHECK(bake["settled"] == true);
		CHECK(bake["bakes"].get<int>() >= 2);
		CHECK(bake["bakes"].get<uint32_t>() <= ProbeBake::c_MaxSettleBakes);
		REQUIRE(bake["changes"].size() == static_cast<size_t>(bake["bakes"].get<int>() - 1));
		CHECK(bake["changes"].back().get<float>() < 0.01f);
	}

}

TEST_SUITE("GPU.Editor.Lighting")
{
	TEST_CASE("lighting.bakeProbes writes a capture per probe, sets Capture in one step, and a save after a rebake trashes only its own earlier file")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUEditorBakeProbes") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		// A red wall toward +X and a green one toward -X, glowing (unlit): what the probes between them see.
		const std::string red = harness.Run("material.create", { { "path", "Materials/Red.stmat" },
			{ "properties", { { "BaseColor", { 1, 0, 0, 1 } }, { "Unlit", true } } } })["asset"].get<std::string>();
		const std::string green = harness.Run("material.create", { { "path", "Materials/Green.stmat" },
			{ "properties", { { "BaseColor", { 0, 1, 0, 1 } }, { "Unlit", true } } } })["asset"].get<std::string>();
		for (const auto& [name, material, x] : { std::tuple("Red Wall", red, 3.0), std::tuple("Green Wall", green, -3.0) })
		{
			harness.Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { x, 0, 0 } }, { "Scale", { 0.5, 8, 8 } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) }, { "Material", material } } } } } });
		}
		// Two probes with the same name under different parents.
		std::vector<std::string> probes;
		for (const char* parent : { "Left", "Right" })
		{
			const std::string group = harness.Run("entity.create", { { "name", parent } })["id"].get<std::string>();
			probes.push_back(harness.Run("entity.create", { { "name", "Probe" }, { "parent", group },
				{ "components", { { "ReflectionProbe", { { "Extents", { 2, 2, 2 } } } } } } })["id"].get<std::string>());
		}
		harness.Run("scene.saveAs", { { "path", "Scenes/Room.stscene" } });
		EditorAssetManager& assets = *harness.Context.GetAssetManager();

		// Refused while playing, and for an entity without a probe, without a trace.
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const nlohmann::json wall = harness.Run("entity.find", { { "name", "Red Wall" } })["entities"][0];
		const EditorCommandResult notAProbe = harness.RunFrames("lighting.bakeProbes", { { "entities", { wall } } });
		CHECK_FALSE(notAProbe.Success);
		CHECK(notAProbe.ErrorKind == EditorCommandError::InvalidParameters);
		harness.RunFrames("play.start", { { "build", false } });
		const EditorCommandResult playing = harness.RunFrames("lighting.bakeProbes", nlohmann::json::object());
		CHECK_FALSE(playing.Success);
		CHECK(playing.Error.find("Stop playing") != std::string::npos);
		harness.Run("play.stop");
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps);
		CHECK_FALSE(FileSystem::Exists(harness.GetAssetPath("Lighting")));

		// The first bake: a file per probe, named after it, imported before the command answers, set in one step.
		const nlohmann::json first = harness.Bake();
		CHECK(first["directory"] == "Lighting/Room");
		REQUIRE(first["probes"].size() == 2);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		std::vector<std::string> firstCaptures;
		for (size_t index = 0; index < 2; index++)
		{
			const nlohmann::json& probe = FindProbe(first, probes[index]);
			CHECK(probe["path"].get<std::string>() == "Lighting/Room/" + probes[index] + ".hdr");
			CHECK(BakedProbeFiles::IsBakedPath(probe["path"].get<std::string>())); // The Inspector calls it Baked by its name
			CHECK(probe["complete"] == true);
			CHECK(probe["previous"].is_null());
			CHECK(probe["previousBaked"] == false);
			const std::string capture = probe["capture"].get<std::string>();
			CHECK(harness.GetCapture(probes[index]) == capture);
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(*UUIDFromJson(probe["capture"]));
			REQUIRE(metadata);
			CHECK(metadata->Type == AssetType::Texture);
			firstCaptures.push_back(capture);
			// What the probe sees: the red wall along +X (the image's middle), the green one along -X (its left edge).
			const std::filesystem::path file = harness.GetAssetPath(probe["path"].get<std::string>());
			const glm::vec3 east = ReadHDRTexel(file, 512, 256);
			const glm::vec3 west = ReadHDRTexel(file, 1, 256);
			CAPTURE(east);
			CAPTURE(west);
			CHECK(east.r > 0.8f);
			CHECK(east.g < 0.1f);
			CHECK(west.g > 0.8f);
			CHECK(west.r < 0.1f);
		}
		CHECK(firstCaptures[0] != firstCaptures[1]);
		// The staging files go once the import ended (on an I/O job).
		const std::filesystem::path staging = harness.Context.GetProject()->GetIntermediateDirectory() / "Bake";
		const auto stagingDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (FileSystem::IsDirectory(staging) && !std::filesystem::is_empty(staging) && std::chrono::steady_clock::now() < stagingDeadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		CHECK((!FileSystem::IsDirectory(staging) || std::filesystem::is_empty(staging)));

		// A rebake: new files (the names are taken); the earlier bake's stay until the scene is saved without them.
		const nlohmann::json second = harness.Bake();
		REQUIRE(second["probes"].size() == 2);
		for (size_t index = 0; index < 2; index++)
		{
			const nlohmann::json& probe = FindProbe(second, probes[index]);
			CHECK(probe["previous"] == firstCaptures[index]);
			CHECK(probe["previousBaked"] == true);
			CHECK(probe["path"].get<std::string>() == "Lighting/Room/" + probes[index] + " (1).hdr");
			CHECK(assets.GetMetadata(*UUIDFromJson(firstCaptures[index])));
			CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[index] + ".hdr")));
		}
		harness.Save();
		for (size_t index = 0; index < 2; index++)
		{
			CHECK_FALSE(assets.GetMetadata(*UUIDFromJson(firstCaptures[index])));
			CHECK_FALSE(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[index] + ".hdr")));
			CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[index] + " (1).hdr")));
		}
		// Undo past the save: the earlier files and captures again, the new files there too, which the saved scene names.
		harness.Run("edit.undo");
		for (size_t index = 0; index < 2; index++)
		{
			CHECK(harness.GetCapture(probes[index]) == firstCaptures[index]);
			CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[index] + ".hdr")));
			CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[index] + " (1).hdr")));
		}
		harness.Run("edit.redo");
		harness.Save();
		for (size_t index = 0; index < 2; index++)
		{
			CHECK(harness.GetCapture(probes[index]) == FindProbe(second, probes[index])["capture"].get<std::string>());
			CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[index] + " (1).hdr")));
			CHECK_FALSE(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[index] + ".hdr")));
		}

		// A Capture naming another texture (a sky map): baked over, never written over or trashed.
		const std::optional<std::vector<uint8_t>> sky = ImageWriter::EncodeHDR(2, 1, { 0.2f, 0.3f, 0.6f, 0.2f, 0.3f, 0.6f });
		REQUIRE(sky);
		const std::filesystem::path skySource = Tests::CreateTemporaryDirectory("GPUEditorBakeSky") / "Sky.hdr";
		REQUIRE(FileSystem::WriteBytes(skySource, *sky));
		harness.Run("asset.import", { { "file", FileSystem::ToUTF8(skySource) }, { "directory", "Imported" } });
		const std::string skyMap = UUIDToJson(assets.FindAssetByPath("Imported/Sky.hdr")).get<std::string>();
		harness.Run("component.set", { { "entity", probes[0] }, { "component", "ReflectionProbe" }, { "values", { { "Capture", skyMap }, { "Room", true }, { "RoomLight", skyMap } } } });
		// The probe named twice is baked once.
		const nlohmann::json third = harness.Bake({ { "entities", { probes[0], probes[0] } } });
		REQUIRE(third["probes"].size() == 1);
		// The first name is the trashed file's, which an undo can bring back.
		CHECK(third["probes"][0]["path"].get<std::string>() == "Lighting/Room/" + probes[0] + " (2).hdr");
		CHECK(third["probes"][0]["previous"] == skyMap);
		CHECK(third["probes"][0]["previousBaked"] == false);
		CHECK(third["probes"][0]["previousRoomLight"] == skyMap);
		CHECK(third["probes"][0]["previousRoomLightBaked"] == false);
		CHECK(third["probes"][0]["roomLight"]["path"] == "Lighting/Room/" + probes[0] + " light.hdr");
		CHECK(BakedProbeFiles::IsBakedPath(third["probes"][0]["roomLight"]["path"].get<std::string>()));
		harness.Save();
		CHECK(assets.GetMetadata(*UUIDFromJson(skyMap)));
		const std::optional<std::vector<uint8_t>> kept = FileSystem::ReadBytes(harness.GetAssetPath("Imported/Sky.hdr"));
		REQUIRE(kept);
		CHECK(*kept == *sky);

		// The room's light by place goes as the capture does: each bake's with the save after the next one, whatever number its
		// name got.
		for (const auto& [name, earlier] : { std::pair(" light (1).hdr", " light.hdr"), std::pair(" light (2).hdr", " light (1).hdr") })
		{
			const std::string light = harness.GetRoomLight(probes[0]);
			const nlohmann::json again = harness.Bake({ { "entities", { probes[0] } } });
			CHECK(again["probes"][0]["previousRoomLight"] == light);
			CHECK(again["probes"][0]["previousRoomLightBaked"] == true);
			CHECK(again["probes"][0]["roomLight"]["path"] == "Lighting/Room/" + probes[0] + name);
			CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[0] + earlier)));
			harness.Save();
			CHECK_FALSE(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probes[0] + earlier)));
			CHECK_FALSE(assets.GetMetadata(*UUIDFromJson(light)));
		}

		harness.Runner.CancelAll("The test ends");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("lighting.bakeProbes bakes a probe where it stands, also when a command of the same frame moved it or its parent")
	{
		// A script that moves a probe and bakes it runs both commands in one frame, before the frame's update brings the cached
		// world matrices up to date. A bake that read the cached matrix captured the place the probe had left: the showcase's
		// hut probes, baked away from their boxes' centers, got the first pass of every bake from the middle of the room.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUEditorBakeMoved") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		// Two glowing (unlit) walls across +X, the red one at 3 m hiding the green one at 9 m from the origin.
		const std::string red = harness.Run("material.create", { { "path", "Materials/Red.stmat" },
			{ "properties", { { "BaseColor", { 1, 0, 0, 1 } }, { "Unlit", true } } } })["asset"].get<std::string>();
		const std::string green = harness.Run("material.create", { { "path", "Materials/Green.stmat" },
			{ "properties", { { "BaseColor", { 0, 1, 0, 1 } }, { "Unlit", true } } } })["asset"].get<std::string>();
		for (const auto& [name, material, x] : { std::tuple("Red Wall", red, 3.0), std::tuple("Green Wall", green, 9.0) })
		{
			harness.Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { x, 0, 0 } }, { "Scale", { 0.5, 8, 8 } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) }, { "Material", material } } } } } });
		}
		const std::string rig = harness.Run("entity.create", { { "name", "Rig" } })["id"].get<std::string>();
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" }, { "parent", rig },
			{ "components", { { "ReflectionProbe", { { "Extents", { 2, 2, 2 } } } } } } })["id"].get<std::string>();
		harness.Run("scene.saveAs", { { "path", "Scenes/Walls.stscene" } });

		// The texels along +X (the image's middle) and along -X (its left edge) of the capture a bake of the probe writes.
		struct BakedViews
		{
			glm::vec3 East;
			glm::vec3 West;
		};
		const auto bake = [&harness, &probe]()
		{
			const nlohmann::json result = harness.Bake({ { "entities", { probe } } });
			const nlohmann::json& baked = FindProbe(result, probe);
			CHECK(baked["complete"] == true);
			const std::filesystem::path file = harness.GetAssetPath(baked["path"].get<std::string>());
			return BakedViews { ReadHDRTexel(file, 512, 256), ReadHDRTexel(file, 1, 256) };
		};
		const auto isRed = [](const glm::vec3& texel) { return texel.r > 0.8f && texel.g < 0.1f; };
		const auto isGreen = [](const glm::vec3& texel) { return texel.g > 0.8f && texel.r < 0.1f; };

		// At the origin (the bake's frames also bring the cached matrices there): the red wall ahead, no wall behind.
		const BakedViews origin = bake();
		CAPTURE(origin.East);
		CAPTURE(origin.West);
		CHECK(isRed(origin.East));
		CHECK_FALSE(isRed(origin.West));
		CHECK_FALSE(isGreen(origin.West));

		// Moved between the walls and baked in the same frame: the green wall ahead, the red one behind.
		harness.Run("component.set", { { "entity", probe }, { "component", "Transform" }, { "values", { { "Translation", { 6, 0, 0 } } } } });
		const BakedViews between = bake();
		CAPTURE(between.East);
		CAPTURE(between.West);
		CHECK(isGreen(between.East));
		CHECK(isRed(between.West));

		// Its parent moved, which carries it past both walls: no wall ahead, the green one behind.
		harness.Run("component.set", { { "entity", rig }, { "component", "Transform" }, { "values", { { "Translation", { 6, 0, 0 } } } } });
		const BakedViews beyond = bake();
		CAPTURE(beyond.East);
		CAPTURE(beyond.West);
		CHECK_FALSE(isRed(beyond.East));
		CHECK_FALSE(isGreen(beyond.East));
		CHECK(isGreen(beyond.West));

		harness.Runner.CancelAll("The test ends");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("lighting.bakeProbes bakes at its own quality, never the project's")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUEditorBakeQuality") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		// What the qualities draw differently around the probe: a sun's shadow of a box on a floor (Low's cascades are 1024
		// texels and three, Ultra's 4096 and four at the bake's face size) and a shadowed point light's (their atlases).
		harness.Run("entity.create", { { "name", "Sun" }, { "components", {
			{ "Transform", { { "Rotation", { -50.0, 30.0, 0.0 } } } },
			{ "DirectionalLight", { { "Intensity", 5.0 }, { "ShadowSoftness", 0.5 } } } } } });
		harness.Run("entity.create", { { "name", "Floor" }, { "components", {
			{ "Transform", { { "Translation", { 0.0, -1.5, 0.0 } }, { "Scale", { 12.0, 0.2, 12.0 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		harness.Run("entity.create", { { "name", "Box" }, { "components", {
			{ "Transform", { { "Translation", { 1.5, -0.9, 0.5 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		harness.Run("entity.create", { { "name", "Lamp" }, { "components", {
			{ "Transform", { { "Translation", { -1.5, 0.5, -1.0 } } } },
			{ "PointLight", { { "CastShadows", true }, { "Range", 6.0 } } } } } });
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" },
			{ "components", { { "ReflectionProbe", { { "Extents", { 3, 3, 3 } } } } } } })["id"].get<std::string>();
		harness.Run("scene.saveAs", { { "path", "Scenes/Yard.stscene" } });

		// The same bake with the project at Low and at Ultra: the same file, drawn at SceneRendererSpecification::ForBake()'s
		// quality, so that a bake never depends on a person's settings. Each bake is undone once its file is read, so the next
		// one sees the scene without the capture (a probe's capture lights what the next bake sees).
		// A bake renderer made to follow the project's quality writes other bytes at both presets.
		const std::string noCapture = harness.GetCapture(probe);
		std::vector<std::vector<uint8_t>> captures;
		for (const char* preset : { "Low", "Ultra" })
		{
			CAPTURE(preset);
			harness.Run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", preset } } } });
			const nlohmann::json bake = harness.Bake();
			REQUIRE(bake["probes"].size() == 1);
			const nlohmann::json& baked = FindProbe(bake, probe);
			CHECK(baked["complete"] == true);
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(harness.GetAssetPath(baked["path"].get<std::string>()));
			REQUIRE(bytes);
			captures.push_back(*bytes);
			harness.Run("edit.undo");
			CHECK(harness.GetCapture(probe) == noCapture);
		}
		// Compared as a whole (doctest would print every byte of differing files).
		const bool same = captures[0] == captures[1];
		CHECK(same);

		harness.Runner.CancelAll("The test ends");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("lighting.bakeProbes waits by the clock, not a count of frames, for what a probe sees to load")
	{
		// A fresh session's loads can take more frames than any count allows: the I/O threads, which read the assets, are held
		// for 400 frames while the bake waits, and its probe still bakes complete once they run.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Tests::GatedJobSystem jobs;
		std::string probe;
		std::filesystem::path directory;
		{
			LightingGPUHarness setup;
			setup.DeviceFrames = &gpu;
			directory = Tests::CreateTemporaryDirectory("GPUEditorBakeWait") / "Game";
			setup.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
			const std::filesystem::path external = Tests::CreateTemporaryDirectory("GPUEditorBakeWaitTexture") / "Wall.png";
			REQUIRE(FileSystem::WriteBytes(external, Tests::CreateSolidPNG(2048, 2048, 200, 40, 40)));
			const std::string texture = setup.Run("asset.import", { { "file", FileSystem::ToUTF8(external) }, { "directory", "Textures" } })["asset"].get<std::string>();
			const std::string material = setup.Run("material.create", { { "path", "Materials/Wall.stmat" },
				{ "properties", { { "BaseColorMap", texture }, { "Unlit", true } } } })["asset"].get<std::string>();
			setup.Run("entity.create", { { "name", "Wall" }, { "components", {
				{ "Transform", { { "Translation", { 3, 0, 0 } }, { "Scale", { 0.5, 8, 8 } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) }, { "Material", material } } } } } });
			probe = setup.Run("entity.create", { { "name", "Probe" },
				{ "components", { { "ReflectionProbe", { { "Extents", { 2, 2, 2 } } } } } } })["id"].get<std::string>();
			setup.Run("scene.saveAs", { { "path", "Scenes/Room.stscene" } });
			setup.Run("project.setStartScene", { { "scene", "Scenes/Room.stscene" } });
			setup.Runner.CancelAll("The session ends");
		}

		// A new session: the scene's large texture has no more than its smallest levels loaded until something draws it, and
		// the bake's renderer streams nothing (it waits for every level).
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const EditorCommandResult opened = harness.RunFrames("project.open", { { "path", FileSystem::ToUTF8(directory) } });
		REQUIRE_MESSAGE(opened.Success, opened.Error);

		auto completed = std::make_shared<std::optional<EditorCommandResult>>();
		int frames = 0;
		{
			Tests::IOGate gate;
			harness.Runner.Run(harness.Context, harness.Commands, "lighting.bakeProbes", nlohmann::json::object(),
				[completed](const EditorCommandResult& result) { *completed = result; });
			for (; frames < 400 && !*completed; frames++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				harness.Context.Update(Timestep(1.0f / 60.0f));
				harness.Runner.Update(harness.Context);
				gpu.GetDevice().EndFrame();
			}
			REQUIRE_FALSE(*completed);
		}
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		for (; !*completed && std::chrono::steady_clock::now() < deadline; frames++)
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			harness.Context.Update(Timestep(1.0f / 60.0f));
			harness.Runner.Update(harness.Context);
			gpu.GetDevice().EndFrame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(*completed);
		INFO((*completed)->Error);
		REQUIRE((*completed)->Success);
		CHECK(FindProbe((*completed)->Value, probe)["complete"] == true);
		harness.Runner.CancelAll("The test ends");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A bake ended while its captures are copied in leaves nothing in the project, its staging removed after the copy")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUEditorBakeCancel") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" },
			{ "components", { { "ReflectionProbe", { { "Extents", { 2, 2, 2 } }, { "Room", true } } } } } })["id"].get<std::string>(); // Two files
		harness.Run("scene.saveAs", { { "path", "Scenes/Room.stscene" } });
		const std::string capture = harness.GetCapture(probe);
		const std::string light = harness.GetRoomLight(probe);
		EditorAssetManager& assets = *harness.Context.GetAssetManager();
		auto frame = [&harness, &gpu]()
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			harness.Context.Update(Timestep(1.0f / 60.0f));
			harness.Runner.Update(harness.Context);
			gpu.GetDevice().EndFrame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		};

		// Editor frames until the bake hands its captures to the import (EditorAssetManager::ImportExternal); the bake then
		// ends before a later frame's asset update could register what the import copies.
		auto completed = std::make_shared<std::optional<EditorCommandResult>>();
		harness.Runner.Run(harness.Context, harness.Commands, "lighting.bakeProbes", nlohmann::json::object(),
			[completed](const EditorCommandResult& result) { *completed = result; });
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		while (!*completed && assets.GetExternalImportCount() == 0 && std::chrono::steady_clock::now() < deadline)
			frame();
		REQUIRE_FALSE(*completed);
		REQUIRE(assets.GetExternalImportCount() == 1);
		harness.Runner.CancelAll("The test ends the bake");
		REQUIRE(*completed);
		CHECK_FALSE((*completed)->Success);

		// What the copy wrote goes again, and the staging folder once the copy no longer reads it.
		const std::filesystem::path staging = harness.Context.GetProject()->GetIntermediateDirectory() / "Bake";
		auto stagingEmpty = [&staging]() { return !FileSystem::IsDirectory(staging) || std::filesystem::is_empty(staging); };
		while ((assets.GetExternalImportCount() > 0 || assets.HasPendingImports() || !stagingEmpty()) && std::chrono::steady_clock::now() < deadline)
			frame();
		CHECK(assets.GetExternalImportCount() == 0);
		CHECK(stagingEmpty());
		CHECK_FALSE(FileSystem::Exists(harness.GetAssetPath("Lighting/Room")));
		CHECK_FALSE(assets.FindAssetByPath("Lighting/Room/" + probe + ".hdr").IsValid());
		CHECK_FALSE(assets.FindAssetByPath("Lighting/Room/" + probe + " light.hdr").IsValid());
		CHECK(harness.GetCapture(probe) == capture);
		CHECK(harness.GetRoomLight(probe) == light);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("lighting.bakeProbes bakes the feature scene's probe on a copy of the project, keeping its committed capture")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("BakeFeatureProbe") / "Project");
		const EditorCommandResult opened = harness.RunFrames("project.open", { { "path", FileSystem::ToUTF8(project) } });
		REQUIRE_MESSAGE(opened.Success, opened.Error);
		const std::string probe = "F7E000000000008F";
		const std::string committed = harness.GetCapture(probe);
		const nlohmann::json baked = harness.Bake();
		const nlohmann::json& entry = FindProbe(baked, probe);
		CHECK(entry["path"].get<std::string>() == "Lighting/Feature/" + probe + ".hdr");
		CHECK(entry["previous"] == committed);
		CHECK(entry["previousBaked"] == false); // Lighting/Feature/Probe.hdr is not a file a bake made for this probe
		CHECK(harness.GetCapture(probe) == entry["capture"].get<std::string>());
		CHECK(harness.Context.GetAssetManager()->GetMetadata(*UUIDFromJson(committed)));
		CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Feature/Probe.hdr")));
		harness.Runner.CancelAll("The test ends");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("lighting.bakeProbes keeps the earlier bake's file while the saved scene names it, and leaving without saving finds it")
	{
		// Bake, save, bake again: the scene's file names the first capture until it is saved again, whatever the probe in memory
		// names. A bake that trashed it left the scene on the disk without its light when the person did not save.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUEditorRebakeSaved") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" },
			{ "components", { { "ReflectionProbe", { { "Extents", { 2, 2, 2 } } } } } } })["id"].get<std::string>();
		harness.Run("scene.saveAs", { { "path", "Scenes/Hall.stscene" } });
		EditorAssetManager& assets = *harness.Context.GetAssetManager();
		const AssetHandle scene = harness.Context.GetSceneHandle();

		const std::string first = FindProbe(harness.Bake(), probe)["capture"].get<std::string>();
		const AssetHandle firstHandle = *UUIDFromJson(first);
		harness.Run("scene.save");
		// The saved scene's recorded references name the first capture.
		const std::vector<AssetHandle> referencers = assets.GetReferencers(firstHandle);
		REQUIRE(std::find(referencers.begin(), referencers.end(), scene) != referencers.end());

		const nlohmann::json second = harness.Bake();
		const nlohmann::json& entry = FindProbe(second, probe);
		CHECK(entry["previous"] == first);
		CHECK(entry["previousBaked"] == true);
		CHECK(assets.GetMetadata(firstHandle));
		harness.Run("edit.undo");
		CHECK(harness.GetCapture(probe) == first);
		harness.Run("edit.redo");
		CHECK(harness.GetCapture(probe) == entry["capture"].get<std::string>());
		for (const char* name : { ".hdr", " (1).hdr" })
			CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Hall/" + probe + name)));

		// Opened again without saving, the scene has its light. The new file stays for the changes kept as recovery data.
		harness.Run("scene.open", { { "scene", "Scenes/Hall.stscene" }, { "force", true } });
		CHECK(harness.GetCapture(probe) == first);
		CHECK(assets.GetMetadata(firstHandle));
		CHECK(assets.GetMetadata(*UUIDFromJson(entry["capture"])));

		// Another scene that names the earlier capture keeps it: a copy saved with it, then the first scene again.
		harness.Run("scene.saveAs", { { "path", "Scenes/Copy.stscene" } });
		harness.Run("scene.open", { { "scene", "Scenes/Hall.stscene" } });
		REQUIRE(harness.Context.GetSceneHandle() == scene);
		const nlohmann::json third = harness.Bake();
		CHECK(FindProbe(third, probe)["previous"] == first);
		CHECK(FindProbe(third, probe)["previousBaked"] == true);
		harness.Save();
		CHECK(assets.GetMetadata(firstHandle));

		harness.Runner.CancelAll("The test ends");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe deleted while it bakes with another leaves files the next save takes")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUEditorBakeDeleted") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		std::vector<std::string> probes;
		for (const char* name : { "Stays", "Goes" })
		{
			probes.push_back(harness.Run("entity.create", { { "name", name },
				{ "components", { { "ReflectionProbe", { { "Extents", { 2, 2, 2 } } } } } } })["id"].get<std::string>());
		}
		harness.Run("scene.saveAs", { { "path", "Scenes/Hall.stscene" } });

		// Deleted once its picture is a file on the way into the project.
		const std::filesystem::path staging = harness.Context.GetProject()->GetIntermediateDirectory() / "Bake";
		bool deleted = false;
		const EditorCommandResult baked = harness.RunFrames("lighting.bakeProbes", nlohmann::json::object(), nullptr, [&]()
		{
			if (deleted || harness.CountFiles(staging) < 2)
				return;
			deleted = true;
			CHECK(harness.Commands.Execute(harness.Context, "entity.delete", { { "entities", { probes[1] } } }).Success);
		});
		REQUIRE_MESSAGE(baked.Success, baked.Error);
		REQUIRE(deleted);
		const std::filesystem::path files = harness.GetAssetPath("Lighting/Hall");
		CHECK(FileSystem::Exists(files / (probes[0] + ".hdr")));
		CHECK(FileSystem::Exists(files / (probes[1] + ".hdr")));
		harness.Save();
		CHECK(harness.GetCapture(probes[0]) == FindProbe(baked.Value, probes[0])["capture"].get<std::string>());
		CHECK(FileSystem::Exists(files / (probes[0] + ".hdr")));
		CHECK_FALSE(FileSystem::Exists(files / (probes[1] + ".hdr")));
		harness.Runner.CancelAll("The test ends");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("lighting.extractSun points the light where the sky shows the sun, the sky's Rotation applied, in one undo step")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("GPUEditorExtractSun");
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
		// A sky whose sun, 2 degrees across, stands 30 degrees up toward -X and +Z in the map; the sky turns it 70 degrees.
		Tests::SyntheticSun sun;
		sun.Direction = glm::normalize(glm::vec3(-0.6f, 0.58f, 0.55f));
		sun.RadiusDegrees = 1.0f;
		constexpr uint32_t c_Width = 1024;
		constexpr uint32_t c_Height = 512;
		REQUIRE(FileSystem::WriteBytes(root / "Sky.hdr", Tests::EncodeSyntheticSky(c_Width, c_Height, Tests::MakeSyntheticSky(c_Width, c_Height, sun))));
		const std::string map = harness.Run("asset.import", { { "file", FileSystem::ToUTF8(root / "Sky.hdr") }, { "directory", "Textures" } })["asset"]
			.get<std::string>();
		const std::string sky = harness.Run("entity.create", { { "name", "Sky" },
			{ "components", { { "SkyLight", { { "EnvironmentMap", map }, { "Rotation", 70.0 }, { "Intensity", 2.0 } } } } } })["id"].get<std::string>();
		const std::string wall = harness.Run("entity.create", { { "name", "Wall" } })["id"].get<std::string>();
		const Ref<Scene> scene = harness.Context.GetEditScene();

		// Refused for entities without the components and while playing, without a trace.
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		for (const char* parameter : { "sky", "light" })
		{
			CAPTURE(parameter);
			const EditorCommandResult wrong = harness.RunFrames("lighting.extractSun", { { parameter, wall } });
			CHECK_FALSE(wrong.Success);
			CHECK(wrong.ErrorKind == EditorCommandError::InvalidParameters);
		}
		harness.RunFrames("play.start", { { "build", false } });
		const EditorCommandResult playing = harness.RunFrames("lighting.extractSun", nlohmann::json::object());
		CHECK_FALSE(playing.Success);
		CHECK(playing.Error.find("Stop playing") != std::string::npos);
		harness.Run("play.stop");
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps);

		// Without a directional light it makes a "Sun", in one step, after reading the map in the background.
		int frames = 0;
		const EditorCommandResult extracted = harness.RunFrames("lighting.extractSun", nlohmann::json::object(), &frames);
		INFO(extracted.Error);
		REQUIRE(extracted.Success);
		CHECK(frames >= 1);
		CHECK(extracted.Value["created"] == true);
		CHECK(extracted.Value["changed"] == true);
		CHECK(extracted.Value["clipped"] == false);
		CHECK(extracted.Value["map"] == map);
		CHECK_FALSE(extracted.Value.contains("warning"));
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		const Entity light = scene->GetEntityByUUID(*UUIDFromJson(extracted.Value["light"]));
		REQUIRE(light);
		CHECK(light.GetName() == "Sun");
		const DirectionalLightComponent& component = light.GetComponent<DirectionalLightComponent>();
		// The disk's illuminance times the sky's Intensity (the file keeps each texel within about 1%), in the sun's color.
		CHECK(component.Intensity == doctest::Approx(2.0 * Tests::SyntheticSunIlluminance(sun)).epsilon(0.02));
		CHECK(component.Color.r == doctest::Approx(1.0f));
		CHECK(component.Color.b == doctest::Approx(sun.Color.b).epsilon(0.02));
		// It shines along its -Z axis, away from the sun the result names.
		const glm::vec3 toward = -glm::normalize(glm::vec3(scene->GetWorldTransform(light) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
		const glm::vec3 reported(extracted.Value["direction"][0].get<float>(), extracted.Value["direction"][1].get<float>(),
			extracted.Value["direction"][2].get<float>());
		CHECK(glm::dot(toward, reported) > 0.99999f);
		// Again: the light already is the sun, so nothing changes and no step is recorded.
		const EditorCommandResult again = harness.RunFrames("lighting.extractSun", nlohmann::json::object());
		INFO(again.Error);
		REQUIRE(again.Success);
		CHECK(again.Value["light"] == extracted.Value["light"]);
		CHECK(again.Value["created"] == false);
		CHECK(again.Value["changed"] == false);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);

		// Where the sky shows the sun: a capture looking that way has the disk's saturated pixels around its center.
		harness.Run("camera.set", { { "position", { 0.0, 0.0, 0.0 } }, { "target", { toward.x * 10.0f, toward.y * 10.0f, toward.z * 10.0f } }, { "fov", 20.0 } });
		constexpr int c_Size = 256;
		nlohmann::json capture;
		for (int attempt = 0; attempt < 100; attempt++)
		{
			const EditorCommandResult result = harness.RunFrames("viewport.capture", { { "width", c_Size }, { "height", c_Size } });
			INFO(result.Error);
			REQUIRE(result.Success);
			capture = result.Value;
			if (capture["pendingAssets"] == 0)
				break;
		}
		REQUIRE(capture["pendingAssets"] == 0);
		const std::optional<std::vector<uint8_t>> png = Base64::Decode(capture["Image"]["Data"].get<std::string>());
		REQUIRE(png);
		int width = 0;
		int height = 0;
		int channels = 0;
		stbi_uc* pixels = stbi_load_from_memory(png->data(), static_cast<int>(png->size()), &width, &height, &channels, 4);
		REQUIRE(pixels != nullptr);
		REQUIRE(width == c_Size);
		REQUIRE(height == c_Size);
		glm::dvec2 sum(0.0);
		int saturated = 0;
		for (int y = 0; y < height; y++)
		{
			for (int x = 0; x < width; x++)
			{
				const stbi_uc* pixel = pixels + (static_cast<size_t>(y) * width + x) * 4;
				if (std::min({ pixel[0], pixel[1], pixel[2] }) >= 250)
				{
					sum += glm::dvec2(x + 0.5, y + 0.5);
					saturated++;
				}
			}
		}
		stbi_image_free(pixels);
		REQUIRE(saturated > 0);
		const glm::dvec2 center = sum / static_cast<double>(saturated);
		CAPTURE(center);
		CAPTURE(saturated);
		// 20 degrees over 256 pixels: 3 pixels are a quarter of a degree.
		CHECK(std::abs(center.x - c_Size * 0.5) < 3.0);
		CHECK(std::abs(center.y - c_Size * 0.5) < 3.0);

		// Undo takes the new light away; with a light it writes that one, keeping its position.
		harness.Run("edit.undo");
		CHECK_FALSE(scene->GetEntityByUUID(*UUIDFromJson(extracted.Value["light"])));
		const std::string lamp = harness.Run("entity.create", { { "name", "Key Light" },
			{ "components", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } } } }, { "DirectionalLight", { { "Intensity", 5.0 } } } } } })["id"].get<std::string>();
		const EditorCommandResult into = harness.RunFrames("lighting.extractSun", { { "sky", sky } });
		INFO(into.Error);
		REQUIRE(into.Success);
		CHECK(into.Value["created"] == false);
		CHECK(into.Value["light"] == lamp);
		const Entity key = scene->GetEntityByUUID(*UUIDFromJson(lamp));
		CHECK(glm::vec3(scene->GetWorldTransform(key)[3]) == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(key.GetComponent<DirectionalLightComponent>().Intensity == doctest::Approx(component.Intensity).epsilon(0.001));

		// Under a turned, unevenly scaled parent only the rotation changes, and the light still comes from the sun.
		const std::string rig = harness.Run("entity.create", { { "name", "Rig" },
			{ "components", { { "Transform", { { "Rotation", { 0.258819, 0.0, 0.0, 0.9659258 } }, { "Scale", { 2.0, 1.0, 0.5 } } } } } } })["id"].get<std::string>();
		const std::string child = harness.Run("entity.create", { { "name", "Rig Light" }, { "parent", rig },
			{ "components", { { "Transform", { { "Translation", { 0.5, 0.25, 0.0 } }, { "Scale", { 1.0, 3.0, 1.0 } } } }, { "DirectionalLight", nlohmann::json::object() } } } })["id"]
			.get<std::string>();
		const EditorCommandResult rigged = harness.RunFrames("lighting.extractSun", { { "light", child } });
		INFO(rigged.Error);
		REQUIRE(rigged.Success);
		const Entity rigLight = scene->GetEntityByUUID(*UUIDFromJson(child));
		const TransformComponent& local = rigLight.GetComponent<TransformComponent>();
		CHECK(local.Translation == glm::vec3(0.5f, 0.25f, 0.0f));
		CHECK(local.Scale == glm::vec3(1.0f, 3.0f, 1.0f));
		const glm::vec3 shines = glm::normalize(glm::vec3(scene->GetWorldTransform(rigLight) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
		CHECK(glm::dot(shines, -toward) > 0.99999f);

		// A light mirrored along its own Z axis (a negative Z scale) still shines away from the sun: the renderer takes the -Z
		// axis of its world matrix, which the scale turns around.
		const std::string mirrored = harness.Run("entity.create", { { "name", "Mirrored Light" },
			{ "components", { { "Transform", { { "Scale", { 1.0, 1.0, -2.0 } } } }, { "DirectionalLight", nlohmann::json::object() } } } })["id"]
			.get<std::string>();
		const EditorCommandResult flipped = harness.RunFrames("lighting.extractSun", { { "light", mirrored } });
		INFO(flipped.Error);
		REQUIRE(flipped.Success);
		const Entity mirroredLight = scene->GetEntityByUUID(*UUIDFromJson(mirrored));
		CHECK(mirroredLight.GetComponent<TransformComponent>().Scale == glm::vec3(1.0f, 1.0f, -2.0f));
		const glm::vec3 mirroredShines = glm::normalize(glm::vec3(scene->GetWorldTransform(mirroredLight) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
		CHECK(glm::dot(mirroredShines, -toward) > 0.99999f);

		// A light flattened along Z shines nowhere (the renderer skips it): asked for, it is refused without a step; brightest of
		// all, it is passed over for the light the renderer uses.
		const std::string flat = harness.Run("entity.create", { { "name", "Flat Light" },
			{ "components", { { "Transform", { { "Scale", { 1.0, 1.0, 0.0 } } } }, { "DirectionalLight", { { "Intensity", 1000.0 } } } } } })["id"]
			.get<std::string>();
		const size_t beforeFlat = harness.Context.GetUndoStack().GetPosition();
		const EditorCommandResult flattened = harness.RunFrames("lighting.extractSun", { { "light", flat } });
		CHECK_FALSE(flattened.Success);
		CHECK(flattened.Error.find("scale") != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetPosition() == beforeFlat);
		const EditorCommandResult brightest = harness.RunFrames("lighting.extractSun", nlohmann::json::object());
		INFO(brightest.Error);
		REQUIRE(brightest.Success);
		CHECK(brightest.Value["light"] != flat);
		CHECK(scene->GetEntityByUUID(*UUIDFromJson(flat)).GetComponent<DirectionalLightComponent>().Intensity == 1000.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("lighting.extractSun refuses skies without a map's sun and reports a clipped one")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("GPUEditorExtractSunRefusals");
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
		const auto import = [&](const std::string& name, const std::vector<float>& rgba, uint32_t width, uint32_t height)
		{
			REQUIRE(FileSystem::WriteBytes(root / FileSystem::FromUTF8(name), Tests::EncodeSyntheticSky(width, height, rgba)));
			return harness.Run("asset.import", { { "file", FileSystem::ToUTF8(root / FileSystem::FromUTF8(name)) }, { "directory", "Textures" } })["asset"]
				.get<std::string>();
		};

		// No sky at all, a procedural one, a map without a sun.
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const EditorCommandResult noSky = harness.RunFrames("lighting.extractSun", nlohmann::json::object());
		CHECK_FALSE(noSky.Success);
		CHECK(noSky.Error.find("no active sky light") != std::string::npos);
		const std::string sky = harness.Run("entity.create", { { "name", "Sky" }, { "components", { { "SkyLight", { { "Source", "Procedural" } } } } } })["id"]
			.get<std::string>();
		const EditorCommandResult procedural = harness.RunFrames("lighting.extractSun", nlohmann::json::object());
		CHECK_FALSE(procedural.Success);
		CHECK(procedural.Error.find("procedural") != std::string::npos);
		const std::string overcast = import("Overcast.hdr", std::vector<float>(static_cast<size_t>(64) * 32 * 4, 1.0f), 64, 32);
		harness.Run("component.set", { { "entity", sky }, { "component", "SkyLight" }, { "values", { { "Source", "EnvironmentMap" }, { "EnvironmentMap", overcast } } } });
		const size_t afterSky = harness.Context.GetUndoStack().GetPosition();
		CHECK(afterSky == steps + 2);
		const EditorCommandResult noSun = harness.RunFrames("lighting.extractSun", nlohmann::json::object());
		CHECK_FALSE(noSun.Success);
		CHECK(noSun.Error.find("has no sun to extract") != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetPosition() == afterSky);

		// A clipped sun is extracted with a warning: its light is a lower bound.
		Tests::SyntheticSun sun;
		sun.ClipAt = 0.2f * sun.Radiance;
		sun.RadiusDegrees = 1.2f;
		const std::string clipped = import("Clipped.hdr", Tests::MakeSyntheticSky(512, 256, sun), 512, 256);
		harness.Run("component.set", { { "entity", sky }, { "component", "SkyLight" }, { "values", { { "EnvironmentMap", clipped } } } });
		const EditorCommandResult result = harness.RunFrames("lighting.extractSun", nlohmann::json::object());
		INFO(result.Error);
		REQUIRE(result.Success);
		CHECK(result.Value["clipped"] == true);
		CHECK(result.Value["warning"].get<std::string>().find("clipped") != std::string::npos);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Basic 3D template's sun lights flat ground at least five times as much as its sky")
	{
		// The template's Clear preset: the physical atmosphere and a 120,000 lux sun 40 degrees up, measured by the luminance
		// view's statistics (Strata 0.6.0's template, a 3 lux sun under the procedural sky, gave 2.4).
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Scene scene;
		REQUIRE(ProjectTemplates::Populate(ProjectTemplates::c_Basic3D, scene));
		SceneRendererSpecification specification;
		specification.TextureStreaming = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(64, 64);
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::Luminance;
		SceneCamera camera;
		camera.View = glm::lookAt(glm::vec3(0.0f, 2.0f, 6.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(60.0f), 1.0f, 0.1f, 1000.0f);
		camera.Position = glm::vec3(0.0f, 2.0f, 6.0f);
		camera.Near = 0.1f;
		camera.Far = 1000.0f;
		camera.VerticalFOV = glm::radians(60.0f);
		// The atmosphere's environment is made over a few frames: statistics of a frame drawn with it are read.
		uint64_t environmentFrame = 0;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (std::chrono::steady_clock::now() < deadline)
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			renderer.ResolveGPUStats(true);
			if (environmentFrame == 0 && renderer.GetStats().EnvironmentLighting && !renderer.GetStats().EnvironmentRefreshPending)
				environmentFrame = renderer.GetRenderCount();
			if (environmentFrame != 0 && renderer.GetLightingViewStats() && renderer.GetLightingViewStats()->Render > environmentFrame)
				break;
		}
		REQUIRE(renderer.GetLightingViewStats());
		const LightingViewStats& stats = *renderer.GetLightingViewStats();
		CAPTURE(stats.SunIlluminance);
		CAPTURE(stats.SkyIlluminance);
		// The air dims the sun on its way down; the ground still gets most of it.
		CHECK(stats.SunIlluminance < 120000.0f * std::sin(glm::radians(40.0f)));
		CHECK(stats.SunIlluminance > 40000.0f);
		CHECK(stats.SunToSkyRatio >= 5.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A bake under the atmosphere draws no sun disk into its capture")
	{
		// The atmosphere's background draws the sun's disk, about 1e9 nits for the look-dev scene's 100,000 lux sun. In a capture
		// it would light surfaces again from the probe, unshadowed and box-projected to the wrong place, while the directional
		// light already lights them with its shadow: bakes draw no disk (SceneRenderOptions::ProbeCapture). The brightest sky
		// near a sun 30 degrees up is of the order of 1e5 nits.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("GPUEditorBakeSunDisk") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		harness.Run("entity.create", { { "name", "Sky" }, { "components", { { "SkyLight", { { "Source", "Atmosphere" } } } } } });
		harness.Run("entity.create", { { "name", "Sun" }, { "components", { { "Transform", { { "Rotation", { -30, 30, 0 } } } },
			{ "DirectionalLight", { { "Intensity", 100000 } } } } } });
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" }, { "components", {
			{ "Transform", { { "Translation", { 0, 2, 0 } } } }, { "ReflectionProbe", { { "Extents", { 5, 5, 5 } } } } } } })["id"].get<std::string>();
		harness.Run("scene.saveAs", { { "path", "Scenes/Open.stscene" } });
		const nlohmann::json bake = harness.Bake();
		const std::filesystem::path file = harness.GetAssetPath(FindProbe(bake, probe)["path"].get<std::string>());
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(file);
		REQUIRE(bytes);
		int width = 0;
		int height = 0;
		int channels = 0;
		float* pixels = stbi_loadf_from_memory(bytes->data(), static_cast<int>(bytes->size()), &width, &height, &channels, 3);
		REQUIRE(pixels != nullptr);
		float brightest = 0.0f;
		for (size_t index = 0; index < static_cast<size_t>(width) * height * 3; index++)
			brightest = std::max(brightest, pixels[index]);
		stbi_image_free(pixels);
		CAPTURE(brightest);
		CHECK(brightest > 1000.0f); // The sky is there
		CHECK(brightest < 1e6f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Fit to Room and a bake until settled darken a sealed room's walls by at least three stops, in two undo steps")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		BuildSealedRoom(harness, "GPUEditorRoomFitBake");
		const float open = MeasureRoomWalls(harness);
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" }, { "components", {
			{ "Transform", { { "Translation", { -1.0, 1.0, 0.5 } } } }, { "ReflectionProbe", nlohmann::json::object() } } } })["id"].get<std::string>();
		// A second probe outdoors, baked in the same session.
		const std::string outdoors = harness.Run("entity.create", { { "name", "Outdoors" }, { "components", {
			{ "Transform", { { "Translation", { 9.0, 1.0, 0.0 } } } }, { "ReflectionProbe", { { "Extents", { 2, 2, 2 } } } } } } })["id"].get<std::string>();
		const std::string before = harness.GetCapture(probe);
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const nlohmann::json fit = harness.Run("lighting.fitProbe", { { "entity", probe } });
		// The faces at the walls' far sides (4.3 m out, the floor slab's underside, the ceiling's top) less a margin.
		CHECK(fit["extents"][0].get<float>() == doctest::Approx(4.3f - 0.012f).epsilon(0.002));
		CHECK(fit["extents"][1].get<float>() == doctest::Approx(1.8f - 0.012f).epsilon(0.002));
		CHECK(fit["blendDistance"].get<float>() == doctest::Approx(0.8f * 0.15f).epsilon(0.05));

		// From black captures (in memory), bake after bake until the light settles: only the last is written, one undo step.
		const size_t trashed = harness.CountFiles(harness.GetTrash());
		const nlohmann::json bake = harness.Bake({ { "entities", { probe, outdoors } }, { "untilSettled", true } });
		CheckSettled(bake);
		CHECK_FALSE(bake.contains("warning"));
		CHECK(FindProbe(bake, probe)["previous"].is_null());
		const std::string baked = FindProbe(bake, probe)["capture"].get<std::string>();
		const std::string bakedOutdoors = FindProbe(bake, outdoors)["capture"].get<std::string>();
		CHECK(harness.GetCapture(probe) == baked);
		CHECK(harness.GetCapture(outdoors) == bakedOutdoors);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 2);
		CHECK(harness.CountFiles(harness.GetAssetPath("Lighting/Room")) == 6); // Two captures, the room's light, and their .meta files
		// The room's light by place comes with its capture; the probe outdoors has none.
		const std::string light = harness.GetRoomLight(probe);
		CHECK(FindProbe(bake, probe)["roomLight"]["asset"] == light);
		CHECK(FindProbe(bake, probe)["roomLight"]["path"] == "Lighting/Room/" + probe + " light.hdr");
		CHECK(FindProbe(bake, outdoors)["roomLight"].is_null());
		CHECK(harness.GetRoomLight(outdoors) != light);
		CHECK(harness.CountFiles(harness.GetTrash()) == trashed);
		// The file holds the room's light, not its middle's everywhere: the wall across from the window gets a part of what a
		// surface in the middle that faces the window does; the floor by the window, in the sill's shade, less than the ceiling over it, which looks out at the ground.
		const std::filesystem::path lightFile = harness.GetAssetPath("Lighting/Room/" + probe + " light.hdr");
		const float west = ReadRoomLight(lightFile, glm::uvec3(0, 4, 8), 0) / ReadRoomLight(lightFile, std::nullopt, 0);
		const float floorByWindow = ReadRoomLight(lightFile, glm::uvec3(13, 0, 8), 2) / ReadRoomLight(lightFile, glm::uvec3(13, 7, 8), 3);
		CAPTURE(west);
		CAPTURE(floorByWindow);
		CHECK(west > 0.25f);
		CHECK(west < 0.45f);
		CHECK(floorByWindow > 0.25f);
		CHECK(floorByWindow < 0.45f);
		// And the view shows it: with the light by place taken away, the wall across from the window is lit like the middle.
		const auto measureSurfaces = [&harness]()
		{
			harness.Run("camera.set", { { "position", { 0.0, 1.5, 0.0 } }, { "target", { -4.0, 1.5, 0.0 } }, { "fov", 30.0 } });
			const float wall = MeasureView(harness);
			harness.Run("camera.set", { { "position", { 2.0, 0.5, 0.01 } }, { "target", { 2.0, 3.0, 0.0 } }, { "fov", 40.0 } });
			return glm::vec2(wall, MeasureView(harness));
		};
		const glm::vec2 byPlace = measureSurfaces();
		harness.Run("component.set", { { "entity", probe }, { "component", "ReflectionProbe" }, { "values", { { "RoomLight", nullptr } } } });
		const glm::vec2 byMiddle = measureSurfaces();
		harness.Run("edit.undo");
		CHECK(harness.GetRoomLight(probe) == light);
		CAPTURE(byPlace);
		CAPTURE(byMiddle);
		MESSAGE("Light by place: west wall over the middle ", west, ", the floor below the window over the ceiling ", floorByWindow, "; the west wall ",
			byPlace.x, " EV100 with, ", byMiddle.x, " without, the ceiling ", byPlace.y, " and ", byMiddle.y);
		// Measured: the wall 1.6 stops darker by place than by the middle, the ceiling 2.3 brighter.
		CHECK(byPlace.x < byMiddle.x - 1.2f);
		CHECK(byPlace.y > byMiddle.y + 1.8f);
		const float fitted = MeasureRoomWalls(harness);
		CAPTURE(open);
		CAPTURE(fitted);
		CHECK(fitted <= open - 3.0f);
		MESSAGE("Fitted probe: the walls' p50 ", open, " EV100 without, ", fitted, " with; ", bake["bakes"].get<int>(), " bakes, changes ",
			bake["changes"].dump());

		// Settled: one bake more (a bounce more) changes the walls by little.
		const nlohmann::json more = harness.Bake({ { "entities", { probe } } });
		const float again = MeasureRoomWalls(harness);
		CAPTURE(again);
		CHECK(std::abs(again - fitted) < 0.05f);
		// The earlier bake's two files wait for the scene's next save together.
		const std::string anotherLight = harness.GetRoomLight(probe);
		CHECK(anotherLight != light);
		CHECK(FindProbe(more, probe)["roomLight"]["asset"] == anotherLight);
		CHECK(FindProbe(more, probe)["previousBaked"] == true);
		CHECK(harness.CountFiles(harness.GetAssetPath("Lighting/Room")) == 10);
		harness.Save();
		CHECK_FALSE(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probe + " light.hdr")));
		CHECK(harness.CountFiles(harness.GetAssetPath("Lighting/Room")) == 6);
		harness.Run("edit.undo");
		CHECK(harness.GetCapture(probe) == baked);
		CHECK(harness.GetRoomLight(probe) == light);
		CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probe + " light.hdr")));
		// No room any more: a bake leaves it no light by place, the earlier bake's goes with its capture once saved.
		harness.Run("component.set", { { "entity", probe }, { "component", "ReflectionProbe" }, { "values", { { "Room", false } } } });
		const nlohmann::json unroomed = harness.Bake({ { "entities", { probe } } });
		CHECK(FindProbe(unroomed, probe)["roomLight"].is_null());
		CHECK(harness.GetRoomLight(probe) != light);
		harness.Save();
		CHECK_FALSE(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probe + " light.hdr")));
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK(harness.GetRoomLight(probe) == light);
		CHECK(FileSystem::Exists(harness.GetAssetPath("Lighting/Room/" + probe + " light.hdr")));

		// Undo takes the session back at once (the probes as before it, the files gone once saved), then the fit; redo brings them
		// back.
		harness.Run("edit.undo");
		CHECK(harness.GetCapture(probe) == before);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		harness.Save();
		CHECK(harness.CountFiles(harness.GetAssetPath("Lighting/Room")) == 0);
		harness.Run("edit.redo");
		CHECK(harness.GetCapture(probe) == baked);
		CHECK(harness.GetCapture(outdoors) == bakedOutdoors);
		CHECK(harness.GetRoomLight(probe) == light);
		CHECK(harness.CountFiles(harness.GetAssetPath("Lighting/Room")) == 6);
		harness.Run("edit.undo");
		harness.Run("edit.undo");
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A door set in a wall's thickness takes the fitted room's light, not the sky's")
	{
		// A 0.12 m door in the middle of the 0.3 m north wall's doorway: a face in the wall's middle left it half lit by the sky,
		// several stops brighter than the wall; with the faces at the walls' far sides it reads as the wall does.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		BuildSealedRoom(harness, "GPUEditorRoomDoor", true);
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" }, { "components", {
			{ "Transform", { { "Translation", { -1.0, 1.0, 0.5 } } } }, { "ReflectionProbe", nlohmann::json::object() } } } })["id"].get<std::string>();
		harness.Run("lighting.fitProbe", { { "entity", probe } });
		const nlohmann::json bake = harness.Bake({ { "entities", { probe } }, { "untilSettled", true } });
		CheckSettled(bake);
		// The door alone fills the view; then the wall beside it, from as far.
		harness.Run("camera.set", { { "position", { 0.0, 1.0, -2.5 } }, { "target", { 0.0, 1.0, -4.1 } }, { "fov", 20.0 } });
		const float door = MeasureView(harness);
		harness.Run("camera.set", { { "position", { 2.5, 1.0, -2.5 } }, { "target", { 2.5, 1.0, -4.0 } }, { "fov", 20.0 } });
		const float wall = MeasureView(harness);
		CAPTURE(door);
		CAPTURE(wall);
		CHECK(std::abs(door - wall) < 1.0f);
		MESSAGE("Door in the wall: ", door, " EV100, the wall beside it ", wall);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A bake until settled that is stopped changes nothing: the probe keeps its capture, no file is written or trashed")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		BuildSealedRoom(harness, "GPUEditorSettleStopped");
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" }, { "components", {
			{ "Transform", { { "Translation", { -1.0, 1.0, 0.5 } } } }, { "ReflectionProbe", nlohmann::json::object() } } } })["id"].get<std::string>();
		harness.Run("lighting.fitProbe", { { "entity", probe } });
		const nlohmann::json once = harness.Bake({ { "entities", { probe } } });
		const std::string capture = harness.GetCapture(probe);
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const size_t files = harness.CountFiles(harness.GetAssetPath("Lighting/Room"));
		const size_t trashed = harness.CountFiles(harness.GetTrash());

		// Play starts once the second bake is under way; the bake is refused for the same probe meanwhile.
		bool played = false;
		std::optional<EditorCommandResult> refused;
		const EditorCommandResult stopped = harness.RunFrames("lighting.bakeProbes", { { "entities", { probe } }, { "untilSettled", true } }, nullptr,
			[&]()
			{
				const std::optional<ProbeBake::BakeProgress> running = ProbeBake::FindRunningBake(*UUIDFromJson(probe));
				if (!refused && running)
					refused = harness.Commands.Execute(harness.Context, "lighting.bakeProbes", { { "entities", { probe } } });
				if (!played && running && running->Bake >= 2)
				{
					played = true;
					harness.Runner.Run(harness.Context, harness.Commands, "play.start", { { "build", false } }, [](const EditorCommandResult& result)
					{
						CHECK(result.Success);
					});
				}
			});
		REQUIRE(played);
		REQUIRE(refused);
		CHECK_FALSE(refused->Success);
		CHECK(refused->Error.find("is being baked already") != std::string::npos);
		CHECK_FALSE(stopped.Success);
		CHECK(stopped.Error.find("Play started") != std::string::npos);
		CHECK(stopped.Error.find("nothing was changed") != std::string::npos);
		harness.Run("play.stop");
		CHECK(harness.GetCapture(probe) == capture);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps);
		CHECK(harness.CountFiles(harness.GetAssetPath("Lighting/Room")) == files);
		CHECK(harness.CountFiles(harness.GetTrash()) == trashed);
		CHECK_FALSE(ProbeBake::FindRunningBake(*UUIDFromJson(probe)));
		CHECK(once["probes"].size() == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A bake until settled starts dark also after a sky-lit bake, and stops changing nothing when its probe is deleted")
	{
		// The session's first bake lights the probe's box with a black capture, never the probe's earlier one: started from a
		// capture baked before the fit (the sky's light in the room), the walls settle where a fresh probe's do.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness fresh;
		fresh.DeviceFrames = &gpu;
		BuildSealedRoom(fresh, "GPUEditorSettleFresh");
		const nlohmann::json added = fresh.Run("entity.create", { { "name", "Probe" }, { "components", {
			{ "Transform", { { "Translation", { -1.0, 1.0, 0.5 } } } }, { "ReflectionProbe", nlohmann::json::object() } } } });
		const std::string freshProbe = added["id"].get<std::string>();
		fresh.Run("lighting.fitProbe", { { "entity", freshProbe } });
		CheckSettled(fresh.Bake({ { "entities", { freshProbe } }, { "untilSettled", true } }));
		const float freshWalls = MeasureRoomWalls(fresh);

		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		BuildSealedRoom(harness, "GPUEditorSettleSkyLit");
		const std::string probe = harness.Run("entity.create", { { "name", "Probe" }, { "components", {
			{ "Transform", { { "Translation", { -1.0, 1.0, 0.5 } } } }, { "ReflectionProbe", nlohmann::json::object() } } } })["id"].get<std::string>();
		// Baked unfitted: its box reaches past the walls, so the sky lights them in its capture.
		const nlohmann::json skyLit = harness.Bake({ { "entities", { probe } } });
		const std::string skyCapture = harness.GetCapture(probe);
		const float skyWalls = MeasureRoomWalls(harness);
		harness.Run("lighting.fitProbe", { { "entity", probe } });
		const nlohmann::json settled = harness.Bake({ { "entities", { probe } }, { "untilSettled", true } });
		CheckSettled(settled);
		CHECK(FindProbe(settled, probe)["previous"] == skyCapture);
		const float walls = MeasureRoomWalls(harness);
		CAPTURE(freshWalls);
		CAPTURE(skyWalls);
		CAPTURE(walls);
		CHECK(std::abs(walls - freshWalls) < 0.1f);
		CHECK(walls <= skyWalls - 3.0f);
		CHECK(skyLit["probes"].size() == 1);

		// Deleted between the session's bakes: the session stops after the bakes it made and writes nothing; the probe's delete
		// is the only step.
		const std::string capture = harness.GetCapture(probe);
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		const size_t files = harness.CountFiles(harness.GetAssetPath("Lighting/Room"));
		const size_t trashed = harness.CountFiles(harness.GetTrash());
		bool deleted = false;
		const EditorCommandResult stopped = harness.RunFrames("lighting.bakeProbes", { { "entities", { probe } }, { "untilSettled", true } }, nullptr,
			[&]()
			{
				const std::optional<ProbeBake::BakeProgress> running = ProbeBake::FindRunningBake(*UUIDFromJson(probe));
				if (!deleted && running && running->Bake >= 2)
				{
					deleted = true;
					const EditorCommandResult result = harness.Commands.Execute(harness.Context, "entity.delete", { { "entities", { probe } } });
					CHECK(result.Success);
				}
			});
		REQUIRE(deleted);
		CHECK_FALSE(stopped.Success);
		CHECK(stopped.Error.find("The probes were deleted after") != std::string::npos);
		CHECK(stopped.Error.find("nothing was changed") != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 1);
		CHECK(harness.CountFiles(harness.GetAssetPath("Lighting/Room")) == files);
		CHECK(harness.CountFiles(harness.GetTrash()) == trashed);
		CHECK_FALSE(ProbeBake::FindRunningBake(*UUIDFromJson(probe)));
		harness.Run("edit.undo");
		CHECK(harness.GetCapture(probe) == capture);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("lighting.addRoomProbe makes, fits and bakes a probe until settled, in two undo steps")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		LightingGPUHarness harness;
		harness.DeviceFrames = &gpu;
		BuildSealedRoom(harness, "GPUEditorRoomProbe");
		const float open = MeasureRoomWalls(harness);

		// Shift+A > Room Probe: at the cursor a meter above the floor, fitted and baked until its light settles.
		const size_t steps = harness.Context.GetUndoStack().GetPosition();
		int frames = 0;
		const EditorCommandResult added = harness.RunFrames("lighting.addRoomProbe", { { "position", { -1.0, 1.0, 0.5 } } }, &frames);
		INFO(added.Error);
		REQUIRE(added.Success);
		CHECK(frames >= 2);
		const std::string probe = added.Value["entity"].get<std::string>();
		CHECK(added.Value["fit"]["extents"][0].get<float>() == doctest::Approx(4.3f - 0.012f).epsilon(0.002));
		const nlohmann::json& bake = added.Value["bake"];
		CheckSettled(bake);
		const std::string baked = FindProbe(bake, probe)["capture"].get<std::string>();
		CHECK(harness.GetCapture(probe) == baked);
		// The creation with its fit, then the bakes.
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps + 2);
		CHECK(MeasureRoomWalls(harness) <= open - 3.0f);

		harness.Run("edit.undo");
		CHECK(harness.GetCapture(probe) != baked);
		harness.Save();
		CHECK(harness.CountFiles(harness.GetAssetPath("Lighting/Room")) == 0);
		harness.Run("edit.undo");
		CHECK_FALSE(harness.Context.GetEditScene()->GetEntityByUUID(*UUIDFromJson(probe)));
		CHECK(harness.Context.GetUndoStack().GetPosition() == steps);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
