#include "Renderer/GIScenes.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Renderer/DeferredReleaseQueue.h"
#include "Strata/Renderer/Renderer.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// Global illumination against the triangle tracer (TriangleTracer.h) where no analytic reference reaches: the thin gaps of the
// yard, the foot of the sun room's window wall and a room of thin walls (Docs/DeveloperGuide.md, "Global illumination":
// Measures and references). The bounds hold 0.9.0's GI where it stands, measured: wave 10's GI steps lower them toward the
// gate's lines 1 and 3 (research/gi-wave10.md section 6).

namespace
{

	constexpr float c_MeasurePreExposure = 1.0f / 8192.0f;
	constexpr glm::uvec2 c_MeasureSize { 960, 540 };

	// High, every bounce, the first frame complete.
	SceneRendererSpecification MeasureSpecification()
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality.GlobalIllumination = GetTracerLevel(GlobalIlluminationLevel::High);
		specification.GlobalIllumination.VoxelizeTrianglesOnCut = 0;
		specification.GlobalIllumination.BounceGain = 1.0f;
		return specification;
	}

	SceneRenderOptions FieldViewOptions()
	{
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::GlobalIllumination;
		options.HDROutput = true;
		options.PreExposure = c_MeasurePreExposure;
		return options;
	}

	float Luminance(const glm::vec3& color)
	{
		return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
	}

	struct NamedPoint
	{
		std::string Name;
		TracePoint Point;
	};

	// The gi view of a scene from a camera, settled, with a fresh renderer (released before it returns).
	MeasuredView RenderFieldView(Scene& scene, const SceneCamera& camera)
	{
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(MeasureSpecification());
		renderer->SetViewportSize(c_MeasureSize.x, c_MeasureSize.y);
		MeasuredView view = RenderMeasuredView(*renderer, scene, camera, FieldViewOptions(), RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
		renderer.reset();
		Renderer::GetDeferredReleases().Collect();
		return view;
	}

	// The field's ratio to the tracer's reference (every bounce, `paths` paths) at each point the view shows; the names of the
	// points it does not show go to `outHidden`.
	std::vector<float> MeasureRatios(const MeasuredView& view, const TriangleTracer& tracer, const std::vector<NamedPoint>& points, uint32_t paths,
		std::string& outText, std::vector<std::string>& outHidden)
	{
		std::vector<TracePoint> shown;
		std::vector<float> values;
		std::vector<std::string> names;
		for (const NamedPoint& point : points)
		{
			const std::optional<glm::vec3> value = view.Read(point.Point.Point, point.Point.Normal);
			if (!value)
			{
				outHidden.push_back(point.Name);
				continue;
			}
			shown.push_back(point.Point);
			values.push_back(Luminance(*value));
			names.push_back(point.Name);
		}
		const std::vector<glm::vec3> references = tracer.TraceAll(shown, TriangleTracer::c_EveryBounce, paths, 1);
		std::vector<float> ratios;
		for (size_t index = 0; index < shown.size(); index++)
		{
			const float reference = Luminance(references[index]);
			const float ratio = reference > 0.0f ? values[index] / reference : 0.0f;
			ratios.push_back(ratio);
			outText += fmt::format("\n  {}: {:.1f} against {:.1f} nits, {:.2f}", names[index], values[index], reference, ratio);
		}
		return ratios;
	}

	// A grid of points `spacing` apart on the rectangle of a face (`axis` the coordinate it is constant in, `value` that coordinate,
	// `minimum` to `maximum` along the other two in x, y, z order), facing along `normal`, kept where the tracer finds that face.
	std::vector<NamedPoint> GetFacePoints(const TriangleTracer& tracer, const std::string& name, int axis, float value, const glm::vec2& minimum,
		const glm::vec2& maximum, const glm::vec3& normal, float spacing)
	{
		std::vector<NamedPoint> points;
		const int first = axis == 0 ? 1 : 0;
		const int second = axis == 2 ? 1 : 2;
		for (float a = minimum.x; a <= maximum.x + 1e-4f; a += spacing)
		{
			for (float b = minimum.y; b <= maximum.y + 1e-4f; b += spacing)
			{
				glm::vec3 point(0.0f);
				point[axis] = value;
				point[first] = a;
				point[second] = b;
				const TracePoint traced { point, normal };
				if (tracer.FindSurface(traced))
					points.push_back({ fmt::format("{} ({:.2f}, {:.2f}, {:.2f})", name, point.x, point.y, point.z), traced });
			}
		}
		return points;
	}

	std::optional<TriangleTracer> BuildTracer(Scene& scene)
	{
		std::string error;
		std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		INFO(error);
		REQUIRE(tracer.has_value());
		return tracer;
	}

}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationReference")
{
	TEST_CASE("The yard's gaps and the sun room's window wall against the triangle tracer")
	{
		// Gate line 1's and 3's points (research/gi-wave10.md section 6), with every bounce at High: the ground under the near edge of
		// the yard's covered car (its 0.15 m gap, 0.1 and 0.25 m in) and in front of it, the lamp post under its lantern, and the
		// foot of the sun room's window wall (beside and below the window, 0.15 and 0.3 m over the floor). The gate asks every gap
		// point at least 0.25 times the reference and the wall's foot at least half; 0.9.0's field holds the gap's mouth (0.1 m in:
		// 1.06-1.26) and its edge (0.91-0.95), not its inside (0.25 m in: 0.04-0.06), the post at 0.66-0.88 and the wall's foot at
		// 0.74-1.03. The bounds hold those values (p10s).
		constexpr float c_MinUnderCar = 0.03f;
		constexpr float c_MinCarFront = 0.82f;
		constexpr float c_MinLampPost = 0.58f;
		constexpr float c_MinWallFoot = 0.74f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::string text;
		{
			SceneTestAssets assets;
			Scene scene;
			BuildYard(scene, assets);
			const std::optional<TriangleTracer> tracer = BuildTracer(scene);
			std::vector<NamedPoint> under;
			std::vector<NamedPoint> front;
			for (const float x : { -4.5f, -3.5f, -3.0f, -2.5f, -1.5f })
			{
				for (const float depth : { 0.1f, 0.25f })
					under.push_back({ fmt::format("ground {:.2f} m under the car at x {:.1f}", depth, x), { { x, 0.0f, -4.0f + depth }, { 0.0f, 1.0f, 0.0f } } });
				front.push_back({ fmt::format("ground 0.1 m before the car at x {:.1f}", x), { { x, 0.0f, -4.1f }, { 0.0f, 1.0f, 0.0f } } });
			}
			const MeasuredView carView = RenderFieldView(scene, MeasureCamera({ -3.0f, 0.5f, -6.0f }, { -3.0f, 0.05f, -4.0f }, 60.0f, c_MeasureSize));
			std::vector<std::string> hidden;
			text += "the yard's car:";
			// The ground in the 0.15 m gap shows only to a camera in it: one a point, 7 cm over it and 4 cm toward the car's front.
			std::vector<float> underRatios;
			for (const NamedPoint& point : under)
			{
				const glm::vec3 position = point.Point.Point + glm::vec3(0.0f, 0.07f, -0.04f);
				const MeasuredView view = RenderFieldView(scene, MeasureCamera(position, point.Point.Point, 70.0f, c_MeasureSize));
				const std::vector<float> ratios = MeasureRatios(view, *tracer, { point }, 8192, text, hidden);
				underRatios.insert(underRatios.end(), ratios.begin(), ratios.end());
			}
			const RatioStatistics underStatistics = GetRatioStatistics(underRatios);
			const RatioStatistics frontStatistics = GetRatioStatistics(MeasureRatios(carView, *tracer, front, 8192, text, hidden));
			text += "\n" + FormatRatioStatistics("under the car", underStatistics) + "\n" + FormatRatioStatistics("before the car", frontStatistics);
			std::vector<NamedPoint> post;
			for (const float y : { 1.0f, 1.3f, 1.5f })
				post.push_back({ fmt::format("the lamp post's front at {:.1f} m", y), { { 3.83f, y, -1.1f }, { 0.0f, 0.0f, -1.0f } } });
			const MeasuredView postView = RenderFieldView(scene, MeasureCamera({ 3.83f, 1.3f, -4.0f }, { 3.83f, 1.3f, -1.1f }, 30.0f, c_MeasureSize));
			text += "\nthe lamp post:";
			const RatioStatistics postStatistics = GetRatioStatistics(MeasureRatios(postView, *tracer, post, 8192, text, hidden));
			text += "\n" + FormatRatioStatistics("lamp post", postStatistics);
			for (const std::string& name : hidden)
				text += "\n  not in view: " + name;
			CHECK(hidden.empty());
			CHECK(underStatistics.Count == under.size());
			CHECK(underStatistics.P10 >= c_MinUnderCar);
			CHECK(frontStatistics.P10 >= c_MinCarFront);
			CHECK(postStatistics.Count == post.size());
			CHECK(postStatistics.P10 >= c_MinLampPost);
		}
		{
			SceneTestAssets assets;
			Scene scene;
			SunRoomOptions room;
			room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
			BuildSunRoom(scene, assets, room);
			const std::optional<TriangleTracer> tracer = BuildTracer(scene);
			std::vector<NamedPoint> foot;
			for (const float x : { -12.5f, -12.0f, -10.0f, -8.0f, -7.5f })
			{
				for (const float y : { 0.15f, 0.3f })
					foot.push_back({ fmt::format("the window wall's foot at x {:.1f}, {:.2f} m up", x, y), { { x, 0.1f + y, 1.0f }, { 0.0f, 0.0f, -1.0f } } });
			}
			const MeasuredView view = RenderFieldView(scene, MeasureCamera({ -10.0f, 1.6f, -4.5f }, { -10.0f, 0.4f, 1.0f }, 70.0f, c_MeasureSize));
			std::vector<std::string> hidden;
			text += "\nthe sun room's window wall:";
			const RatioStatistics footStatistics = GetRatioStatistics(MeasureRatios(view, *tracer, foot, 8192, text, hidden));
			text += "\n" + FormatRatioStatistics("wall foot", footStatistics);
			for (const std::string& name : hidden)
				text += "\n  not in view: " + name;
			CHECK(hidden.empty());
			CHECK(footStatistics.P10 >= c_MinWallFoot);
		}
		MESSAGE(text);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The thin-wall room's walls from 8 m on both sides against the triangle tracer")
	{
		// Gate line 3's room (BuildThinWallRoom: 0.2 m walls, two voxels of level 0 and one of level 1), with every bounce at High:
		// the west wall's sunlit outside from 8 m outside it, and the north wall's inside from 8 m away through the doorway (both in
		// voxel level 1 there, where a 0.2 m wall is one voxel lit from both sides). The gate asks both within 1.5 times of the
		// reference. 0.9.0's field reads the outside at 0.76 (median) and the inside at 2.25: not a leak through the wall but the field's
		// edge (below).
		// The open ground beyond reads 1.00: the field's sky and the tracer's agree. The bounds hold those values.
		constexpr float c_MinOutsideMedian = 0.68f;
		// With rays 2.61.
		const float c_MaxInsideMedian = PerTracer(2.5f, 2.9f);
		constexpr float c_OpenTolerance = 0.05f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildThinWallRoom(scene, assets);
		const std::optional<TriangleTracer> tracer = BuildTracer(scene);
		const std::vector<NamedPoint> outside = GetFacePoints(*tracer, "west wall outside", 0, -3.2f, { 0.25f, -3.75f }, { 2.75f, 2.75f },
			{ -1.0f, 0.0f, 0.0f }, 0.5f);
		const std::vector<NamedPoint> inside = GetFacePoints(*tracer, "north wall inside", 2, -4.0f, { -2.75f, 0.25f }, { 2.75f, 2.75f },
			{ 0.0f, 0.0f, 1.0f }, 0.5f);
		REQUIRE(outside.size() >= 20);
		REQUIRE(inside.size() >= 20);
		std::string text;
		std::vector<std::string> hidden;
		const MeasuredView outsideView = RenderFieldView(scene, MeasureCamera({ -11.2f, 1.5f, -0.5f }, { -3.2f, 1.5f, -0.5f }, 70.0f, c_MeasureSize));
		std::string details;
		const RatioStatistics outsideStatistics = GetRatioStatistics(MeasureRatios(outsideView, *tracer, outside, 4096, details, hidden));
		const MeasuredView insideView = RenderFieldView(scene, MeasureCamera({ 0.0f, 1.5f, 4.0f }, { 0.0f, 1.5f, -4.0f }, 70.0f, c_MeasureSize));
		const RatioStatistics insideStatistics = GetRatioStatistics(MeasureRatios(insideView, *tracer, inside, 4096, details, hidden));
		// The same points from 6.4 m, where the field has its full weight (FieldFullExtent): 8 m away a quarter of their light is
		// today's, the open sky's, which is all that c_MaxInsideMedian bounds. The field's own light there is 1.05 of the tracer's
		// with rays; the march's 0.47.
		const MeasuredView nearerView = RenderFieldView(scene, MeasureCamera({ 0.0f, 1.5f, 2.4f }, { 0.0f, 1.5f, -4.0f }, 70.0f, c_MeasureSize));
		const RatioStatistics nearerStatistics = GetRatioStatistics(MeasureRatios(nearerView, *tracer, inside, 4096, details, hidden));
		// Open ground 15 m from the room, where the sky and the sunlit ground beyond are the only indirect light: the field's sky
		// against the tracer's.
		std::vector<NamedPoint> open;
		for (const float x : { -16.0f, -15.0f, -14.0f })
			open.push_back({ fmt::format("open ground at x {:.0f}", x), { { x, 0.0f, 12.0f }, { 0.0f, 1.0f, 0.0f } } });
		const MeasuredView openView = RenderFieldView(scene, MeasureCamera({ -15.0f, 1.7f, 9.0f }, { -15.0f, 0.0f, 12.0f }, 70.0f, c_MeasureSize));
		const RatioStatistics openStatistics = GetRatioStatistics(MeasureRatios(openView, *tracer, open, 8192, details, hidden));
		text += FormatRatioStatistics("outside", outsideStatistics) + "\n" + FormatRatioStatistics("inside", insideStatistics) + "\n"
			+ FormatRatioStatistics("inside, nearer", nearerStatistics) + "\n" + FormatRatioStatistics("open ground", openStatistics) + details;
		MESSAGE(text);
		CHECK(outsideStatistics.Count >= outside.size() / 2);
		CHECK(insideStatistics.Count >= inside.size() / 2);
		CHECK(openStatistics.Count == open.size());
		CHECK(outsideStatistics.Median >= c_MinOutsideMedian);
		CHECK(insideStatistics.Median <= c_MaxInsideMedian);
		CHECK(nearerStatistics.Count >= inside.size() / 2);
		CHECK(nearerStatistics.Median >= PerTracer(0.42f, 0.9f));
		CHECK(nearerStatistics.Median <= 1.1f);
		CHECK(std::abs(openStatistics.Median - 1.0f) <= c_OpenTolerance);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
