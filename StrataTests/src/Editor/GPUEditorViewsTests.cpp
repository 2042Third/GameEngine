#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportRenderer.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "UI/EditorPanelRegistry.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <thread>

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

		// Top views 20 m and 2 km high: some level of the grid shows over the whole image (the view is far beyond the
		// perspective fade distance).
		for (float height : { 20.0f, 2000.0f })
		{
			CAPTURE(height);
			EditorCamera camera;
			camera.SetTarget(glm::vec3(0.37f, 0.0f, -0.61f) * height);
			camera.SetDistance(height / (2.0f * std::tan(glm::radians(camera.GetFOV()) * 0.5f)));
			REQUIRE(camera.SetClipPlanes(0.1f, 1.0e5f));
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
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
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
		MESSAGE("The hidden Scene view released ", (before - std::min(before, after)) >> 20, " MiB (GI ", giBytes >> 20, " MiB) at ", size.x, "x", size.y);
		if (before > 0)
			CHECK(before - std::min(before, after) >= giBytes);

		// Shown again, it renders at its size again.
		editor.Layer->GetPanels().Focus(EditorPanels::c_Viewport);
		REQUIRE(framesUntil([&]() { return renderer->GetSize() == size; }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
