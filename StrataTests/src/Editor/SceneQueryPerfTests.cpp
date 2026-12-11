#include "Editor/SceneQuery.h"
#include "Perf/PerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Scene/Scene.h>

#include <doctest/doctest.h>

#include <cmath>
#include <optional>
#include <vector>

// What the Scene view's queries cost on a large scene (Editor/SceneQuery.h): a box selection over a quarter of the view and
// a vertex snap, which the move tools run every frame of a drag. Provisional: the reference machine sets the budgets.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr size_t c_Count = 100'000;
	constexpr glm::vec2 c_ViewSize(1920.0f, 1080.0f);

	// The grid of c_Count cubes from above and in front, all of it in view.
	SceneCamera GridCamera()
	{
		const float half = static_cast<float>(std::ceil(std::sqrt(static_cast<double>(c_Count)))) * Perf::c_GridSpacing * 0.5f;
		SceneCamera camera = LookAt(glm::vec3(0.0f, half * 1.6f, half * 1.3f), glm::vec3(0.0f), c_ViewSize.x / c_ViewSize.y);
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(60.0f), c_ViewSize.x / c_ViewSize.y, 0.1f, half * 10.0f);
		camera.Far = half * 10.0f;
		return camera;
	}

}

TEST_SUITE("PerfGPU.Editor")
{
	TEST_CASE("Box selection over a quarter of a view of 100,000 cubes, and a vertex snap among them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		Scene scene("QueryCubes");
		Perf::CreateCubeGrid(scene, c_Count);
		RenderScene::Get(scene);
		const SceneCamera camera = GridCamera();
		const SceneQueryView view { &camera, c_ViewSize };
		const SceneScreenRect quarter { c_ViewSize * 0.25f, c_ViewSize * 0.75f };
		size_t selected = 0;
		Perf::CheckBudgetConfirmed("PerfGPU.Editor.QueryFrustum100kCubes", [&]
		{
			const Perf::Measurement measurement = Perf::Measure("PerfGPU.Editor.QueryFrustum100kCubes", 2, 10, [&]
			{
				selected = SceneQuery::QueryFrustum(scene, view, quarter).size();
			});
			return measurement.MedianMs;
		});
		MESSAGE("A quarter of the view selects ", selected, " of ", c_Count, " cubes");
		CHECK(selected > c_Count / 20);
		CHECK(selected < c_Count);

		// A snap at the view's center with the move tool's radius: the corners of the cubes there, the nearest that shows.
		std::optional<SceneFeature> feature;
		Perf::CheckBudgetConfirmed("PerfGPU.Editor.SnapVertex100kCubes", [&]
		{
			const Perf::Measurement measurement = Perf::Measure("PerfGPU.Editor.SnapVertex100kCubes", 2, 20, [&]
			{
				feature = SceneQuery::FindNearestFeature(scene, view, c_ViewSize * 0.5f + glm::vec2(3.0f, 2.0f), 12.0f, SceneFeatureMask::Vertex);
			});
			return measurement.MedianMs;
		});
		CHECK(feature.has_value());
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
