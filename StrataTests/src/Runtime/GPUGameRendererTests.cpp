#include "Asset/AssetTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "TestHelpers.h"

#include "Strata/Core/EngineServices.h"
#include "Strata/Core/Log.h"
#include "Strata/Core/ProjectSettings.h"
#include "Strata/Core/SettingsRegistry.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Runtime/GameGraphicsService.h"
#include "Strata/Runtime/GameRenderer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = c_SceneTestSize;

	// Like a swapchain image: BGRA8 UNORM, read back as RGBA.
	struct WindowTarget
	{
		nvrhi::TextureHandle Texture;
		nvrhi::FramebufferHandle Framebuffer;

		explicit WindowTarget(nvrhi::IDevice* device, const glm::uvec2& size = glm::uvec2(c_Size))
		{
			nvrhi::TextureDesc desc;
			desc.width = size.x;
			desc.height = size.y;
			desc.format = nvrhi::Format::BGRA8_UNORM;
			desc.isRenderTarget = true;
			desc.debugName = "WindowTarget";
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;
			Texture = device->createTexture(desc);
			REQUIRE(Texture);
			Framebuffer = device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(Texture));
			REQUIRE(Framebuffer);
		}

		ReadbackImage Read() const
		{
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(Texture, image));
			for (size_t index = 0; index + 3 < image.Pixels.size(); index += 4)
				std::swap(image.Pixels[index], image.Pixels[index + 2]);
			return image;
		}
	};

	int CountPixels(const ReadbackImage& image, const std::function<bool(const glm::u8vec4&)>& predicate)
	{
		int count = 0;
		for (uint32_t y = 0; y < image.Height; y++)
		{
			for (uint32_t x = 0; x < image.Width; x++)
				count += predicate(GetPixelRGBA8(image, x, y)) ? 1 : 0;
		}
		return count;
	}

}

TEST_SUITE("GPU.Runtime.GameRenderer")
{
	TEST_CASE("Games render from their primary camera with their HUD, or show a message without one")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		WindowTarget target(gpu.GetNvrhiDevice());

		Ref<Scene> scene = CreateRef<Scene>("Level");
		AddNeutralPostProcess(*scene);
		AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		scene->CreateEntity("Sun").AddComponent<DirectionalLightComponent>().Intensity = 2.0f;
		TextComponent& hud = scene->CreateEntity("Hud").AddComponent<TextComponent>();
		hud.Text = "HUD";
		hud.FontSize = 12.0f;
		hud.ScreenAnchor = glm::vec2(0.5f, 0.1f);

		GameRenderer renderer;
		const glm::uvec2 size(c_Size, c_Size);
		CHECK_FALSE(renderer.Render(scene, target.Framebuffer, glm::uvec2(0, 0))); // Minimized
		CHECK_FALSE(renderer.Render(nullptr, target.Framebuffer, size));
		CHECK_FALSE(renderer.Render(scene, nullptr, size));

		// Without a camera: the message frame, a dark red background with light text.
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK(renderer.IsShowingMessage());
		ReadbackImage image = target.Read();
		const glm::u8vec4 corner = GetPixelRGBA8(image, 0, 0);
		CHECK(std::abs(corner.r - 41) <= 2);
		CHECK(std::abs(corner.g - 13) <= 2);
		CHECK(std::abs(corner.b - 13) <= 2);
		CHECK(CountPixels(image, [](const glm::u8vec4& pixel) { return pixel.r > 150 && pixel.g > 120; }) > 10);
		CHECK(renderer.GetStats().Texts == 1);

		// With a primary camera: the scene through it, with its screen-space text.
		Entity camera = scene->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 3.0f);
		camera.AddComponent<CameraComponent>().ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK_FALSE(renderer.IsShowingMessage());
		image = target.Read();
		CHECK(GetPixelRGBA8(image, c_Size / 2, c_Size / 2).r > 150); // The lit cube
		CHECK(GetPixelRGBA8(image, 1, c_Size - 2) == glm::u8vec4(0, 0, 0, 255));
		CHECK(renderer.GetStats().Texts == 1);
		CHECK(GetDrawnCounts(renderer.GetSceneRenderer()).Instances == 1);

		// A deactivated camera no longer counts.
		camera.SetActive(false);
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK(renderer.IsShowingMessage());
		camera.SetActive(true);
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK_FALSE(renderer.IsShowingMessage());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A game that prepared the scene it loads shows it without compiling anything")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		WindowTarget target(gpu.GetNvrhiDevice());
		const glm::uvec2 size(c_Size, c_Size);
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		GameRenderer renderer;

		Ref<Scene> scene = CreateRef<Scene>("Level");
		scene->CreateEntity("PostProcess").AddComponent<PostProcessComponent>().AntiAliasingMethod = AntiAliasingMode::TAA;
		AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		AddSun(*scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		scene->CreateEntity("Sign").AddComponent<TextComponent>().Text = "Sign";
		Entity camera = scene->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 3.0f);
		camera.AddComponent<CameraComponent>();
		scene->CreateEntity("Hud").AddComponent<TextComponent>().Text = "HUD";

		// Frames go on while the scene loads, as the game's do.
		PrepareLoadedScene(*scene, [&]
		{
			REQUIRE(renderer.RenderEmpty(target.Framebuffer, size));
			return renderer.PrepareScene(*scene);
		});
		const size_t waits = pipelines.GetWaits().size();
		for (uint32_t frame = 0; frame < 6; frame++)
		{
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "frame ", frame, " waited for ", DescribeWaitsSince(waits));
		}
		CHECK_FALSE(renderer.IsShowingMessage());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Global illumination switched on in a game somebody plays holds up no frame, and in a run that ends by itself its first frame has it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		WindowTarget target(gpu.GetNvrhiDevice());
		const glm::uvec2 size(c_Size, c_Size);
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		Ref<Scene> scene = CreateRef<Scene>("Level");
		AddNeutralPostProcess(*scene);
		AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		AddSun(*scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		Entity camera = scene->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 3.0f);
		camera.AddComponent<CameraComponent>();
		const auto setLight = [&scene](bool enabled)
		{
			for (const auto [entity, postProcess] : scene->GetRegistry().view<PostProcessComponent>().each())
				postProcess.GlobalIllumination = enabled;
		};
		RendererQualitySettings quality = RendererQuality::GetPreset(RendererQualityPreset::High);
		quality.GlobalIllumination = GlobalIlluminationLevel::High;

		GameRenderer played(false);
		played.SetQualityOverride(quality);
		PrepareLoadedScene(*scene, [&]
		{
			REQUIRE(played.RenderEmpty(target.Framebuffer, size));
			return played.PrepareScene(*scene);
		});
		REQUIRE(played.Render(scene, target.Framebuffer, size));
		CHECK_FALSE(played.GetStats().GlobalIllumination);
		const size_t waits = pipelines.GetWaits().size();
		{
			CompilerGate compiling(3);
			setLight(true);
			for (int frame = 0; frame < 3; frame++)
			{
				REQUIRE(played.Render(scene, target.Framebuffer, size));
				CHECK_FALSE(played.GetStats().GlobalIllumination);
				CHECK(played.GetStats().GlobalIlluminationWaitsForPipelines);
			}
		}
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		while (!played.GetStats().GlobalIllumination && std::chrono::steady_clock::now() < deadline)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			REQUIRE(played.Render(scene, target.Framebuffer, size));
			gpu.GetDevice().WaitForIdle();
		}
		CHECK(played.GetStats().GlobalIllumination);
		CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));

		// Nothing is left of what was compiled: the frame that asks for the light waits for its pipelines.
		pipelines.Clear();
		setLight(false);
		GameRenderer run;
		run.SetQualityOverride(quality);
		REQUIRE(run.Render(scene, target.Framebuffer, size));
		setLight(true);
		REQUIRE(run.Render(scene, target.Framebuffer, size));
		CHECK(run.GetStats().GlobalIllumination);
		CHECK_FALSE(run.GetStats().GlobalIlluminationWaitsForPipelines);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A game whose quality asks for rays its device lacks says so once, with the reason")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		WindowTarget target(gpu.GetNvrhiDevice());
		Ref<Scene> scene = CreateRef<Scene>("Level");
		AddNeutralPostProcess(*scene);
		scene->CreateEntity("Camera").AddComponent<CameraComponent>();
		GameRenderer renderer;
		RendererQualitySettings quality;
		quality.Reflections = ReflectionsQuality::Traced;
		renderer.SetQualityOverride(quality);
		const ScopedLogLevel infoLog(LogLevel::Info);
		const LogCapture log;
		for (int frame = 0; frame < 3; frame++)
			REQUIRE(renderer.Render(scene, target.Framebuffer, glm::uvec2(c_Size, c_Size)));
		const GraphicsDeviceInfo& device = gpu.GetDevice().GetInfo();
		size_t reports = 0;
		for (const LogEntry& entry : log.GetEntries())
			reports += entry.Message == "The graphics quality asks for ray tracing, which this run does without. " + device.RayQueryUnavailable ? 1 : 0;
		CHECK(reports == (device.SupportsRayQuery ? 0 : 1));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A game's temporal anti-aliasing starts again with each scene it shows and when its camera returns")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		WindowTarget target(gpu.GetNvrhiDevice());
		const auto makeLevel = [](const char* name)
		{
			Ref<Scene> level = CreateRef<Scene>(name);
			PostProcessComponent& postProcess = AddNeutralPostProcess(*level);
			postProcess.AntiAliasing = true;
			postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
			AddMesh(*level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
			Entity camera = level->CreateEntity("Camera");
			camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 3.0f);
			camera.AddComponent<CameraComponent>();
			return level;
		};
		const Ref<Scene> first = makeLevel("First");
		const Ref<Scene> second = makeLevel("Second");
		GameRenderer renderer;
		const glm::uvec2 size(c_Size, c_Size);
		const SceneRendererStats& stats = renderer.GetSceneRenderer().GetStats();
		for (int frame = 0; frame < 3; frame++)
			REQUIRE(renderer.Render(first, target.Framebuffer, size));
		CHECK(stats.TemporalFrames == 3);
		CHECK(stats.HistoryResets == 1);
		// A level load.
		REQUIRE(renderer.Render(second, target.Framebuffer, size));
		CHECK(stats.TemporalFrames == 1);
		CHECK(stats.HistoryResets == 2);
		REQUIRE(renderer.Render(second, target.Framebuffer, size));
		CHECK(stats.TemporalFrames == 2);
		// The camera goes (the message shows) and comes back.
		Entity camera = second->FindEntityByName("Camera");
		camera.SetActive(false);
		REQUIRE(renderer.Render(second, target.Framebuffer, size));
		CHECK(renderer.IsShowingMessage());
		camera.SetActive(true);
		REQUIRE(renderer.Render(second, target.Framebuffer, size));
		CHECK(stats.TemporalFrames == 1);
		CHECK(stats.HistoryResets == 3);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A game's sun shadows are final in the first frame of each scene it shows and when its camera returns")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		WindowTarget target(gpu.GetNvrhiDevice());
		const auto makeLevel = [](const char* name)
		{
			Ref<Scene> level = CreateRef<Scene>(name);
			AddNeutralPostProcess(*level);
			AddMesh(*level, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(40.0f);
			AddMesh(*level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f, 0.5f, 0.0f), "Cube");
			AddSun(*level, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.2f)), 2.0f);
			Entity camera = level->CreateEntity("Camera");
			camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 6.0f);
			camera.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(glm::vec3(0.0f, -3.0f, -6.0f)));
			camera.AddComponent<CameraComponent>();
			return level;
		};
		const Ref<Scene> first = makeLevel("First");
		const Ref<Scene> second = makeLevel("Second");
		second->FindEntityByName("Cube").GetComponent<TransformComponent>().Translation.x = 1.5f;
		GameRenderer renderer;
		const glm::uvec2 size(c_Size, c_Size);
		const SceneRendererStats& stats = renderer.GetSceneRenderer().GetStats();
		const auto render = [&](GameRenderer& game, const Ref<Scene>& scene)
		{
			REQUIRE(game.Render(scene, target.Framebuffer, size));
			return target.Read();
		};
		// The stable cascades depend on the view alone: a scene's first frame (just drawn) has the cascades of a game that never
		// showed another scene, and the frames after it are that game's (from the second on: spatial reflections read the
		// previous frame's color).
		const auto checkFinal = [&](const Ref<Scene>& scene)
		{
			CHECK(stats.CascadeCount > 0);
			CHECK(stats.ScreenShadows);
			const auto cascades = stats.Cascades;
			const ReadbackImage next = render(renderer, scene);
			GameRenderer fresh;
			render(fresh, scene);
			CHECK(fresh.GetSceneRenderer().GetStats().Cascades == cascades);
			CHECK(render(fresh, scene).Pixels == next.Pixels);
		};
		render(renderer, first);
		checkFinal(first);
		// A level load.
		render(renderer, second);
		checkFinal(second);
		// The camera goes (the message shows) and comes back.
		Entity camera = second->FindEntityByName("Camera");
		camera.SetActive(false);
		REQUIRE(renderer.Render(second, target.Framebuffer, size));
		CHECK(renderer.IsShowingMessage());
		camera.SetActive(true);
		render(renderer, second);
		checkFinal(second);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The perf log's Render columns hold what the game's frame drew, with the GPU's counts")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		WindowTarget target(gpu.GetNvrhiDevice());
		Ref<Scene> scene = CreateRef<Scene>("Level");
		AddNeutralPostProcess(*scene);
		for (int index = 0; index < 3; index++)
			AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(static_cast<float>(index) - 1.0f, 0.0f, 0.0f), "Cube");
		// And a thousand out of view behind the camera, so that the first frame's upload shows in megabytes.
		for (int index = 0; index < 1000; index++)
			AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(static_cast<float>(index % 40), static_cast<float>(index / 40), 40.0f), "Behind");
		Entity camera = scene->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 6.0f);
		camera.AddComponent<CameraComponent>();
		// A shadowed lamp above the cubes: its six views are drawn in the first frame.
		Entity lamp = AddPointLight(*scene, glm::vec3(0.0f, 2.0f, 1.0f), glm::vec3(1.0f), 10.0f, 5.0f);
		lamp.GetComponent<PointLightComponent>().CastShadows = true;

		const auto writeRow = [](const FramePerfColumnGroup& group)
		{
			std::string line;
			FramePerfRow row(line);
			group.Write(row);
			CHECK(row.GetCount() == group.Names.size());
			return line;
		};
		// Without a renderer (a headless game), or before its first frame: empty fields.
		const FramePerfColumnGroup headless = GameRenderer::MakePerfLogColumns(nullptr);
		CHECK(headless.Names == std::vector<std::string> { "DrawCalls", "Instances", "Triangles", "VisibleProxies", "OccludedProxies", "InstanceUploadMB",
			"LocalShadowLights", "LocalShadowViewsDrawn" });
		CHECK(writeRow(headless) == ",,,,,,,,");
		GameRenderer renderer;
		const FramePerfColumnGroup columns = GameRenderer::MakePerfLogColumns(&renderer);
		CHECK(writeRow(columns) == ",,,,,,,,");

		REQUIRE(renderer.Render(scene, target.Framebuffer, glm::uvec2(c_Size)));
		renderer.GetSceneRenderer().ResolveGPUStats(true);
		const DrawnCounts drawn = GetDrawnCounts(renderer.GetSceneRenderer());
		REQUIRE(drawn.Instances == 3);
		std::vector<double> values;
		std::stringstream fields(writeRow(columns).substr(1));
		for (std::string field; std::getline(fields, field, ',');)
			values.push_back(std::stod(field));
		REQUIRE(values.size() == 8);
		CHECK(values[0] == static_cast<double>(drawn.Draws));
		CHECK(values[1] == 3.0);
		CHECK(values[2] == static_cast<double>(drawn.Triangles));
		CHECK(values[3] == static_cast<double>(drawn.VisibleProxies));
		CHECK(values[4] == 0.0);
		CHECK(values[5] > 0.0); // The first frame uploads the instances
		CHECK(values[6] == 1.0);
		CHECK(values[7] == 6.0);
		// The next frame keeps the lamp's views: nothing reaching them changed.
		REQUIRE(renderer.Render(scene, target.Framebuffer, glm::uvec2(c_Size)));
		std::stringstream next(writeRow(columns).substr(1));
		values.clear();
		for (std::string field; std::getline(next, field, ',');)
			values.push_back(std::stod(field));
		REQUIRE(values.size() == 8);
		CHECK(values[6] == 1.0);
		CHECK(values[7] == 0.0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The perf log's Renderer columns hold what the renderer and its device hold and have counted")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const FramePerfColumnGroup columns = GameRenderer::MakeDevicePerfLogColumns();
		CHECK(columns.Names == std::vector<std::string> { "Renderer.DeviceFrames", "Renderer.CompletedSubmissions", "Renderer.SwapchainCreations",
			"Renderer.FramesInFlight", "Renderer.PooledFrameQueries", "Renderer.FrameNumber", "Renderer.BindlessSlots", "Renderer.BindlessCapacity",
			"Renderer.DeferredReleases", "Renderer.StagingBuffersCreated", "Renderer.StagingIdleMB", "Renderer.StagingPendingMB", "Renderer.TimestampSlots",
			"Renderer.UploadBatches" });
		GraphicsDevice& device = gpu.GetDevice();
		for (int frame = 0; frame < 3; frame++)
		{
			REQUIRE(device.BeginFrame());
			Renderer::BeginFrame();
			device.EndFrame();
		}

		std::string line;
		FramePerfRow row(line);
		columns.Write(row);
		REQUIRE(row.GetCount() == columns.Names.size());
		std::vector<double> values;
		std::stringstream fields(line.substr(1));
		for (std::string field; std::getline(fields, field, ',');)
			values.push_back(std::stod(field));
		REQUIRE(values.size() == columns.Names.size());
		const GraphicsDeviceCounters counters = device.GetCounters();
		CHECK(values[0] == static_cast<double>(device.GetFrameIndex()));
		CHECK(values[1] == static_cast<double>(counters.CompletedSubmissions));
		CHECK(values[2] == 0.0); // Headless: no swapchain
		CHECK(values[3] >= 1.0);
		CHECK(values[3] <= static_cast<double>(device.GetMaxFramesInFlight()));
		CHECK(values[4] == static_cast<double>(counters.PooledFrameQueries));
		CHECK(values[5] == static_cast<double>(Renderer::GetFrameNumber()));
		CHECK(values[6] == static_cast<double>(Renderer::GetBindlessTextures().GetAllocatedCount()));
		CHECK(values[7] >= values[6]);
		CHECK(values[8] == static_cast<double>(Renderer::GetDeferredReleases().GetPendingCount()));
		CHECK(values[9] == static_cast<double>(Renderer::GetStagingPool().GetCreatedCount()));
		CHECK(values[10] >= 0.0);
		CHECK(values[11] >= 0.0);
		CHECK(values[12] == static_cast<double>(Renderer::GetGPUProfiler().GetSlotCount()));
		CHECK(values[13] == static_cast<double>(Renderer::GetUploadQueue().GetStats().Batches));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Games render without an entity-ID buffer, and without an output texture until they show text")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		WindowTarget target(gpu.GetNvrhiDevice());
		Ref<Scene> scene = CreateRef<Scene>("Level");
		AddNeutralPostProcess(*scene);
		AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		scene->CreateEntity("Sun").AddComponent<DirectionalLightComponent>().Intensity = 2.0f;
		Entity camera = scene->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 3.0f);
		camera.AddComponent<CameraComponent>().ClearColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);

		// The image goes straight into the window: the targets a game does not use are never made.
		GameRenderer renderer;
		const glm::uvec2 size(c_Size, c_Size);
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK(GetPixelRGBA8(target.Read(), c_Size / 2, c_Size / 2).r > 150); // The lit cube
		CHECK(renderer.GetSceneRenderer().GetEntityIDTexture() == nullptr);
		CHECK(renderer.GetSceneRenderer().GetOutputTexture() == nullptr);
		CHECK(renderer.GetSceneRenderer().GetDepthTexture() != nullptr);

		// A HUD is composed in the output texture first.
		TextComponent& hud = scene->CreateEntity("Hud").AddComponent<TextComponent>();
		hud.Text = "HUD";
		hud.FontSize = 12.0f;
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK(renderer.GetStats().Texts == 1);
		CHECK(renderer.GetSceneRenderer().GetOutputTexture() != nullptr);
		CHECK(renderer.GetSceneRenderer().GetEntityIDTexture() == nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Resizing the window right after a frame keeps the frame's render targets until the GPU is done")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// The message frame draws no mesh, so its frames only clear the prepass targets, which NVRHI's Vulkan backend does
		// not keep alive for the GPU; the renderer recreates its targets at every new window size.
		Ref<Scene> scene = CreateRef<Scene>("Empty");
		const glm::uvec2 sizes[] = { { 64, 48 }, { 80, 64 }, { 48, 72 } };
		std::vector<WindowTarget> targets;
		for (const glm::uvec2& size : sizes)
			targets.emplace_back(gpu.GetNvrhiDevice(), size);

		GameRenderer renderer;
		for (int frame = 0; frame < 18; frame++)
		{
			const size_t index = static_cast<size_t>(frame) % targets.size();
			REQUIRE(renderer.Render(scene, targets[index].Framebuffer, sizes[index]));
			CHECK(renderer.IsShowingMessage());
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A game follows the project's quality by its version, and an override wins")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		WindowTarget target(gpu.GetNvrhiDevice());
		Ref<Scene> scene = CreateRef<Scene>("Level");
		AddNeutralPostProcess(*scene);
		AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		AddSun(*scene, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.2f)), 2.0f);
		Entity camera = scene->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 3.0f);
		camera.AddComponent<CameraComponent>();
		const glm::uvec2 size(c_Size, c_Size);
		GameRenderer renderer;

		// Without a provider (tests and tools): Medium, SceneRendererSpecification's default.
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK(renderer.GetQuality().Preset == RendererQualityPreset::Medium);
		CHECK(renderer.GetStats().ShadowMapSize == 2048);
		{
			// A project's Custom value; the section in a registry of the test's own.
			SettingsRegistry registry;
			REQUIRE(registry.Register(RendererQuality::MakeSection()));
			ProjectSettingsValues values;
			EngineServices::ScopedProvider<IProjectSettings> provider(values);
			const auto set = [&](const nlohmann::json& value)
			{
				std::string error;
				REQUIRE_MESSAGE(values.Set(RendererQuality::c_SectionId, value, registry, &error), error);
			};
			set({ { "Preset", "Custom" }, { "ShadowResolution", "1024" } });
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetQuality().Preset == RendererQualityPreset::Custom);
			CHECK(renderer.GetStats().ShadowMapSize == 1024);
			// A change of the project's value: the next frame follows it, also an empty one.
			set({ { "Preset", "Low" } });
			REQUIRE(renderer.RenderEmpty(target.Framebuffer, size));
			CHECK(renderer.GetQuality() == RendererQuality::GetPreset(RendererQualityPreset::Low));
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetStats().ShadowMapSize == 1024);
			CHECK(renderer.GetStats().Quality.ShadowCascades == 3);

			// An override wins over the project, whatever it changes to, until it is cleared.
			renderer.SetQualityOverride(RendererQuality::GetPreset(RendererQualityPreset::Ultra), "--quality");
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetQuality() == RendererQuality::GetPreset(RendererQualityPreset::Ultra));
			set({ { "Preset", "Medium" } });
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetQuality().Preset == RendererQualityPreset::Ultra);
			renderer.SetQualityOverride(std::nullopt);
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetQuality() == RendererQuality::GetPreset(RendererQualityPreset::Medium));
		}
		// The provider gone: Medium again.
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK(renderer.GetQuality().Preset == RendererQualityPreset::Medium);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The game renderer follows the player's options and the command line")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// Below 1440 rows High and Ultra would allocate 64 and 256 MiB of cascades: the test stays with Low and Medium.
		const glm::uvec2 size(640, 360);
		WindowTarget target(gpu.GetNvrhiDevice(), size);
		Ref<Scene> scene = CreateRef<Scene>("Level");
		AddNeutralPostProcess(*scene);
		AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		AddSun(*scene, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.2f)), 2.0f);
		Entity camera = scene->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 3.0f);
		camera.AddComponent<CameraComponent>();
		GameRenderer renderer;

		SettingsRegistry registry;
		REQUIRE(registry.Register(RendererQuality::MakeSection()));
		ProjectSettingsValues values;
		std::string error;
		REQUIRE_MESSAGE(values.Set(RendererQuality::c_SectionId, { { "Preset", "Medium" } }, registry, &error), error);
		{
			GameGraphicsService graphics(&values, nullptr, &registry);
			EngineServices::ScopedProvider<IGameGraphics> provider(graphics);
			// The info line each change of the preset or its source writes names where the preset comes from.
			const ScopedLogLevel infoLog(LogLevel::Info);
			const LogCapture log;
			const auto logged = [&log](std::string_view message)
			{
				const std::vector<LogEntry> entries = log.GetEntries();
				return std::count_if(entries.begin(), entries.end(), [message](const LogEntry& entry) { return entry.Message == message; });
			};
			// The player's preset reaches the next frame.
			REQUIRE(graphics.SetOption("Preset", "Low"));
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetQuality().HasSameKnobs(RendererQuality::GetPreset(RendererQualityPreset::Low)));
			CHECK(renderer.GetSceneRenderer().GetShadowMapSize() == 1024);
			CHECK(logged("Graphics quality: Low (the player's)") == 1);
			REQUIRE(graphics.SetOption("Preset", "Medium"));
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetSceneRenderer().GetShadowMapSize() == 2048);
			// The command line's preset over the player's.
			graphics.SetCommandLinePreset(RendererQualityPreset::Low);
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetSceneRenderer().GetShadowMapSize() == 1024);
			CHECK(renderer.GetStats().Quality.ShadowCascades == 3);
			CHECK(logged("Graphics quality: Low (--quality)") == 1);
			// Without either, what the player's machine is recommended, named so.
			graphics.SetCommandLinePreset(std::nullopt);
			REQUIRE(graphics.ResetOptions(""));
			REQUIRE_MESSAGE(values.Set(RendererQuality::c_SectionId, { { "Preset", "High" } }, registry, &error), error);
			graphics.SetPlayerHardware(PlayerHardware { GraphicsDeviceType::Integrated, 8ull << 30, 1080 });
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetSceneRenderer().GetShadowMapSize() == 1024);
			CHECK(logged("Graphics quality: Low (recommended for this graphics card)") == 1);
			// An override still wins over all.
			renderer.SetQualityOverride(RendererQuality::GetPreset(RendererQualityPreset::Medium));
			REQUIRE(renderer.Render(scene, target.Framebuffer, size));
			CHECK(renderer.GetSceneRenderer().GetShadowMapSize() == 2048);
			renderer.SetQualityOverride(std::nullopt);
			REQUIRE(renderer.RenderEmpty(target.Framebuffer, size));
			CHECK(renderer.GetQuality().HasSameKnobs(RendererQuality::GetPreset(RendererQualityPreset::Low)));
			// An ordinary graphics card: High, but without the global illumination it cannot carry (an empty frame has no cascades).
			graphics.SetPlayerHardware(PlayerHardware { GraphicsDeviceType::Discrete, 8ull << 30, 1080 });
			REQUIRE(renderer.RenderEmpty(target.Framebuffer, size));
			RendererQualitySettings high = RendererQuality::GetPreset(RendererQualityPreset::High);
			high.GlobalIllumination = GlobalIlluminationLevel::Off;
			CHECK(renderer.GetQuality().Preset == RendererQualityPreset::High);
			CHECK(renderer.GetQuality().GlobalIllumination == GlobalIlluminationLevel::Off);
			CHECK(renderer.GetQuality().HasSameKnobs(high));
		}
		// No provider: the project's (none here: Medium, the tests' and tools' default).
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK(renderer.GetQuality().Preset == RendererQualityPreset::Medium);
		CHECK(renderer.GetSceneRenderer().GetShadowMapSize() == 2048);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A game shows the mirrors its scene has, as many as the player's options say")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			MESSAGE("skipped: the device has no clip distances");
			return;
		}
		SceneTestAssets assets;
		const glm::uvec2 size(320, 180);
		WindowTarget target(gpu.GetNvrhiDevice(), size);
		Ref<Scene> scene = CreateRef<Scene>("Level");
		AddNeutralPostProcess(*scene);
		AddMesh(*scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f, 1.0f, -1.0f), "Cube");
		scene->CreateEntity("Puddle").AddComponent<PlanarReflectionComponent>().Size = glm::vec2(6.0f);
		Entity camera = scene->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.5f, 4.0f);
		camera.AddComponent<CameraComponent>();
		SettingsRegistry registry;
		REQUIRE(registry.Register(RendererQuality::MakeSection()));
		ProjectSettingsValues values;
		std::string error;
		REQUIRE_MESSAGE(values.Set(RendererQuality::c_SectionId, { { "Preset", "Medium" } }, registry, &error), error);
		GameGraphicsService graphics(&values, nullptr, &registry);
		EngineServices::ScopedProvider<IGameGraphics> provider(graphics);
		GameRenderer renderer;
		// A program's renderer prepares a mirror's view beside its frames.
		const auto renderUntil = [&](uint32_t mirrors)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			do
			{
				REQUIRE(renderer.Render(scene, target.Framebuffer, size));
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (renderer.GetStats().PlanarReflections != mirrors && std::chrono::steady_clock::now() < deadline);
			return renderer.GetStats().PlanarReflections;
		};
		CHECK(renderUntil(1) == 1);
		REQUIRE(graphics.SetOption("PlanarReflections", "Off"));
		REQUIRE(renderer.Render(scene, target.Framebuffer, size));
		CHECK(renderer.GetStats().PlanarReflections == 0);
		REQUIRE(graphics.SetOption("PlanarReflections", "One"));
		CHECK(renderUntil(1) == 1);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
