#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Audio/AudioTestUtils.h"
#include "Editor/CommandJournal.h"
#include "Editor/EditorCamera.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/SceneView.h"
#include "Editor/UndoStack.h"
#include "Editor/PlanarReflectionStatus.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/StreamingView.h"
#include "Panels/ViewportGizmoTool.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportTool.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/RuntimeAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/GPUProfiler.h>
#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/PipelineCache.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Renderer/TextureStreamer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_GridImageSize = 256;
	constexpr uint32_t c_GridTile = 16;

	// The editor grid through an editor camera, as the Scene view draws it (ViewportView::SetEditorGrid), over an empty scene.
	ReadbackImage RenderEditorGrid(SceneRenderer& renderer, Scene& scene, const EditorCamera& camera)
	{
		ViewportView view;
		view.Camera = camera.GetSceneCamera(1.0f);
		view.SetEditorGrid(camera);
		SceneRenderOptions options;
		options.ShowGrid = true;
		options.GridPlane = view.GridPlane;
		options.GridFadeDistance = view.GridFadeDistance;
		options.GridBehindScene = view.GridBehindScene;
		return RenderToImage(renderer, scene, view.Camera, options);
	}

	// The share of the image's tiles (c_GridTile pixels square) with a pixel the grid changed against `plain`.
	float GetGridTileShare(const ReadbackImage& grid, const ReadbackImage& plain, const glm::uvec2& from = glm::uvec2(0),
		const glm::uvec2& to = glm::uvec2(c_GridImageSize))
	{
		uint32_t tiles = 0;
		uint32_t covered = 0;
		for (uint32_t tileY = from.y; tileY + c_GridTile <= to.y; tileY += c_GridTile)
		{
			for (uint32_t tileX = from.x; tileX + c_GridTile <= to.x; tileX += c_GridTile)
			{
				tiles++;
				bool changed = false;
				for (uint32_t y = tileY; y < tileY + c_GridTile && !changed; y++)
				{
					for (uint32_t x = tileX; x < tileX + c_GridTile && !changed; x++)
						changed = GetPixelRGBA8(grid, x, y) != GetPixelRGBA8(plain, x, y);
				}
				covered += changed ? 1 : 0;
			}
		}
		return tiles > 0 ? static_cast<float>(covered) / static_cast<float>(tiles) : 0.0f;
	}

	// An editor at 1600 x 900 in a new basic 3D project, its frames inside device frames as the application runs them (so
	// released resources retire and the views render), with a camera that looks at `Focus` in every view.
	class ViewsEditor
	{
	public:
		explicit ViewsEditor(GPUContext& gpu, const char* name)
			: m_GPU(gpu), Editor({ ImVec2(1600.0f, 900.0f), 1.0f })
		{
			Frames(1);
			Editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory(name) / name) }, { "name", name },
				{ "template", "basic3d" } });
			Frames(2);
			Panel = Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(Panel);
		}

		void Frames(int count)
		{
			for (int frame = 0; frame < count; frame++)
			{
				REQUIRE(m_GPU.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				Editor.Frames(1);
				m_GPU.GetDevice().EndFrame();
			}
		}

		// By the clock (picks read the entity-ID buffer back frames later, assets load in the background).
		bool FramesUntil(const std::function<bool()>& condition, std::chrono::milliseconds timeout = std::chrono::seconds(30))
		{
			const auto deadline = std::chrono::steady_clock::now() + timeout;
			while (std::chrono::steady_clock::now() < deadline)
			{
				if (condition())
					return true;
				Frames(1);
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			return condition();
		}

		void Click(const glm::vec2& at)
		{
			Editor.Harness.MoveMouse(ImVec2(at.x, at.y));
			Frames(2);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Frames(1);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Frames(1);
		}

		// Where a world point shows in view `slot`'s image, in the window's coordinates.
		glm::vec2 ToScreen(uint32_t slot, const glm::vec3& point)
		{
			const ViewportImageArea& image = Panel->GetImageArea(slot);
			const SceneCamera camera = Editor.Context().GetViewport().GetView(slot).GetCamera().GetSceneCamera(image.Size.x / image.Size.y);
			const glm::vec4 clip = camera.Projection * camera.View * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
		}

		// Runs a command through the editor's runner, frames inside device frames until it completed (captures render on
		// later frames).
		EditorCommandResult RunFrames(std::string_view name, const nlohmann::json& parameters)
		{
			auto completed = std::make_shared<std::optional<EditorCommandResult>>();
			Editor.Layer->GetCommandRunner().Run(Editor.Context(), Editor.Layer->GetCommands(), name, parameters,
				[completed](const EditorCommandResult& result) { *completed = result; });
			REQUIRE(FramesUntil([&]() { return completed->has_value(); }));
			return **completed;
		}

		nlohmann::json GetSelected()
		{
			const Entity primary = Editor.Context().GetPrimarySelection();
			return primary ? UUIDToJson(primary.GetUUID()) : nlohmann::json();
		}

	private:
		GPUContext& m_GPU;
	public:
		HarnessEditor Editor;
		ViewportPanel* Panel = nullptr;
	};

}

TEST_SUITE("GPU.Editor.Views")
{
	TEST_CASE("The grid shows in the front and side views, in top views zoomed in and far out, and around a far focus")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Scene scene;
		AddNeutralPostProcess(scene);
		SceneRenderer renderer;
		renderer.SetViewportSize(c_GridImageSize, c_GridImageSize);

		EditorCamera plainCamera;
		const ReadbackImage plain = RenderToImage(renderer, scene, plainCamera.GetSceneCamera(1.0f));

		// The axis views face their planes: the front view the plane z = 0, the side views x = 0 (rays parallel to the ground
		// would never meet it). Their target is off the origin, so the axes are not all that shows.
		for (SceneViewAxis axis : { SceneViewAxis::Front, SceneViewAxis::Back, SceneViewAxis::Right, SceneViewAxis::Left })
		{
			CAPTURE(SceneViewAxisToString(axis));
			EditorCamera camera;
			camera.SetTarget(glm::vec3(3.3f, 2.2f, 1.1f));
			camera.SetDistance(15.0f);
			camera.SetAxisView(axis);
			REQUIRE(camera.IsOrthographic());
			CHECK(GetGridTileShare(RenderEditorGrid(renderer, scene, camera), plain) > 0.9f);
		}

		// Top views from 20 m to 5 km high, with the camera's default clip planes (the 5 km view's distance lies far beyond its
		// far plane): some level of the grid shows over the whole image at every height, so no height falls between levels
		// (the view is also far beyond the perspective fade distance). Below 16 m the finest level's lines (1 m) are more than
		// a tile apart: a 5 m view shows them, every fifth of the image.
		{
			EditorCamera camera;
			camera.SetTarget(glm::vec3(0.37f, 0.0f, -0.61f) * 5.0f);
			camera.SetDistance(5.0f / (2.0f * std::tan(glm::radians(camera.GetFOV()) * 0.5f)));
			camera.SetAxisView(SceneViewAxis::Top);
			CHECK(GetGridTileShare(RenderEditorGrid(renderer, scene, camera), plain) > 0.4f);
		}
		constexpr int c_Heights = 20;
		for (int step = 0; step <= c_Heights; step++)
		{
			const float height = 20.0f * std::pow(250.0f, static_cast<float>(step) / static_cast<float>(c_Heights));
			CAPTURE(height);
			EditorCamera camera;
			camera.SetTarget(glm::vec3(0.37f, 0.0f, -0.61f) * height);
			camera.SetDistance(height / (2.0f * std::tan(glm::radians(camera.GetFOV()) * 0.5f)));
			camera.SetAxisView(SceneViewAxis::Top);
			CHECK(camera.GetOrthographicHeight() == doctest::Approx(height));
			CHECK(GetGridTileShare(RenderEditorGrid(renderer, scene, camera), plain) > 0.9f);
		}

		// A perspective view orbiting 400 m away from a point on the ground: lines around the focus, at the image's center.
		EditorCamera far;
		far.SetTarget(glm::vec3(123.0f, 0.0f, -77.0f));
		far.SetDistance(400.0f);
		REQUIRE(far.SetClipPlanes(0.5f, 1.0e4f));
		const glm::uvec2 center(c_GridImageSize / 2);
		CHECK(GetGridTileShare(RenderEditorGrid(renderer, scene, far), plain, center - glm::uvec2(32), center + glm::uvec2(32)) == 1.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The grid of an orthographic front or side view is the scene's backdrop: never over what stands behind or in front of its plane")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle white = assets.AddMaterial(UnlitColor({ 1.0f, 1.0f, 1.0f, 1.0f }));
		// Boxes behind the plane z = 0 and in front of it, seen from the front; and a box far behind it, where the eye of a view
		// looking at it stands behind the plane too.
		const glm::vec3 behind(-2.0f, 1.0f, -6.0f);
		const glm::vec3 inFront(2.0f, 1.0f, 6.0f);
		const glm::vec3 farBehind(0.0f, 1.0f, -300.0f);
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		for (const glm::vec3& position : { behind, inFront, farBehind })
			AddMesh(scene, BuiltinAssets::CubeMesh, white, position, "Box").GetComponent<TransformComponent>().Scale = glm::vec3(2.0f);
		SceneRenderer renderer;
		renderer.SetViewportSize(c_GridImageSize, c_GridImageSize);

		const auto check = [&](const glm::vec3& target, std::initializer_list<glm::vec3> boxes)
		{
			EditorCamera camera;
			camera.SetTarget(target);
			camera.SetDistance(12.0f);
			camera.SetAxisView(SceneViewAxis::Front);
			REQUIRE(camera.IsOrthographic());
			const ReadbackImage plain = RenderToImage(renderer, scene, camera.GetSceneCamera(1.0f));
			const ReadbackImage grid = RenderEditorGrid(renderer, scene, camera);
			// The boxes' faces are white with the grid as without it.
			const glm::mat4 viewProjection = camera.GetProjectionMatrix(1.0f) * camera.GetViewMatrix();
			for (const glm::vec3& box : boxes)
			{
				const glm::vec4 clip = viewProjection * glm::vec4(box, 1.0f);
				const glm::vec2 ndc = glm::vec2(clip) / clip.w;
				const glm::uvec2 center(static_cast<uint32_t>((ndc.x * 0.5f + 0.5f) * c_GridImageSize), static_cast<uint32_t>((0.5f - ndc.y * 0.5f) * c_GridImageSize));
				// The box covers 2 m of the 12 m high view: about 40 pixels; the 24 around its center.
				const glm::uvec2 from = center - glm::uvec2(12);
				const glm::uvec2 to = center + glm::uvec2(12);
				for (uint32_t y = from.y; y < to.y; y++)
				{
					for (uint32_t x = from.x; x < to.x; x++)
					{
						CAPTURE(x);
						CAPTURE(y);
						REQUIRE(GetPixelRGBA8(plain, x, y) == glm::u8vec4(255, 255, 255, 255));
						REQUIRE(GetPixelRGBA8(grid, x, y) == glm::u8vec4(255, 255, 255, 255));
					}
				}
			}
			// Around them, the grid shows.
			CHECK(GetGridTileShare(grid, plain) > 0.5f);
		};
		// Between the two boxes: one behind the plane, one in front of it.
		check(glm::vec3(0.0f, 1.0f, 0.0f), { behind, inFront });
		// Far behind the plane: the eye too (the plane lies behind it), and the grid still shows around the box.
		check(farBehind, { farBehind });
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A Scene view hidden behind the Game tab lets its targets and GI go once it was hidden for a while")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f });
		// Editor frames inside device frames, as the application runs them, so released resources retire.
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
		const auto framesUntil = [&](const std::function<bool()>& condition)
		{
			// Global illumination comes once its pipelines are compiled, which takes a driver that has none of them stored a while.
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			while (std::chrono::steady_clock::now() < deadline)
			{
				if (condition())
					return true;
				frames(1);
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			return condition();
		};
		frames(1);
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("HiddenViews") / "Hidden") }, { "name", "Hidden" },
			{ "template", "basic3d" } });
		frames(2);
		// The view's clock is the test's.
		SceneView::Clock::time_point now = SceneView::Clock::now();
		EditorViewport& viewport = editor.Context().GetViewport();
		viewport.SetClock([&now]() { return now; });
		// At High, a scene asking for GI holds its radiance cascades besides the targets, cascades and probes.
		editor.Run("viewport.setSettings", { { "quality", "high" } });
		const UUID postProcess = editor.Context().GetEditScene()->FindEntityByName("Post Process").GetUUID();
		editor.Run("component.set", { { "entity", UUIDToJson(postProcess) }, { "component", "PostProcess" }, { "values", { { "GlobalIllumination", true } } } });
		ViewportRenderer* renderer = viewport.GetView(1).GetRenderer();
		REQUIRE(renderer);
		REQUIRE(framesUntil([&]() { return renderer->GetSceneRenderer().GetGlobalIlluminationMemoryBytes() > 0; }));
		const uint64_t giBytes = renderer->GetSceneRenderer().GetGlobalIlluminationMemoryBytes();
		const glm::uvec2 size = renderer->GetSize();
		REQUIRE(size.x > 0);

		// Behind the Game tab the view keeps what it holds for a while (a quick switch back keeps its history and GI).
		editor.Layer->GetPanels().Focus(EditorPanels::c_Game);
		frames(3);
		CHECK(viewport.GetView(1).GetSize() == glm::uvec2(0)); // The Scene view is hidden
		now += std::chrono::milliseconds(4900);
		frames(3);
		CHECK(renderer->GetSize() == size);
		CHECK(renderer->GetSceneRenderer().GetGlobalIlluminationMemoryBytes() == giBytes);

		// Past the delay it lets them go: the bytes the process holds on the device drop by what the view held (the Game view
		// rendered meanwhile, so what it holds is already counted).
		frames(10);
		const uint64_t before = gpu.GetDevice().GetMemoryBudget().Usage;
		now += std::chrono::milliseconds(200);
		frames(1);
		CHECK(renderer->GetSize() == glm::uvec2(0));
		CHECK(renderer->GetSceneRenderer().GetGlobalIlluminationMemoryBytes() == 0);
		// Released resources go once the frames that used them are retired.
		uint64_t after = before;
		framesUntil([&]()
		{
			after = gpu.GetDevice().GetMemoryBudget().Usage;
			return before > after && before - after >= giBytes;
		});
		const uint64_t estimate = GetQualityMemoryBytes(RendererQuality::GetPreset(RendererQualityPreset::High), size);
		MESSAGE("The hidden Scene view released ", (before - std::min(before, after)) >> 20, " MiB (GI ", giBytes >> 20, " MiB; the quality chip's estimate ",
			estimate >> 20, " MiB) at ", size.x, "x", size.y);
		if (before > 0)
			CHECK(before - std::min(before, after) >= giBytes);

		// Shown again, it renders at its size again.
		editor.Layer->GetPanels().Focus(EditorPanels::c_Viewport);
		REQUIRE(framesUntil([&]() { return renderer->GetSize() == size; }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Global illumination switched on in a Scene view holds up no frame, and the view says that it is getting ready")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		ViewsEditor views(gpu, "LightGetsReady");
		EditorViewport& viewport = views.Editor.Context().GetViewport();
		SceneView::Clock::time_point now = SceneView::Clock::now();
		viewport.SetClock([&now]() { return now; });
		views.Editor.Run("viewport.setSettings", { { "quality", "high" } });
		ViewportRenderer* renderer = viewport.GetView(1).GetRenderer();
		REQUIRE(renderer);
		const auto statsOf = [renderer]() -> const SceneRendererStats& { return renderer->GetSceneRenderer().GetStats(); };
		const auto perf = [&views]() { return views.Editor.Run("editor.perf")["renderStats"]["globalIllumination"]; };
		// As a program that just started: nothing an earlier case compiled is there but what the view draws with now.
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		REQUIRE(views.FramesUntil([&]() { return statsOf().ShadowMapSize > 0; }));
		views.Frames(10);
		REQUIRE_FALSE(statsOf().GlobalIllumination);
		CHECK(perf().is_null());
		const size_t waits = pipelines.GetWaits().size();
		const UUID postProcess = views.Editor.Context().GetEditScene()->FindEntityByName("Post Process").GetUUID();
		const auto setLight = [&](bool enabled)
		{
			views.Editor.Run("component.set", { { "entity", UUIDToJson(postProcess) }, { "component", "PostProcess" }, { "values", { { "GlobalIllumination", enabled } } } });
		};
		{
			CompilerGate compiling(3);
			setLight(true);
			views.Frames(3);
			CHECK_FALSE(statsOf().GlobalIllumination);
			REQUIRE(statsOf().GlobalIlluminationWaitsForPipelines);
			const nlohmann::json waiting = perf();
			REQUIRE(waiting.is_object());
			CHECK(waiting["ran"] == false);
			CHECK(waiting["pending"] == true);
			CHECK(waiting["settled"] == false);
			// A moment says nothing; longer than that the view does.
			now += std::chrono::milliseconds(400);
			views.Frames(2);
			CHECK_FALSE(UI::ItemProbe::Find("Viewport.LightNotice"));
			now += std::chrono::milliseconds(200);
			views.Frames(2);
			REQUIRE(UI::ItemProbe::Find("Viewport.LightNotice"));
			CHECK(UI::ItemProbe::Find("Viewport.LightNotice")->Text == "Global illumination is getting ready: it shows in a moment");
			// Switched off again, there is nothing to wait for.
			setLight(false);
			views.Frames(2);
			CHECK_FALSE(UI::ItemProbe::Find("Viewport.LightNotice"));
			CHECK(perf().is_null());
			setLight(true);
			views.Frames(2);
		}
		REQUIRE(views.FramesUntil([&]() { return statsOf().GlobalIllumination; }, std::chrono::minutes(2)));
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.LightNotice"));
		CHECK(perf()["ran"] == true);
		CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Every view of the quad keeps rendering while the game plays; views the layout hides, or a panel behind the Game tab, let go after the delay")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewsEditor views(gpu, "PlayViews");
		EditorViewport& viewport = views.Editor.Context().GetViewport();
		SceneView::Clock::time_point now = SceneView::Clock::now();
		viewport.SetClock([&now]() { return now; });
		const auto sizeOf = [&viewport](uint32_t slot)
		{
			const ViewportRenderer* renderer = viewport.GetView(slot).FindRenderer();
			return renderer ? renderer->GetSize() : glm::uvec2(0);
		};
		const auto allShown = [&]()
		{
			for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
			{
				if (sizeOf(slot) == glm::uvec2(0))
					return false;
			}
			return true;
		};
		views.Editor.Run("viewport.setLayout", { { "layout", "quad" } });
		REQUIRE(views.FramesUntil(allShown));

		// A maximized view hides the others for as long as it lasts: they keep their targets, history and GI for its return.
		views.Editor.Run("viewport.setLayout", { { "maximized", 1 } });
		views.Frames(2);
		// Time passes frame by frame, as it does (the clock's step between two frames is what the views see).
		for (int second = 0; second < 30; second++)
		{
			now += std::chrono::seconds(1);
			views.Frames(1);
		}
		for (uint32_t slot = 2; slot <= EditorViewport::c_MaxViews; slot++)
		{
			CAPTURE(slot);
			CHECK(sizeOf(slot) != glm::uvec2(0));
		}
		views.Editor.Run("viewport.setLayout", { { "maximized", 0 } });
		views.Frames(2);

		// Quad to Single: views 2 to 4 keep theirs for the delay, then all of them let go; view 1 keeps its own.
		views.Editor.Run("viewport.setLayout", { { "layout", "single" } });
		views.Frames(2);
		now += std::chrono::milliseconds(4900);
		views.Frames(2);
		for (uint32_t slot = 2; slot <= EditorViewport::c_MaxViews; slot++)
		{
			CAPTURE(slot);
			CHECK(sizeOf(slot) != glm::uvec2(0));
		}
		now += std::chrono::milliseconds(200);
		views.Frames(2);
		for (uint32_t slot = 2; slot <= EditorViewport::c_MaxViews; slot++)
		{
			CAPTURE(slot);
			CHECK(sizeOf(slot) == glm::uvec2(0));
		}
		CHECK(sizeOf(1) != glm::uvec2(0));

		// While the game plays, every view of the quad renders every frame (as Unity's Scene view and Blender's playback do).
		views.Editor.Run("viewport.setLayout", { { "layout", "quad" } });
		REQUIRE(views.FramesUntil(allShown));
		views.Editor.Run("play.start", { { "build", false } });
		REQUIRE(views.FramesUntil([&]() { return views.Editor.Context().IsPlaying(); }));
		std::array<uint64_t, EditorViewport::c_MaxViews> counts = {};
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
			counts[slot - 1] = viewport.GetView(slot).FindRenderer()->GetSceneRenderer().GetRenderCount();
		views.Frames(10);
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
		{
			CAPTURE(slot);
			CHECK(viewport.GetView(slot).FindRenderer()->GetSceneRenderer().GetRenderCount() >= counts[slot - 1] + 10);
		}

		// Behind the Game tab the Scene view shows nothing: after the delay all four views let go, while the Game view renders.
		views.Editor.Layer->GetPanels().Focus(EditorPanels::c_Game);
		views.Frames(3);
		REQUIRE(viewport.HasGameRenderer());
		const uint64_t gameCount = viewport.GetGameRenderer()->GetSceneRenderer().GetRenderCount();
		now += std::chrono::milliseconds(5100);
		views.Frames(3);
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
		{
			CAPTURE(slot);
			CHECK(sizeOf(slot) == glm::uvec2(0));
		}
		CHECK(viewport.GetGameRenderer()->GetSceneRenderer().GetRenderCount() > gameCount);
		views.Editor.Run("play.stop", nlohmann::json::object());
		views.Frames(2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A quad renders four images, and view 1's is the image view 1 renders alone, to the bit")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewsEditor views(gpu, "QuadImages");
		EditorContext& context = views.Editor.Context();
		EditorViewport& viewport = context.GetViewport();
		// Nothing that depends on the frames rendered before: no temporal anti-aliasing or exposure adaptation.
		const UUID postProcess = context.GetEditScene()->FindEntityByName("Post Process").GetUUID();
		views.Editor.Run("component.set", { { "entity", UUIDToJson(postProcess) }, { "component", "PostProcess" },
			{ "values", { { "AntiAliasing", false }, { "AutoExposure", false } } } });
		views.Editor.Run("viewport.setLayout", { { "layout", "quad" } });
		views.Frames(30);
		for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
		{
			CAPTURE(slot);
			ViewportRenderer* renderer = viewport.GetView(slot).GetRenderer();
			REQUIRE(renderer);
			REQUIRE(renderer->GetOutputTexture());
			const ViewportImageArea& image = views.Panel->GetImageArea(slot);
			CHECK(renderer->GetSize() == glm::uvec2(image.Size));
			// The scene, not a plain color: the template's ground and sky differ.
			ReadbackImage output;
			REQUIRE(Renderer::ReadTexture(renderer->GetOutputTexture(), output));
			REQUIRE(output.Width > 0);
			const glm::u8vec4 corner = GetPixelRGBA8(output, 0, 0);
			bool varied = false;
			for (uint32_t y = 0; y < output.Height && !varied; y += 4)
			{
				for (uint32_t x = 0; x < output.Width && !varied; x += 4)
					varied = GetPixelRGBA8(output, x, y) != corner;
			}
			CHECK(varied);
		}
		ViewportRenderer& first = *viewport.GetView(1).GetRenderer();
		const glm::uvec2 size = first.GetSize();
		REQUIRE(size.x > 0);
		ReadbackImage quad;
		REQUIRE(Renderer::ReadTexture(first.GetOutputTexture(), quad));

		// View 1 alone, at that size, through a renderer of its own: no frame of the other views in between.
		ViewportRenderer alone("Alone");
		const SceneView& view = viewport.GetView(1);
		for (int frame = 0; frame < 3; frame++)
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			const std::optional<ViewportView> resolved = ResolveSceneView(context, static_cast<float>(size.x) / static_cast<float>(size.y), 1);
			REQUIRE(resolved);
			REQUIRE(alone.Render(context, size, *resolved, view.GetSettings(), resolved->EditorOverlays,
				GetSceneViewQuality(*resolved, view.GetSettings().Quality, context.GetGameQuality())));
			gpu.GetDevice().EndFrame();
		}
		ReadbackImage single;
		REQUIRE(Renderer::ReadTexture(alone.GetOutputTexture(), single));
		REQUIRE(single.Width == quad.Width);
		REQUIRE(single.Height == quad.Height);
		size_t differing = 0;
		for (size_t index = 0; index < quad.Pixels.size(); index++)
			differing += quad.Pixels[index] != single.Pixels[index] ? 1 : 0;
		CHECK(differing == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Of the quad's views only the active one draws a mirror's reflection")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			MESSAGE("skipped: no clip distances");
			return;
		}
		ViewsEditor views(gpu, "ViewsMirror");
		EditorViewport& viewport = views.Editor.Context().GetViewport();
		views.Editor.Run("viewport.setLayout", { { "layout", "quad" }, { "activeView", 1 } });
		// Over the floor, wide enough that the Top view (2) and the perspective one (1) both see its face.
		Entity mirror = views.Editor.Context().GetEditScene()->CreateEntity("Mirror");
		mirror.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.01f, 0.0f);
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(20.0f);
		const auto draws = [&](uint32_t slot)
		{
			ViewportRenderer* renderer = viewport.GetView(slot).GetRenderer();
			return renderer && renderer->GetSceneRenderer().GetStats().PlanarReflections > 0;
		};
		for (const uint32_t active : { 1u, 2u, 1u })
		{
			CAPTURE(active);
			views.Editor.Run("viewport.setLayout", { { "activeView", active } });
			CHECK(views.FramesUntil([&]() { return draws(active) && !draws(3 - active) && !draws(3) && !draws(4); }));
		}

		// What the active view says of its mirrors (editor.perf and the Inspector): this one drawn, with what it costs, and one that
		// looks the other way.
		Entity turned = views.Editor.Context().GetEditScene()->CreateEntity("Turned");
		turned.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(180.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		turned.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(20.0f);
		const auto find = [&](Entity plane) -> nlohmann::json
		{
			const nlohmann::json planes = views.Editor.Run("editor.perf")["renderStats"]["planes"];
			for (const nlohmann::json& entry : planes)
			{
				if (entry["entity"] == UUIDToJson(plane.GetUUID()))
					return entry;
			}
			return nlohmann::json::object();
		};
		REQUIRE(views.FramesUntil([&]() { return find(mirror).value("state", "") == "Drawn" && find(mirror)["gpuMs"].is_number() && find(turned).value("state", "") == "BehindMirror"; }));
		CHECK(find(mirror)["size"][0].get<uint32_t>() > 0);
		CHECK(find(mirror)["gpuMs"].get<float>() > 0.0f);
		CHECK(find(turned)["gpuMs"].is_null());
		const ViewportRenderer* renderer = PlanarReflectionStatus::FindShownRenderer(views.Editor.Context());
		REQUIRE(renderer);
		REQUIRE(renderer->GetFrameMilliseconds());
		const std::optional<PlanarReflectionReport> report = renderer->FindPlanarReflection(mirror);
		REQUIRE(report);
		REQUIRE(report->Milliseconds);
		// The frame's time counts the mirrored view, and the plane's that view and its part of the passes on the surfaces: here all.
		ViewportRenderer& active = *viewport.GetView(1).GetRenderer();
		const SceneRenderer* mirrored = active.GetSceneRenderer().FindPlanarRenderer(mirror.GetHandle());
		REQUIRE(mirrored);
		REQUIRE(mirrored->GetGPUStats().HasTimes);
		CHECK(mirrored->GetGPUStats().BusyMs > 0.0f);
		CHECK(*renderer->GetFrameMilliseconds() == doctest::Approx(active.GetGPUStats().BusyMs + mirrored->GetGPUStats().BusyMs));
		float surfaces = 0.0f;
		for (const GPUStageTime& stage : active.GetGPUStats().StageMs)
			surfaces += stage.Stage == RendererGPUStages::Get().PlanarReflections ? stage.Milliseconds : 0.0f;
		CHECK(*report->Milliseconds == doctest::Approx(mirrored->GetGPUStats().BusyMs + surfaces));
		CHECK_FALSE(renderer->FindPlanarReflection(views.Editor.Context().GetEditScene()->FindEntityByName("Ground")));
		views.Editor.Context().Select(turned.GetUUID());
		CHECK(views.FramesUntil([&]()
		{
			const std::optional<UI::ItemProbe::Item> state = UI::ItemProbe::Find("Inspector.PlanarReflection.State");
			return state && state->Text.find("the camera is behind it") != std::string::npos;
		}));
		views.Editor.Context().Select(mirror.GetUUID());
		CHECK(views.FramesUntil([&]()
		{
			const std::optional<UI::ItemProbe::Item> state = UI::ItemProbe::Find("Inspector.PlanarReflection.State");
			return state && state->Text.find("Drawn at ") == 0 && state->Text.find(" ms of the frame's ") != std::string::npos;
		}));

		// The outlines of planes the view does not draw are faint, in the order the gizmos look them up by; one that is only out of view
		// keeps its own. The lower handles are the later ones of the list the renderer walks.
		std::vector<Entity> undrawn { turned };
		for (int index = 0; index < 3; index++)
		{
			Entity another = views.Editor.Context().GetEditScene()->CreateEntity("Turned too");
			another.GetComponent<TransformComponent>() = turned.GetComponent<TransformComponent>();
			undrawn.push_back(another);
		}
		for (size_t index = undrawn.size() - 1; index > 0; index--)
			undrawn[index].AddComponent<PlanarReflectionComponent>().Size = glm::vec2(2.0f);
		Entity away = views.Editor.Context().GetEditScene()->CreateEntity("Away");
		const EditorCamera& camera = viewport.GetView(1).GetCamera();
		away.GetComponent<TransformComponent>().Translation = camera.GetPosition() - 10.0f * glm::normalize(camera.GetTarget() - camera.GetPosition()) - glm::vec3(0.0f, 20.0f, 0.0f);
		away.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(2.0f);
		CHECK(views.FramesUntil([&]() { return std::ranges::equal(active.GetFaintPlanes(), undrawn); }));

		// Mirrors off in the project's quality: said, with the way there.
		views.Editor.Run("project.setSettings", { { "section", RendererQuality::c_SectionId }, { "value", { { "Preset", "Custom" }, { "PlanarReflections", "Off" } } } });
		CHECK(views.FramesUntil([&]()
		{
			const std::optional<UI::ItemProbe::Item> state = UI::ItemProbe::Find("Inspector.PlanarReflection.State");
			return state && state->Text == "Not drawn: planar reflections are off in this graphics quality" && UI::ItemProbe::Find("Inspector.PlanarReflection.Quality");
		}));
		REQUIRE(views.Editor.Click("Inspector.PlanarReflection.Quality"));
		CHECK(views.FramesUntil([]() { return UI::ItemProbe::Find("ProjectSettings.Renderer.Quality.Row.PlanarReflections").has_value(); }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A click in the quad's Top view picks what it shows there, and a click where it shows nothing clears")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewsEditor views(gpu, "TopPick");
		EditorViewport& viewport = views.Editor.Context().GetViewport();
		views.Editor.Run("viewport.setLayout", { { "layout", "quad" } });
		// The template's ground reaches the horizon, and a click on it would pick it: without it, the click beside the cube
		// meets nothing.
		const Entity ground = views.Editor.Context().GetEditScene()->FindEntityByName("Ground");
		REQUIRE(ground);
		views.Editor.Run("entity.delete", { { "entities", { UUIDToJson(ground.GetUUID()) } } });
		const glm::vec3 position(40.0f, 0.5f, -30.0f);
		const nlohmann::json cube = views.Editor.Run("entity.create", { { "name", "Cube" }, { "components", {
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
			{ "Transform", { { "Translation", { position.x, position.y, position.z } } } } } } })["id"];
		views.Editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		EditorCamera& top = viewport.GetView(2).GetCamera();
		REQUIRE(top.GetAxis() == SceneViewAxis::Top);
		top.SetTarget(position + glm::vec3(1.5f, 0.0f, 1.0f));
		top.SetDistance(12.0f);
		// View 1 looks elsewhere: the pick is view 2's.
		viewport.GetView(1).GetCamera().SetTarget(glm::vec3(0.0f, 0.0f, 200.0f));
		views.Frames(10);

		views.Click(views.ToScreen(2, position));
		CHECK(views.FramesUntil([&]() { return views.GetSelected() == cube && !viewport.IsPickPending(); }));
		CHECK(viewport.GetActiveViewSlot() == 2);
		views.Click(views.ToScreen(2, position + glm::vec3(-4.0f, 0.0f, 0.0f)));
		CHECK(views.FramesUntil([&]() { return views.GetSelected().is_null() && !viewport.IsPickPending(); }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A click on a view's label neither picks nor clears, a splitter drag picks nothing, and a click on empty image clears")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewsEditor views(gpu, "LabelClicks");
		EditorContext& context = views.Editor.Context();
		EditorViewport& viewport = context.GetViewport();
		views.Editor.Run("viewport.setLayout", { { "layout", "sideBySide" } });
		const nlohmann::json cube = views.Editor.Run("entity.create", { { "name", "Cube" }, { "components", {
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } })["id"];
		views.Editor.Run("selection.set", { { "entities", { cube } } });
		// View 1 looks up into the sky: nothing of the scene under its label, nor below it.
		views.Editor.Run("camera.set", { { "view", 1 }, { "position", { 0.0, 1.0, 10.0 } }, { "target", { 0.0, 40.0, 0.0 } } });
		views.Frames(6);
		const auto settled = [&]()
		{
			// A pick reads the entity-ID buffer back frames later: give one the time to land.
			views.FramesUntil([&]() { return !viewport.IsPickPending(); });
			views.Frames(6);
		};

		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Label.1");
		REQUIRE(label);
		const ImVec2 at = label->GetCenter();
		views.Click(glm::vec2(at.x, at.y));
		settled();
		CHECK(views.GetSelected() == cube);
		CHECK_FALSE(viewport.IsPickPending());
		// The label opened its menu: Escape closes it.
		views.Editor.Harness.SetKey(ImGuiKey_Escape, true);
		views.Frames(1);
		views.Editor.Harness.SetKey(ImGuiKey_Escape, false);
		views.Frames(2);

		// A splitter drag stores the split through viewport.setLayout, as the person's change, and picks nothing.
		const std::optional<UI::ItemProbe::Item> column = UI::ItemProbe::Find("Viewport.Splitter.Column");
		REQUIRE(column);
		const ImVec2 grab = column->GetCenter();
		const float split = viewport.GetSplit().x;
		views.Editor.Harness.MoveMouse(grab);
		views.Frames(1);
		views.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		views.Frames(1);
		for (int step = 1; step <= 4; step++)
		{
			views.Editor.Harness.MoveMouse(ImVec2(grab.x - 20.0f * static_cast<float>(step), grab.y));
			views.Frames(1);
		}
		views.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		views.Frames(2);
		settled();
		CHECK(viewport.GetSplit().x < split);
		CHECK(views.GetSelected() == cube);
		const auto& entries = context.GetJournal().GetEntries();
		REQUIRE_FALSE(entries.empty());
		CHECK(entries.back().Command == "viewport.setLayout");
		CHECK(entries.back().Source == CommandSource::UI);

		// A click on the sky a little below the label clears the selection: the label's click above was the label's.
		const std::optional<UI::ItemProbe::Item> moved = UI::ItemProbe::Find("Viewport.Label.1");
		REQUIRE(moved);
		const ImVec2 below(moved->GetCenter().x, moved->Max.y + ImGui::GetFontSize() * 2.5f);
		views.Click(glm::vec2(below.x, below.y));
		CHECK(views.FramesUntil([&]() { return views.GetSelected().is_null() && !viewport.IsPickPending(); }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A gizmo drag in view 2 is one undo step, and view 1's gizmo of the same entity stays inert meanwhile")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewsEditor views(gpu, "GizmoViews");
		EditorContext& context = views.Editor.Context();
		EditorViewport& viewport = context.GetViewport();
		views.Editor.Run("viewport.setLayout", { { "layout", "sideBySide" } });
		const glm::vec3 position(0.0f, 2.0f, 0.0f);
		const nlohmann::json target = views.Editor.Run("entity.create", { { "name", "Target" },
			{ "components", { { "Transform", { { "Translation", { position.x, position.y, position.z } } } } } } })["id"];
		views.Editor.Run("selection.set", { { "entities", { target } } });
		viewport.GetToolSettings().Gizmo = GizmoOperation::Translate;
		// Both views centered on the entity, view 2 looking down.
		REQUIRE(viewport.GetView(2).GetCamera().GetAxis() == SceneViewAxis::Top);
		for (uint32_t slot : { 1u, 2u })
		{
			viewport.GetView(slot).GetCamera().SetTarget(position);
			viewport.GetView(slot).GetCamera().SetDistance(10.0f);
		}
		views.Frames(6);
		const size_t steps = context.GetUndoStack().GetCount();

		// The X arrow of view 2, grabbed 60 % along, dragged along it.
		const glm::vec2 center = views.ToScreen(2, position);
		const glm::vec2 along = glm::normalize(views.ToScreen(2, position + glm::vec3(1.0f, 0.0f, 0.0f)) - center);
		const glm::vec2 grab = center + along * (0.6f * ViewportGizmoTool::c_GizmoPixels);
		views.Editor.Harness.MoveMouse(ImVec2(grab.x, grab.y));
		views.Frames(3);
		views.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		views.Frames(1);
		for (int step = 1; step <= 6; step++)
		{
			const glm::vec2 at = grab + along * (15.0f * static_cast<float>(step));
			views.Editor.Harness.MoveMouse(ImVec2(at.x, at.y));
			views.Frames(1);
			REQUIRE_FALSE(views.Panel->GetTools(1).empty());
			for (const Scope<ViewportTool>& tool : views.Panel->GetTools(1))
				CHECK_FALSE(tool->IsActive());
		}
		views.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		views.Frames(3);

		const Entity entity = context.GetEditScene()->FindEntityByName("Target");
		REQUIRE(entity);
		const glm::vec3 moved = entity.GetComponent<TransformComponent>().Translation;
		INFO("moved to (", moved.x, ", ", moved.y, ", ", moved.z, ")");
		CHECK(moved.x > position.x + 1.0f);
		CHECK(moved.y == doctest::Approx(position.y));
		CHECK(moved.z == doctest::Approx(position.z));
		CHECK(context.GetUndoStack().GetCount() == steps + 1);
		CHECK(views.GetSelected() == target);
		views.Editor.Run("edit.undo", nlohmann::json::object());
		CHECK(context.GetEditScene()->FindEntityByName("Target").GetComponent<TransformComponent>().Translation == position);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("viewport.capture renders from the view it names and reads back the view it names live")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ViewsEditor views(gpu, "ViewCaptures");
		views.Editor.Run("viewport.setLayout", { { "layout", "quad" } });
		views.Frames(4);

		EditorCommandResult result = views.RunFrames("viewport.capture", { { "view", 2 }, { "width", 96 }, { "waitForAssets", false } });
		INFO(result.Error);
		REQUIRE(result.Success);
		CHECK(result.Value["sceneView"] == 2);
		CHECK(result.Value["camera"] == "editor");
		CHECK(result.Value["view"]["fov"].is_null()); // Orthographic: view 2 is the quad's Top view
		CHECK(result.Value["view"]["forward"][1].get<float>() == doctest::Approx(-1.0f));
		// A camera of the capture's own (position and target) looks from a point at a point in perspective, though the view it
		// starts from is the orthographic Top view; the view itself stays as it was.
		result = views.RunFrames("viewport.capture", { { "view", 2 }, { "width", 96 }, { "waitForAssets", false },
			{ "position", { 6.0, 4.0, 6.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		INFO(result.Error);
		REQUIRE(result.Success);
		REQUIRE(result.Value["view"]["fov"].is_number());
		CHECK(result.Value["view"]["fov"].get<float>() == doctest::Approx(views.Editor.Context().GetViewport().GetView(2).GetCamera().GetFOV()));
		CHECK(result.Value["view"]["position"][0].get<float>() == doctest::Approx(6.0f));
		CHECK(views.Editor.Context().GetViewport().GetView(2).GetCamera().IsOrthographic());
		CHECK(views.Editor.Context().GetViewport().GetView(2).GetCamera().IsRotationLocked());
		// Without width and height, the view's own size.
		result = views.RunFrames("viewport.capture", { { "view", 3 }, { "waitForAssets", false } });
		REQUIRE(result.Success);
		CHECK(result.Value["sceneView"] == 3);
		const glm::uvec2 size = views.Editor.Context().GetViewport().GetView(3).GetSize();
		CHECK(result.Value["width"] == size.x);
		CHECK(result.Value["height"] == size.y);
		result = views.RunFrames("viewport.capture", { { "camera", "scene" }, { "view", 2 } });
		CHECK_FALSE(result.Success);

		result = views.RunFrames("viewport.capture", { { "live", true }, { "camera", "editor" }, { "view", 4 } });
		INFO(result.Error);
		REQUIRE(result.Success);
		CHECK(result.Value["sceneView"] == 4);
		REQUIRE(result.Value["images"].size() == 1);
		const glm::uvec2 fourth = views.Editor.Context().GetViewport().GetView(4).GetSize();
		CHECK(result.Value["images"][0]["width"] == fourth.x);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Four views' renderers stream a texture to the finest level any of them needs: up close in view 4, far away in view 1")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(WriteGradientStreamingPack(), &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		TextureStreamer* streamer = TextureStreamer::Find(*manager);
		REQUIRE(streamer);

		// The quad view's four renderers, as many as the Scene view's views have: view 1 sees the 2048x2048 gradient far away
		// (about 40 of its 256 pixels: level 5), views 2 and 3 look away from it, view 4 fills its image with it (level 0).
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::QuadMesh, c_GradientMaterialHandle, glm::vec3(0.0f), "Textured");
		std::array<Scope<SceneRenderer>, EditorViewport::c_MaxViews> renderers;
		for (Scope<SceneRenderer>& renderer : renderers)
		{
			renderer = CreateScope<SceneRenderer>();
			renderer->SetViewportSize(256, 256);
		}
		const SceneCamera farCamera = LookAt(glm::vec3(0.0f, 0.0f, 5.6f), glm::vec3(0.0f));
		const SceneCamera awayCamera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, 10.0f));
		const SceneCamera closeCamera = LookAt(glm::vec3(0.0f, 0.0f, 0.15f), glm::vec3(0.0f));
		std::array<SceneCamera, EditorViewport::c_MaxViews> cameras = { farCamera, awayCamera, awayCamera, closeCamera };
		const auto frame = [&](bool reversed)
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			manager->Update();
			for (size_t index = 0; index < renderers.size(); index++)
			{
				const size_t view = reversed ? renderers.size() - 1 - index : index;
				REQUIRE(renderers[view]->Render(scene, cameras[view], nullptr, SceneRenderOptions()));
			}
			gpu.GetDevice().EndFrame();
		};
		const auto residentLevel = [&]() -> uint32_t
		{
			const Ref<Texture> texture = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(c_GradientTextureHandle));
			return texture ? texture->GetResidentLevel() : c_GradientTextureMips;
		};
		const auto settled = [&]()
		{
			const AssetManagerStats stats = manager->GetStats();
			return stats.Detail.Reads == 0 && stats.Detail.Changes == 0;
		};
		const auto framesUntil = [&](bool reversed, const std::function<bool()>& condition)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (std::chrono::steady_clock::now() < deadline)
			{
				frame(reversed);
				if (condition())
					return true;
			}
			return false;
		};

		// The finest level any view asks for, whichever view reports first. Levels nobody asked for drop after a quarter of
		// a second, so a second of frames in either order would lose level 0 if view 4's need were lost among the others'.
		streamer->SetIdleDropSeconds(0.25);
		CHECK(framesUntil(false, [&]() { return residentLevel() == 0 && settled(); }));
		const auto keepsFinest = [&](bool reversed)
		{
			const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
			while (std::chrono::steady_clock::now() < end)
			{
				frame(reversed);
				if (residentLevel() != 0)
					return false;
			}
			return true;
		};
		CHECK(keepsFinest(true));
		CHECK(keepsFinest(false));

		// View 4 looks away too: once its need is old, the texture drops to what view 1 needs.
		cameras[3] = awayCamera;
		CHECK(framesUntil(false, [&]() { return residentLevel() == 5 && settled(); }));
		for (Scope<SceneRenderer>& renderer : renderers)
			renderer.reset();
		gpu.GetDevice().WaitForIdle();
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A debug view's legend stands above the effects' bar in the same corner")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		{
			ViewsEditor rig(gpu, "GPUViewsLegendBar");
			const EditorCommandResult set = rig.RunFrames("viewport.setSettings", { { "debugView", "albedo" } });
			REQUIRE_MESSAGE(set.Success, set.Error);
			const auto find = [](const char* id) { return UI::ItemProbe::Find(id); };
			REQUIRE(rig.FramesUntil([&]() { return find("Viewport.Legend.Note").has_value(); }));
			const float corner = find("Viewport.Legend.Note")->Max.y;

			const EditorCommandResult added = rig.RunFrames("vfx.addPreset", { { "preset", "Sparks" } });
			REQUIRE_MESSAGE(added.Success, added.Error);
			REQUIRE(rig.FramesUntil([&]() { return find("Viewport.VFX.Pause").has_value(); }));
			rig.Frames(1);
			REQUIRE(find("Viewport.VFX.Pause"));
			REQUIRE(find("Viewport.Legend.Note"));
			CHECK(find("Viewport.Legend.Note")->Max.y < find("Viewport.VFX.Pause")->Min.y);
			CHECK(find("Viewport.Legend.Note")->Max.y < corner);

			// Without the bar the legend is back in the corner.
			REQUIRE(rig.RunFrames("edit.undo", nlohmann::json::object()).Success);
			REQUIRE(rig.FramesUntil([&]() { return !find("Viewport.VFX.Pause").has_value() && !find("Viewport.VFX.Play").has_value(); }));
			rig.Frames(1);
			REQUIRE(find("Viewport.Legend.Note"));
			CHECK(find("Viewport.Legend.Note")->Max.y == doctest::Approx(corner));
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The path-traced view names what it lacks, takes more samples at rest, and F9 shows the normal picture and keeps them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		ScopedAudioEngine audio;
		REQUIRE(audio.Initialized);
		{
			ViewsEditor rig(gpu, "GPUViewsPathTraced");
			REQUIRE(rig.RunFrames("entity.create", { { "name", "Stain" }, { "components", { { "Decal", { { "Material", UUIDToJson(BuiltinAssets::DefaultMaterial) } } } } } }).Success);
			REQUIRE(rig.RunFrames("viewport.setSettings", { { "debugView", "pathTraced" } }).Success);
			const auto getStats = [&]()
			{
				ViewportRenderer* renderer = rig.Editor.Context().GetViewport().GetActiveView().GetRenderer();
				REQUIRE(renderer);
				return renderer->GetSceneRenderer().GetStats().PathTracing;
			};
			const auto getNote = []()
			{
				const std::optional<UI::ItemProbe::Item> note = UI::ItemProbe::Find("Viewport.Legend.Note");
				return note ? note->Text : std::string();
			};
			REQUIRE(rig.FramesUntil([&]() { return getStats().Shown && getNote().starts_with("Path traced: "); }));
			CHECK(getNote().find(" of 16,384 samples (F9: normal picture)") != std::string::npos);
			CHECK(getNote().find("\nNot shown: 1 decal") != std::string::npos);
			// Nobody works in it: the picture gets the time.
			if (gpu.GetDevice().GetInfo().SupportsTimestamps)
				CHECK(rig.FramesUntil([&]() { return getStats().SamplesAdded > 1; }));
			// Nothing starts it again by itself.
			const uint64_t restarts = getStats().Restarts;
			REQUIRE(rig.FramesUntil([&]() { return getStats().Samples > 100; }));
			CHECK(getStats().Restarts == restarts);

			const std::optional<UI::ItemProbe::Item> image = UI::ItemProbe::Find("Viewport.Image");
			REQUIRE(image);
			rig.Editor.Harness.MoveMouse(ImVec2((image->Min.x + image->Max.x) * 0.5f, (image->Min.y + image->Max.y) * 0.5f));
			rig.Frames(2);
			CHECK(getStats().SamplesAdded <= 1);
			const auto tap = [&]()
			{
				rig.Editor.Harness.SetKey(ImGuiKey_F9, true);
				rig.Frames(1);
				rig.Editor.Harness.SetKey(ImGuiKey_F9, false);
				rig.Frames(2);
			};
			tap();
			const uint32_t kept = getStats().Samples;
			CHECK_FALSE(getStats().Shown);
			CHECK(kept > 100);
			CHECK(getNote().starts_with("The normal picture: F9 flips back to "));
			CHECK(getNote().find("\nThe path-traced one lacks: 1 decal") != std::string::npos);
			rig.Frames(5);
			CHECK(getStats().Samples == kept);
			tap();
			CHECK(getStats().Shown);
			CHECK(getStats().Samples > kept);
			CHECK(getStats().Restarts == restarts);

			// The game's own view never shows it.
			REQUIRE(rig.Editor.Click("Toolbar.Play"));
			const auto findGame = [&]() { return rig.Editor.Context().GetViewport().GetGameRenderer(); };
			rig.Editor.Layer->GetPanels().Focus(EditorPanels::c_Game);
			REQUIRE(rig.FramesUntil([&]() { return findGame() && findGame()->GetSceneRenderer().GetRenderCount() > 2; }));
			rig.Frames(3);
			CHECK_FALSE(findGame()->GetSceneRenderer().GetStats().PathTracing.Shown);
			CHECK(findGame()->GetSceneRenderer().GetStats().PathTracing.Bytes == 0);
			REQUIRE(rig.Editor.Click("Toolbar.Stop"));
			rig.Frames(2);
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Hidden for editing, a texture drops its levels once idle, and revealed it streams them back within a moment")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(WriteGradientStreamingPack(), &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		TextureStreamer* streamer = TextureStreamer::Find(*manager);
		REQUIRE(streamer);

		// The gradient fills the view (level 0), hidden as viewport.hide hides it: the view's bits exclude it.
		Scene scene;
		AddNeutralPostProcess(scene);
		const Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, c_GradientMaterialHandle, glm::vec3(0.0f), "Textured");
		SceneRenderer renderer;
		renderer.SetViewportSize(256, 256);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 0.15f), glm::vec3(0.0f));
		SceneRenderOptions options;
		options.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		const auto frame = [&]()
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			manager->Update();
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			gpu.GetDevice().EndFrame();
		};
		const auto residentLevel = [&]() -> uint32_t
		{
			const Ref<Texture> texture = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(c_GradientTextureHandle));
			return texture ? texture->GetResidentLevel() : c_GradientTextureMips;
		};
		const auto framesUntil = [&](const std::function<bool()>& condition)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (std::chrono::steady_clock::now() < deadline)
			{
				frame();
				if (condition())
					return true;
			}
			return false;
		};
		REQUIRE(framesUntil([&]() { return residentLevel() == 0; }));

		// The idle drop shortened from the editor's 30 seconds: hidden, nothing asks for the texture and its levels go.
		streamer->SetIdleDropSeconds(0.25);
		RenderScene::Get(scene).SetVisibilityBits(quad, ProxyVisibilityBits::EditorHidden);
		CHECK(framesUntil([&]() { return residentLevel() > 0; }));
		const uint32_t dropped = residentLevel();

		// Revealed: back to level 0 within a moment (the measure X1 decided the idle drop by).
		RenderScene::Get(scene).SetVisibilityBits(quad, 0);
		const auto revealed = std::chrono::steady_clock::now();
		uint32_t frames = 0;
		CHECK(framesUntil([&]() { frames++; return residentLevel() == 0; }));
		const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - revealed).count();
		MESSAGE("Revealed from level ", dropped, ": level 0 after ", frames, " frames, ", milliseconds, " ms");
		CHECK(frames < 30);
		gpu.GetDevice().WaitForIdle();
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

// In the suite that also runs on a device without ray tracing (the CTest StrataTests.GPU.NoRayTracing).
TEST_SUITE("GPU.Editor.Viewport")
{
	TEST_CASE("The path-traced view's entry is there where the device traces rays; elsewhere it is gray and F9 says why, once")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const bool traces = gpu.GetDevice().GetInfo().SupportsRayQuery;
		MESSAGE("Ray queries: " << traces);
		{
			ViewsEditor rig(gpu, "GPUViewsNoRays");
			const EditorContext& context = rig.Editor.Context();
			const auto getView = [&]() { return context.GetViewport().GetActiveView().GetSettings().DebugView; };
			REQUIRE(rig.FramesUntil([]() { return UI::ItemProbe::Find("Viewport.DebugView").has_value(); }));
			REQUIRE(rig.Editor.Click("Viewport.DebugView"));
			rig.Frames(1);
			REQUIRE(UI::ItemProbe::Find("Viewport.DebugView.PathTraced").has_value());
			CHECK(UI::ItemProbe::Find("Viewport.DebugView.PathTraced")->Enabled == traces);
			rig.Editor.Harness.SetKey(ImGuiKey_Escape, true);
			rig.Frames(1);
			rig.Editor.Harness.SetKey(ImGuiKey_Escape, false);
			rig.Frames(2);

			const std::optional<UI::ItemProbe::Item> image = UI::ItemProbe::Find("Viewport.Image");
			REQUIRE(image);
			rig.Editor.Harness.MoveMouse(ImVec2((image->Min.x + image->Max.x) * 0.5f, (image->Min.y + image->Max.y) * 0.5f));
			rig.Frames(2);
			const auto countNotifications = [&]()
			{
				const auto& active = context.GetNotifications().GetActive();
				return std::count_if(active.begin(), active.end(), [](const EditorNotification& notification) { return notification.Message == GetPathTracedViewUnavailable(); });
			};
			for (int press = 0; press < 2; press++)
			{
				CAPTURE(press);
				rig.Editor.Harness.SetKey(ImGuiKey_F9, true);
				rig.Frames(1);
				rig.Editor.Harness.SetKey(ImGuiKey_F9, false);
				rig.Frames(1);
				CHECK(getView() == (traces ? ViewportDebugView::PathTraced : ViewportDebugView::None));
				CHECK(countNotifications() == (traces ? 0 : 1));
			}
			if (!traces)
				CHECK(GetPathTracedViewUnavailable().find("start without --no-ray-tracing") != std::string::npos);
		}
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
