#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/PlacementPreview.h"
#include "Editor/ProjectThumbnail.h"
#include "Editor/SaveTestUtils.h"
#include "Editor/ViewportRenderer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "Panels/GameViewPanel.h"
#include "Panels/InspectorPanel.h"
#include "Panels/ViewportGizmoTool.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportToolbar.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/MeshTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "TestHelpers.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Base64.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/AccelerationStructures.h>
#include <Strata/Renderer/ImageWriter.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/MeshAccelerationStructures.h>
#include <Strata/Renderer/PipelineCache.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Runtime/GameGraphicsService.h>
#include <Strata/Scene/Components.h>

#include <imgui.h>
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	struct DecodedImage
	{
		int Width = 0;
		int Height = 0;
		std::vector<uint8_t> Pixels; // RGBA8

		glm::ivec4 At(int x, int y) const
		{
			const uint8_t* pixel = Pixels.data() + (static_cast<size_t>(y) * Width + x) * 4;
			return glm::ivec4(pixel[0], pixel[1], pixel[2], pixel[3]);
		}
	};

	DecodedImage DecodePNG(const std::vector<uint8_t>& png)
	{
		DecodedImage image;
		int channels = 0;
		stbi_uc* pixels = stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &image.Width, &image.Height, &channels, 4);
		REQUIRE(pixels);
		image.Pixels.assign(pixels, pixels + static_cast<size_t>(image.Width) * image.Height * 4);
		stbi_image_free(pixels);
		return image;
	}

	struct LumaStats
	{
		double Mean = 0.0;
		double StandardDeviation = 0.0;
	};

	// Luma of display values (Rec. 709 weights on the sRGB-encoded channels, 0..255).
	double GetLuma(const glm::ivec4& pixel)
	{
		return 0.2126 * pixel.r + 0.7152 * pixel.g + 0.0722 * pixel.b;
	}

	LumaStats MeasureLuma(const DecodedImage& image)
	{
		double sum = 0.0;
		double squares = 0.0;
		for (int y = 0; y < image.Height; y++)
		{
			for (int x = 0; x < image.Width; x++)
			{
				const double luma = GetLuma(image.At(x, y));
				sum += luma;
				squares += luma * luma;
			}
		}
		const double count = static_cast<double>(image.Width) * static_cast<double>(image.Height);
		LumaStats stats;
		stats.Mean = sum / count;
		stats.StandardDeviation = std::sqrt(std::max(squares / count - stats.Mean * stats.Mean, 0.0));
		return stats;
	}

	// Mean luma of the 7x7 pixels around where a world point appears.
	double MeanLumaAround(const DecodedImage& image, const SceneCamera& camera, const glm::vec3& point)
	{
		const glm::vec4 clip = camera.Projection * camera.View * glm::vec4(point, 1.0f);
		REQUIRE(clip.w > 0.0f);
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		const int centerX = static_cast<int>((ndc.x * 0.5f + 0.5f) * static_cast<float>(image.Width));
		const int centerY = static_cast<int>((0.5f - ndc.y * 0.5f) * static_cast<float>(image.Height));
		REQUIRE(centerX >= 3);
		REQUIRE(centerY >= 3);
		REQUIRE(centerX + 3 < image.Width);
		REQUIRE(centerY + 3 < image.Height);
		double sum = 0.0;
		for (int y = centerY - 3; y <= centerY + 3; y++)
		{
			for (int x = centerX - 3; x <= centerX + 3; x++)
				sum += GetLuma(image.At(x, y));
		}
		return sum / 49.0;
	}

	// The active scene rendered by a scene renderer of its own with the default options: what the scene shows without
	// any editor view settings.
	DecodedImage RenderDirectly(EditorContext& context, const SceneCamera& camera, int width, int height)
	{
		SceneRenderer renderer;
		renderer.SetViewportSize(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
		REQUIRE(renderer.Render(*context.GetActiveScene(), camera));
		ReadbackImage readback;
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), readback));
		REQUIRE(readback.BytesPerPixel == 4);
		DecodedImage image;
		image.Width = static_cast<int>(readback.Width);
		image.Height = static_cast<int>(readback.Height);
		image.Pixels = std::move(readback.Pixels); // Tightly packed RGBA8 rows, like a decoded PNG
		// Captures are encoded opaque (ImageWriter::EncodePNG).
		for (size_t index = 3; index < image.Pixels.size(); index += 4)
			image.Pixels[index] = 255;
		return image;
	}

	struct ViewportGPUHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		EditorCommandRunner Runner;
		// When set, RunFrames runs device frames around the editor's frames, as the application does: the GPU's work of each
		// frame is retired before frames in flight run out (a capture that renders on many frames needs it).
		Tests::GPUContext* DeviceFrames = nullptr;

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			return result.Value;
		}

		// Runs a command through the runner, one editor frame at a time (the context's update, then the runner's, as in the
		// editor), until it completes.
		EditorCommandResult RunFrames(std::string_view name, const nlohmann::json& parameters, int* outFrames = nullptr)
		{
			// Shared with the completion, which may outlive this call if the command never finishes.
			auto completed = std::make_shared<std::optional<EditorCommandResult>>();
			const bool pending = Runner.Run(Context, Commands, name, parameters, [completed](const EditorCommandResult& result) { *completed = result; });
			int frames = 0;
			for (; !*completed && frames < 20000; frames++)
			{
				if (DeviceFrames)
				{
					REQUIRE(DeviceFrames->GetDevice().BeginFrame());
					Renderer::BeginFrame();
				}
				Context.Update(Timestep(1.0f / 60.0f));
				Runner.Update(Context);
				if (DeviceFrames)
					DeviceFrames->GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			REQUIRE(*completed);
			if (outFrames)
				*outFrames = pending ? frames : 0;
			return **completed;
		}

		// Editor frames inside device frames (DeviceFrames) until `done`, `beforeFrame` before each; false when a minute and a half
		// was not enough, half as long again as a capture's samples may take.
		bool RunDeviceFramesUntil(const std::function<bool()>& done, const std::function<void()>& beforeFrame = {})
		{
			REQUIRE(DeviceFrames);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
			while (!done())
			{
				if (std::chrono::steady_clock::now() > deadline)
					return false;
				if (beforeFrame)
					beforeFrame();
				REQUIRE(DeviceFrames->GetDevice().BeginFrame());
				Renderer::BeginFrame();
				Context.Update(Timestep(1.0f / 60.0f));
				Runner.Update(Context);
				DeviceFrames->GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return true;
		}

		DecodedImage Capture(const nlohmann::json& parameters, nlohmann::json* outResult = nullptr)
		{
			int frames = 0;
			const EditorCommandResult result = RunFrames("viewport.capture", parameters, &frames);
			INFO(result.Error);
			REQUIRE(result.Success);
			CHECK(frames >= 1); // Rendered on a later frame, never inside the command
			const nlohmann::json& image = result.Value["Image"];
			CHECK(image["MimeType"] == "image/png");
			const std::optional<std::vector<uint8_t>> png = Base64::Decode(image["Data"].get<std::string>());
			REQUIRE(png);
			if (outResult)
				*outResult = result.Value;
			DecodedImage decoded = DecodePNG(*png);
			CHECK(result.Value["width"] == decoded.Width);
			CHECK(result.Value["height"] == decoded.Height);
			return decoded;
		}

		// Captures until no asset is loading any more: assets start loading when a render first needs them and finish in the
		// context's update, as in the editor's frames (a project's materials, e.g. a template's ground).
		DecodedImage CaptureLoaded(const nlohmann::json& parameters, nlohmann::json* outResult = nullptr)
		{
			nlohmann::json result;
			DecodedImage image = Capture(parameters, &result);
			for (int attempt = 0; attempt < 100 && result["pendingAssets"] != 0; attempt++)
			{
				Context.Update(Timestep(1.0f / 60.0f));
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
				image = Capture(parameters, &result);
			}
			CHECK(result["pendingAssets"] == 0);
			if (outResult)
				*outResult = result;
			return image;
		}

		void AddScene()
		{
			// Plain output, so colors can be compared: no automatic exposure, tone curve, vignette or anti-aliasing.
			Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", false },
				{ "Vignette", 0.0 }, { "Bloom", false }, { "AmbientOcclusion", false }, { "AntiAliasing", false } } } } } });
			Run("entity.create", { { "name", "Sun" }, { "components", { { "DirectionalLight", { { "Intensity", 3.0 } } } } } });
			Run("entity.create", { { "name", "Cube" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
			Run("camera.set", { { "position", { 0, 0, 4 } }, { "target", { 0, 0, 0 } } });
		}

		// The edited scene's Post Process components ask for no global illumination (their bounces settle over
		// GISettleFrames frames, which captures wait for).
		void TurnOffGlobalIllumination()
		{
			std::vector<UUID> volumes;
			Scene& scene = *Context.GetEditScene();
			for (const entt::entity handle : scene.GetRegistry().view<PostProcessComponent>())
			{
				if (scene.GetRegistry().get<PostProcessComponent>(handle).GlobalIllumination)
					volumes.push_back(Entity(handle, &scene).GetUUID());
			}
			for (const UUID volume : volumes)
				Run("component.set", { { "entity", UUIDToJson(volume) }, { "component", "PostProcess" }, { "values", { { "GlobalIllumination", false } } } });
			CHECK_FALSE(volumes.empty());
		}

		int CountDifferences(const DecodedImage& a, const DecodedImage& b)
		{
			REQUIRE(a.Width == b.Width);
			REQUIRE(a.Height == b.Height);
			int differences = 0;
			for (int y = 0; y < a.Height; y++)
			{
				for (int x = 0; x < a.Width; x++)
					differences += glm::any(glm::greaterThan(glm::abs(a.At(x, y) - b.At(x, y)), glm::ivec4(8))) ? 1 : 0;
			}
			return differences;
		}
	};

	// Makes AddScene's a black night: no sun, a floor, and a lamp over it that casts shadows.
	void AddNightWithLamp(ViewportGPUHarness& harness)
	{
		harness.Run("entity.delete", { { "entities", { UUIDToJson(harness.Context.GetActiveScene()->FindEntityByName("Sun").GetUUID()) } } });
		harness.Run("entity.create", { { "name", "Sky" }, { "components", { { "SkyLight", { { "AmbientColor", { 0, 0, 0 } } } } } } });
		harness.Run("entity.create", { { "name", "Floor" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } },
			{ "Transform", { { "Translation", { 0, -0.5, 0 } }, { "Scale", { 40, 1, 40 } } } } } } });
		harness.Run("entity.create", { { "name", "Lamp" }, { "components", { { "PointLight", { { "Intensity", 300.0 }, { "Range", 20.0 }, { "CastShadows", true } } },
			{ "Transform", { { "Translation", { 0.5, 3.0, 2.0 } } } } } } });
	}

}

TEST_SUITE("GPU.Editor.Viewport")
{
	TEST_CASE("viewport.capture renders on a later frame and returns and saves a PNG")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		const std::filesystem::path path = Tests::CreateTemporaryDirectory("ViewportCapture") / "Shots" / "Capture.png";

		nlohmann::json result;
		const DecodedImage image = harness.Capture({ { "width", 64 }, { "height", 48 }, { "path", FileSystem::ToUTF8(path) } }, &result);
		CHECK(image.Width == 64);
		CHECK(image.Height == 48);
		CHECK(result["camera"] == "editor");
		CHECK(result["overlays"] == true);
		CHECK(result["pendingAssets"] == 0);
		CHECK(result["pendingTextGlyphs"] == 0);
		CHECK_FALSE(result.contains("notice"));
		CHECK(FileSystem::FromUTF8(result["path"].get<std::string>()) == path);
		// Nothing was left pending: the picture is complete.
		CHECK(result["screenSpaceReflectionsPending"] == false);
		CHECK(result["incomplete"] == nlohmann::json::array());
		CHECK(result["complete"] == true);

		// The lit cube fills the center; the corners show the dark clear color.
		const glm::ivec4 center = image.At(32, 24);
		const glm::ivec4 corner = image.At(1, 1);
		CHECK(center.r > 100);
		CHECK(corner.r < 40);
		CHECK(center.a == 255);

		// The saved file holds the same image.
		const std::optional<std::vector<uint8_t>> saved = FileSystem::ReadBytes(path);
		REQUIRE(saved);
		CHECK(*Base64::Decode(result["Image"]["Data"].get<std::string>()) == *saved);

		// Captures do not keep their render targets.
		ViewportRenderer* captureRenderer = harness.Context.GetViewport().GetCaptureRenderer();
		REQUIRE(captureRenderer);
		CHECK(captureRenderer->GetSize() == glm::uvec2(0, 0));
		CHECK(captureRenderer->GetOutputTexture() == nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture reports what its frame drew, with the GPU's time per stage, and editor.perf the viewport's frame")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu; // The renderer's frames resolve the GPU's times
		harness.AddScene();

		nlohmann::json result;
		harness.CaptureLoaded({ { "width", 64 }, { "height", 48 } }, &result);
		REQUIRE(result.contains("renderStats"));
		const nlohmann::json& stats = result["renderStats"];
		INFO(stats.dump(1));
		for (const char* key : { "gpuDriven", "gpuCulled", "drawCommands", "draws", "opaqueDraws", "shadowDraws", "instances", "shadowCasters", "triangles", "visibleProxies",
			"occludedProxies", "occludedCasters", "occludedCasterTriangles", "cachedCascades", "culledProxies", "instancesPerLod", "lights", "areaLights", "areaLightShading", "areaShadowMasks", "areaShadowTiles",
			"droppedLights", "transientLights", "transientLightsDropped", "materials", "pendingAssets",
			"extractMs", "sortMs", "proxyUpdates",
			"instanceBytesUploaded", "deferredInstanceBytes", "geometryPool", "rayTracing", "gpuMs", "gpuStatsFrame" })
		{
			CAPTURE(key);
			CHECK(stats.contains(key));
		}
		// The cube, drawn in the prepass and the forward pass, and into the sun's shadow cascades: on the GPU-driven path, the
		// GPU culled it.
		CHECK(stats["gpuCulled"] == stats["gpuDriven"]);
		CHECK(stats["instances"] == 1);
		CHECK(stats["opaqueDraws"] == 1);
		CHECK(stats["drawCommands"].get<uint32_t>() >= 2);
		CHECK(stats["triangles"] == 12);
		CHECK(stats["lights"] == 1);
		CHECK(stats["areaLights"] == 0);
		CHECK(stats["areaLightShading"] == false);
		CHECK(stats["areaShadowMasks"] == 0);
		CHECK(stats["areaShadowTiles"] == 0);
		CHECK(stats["instancesPerLod"].size() == SceneRendererStats::c_LODStatCount);
		// The meshes' geometry lives in the renderer's pool.
		REQUIRE(stats["geometryPool"].is_object());
		CHECK(stats["geometryPool"]["usedMB"].get<double>() > 0.0);
		CHECK(stats["geometryPool"]["capacityMB"].get<double>() >= stats["geometryPool"]["usedMB"].get<double>());
		CHECK(stats["geometryPool"]["allocations"].get<uint32_t>() >= 1);
		// Whether the device traces rays, or why not; what the frame drew needed no structures.
		const nlohmann::json& rayTracing = stats["rayTracing"];
		REQUIRE(rayTracing.is_object());
		CHECK(rayTracing["available"] == Renderer::GetGraphicsDevice().GetInfo().SupportsRayQuery);
		if (rayTracing["available"] == true)
			CHECK(rayTracing["unavailable"].is_null());
		else
			CHECK(rayTracing["unavailable"] == Renderer::GetGraphicsDevice().GetInfo().RayQueryUnavailable);
		for (const char* key : { "inUse", "structures", "compacted", "characters", "waiting", "failed", "triangles", "memoryMB", "heldMB", "scratchMB", "builds", "compactions",
				"builtTriangles" })
		{
			CAPTURE(key);
			CHECK(rayTracing.contains(key));
		}
		if (Renderer::GetGPUProfiler().IsEnabled())
		{
			// The captured frame's own GPU time.
			CHECK(stats["gpuStatsFrame"].is_number_unsigned());
			const nlohmann::json& gpuMs = stats["gpuMs"];
			REQUIRE(gpuMs.contains("GPU.Opaque"));
			CHECK(gpuMs["GPU.Opaque"].get<float>() > 0.0f);
			CHECK(gpuMs["GPU.Prepass"].get<float>() > 0.0f);
			CHECK(gpuMs.contains("GPU.Overlays")); // The editor's overlays and the copy
		}

		// editor.perf: the viewport panel's frame, once it rendered one.
		CHECK(harness.Run("editor.perf")["renderStats"].is_null());
		ViewportRenderer* viewport = harness.Context.GetViewport().GetView(1).GetRenderer();
		REQUIRE(viewport);
		const std::optional<ViewportView> view = ResolveViewportView(harness.Context, ViewportCameraSource::Editor, 4.0f / 3.0f);
		REQUIRE(view);
		REQUIRE(viewport->Render(harness.Context, glm::uvec2(64, 48), *view, harness.Context.GetViewport().GetSettings(), true, RendererQuality::GetProjectQuality()));
		// The GPU-driven path's counts are known once the GPU ran the frame's culling.
		viewport->GetSceneRenderer().ResolveGPUStats(true);
		const nlohmann::json perf = harness.Run("editor.perf");
		REQUIRE(perf["renderStats"].is_object());
		CHECK(perf["renderStats"]["instances"] == 1);
		CHECK(perf.contains("gpu"));

		// The statistics over the image end with ray tracing: why there is none, or that it is ready.
		const auto hasLine = [&](const std::string& expected)
		{
			const std::vector<std::string> lines = ViewportToolbar::FormatStats(*viewport, *view, EditorFrameStats());
			return std::find(lines.begin(), lines.end(), expected) != lines.end();
		};
		AccelerationStructures* structures = Renderer::GetAccelerationStructures();
		if (!structures)
		{
			CHECK(hasLine(Renderer::GetGraphicsDevice().GetInfo().RayQueryUnavailable));
			CHECK(gpu.GetNewErrorCount() == 0);
			return;
		}
		// Once something asks for the cube's structure, the command and the line say what the structures take.
		const Ref<Mesh> cube = harness.Context.GetActiveScene()->GetAssetManager()->GetAsset<Mesh>(BuiltinAssets::CubeMesh);
		REQUIRE(cube);
		REQUIRE(Tests::RunFramesUntil(gpu, [&]()
		{
			const uint64_t address = Renderer::GetMeshAccelerationStructures()->Request(cube, 0);
			return address != 0 && structures->GetStats().Waiting == 0 && structures->GetStats().Compacted == structures->GetStats().Structures;
		}));
		// One of what moves, as characters have.
		std::vector<AccelerationGeometry> geometries;
		REQUIRE(MeshAccelerationStructures::Describe(*cube, 0, *Renderer::GetGeometryPool(), geometries));
		const AccelerationStructureHandle character = structures->AddDynamic("Character");
		AccelerationStructures::DynamicBuild build { character, geometries };
		const nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
		commandList->open();
		structures->RecordDynamic(commandList, { &build, 1 });
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));
		REQUIRE(build.Done);
		const nlohmann::json used = harness.Run("editor.perf")["renderStats"]["rayTracing"];
		INFO(used.dump(1));
		const AccelerationStructureStats& expected = structures->GetStats();
		REQUIRE(expected.Structures > 0);
		CHECK(expected.HeldBytes > expected.StructureBytes);
		CHECK(used["inUse"] == true);
		CHECK(used["structures"] == expected.Structures);
		CHECK(used["compacted"] == expected.Compacted);
		CHECK(expected.Dynamic == 1);
		CHECK(used["characters"] == expected.Dynamic);
		CHECK(used["waiting"] == 0);
		CHECK(used["failed"] == 0);
		CHECK(used["triangles"] == expected.Triangles);
		CHECK(used["memoryMB"].get<double>() == doctest::Approx(static_cast<double>(expected.StructureBytes) / (1024.0 * 1024.0)));
		CHECK(used["heldMB"].get<double>() == doctest::Approx(static_cast<double>(expected.HeldBytes) / (1024.0 * 1024.0)));
		CHECK(used["scratchMB"].get<double>() == doctest::Approx(static_cast<double>(expected.ScratchBytes) / (1024.0 * 1024.0)));
		CHECK(hasLine(ViewportToolbar::FormatRayTracing("", true, expected)));
		structures->Remove(character);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture reports the rect lights in view and whether its frame shaded with the rect lights' shaders")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		// A panel above the cube, shining down: in view; then unlit, which keeps the shaders that shade rect lights.
		const nlohmann::json panel = harness.Run("entity.create", { { "name", "Panel" }, { "components", {
			{ "RectLight", { { "Intensity", 100.0 }, { "Width", 1.0 }, { "Height", 0.5 }, { "Range", 5.0 } } },
			{ "Transform", { { "Translation", { 0, 2, 0 } }, { "Rotation", { -90, 0, 0 } } } } } } });
		REQUIRE(panel.contains("id"));
		nlohmann::json result;
		harness.CaptureLoaded({ { "width", 64 }, { "height", 48 } }, &result);
		INFO(result["renderStats"].dump(1));
		CHECK(result["renderStats"]["areaLights"] == 1);
		CHECK(result["renderStats"]["areaLightShading"] == true);
		// And the mirrors: none without one in view.
		CHECK(result["renderStats"]["planarReflections"] == 0);
		CHECK(result["renderStats"]["planarReflectionsFading"] == 0);
		harness.Run("component.set", { { "entity", panel["id"] }, { "component", "RectLight" }, { "values", { { "Intensity", 0.0 } } } });
		harness.CaptureLoaded({ { "width", 64 }, { "height", 48 } }, &result);
		CHECK(result["renderStats"]["areaLights"] == 0);
		CHECK(result["renderStats"]["areaLightShading"] == true);
		harness.Run("entity.delete", { { "entities", nlohmann::json::array({ panel["id"] }) } });
		harness.CaptureLoaded({ { "width", 64 }, { "height", 48 } }, &result);
		CHECK(result["renderStats"]["areaLights"] == 0);
		CHECK(result["renderStats"]["areaLightShading"] == false);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture of a scene without mesh renderers reports frames the GPU culled nothing in")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("entity.create", { { "name", "Sun" }, { "components", { { "DirectionalLight", { { "Intensity", 3.0 } } } } } });
		harness.Run("entity.create", { { "name", "Empty" } });
		harness.Run("camera.set", { { "position", { 0, 0, 4 } }, { "target", { 0, 0, 0 } } });

		// Nothing to cull: whichever path the frame took, the GPU culled nothing and the CPU walked the view for its requests.
		for (int capture = 0; capture < 3; capture++)
		{
			CAPTURE(capture);
			nlohmann::json result;
			harness.CaptureLoaded({ { "width", 64 }, { "height", 48 } }, &result);
			const nlohmann::json& stats = result["renderStats"];
			INFO(stats.dump(1));
			CHECK_FALSE(stats["gpuCulled"].get<bool>());
			CHECK_FALSE(stats["feedbackRequests"].get<bool>());
			CHECK(stats["instances"] == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture waits until its text is complete")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		// Screen-space text is the game's UI, which editor views draw only with gameUI on.
		harness.Run("viewport.setSettings", { { "gameUI", true } });
		// More distinct glyphs than a render may rasterize (TextRenderer::c_FrameRasterBudget), new to the capture renderer.
		harness.Run("entity.create", { { "name", "HUD" }, { "components", { { "Text", { { "Text", "ABCDEFGHIJKLMNOPQRSTUVWXYZ\nabcdefghijklmnopqrstuvwxyz\n0123456789" },
			{ "ScreenSpace", true }, { "ScreenAnchor", { 0.0, 0.0 } }, { "FontSize", 20.0 }, { "Alignment", "Left" } } } } } });

		nlohmann::json result;
		int frames = 0;
		const EditorCommandResult first = harness.RunFrames("viewport.capture", { { "width", 320 }, { "height", 96 } }, &frames);
		REQUIRE(first.Success);
		CHECK(first.Value.value("pendingTextGlyphs", -1) == 0);
		CHECK(frames > 2); // It rendered again while glyphs were missing
		const DecodedImage complete = harness.Capture({ { "width", 320 }, { "height", 96 } }, &result);
		CHECK(result["pendingTextGlyphs"] == 0);
		const std::optional<std::vector<uint8_t>> png = Base64::Decode(first.Value["Image"]["Data"].get<std::string>());
		REQUIRE(png);
		CHECK(harness.CountDifferences(DecodePNG(*png), complete) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture waits until mesh renderers new to the scene reached the GPU")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu; // Each render is a frame of its own, with a new upload budget
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportCaptureBacklog") / "Game") }, { "name", "Game" } });
		harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", false },
			{ "Vignette", 0.0 }, { "Bloom", false }, { "AmbientOcclusion", false }, { "AntiAliasing", false } } } } } });
		harness.Run("entity.create", { { "name", "Sun" }, { "components", { { "DirectionalLight", { { "Intensity", 3.0 } } } } } });
		// A scene that just gained a cube in front of the camera and, behind it, more mesh renderers than its GPU copy takes in
		// two frames, which it takes first (the newest entities are the first the render scene meets).
		harness.Run("entity.create", { { "name", "Cube" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		constexpr uint32_t c_Parts = 4096;
		AssetMetadata metadata;
		metadata.Type = AssetType::Mesh;
		metadata.Name = "Parts";
		const AssetHandle parts = harness.Context.GetAssetManager()->AddMemoryAsset(Tests::CreateCubeOfParts(1.0f, c_Parts, BuiltinAssets::DefaultMaterial), metadata);
		Tests::AddUploadBacklog(*harness.Context.GetActiveScene(), parts, c_Parts, glm::vec3(0.0f, 0.0f, 40.0f));
		harness.Run("camera.set", { { "position", { 0, 0, 4 } }, { "target", { 0, 0, 0 } } });

		nlohmann::json result;
		const DecodedImage image = harness.Capture({ { "width", 64 }, { "height", 48 } }, &result);
		CHECK(result["renderStats"]["deferredInstanceBytes"] == 0);
		CHECK(result["waitedFrames"].get<uint32_t>() >= 2);
		// The lit cube fills the center.
		CHECK(image.At(32, 24).r > 100);
		CHECK(image.At(1, 1).r < 40);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture waits until its game UI's text is complete")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		harness.Run("viewport.setSettings", { { "gameUI", true } });
		// A UI label with more distinct glyphs than a render may rasterize (TextRenderer::c_FrameRasterBudget), new to the
		// capture renderer, which the UI pass shares with the text.
		const nlohmann::json canvas = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "ui.create", { { "type", "canvas" } });
		const nlohmann::json label = Tests::RunCommandToCompletion(harness.Context, harness.Commands, "ui.create",
			{ { "type", "text" }, { "parent", canvas["entity"] }, { "size", { 1800, 400 } } });
		harness.Run("component.set", { { "entity", label["entity"] }, { "component", "UIText" }, { "values",
			{ { "Text", "ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789" }, { "FontSize", 40.0 } } } });

		int frames = 0;
		const EditorCommandResult first = harness.RunFrames("viewport.capture", { { "width", 320 }, { "height", 96 } }, &frames);
		REQUIRE(first.Success);
		CHECK(first.Value["ui"]["canvases"] == 1);
		CHECK(first.Value["ui"]["pendingGlyphs"] == 0);
		CHECK(first.Value["waitedFrames"].get<int>() > 0); // It rendered again while glyphs were missing
		nlohmann::json result;
		const DecodedImage complete = harness.Capture({ { "width", 320 }, { "height", 96 } }, &result);
		CHECK(result["waitedFrames"] == 0);
		const std::optional<std::vector<uint8_t>> png = Base64::Decode(first.Value["Image"]["Data"].get<std::string>());
		REQUIRE(png);
		CHECK(harness.CountDifferences(DecodePNG(*png), complete) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Captures follow the viewport's size and camera, and draw overlays on request")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();

		// Without a size: the viewport's, or its aspect ratio for a missing side.
		harness.Context.GetViewport().GetView(1).SetSize(glm::uvec2(80, 40));
		DecodedImage image = harness.Capture(nlohmann::json::object());
		CHECK(image.Width == 80);
		CHECK(image.Height == 40);
		image = harness.Capture({ { "width", 60 } });
		CHECK(image.Height == 30);
		// A viewport larger than the capture limit shrinks to it, keeping its shape.
		harness.Context.GetViewport().GetView(1).SetSize(glm::uvec2(8000, 2000));
		image = harness.Capture(nlohmann::json::object());
		CHECK(image.Width == 4096);
		CHECK(image.Height == 1024);
		harness.Context.GetViewport().GetView(1).SetSize(glm::uvec2(80, 40));

		// The grid and the light's shape are overlays.
		harness.Run("camera.set", { { "position", { 0, 3, 6 } }, { "target", { 0, 0, 0 } } });
		const DecodedImage withOverlays = harness.Capture({ { "width", 64 }, { "height", 64 }, { "overlays", true } });
		const DecodedImage plain = harness.Capture({ { "width", 64 }, { "height", 64 }, { "overlays", false } });
		CHECK(harness.CountDifferences(withOverlays, plain) > 20);
		const DecodedImage again = harness.Capture({ { "width", 64 }, { "height", 64 }, { "overlays", false } });
		CHECK(harness.CountDifferences(again, plain) == 0); // Captures are repeatable

		// The scene camera: required for "scene", used automatically while playing.
		EditorCommandResult failed = harness.RunFrames("viewport.capture", { { "camera", "scene" } });
		CHECK_FALSE(failed.Success);
		CHECK(failed.Error.find("Primary") != std::string::npos);
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", nlohmann::json::object() }, { "Transform", { { "Translation", { 0, 0, 3 } } } } } } });
		nlohmann::json result;
		image = harness.Capture({ { "width", 64 }, { "height", 64 }, { "camera", "scene" } }, &result);
		CHECK(result["camera"] == "scene");
		CHECK(result["overlays"] == false);
		CHECK(image.At(32, 32).r > 100); // The cube is straight ahead
		REQUIRE(harness.Context.Play());
		harness.Capture({ { "width", 64 }, { "height", 64 } }, &result);
		CHECK(result["camera"] == "scene");
		harness.Context.Stop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Captures are encoded and saved on job threads, not in the frame")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		REQUIRE_FALSE(JobSystem::IsInitialized());

		// One worker, kept busy until the test releases it: the capture can only finish once the worker is free.
		std::atomic<bool> release = false;
		struct JobSystemScope
		{
			std::atomic<bool>& Release;
			explicit JobSystemScope(std::atomic<bool>& release)
				: Release(release)
			{
				JobSystemSpecification specification;
				specification.WorkerThreadCount = 1;
				specification.IOThreadCount = 1;
				JobSystem::Init(specification);
			}
			~JobSystemScope()
			{
				Release = true;
				JobSystem::Shutdown();
			}
		} jobSystem(release);
		JobSystem::Submit([&release]()
		{
			while (!release)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		});

		ViewportGPUHarness harness;
		harness.AddScene();
		const std::filesystem::path path = Tests::CreateTemporaryDirectory("ViewportCaptureJobs") / "Capture.png";
		auto completed = std::make_shared<std::optional<EditorCommandResult>>();
		REQUIRE(harness.Runner.Run(harness.Context, harness.Commands, "viewport.capture", { { "width", 32 }, { "height", 32 }, { "path", FileSystem::ToUTF8(path) } },
			[completed](const EditorCommandResult& result) { *completed = result; }));
		for (int frame = 0; frame < 300; frame++)
		{
			harness.Runner.Update(harness.Context);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		CHECK_FALSE(*completed); // Long after the GPU finished, the encoding still waits for the worker
		CHECK_FALSE(FileSystem::Exists(path));

		release = true;
		for (int frame = 0; frame < 20000 && !*completed; frame++)
		{
			harness.Runner.Update(harness.Context);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(*completed);
		INFO((*completed)->Error);
		CHECK((*completed)->Success);
		const std::optional<std::vector<uint8_t>> saved = FileSystem::ReadBytes(path);
		REQUIRE(saved);
		CHECK(*Base64::Decode((*completed)->Value["Image"]["Data"].get<std::string>()) == *saved);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Captures save into the project and replace files only on request")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewportCaptureProject");
		ViewportGPUHarness harness;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
		harness.AddScene();
		const std::filesystem::path expected = harness.Context.GetProject()->GetProjectDirectory() / "Captures" / "Shot.png";

		nlohmann::json result;
		harness.Capture({ { "width", 32 }, { "height", 32 }, { "path", "Captures/Shot.png" } }, &result);
		CHECK(FileSystem::FromUTF8(result["path"].get<std::string>()) == expected.lexically_normal());
		const std::optional<std::vector<uint8_t>> first = FileSystem::ReadBytes(expected);
		REQUIRE(first);

		// The same path again: refused unless replacing is asked for, and then replaced.
		const EditorCommandResult refused = harness.RunFrames("viewport.capture", { { "width", 32 }, { "height", 32 }, { "path", "Captures/Shot.png" } });
		CHECK_FALSE(refused.Success);
		CHECK(refused.Error.find("overwrite") != std::string::npos);
		CHECK(FileSystem::ReadBytes(expected) == first);
		harness.Capture({ { "width", 48 }, { "height", 32 }, { "path", "Captures/Shot.png" }, { "overwrite", true } }, &result);
		const std::optional<std::vector<uint8_t>> second = FileSystem::ReadBytes(expected);
		REQUIRE(second);
		CHECK(DecodePNG(*second).Width == 48);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Captures and panel renders of changing sizes and cameras keep their render targets until the GPU is done")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		// Nothing to draw from either camera, so frames only clear the entity IDs, which NVRHI's Vulkan backend does not
		// keep alive for the GPU. Captures free their targets right after submitting their frame, and the panel's renderer
		// recreates them at every resize.
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", nlohmann::json::object() } } } });
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		ViewportRenderer* panel = viewport.GetView(1).GetRenderer();
		REQUIRE(panel);
		const glm::uvec2 sizes[] = { { 64, 48 }, { 96, 64 }, { 48, 80 }, { 120, 72 } };
		for (int round = 0; round < 16; round++)
		{
			const glm::uvec2 size = sizes[round % 4];
			const char* camera = round % 2 == 0 ? "editor" : "scene";
			nlohmann::json result;
			harness.Capture({ { "width", size.x }, { "height", size.y }, { "camera", camera }, { "overlays", round % 3 != 0 } }, &result);
			CHECK(result["camera"] == camera);

			const glm::uvec2 panelSize = sizes[(round + 1) % 4];
			const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Automatic,
				static_cast<float>(panelSize.x) / static_cast<float>(panelSize.y));
			REQUIRE(view);
			REQUIRE(panel->Render(context, panelSize, *view, viewport.GetSettings(), view->EditorOverlays, RendererQuality::GetProjectQuality()));
			CHECK(panel->GetStats().Instances == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture through a camera of its own leaves the editor camera where it was")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		const nlohmann::json before = harness.Run("camera.get");
		const nlohmann::json size = { { "width", 64 }, { "height", 64 } };
		const DecodedImage editorView = harness.Capture(size);

		nlohmann::json own = size;
		own["position"] = { 3.0, 2.0, 3.0 };
		own["target"] = { 0.0, 0.0, 0.0 };
		own["fov"] = 40.0;
		const auto closeTo = [](const nlohmann::json& value, const glm::vec3& expected)
		{
			return std::abs(value[0].get<float>() - expected.x) < 1.0e-3f && std::abs(value[1].get<float>() - expected.y) < 1.0e-3f
				&& std::abs(value[2].get<float>() - expected.z) < 1.0e-3f;
		};
		const auto vec3 = [](const nlohmann::json& value) { return glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>()); };
		nlohmann::json result;
		const DecodedImage custom = harness.Capture(own, &result);
		CHECK(result["camera"] == "custom");
		CHECK(closeTo(result["view"]["position"], glm::vec3(3.0f, 2.0f, 3.0f)));
		CHECK(closeTo(result["view"]["forward"], glm::normalize(glm::vec3(-3.0f, -2.0f, -3.0f))));
		CHECK(result["view"]["fov"].get<double>() == doctest::Approx(40.0));
		CHECK(harness.Run("camera.get") == before);
		CHECK(harness.CountDifferences(custom, editorView) > 100); // Another view of the cube

		// The same view through the editor camera itself gives the same picture.
		const nlohmann::json moved = harness.Run("camera.set", { { "position", { 3.0, 2.0, 3.0 } }, { "target", { 0.0, 0.0, 0.0 } }, { "fov", 40.0 } });
		CHECK(harness.CountDifferences(harness.Capture(size), custom) == 0);

		// Position alone moves the view, keeping the camera's direction and field of view.
		own = size;
		own["position"] = { 4.0, 2.0, 4.0 };
		harness.Capture(own, &result);
		CHECK(closeTo(result["view"]["position"], glm::vec3(4.0f, 2.0f, 4.0f)));
		CHECK(closeTo(result["view"]["forward"], vec3(moved["forward"])));
		CHECK(result["view"]["fov"].get<double>() == doctest::Approx(40.0));
		CHECK(harness.Run("camera.get") == moved);
		own["camera"] = "scene";

		// Refused: a camera of its own with the scene's camera, and a view from the point it looks at.
		CHECK(harness.Commands.Execute(harness.Context, "viewport.capture", own).ErrorKind == EditorCommandError::InvalidParameters);
		nlohmann::json invalid = size;
		invalid["position"] = { 1.0, 1.0, 1.0 };
		invalid["target"] = { 1.0, 1.0, 1.0 };
		CHECK(harness.Commands.Execute(harness.Context, "viewport.capture", invalid).ErrorKind == EditorCommandError::InvalidParameters);
		invalid = size;
		invalid["fov"] = 0.0;
		CHECK(harness.Commands.Execute(harness.Context, "viewport.capture", invalid).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The first capture after play.start shows the scene's materials")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("CaptureAfterPlay") / "Project");
		// The project's start scene opens in the background: the command answers once it is in.
		const EditorCommandResult opened = harness.RunFrames("project.open", { { "path", FileSystem::ToUTF8(project) } });
		REQUIRE_MESSAGE(opened.Success, opened.Error);
		// The scene's scripts are not what is captured: it plays without building them first.
		harness.Run("play.start", { { "build", false } });
		// Paused, so that the scene stays as it was while the frames go on (physics would move the ball and the boxes).
		harness.Run("play.pause", { { "paused", true } });

		// The scene's load brought its textures in at their mip tails, and nothing has drawn them yet: the capture renders
		// again until its view is complete, with the levels it wants of them.
		const nlohmann::json size = { { "width", 320 }, { "height", 180 }, { "camera", "scene" } };
		nlohmann::json first;
		const DecodedImage image = harness.Capture(size, &first);
		CHECK(first["pendingAssets"] == 0);
		CHECK(first["texturesBelowWanted"] == 0);
		CHECK(first["waitedFrames"].get<int>() > 0);

		// It shows what the scene shows once everything has long arrived.
		for (int frame = 0; frame < 60; frame++)
			harness.Context.Update(Timestep(1.0f / 60.0f));
		nlohmann::json later;
		const DecodedImage settled = harness.Capture(size, &later);
		CHECK(later["pendingAssets"] == 0);
		CHECK(harness.CountDifferences(image, settled) == 0);

		// Without waiting, a capture takes what the frame has: it renders again only for the scene's temporal anti-aliasing, the
		// jitter's phases. Its sun casts no shadows here and it asks for no global illumination: else the capture would first wait
		// for the cascades' fit, whose frames follow how soon the GPU finishes the readbacks, or for the bounces to settle, and
		// waitedFrames would report the larger of the waits.
		harness.Run("play.stop");
		harness.TurnOffGlobalIllumination();
		harness.Run("play.start", { { "build", false } });
		nlohmann::json immediate = size;
		immediate["waitForAssets"] = false;
		nlohmann::json at;
		harness.Capture(immediate, &at);
		CHECK(at["temporalFrames"] == c_TemporalSettleFrames);
		CHECK(at["waitedFrames"] == c_TemporalSettleFrames - 1);
		harness.Run("play.stop");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Captures of an animator that animates only while seen show its pose of the moment, paused and playing")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path project = Tests::CopyFeatureProject(Tests::CreateTemporaryDirectory("CaptureWhenVisible") / "Project");
		const EditorCommandResult opened = harness.RunFrames("project.open", { { "path", FileSystem::ToUTF8(project) } });
		REQUIRE_MESSAGE(opened.Success, opened.Error);
		const nlohmann::json size = { { "width", 160 }, { "height", 120 }, { "camera", "scene" }, { "overlays", false } };

		// The feature project's arm swinging in front of the template's camera, once animating always and once only while
		// seen. Nothing but the captures draws it (no viewport), so the second skips its poses while the game runs.
		std::vector<DecodedImage> pausedImages;
		std::vector<double> pausedTimes;
		for (const char* mode : { "AlwaysAnimate", "WhenVisible" })
		{
			CAPTURE(mode);
			REQUIRE(harness.RunFrames("scene.new", { { "name", "Capture" }, { "template", "basic3d" }, { "force", true } }).Success);
			const EditorCommandResult arm = harness.RunFrames("prefab.instantiate", { { "prefab", "Models/Arm.gltf" },
				{ "components", { { "Transform", { { "Translation", { 0.0, 0.5, 2.0 } }, { "Scale", { 1.5, 1.5, 1.5 } } } } } } });
			REQUIRE_MESSAGE(arm.Success, arm.Error);
			const std::string id = arm.Value["id"].get<std::string>();
			harness.Run("component.set", { { "entity", id }, { "component", "Animator" },
				{ "values", { { "CullingMode", mode }, { "Loop", true }, { "PlayOnStart", true }, { "Clip", "B24808E5B27B99CD" } } } }); // Swing
			harness.Run("play.start", { { "build", false } });
			REQUIRE(harness.RunFrames("editor.wait", { { "frames", 40 } }).Success);
			harness.Run("play.pause", { { "paused", true } });

			// Paused: the capture's first render draws the pose the animator had when it was last seen, and the paused frame
			// after it poses the animator at its time; the capture shows that pose.
			nlohmann::json result;
			pausedImages.push_back(harness.Capture(size, &result));
			CHECK(result["stalePoses"] == 0);
			if (std::string_view(mode) == "WhenVisible")
				CHECK(result["waitedFrames"].get<int>() >= 1);
			const EditorCommandResult info = harness.RunFrames("animation.info", { { "entity", id } });
			REQUIRE_MESSAGE(info.Success, info.Error);
			REQUIRE(info.Value["playing"] == true);
			pausedTimes.push_back(info.Value["normalizedTime"].get<double>());

			// Playing: unseen for a while again, and captured while time goes on.
			harness.Run("play.pause", { { "paused", false } });
			REQUIRE(harness.RunFrames("editor.wait", { { "frames", 20 } }).Success);
			harness.Capture(size, &result);
			CHECK(result["stalePoses"] == 0);
			harness.Run("play.stop");
		}
		// At the same time of the swing, both show the same pose: the arm covers the same pixels. A few pixels of the shadows
		// may differ, as the meshes of an animator that may skip poses are also bounded by where its clips take them, which
		// the shadow cascades are fitted to; an older pose moves the arm across hundreds of pixels.
		REQUIRE(pausedTimes.size() == 2);
		CHECK(pausedTimes[0] == doctest::Approx(pausedTimes[1]));
		CHECK(pausedTimes[0] > 0.0);
		const int differences = harness.CountDifferences(pausedImages[0], pausedImages[1]);
		CHECK_MESSAGE(differences < 60, differences, " pixels differ");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A scene the editor opens, or a running game switches to, has its render proxies built before it is shown")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("PreparedScenes");
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
		const uint32_t count = RenderScene::c_PrepareChunk * 3 + 1;
		{
			Scene& scene = *harness.Context.GetEditScene();
			for (uint32_t index = 0; index < count; index++)
			{
				Entity cube = scene.CreateEntity("Cube");
				cube.GetComponent<TransformComponent>().Translation = glm::vec3(static_cast<float>(index % 64) * 2.0f, 0.0f, static_cast<float>(index / 64) * 2.0f);
				cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
			}
		}
		const std::string cubes = harness.Run("scene.saveAs", { { "path", "Scenes/Cubes.stscene" } })["scene"].get<std::string>();
		// The project's picture renders the edited scene in the frames after a save: done before the scene is replaced.
		for (int frame = 0; frame < 3000 && harness.Context.GetProjectThumbnail().IsPending(); frame++)
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			harness.Context.Update(Timestep(1.0f / 60.0f));
			gpu.GetDevice().EndFrame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE_FALSE(harness.Context.GetProjectThumbnail().IsPending());
		harness.Run("scene.new");

		// Nothing renders in these frames (no viewport panel draws): what the scene brings, its load built.
		const EditorCommandResult opened = harness.RunFrames("scene.open", { { "scene", cubes } });
		REQUIRE_MESSAGE(opened.Success, opened.Error);
		const size_t entities = opened.Value["entities"].get<size_t>();
		const RenderScene* edited = RenderScene::Find(*harness.Context.GetEditScene());
		REQUIRE(edited);
		CHECK(edited->GetPendingCount() == 0);
		CHECK(edited->GetStats().Proxies == count);

		// A switch the running game asks for, the same way.
		harness.Run("scene.new");
		harness.Run("play.start", { { "build", false } });
		harness.Context.GetActiveScene()->RequestSceneLoad(UUIDFromJson(nlohmann::json(cubes)).value());
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (harness.Context.GetActiveScene()->GetEntityCount() != entities)
		{
			REQUIRE(std::chrono::steady_clock::now() < deadline);
			harness.Context.Update(Timestep(1.0f / 60.0f));
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		const RenderScene* running = RenderScene::Find(*harness.Context.GetActiveScene());
		REQUIRE(running);
		CHECK(running->GetPendingCount() == 0);
		CHECK(running->GetStats().Proxies == count);
		harness.Run("play.stop");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A scene the editor opens, or a running game switches to, is shown with nothing left to compile")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Tests::ScopedJobSystem jobs(3, 1);
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		EditorContext& context = harness.Context;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("PreparedPipelines") / "Game") }, { "name", "Game" } });
		// A lamp over glass and a thin sheet: nothing an empty scene is drawn with.
		const nlohmann::json glass = harness.Run("material.create", { { "path", "Materials/Glass.stmat" }, { "properties", { { "Transmission", 1.0 }, { "Roughness", 0.1 } } } });
		const nlohmann::json sheet = harness.Run("material.create", { { "path", "Materials/Sheet.stmat" }, { "properties", { { "DoubleSided", true } } } });
		const auto addCube = [&](const char* name, const nlohmann::json& material, float x)
		{
			harness.Run("entity.create", { { "name", name }, { "components", { { "Transform", { { "Translation", { x, 0, 0 } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) }, { "Material", material["asset"] } } } } } });
		};
		addCube("Glass", glass, -1.0f);
		addCube("Sheet", sheet, 1.0f);
		harness.Run("entity.create", { { "name", "Lamp" }, { "components", { { "PointLight", { { "Intensity", 300.0 }, { "Range", 20.0 }, { "CastShadows", true } } },
			{ "Transform", { { "Translation", { 0, 2, 2 } } } } } } });
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } }, { "Transform", { { "Translation", { 0, 0, 5 } } } } } } });
		const nlohmann::json room = harness.Run("scene.saveAs", { { "path", "Scenes/Room.stscene" } })["scene"];
		REQUIRE(harness.RunDeviceFramesUntil([&] { return !context.GetProjectThumbnail().IsPending(); }));
		PipelineCache& pipelines = Renderer::GetPipelines();

		// Frames of a view of the shown scene until all of it is there: the names of what they waited for.
		const auto drawAll = [&](ViewportRenderer& renderer, ViewportCameraSource source, bool overlays)
		{
			const size_t waits = pipelines.GetWaits().size();
			uint32_t complete = 0;
			const bool shown = harness.RunDeviceFramesUntil([&] { return complete >= 8; }, [&]
			{
				const std::optional<ViewportView> view = ResolveViewportView(context, source, 1.0f);
				REQUIRE(view);
				REQUIRE(renderer.Render(context, glm::uvec2(64, 64), *view, context.GetViewport().GetSettings(), overlays && view->EditorOverlays, RendererQuality::GetProjectQuality()));
				complete = renderer.GetStats().PendingAssets == 0 ? complete + 1 : 0;
			});
			CHECK(shown);
			return Tests::DescribeWaitsSince(waits);
		};

		// A view that never drew asks for nothing, and keeps no scene from opening.
		harness.Run("scene.new");
		ViewportRenderer* view = context.GetViewport().GetView(1).GetRenderer();
		REQUIRE(view);
		CHECK(harness.RunFrames("scene.open", { { "scene", room } }).Success);

		// One that drew an empty scene.
		harness.Run("scene.new");
		static_cast<void>(drawAll(*view, ViewportCameraSource::Editor, true));
		pipelines.Clear();
		CHECK(harness.RunFrames("scene.open", { { "scene", room } }).Success);
		CHECK(drawAll(*view, ViewportCameraSource::Editor, true) == "");
		CHECK(view->GetStats().LocalShadowLights == 1);

		// The Game view, whose camera blurs and which shows no grid, for the scene the running game asks for.
		harness.Run("scene.new");
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } } } } });
		harness.Run("play.start", { { "build", false } });
		ViewportRenderer* game = context.GetViewport().GetGameRenderer();
		REQUIRE(game);
		static_cast<void>(drawAll(*game, ViewportCameraSource::Scene, false));
		pipelines.Clear();
		context.GetActiveScene()->RequestSceneLoad(UUIDFromJson(room).value());
		REQUIRE(harness.RunDeviceFramesUntil([&] { return static_cast<bool>(context.GetActiveScene()->FindEntityByName("Lamp")); }));
		CHECK(drawAll(*game, ViewportCameraSource::Scene, false) == "");
		CHECK(game->GetStats().LocalShadowLights == 1);
		harness.Run("play.stop");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The exposure goes on into play, and starts anew when the running game switches or restarts its scene")
	{
		// A level started from a dark menu was washed out for a second in the Game view, which the exported game never was. The
		// pre-exposure shows it: 1 on the first frame of an exposure that starts anew, far below under a real sun once metered.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", true },
			{ "AutoExposureMaxEV", 16.0 }, { "Vignette", 0.0 }, { "Bloom", false }, { "AmbientOcclusion", false }, { "AntiAliasing", false } } } } } });
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 1, 0 } } } } } } });
		Scene& edited = *harness.Context.GetActiveScene();
		Entity floor = edited.CreateEntity("Floor");
		floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
		floor.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		Entity sun = edited.CreateEntity("Sun");
		sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f)));
		sun.AddComponent<DirectionalLightComponent>().Intensity = 100000.0f;
		EditorContext& context = harness.Context;
		ViewportRenderer* game = context.GetViewport().GetGameRenderer();
		REQUIRE(game);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		const auto render = [&]()
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Scene, 1.0f);
			REQUIRE(view);
			REQUIRE(game->Render(context, glm::uvec2(64), *view, context.GetViewport().GetSettings(), false, RendererQuality::GetProjectQuality()));
			gpu.GetDevice().EndFrame();
			return game->GetSceneRenderer().GetStats().PreExposure;
		};
		const auto settle = [&]()
		{
			CHECK(render() == 1.0f);
			while (!game->GetSceneRenderer().GetStats().PreExposureSettled)
			{
				REQUIRE(std::chrono::steady_clock::now() < deadline);
				render();
			}
			return game->GetSceneRenderer().GetStats().PreExposure;
		};
		const float settled = settle();
		CHECK(settled < 1.0f / 128.0f);
		harness.Run("play.start", { { "build", false } });
		CHECK(render() == settled);
		// A restart: play mode runs a new copy of the scene (Game::ReloadScene).
		const Ref<Scene> running = context.GetActiveScene();
		running->RequestSceneLoad(UUID::Null());
		while (context.GetActiveScene() == running)
		{
			REQUIRE(std::chrono::steady_clock::now() < deadline);
			context.Update(Timestep(1.0f / 60.0f));
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		CHECK(settle() == settled);
		harness.Run("play.stop");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Playing without a camera captures the editor camera with a notice")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		REQUIRE(harness.Context.Play());
		nlohmann::json result;
		harness.Capture({ { "width", 32 }, { "height", 32 } }, &result);
		CHECK(result["camera"] == "editor");
		CHECK_FALSE(result["notice"].get<std::string>().empty());
		// Not the view that was asked for: the picture is not complete.
		CHECK(result["incomplete"] == nlohmann::json { "/notice" });
		CHECK(result["complete"] == false);
		harness.Context.Stop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The selection outline follows the selection and the hierarchy")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		EditorContext& context = harness.Context;
		ViewportRenderer* renderer = context.GetViewport().GetView(1).GetRenderer();
		REQUIRE(renderer);
		auto outlined = [&]()
		{
			const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.0f);
			REQUIRE(view);
			REQUIRE(renderer->Render(context, glm::uvec2(64, 64), *view, context.GetViewport().GetSettings(), view->EditorOverlays, RendererQuality::GetProjectQuality()));
			return renderer->GetStats().OutlinedEntities;
		};
		Entity cube = context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);
		const nlohmann::json parent = UUIDToJson(cube.GetUUID());
		harness.Run("entity.create", { { "name", "First" }, { "parent", parent } });

		// Selecting the cube outlines its descendants too; the list is kept while nothing changes.
		context.Select(cube.GetUUID());
		CHECK(outlined() == 2);
		CHECK(outlined() == 2);
		// A child added or deleted later is outlined or not at once.
		const nlohmann::json created = harness.Run("entity.create", { { "name", "Second" }, { "parent", parent } });
		CHECK(outlined() == 3);
		harness.Run("entity.delete", { { "entities", nlohmann::json::array({ created["id"] }) } });
		CHECK(outlined() == 2);
		context.ClearSelection();
		CHECK(outlined() == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Clicks in the viewport pick entities without blocking")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		ViewportRenderer* renderer = viewport.GetView(1).GetRenderer();
		REQUIRE(renderer);
		const glm::uvec2 size(64, 64);
		CHECK_FALSE(viewport.GetView(1).RequestPick(glm::uvec2(32, 32), size, ViewportPickMode::Replace)); // Nothing rendered yet

		auto render = [&]()
		{
			const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.0f);
			REQUIRE(view);
			REQUIRE(renderer->Render(context, size, *view, viewport.GetSettings(), view->EditorOverlays, RendererQuality::GetProjectQuality()));
			CHECK(renderer->GetSize() == size);
			CHECK(renderer->GetOutputTexture() != nullptr);
		};
		auto finishPick = [&]()
		{
			for (int frame = 0; frame < 5000 && viewport.IsPickPending(); frame++)
			{
				viewport.UpdatePicking(context);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			CHECK_FALSE(viewport.IsPickPending());
		};
		render();
		Entity cube = context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);

		// While the panel is resized, the last frame has another size than the image clicked on: no pick.
		CHECK_FALSE(viewport.GetView(1).RequestPick(glm::uvec2(32, 32), glm::uvec2(65, 64), ViewportPickMode::Replace));
		CHECK_FALSE(viewport.IsPickPending());

		REQUIRE(viewport.GetView(1).RequestPick(glm::uvec2(32, 32), size, ViewportPickMode::Replace));
		CHECK(viewport.IsPickPending());
		finishPick();
		CHECK(context.GetSelection() == std::vector<UUID> { cube.GetUUID() });

		// The selection outline is drawn from now on; empty space clears the selection.
		render();
		CHECK(renderer->GetStats().OutlinedEntities == 1);
		CHECK_FALSE(viewport.GetView(1).RequestPick(size, size, ViewportPickMode::Replace)); // Outside the image
		REQUIRE(viewport.GetView(1).RequestPick(glm::uvec2(1, 1), size, ViewportPickMode::Replace));
		finishPick();
		CHECK(context.GetSelection().empty());

		// A pick that finishes after play mode started belongs to the edited scene's image: it is dropped.
		REQUIRE(viewport.GetView(1).RequestPick(glm::uvec2(32, 32), size, ViewportPickMode::Replace));
		REQUIRE(context.Play());
		finishPick();
		CHECK(context.GetSelection().empty());
		context.Stop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A click on glass selects it, and its outline is drawn, with and without TAA")
	{
		// Glass is drawn in the transparent pass, not the prepass, but writes depth and entity ids there: it is picked and
		// outlined like an opaque surface (alpha-blended surfaces are neither).
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportGlass") / "Game") }, { "name", "Game" } });
		harness.AddScene();
		harness.Run("material.create", { { "path", "Materials/Glass.stmat" }, { "properties", { { "Transmission", 1.0 }, { "Roughness", 0.1 } } } });
		EditorContext& context = harness.Context;
		Entity cube = context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);
		harness.Run("component.set", { { "entity", UUIDToJson(cube.GetUUID()) }, { "component", "MeshRenderer" },
			{ "values", { { "Material", "Materials/Glass.stmat" } } } });
		EditorViewport& viewport = context.GetViewport();
		ViewportRenderer* renderer = viewport.GetView(1).GetRenderer();
		REQUIRE(renderer);
		ViewportSettings& settings = viewport.GetSettings();
		ViewportToolSettings& toolSettings = viewport.GetToolSettings();
		settings.ShowGrid = false;
		settings.ShowSceneGizmos = false;
		toolSettings.SelectionColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
		const glm::uvec2 size(64, 64);
		auto render = [&]()
		{
			const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.0f);
			REQUIRE(view);
			REQUIRE(renderer->Render(context, size, *view, settings, view->EditorOverlays, RendererQuality::GetProjectQuality()));
		};
		// The material loads in the context's updates: rendered until the cube is drawn as glass.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		do
		{
			context.Update(Timestep(1.0f / 60.0f));
			render();
		} while (renderer->GetStats().SceneColorCopies == 0 && std::chrono::steady_clock::now() < deadline);
		REQUIRE(renderer->GetStats().SceneColorCopies == 1);

		for (const bool temporal : { false, true })
		{
			CAPTURE(temporal);
			Entity postProcess = context.GetActiveScene()->FindEntityByName("PostProcess");
			REQUIRE(postProcess);
			PostProcessComponent& settingsComponent = postProcess.GetComponent<PostProcessComponent>();
			settingsComponent.AntiAliasing = temporal;
			settingsComponent.AntiAliasingMethod = AntiAliasingMode::TAA;
			context.ClearSelection();
			render();
			// A pick is dropped when its readback takes over five seconds (SceneView::c_PickTimeout), and a driver that compiles
			// the glass shaders on the CPU can take that long for the frame alone.
			gpu.GetDevice().WaitForIdle();
			REQUIRE(viewport.GetView(1).RequestPick(glm::uvec2(32, 32), size, ViewportPickMode::Replace));
			for (int frame = 0; frame < 5000 && viewport.IsPickPending(); frame++)
			{
				viewport.UpdatePicking(context);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			CHECK_FALSE(viewport.IsPickPending());
			REQUIRE(context.GetSelection() == std::vector<UUID> { cube.GetUUID() });

			render();
			CHECK(renderer->GetStats().TemporalAntiAliasing == temporal);
			CHECK(renderer->GetStats().OutlinedEntities == 1);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer->GetOutputTexture(), image));
			int outline = 0;
			for (size_t index = 0; index + 3 < image.Pixels.size(); index += 4)
				outline += image.Pixels[index] == 255 && image.Pixels[index + 1] == 0 && image.Pixels[index + 2] == 255 ? 1 : 0;
			CHECK(outline > 20);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("While the game plays, the Scene view's editor camera picks the running scene's entities")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		ViewportRenderer* renderer = viewport.GetView(1).GetRenderer();
		REQUIRE(renderer);
		const glm::uvec2 size(64, 64);
		const UUID cube = context.GetActiveScene()->FindEntityByName("Cube").GetUUID();
		REQUIRE(context.Play());
		const Ref<Scene> running = context.GetActiveScene();
		REQUIRE(running != context.GetEditScene());

		// The Scene view asks for the editor camera by name: its view of the running scene, with the editor's overlays.
		const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Editor, 1.0f);
		REQUIRE(view);
		CHECK_FALSE(view->FromScene);
		CHECK(view->EditorView);
		REQUIRE(renderer->Render(context, size, *view, viewport.GetSettings(), view->EditorOverlays, RendererQuality::GetProjectQuality()));
		CHECK(renderer->GetRenderedScene().lock() == running);
		REQUIRE(viewport.GetView(1).RequestPick(glm::uvec2(32, 32), size, ViewportPickMode::Replace));
		for (int frame = 0; frame < 5000 && viewport.IsPickPending(); frame++)
		{
			viewport.UpdatePicking(context);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		CHECK_FALSE(viewport.IsPickPending());
		CHECK(context.GetSelection() == std::vector<UUID> { cube });
		CHECK(context.GetPrimarySelection().GetScene() == running.get());
		context.Stop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Game view renders through a renderer of its own at its resolution, and captures of the scene camera take it")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 0, 5 } } } } } } });
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		CHECK_FALSE(viewport.HasGameRenderer());

		// A fixed 1280 x 720 Game view renders exactly that, whatever the panel's size.
		harness.Run("viewport.setSettings", { { "gameView", { { "mode", "1280x720" } } } });
		const GameViewFrame frame = ComputeGameViewFrame(viewport.GetToolSettings().GameView, glm::vec2(500.0f, 400.0f), glm::vec2(1.0f), std::nullopt);
		REQUIRE(frame.RenderSize == glm::uvec2(1280, 720));
		const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Scene, 1280.0f / 720.0f);
		REQUIRE(view);
		ViewportRenderer* game = viewport.GetGameRenderer();
		REQUIRE(game);
		CHECK(game != viewport.GetView(1).GetRenderer());
		CHECK(game != viewport.GetCaptureRenderer());
		REQUIRE(game->Render(context, frame.RenderSize, *view, viewport.GetSettings(), false, RendererQuality::GetProjectQuality()));
		CHECK(game->GetSize() == glm::uvec2(1280, 720));
		REQUIRE(game->GetOutputTexture());
		CHECK(game->GetOutputTexture()->getDesc().width == 1280);
		CHECK(game->GetOutputTexture()->getDesc().height == 720);
		viewport.SetGameViewSize(frame.RenderSize);

		// editor.perf reports the Game view's frame beside the viewport's: what viewport.capture says of its own, and the planar reflections.
		game->GetSceneRenderer().ResolveGPUStats(true); // The GPU-driven path's counts are known once the GPU culled the frame
		nlohmann::json perf = harness.Run("editor.perf");
		CHECK(perf["renderStats"].is_null()); // The viewport panel rendered nothing
		REQUIRE(perf["gameRenderStats"].is_object());
		CHECK(perf["gameRenderStats"] == CommandUtils::DescribeRenderStats(*game));
		CHECK(perf["gameRenderStats"]["planes"] == nlohmann::json::array());
		perf["gameRenderStats"].erase("planes");
		CHECK(perf["gameRenderStats"] == CommandUtils::DescribeRenderStats(game->GetStats(), game->GetGPUStats()));
		CHECK(perf["gameRenderStats"].contains("gpuMs"));

		// Captures of the scene's camera take the Game view's resolution; the editor camera keeps the viewport's.
		nlohmann::json result;
		DecodedImage image = harness.Capture({ { "camera", "scene" }, { "waitForAssets", false } }, &result);
		CHECK(image.Width == 1280);
		CHECK(image.Height == 720);
		harness.Run("viewport.setSettings", { { "gameView", { { "mode", "4:3" } } } });
		viewport.SetGameViewSize(glm::uvec2(400, 300));
		image = harness.Capture({ { "camera", "scene" }, { "waitForAssets", false } });
		CHECK(image.Width == 400);
		CHECK(image.Height == 300);
		image = harness.Capture({ { "camera", "scene" }, { "width", 200 }, { "waitForAssets", false } });
		CHECK(image.Height == 150);

		// A hidden or closed Game view keeps no render targets: the panel frees them when it is hidden behind another tab or
		// collapsed (OnHidden) and when it is closed (OnDetach), and stops asking for its size.
		REQUIRE(game->GetSize() == glm::uvec2(1280, 720));
		GameViewPanel panel;
		EditorPanelContext panelContext { context, harness.Commands, harness.Runner };
		panel.OnHidden(panelContext);
		CHECK(game->GetSize() == glm::uvec2(0));
		CHECK(viewport.GetGameViewSize() == glm::uvec2(0));
		CHECK(harness.Run("editor.perf")["gameRenderStats"].is_null());
		REQUIRE(game->Render(context, frame.RenderSize, *view, viewport.GetSettings(), false, RendererQuality::GetProjectQuality()));
		REQUIRE(game->GetSize() == glm::uvec2(1280, 720));
		panel.OnDetach(panelContext);
		CHECK(game->GetSize() == glm::uvec2(0));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Game view shows a scene without a camera that has UI as the game does: its UI over black")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		ViewportRenderer* game = viewport.GetGameRenderer();
		REQUIRE(game);
		const glm::uvec2 size(320, 180);
		const float aspectRatio = static_cast<float>(size.x) / static_cast<float>(size.y);

		// Neither a camera nor UI: nothing to show (the panel shows the missing-camera message, like the game).
		std::string error;
		CHECK_FALSE(ResolveGameView(context, *game, aspectRatio, &error));
		CHECK(error.find("Primary") != std::string::npos);

		// A menu without a camera: a red image over the canvas's left half.
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json image = harness.Run("ui.create", { { "type", "image" }, { "parent", canvas["entity"] } });
		harness.Run("component.set", { { "entity", image["entity"] }, { "component", "UIRect" }, { "values", { { "AnchorMin", { 0, 0 } },
			{ "AnchorMax", { 0.5, 1 } }, { "Pivot", { 0, 0 } }, { "Position", { 0, 0 } }, { "Size", { 0, 0 } } } } });
		harness.Run("component.set", { { "entity", image["entity"] }, { "component", "UIImage" }, { "values", { { "Color", { 1, 0, 0, 1 } } } } });
		const std::optional<ViewportView> view = ResolveGameView(context, *game, aspectRatio);
		REQUIRE(view);
		CHECK(view->OverlayOnly);
		REQUIRE(game->Render(context, size, *view, viewport.GetSettings(), false, RendererQuality::GetProjectQuality()));
		ReadbackImage readback;
		REQUIRE(Renderer::ReadTexture(game->GetOutputTexture(), readback));
		REQUIRE(readback.BytesPerPixel == 4);
		REQUIRE(readback.Width == size.x);
		const auto pixel = [&readback](uint32_t x, uint32_t y)
		{
			const uint8_t* bytes = readback.Pixels.data() + (static_cast<size_t>(y) * readback.Width + x) * 4;
			return glm::ivec3(bytes[0], bytes[1], bytes[2]);
		};
		const glm::ivec3 left = pixel(size.x / 4, size.y / 2);
		const glm::ivec3 right = pixel(size.x * 3 / 4, size.y / 2);
		INFO("left ", left.r, " ", left.g, " ", left.b, ", right ", right.r, " ", right.g, " ", right.b);
		CHECK(left.r > 200);
		CHECK(left.g < 30);
		CHECK(left.b < 30);
		CHECK(right.r < 10);
		CHECK(right.g < 10);
		CHECK(right.b < 10);

		// With a camera the scene shows through it again.
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } } } } });
		const std::optional<ViewportView> camera = ResolveGameView(context, *game, aspectRatio);
		REQUIRE(camera);
		CHECK_FALSE(camera->OverlayOnly);
		CHECK(camera->FromScene);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A new project made from the basic3d template captures lit")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("LitTemplate") / "Lit";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Lit" }, { "template", "basic3d" } });

		// The default capture: the viewport's size (1280x720 while it is hidden), the editor camera and its overlays.
		nlohmann::json result;
		const DecodedImage image = harness.CaptureLoaded(nlohmann::json::object(), &result);
		CHECK(result["previewLighting"] == false); // The template's own sun and sky light it
		const LumaStats luma = MeasureLuma(image);
		// The sky above the horizon is brighter than the ground below it: the top and bottom fifths of the rows.
		constexpr int bandCount = 5;
		std::array<double, bandCount> bands = {};
		const double pixelsPerBand = static_cast<double>(image.Width) * static_cast<double>(image.Height) / bandCount;
		for (int y = 0; y < image.Height; y++)
		{
			for (int x = 0; x < image.Width; x++)
				bands[static_cast<size_t>(y * bandCount / image.Height)] += GetLuma(image.At(x, y)) / pixelsPerBand;
		}
		MESSAGE("basic3d capture: mean luma ", luma.Mean, ", standard deviation ", luma.StandardDeviation, ", top fifth ", bands.front(),
			", bottom fifth ", bands.back());
		CHECK(luma.Mean >= 60.0);
		// Not flat: measured 12.6 and a sky 25 over the ground, the ground's haze softening the horizon (the 20 m ground's
		// light band of the atmosphere's own ground gave 15 and more).
		CHECK(luma.StandardDeviation >= 8.0);
		CHECK(bands.front() - bands.back() >= 15.0);
		// The game's view, through the template's camera, is lit the same way.
		const DecodedImage game = harness.Capture({ { "camera", "scene" } }, &result);
		CHECK(MeasureLuma(game).Mean >= 60.0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The first cube in a basic3d project shows its shape from the default view")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("CubeTemplate") / "Cube";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Cube" }, { "template", "basic3d" } });
		// A unit cube resting on the ground, with the default (white) material.
		harness.Run("entity.create", { { "name", "Cube" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Translation", { 0, 0.5, 0 } } } } } } });

		// The view the project opens with (the game's camera at (0, 2, 6)): the top and the front of the cube show.
		const int width = 1280;
		const int height = 720;
		nlohmann::json result;
		const DecodedImage image = harness.CaptureLoaded({ { "width", width }, { "height", height }, { "overlays", false } }, &result);
		CHECK(result["previewLighting"] == false);
		const SceneCamera camera = harness.Context.GetViewport().GetCamera().GetSceneCamera(static_cast<float>(width) / static_cast<float>(height));
		const double top = MeanLumaAround(image, camera, glm::vec3(0.0f, 1.0f, 0.0f));
		const double front = MeanLumaAround(image, camera, glm::vec3(0.0f, 0.5f, 0.5f));
		// The ground seen just above the cube's top edge (from this camera, far behind the cube), and beside it.
		const double groundBehind = MeanLumaAround(image, camera, glm::vec3(0.0f, 0.0f, -9.0f));
		const double groundBeside = MeanLumaAround(image, camera, glm::vec3(1.5f, 0.0f, 0.5f));
		MESSAGE("basic3d cube luma: top ", top, ", front ", front, ", ground behind ", groundBehind, ", ground beside ", groundBeside);
		CHECK(std::abs(top - front) >= 10.0);
		// The silhouette reads: against the ground behind its top and beside its front.
		CHECK(std::abs(top - groundBehind) >= 10.0);
		CHECK(std::abs(front - groundBeside) >= 10.0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Preview lighting shows the shape of a cube in a scene without lights")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.Run("entity.create", { { "name", "Cube" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		const int width = 320;
		const int height = 180;
		const nlohmann::json size = { { "width", width }, { "height", height }, { "overlays", false } };

		// The default editor camera looks at the origin from the +X+Z side and above: the top, +X and +Z faces show.
		nlohmann::json result;
		const DecodedImage lit = harness.Capture(size, &result);
		CHECK(result["previewLighting"] == true);
		CHECK(result["incomplete"] == nlohmann::json { "/previewLighting" });
		CHECK(result["complete"] == false);
		const SceneCamera camera = harness.Context.GetViewport().GetCamera().GetSceneCamera(static_cast<float>(width) / static_cast<float>(height));
		const double top = MeanLumaAround(lit, camera, glm::vec3(0.0f, 0.5f, 0.0f));
		const double right = MeanLumaAround(lit, camera, glm::vec3(0.5f, 0.0f, 0.0f));
		const double front = MeanLumaAround(lit, camera, glm::vec3(0.0f, 0.0f, 0.5f));
		MESSAGE("face luma: top ", top, ", +X ", right, ", +Z ", front);
		CHECK(std::abs(top - right) >= 10.0);
		CHECK(std::abs(right - front) >= 10.0);
		CHECK(std::abs(top - front) >= 10.0);

		// Without preview lighting the image is what the scene renders by itself.
		const DecodedImage reference = RenderDirectly(harness.Context, camera, width, height);
		harness.Run("viewport.setSettings", { { "previewLighting", false } });
		const DecodedImage plain = harness.Capture(size, &result);
		CHECK(result["previewLighting"] == false);
		CHECK(result["complete"] == true);
		CHECK(harness.CountDifferences(plain, reference) == 0);
		CHECK(std::abs(MeanLumaAround(plain, camera, glm::vec3(0.0f, 0.5f, 0.0f)) - MeanLumaAround(plain, camera, glm::vec3(0.5f, 0.0f, 0.0f))) < 10.0);

		// The scene's camera always shows the scene by itself.
		harness.Run("viewport.setSettings", { { "previewLighting", true } });
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", nlohmann::json::object() },
			{ "Transform", { { "Translation", { 2, 2, 3 } }, { "Rotation", { -30, 35, 0 } } } } } } });
		const DecodedImage scene = harness.Capture({ { "width", width }, { "height", height }, { "camera", "scene" } }, &result);
		CHECK(result["previewLighting"] == false);
		Entity cameraEntity = harness.Context.GetEditScene()->FindEntityByName("Camera");
		REQUIRE(cameraEntity);
		const SceneCamera sceneCamera = SceneCamera::FromEntity(*harness.Context.GetEditScene(), cameraEntity, static_cast<float>(width) / static_cast<float>(height));
		CHECK(harness.CountDifferences(scene, RenderDirectly(harness.Context, sceneCamera, width, height)) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Editor captures of Tetris leave out its HUD, the game's camera shows it")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::string error;
		const std::filesystem::path tetris = Tests::CopySampleProject("Tetris", &error);
		REQUIRE_MESSAGE(!tetris.empty(), error);
		ViewportGPUHarness harness;
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(tetris) } });

		// The HUD is a UI canvas: its stats panel with score, level and lines, the controls and the (hidden) message panel.
		nlohmann::json result;
		harness.Capture({ { "width", 320 }, { "height", 180 }, { "camera", "editor" } }, &result);
		CHECK(result["ui"]["canvases"] == 0);
		CHECK(result["ui"]["hiddenCanvases"] == 1);
		harness.Capture({ { "width", 320 }, { "height", 180 }, { "camera", "scene" } }, &result);
		CHECK(result["ui"]["canvases"] == 1);
		CHECK(result["ui"]["elements"].get<int>() >= 6);
		CHECK(result["ui"]["hiddenCanvases"] == 0);
		// gameUI shows it in editor views too.
		harness.Run("viewport.setSettings", { { "gameUI", true } });
		harness.Capture({ { "width", 320 }, { "height", 180 }, { "camera", "editor" } }, &result);
		CHECK(result["ui"]["canvases"] == 1);
		CHECK(result["screenSpaceTexts"] == 0); // Nothing of the HUD is a screen-space Text component any more
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A canvas hidden for editing leaves editor captures, and the game's camera still shows it")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::string error;
		const std::filesystem::path tetris = Tests::CopySampleProject("Tetris", &error);
		REQUIRE_MESSAGE(!tetris.empty(), error);
		ViewportGPUHarness harness;
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(tetris) } });
		harness.Run("viewport.setSettings", { { "gameUI", true } });
		const nlohmann::json canvases = harness.Run("entity.find", { { "component", "UICanvas" } })["entities"];
		REQUIRE(canvases.size() == 1);

		harness.Run("viewport.hide", { { "entities", canvases } });
		nlohmann::json result;
		harness.Capture({ { "width", 320 }, { "height", 180 }, { "camera", "editor" } }, &result);
		CHECK(result["ui"]["canvases"] == 0);
		CHECK(result["ui"]["excludedCanvases"] == 1);
		harness.Capture({ { "width", 320 }, { "height", 180 }, { "camera", "scene" } }, &result);
		CHECK(result["ui"]["canvases"] == 1);
		CHECK(result["ui"]["excludedCanvases"] == 0);

		harness.Run("viewport.reveal");
		harness.Capture({ { "width", 320 }, { "height", 180 }, { "camera", "editor" } }, &result);
		CHECK(result["ui"]["canvases"] == 1);
		CHECK(result["ui"]["excludedCanvases"] == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("With TAA the selection outline covers the same pixels in all eight jitter phases")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		EditorContext& context = harness.Context;
		Entity postProcess = context.GetActiveScene()->FindEntityByName("PostProcess");
		REQUIRE(postProcess);
		postProcess.GetComponent<PostProcessComponent>().AntiAliasing = true;
		postProcess.GetComponent<PostProcessComponent>().AntiAliasingMethod = AntiAliasingMode::TAA;
		Entity cube = context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);
		// Turned, so its silhouette crosses pixels at slants the jitter moves.
		cube.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.4f, 0.7f, 0.1f));
		cube.MarkModified<TransformComponent>();
		context.Select(cube.GetUUID());
		ViewportSettings settings = context.GetViewport().GetSettings();
		ViewportToolSettings& toolSettings = context.GetViewport().GetToolSettings();
		settings.ShowGrid = false;
		settings.ShowSceneGizmos = false;
		toolSettings.SelectionColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
		ViewportRenderer* renderer = context.GetViewport().GetView(1).GetRenderer();
		REQUIRE(renderer);
		const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.0f);
		REQUIRE(view);

		std::vector<bool> first;
		for (uint32_t frame = 0; frame < 2 * SceneRenderer::c_TemporalJitterPhases; frame++)
		{
			CAPTURE(frame);
			REQUIRE(renderer->Render(context, glm::uvec2(64, 64), *view, settings, true, RendererQuality::GetProjectQuality()));
			REQUIRE(renderer->GetStats().TemporalAntiAliasing);
			CHECK(renderer->GetStats().OutlinedEntities == 1);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer->GetOutputTexture(), image));
			std::vector<bool> outline;
			for (size_t index = 0; index < image.Pixels.size(); index += 4)
				outline.push_back(image.Pixels[index] == 255 && image.Pixels[index + 1] == 0 && image.Pixels[index + 2] == 255);
			if (frame == 0)
			{
				first = outline;
				CHECK(std::count(first.begin(), first.end(), true) > 20);
				continue;
			}
			size_t moved = 0;
			for (size_t pixel = 0; pixel < outline.size(); pixel++)
				moved += outline[pixel] != first[pixel] ? 1u : 0u;
			CHECK(moved == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture of a TAA scene waits for eight frames and equals the viewport's eighth frame after a reset")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		EditorContext& context = harness.Context;
		Entity postProcess = context.GetActiveScene()->FindEntityByName("PostProcess");
		REQUIRE(postProcess);
		postProcess.GetComponent<PostProcessComponent>().AntiAliasing = true;
		postProcess.GetComponent<PostProcessComponent>().AntiAliasingMethod = AntiAliasingMode::TAA;
		Entity cube = context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);
		cube.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.4f, 0.7f, 0.1f));
		cube.MarkModified<TransformComponent>();

		nlohmann::json result;
		const DecodedImage captured = harness.CaptureLoaded({ { "width", 64 }, { "height", 64 }, { "overlays", false } }, &result);
		CHECK(result["temporalFrames"] == c_TemporalSettleFrames);
		CHECK(result["waitedFrames"].get<uint32_t>() >= c_TemporalSettleFrames - 1);

		// The viewport, its history started again, shows the same picture at its eighth frame.
		ViewportRenderer* renderer = context.GetViewport().GetView(1).GetRenderer();
		REQUIRE(renderer);
		const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.0f);
		REQUIRE(view);
		renderer->GetSceneRenderer().ResetHistory();
		for (uint32_t frame = 0; frame < c_TemporalSettleFrames; frame++)
			REQUIRE(renderer->Render(context, glm::uvec2(64, 64), *view, context.GetViewport().GetSettings(), false, RendererQuality::GetProjectQuality()));
		CHECK(renderer->GetStats().TemporalFrames == c_TemporalSettleFrames);
		ReadbackImage viewport;
		REQUIRE(Renderer::ReadTexture(renderer->GetOutputTexture(), viewport));
		REQUIRE(viewport.Pixels.size() == captured.Pixels.size());
		int difference = 0;
		for (size_t index = 0; index < viewport.Pixels.size(); index++)
		{
			if (index % 4 != 3)
				difference = std::max(difference, std::abs(static_cast<int>(viewport.Pixels[index]) - static_cast<int>(captured.Pixels[index])));
		}
		CHECK(difference <= 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture and the picture a save asks for render one after the other, and both settle their history")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		EditorContext& context = harness.Context;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("CaptureAfterSave") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		// One editor frame, as the application runs it: the context's update, in which the project's picture renders, then
		// the runner's, in which the capture does. `betweenUpdates` runs between the two.
		const auto runFrame = [&](const std::function<void()>& betweenUpdates = nullptr)
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			context.Update(Timestep(1.0f / 60.0f));
			if (betweenUpdates)
				betweenUpdates();
			harness.Runner.Update(context);
			gpu.GetDevice().EndFrame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		};
		// The new project's own picture first.
		for (int frame = 0; frame < 3000 && context.GetProjectThumbnail().IsPending(); frame++)
			runFrame();
		REQUIRE_FALSE(context.GetProjectThumbnail().IsPending());

		Scene& scene = *context.GetActiveScene();
		Entity postProcessEntity = scene.FindEntityByName("Post Process");
		if (!postProcessEntity)
		{
			postProcessEntity = scene.CreateEntity("Post Process");
			postProcessEntity.AddComponent<PostProcessComponent>();
		}
		PostProcessComponent& postProcess = postProcessEntity.GetComponent<PostProcessComponent>();
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		Tests::AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		harness.Run("camera.set", { { "position", { 0.0, 1.0, 4.0 } }, { "target", { 0.0, 0.0, 0.0 } } });

		// Starts a capture (of another size than the picture's 1440x810) and returns where its result arrives.
		const auto startCapture = [&]()
		{
			auto completed = std::make_shared<std::optional<EditorCommandResult>>();
			harness.Runner.Run(context, harness.Commands, "viewport.capture", { { "width", 64 }, { "height", 64 }, { "overlays", false } },
				[completed](const EditorCommandResult& result) { *completed = result; });
			return completed;
		};
		// Runs frames until the capture completed: the picture and the capture each hold a settled history when read back.
		const auto finishBoth = [&](const std::shared_ptr<std::optional<EditorCommandResult>>& completed)
		{
			const uint64_t written = context.GetProjectThumbnail().GetWrittenCount();
			uint32_t pictureHistory = 0; // The frames the picture's history held when it was read back
			for (int frame = 0; frame < 20000 && !*completed; frame++)
			{
				const bool rendering = context.GetProjectThumbnail().IsRendering();
				runFrame([&]()
				{
					if (!rendering || context.GetProjectThumbnail().IsRendering())
						return;
					// The picture's last frame was rendered in this update, and the capture has not rendered since.
					ViewportRenderer* captureRenderer = context.GetViewport().GetCaptureRenderer();
					REQUIRE(captureRenderer);
					CHECK(captureRenderer->GetStats().TemporalAntiAliasing);
					pictureHistory = captureRenderer->GetStats().TemporalFrames;
				});
			}
			REQUIRE(*completed);
			INFO((*completed)->Error);
			REQUIRE((*completed)->Success);
			CHECK(pictureHistory == c_TemporalSettleFrames);
			CHECK((*completed)->Value["temporalFrames"] == c_TemporalSettleFrames);
			for (int frame = 0; frame < 3000 && context.GetProjectThumbnail().IsPending(); frame++)
				runFrame();
			REQUIRE_FALSE(context.GetProjectThumbnail().IsPending());
			CHECK(context.GetProjectThumbnail().GetWrittenCount() == written + 1);
		};

		// The save asks for the project's picture, which renders through the capture renderer on the next frames. Rendering in
		// the same frames, each would start the other's history again every frame, and both would be read back with a frame or
		// two of it: the capture asked for now renders after the picture.
		harness.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		REQUIRE(context.GetProjectThumbnail().IsRendering());
		finishBoth(startCapture());

		// The other order: a save while a capture renders. The capture lets the picture render, then goes on.
		const std::shared_ptr<std::optional<EditorCommandResult>> interrupted = startCapture();
		for (int frame = 0; frame < 3; frame++)
			runFrame();
		REQUIRE_FALSE(*interrupted); // Its history needs eight frames
		harness.Run("entity.create", { { "name", "Marker" } });
		harness.Run("scene.save");
		REQUIRE(context.GetProjectThumbnail().IsRendering());
		finishBoth(interrupted);
		CHECK(FileSystem::Exists(ProjectThumbnail::GetFile(directory)));

		// A capture the picture interrupts starts over after it. The picture rendered its own view, settled the pre-exposure for
		// it and released the targets; without temporal anti-aliasing nothing else would hold the capture back, so going on
		// with its old progress it would be read back at once, with the picture's pre-exposure reported as its own and its
		// waits counted from before the picture. Both views are the scene camera's, over a floor in 100,000 lux of sun: the
		// picture's pre-exposure (far from 1) fits the capture's too, and only a capture that starts over meters it again.
		Entity postProcessAgain = scene.FindEntityByName("Post Process");
		REQUIRE(postProcessAgain);
		REQUIRE(postProcessAgain.GetComponent<PostProcessComponent>().AutoExposure);
		postProcessAgain.GetComponent<PostProcessComponent>().AntiAliasing = false;
		Entity floor = scene.CreateEntity("Floor");
		floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
		floor.MarkModified<TransformComponent>();
		floor.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		floor.MarkModified<MeshRendererComponent>();
		Entity sun = scene.CreateEntity("Sun");
		sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f)));
		sun.MarkModified<TransformComponent>();
		sun.AddComponent<DirectionalLightComponent>().Intensity = 100000.0f;
		sun.MarkModified<DirectionalLightComponent>();
		const glm::vec3 eye(0.0f, 6.0f, 8.0f);
		Entity sceneCamera = scene.CreateEntity("Camera");
		sceneCamera.GetComponent<TransformComponent>().Translation = eye;
		sceneCamera.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(-eye));
		sceneCamera.MarkModified<TransformComponent>();
		sceneCamera.AddComponent<CameraComponent>().Primary = true;
		auto restarted = std::make_shared<std::optional<EditorCommandResult>>();
		harness.Runner.Run(context, harness.Commands, "viewport.capture", { { "width", 64 }, { "height", 64 }, { "camera", "scene" }, { "overlays", false } },
			[restarted](const EditorCommandResult& result) { *restarted = result; });
		runFrame();
		REQUIRE_FALSE(*restarted);
		ViewportRenderer* captureRenderer = context.GetViewport().GetCaptureRenderer();
		REQUIRE(captureRenderer);
		REQUIRE_FALSE(captureRenderer->GetStats().PreExposureSettled); // Its metering comes back frames later
		harness.Run("entity.create", { { "name", "Second Marker" } });
		harness.Run("scene.save");
		REQUIRE(context.GetProjectThumbnail().IsRendering());
		bool pictureEnded = false;
		uint64_t pictureRenders = 0; // The capture renderer's frames once the picture's last one was rendered
		for (int frame = 0; frame < 3000 && !pictureEnded; frame++)
		{
			runFrame([&]()
			{
				if (context.GetProjectThumbnail().IsRendering())
					return;
				pictureEnded = true;
				pictureRenders = captureRenderer->GetSceneRenderer().GetRenderCount();
			});
		}
		REQUIRE(pictureEnded);
		REQUIRE_FALSE(*restarted);
		// The capture's first frame after the picture started the pre-exposure again.
		CHECK(captureRenderer->GetSceneRenderer().GetRenderCount() == pictureRenders + 1);
		CHECK_FALSE(captureRenderer->GetStats().PreExposureSettled);
		CHECK(captureRenderer->GetStats().PreExposure == 1.0f);
		for (int frame = 0; frame < 20000 && !*restarted; frame++)
			runFrame();
		REQUIRE(*restarted);
		INFO((*restarted)->Error);
		REQUIRE((*restarted)->Success);
		CHECK((*restarted)->Value["preExposureSettled"] == true);
		// It waited for its own metering, and reports only the frames it waited after the picture.
		const uint64_t rendersAfterPicture = captureRenderer->GetSceneRenderer().GetRenderCount() - pictureRenders;
		CHECK(rendersAfterPicture >= 2);
		CHECK((*restarted)->Value["waitedFrames"].get<uint64_t>() < rendersAfterPicture);
		for (int frame = 0; frame < 3000 && context.GetProjectThumbnail().IsPending(); frame++)
			runFrame();
		REQUIRE_FALSE(context.GetProjectThumbnail().IsPending());
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture of a 100,000 lux scene waits for its pre-exposure to settle")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", true },
			{ "AutoExposureMaxEV", 16.0 }, { "Vignette", 0.0 }, { "Bloom", false }, { "AmbientOcclusion", false }, { "AntiAliasing", false } } } } } });
		Scene& scene = *harness.Context.GetActiveScene();
		Entity floor = scene.CreateEntity("Floor");
		floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
		floor.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		Entity sun = scene.CreateEntity("Sun");
		sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f)));
		sun.AddComponent<DirectionalLightComponent>().Intensity = 100000.0f;
		harness.Run("camera.set", { { "position", { 0, 6, 8 } }, { "target", { 0, 0, 0 } } });

		// The first frame starts at a pre-exposure of 1; the capture renders again until its metering came back and kept it.
		nlohmann::json result;
		const DecodedImage image = harness.CaptureLoaded({ { "width", 128 }, { "height", 128 }, { "overlays", false } }, &result);
		CHECK(result["preExposureSettled"] == true);
		CHECK(result["waitedFrames"] >= 1);
		ViewportRenderer* capture = harness.Context.GetViewport().GetCaptureRenderer();
		REQUIRE(capture);
		const SceneRendererStats& stats = capture->GetSceneRenderer().GetStats();
		CHECK(stats.PreExposureSettled);
		CHECK(stats.PreExposure <= 1.0f / 4096.0f);
		// The sunlit floor, metered to middle gray.
		const size_t center = (static_cast<size_t>(image.Height / 2) * image.Width + image.Width / 2) * 4;
		CHECK(std::abs(static_cast<int>(image.Pixels[center]) - 118) <= 12);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture's renderStats report what automatic exposure metered, its key and the sun's gray card, and the camera effects")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::string postProcess = harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "AutoExposure", true },
			{ "AutoExposureMaxEV", 16.0 }, { "Bloom", false }, { "AmbientOcclusion", false }, { "AntiAliasing", false } } } } } })["id"].get<std::string>();
		Scene& scene = *harness.Context.GetActiveScene();
		Entity floor = scene.CreateEntity("Floor");
		floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
		floor.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		Entity sun = scene.CreateEntity("Sun");
		sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f)));
		sun.AddComponent<DirectionalLightComponent>().Intensity = 1000.0f;
		harness.Run("camera.set", { { "position", { 0, 6, 8 } }, { "target", { 0, 0, 0 } } });
		auto capture = [&]()
		{
			nlohmann::json result;
			harness.CaptureLoaded({ { "width", 128 }, { "height", 128 }, { "overlays", false } }, &result);
			CHECK(result["preExposureSettled"] == true);
			ViewportRenderer* renderer = harness.Context.GetViewport().GetCaptureRenderer();
			REQUIRE(renderer);
			return std::make_pair(result["renderStats"], renderer->GetSceneRenderer().GetStats());
		};

		auto [stats, rendered] = capture();
		REQUIRE(rendered.ExposureLog2Luminance.has_value());
		REQUIRE(stats["exposure"].is_object());
		// EV100 is log2 of the metered luminance plus 3; the key and the card are the renderer's.
		CHECK(stats["exposure"]["ev100"].get<double>() == doctest::Approx(*rendered.ExposureLog2Luminance + 3.0f));
		CHECK(stats["exposure"]["keyStops"].get<double>() == doctest::Approx(rendered.ExposureKeyStops));
		CHECK(rendered.ExposureKeyStops <= 0.0f);
		// The card: 0.18 of the sun's illuminance over pi, as nits (a white light, no atmosphere).
		CHECK(stats["exposure"]["cardEv100"].get<double>() == doctest::Approx(std::log2(1000.0 * 0.18 / glm::pi<double>()) + 3.0).epsilon(0.001));
		// The floor (the default material, lighter than the card's 0.18) in the sun meters above its card: the key leaves it be.
		CHECK(stats["exposure"]["ev100"].get<double>() > stats["exposure"]["cardEv100"].get<double>());
		CHECK(stats["exposure"]["keyStops"] == 0.0);
		// Off by default: no motion blur, depth of field, color lookup or lens flare.
		CHECK(stats["motionBlur"].is_null());
		CHECK(stats["depthOfField"].is_null());
		CHECK(stats["colorLookup"] == false);
		CHECK(stats["lensFlare"].is_null());

		// Lens flares on, the sun behind the camera: they run, without the starburst.
		harness.Run("component.set", { { "entity", postProcess }, { "component", "PostProcess" }, { "values", { { "LensFlare", 0.5 } } } });
		stats = capture().first;
		REQUIRE(stats["lensFlare"].is_object());
		CHECK(stats["lensFlare"]["sunInFront"] == false);

		// Without the directional light (and without the editor's preview sun, which would stand in): still metered, no card (this
		// frame's light; the metering comes frames late).
		harness.Run("viewport.setSettings", { { "previewLighting", false } });
		scene.DestroyEntity(sun);
		stats = capture().first;
		REQUIRE(stats["exposure"].is_object());
		CHECK(stats["exposure"]["cardEv100"].is_null());

		// Manual exposure meters nothing.
		harness.Run("component.set", { { "entity", postProcess }, { "component", "PostProcess" }, { "values", { { "AutoExposure", false } } } });
		stats = capture().first;
		CHECK(stats["exposure"].is_null());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture with spatial screen-space reflections renders until they read a previous frame's color")
	{
		// At High (Reflections Spatial) the reflections read the previous frame's color, which the capture renderer's first frame
		// of a view lacks (its targets go after every picture): the capture renders once more, without anti-aliasing too.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", false },
			{ "Vignette", 0.0 }, { "Bloom", false }, { "AntiAliasing", false }, { "ScreenSpaceReflections", true },
			{ "ScreenSpaceReflectionsMaxRoughness", 1.0 } } } } } });
		Scene& scene = *harness.Context.GetActiveScene();
		Entity floor = scene.CreateEntity("Floor");
		floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 1.0f, 20.0f);
		floor.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		Entity box = scene.CreateEntity("Box");
		box.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.5f, 0.0f);
		box.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		scene.CreateEntity("Sun").AddComponent<DirectionalLightComponent>();
		harness.Run("camera.set", { { "position", { 0, 2, 6 } }, { "target", { 0, 0, 0 } } });

		for (const char* quality : { "high", "medium" })
		{
			CAPTURE(quality);
			nlohmann::json result;
			harness.CaptureLoaded({ { "width", 128 }, { "height", 128 }, { "overlays", false }, { "quality", quality } }, &result);
			ViewportRenderer* capture = harness.Context.GetViewport().GetCaptureRenderer();
			REQUIRE(capture);
			const SceneRendererStats& stats = capture->GetSceneRenderer().GetStats();
			const bool spatial = std::string(quality) == "high";
			// Medium's Checkerboard reflections need TAA: without it they trace nothing and nothing is waited for.
			CHECK(stats.ScreenSpaceReflections == spatial);
			CHECK_FALSE(stats.ScreenSpaceReflectionsPending);
			if (spatial)
				CHECK(result["waitedFrames"] >= 1);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture's renderer switches draw through a renderer of their own: the views' frames and other captures do not change")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		ViewportRenderer* panel = viewport.GetView(1).GetRenderer();
		REQUIRE(panel);
		const glm::uvec2 panelSize(96, 64);
		// A frame of the Scene view's renderer, read back.
		const auto renderPanel = [&]()
		{
			const std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Automatic,
				static_cast<float>(panelSize.x) / static_cast<float>(panelSize.y));
			REQUIRE(view);
			REQUIRE(panel->Render(context, panelSize, *view, viewport.GetSettings(), view->EditorOverlays, RendererQuality::GetProjectQuality()));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(panel->GetOutputTexture(), image));
			return image.Pixels;
		};
		const std::vector<uint8_t> panelBefore = renderPanel();
		const auto capture = [&](const nlohmann::json& renderer, nlohmann::json* outResult = nullptr)
		{
			nlohmann::json parameters = { { "width", 96 }, { "height", 64 }, { "overlays", false } };
			if (!renderer.is_null())
				parameters["renderer"] = renderer;
			return harness.Capture(parameters, outResult);
		};

		nlohmann::json result;
		const DecodedImage plain = capture(nullptr, &result);
		CHECK(result["renderer"] == nlohmann::json::object());
		// No switch: the capture renderer, today's picture.
		CHECK(capture(nlohmann::json::object()).Pixels == plain.Pixels);
		CHECK(viewport.FindRenderer() == panel);
		// A switch that changes nothing in this scene draws the same picture through the renderer of its own, and the result
		// echoes it.
		const DecodedImage unbatched = capture({ { "BatchAcrossMaterials", false } }, &result);
		CHECK(result["renderer"] == nlohmann::json { { "BatchAcrossMaterials", false } });
		CHECK(unbatched.Pixels == plain.Pixels);
		// The GPU-driven path and the CPU path agree.
		CHECK(harness.CountDifferences(capture({ { "GPUDriven", false } }), plain) == 0);
		// A switch that changes the picture: without the dither the lit faces' codes change by at most one.
		const DecodedImage undithered = capture({ { "DitherOutput", false } });
		CHECK(undithered.Pixels != plain.Pixels);
		CHECK(harness.CountDifferences(undithered, plain) == 0);
		// None of it changed what the editor's view draws, nor today's capture.
		CHECK(renderPanel() == panelBefore);
		CHECK(capture(nullptr).Pixels == plain.Pixels);
		// Captures of the switched renderer release their targets as the capture renderer does.
		const Ref<ViewportRenderer> switched = viewport.GetSwitchedCaptureRenderer(CaptureRendererSwitches { .DitherOutput = false });
		REQUIRE(switched);
		CHECK(switched->GetSize() == glm::uvec2(0, 0));

		// Switches that do not exist, values of the wrong type or range, and live captures are refused without a picture.
		for (const nlohmann::json& wrong : { nlohmann::json { { "Wireframe", true } }, nlohmann::json { { "DitherOutput", 1 } },
			nlohmann::json { { "FXAASubpixel", 0.5 } }, nlohmann::json { { "GlobalIlluminationBounceGain", 2 } }, nlohmann::json(true) })
		{
			CAPTURE(wrong.dump());
			const EditorCommandResult refused = harness.Commands.Execute(context, "viewport.capture", { { "renderer", wrong } });
			CHECK(refused.ErrorKind == EditorCommandError::InvalidParameters);
		}
		CHECK(harness.Commands.Execute(context, "viewport.capture", { { "live", true }, { "camera", "editor" }, { "renderer", { { "DitherOutput", false } } } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Captures switch FXAA's sub-pixel amount and the spatial reflections' resolve for one picture")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", false },
			{ "Vignette", 0.0 }, { "Bloom", false }, { "AntiAliasing", true }, { "AntiAliasingMethod", "FXAA" }, { "ScreenSpaceReflections", true },
			{ "ScreenSpaceReflectionsMaxRoughness", 1.0 } } } } } });
		Scene& scene = *harness.Context.GetActiveScene();
		Entity floor = scene.CreateEntity("Floor");
		floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 1.0f, 20.0f);
		floor.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		Entity box = scene.CreateEntity("Box");
		box.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.5f, 0.0f);
		box.GetComponent<TransformComponent>().Rotation = glm::vec3(0.0f, 0.4f, 0.0f);
		box.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		scene.CreateEntity("Sun").AddComponent<DirectionalLightComponent>();
		harness.Run("camera.set", { { "position", { 0, 2, 6 } }, { "target", { 0, 0, 0 } } });

		const nlohmann::json size = { { "width", 128 }, { "height", 128 }, { "overlays", false }, { "quality", "high" } };
		nlohmann::json result;
		const DecodedImage plain = harness.CaptureLoaded(size, &result);
		CHECK(result["complete"] == true);
		nlohmann::json wide = size;
		wide["renderer"] = { { "FXAASubpixel", 0.75 } };
		const DecodedImage wider = harness.CaptureLoaded(wide, &result);
		CHECK(result["renderer"]["FXAASubpixel"] == 0.75);
		CHECK(wider.Pixels != plain.Pixels);
		nlohmann::json traced = size;
		traced["renderer"] = { { "SpatialReflectionResolve", false } };
		const DecodedImage unresolved = harness.CaptureLoaded(traced, &result);
		CHECK(result["complete"] == true);
		CHECK(unresolved.Pixels != plain.Pixels);
		// The switched renderers drew those; the capture renderer's picture is as before.
		CHECK(harness.CaptureLoaded(size).Pixels == plain.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.capture shows the specular, diffuse and clusters views, alike on the GPU-driven and the CPU path")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		const auto capture = [&](const char* view, bool cpu = false, nlohmann::json* outResult = nullptr)
		{
			nlohmann::json parameters = { { "width", 96 }, { "height", 64 }, { "overlays", false }, { "debugView", view } };
			if (cpu)
				parameters["renderer"] = { { "GPUDriven", false } };
			return harness.Capture(parameters, outResult);
		};
		// The views of one kind of light: no pixel brighter than the lit image's, and the two differ.
		const DecodedImage lit = capture("none");
		nlohmann::json result;
		const DecodedImage specular = capture("specular", false, &result);
		CHECK(result["debugView"]["view"] == "specular");
		CHECK(result["debugView"]["lightingPending"] == false);
		const DecodedImage diffuse = capture("diffuse", false, &result);
		CHECK(result["debugView"]["view"] == "diffuse");
		CHECK(specular.Pixels != diffuse.Pixels);
		int brighter = 0;
		for (int y = 0; y < lit.Height; y++)
		{
			for (int x = 0; x < lit.Width; x++)
			{
				brighter += glm::any(glm::greaterThan(specular.At(x, y), lit.At(x, y) + glm::ivec4(2))) ? 1 : 0;
				brighter += glm::any(glm::greaterThan(diffuse.At(x, y), lit.At(x, y) + glm::ivec4(2))) ? 1 : 0;
			}
		}
		CHECK(brighter == 0);
		CHECK(harness.CountDifferences(capture("specular", true), specular) == 0);
		CHECK(harness.CountDifferences(capture("diffuse", true), diffuse) == 0);

		// The clusters: without point or spot lights every surface lists none; a lamp beside the cube puts it in the clusters
		// it reaches. The bands are the luminance view's colors.
		const LightingViewColors& colors = harness.Context.GetViewport().GetToolSettings().DebugColors.Lighting;
		const auto code = [](const glm::vec4& color) { return glm::ivec3(glm::round(glm::clamp(glm::vec3(color), 0.0f, 1.0f) * 255.0f)); };
		const auto countColor = [](const DecodedImage& image, const glm::ivec3& color)
		{
			int pixels = 0;
			for (int y = 0; y < image.Height; y++)
			{
				for (int x = 0; x < image.Width; x++)
					pixels += glm::ivec3(image.At(x, y)) == color ? 1 : 0;
			}
			return pixels;
		};
		const DecodedImage unlit = capture("clusters", false, &result);
		CHECK(result["debugView"]["view"] == "clusters");
		CHECK(countColor(unlit, code(colors.Luminance[0])) > 0);
		CHECK(countColor(unlit, code(colors.Luminance[1])) == 0);
		harness.Run("entity.create", { { "name", "Lamp" }, { "components", { { "PointLight", { { "Range", 3.0 } } },
			{ "Transform", { { "Translation", { 0.8, 0.0, 1.2 } } } } } } });
		const DecodedImage clusters = capture("clusters", false, &result);
		CHECK(countColor(clusters, code(colors.Luminance[1])) > 0);
		CHECK(result["debugView"]["lighting"]["value"]["median"].get<double>() >= 0.0);
		CHECK(harness.CountDifferences(capture("clusters", true), clusters) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.capture shows the wireframe and culled views in the theme's colors, alike on the GPU-driven and the CPU path")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		// A grain far beyond the cube, far below a pixel: the culled view boxes it.
		harness.Run("entity.create", { { "name", "Grain" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Translation", { 0.0, 0.0, -150.0 } }, { "Scale", { 0.02, 0.02, 0.02 } } } } } } });
		const auto capture = [&](const char* view, bool cpu = false, nlohmann::json* outResult = nullptr)
		{
			// Without occlusion culling, which only the GPU-driven path does: both paths leave out the same.
			nlohmann::json parameters = { { "width", 96 }, { "height", 64 }, { "overlays", false }, { "debugView", view },
				{ "renderer", { { "OcclusionCulling", false } } } };
			if (cpu)
				parameters["renderer"]["GPUDriven"] = false;
			return harness.Capture(parameters, outResult);
		};
		const ViewportDebugColors& colors = harness.Context.GetViewport().GetToolSettings().DebugColors;
		const auto countNear = [](const DecodedImage& image, const glm::vec4& color)
		{
			const glm::ivec3 code = glm::ivec3(glm::round(glm::clamp(glm::vec3(color), 0.0f, 1.0f) * 255.0f));
			int pixels = 0;
			for (int y = 0; y < image.Height; y++)
			{
				for (int x = 0; x < image.Width; x++)
					pixels += glm::ivec3(image.At(x, y)) == code ? 1 : 0;
			}
			return pixels;
		};
		const DecodedImage lit = capture("none");
		nlohmann::json result;
		const DecodedImage culled = capture("culled", false, &result);
		CHECK(result["debugView"]["view"] == "culled");
		CHECK(result["complete"] == true);
		CHECK(result["renderStats"]["sizeCulledProxies"].get<uint32_t>() >= 1);
		CHECK(countNear(culled, colors.Culled[0]) > 0);
		CHECK(countNear(lit, colors.Culled[0]) == 0);
		CHECK(harness.CountDifferences(capture("culled", true), culled) == 0);
		if (Renderer::GetGraphicsDevice().GetInfo().SupportsWireframe)
		{
			const DecodedImage wireframe = capture("wireframe", false, &result);
			CHECK(result["debugView"]["view"] == "wireframe");
			CHECK(result["complete"] == true);
			CHECK(harness.CountDifferences(wireframe, lit) > 0);
			CHECK(harness.CountDifferences(capture("wireframe", true), wireframe) == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.capture traces the path-traced view's samples to the end, the same twice, and names what it leaves out")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		// A dimmer sun: the lamp adds to colors that are not at their brightest yet.
		Entity sun = harness.Context.GetActiveScene()->FindEntityByName("Sun");
		REQUIRE(sun);
		harness.Run("component.set", { { "entity", UUIDToJson(sun.GetUUID()) }, { "component", "DirectionalLight" }, { "values", { { "Intensity", 1.0 } } } });
		harness.Run("entity.create", { { "name", "Lamp" }, { "components", { { "PointLight", { { "Intensity", 1.0 }, { "Range", 3.0 } } },
			{ "Transform", { { "Translation", { 0.8, 0.0, 1.2 } } } } } } });
		harness.Run("entity.create", { { "name", "Stain" }, { "components", { { "Decal", { { "Material", UUIDToJson(BuiltinAssets::DefaultMaterial) } } },
			{ "Transform", { { "Translation", { 0.0, 50.0, 0.0 } } } } } } });
		const nlohmann::json parameters = { { "width", 96 }, { "height", 64 }, { "overlays", false }, { "debugView", "pathTraced" }, { "samples", 48 } };
		if (!Tests::HasRayQueries(gpu))
		{
			// Asked for, it fails and says why; a view that has it saved shows the normal picture.
			const std::string reason = GetPathTracedViewUnavailable();
			CHECK(reason.find("ray tracing") != std::string::npos);
			CHECK(harness.RunFrames("viewport.capture", parameters).Error == reason);
			CHECK(harness.RunFrames("viewport.setSettings", { { "debugView", "pathTraced" } }).Error == reason);
			harness.Context.GetViewport().GetSettings().DebugView = ViewportDebugView::PathTraced;
			nlohmann::json result;
			harness.Capture({ { "width", 96 }, { "height", 64 } }, &result);
			CHECK(result["debugView"]["view"] == "none");
			CHECK(gpu.GetNewErrorCount() == 0);
			return;
		}
		nlohmann::json result;
		const DecodedImage first = harness.Capture(parameters, &result);
		CHECK(result["debugView"]["view"] == "pathTraced");
		const nlohmann::json& path = result["debugView"]["pathTracing"];
		CHECK(path["samples"] == 48);
		CHECK(path["requestedSamples"] == 48);
		CHECK(path["waitingMeshes"] == 0);
		CHECK(path["waitingTextures"] == 0);
		CHECK(path["notShown"] == "1 decal");
		CHECK(result["complete"] == true);
		CHECK(result["incomplete"] == nlohmann::json::array());
		// The lit cube over the dark background.
		CHECK(first.At(48, 32).r > 100);
		CHECK(first.At(1, 1).r < 40);
		// The lamp beside the cube's right half lights it as in the normal picture, which it is not under another name.
		nlohmann::json plain = parameters;
		plain.erase("debugView");
		plain.erase("samples");
		const DecodedImage normal = harness.Capture(plain);
		CHECK(first.At(54, 32).r > first.At(42, 32).r + 20);
		CHECK(std::abs(normal.At(54, 32).r - first.At(54, 32).r) < 20);
		CHECK(normal.Pixels != first.Pixels);
		// Taken again, whatever its frames' budgets were, to the bit.
		const DecodedImage second = harness.Capture(parameters);
		CHECK(second.Pixels == first.Pixels);
		// The capture's renderer let its memory go.
		const Ref<ViewportRenderer> renderer = harness.Context.GetViewport().GetPathTracedCaptureRenderer({});
		REQUIRE(renderer);
		CHECK(renderer->GetSize() == glm::uvec2(0));
		CHECK_FALSE(renderer->GetSceneRenderer().GetRayTracingScene());
		// While one capture holds it, another gets a renderer of its own.
		CHECK(harness.Context.GetViewport().GetPathTracedCaptureRenderer({}) != renderer);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A path-traced capture waits for the textures rays meet, and says which it took its picture without")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Tests::HasRayQueries(gpu))
			return;
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewportPathTracedTextures") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		harness.AddScene();
		ReadbackImage white;
		white.Width = 256;
		white.Height = 256;
		white.Format = nvrhi::Format::RGBA8_UNORM;
		white.BytesPerPixel = 4;
		white.Pixels.assign(size_t(256) * 256 * 4, 255);
		const std::optional<std::vector<uint8_t>> png = ImageWriter::EncodePNG(white);
		REQUIRE(png);
		const std::filesystem::path source = Tests::CreateTemporaryDirectory("ViewportPathTracedTexturesSource") / "White.png";
		REQUIRE(FileSystem::WriteBytes(source, *png));
		harness.Run("asset.import", { { "file", FileSystem::ToUTF8(source) }, { "directory", "Textures" } });
		const AssetHandle texture = harness.Context.GetAssetManager()->FindAssetByPath("Textures/White.png");
		REQUIRE(texture.IsValid());
		const nlohmann::json material = harness.Run("material.create", { { "path", "Materials/White.stmat" } });
		const AssetHandle handle = harness.Context.GetAssetManager()->FindAssetByPath("Materials/White.stmat");
		REQUIRE_MESSAGE(handle.IsValid(), material.dump());
		Entity cube = harness.Context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);
		harness.Run("component.set", { { "entity", UUIDToJson(cube.GetUUID()) }, { "component", "MeshRenderer" }, { "values", { { "Material", UUIDToJson(handle) } } } });
		nlohmann::json parameters = { { "width", 64 }, { "height", 64 }, { "overlays", false }, { "debugView", "pathTraced" }, { "samples", 4 }, { "waitForAssets", false } };
		// The material is there, and names its texture only once every reading thread is held.
		REQUIRE(harness.Context.GetAssetManager()->LoadAssetSync(handle));
		MaterialProperties textured;
		textured.BaseColorMap = texture;
		nlohmann::json result;
		EditorCommandResult compared;
		{
			const Tests::GatedJobSystem jobs; // The test has none otherwise: loads run at once
			const Tests::IOGate gate;
			REQUIRE(harness.Context.GetAssetManager()->GetAssetState(texture) == AssetState::Unloaded);
			REQUIRE(harness.Context.GetAssetManager()->ReplaceLoadedAsset(handle, Material::Create(textured)));
			harness.Capture(parameters, &result);
			compared = harness.RunFrames("viewport.comparePathTraced", { { "width", 64 }, { "height", 64 }, { "samples", 4 } });
		}
		// A comparison says so too, of its path-traced picture by the place in its own answer.
		INFO(compared.Error);
		REQUIRE(compared.Success);
		CHECK(compared.Value["complete"] == false);
		CHECK(compared.Value["pathTraced"]["waitingTextures"] == 1);
		CHECK(compared.Value["pathTraced"]["incomplete"].dump().find("\"/pathTraced/waitingTextures\"") != std::string::npos);
		CHECK(compared.Value["normal"]["incomplete"].dump().find("pathTraced") == std::string::npos);
		CHECK(result["debugView"]["pathTracing"]["waitingTextures"] == 1);
		CHECK(result["incomplete"].dump().find("/debugView/pathTracing/waitingTextures") != std::string::npos);
		CHECK(result["complete"] == false);
		parameters.erase("waitForAssets");
		harness.Capture(parameters, &result);
		CHECK(result["debugView"]["pathTracing"]["waitingTextures"] == 0);
		CHECK(result["debugView"]["pathTracing"]["samples"] == 4);
		CHECK(result["incomplete"] == nlohmann::json::array());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.comparePathTraced says how far the normal picture's light lies from the path-traced one, and where")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		if (!Tests::HasRayQueries(gpu))
		{
			CHECK(harness.RunFrames("viewport.comparePathTraced", {}).Error == GetPathTracedViewUnavailable());
			CHECK(gpu.GetNewErrorCount() == 0);
			return;
		}
		// A floor in a black night with a lamp over it: its light alone, alike in both but for what the cube sends back.
		AddNightWithLamp(harness);
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewportComparePathTraced");
		nlohmann::json parameters = { { "width", 128 }, { "height", 96 }, { "samples", 256 }, { "position", { 0, 3, 5 } }, { "target", { 0, 0, 0 } } };
		const auto compare = [&](const nlohmann::json& asked)
		{
			const EditorCommandResult result = harness.RunFrames("viewport.comparePathTraced", asked);
			INFO(result.Error);
			REQUIRE(result.Success);
			return result.Value;
		};
		parameters["path"] = FileSystem::ToUTF8(directory / "Difference.png");
		const nlohmann::json lamp = compare(parameters);
		MESSAGE("A lamp: bias ", lamp["bias"].get<float>(), ", areas ", lamp["error"]["areas"].get<float>(), ", median ", lamp["stops"]["median"].get<float>(), " stops");
		CHECK(std::abs(lamp["bias"].get<float>()) < 0.05f);
		CHECK(lamp["error"]["areas"].get<float>() < 0.15f);
		CHECK(lamp["stops"]["median"].get<float>() < 0.05f);
		CHECK(lamp["complete"] == true);
		CHECK(lamp["pathTraced"]["samples"] == 256);
		CHECK(lamp["pathTraced"]["notShown"] == "");
		CHECK(lamp["camera"] == "custom");
		CHECK(lamp["width"] == 128);
		CHECK(std::filesystem::exists(directory / "Difference.png"));
		// Nothing is written over unasked.
		CHECK(harness.RunFrames("viewport.comparePathTraced", parameters).Error.find("'path'") != std::string::npos);
		parameters["overwrite"] = true;
		CHECK(compare(parameters)["complete"] == true);
		parameters.erase("overwrite");
		parameters.erase("path");

		// Under temporal anti-aliasing and automatic exposure, as real scenes are drawn, the light is the same.
		const UUID post = harness.Context.GetActiveScene()->FindEntityByName("PostProcess").GetUUID();
		harness.Run("component.set", { { "entity", UUIDToJson(post) }, { "component", "PostProcess" },
			{ "values", { { "AntiAliasing", true }, { "AntiAliasingMethod", "TAA" }, { "AutoExposure", true } } } });
		const nlohmann::json temporal = compare(parameters);
		MESSAGE("With TAA and automatic exposure: bias ", temporal["bias"].get<float>(), ", areas ", temporal["error"]["areas"].get<float>());
		CHECK(harness.Context.GetViewport().GetCaptureRenderer()->GetSceneRenderer().GetStats().TemporalAntiAliasing);
		CHECK(harness.Context.GetViewport().GetCaptureRenderer()->GetSceneRenderer().GetStats().PreExposure != 1.0f);
		CHECK(temporal["complete"] == true);
		CHECK(std::abs(temporal["bias"].get<float>() - lamp["bias"].get<float>()) < 0.01f);
		CHECK(std::abs(temporal["error"]["areas"].get<float>() - lamp["error"]["areas"].get<float>()) < 0.02f);
		CHECK(std::abs(temporal["normal"]["meanNits"].get<float>() / lamp["normal"]["meanNits"].get<float>() - 1.0f) < 0.01f);
		harness.Run("component.set", { { "entity", UUIDToJson(post) }, { "component", "PostProcess" },
			{ "values", { { "AntiAliasing", false }, { "AutoExposure", false } } } });

		// A glowing block, whose light the normal picture lacks: too dark, most beside the block.
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" }, { "force", true } });
		harness.AddScene();
		harness.Run("entity.delete", { { "entities", { UUIDToJson(harness.Context.GetActiveScene()->FindEntityByName("Sun").GetUUID()) } } });
		harness.Run("entity.create", { { "name", "Sky" }, { "components", { { "SkyLight", { { "AmbientColor", { 0, 0, 0 } } } } } } });
		harness.Run("entity.create", { { "name", "Floor" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } },
			{ "Transform", { { "Translation", { 0, -0.5, 0 } }, { "Scale", { 40, 1, 40 } } } } } } });
		harness.Run("material.create", { { "path", "Materials/Glow.stmat" }, { "properties", { { "EmissiveColor", { 50, 50, 50 } } } } });
		const AssetHandle glow = harness.Context.GetAssetManager()->FindAssetByPath("Materials/Glow.stmat");
		REQUIRE(glow.IsValid());
		harness.Run("component.set", { { "entity", UUIDToJson(harness.Context.GetActiveScene()->FindEntityByName("Cube").GetUUID()) }, { "component", "MeshRenderer" },
			{ "values", { { "Material", UUIDToJson(glow) } } } });
		const nlohmann::json panel = compare(parameters);
		MESSAGE("A glowing block: bias ", panel["bias"].get<float>(), ", furthest ", panel["furthest"].dump(), ", beyond the range ",
			panel["stops"]["beyondRange"].get<float>());
		CHECK(panel["stops"]["beyondRange"].get<float>() > 0.1f);
		// The floor at the block's foot, on whichever side, not the dark further out.
		const glm::vec2 foot(64.0f, 52.0f);
		CHECK(glm::distance(glm::vec2(panel["furthest"]["x"].get<float>(), panel["furthest"]["y"].get<float>()), foot) < 24.0f);
		// A wider range pales the picture, which has as much beyond it as the numbers say.
		nlohmann::json wide = parameters;
		wide["rangeStops"] = 10.0;
		const nlohmann::json pale = compare(wide);
		CHECK(pale["stops"]["range"] == 10.0);
		CHECK(pale["stops"]["beyondRange"].get<float>() < panel["stops"]["beyondRange"].get<float>());
		CHECK(pale["bias"].get<float>() == doctest::Approx(panel["bias"].get<float>()).epsilon(0.001));
		CHECK(panel["bias"].get<float>() < -0.05f);
		CHECK(panel["error"]["areas"].get<float>() > lamp["error"]["areas"].get<float>());
		CHECK(panel["furthest"]["stops"].get<float>() < -1.0f);
		CHECK(panel["normal"]["meanNits"].get<float>() < panel["pathTraced"]["meanNits"].get<float>());
		const std::optional<std::vector<uint8_t>> png = Base64::Decode(panel["Image"]["Data"].get<std::string>());
		REQUIRE(png);
		const DecodedImage difference = DecodePNG(*png);
		const glm::ivec4 furthest = difference.At(panel["furthest"]["x"].get<int>(), panel["furthest"]["y"].get<int>());
		CHECK(furthest.b > furthest.r + 50); // Blue: too dark
		// The scene's own camera, at a quality of the comparison's.
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 1, 6 } } } } } } });
		const nlohmann::json fromScene = compare({ { "width", 64 }, { "height", 48 }, { "samples", 16 }, { "camera", "scene" }, { "quality", "low" } });
		CHECK(fromScene["camera"] == "scene");
		CHECK(fromScene["bias"].get<float>() < -0.05f);

		// The renderers' memory is given back.
		CHECK(harness.Context.GetViewport().GetPathTracedCaptureRenderer({})->GetSize() == glm::uvec2(0));
		CHECK(harness.Context.GetViewport().GetCaptureRenderer()->GetSize() == glm::uvec2(0));
		// A running game would show two moments; a paused one is one.
		harness.Run("play.start");
		CHECK(harness.RunFrames("viewport.comparePathTraced", parameters).Error.find("Pause it first") != std::string::npos);
		harness.Run("play.pause", { { "paused", true } });
		CHECK(compare(parameters)["complete"] == true);
		harness.Run("play.stop");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.comparePathTraced finds nothing wrong with a sky that has the sun in it, whatever smooths its edge")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Tests::HasRayQueries(gpu))
			return;
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		Scene& scene = *harness.Context.GetActiveScene();
		Entity sun = scene.FindEntityByName("Sun");
		REQUIRE(sun);
		const glm::vec3 toSun = glm::normalize(glm::vec3(0.3f, 0.5f, -1.0f));
		sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(-toSun);
		sun.GetComponent<DirectionalLightComponent>().Intensity = 100'000.0f;
		sun.MarkModified<TransformComponent>();
		sun.MarkModified<DirectionalLightComponent>();
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
		Entity post = scene.FindEntityByName("PostProcess");
		REQUIRE(post);
		const glm::vec3 position(0.0f, 20.0f, 0.0f);
		const glm::vec3 target = position + toSun * 10.0f;
		for (const bool temporal : { false, true })
		{
			CAPTURE(temporal);
			PostProcessComponent& settings = post.GetComponent<PostProcessComponent>();
			settings.AntiAliasing = temporal;
			settings.AntiAliasingMethod = AntiAliasingMode::TAA;
			settings.AutoExposure = true; // Else the light of the disk is cut off at the most the image can hold
			post.MarkModified<PostProcessComponent>();
			const EditorCommandResult result = harness.RunFrames("viewport.comparePathTraced", { { "width", 160 }, { "height", 120 }, { "samples", 256 },
				{ "position", { position.x, position.y, position.z } }, { "target", { target.x, target.y, target.z } }, { "fov", 20.0 } });
			INFO(result.Error);
			REQUIRE(result.Success);
			MESSAGE("The sun in view, TAA ", temporal, ": bias ", result.Value["bias"].get<float>(), ", areas ", result.Value["error"]["areas"].get<float>(), ", ",
				result.Value["bright"].dump(), ", ", result.Value["normal"]["meanNits"].get<float>(), " nits");
			CHECK(result.Value["complete"] == true);
			CHECK(result.Value["bright"]["areas"].get<float>() > 0.0f); // The disk is there, and is what the limit is for
			CHECK(std::abs(result.Value["bias"].get<float>()) < 0.02f);
			CHECK(result.Value["error"]["areas"].get<float>() < 0.05f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.comparePathTraced compares one state of one scene from one place, whatever happens between its pictures")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Tests::HasRayQueries(gpu))
			return;
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		AddNightWithLamp(harness);
		harness.Run("camera.set", { { "position", { 0, 3, 5 } }, { "target", { 0, 0, 0 } } });
		const nlohmann::json parameters = { { "width", 128 }, { "height", 96 }, { "samples", 2048 }, { "camera", "editor" } };
		const EditorCommandResult rested = harness.RunFrames("viewport.comparePathTraced", parameters);
		INFO(rested.Error);
		REQUIRE(rested.Success);

		// Runs the comparison and `act` between its pictures: in the first frame after its path-traced renderer drew, or in every one from then on.
		const ViewportRenderer* traced = harness.Context.GetViewport().GetPathTracedCaptureRenderer({}).get();
		const auto disturb = [&](const std::function<void()>& act, bool always = false)
		{
			std::optional<EditorCommandResult> completed;
			harness.Runner.Run(harness.Context, harness.Commands, "viewport.comparePathTraced", parameters,
				[&completed](const EditorCommandResult& result) { completed = result; });
			uint32_t acts = 0;
			REQUIRE(harness.RunDeviceFramesUntil([&completed]() { return completed.has_value(); }, [&]()
			{
				if (traced->GetSize() != glm::uvec2(0) && (acts == 0 || always))
				{
					act();
					acts++;
				}
			}));
			CHECK(acts > 0);
			CHECK(harness.Context.GetViewport().GetPathTracedCaptureRenderer({})->GetSize() == glm::uvec2(0));
			CHECK(harness.Context.GetViewport().GetCaptureRenderer()->GetSize() == glm::uvec2(0));
			return *completed;
		};

		// The person turns the camera away: both pictures stay those of the view the command found.
		const EditorCommandResult turned = disturb([&]() { harness.Run("camera.set", { { "position", { 0, 3, 5 } }, { "target", { 0, 30, 0 } } }); });
		INFO(turned.Error);
		REQUIRE(turned.Success);
		CHECK(turned.Value["bias"] == rested.Value["bias"]);
		CHECK(turned.Value["pathTraced"]["meanNits"] == rested.Value["pathTraced"]["meanNits"]);
		CHECK(turned.Value["view"] == rested.Value["view"]);
		harness.Run("camera.set", { { "position", { 0, 3, 5 } }, { "target", { 0, 0, 0 } } });

		// The lamp at half its light: both pictures are taken again, not one before and one after.
		const UUID lamp = harness.Context.GetActiveScene()->FindEntityByName("Lamp").GetUUID();
		const auto setIntensity = [&](float intensity)
		{
			harness.Run("component.set", { { "entity", UUIDToJson(lamp) }, { "component", "PointLight" }, { "values", { { "Intensity", intensity } } } });
		};
		const EditorCommandResult dimmed = disturb([&]() { setIntensity(150.0f); });
		INFO(dimmed.Error);
		REQUIRE(dimmed.Success);
		MESSAGE("Bias ", rested.Value["bias"].get<float>(), ", with the lamp dimmed between the pictures ", dimmed.Value["bias"].get<float>());
		CHECK(std::abs(dimmed.Value["bias"].get<float>() - rested.Value["bias"].get<float>()) < 0.01f);
		CHECK(dimmed.Value["normal"]["meanNits"].get<float>() / rested.Value["normal"]["meanNits"].get<float>() == doctest::Approx(0.5f).epsilon(0.01));

		// A change without an undo step, as a paused game's.
		Entity cube = harness.Context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);
		float height = 0.0f;
		const EditorCommandResult restless = disturb([&]()
		{
			cube.GetComponent<TransformComponent>().Translation.y = height += 0.001f;
			cube.MarkModified<TransformComponent>();
		}, true);
		CHECK_FALSE(restless.Success);
		CHECK(restless.Error.find("kept changing") != std::string::npos);

		const EditorCommandResult started = disturb([&]() { harness.Run("play.start"); });
		CHECK_FALSE(started.Success);
		CHECK(started.Error.find("started to run") != std::string::npos);
		harness.Run("play.stop");
		const EditorCommandResult replaced = disturb([&]() { harness.Run("scene.new", { { "force", true } }); });
		CHECK_FALSE(replaced.Success);
		CHECK(replaced.Error.find("Another scene") != std::string::npos);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Two path-traced captures at once each finish their own picture")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Tests::HasRayQueries(gpu))
			return;
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		std::vector<EditorCommandResult> results;
		const auto start = [&](const nlohmann::json& target)
		{
			harness.Runner.Run(harness.Context, harness.Commands, "viewport.capture", { { "width", 64 }, { "height", 64 }, { "overlays", false },
				{ "debugView", "pathTraced" }, { "samples", 256 }, { "position", { 0, 0, 4 } }, { "target", target } },
				[&results](const EditorCommandResult& result) { results.push_back(result); });
		};
		start({ 0, 0, 0 });
		start({ 1, 0, 0 });
		REQUIRE(harness.RunDeviceFramesUntil([&results]() { return results.size() == 2; }));
		for (const EditorCommandResult& result : results)
		{
			INFO(result.Error);
			REQUIRE(result.Success);
			CHECK(result.Value["debugView"]["pathTracing"]["samples"] == 256);
			CHECK(result.Value["complete"] == true);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A path-traced capture of a scene that never rests ends with the samples it has and says so")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Tests::HasRayQueries(gpu))
			return;
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		std::optional<EditorCommandResult> completed;
		harness.Runner.Run(harness.Context, harness.Commands, "viewport.capture", { { "width", 64 }, { "height", 64 }, { "debugView", "pathTraced" },
			{ "samples", 16384 } }, [&completed](const EditorCommandResult& result) { completed = result; });
		Entity cube = harness.Context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);
		int moves = 0;
		REQUIRE(harness.RunDeviceFramesUntil([&completed]() { return completed.has_value(); }, [&]()
		{
			cube.GetComponent<TransformComponent>().Translation.x = static_cast<float>(moves++ % 100) * 0.001f;
			cube.MarkModified<TransformComponent>();
		}));
		INFO(completed->Error);
		REQUIRE(completed->Success);
		CHECK(completed->Value["debugView"]["pathTracing"]["samples"].get<uint32_t>() < 16384);
		CHECK(completed->Value["complete"] == false);
		CHECK(completed->Value["incomplete"].dump().find("/debugView/pathTracing/samples") != std::string::npos);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture of a scene with sixteen shadowed point lights shows every light's shadow in its first complete frame")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", false },
			{ "Vignette", 0.0 }, { "Bloom", false }, { "AmbientOcclusion", false }, { "AntiAliasing", false } } } } } });
		Scene& scene = *harness.Context.GetActiveScene();
		Entity floor = scene.CreateEntity("Floor");
		floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
		floor.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		std::vector<Entity> lamps;
		std::vector<glm::vec3> shadowCenters;
		for (int index = 0; index < 16; index++)
		{
			const glm::vec3 position(static_cast<float>(index % 4) * 5.0f - 7.5f, 3.0f, static_cast<float>(index / 4) * 5.0f - 7.5f);
			Entity lamp = scene.CreateEntity("Lamp");
			lamp.GetComponent<TransformComponent>().Translation = position;
			PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
			light.Intensity = 30.0f;
			light.Range = 4.5f;
			light.CastShadows = true;
			lamps.push_back(lamp);
			// A cube halfway down, offset along X: its shadow twice as far along X on the floor.
			Entity cube = scene.CreateEntity("Cube");
			cube.GetComponent<TransformComponent>().Translation = position + glm::vec3(0.5f, -1.5f, 0.0f);
			cube.GetComponent<TransformComponent>().Scale = glm::vec3(0.8f);
			cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
			shadowCenters.push_back(position + glm::vec3(1.0f, -3.0f, 0.0f));
		}
		harness.Run("camera.set", { { "position", { 1, 24, 14 } }, { "target", { 0, 0, 0 } } });
		const nlohmann::json parameters = { { "width", 256 }, { "height", 256 }, { "overlays", false } };

		// The capture renderer draws every view of every light in its first frame: nothing to wait for.
		nlohmann::json result;
		const DecodedImage shadowed = harness.CaptureLoaded(parameters, &result);
		CHECK(result["localShadowViewsPending"] == 0);
		CHECK(result["reflectionProbesPending"] == 0);
		CHECK(result["waitedFrames"] == 0);
		CHECK(result["renderStats"]["localShadowLights"] == 16);
		CHECK(result["renderStats"]["localShadowViewsDrawn"] == 96);
		ViewportRenderer* capture = harness.Context.GetViewport().GetCaptureRenderer();
		REQUIRE(capture);
		// The capture draws at the quality of the view it shows (the Scene view's, the project's by default), with that view's
		// atlas: captures match their views.
		CHECK(capture->GetSceneRenderer().GetQuality().HasSameKnobs(ResolveViewportQuality(harness.Context.GetViewport().GetSettings().Quality)));
		CHECK_FALSE(capture->GetSceneRenderer().GetSpecification().SpreadLightingUpdates);
		CHECK(capture->GetSceneRenderer().GetLocalShadowAtlas() == nullptr); // Released with the targets after the picture

		for (Entity lamp : lamps)
		{
			lamp.GetComponent<PointLightComponent>().CastShadows = false;
			lamp.MarkModified<PointLightComponent>();
		}
		const DecodedImage lit = harness.CaptureLoaded(parameters, &result);
		const SceneCamera camera = harness.Context.GetViewport().GetCamera().GetSceneCamera(1.0f);
		for (size_t index = 0; index < lamps.size(); index++)
		{
			CAPTURE(index);
			CHECK(MeanLumaAround(shadowed, camera, shadowCenters[index]) < MeanLumaAround(lit, camera, shadowCenters[index]) * 0.7);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture waits for reflection probes whose captures are loading only with waitForAssets")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewportCaptureProbe") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		// The probe's capture: a texture of the project no render requested yet, so it is still loading in the first frame.
		const std::optional<std::vector<uint8_t>> hdr = ImageWriter::EncodeHDR(4, 2, std::vector<float>(24, 0.5f));
		REQUIRE(hdr);
		const std::filesystem::path source = Tests::CreateTemporaryDirectory("ViewportCaptureProbeSource") / "Probe.hdr";
		REQUIRE(FileSystem::WriteBytes(source, *hdr));
		harness.Run("asset.import", { { "file", FileSystem::ToUTF8(source) }, { "directory", "Lighting" } });
		const AssetHandle capture = harness.Context.GetAssetManager()->FindAssetByPath("Lighting/Probe.hdr");
		REQUIRE(capture.IsValid());
		harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", false },
			{ "Vignette", 0.0 }, { "Bloom", false }, { "AmbientOcclusion", false }, { "AntiAliasing", false } } } } } });
		harness.Run("entity.create", { { "name", "Probe" }, { "components", { { "ReflectionProbe", { { "Extents", { 5, 5, 5 } },
			{ "Capture", UUIDToJson(capture) } } } } } });
		harness.Run("entity.create", { { "name", "Ball" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::SphereMesh) } } } } } });
		harness.Run("camera.set", { { "position", { 0, 0, 3 } }, { "target", { 0, 0, 0 } } });
		// Taken at once: a sun without shadows (else the preview's sun casts them), so no cascades whose fit to the view it waits for.
		harness.Run("entity.create", { { "name", "Sun" }, { "components", { { "DirectionalLight", { { "Intensity", 3.0 }, { "CastShadows", false } } } } } });

		// Without waitForAssets the picture is taken at once, the probe reported as pending.
		nlohmann::json result;
		harness.Capture({ { "width", 64 }, { "height", 64 }, { "overlays", false }, { "waitForAssets", false } }, &result);
		CHECK(result["reflectionProbesPending"] == 1);
		CHECK(result["waitedFrames"] == 0);
		// The result says the picture lacks the probe's light.
		{
			const nlohmann::json incomplete = result["incomplete"];
			const std::string listed = incomplete.dump();
			CAPTURE(listed);
			CHECK(std::find(incomplete.begin(), incomplete.end(), nlohmann::json("/reflectionProbesPending")) != incomplete.end());
			CHECK(result["complete"] == false);
		}
		// With it, the capture renders again until the probe's capture loaded and was converted.
		harness.Capture({ { "width", 64 }, { "height", 64 }, { "overlays", false } }, &result);
		CHECK(result["reflectionProbesPending"] == 0);
		CHECK(result["renderStats"]["reflectionProbes"] == 1);
		CHECK(result["incomplete"] == nlohmann::json::array());
		CHECK(result["complete"] == true);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The selection outline has the color of the viewport's settings")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		Entity cube = harness.Context.GetActiveScene()->FindEntityByName("Cube");
		REQUIRE(cube);
		harness.Context.Select(cube.GetUUID());
		// The outline is the only overlay.
		ViewportSettings& settings = harness.Context.GetViewport().GetSettings();
		ViewportToolSettings& toolSettings = harness.Context.GetViewport().GetToolSettings();
		settings.ShowGrid = false;
		settings.ShowSceneGizmos = false;
		REQUIRE(settings.ShowSelectionOutline);

		// The editor's UI sets the color (its theme's accent); outlines are drawn in exact display colors.
		const auto countPixels = [](const DecodedImage& image, const glm::ivec3& color)
		{
			int count = 0;
			for (int y = 0; y < image.Height; y++)
			{
				for (int x = 0; x < image.Width; x++)
					count += glm::all(glm::lessThanEqual(glm::abs(glm::ivec3(image.At(x, y)) - color), glm::ivec3(24))) ? 1 : 0;
			}
			return count;
		};
		const glm::ivec3 magenta(255, 0, 255);
		const glm::ivec3 cyan(0, 255, 255);
		toolSettings.SelectionColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
		const DecodedImage first = harness.Capture({ { "width", 64 }, { "height", 64 }, { "overlays", true } });
		toolSettings.SelectionColor = glm::vec4(0.0f, 1.0f, 1.0f, 1.0f);
		const DecodedImage second = harness.Capture({ { "width", 64 }, { "height", 64 }, { "overlays", true } });
		CHECK(countPixels(first, magenta) > 20);
		CHECK(countPixels(first, cyan) == 0);
		CHECK(countPixels(second, cyan) > 20);
		CHECK(countPixels(second, magenta) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Captures keep nothing resident: what only a capture showed can be evicted, and a closed project's assets go")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("CaptureResidency") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" }, { "template", "basic3d" } });
		std::weak_ptr<AssetManagerBase> closed = AssetManager::GetActive();
		{
			const Ref<AssetManagerBase> manager = closed.lock();
			REQUIRE(manager);
			const AssetHandle ground = manager->FindAssetByPath("Materials/Ground.stmat");
			REQUIRE(ground.IsValid());

			// Only the capture renderer draws here (no viewport panel): its last frame showed the ground's material.
			harness.CaptureLoaded({ { "width", 64 }, { "height", 64 } });
			REQUIRE(manager->GetAssetState(ground) == AssetState::Ready);
			// The editor's frames go on without captures: what the capture used goes like anything else no longer used.
			const uint32_t grace = manager->GetEvictionGraceFrames();
			for (uint32_t frame = 0; frame <= grace; frame++)
				harness.Context.Update(Timestep(1.0f / 60.0f));
			CHECK(manager->TrimUnused(grace) > 0);
			CHECK(manager->GetAssetState(ground) == AssetState::Unloaded);
			harness.CaptureLoaded({ { "width", 64 }, { "height", 64 } });
			CHECK(manager->GetAssetState(ground) == AssetState::Ready);
		}

		// The project closes after a capture: its asset manager goes with it, whatever the capture renderer drew last.
		harness.Run("project.close");
		CHECK(closed.expired());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture counts a texture at its tail as loaded and reports the levels a texture budget keeps from it")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		// The capture under a budget renders on 120 frames.
		harness.DeviceFrames = &gpu;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("CaptureMipBudget") / "Game";
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" }, { "template", "basic3d" } });
		harness.Run("project.close");
		// A 1024x1024 texture of fine stripes, imported as the project opens: a view close to it wants its finer levels.
		constexpr uint32_t size = 1024;
		std::vector<uint8_t> pixels(size * size * 4, 255);
		for (uint32_t y = 0; y < size; y++)
		{
			for (uint32_t x = 0; x < size; x++)
			{
				const uint8_t value = (x / 4) % 2 == 0 ? 40 : 220;
				for (uint32_t channel = 0; channel < 3; channel++)
					pixels[(static_cast<size_t>(y) * size + x) * 4 + channel] = value;
			}
		}
		REQUIRE(FileSystem::WriteBytes(directory / "Assets" / "Textures" / "Stripes.png", Tests::EncodePNG(size, size, pixels)));
		const EditorCommandResult opened = harness.RunFrames("project.open", { { "path", FileSystem::ToUTF8(directory) } });
		REQUIRE_MESSAGE(opened.Success, opened.Error);
		const AssetHandle stripes = harness.Context.GetAssetManager()->FindAssetByPath("Textures/Stripes.png");
		REQUIRE(stripes.IsValid());
		const nlohmann::json material = harness.Run("material.create", { { "path", "Materials/Stripes.stmat" },
			{ "properties", { { "BaseColorMap", UUIDToJson(stripes) }, { "Unlit", true } } } });
		harness.Run("entity.create", { { "name", "Floor" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) },
			{ "Material", material["asset"] } } }, { "Transform", { { "Translation", { 0, 0.05, 0 } }, { "Scale", { 4, 1, 4 } } } } } } });
		harness.Run("camera.set", { { "position", { 0, 2, 2 } }, { "target", { 0, 0, 0 } } });
		const nlohmann::json parameters = { { "width", 320 }, { "height", 180 }, { "overlays", false }, { "debugView", "mip" } };
		const auto lacking = [](const nlohmann::json& result)
		{
			const nlohmann::json& perShortfall = result["debugView"]["entitiesPerMipShortfall"];
			return perShortfall[1].get<int>() + perShortfall[2].get<int>() + perShortfall[3].get<int>();
		};

		// Within 10 KB of textures the stripes keep at most their 64x64 level. The texture's tail is resident, so it is no
		// pending asset; it lacks the levels the view wants, so the capture waits its bounded frames for them and reports it.
		harness.Run("asset.setBudget", { { "gpuTexturesMB", 0.01 } });
		nlohmann::json budgeted;
		harness.Capture(parameters, &budgeted);
		CHECK(budgeted["pendingAssets"] == 0);
		CHECK(budgeted["texturesBelowWanted"] == 1);
		CHECK(budgeted["waitedFrames"] == 120);
		CHECK(lacking(budgeted) == 1);

		// With the budget back, the capture waits until the levels arrive and lacks none.
		harness.Run("asset.setBudget", { { "reset", true } });
		nlohmann::json whole;
		harness.Capture(parameters, &whole);
		CHECK(whole["pendingAssets"] == 0);
		CHECK(whole["texturesBelowWanted"] == 0);
		CHECK(whole["waitedFrames"].get<int>() < 120);
		CHECK(lacking(whole) == 0);
		CHECK(whole["debugView"]["entitiesPerMipShortfall"][0].get<int>() >= 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.capture shows the LOD, streaming, mip and motion debug views")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		// The motion view's capture renders exactly one frame more (the sun's cascades add none).
		// No overlays: the debug views apply without them.
		const nlohmann::json size = { { "width", 64 }, { "height", 64 }, { "overlays", false } };
		auto withView = [&size](const char* view)
		{
			nlohmann::json parameters = size;
			parameters["debugView"] = view;
			return parameters;
		};

		nlohmann::json result;
		const DecodedImage plain = harness.Capture(withView("none"), &result);
		CHECK(result["debugView"]["view"] == "none");
		CHECK(result["debugView"]["tintedEntities"] == 0);

		// The cube (a built-in mesh with one level of detail) is drawn at level 0: tinted in that level's color.
		ViewportDebugColors& colors = harness.Context.GetViewport().GetToolSettings().DebugColors;
		colors.LOD[0] = glm::vec4(0.0f, 1.0f, 0.0f, 1.0f);
		const DecodedImage lod = harness.Capture(withView("lod"), &result);
		CHECK(result["debugView"]["view"] == "lod");
		CHECK(result["debugView"]["tintedEntities"] == 1);
		CHECK(result["debugView"]["entitiesPerLOD"] == nlohmann::json::array({ 1, 0, 0, 0 }));
		CHECK(lod.At(32, 32) == glm::ivec4(0, 255, 0, 255));
		CHECK(lod.At(1, 1) == plain.At(1, 1)); // The background is untouched
		CHECK(harness.CountDifferences(lod, plain) > 50);

		// Nothing is loading: the streaming view tints nothing.
		const DecodedImage streaming = harness.Capture(withView("streaming"), &result);
		CHECK(result["debugView"]["view"] == "streaming");
		CHECK(result["debugView"]["tintedEntities"] == 0);
		CHECK(result["debugView"]["pendingEntities"] == 0);
		CHECK(result["debugView"]["placeholderBoxes"] == 0);
		CHECK(harness.CountDifferences(streaming, plain) == 0);

		// The cube's default material has no textures, so no mip levels are missing: the mip view tints nothing.
		const DecodedImage mip = harness.Capture(withView("mip"), &result);
		CHECK(result["debugView"]["view"] == "mip");
		CHECK(result["debugView"]["tintedEntities"] == 0);
		CHECK(result["debugView"]["entitiesPerMipShortfall"] == nlohmann::json::array({ 0, 0, 0, 0 }));
		CHECK(harness.CountDifferences(mip, plain) == 0);

		// The motion view renders a frame more, against which nothing moved: the image darkened, nothing tinted.
		const DecodedImage motion = harness.Capture(withView("motion"), &result);
		CHECK(result["debugView"]["view"] == "motion");
		CHECK(result["waitedFrames"] == 1);
		CHECK(result["debugView"]["tintedEntities"] == 0);
		CHECK(harness.CountDifferences(motion, plain) > 50);
		for (const glm::ivec2 pixel : { glm::ivec2(1, 1), glm::ivec2(32, 32) })
		{
			const glm::ivec4 expected(glm::vec4(plain.At(pixel.x, pixel.y)) * 0.35f + 0.5f);
			for (int channel = 0; channel < 3; channel++)
				CHECK(std::abs(motion.At(pixel.x, pixel.y)[channel] - expected[channel]) <= 1);
		}

		// Captures default to the viewport's debug view; unknown views are refused.
		harness.Run("viewport.setSettings", { { "debugView", "lod" } });
		harness.Capture(size, &result);
		CHECK(result["debugView"]["view"] == "lod");
		const EditorCommandResult invalid = harness.Commands.Execute(harness.Context, "viewport.capture", withView("mips"));
		CHECK(invalid.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(invalid.Error.find("debugView") != std::string::npos);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture with the shadows debug view reports its cascades")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Floor" }, { "components", { { "Transform", { { "Translation", { 0, -0.5, 0 } }, { "Scale", { 40, 1, 40 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } } } } });
		harness.Run("camera.set", { { "position", { 0, 2, 6 } }, { "target", { 0, 0, 0 } } });
		const nlohmann::json parameters = { { "width", 96 }, { "height", 64 }, { "overlays", false } };
		nlohmann::json result;
		const DecodedImage plain = harness.Capture(parameters, &result);
		nlohmann::json withView = parameters;
		withView["debugView"] = "shadows";
		const DecodedImage shadows = harness.Capture(withView, &result);
		CHECK(harness.CountDifferences(shadows, plain) > 50);
		const nlohmann::json& view = result["debugView"];
		CHECK(view["view"] == "shadows");
		REQUIRE(view.contains("shadows"));
		const nlohmann::json& stats = view["shadows"];
		CHECK(stats["complete"] == true);
		const SceneRendererStats& frame = harness.Context.GetViewport().GetCaptureRenderer()->GetStats();
		REQUIRE(frame.CascadeCount > 0);
		REQUIRE(stats["cascades"].size() == frame.CascadeCount);
		CHECK(stats["shadowMapSize"].get<uint32_t>() == frame.ShadowMapSize);
		double shares = stats["skyShare"].get<double>() + stats["uncoveredShare"].get<double>();
		for (uint32_t cascade = 0; cascade < frame.CascadeCount; cascade++)
		{
			const nlohmann::json& entry = stats["cascades"][cascade];
			CHECK(entry["index"] == cascade);
			CHECK(entry["far"].get<float>() == doctest::Approx(frame.Cascades[cascade].Far));
			CHECK(entry["texelSize"].get<float>() == doctest::Approx(frame.Cascades[cascade].WorldPerTexel));
			shares += entry["screenShare"].get<double>();
		}
		CHECK(std::abs(shares - 1.0) <= 1e-3);
		CHECK(std::abs(stats["surfaceShare"].get<double>() + stats["skyShare"].get<double>() - 1.0) <= 1e-6);
		CHECK(stats["medianPixelsPerTexel"].get<double>() > 0.0);
		CHECK_FALSE(stats.contains("note"));

		// Without a shadowed sun: no cascades, with a note.
		auto suns = harness.Context.GetActiveScene()->GetRegistry().view<DirectionalLightComponent>();
		REQUIRE(suns.size() == 1);
		const Entity sun(suns.front(), harness.Context.GetActiveScene().get());
		harness.Run("component.set", { { "entity", UUIDToJson(sun.GetUUID()) }, { "component", "DirectionalLight" }, { "values", { { "CastShadows", false } } } });
		harness.Capture(withView, &result);
		CHECK(result["debugView"]["shadows"]["cascades"].empty());
		CHECK(result["debugView"]["shadows"]["note"] == "no shadowed directional light");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture takes the sun's cascades of its view's first frame, and a second capture equals it byte for byte")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Floor" }, { "components", { { "Transform", { { "Translation", { 0, -0.5, 0 } }, { "Scale", { 60, 1, 60 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } } } } });
		// The Physics Playground's framing: high above the floor, the receivers 20-60 m away.
		harness.Run("camera.set", { { "position", { 0, 22, 30 } }, { "target", { 0, 0, 0 } } });
		const nlohmann::json parameters = { { "width", 128 }, { "height", 72 }, { "overlays", false } };
		nlohmann::json first;
		harness.Capture(parameters, &first);
		// Stable cascades depend on the view alone: nothing about them is read back, and nothing waits for them.
		CHECK_FALSE(first.contains("shadowFitSettled"));
		CHECK_FALSE(first["renderStats"].contains("shadowFit"));
		const SceneRendererStats& stats = harness.Context.GetViewport().GetCaptureRenderer()->GetStats();
		REQUIRE(stats.CascadeCount > 0);
		REQUIRE(first["renderStats"]["cascades"].size() == stats.CascadeCount);
		CHECK(first["renderStats"]["cascades"].back()["far"].get<float>() == doctest::Approx(DirectionalLightComponent().ShadowDistance));
		CHECK_FALSE(first["renderStats"]["cascades"].front().contains("fitted"));
		nlohmann::json second;
		harness.Capture(parameters, &second);
		CHECK(second["waitedFrames"] == first["waitedFrames"]);
		CHECK(second["renderStats"]["cascades"] == first["renderStats"]["cascades"]);
		CHECK(second["Image"]["Data"] == first["Image"]["Data"]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture with GI waits for it")
	{
		// A scene whose Post Process asks for global illumination, captured at High (its row runs it): the capture's frame has the
		// field settled and joined. The capture renderer voxelizes the whole scene in its first frame, so it waits only for scenes
		// past the voxelizer's per-frame limits (EditorViewportCommands.cpp's c_MaxCaptureGIFrames): this one, with nothing else to
		// wait for (no sun shadows, whose fit takes frames), so a capture that did not wait would show the field pending.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		// A project, for the memory mesh's asset manager.
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportCaptureGI") / "Game") }, { "name", "Game" } });
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Floor" }, { "components", { { "Transform", { { "Translation", { 0, -0.5, 0 } }, { "Scale", { 20, 1, 20 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } } } } });
		constexpr uint32_t c_Parts = RenderData::c_VoxelItemMaxSubmesh + 1;
		AssetMetadata metadata;
		metadata.Type = AssetType::Mesh;
		metadata.Name = "Parts";
		const AssetHandle parts = harness.Context.GetAssetManager()->AddMemoryAsset(Tests::CreateCubeOfParts(1.0f, c_Parts, BuiltinAssets::DefaultMaterial), metadata);
		Tests::AddVoxelizerBacklog(*harness.Context.GetEditScene(), parts, c_Parts, glm::vec3(0.0f, 1.0f, 1.0f));
		harness.Run("camera.set", { { "position", { 2, 1.5, 4 } }, { "target", { 0, 0, 0 } } });
		nlohmann::json parameters = { { "width", 128 }, { "height", 72 }, { "overlays", false }, { "quality", "high" } };
		nlohmann::json without;
		harness.Capture(parameters, &without);
		CHECK_FALSE(harness.Context.GetViewport().GetCaptureRenderer()->GetStats().GlobalIllumination);

		const UUID postProcess = harness.Context.GetEditScene()->FindEntityByName("PostProcess").GetUUID();
		harness.Run("component.set", { { "entity", UUIDToJson(postProcess) }, { "component", "PostProcess" }, { "values", { { "GlobalIllumination", true } } } });
		nlohmann::json with;
		harness.Capture(parameters, &with);
		CHECK(with["globalIlluminationSettled"] == true);
		// Its first frame left voxels for later ones: the capture rendered again (waitedFrames counts the GI's frames too).
		CHECK(with["waitedFrames"].get<int>() >= 1);
		const SceneRendererStats& stats = harness.Context.GetViewport().GetCaptureRenderer()->GetStats();
		CHECK(stats.GlobalIllumination);
		CHECK_FALSE(stats.GlobalIlluminationPending);
		CHECK(stats.GlobalIlluminationSettled);
		CHECK(stats.GIQueuedRegions == 0);
		CHECK(with["Image"]["Data"] != without["Image"]["Data"]);
		CHECK(with["renderStats"]["globalIllumination"]["rays"] == false);

		// At a traced level it waits for the scene's structures too, never showing the march that stands in for the rays; a graphics
		// card without ray tracing marches, and has nothing to wait for.
		harness.Run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "Custom" }, { "GlobalIllumination", "HighTraced" } } } });
		parameters.erase("quality");
		nlohmann::json traced;
		harness.Capture(parameters, &traced);
		CHECK(traced["globalIlluminationSettled"] == true);
		CHECK(traced["renderStats"]["quality"]["GlobalIllumination"] == "HighTraced");
		CHECK(traced["renderStats"]["globalIllumination"]["rays"] == gpu.GetDevice().GetInfo().SupportsRayQuery);
		CHECK(traced["renderStats"]["globalIllumination"]["rayBoost"] == 1); // Settled: the level's own rays
		// Its view describes the rays too.
		parameters["debugView"] = "gi";
		harness.Capture(parameters, &traced);
		CHECK(traced["debugView"]["globalIllumination"]["settled"] == true);
		CHECK(traced["debugView"]["globalIllumination"]["rays"] == gpu.GetDevice().GetInfo().SupportsRayQuery);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture with traced reflections waits for what rays go through")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportCaptureRays") / "Game") }, { "name", "Game" } });
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Floor" }, { "components", { { "Transform", { { "Translation", { 0, -0.5, 0 } }, { "Scale", { 20, 1, 20 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::PlaneMesh) } } } } } });
		const UUID postProcess = harness.Context.GetEditScene()->FindEntityByName("PostProcess").GetUUID();
		harness.Run("component.set", { { "entity", UUIDToJson(postProcess) }, { "component", "PostProcess" }, { "values", { { "ScreenSpaceReflections", true } } } });
		harness.Run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "Custom" }, { "Reflections", "Traced" } } } });
		const bool rays = gpu.GetDevice().GetInfo().SupportsRayQuery;
		// Told not to wait, the first picture shows what stands in for them, and says so (a card without ray tracing has nothing to wait for).
		nlohmann::json parameters = { { "width", 128 }, { "height", 72 }, { "overlays", false }, { "waitForAssets", false } };
		nlohmann::json result;
		harness.Capture(parameters, &result);
		CHECK(result["renderStats"]["quality"]["Reflections"] == "Traced");
		CHECK(result["tracedReflectionsPending"] == rays);
		CHECK(harness.Context.GetViewport().GetCaptureRenderer()->GetStats().ScreenSpaceReflections);
		parameters.erase("waitForAssets");
		harness.Capture(parameters, &result);
		CHECK(result["complete"] == true);
		CHECK(result["tracedReflectionsPending"] == false);
		const SceneRendererStats& stats = harness.Context.GetViewport().GetCaptureRenderer()->GetStats();
		CHECK(stats.TracedReflections == rays);
		CHECK(stats.ScreenSpaceReflections == !rays);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.capture shows the lighting views with their statistics")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		Scene& scene = *harness.Context.GetActiveScene();
		Entity sun = scene.CreateEntity("Sun");
		sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f)));
		sun.AddComponent<DirectionalLightComponent>().Intensity = 3.0f;
		const nlohmann::json size = { { "width", 64 }, { "height", 64 }, { "overlays", false } };
		auto withView = [&size](const char* view)
		{
			nlohmann::json parameters = size;
			parameters["debugView"] = view;
			return parameters;
		};

		// Each view measures its frame: the capture waits for the statistics, which come back with its picture.
		nlohmann::json result;
		harness.Capture(withView("luminance"), &result);
		const nlohmann::json& debugView = result["debugView"];
		CHECK(debugView["view"] == "luminance");
		CHECK(debugView["lightingPending"] == false);
		CHECK(result["waitedFrames"].get<int>() <= 8);
		const nlohmann::json& lighting = debugView["lighting"];
		REQUIRE(lighting.is_object());
		CHECK(lighting["view"] == "luminance");
		CHECK(lighting["surfaceShare"].get<float>() > 0.0f);
		CHECK(lighting["surfaceEv100"]["p05"].is_number());
		CHECK(lighting["surfaceEv100"]["p50"].is_number());
		CHECK(lighting["surfaceEv100"]["p95"].is_number());
		CHECK(lighting["backgroundEv100"].is_number());
		CHECK(lighting["value"]["median"].is_null());
		CHECK(lighting["value"]["p05"].is_null());
		CHECK(lighting["belowRangeShare"].is_null());
		CHECK(lighting["aboveRangeShare"].is_null());
		CHECK(lighting["sunIlluminance"].get<float>() > 0.0f);
		CHECK(lighting["skyIlluminance"].is_number());
		CHECK(lighting["sunToSkyRatio"].is_number());

		// The value views measure values, the other views EV100.
		harness.Capture(withView("albedo"), &result);
		CHECK(result["debugView"]["lighting"]["view"] == "albedo");
		CHECK(result["debugView"]["lighting"]["value"]["median"].is_number());
		CHECK(result["debugView"]["lighting"]["aboveRangeShare"].is_number());
		CHECK(result["debugView"]["lighting"]["surfaceEv100"]["p50"].is_null());
		for (const char* view : { "lighting", "ao", "indirect" })
		{
			CAPTURE(view);
			harness.Capture(withView(view), &result);
			CHECK(result["debugView"]["view"] == view);
			CHECK(result["debugView"]["lighting"].is_object());
		}
		// The voxels view reports global illumination instead of statistics: High's four levels, valid, settled.
		harness.Capture(withView("voxels"), &result);
		CHECK(result["debugView"]["view"] == "voxels");
		CHECK_FALSE(result["debugView"].contains("lighting"));
		CHECK(result["globalIlluminationSettled"] == true);
		const nlohmann::json& gi = result["debugView"]["globalIllumination"];
		REQUIRE(gi.is_object());
		CHECK(gi["ran"] == true);
		CHECK(gi["pending"] == false);
		CHECK(gi["settled"] == true);
		CHECK(gi["rays"] == false);
		CHECK(gi["rayBoost"] == 1);
		CHECK(gi["memoryMiB"].get<double>() > 0.0);
		REQUIRE(gi["voxelLevels"].size() == 4);
		CHECK(gi["voxelLevels"][0]["voxelSize"].get<float>() == doctest::Approx(0.1f));
		CHECK(gi["voxelLevels"][3]["voxelSize"].get<float>() == doctest::Approx(0.8f));
		CHECK(gi["voxelLevels"][0]["dimensions"] == nlohmann::json::array({ 128, 64, 128 }));
		for (const nlohmann::json& level : gi["voxelLevels"])
			CHECK(level["valid"] == true);
		// The probes view (an overlay too) adds the probes: High's 0.5 m spacing and 48 x 40 x 48 grid of cascade 0, four cascades
		// and their directions.
		harness.Capture(withView("probes"), &result);
		CHECK(result["debugView"]["view"] == "probes");
		CHECK_FALSE(result["debugView"].contains("lighting"));
		const nlohmann::json& probes = result["debugView"]["globalIllumination"];
		REQUIRE(probes.is_object());
		CHECK(probes["probeSpacing"].get<float>() == doctest::Approx(0.5f));
		CHECK(probes["probeGrid"] == nlohmann::json::array({ 48, 40, 48 }));
		CHECK(probes["cascades"] == 4);
		CHECK(probes["directions"] == nlohmann::json::array({ 64, 64, 256, 1024 }));
		// The gi and open views are drawn by the forward pass: measured as the light and value views, with global illumination.
		harness.Capture(withView("gi"), &result);
		CHECK(result["debugView"]["view"] == "gi");
		CHECK(result["debugView"]["globalIllumination"].is_object());
		CHECK(result["debugView"]["lightingPending"] == false);
		REQUIRE(result["debugView"]["lighting"].is_object());
		CHECK(result["debugView"]["lighting"]["view"] == "gi");
		CHECK(result["debugView"]["lighting"]["value"]["median"].is_null());
		harness.Capture(withView("open"), &result);
		CHECK(result["debugView"]["view"] == "open");
		CHECK(result["debugView"]["globalIllumination"].is_object());
		REQUIRE(result["debugView"]["lighting"].is_object());
		CHECK(result["debugView"]["lighting"]["view"] == "open");
		CHECK(result["debugView"]["lighting"]["value"]["median"].is_number());
		CHECK(result["debugView"]["lighting"]["surfaceEv100"]["p50"].is_null());
		// The tint views carry no lighting statistics, nor global illumination.
		harness.Capture(withView("lod"), &result);
		CHECK_FALSE(result["debugView"].contains("lighting"));
		CHECK_FALSE(result["debugView"].contains("globalIllumination"));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.capture's lighting statistics are those of the frame it captured")
	{
		// The statistics come back from the GPU frames after the frame they measured. The capture reports those of its picture's
		// frame, never of a frame it drew before (while assets loaded or the exposure settled): here the sun's intensity changes
		// before every frame of the capture renderer and names it, and the reported sun illuminance tells which frame was measured.
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		Scene& scene = *harness.Context.GetActiveScene();
		Entity sun = scene.FindEntityByName("Sun");
		REQUIRE(sun);
		const glm::vec3 direction = glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f));
		sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(direction);
		sun.MarkModified<TransformComponent>();
		ViewportRenderer* renderer = harness.Context.GetViewport().GetCaptureRenderer();
		REQUIRE(renderer);

		for (const char* view : { "luminance", "albedo" })
		{
			CAPTURE(view);
			auto completed = std::make_shared<std::optional<EditorCommandResult>>();
			harness.Runner.Run(harness.Context, harness.Commands, "viewport.capture",
				{ { "width", 64 }, { "height", 64 }, { "overlays", false }, { "debugView", view } },
				[completed](const EditorCommandResult& result) { *completed = result; });
			for (int frame = 0; !*completed && frame < 2000; frame++)
			{
				sun.GetComponent<DirectionalLightComponent>().Intensity = static_cast<float>(renderer->GetSceneRenderer().GetRenderCount() + 1);
				sun.MarkModified<DirectionalLightComponent>();
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				harness.Context.Update(Timestep(1.0f / 60.0f));
				harness.Runner.Update(harness.Context);
				gpu.GetDevice().EndFrame();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			REQUIRE(*completed);
			const EditorCommandResult& result = **completed;
			INFO(result.Error);
			REQUIRE(result.Success);
			// The capture's picture is the capture renderer's latest frame.
			const float captured = static_cast<float>(renderer->GetSceneRenderer().GetRenderCount());
			const nlohmann::json& lighting = result.Value["debugView"]["lighting"];
			REQUIRE(lighting.is_object());
			CHECK(result.Value["debugView"]["lightingPending"] == false);
			CHECK(lighting["sunIlluminance"].get<float>() == doctest::Approx(captured * -direction.y).epsilon(0.001));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A live capture returns the Game view's frames at exact steps of a game started paused")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.AddScene();
		EditorContext& context = harness.Context;
		// Temporal anti-aliasing, so a frame of an unchanged game differs from the one before it (another jitter phase).
		PostProcessComponent& postProcess = context.GetActiveScene()->FindEntityByName("PostProcess").GetComponent<PostProcessComponent>();
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 0, 5 } } } } } } });
		// A body that falls from the first step on: every step changes the picture.
		harness.Run("entity.create", { { "name", "Falling" }, { "components", { { "Transform", { { "Translation", { 1.2, 1.0, 0 } },
			{ "Scale", { 0.4, 0.4, 0.4 } } } }, { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "RigidBody", nlohmann::json::object() }, { "BoxCollider", nlohmann::json::object() } } } });
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewportLiveCapture");

		EditorViewport& viewport = context.GetViewport();
		const glm::uvec2 size(160, 90);
		harness.Run("viewport.setSettings", { { "gameView", { { "mode", "custom" }, { "width", size.x }, { "height", size.y } } } });
		ViewportRenderer* game = viewport.GetGameRenderer();
		REQUIRE(game);

		// The editor's frames as the Game view panel shows them: the context's update, the commands' polls, then the view's
		// render, read back here (with the steps it shows) to compare with what the live capture returned.
		struct ShownFrame
		{
			uint64_t FixedSteps = 0;
			ReadbackImage Image;
		};
		std::vector<ShownFrame> shown;
		bool render = true;
		bool playBeforeRender = false; // Start play after the polls, before the view renders (as a UI command may)
		auto runFrame = [&]()
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			context.Update(Timestep(1.0f / 60.0f));
			harness.Runner.Update(context);
			if (playBeforeRender)
			{
				harness.Run("play.start");
				playBeforeRender = false;
			}
			viewport.SetGameViewSize(render ? size : glm::uvec2(0));
			if (render)
			{
				const std::optional<ViewportView> view = ResolveGameView(context, *game, static_cast<float>(size.x) / static_cast<float>(size.y));
				REQUIRE(view);
				REQUIRE(game->Render(context, size, *view, viewport.GetSettings(), false, RendererQuality::GetProjectQuality()));
				ShownFrame frame;
				frame.FixedSteps = context.GetFixedStepCount();
				REQUIRE(Renderer::ReadTexture(game->GetOutputTexture(), frame.Image));
				shown.push_back(std::move(frame));
			}
			gpu.GetDevice().EndFrame();
		};
		auto start = [&](const nlohmann::json& parameters, std::shared_ptr<std::optional<EditorCommandResult>> completed)
		{
			const bool pending = harness.Runner.Run(context, harness.Commands, "viewport.capture", parameters,
				[completed](const EditorCommandResult& result) { *completed = result; });
			CHECK(pending);
		};
		// Runs frames until the capture answered: its encoding and saving run on worker threads, so by the clock.
		auto runUntil = [&](const std::shared_ptr<std::optional<EditorCommandResult>>& completed)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			while (!*completed)
			{
				REQUIRE(std::chrono::steady_clock::now() < deadline);
				runFrame();
			}
		};
		auto sameImage = [](const ReadbackImage& expected, const DecodedImage& image)
		{
			REQUIRE(static_cast<int>(expected.Width) == image.Width);
			REQUIRE(static_cast<int>(expected.Height) == image.Height);
			int difference = 0;
			for (size_t index = 0; index < image.Pixels.size(); index++)
			{
				if (index % 4 != 3) // Captures are encoded opaque
					difference = std::max(difference, std::abs(static_cast<int>(expected.Pixels[index]) - static_cast<int>(image.Pixels[index])));
			}
			return difference;
		};

		// A game started paused runs no step until it is stepped.
		runFrame();
		CHECK(harness.Run("play.start", { { "paused", true } })["paused"] == true);
		for (int frame = 0; frame < 5; frame++)
			runFrame();
		CHECK(harness.Run("play.state")["fixedSteps"] == 0);

		// Armed before the steps run: step 3's frame and the next, read back from the view's own output. A file at the path
		// itself stays as it is: several frames are written only beside it, as numbered files.
		const std::vector<uint8_t> existing = { 1, 2, 3 };
		REQUIRE(FileSystem::WriteBytes(directory / "Strip.png", existing));
		auto completed = std::make_shared<std::optional<EditorCommandResult>>();
		start({ { "live", true }, { "camera", "scene" }, { "atFixedStep", 3 }, { "frames", 2 }, { "path", FileSystem::ToUTF8(directory / "Strip.png") } },
			completed);
		harness.Run("play.step", { { "steps", 4 }, { "wait", false } });
		runUntil(completed);
		INFO((*completed)->Error);
		REQUIRE((*completed)->Success);
		const nlohmann::json& result = (*completed)->Value;
		CHECK(result["live"] == true);
		CHECK(result["camera"] == "scene");
		CHECK_FALSE(result.contains("Image")); // Several frames go to files only
		REQUIRE(result["images"].size() == 2);
		for (uint64_t index = 0; index < 2; index++)
		{
			const nlohmann::json& image = result["images"][index];
			CHECK(image["fixedSteps"] == 3 + index);
			CHECK(image["temporalFrames"].get<uint32_t>() > 0);
			CHECK(image["width"] == size.x);
			CHECK(image["height"] == size.y);
			const std::filesystem::path path = directory / fmt::format("Strip-{}.png", index + 1);
			CHECK(FileSystem::FromUTF8(image["path"].get<std::string>()) == path);
			const std::optional<std::vector<uint8_t>> png = FileSystem::ReadBytes(path);
			REQUIRE(png);
			const auto frame = std::find_if(shown.begin(), shown.end(), [index](const ShownFrame& candidate) { return candidate.FixedSteps == 3 + index; });
			REQUIRE(frame != shown.end());
			CHECK(sameImage(frame->Image, DecodePNG(*png)) == 0);
		}
		CHECK(FileSystem::ReadBytes(directory / "Strip.png") == existing);
		// The game is paused at step 4 again; the view's next frame shows the same state with its history moved on.
		while (context.GetPendingSteps() > 0)
			runFrame();
		runFrame();
		REQUIRE(shown.back().FixedSteps == 4);
		const std::optional<std::vector<uint8_t>> last = FileSystem::ReadBytes(directory / "Strip-2.png");
		REQUIRE(last);
		CHECK(sameImage(shown.back().Image, DecodePNG(*last)) > 0);

		// Without atFixedStep, one frame: the view's next one, returned as the image.
		auto single = std::make_shared<std::optional<EditorCommandResult>>();
		const size_t shownBefore = shown.size();
		start({ { "live", true }, { "camera", "scene" } }, single);
		runUntil(single);
		REQUIRE((*single)->Success);
		CHECK((*single)->Value["images"][0]["fixedSteps"] == 4);
		const std::optional<std::vector<uint8_t>> singlePng = Base64::Decode((*single)->Value["Image"]["Data"].get<std::string>());
		REQUIRE(singlePng);
		const DecodedImage singleImage = DecodePNG(*singlePng);
		CHECK(std::any_of(shown.begin() + static_cast<std::ptrdiff_t>(shownBefore), shown.end(),
			[&](const ShownFrame& frame) { return sameImage(frame.Image, singleImage) == 0; }));

		// Refused: no camera, what live captures do not take, frames above 1 without a path, a step already run, and live-only
		// parameters without live.
		auto refuse = [&](const nlohmann::json& parameters, EditorCommandError kind, std::string_view words)
		{
			const EditorCommandResult refused = Tests::CompleteCommand(context, harness.Commands.Execute(context, "viewport.capture", parameters));
			CHECK_FALSE(refused.Success);
			CHECK(refused.ErrorKind == kind);
			CHECK_MESSAGE(refused.Error.find(words) != std::string::npos, refused.Error);
		};
		refuse({ { "live", true } }, EditorCommandError::InvalidParameters, "camera");
		const nlohmann::json refusedParameters = { { "width", 64 }, { "height", 64 }, { "overlays", true }, { "position", { 0, 0, 1 } },
			{ "target", { 0, 0, 0 } }, { "fov", 40.0 }, { "debugView", "lod" }, { "waitForAssets", false }, { "samples", 16 } };
		for (const auto& [name, value] : refusedParameters.items())
			refuse({ { "live", true }, { "camera", "scene" }, { name, value } }, EditorCommandError::InvalidParameters, name);
		refuse({ { "live", true }, { "camera", "scene" }, { "frames", 2 } }, EditorCommandError::InvalidParameters, "path");
		refuse({ { "live", true }, { "camera", "scene" }, { "atFixedStep", 4 } }, EditorCommandError::Failed, "already ran");
		refuse({ { "atFixedStep", 9 } }, EditorCommandError::InvalidParameters, "live");
		refuse({ { "frames", 2 } }, EditorCommandError::InvalidParameters, "live");
		// A view that does not render: the Scene view never did here.
		refuse({ { "live", true }, { "camera", "editor" } }, EditorCommandError::Failed, "Scene view does not render");

		// A view that stops rendering while the capture waits fails it, as stopping play does.
		auto hidden = std::make_shared<std::optional<EditorCommandResult>>();
		start({ { "live", true }, { "camera", "scene" }, { "atFixedStep", 100 } }, hidden);
		render = false;
		for (int frame = 0; frame < 10 && !*hidden; frame++)
			runFrame();
		REQUIRE(*hidden);
		CHECK_FALSE((*hidden)->Success);
		CHECK((*hidden)->Error.find("stopped rendering") != std::string::npos);
		render = true;
		runFrame();
		auto stopped = std::make_shared<std::optional<EditorCommandResult>>();
		start({ { "live", true }, { "camera", "scene" }, { "atFixedStep", 100 } }, stopped);
		runFrame();
		harness.Run("play.stop");
		for (int frame = 0; frame < 10 && !*stopped; frame++)
			runFrame();
		REQUIRE(*stopped);
		CHECK_FALSE((*stopped)->Success);
		CHECK((*stopped)->Error.find("Play mode stopped") != std::string::npos);

		// A session that started and stopped between two polls (here: started after them, stopped before the next frame, as a
		// game quitting in its first update is) leaves the session the capture was armed in, but the view's frame is the
		// game's: a capture armed while editing fails on it.
		auto between = std::make_shared<std::optional<EditorCommandResult>>();
		start({ { "live", true }, { "camera", "scene" } }, between);
		playBeforeRender = true;
		runFrame();
		REQUIRE_FALSE(*between);
		harness.Run("play.stop");
		runUntil(between);
		CHECK_FALSE((*between)->Success);
		CHECK_MESSAGE((*between)->Error.find("Play mode started") != std::string::npos, (*between)->Error);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A capture equals the Game view for a scene with a shadowed point light near the camera")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportCaptureMatchesGame") / "Game") }, { "name", "Game" } });
		// FXAA, manual exposure and no bloom: the image depends on the frame alone.
		harness.Run("entity.create", { { "name", "PostProcess" }, { "components", { { "PostProcess", { { "Tonemapper", "None" }, { "AutoExposure", false },
			{ "Vignette", 0.0 }, { "Bloom", false }, { "AmbientOcclusion", false }, { "AntiAliasing", true }, { "AntiAliasingMethod", "FXAA" } } } } } });
		Scene& scene = *harness.Context.GetActiveScene();
		Entity floor = scene.CreateEntity("Floor");
		floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -0.5f, 0.0f);
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(30.0f, 1.0f, 30.0f);
		floor.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		for (const glm::vec3& position : { glm::vec3(-1.2f, 0.4f, -2.0f), glm::vec3(1.0f, 0.4f, -2.5f), glm::vec3(0.0f, 0.4f, -4.0f), glm::vec3(-2.5f, 0.4f, -5.0f) })
		{
			Entity box = scene.CreateEntity("Box");
			box.GetComponent<TransformComponent>().Translation = position;
			box.GetComponent<TransformComponent>().Scale = glm::vec3(0.8f);
			box.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		}
		// The game's camera, and a shadowed point light 1.5 m in front of it whose 10 m range fills the view: both renderers want
		// 1024-texel faces, six of which a 2048 atlas (0.6.0's captures) could not hold.
		const glm::vec3 eye(0.0f, 2.0f, 2.5f);
		const glm::vec3 forward = glm::normalize(glm::vec3(0.0f, 0.0f, -3.0f) - eye);
		Entity camera = scene.CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = eye;
		camera.GetComponent<TransformComponent>().Rotation = Math::LookRotation(forward);
		camera.AddComponent<CameraComponent>().Primary = true;
		Entity lamp = scene.CreateEntity("Lamp");
		lamp.GetComponent<TransformComponent>().Translation = eye + forward * 1.5f;
		PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
		light.Intensity = 20.0f;
		light.Range = 10.0f;
		light.CastShadows = true;

		// The Game view at 1280 x 720 until every shadow view is drawn and its fade, by the clock, is done.
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		const glm::uvec2 size(1280, 720);
		ViewportRenderer* game = viewport.GetGameRenderer();
		REQUIRE(game);
		// The fade goes by the wall clock between the renderer's frames, so the wait is bounded by the clock, not by frames: an
		// idle machine renders this scene in a fraction of a millisecond, so hundreds of frames can end before the fade does.
		int settled = 0;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (settled < 2 && std::chrono::steady_clock::now() < deadline)
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			context.Update(Timestep(1.0f / 60.0f));
			const std::optional<ViewportView> view = ResolveGameView(context, *game, static_cast<float>(size.x) / static_cast<float>(size.y));
			REQUIRE(view);
			REQUIRE(game->Render(context, size, *view, viewport.GetSettings(), false, RendererQuality::GetProjectQuality()));
			gpu.GetDevice().EndFrame();
			const SceneRendererStats& stats = game->GetStats();
			settled = stats.LocalShadowLights == 1 && stats.LocalShadowViewsPending == 0 && stats.LocalShadowFadingIn == 0 && stats.PendingAssets == 0
				? settled + 1 : 0;
		}
		REQUIRE(settled == 2);
		const SceneRendererStats gameStats = game->GetStats();
		CHECK(gameStats.LocalShadowTileSizes[0] == 1024);
		ReadbackImage gameImage;
		REQUIRE(Renderer::ReadTexture(game->GetOutputTexture(), gameImage));

		nlohmann::json result;
		const DecodedImage captured = harness.CaptureLoaded({ { "camera", "scene" }, { "width", size.x }, { "height", size.y }, { "overlays", false } }, &result);
		CHECK(result["renderStats"]["localShadowLights"] == 1);
		CHECK(result["renderStats"]["localShadowTileSizes"] == nlohmann::json::array({ gameStats.LocalShadowTileSizes[0] }));
		// The shadowed lights in view that asked for a shadow, those fading one out, and the tiles by size.
		CHECK(result["renderStats"]["localShadowRequested"] == 1);
		CHECK(result["renderStats"]["localShadowFading"] == 0);
		CHECK(result["renderStats"]["localShadowTileSizeCounts"] == nlohmann::json { { std::to_string(gameStats.LocalShadowTileSizes[0]), 1 } });
		CHECK(result["renderStats"]["quality"] == RendererQuality::ToSectionValue(game->GetSceneRenderer().GetQuality()));
		REQUIRE(captured.Width == static_cast<int>(gameImage.Width));
		REQUIRE(captured.Height == static_cast<int>(gameImage.Height));
		int largest = 0;
		for (uint32_t y = 0; y < gameImage.Height; y++)
		{
			for (uint32_t x = 0; x < gameImage.Width; x++)
			{
				const glm::ivec4 difference = glm::abs(captured.At(static_cast<int>(x), static_cast<int>(y)) - glm::ivec4(Tests::GetPixelRGBA8(gameImage, x, y)));
				largest = std::max({ largest, difference.r, difference.g, difference.b });
			}
		}
		CHECK(largest <= 1);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.capture draws at the quality asked for, else the view's")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportCaptureQuality") / "Game") }, { "name", "Game" } });
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 0, 5 } } } } } } });
		const nlohmann::json small = { { "width", 64 }, { "height", 64 }, { "overlays", false } };

		// A preset for one picture: the view's setting is unchanged.
		nlohmann::json result;
		nlohmann::json parameters = small;
		parameters["quality"] = "low";
		harness.Capture(parameters, &result);
		CHECK(result["renderStats"]["quality"]["Preset"] == "Low");
		CHECK(result["renderStats"]["shadowMapSize"] == 1024);
		CHECK(harness.Context.GetViewport().GetSettings().Quality == ViewportQuality::Project);

		// Without it: the Scene view's setting for the editor camera, the project's for the scene's camera.
		harness.Run("viewport.setSettings", { { "quality", "medium" } });
		parameters = small;
		parameters["camera"] = "editor";
		harness.Capture(parameters, &result);
		CHECK(result["renderStats"]["quality"]["Preset"] == "Medium");
		harness.Run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "Ultra" } } } });
		parameters["camera"] = "scene";
		harness.Capture(parameters, &result);
		CHECK(result["renderStats"]["quality"]["Preset"] == "Ultra");
		CHECK(result["renderStats"]["quality"] == RendererQuality::ToSectionValue(RendererQuality::GetPreset(RendererQualityPreset::Ultra)));
		CHECK(result["renderStats"]["shadowMapSize"] == 8192); // Ultra's 8192 at every size

		// Refused with nothing changed: an unknown preset, and a quality for a live capture (which renders nothing).
		for (const nlohmann::json& refused : { nlohmann::json { { "quality", "extreme" } }, nlohmann::json { { "quality", "low" }, { "live", true },
				 { "camera", "editor" } } })
		{
			CAPTURE(refused.dump());
			const EditorCommandResult failed = harness.RunFrames("viewport.capture", refused);
			CHECK_FALSE(failed.Success);
			CHECK(failed.Error.find("quality") != std::string::npos);
		}
		CHECK(harness.Context.GetViewport().GetSettings().Quality == ViewportQuality::Medium);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Scene view follows its quality setting and the Game view the project")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportViewQuality") / "Game") }, { "name", "Game" } });
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 0, 5 } } } } } } });
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		harness.Run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "Low" } } } });
		harness.Run("viewport.setSettings", { { "quality", "ultra" } });

		// As the panels render them (ViewportPanel, GameViewPanel).
		ViewportRenderer* sceneView = viewport.GetView(1).GetRenderer();
		REQUIRE(sceneView);
		const std::optional<ViewportView> editorView = ResolveViewportView(context, ViewportCameraSource::Editor, 1.0f);
		REQUIRE(editorView);
		REQUIRE(sceneView->Render(context, glm::uvec2(64, 64), *editorView, viewport.GetSettings(), true, ResolveViewportQuality(viewport.GetSettings().Quality)));
		CHECK(sceneView->GetSceneRenderer().GetQuality() == RendererQuality::GetPreset(RendererQualityPreset::Ultra));
		ViewportRenderer* gameView = viewport.GetGameRenderer();
		REQUIRE(gameView);
		const std::optional<ViewportView> gameCamera = ResolveGameView(context, *gameView, 1.0f);
		REQUIRE(gameCamera);
		REQUIRE(gameView->Render(context, glm::uvec2(64, 64), *gameCamera, viewport.GetSettings(), false, RendererQuality::GetProjectQuality()));
		CHECK(gameView->GetSceneRenderer().GetQuality() == RendererQuality::GetPreset(RendererQualityPreset::Low));

		// The Scene view's panel: the editor camera at the view's setting, the scene's camera ("Game camera") at the project's,
		// as the Game view and captures of the scene's camera draw it.
		{
			Tests::ImGuiHarness ui;
			ViewportPanel panel;
			EditorPanelContext panelContext { context, harness.Commands, harness.Runner };
			const auto drawPanel = [&]()
			{
				ui.Frame([&]()
				{
					ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
					ImGui::SetNextWindowSize(ImVec2(320.0f, 240.0f));
					ImGui::Begin("Scene", nullptr, ImGuiWindowFlags_NoSavedSettings);
					panel.OnUpdate(panelContext);
					panel.OnImGuiRender(panelContext);
					ImGui::End();
				});
				REQUIRE(sceneView->GetSize().x > 0);
				return sceneView->GetSceneRenderer().GetQuality();
			};
			CHECK(drawPanel() == RendererQuality::GetPreset(RendererQualityPreset::Ultra));
			CHECK_FALSE(panel.IsPiloting());
			harness.Run("viewport.setSettings", { { "pilotGameCamera", true } });
			CHECK(drawPanel() == RendererQuality::GetPreset(RendererQualityPreset::Low));
			CHECK(panel.IsPiloting());
			harness.Run("viewport.setSettings", { { "pilotGameCamera", false } });
			CHECK(drawPanel() == RendererQuality::GetPreset(RendererQualityPreset::Ultra));
			panel.OnDetach(panelContext);
		}

		// The project's default once the view follows it again.
		harness.Run("viewport.setSettings", { { "quality", "project" } });
		REQUIRE(sceneView->Render(context, glm::uvec2(64, 64), *editorView, viewport.GetSettings(), true, ResolveViewportQuality(viewport.GetSettings().Quality)));
		CHECK(sceneView->GetSceneRenderer().GetQuality() == RendererQuality::GetPreset(RendererQualityPreset::Low));
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Editor views never blur; the Game view blurs while playing; captures never blur")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 0, 5 } } } } } } });
		EditorContext& context = harness.Context;
		// Every Post Process of the scene blurs (the scene the harness adds has one; the first active one applies).
		harness.Run("entity.create", { { "name", "Post" }, { "components", { { "PostProcess", { { "MotionBlur", true } } } } } });
		for (auto [entity, postProcess] : context.GetActiveScene()->GetRegistry().view<PostProcessComponent>().each())
			postProcess.MotionBlur = true;
		EditorViewport& viewport = context.GetViewport();
		harness.Run("viewport.setSettings", { { "gameView", { { "mode", "1280x720" } } } });
		const glm::uvec2 size(1280, 720);
		auto renderTwice = [&](ViewportRenderer& renderer, ViewportCameraSource source)
		{
			for (int frame = 0; frame < 2; frame++)
			{
				const std::optional<ViewportView> view = ResolveViewportView(context, source, 1280.0f / 720.0f);
				REQUIRE(view);
				REQUIRE(renderer.Render(context, size, *view, viewport.GetSettings(), false, RendererQuality::GetProjectQuality()));
			}
			return renderer.GetStats().MotionBlurred;
		};
		REQUIRE(viewport.GetGameRenderer());
		// In edit mode nothing blurs: the scene is still, and moves made by editing are not the game's.
		CHECK_FALSE(renderTwice(*viewport.GetGameRenderer(), ViewportCameraSource::Scene));
		CHECK_FALSE(renderTwice(*viewport.GetView(1).GetRenderer(), ViewportCameraSource::Editor));
		harness.Run("play.start", { { "build", false } });
		// Playing, the game's camera blurs (its passes run on every frame with a motion history); the editor camera never does.
		CHECK(renderTwice(*viewport.GetGameRenderer(), ViewportCameraSource::Scene));
		CHECK_FALSE(renderTwice(*viewport.GetView(1).GetRenderer(), ViewportCameraSource::Editor));
		// Captures are single pictures: the capture renderer renders its view again for its settle frames, and never blurs.
		harness.Capture({ { "camera", "scene" }, { "waitForAssets", false } });
		REQUIRE(viewport.GetCaptureRenderer());
		CHECK_FALSE(viewport.GetCaptureRenderer()->GetStats().MotionBlurred);
		harness.Run("play.stop");
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Views and captures through a scene camera with depth of field defocus; the editor camera never does")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.AddScene();
		const std::string camera = harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true },
			{ "DepthOfField", true }, { "FocusDistance", 3.0 }, { "Aperture", 1.4 } } }, { "Transform", { { "Translation", { 0, 0, 5 } } } } } } })["id"].get<std::string>();
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		harness.Run("viewport.setSettings", { { "gameView", { { "mode", "1280x720" } } } });
		const glm::uvec2 size(1280, 720);
		auto render = [&](ViewportRenderer& renderer, ViewportCameraSource source)
		{
			const std::optional<ViewportView> view = ResolveViewportView(context, source, 1280.0f / 720.0f);
			REQUIRE(view);
			if (!view->FromScene)
				CHECK_FALSE(view->Lens.has_value()); // The editor camera never has a lens
			REQUIRE(renderer.Render(context, size, *view, viewport.GetSettings(), false, RendererQuality::GetProjectQuality()));
			return renderer.GetStats();
		};
		REQUIRE(viewport.GetGameRenderer());
		// A lens is not a moment: the game's camera defocuses in edit mode too.
		const SceneRendererStats game = render(*viewport.GetGameRenderer(), ViewportCameraSource::Scene);
		CHECK(game.DepthOfField);
		CHECK(game.DepthOfFieldLens.FocusDistance == doctest::Approx(3.0f));
		CHECK(game.DepthOfFieldLens.FNumber == doctest::Approx(1.4f));
		CHECK_FALSE(render(*viewport.GetView(1).GetRenderer(), ViewportCameraSource::Editor).DepthOfField);
		nlohmann::json capture;
		harness.Capture({ { "camera", "scene" }, { "waitForAssets", false } }, &capture);
		REQUIRE(viewport.GetCaptureRenderer());
		CHECK(viewport.GetCaptureRenderer()->GetStats().DepthOfField);
		CHECK(capture["renderStats"]["depthOfField"]["fNumber"].get<double>() == doctest::Approx(1.4));
		harness.Capture({ { "camera", "editor" }, { "waitForAssets", false } });
		CHECK_FALSE(viewport.GetCaptureRenderer()->GetStats().DepthOfField);
		// Off on the camera: no lens.
		harness.Run("component.set", { { "entity", camera }, { "component", "Camera" }, { "values", { { "DepthOfField", false } } } });
		CHECK_FALSE(render(*viewport.GetGameRenderer(), ViewportCameraSource::Scene).DepthOfField);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Clicks in the Scene view pick on their release: a mesh, also inside the gizmo's circle; empty space clears; a handle keeps the selection")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Tests::HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, Tests::WithFeatureProject("GPUClickPick"));
		// Editor frames inside device frames, as the application runs them.
		const auto frames = [&](int count)
		{
			for (int frame = 0; frame < count; frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				editor.Frames(1);
				gpu.GetDevice().EndFrame();
			}
		};
		// By the clock, as HarnessEditor::FramesUntil waits (the picks read back the entity-ID buffer frames later).
		const auto framesUntil = [&](const std::function<bool()>& condition)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (std::chrono::steady_clock::now() < deadline)
			{
				if (condition())
					return true;
				frames(1);
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			return condition();
		};
		const auto click = [&](const glm::vec2& at)
		{
			editor.Harness.MoveMouse(ImVec2(at.x, at.y));
			frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			frames(1);
		};
		frames(2);

		// High above the scene, looking up into the sky: an empty transform under the gizmo and a cube around it.
		const glm::vec3 center(0.0f, 200.0f, 0.0f);
		const nlohmann::json target = editor.Run("entity.create", { { "name", "Target" },
			{ "components", { { "Transform", { { "Translation", { center.x, center.y, center.z } } } } } } })["id"];
		const nlohmann::json cube = editor.Run("entity.create", { { "name", "Cube" }, { "components", {
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Translation", { center.x, center.y, center.z } } } } } } })["id"];
		EditorViewport& viewport = editor.Context().GetViewport();
		viewport.GetToolSettings().Gizmo = GizmoOperation::Rotate;
		EditorCamera& camera = viewport.GetCamera();
		camera.SetTarget(center);
		camera.SetOrientation(0.0f, 35.0f);
		camera.SetDistance(6.0f);
		const auto selected = [&]()
		{
			const Entity primary = editor.Context().GetPrimarySelection();
			return primary ? UUIDToJson(primary.GetUUID()) : nlohmann::json();
		};
		editor.Run("selection.set", { { "entities", { target } } });
		frames(4);
		const ViewportPanel* panel = editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
		REQUIRE(panel);
		REQUIRE(viewport.GetView(1).GetRenderer());
		const ViewportImageArea& image = panel->GetImageArea();
		const glm::vec2 imageCenter = image.Min + image.Size * 0.5f;
		// The axis rings' radius on screen, the Z ring's end its widest point.
		const float ringRadius = 1.2f * ViewportGizmoTool::c_GizmoPixels;

		// A click on the Z ring's end (a handle) without moving: the gizmo's, the selection stays.
		click(imageCenter + glm::vec2(ringRadius, 0.0f));
		frames(10);
		CHECK_FALSE(viewport.IsPickPending());
		CHECK(selected() == target);

		// Inside the gizmo's circle between its rings, on the cube: the cube is picked.
		click(imageCenter + glm::vec2(0.3f, 0.3f) * ringRadius);
		CHECK(framesUntil([&]() { return selected() == cube; }));

		// A click on the view's name label (over the sky) opens its menu: no pick, the selection stays. Escape closes the menu.
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Label.1");
		REQUIRE(label);
		click(glm::vec2(label->GetCenter().x, label->GetCenter().y));
		frames(10);
		CHECK_FALSE(viewport.IsPickPending());
		CHECK(selected() == cube);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		frames(2);

		// A click on the sky (beside the label, away from the navigation gizmo in the top right corner) clears the selection.
		click(glm::vec2(label->Max.x + 40.0f, label->GetCenter().y));
		CHECK(framesUntil([&]() { return selected().is_null() && !viewport.IsPickPending(); }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.Editor.GameGraphics")
{
	TEST_CASE("The Game view and captures of the scene camera follow the player's options while playing; the Scene view keeps its own")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.DeviceFrames = &gpu;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportGameGraphics") / "Game") }, { "name", "Game" } });
		harness.AddScene();
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 0, 5 } } } } } } });
		harness.Run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "Medium" } } } });
		harness.Run("viewport.setSettings", { { "quality", "high" } });
		const nlohmann::json small = { { "width", 64 }, { "height", 64 }, { "overlays", false }, { "waitForAssets", false } };
		const auto captureQuality = [&](const char* camera)
		{
			nlohmann::json parameters = small;
			parameters["camera"] = camera;
			nlohmann::json result;
			harness.Capture(parameters, &result);
			return result["renderStats"]["quality"]["Preset"].get<std::string>();
		};
		EditorContext& context = harness.Context;
		ViewportRenderer* game = context.GetViewport().GetGameRenderer();
		REQUIRE(game);
		// The Game view's panel, as the editor draws it.
		Tests::ImGuiHarness ui;
		GameViewPanel panel;
		EditorPanelContext panelContext { context, harness.Commands, harness.Runner };
		const auto drawGameView = [&]()
		{
			ui.Frame([&]()
			{
				ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
				ImGui::SetNextWindowSize(ImVec2(320.0f, 240.0f));
				ImGui::Begin("Game", nullptr, ImGuiWindowFlags_NoSavedSettings);
				panel.OnUpdate(panelContext);
				panel.OnImGuiRender(panelContext);
				ImGui::End();
			});
			REQUIRE(game->GetSize().x > 0);
			return game->GetSceneRenderer().GetQuality().Preset;
		};

		// Outside play the game's quality is the project's.
		CHECK(captureQuality("scene") == "Medium");
		CHECK(captureQuality("editor") == "High");
		CHECK(drawGameView() == RendererQualityPreset::Medium);

		// A player's choice while playing: the Game view and the scene's camera follow it, the Scene view's editor camera not.
		harness.Run("play.start", { { "build", false } });
		REQUIRE(context.GetGameGraphics().SetOption("Preset", "Low"));
		CHECK(drawGameView() == RendererQualityPreset::Low);
		CHECK(captureQuality("scene") == "Low");
		CHECK(captureQuality("editor") == "High");
		harness.Run("play.stop");
		CHECK(drawGameView() == RendererQualityPreset::Medium);
		CHECK(captureQuality("scene") == "Medium");
		panel.OnDetach(panelContext);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The sun's Inspector line names the shadow maps the Scene view drew and the quality they come from")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportSunLine") / "Game") }, { "name", "Game" } });
		const std::string sun = harness.Run("entity.create", { { "name", "Sun" }, { "components", { { "DirectionalLight", { { "Intensity", 3.0 },
			{ "CastShadows", true } } } } } })["id"].get<std::string>();
		harness.Run("entity.create", { { "name", "Cube" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", { { "Primary", true } } },
			{ "Transform", { { "Translation", { 0, 0, 5 } } } } } } });
		harness.Run("camera.set", { { "position", { 0, 0, 4 } }, { "target", { 0, 0, 0 } } });
		harness.Run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "High" } } } });
		harness.Run("selection.set", { { "entities", { sun } } });
		EditorContext& context = harness.Context;

		// The Scene view at 1440 rows and more (High's sun shadows are 4096 there) beside the Inspector, as the editor draws them.
		Tests::ImGuiHarness ui({ ImVec2(2000.0f, 1700.0f), 1.0f });
		ViewportPanel scene;
		InspectorPanel inspector;
		EditorPanelContext panelContext { context, harness.Commands, harness.Runner };
		const auto drawLine = [&]()
		{
			for (int frame = 0; frame < 2; frame++)
			{
				ui.Frame([&]()
				{
					ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
					ImGui::SetNextWindowSize(ImVec2(1024.0f, 1600.0f));
					ImGui::Begin("Scene", nullptr, ImGuiWindowFlags_NoSavedSettings);
					scene.OnUpdate(panelContext);
					scene.OnImGuiRender(panelContext);
					ImGui::End();
					ImGui::SetNextWindowPos(ImVec2(1024.0f, 0.0f));
					ImGui::SetNextWindowSize(ImVec2(900.0f, 1600.0f));
					ImGui::Begin("Inspector", nullptr, ImGuiWindowFlags_NoSavedSettings);
					inspector.OnImGuiRender(panelContext);
					ImGui::End();
				});
			}
			const ViewportRenderer* renderer = context.GetViewport().FindRenderer();
			REQUIRE(renderer);
			REQUIRE(renderer->GetSize().y >= RendererQuality::c_HighResolutionRows);
			const std::optional<UI::ItemProbe::Item> line = UI::ItemProbe::Find("Inspector.DirectionalLight.ShadowQuality");
			REQUIRE(line.has_value());
			return line->Text;
		};

		// The project's quality: what S6 promises at High in a view of 1440 rows.
		CHECK(drawLine() == "Shadow maps: 5 x 8192 (Graphics Quality: High)");
		// A preset of the view's own.
		harness.Run("viewport.setSettings", { { "quality", "low" } });
		CHECK(drawLine() == "Shadow maps: 3 x 1024 in the Scene view (Low; the project: High)");
		// Through the scene's camera the view draws at the game's quality, which the view's own preset does not change: the
		// project's, and while playing the player's choice.
		harness.Run("viewport.setSettings", { { "pilotGameCamera", true } });
		CHECK(drawLine() == "Shadow maps: 5 x 8192 (Graphics Quality: High)");
		harness.Run("play.start", { { "build", false } });
		REQUIRE(context.GetGameGraphics().SetOption("Preset", "Medium"));
		CHECK(drawLine() == "Shadow maps: 4 x 2048 through the scene's camera (Medium, the player's; the project: High)");
		harness.Run("play.stop");
		CHECK(drawLine() == "Shadow maps: 5 x 8192 (Graphics Quality: High)");
		scene.OnDetach(panelContext);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The placement ghost shows in the Scene view's image and never in captures")
	{
		Tests::GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewportGPUHarness harness;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(Tests::CreateTemporaryDirectory("ViewportPlacementGhost") / "Game") }, { "name", "Game" },
			{ "template", "empty" } });
		harness.AddScene();
		EditorContext& context = harness.Context;
		EditorViewport& viewport = context.GetViewport();
		// Pure magenta: no pixel of the scene has it.
		viewport.GetToolSettings().Placement.Hit = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);

		// A cube placed on the cube's top, from a ray straight down onto it.
		PlacementPreview& preview = viewport.GetPlacementPreview();
		PlacementPointer pointer;
		pointer.Asset = BuiltinAssets::CubeMesh;
		pointer.PointerRay = Ray(glm::vec3(0.3f, 5.0f, 0.2f), glm::vec3(0.0f, -1.0f, 0.0f));
		pointer.MaxDistance = 1000.0f;
		pointer.FallbackDistance = 10.0f;
		preview.Update(context, pointer);
		REQUIRE(preview.GetKind() == PlacementPreview::Kind::Place);
		REQUIRE(preview.GetPlacement());
		REQUIRE(preview.GetPlacement()->Source == EditorPlacement::PlacementSource::Surface);
		REQUIRE_FALSE(preview.IsSizePending());
		const EditorPlacement::Placement& placement = *preview.GetPlacement();
		const AABB box(placement.PlacedBounds.Min + placement.Translation, placement.PlacedBounds.Max + placement.Translation);

		// The Scene view's renderer draws it.
		constexpr int c_Size = 64;
		ViewportRenderer* renderer = viewport.GetView(1).GetRenderer();
		REQUIRE(renderer);
		const std::optional<ViewportView> view = ResolveSceneView(context, 1.0f);
		REQUIRE(view);
		REQUIRE(renderer->Render(context, glm::uvec2(c_Size), *view, viewport.GetSettings(), true, RendererQuality::GetProjectQuality(), &preview));
		ReadbackImage readback;
		REQUIRE(Renderer::ReadTexture(renderer->GetOutputTexture(), readback));
		REQUIRE(readback.BytesPerPixel == 4);
		// The box's rectangle on screen, a pixel wider for the lines' rasterization.
		glm::vec2 low(std::numeric_limits<float>::max());
		glm::vec2 high(std::numeric_limits<float>::lowest());
		const glm::mat4 viewProjection = view->Camera.Projection * view->Camera.View;
		for (int corner = 0; corner < 8; corner++)
		{
			const glm::vec3 point((corner & 1) ? box.Max.x : box.Min.x, (corner & 2) ? box.Max.y : box.Min.y, (corner & 4) ? box.Max.z : box.Min.z);
			const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			const glm::vec2 pixel((ndc.x * 0.5f + 0.5f) * c_Size, (0.5f - ndc.y * 0.5f) * c_Size);
			low = glm::min(low, pixel);
			high = glm::max(high, pixel);
		}
		const auto isMagenta = [](const uint8_t* rgba)
		{
			return rgba[0] >= 252 && rgba[1] <= 3 && rgba[2] >= 252;
		};
		int inside = 0;
		int outside = 0;
		for (int y = 0; y < c_Size; y++)
		{
			for (int x = 0; x < c_Size; x++)
			{
				if (!isMagenta(&readback.Pixels[(static_cast<size_t>(y) * c_Size + static_cast<size_t>(x)) * 4]))
					continue;
				const bool within = x >= low.x - 1.0f && x <= high.x + 1.0f && y >= low.y - 1.0f && y <= high.y + 1.0f;
				(within ? inside : outside)++;
			}
		}
		CHECK(inside >= 40);
		CHECK(outside == 0);

		// A capture of the same view never shows it.
		const DecodedImage captured = harness.Capture({ { "width", c_Size }, { "height", c_Size } });
		int captureMagenta = 0;
		for (size_t index = 0; index + 3 < captured.Pixels.size(); index += 4)
			captureMagenta += isMagenta(&captured.Pixels[index]) ? 1 : 0;
		CHECK(captureMagenta == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
