#include <doctest/doctest.h>

#include "Renderer/GIScenes.h"
#include "Renderer/PictureCanvas.h"
#include "Renderer/ReferencePicture.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"

#include <cmath>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// What the reference pictures (Renderer/ReferencePicture.h, the suite ReferencePictures) show, without making a sheet.
TEST_SUITE("Renderer.ReferencePicture")
{
	TEST_CASE("The difference map's colors: white where equal, blue for darker, red for brighter, even in stops")
	{
		const glm::u8vec3 darkest(8, 48, 120);
		const glm::u8vec3 brightest(125, 0, 20);
		CHECK(GetDifferenceColor(1.0f) == glm::u8vec3(255));
		CHECK(GetDifferenceColor(0.5f) == glm::u8vec3(90, 160, 215));
		CHECK(GetDifferenceColor(2.0f) == glm::u8vec3(240, 125, 90));
		CHECK(GetDifferenceColor(0.25f) == darkest);
		CHECK(GetDifferenceColor(4.0f) == brightest);
		// Beyond the scale, and no light at all.
		CHECK(GetDifferenceColor(0.01f) == darkest);
		CHECK(GetDifferenceColor(0.0f) == darkest);
		CHECK(GetDifferenceColor(100.0f) == brightest);
		// Half a stop lies halfway between equal and a stop.
		const glm::u8vec3 brighter = GetDifferenceColor(std::sqrt(2.0f));
		CHECK(std::abs(static_cast<int>(brighter.g) - 190) <= 1);
		CHECK(brighter.r > brighter.b);
		const glm::u8vec3 darker = GetDifferenceColor(std::sqrt(0.5f));
		CHECK(darker.b > darker.r);
	}

	TEST_CASE("Light shows linear up to the white, which is the 98th percentile of the diffuse pixels")
	{
		CHECK(GetLightColor(glm::vec3(50.0f), 50.0f) == glm::u8vec3(255));
		CHECK(GetLightColor(glm::vec3(500.0f, 0.0f, -1.0f), 50.0f) == glm::u8vec3(255, 0, 0));
		CHECK(GetLightColor(glm::vec3(0.2158605f * 50.0f), 50.0f) == glm::u8vec3(128)); // sRGB 128 / 255
		PictureSurfaces surfaces;
		surfaces.Size = { 101, 1 };
		surfaces.Kinds.assign(101, PictureSurface::Diffuse);
		std::vector<glm::vec3> values;
		for (int pixel = 0; pixel <= 100; pixel++)
			values.emplace_back(static_cast<float>(pixel) * 1.234f);
		CHECK(ChooseWhite(surfaces, values) == doctest::Approx(130.0f)); // 98 * 1.234 = 120.9 up to two digits
		surfaces.Kinds.assign(101, PictureSurface::Lamp);
		CHECK(ChooseWhite(surfaces, values) == 1.0f);
	}

	TEST_CASE("The difference's statistics")
	{
		CHECK(GetDifferenceStatistics({}).Count == 0);
		const DifferenceStatistics statistics = GetDifferenceStatistics({ 0.25f, 0.5f, 1.0f, 1.2f, 2.0f });
		CHECK(statistics.Count == 5);
		CHECK(statistics.MedianRatio == doctest::Approx(1.0f));
		CHECK(statistics.MedianAbsLog2 == doctest::Approx(1.0f));
		CHECK(statistics.Within125 == doctest::Approx(0.4f));
	}

	TEST_CASE("Pixels are averaged only with those of their own surface")
	{
		// Four pixels of a floor beside three of a wall and a lamp, in a row.
		PictureSurfaces surfaces;
		surfaces.Size = { 8, 1 };
		std::vector<glm::vec3> values;
		for (int pixel = 0; pixel < 8; pixel++)
		{
			const bool floor = pixel < 4;
			const float x = 0.1f * static_cast<float>(pixel);
			surfaces.Kinds.push_back(pixel == 7 ? PictureSurface::Lamp : PictureSurface::Diffuse);
			surfaces.Points.push_back(floor ? TracePoint { { x, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } } : TracePoint { { 0.35f, x, 0.0f }, { -1.0f, 0.0f, 0.0f } });
			surfaces.Albedos.emplace_back(0.5f);
			values.emplace_back(floor ? static_cast<float>(pixel) : 100.0f + static_cast<float>(pixel));
		}
		const std::vector<glm::vec3> averaged = AverageOnSurface(surfaces, values, 1);
		const float expected[] = { 0.5f, 1.0f, 2.0f, 2.5f, 104.5f, 105.0f, 105.5f, 107.0f };
		for (size_t pixel = 0; pixel < 8; pixel++)
		{
			CAPTURE(pixel);
			CHECK(averaged[pixel].g == doctest::Approx(expected[pixel]));
		}
		CHECK(AverageOnSurface(surfaces, values, 0) == values);
		// A step in the floor (a second floor 5 cm up) is another surface.
		surfaces.Points[1].Point.y = 0.05f;
		CHECK(AverageOnSurface(surfaces, values, 1)[0].g == doctest::Approx(0.0f));
	}

	TEST_CASE("A canvas draws pictures and text within its edges")
	{
		const glm::u8vec3 background(10, 20, 30);
		PictureCanvas canvas({ 120, 40 }, background);
		canvas.DrawPicture({ 118, 38 }, { 3, 3 }, std::vector<glm::u8vec3>(9, glm::u8vec3(200, 0, 0)));
		CHECK(canvas.GetPixel({ 119, 39 }) == glm::u8vec3(200, 0, 0));
		CHECK(canvas.GetPixel({ 117, 39 }) == background);
		const uint32_t line = canvas.WriteText({ 2, 2 }, 20.0f, "HI", glm::u8vec3(255));
		CHECK(line >= 20);
		CHECK(line < 30);
		size_t drawn = 0;
		size_t outside = 0;
		for (uint32_t y = 0; y < 40; y++)
		{
			for (uint32_t x = 0; x < 110; x++)
			{
				if (canvas.GetPixel({ x, y }) == background)
					continue;
				drawn++;
				outside += x > 30 || y > line + 2 ? 1 : 0;
			}
		}
		CHECK(drawn > 60); // Three stems 14 pixels tall and 2 to 3 wide, and a bar
		CHECK(outside == 0);
		CHECK(canvas.WriteText({ 2, 2 }, 20.0f, "one two three four five", glm::u8vec3(255), 60) >= 2 * line);
	}
}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationReference")
{
	TEST_CASE("A reference picture's pixels are the triangle tracer's light where the camera's rays meet the Cornell box")
	{
		constexpr glm::uvec2 c_Size { 24, 14 };
		constexpr uint32_t c_Paths = 32;
		constexpr uint64_t c_Seed = 5;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		INFO(error);
		REQUIRE(tracer.has_value());
		const float aspectRatio = static_cast<float>(c_Size.x) / static_cast<float>(c_Size.y);
		const PictureSurfaces surfaces = FindPictureSurfaces(*tracer, CornellCamera(aspectRatio), c_Size);
		REQUIRE(surfaces.Kinds.size() == static_cast<size_t>(c_Size.x) * c_Size.y);
		const ReferencePicture picture = TraceReferencePicture(*tracer, surfaces, c_Paths, 0, c_Seed);
		CHECK(picture.Paths == c_Paths);
		CHECK(picture.Noise > 0.0f);

		// The pixels' rays from CornellCamera's words: from (0, 2.75, 4.6) toward (0, 2.4, 0), 70 degrees high.
		const glm::vec3 position(0.0f, 2.75f, 4.6f);
		const glm::vec3 forward = glm::normalize(glm::vec3(0.0f, 2.4f, 0.0f) - position);
		const glm::vec3 right(1.0f, 0.0f, 0.0f);
		const glm::vec3 up = glm::cross(right, forward);
		const float halfHeight = std::tan(glm::radians(35.0f));
		size_t diffuse = 0;
		size_t lamps = 0;
		for (size_t pixel = 0; pixel < surfaces.Kinds.size(); pixel++)
		{
			const float x = (static_cast<float>(pixel % c_Size.x) + 0.5f) / static_cast<float>(c_Size.x) * 2.0f - 1.0f;
			const float y = 1.0f - (static_cast<float>(pixel / c_Size.x) + 0.5f) / static_cast<float>(c_Size.y) * 2.0f;
			const glm::vec3 direction = glm::normalize(forward + right * (x * halfHeight * aspectRatio) + up * (y * halfHeight));
			const std::optional<TraceHit> hit = tracer->Intersect(position, direction);
			CAPTURE(pixel);
			REQUIRE(hit.has_value());
			const TracePoint& point = surfaces.Points[pixel];
			CHECK(glm::distance(point.Point, position + direction * hit->Distance) < 0.001f);
			CHECK(point.Normal == hit->Normal);
			CHECK(surfaces.Albedos[pixel] == hit->Albedo);
			if (surfaces.Kinds[pixel] == PictureSurface::Lamp)
			{
				lamps++;
				CHECK(point.Point.y > 5.19f); // The panel's bottom face and the front one over it
				CHECK(picture.Values[pixel] == glm::vec3(0.0f));
				continue;
			}
			diffuse++;
			REQUIRE(surfaces.Kinds[pixel] == PictureSurface::Diffuse);
			const glm::vec3 first = tracer->Trace(point, TriangleTracer::c_EveryBounce, c_Paths / 2, c_Seed + pixel);
			const glm::vec3 second = tracer->Trace(point, TriangleTracer::c_EveryBounce, c_Paths / 2, c_Seed + c_SecondHalfSeed + pixel);
			CHECK(glm::distance(picture.Values[pixel], 0.5f * (first + second)) <= 1e-4f * glm::length(first + second));
		}
		CHECK(diffuse > 300);
		CHECK(lamps >= 1);

		// Turned away from the box the camera sees nothing.
		const PictureSurfaces away = FindPictureSurfaces(*tracer, MeasureCamera(position, position + glm::vec3(0.0f, 0.0f, 1.0f), 70.0f, c_Size), c_Size);
		CHECK(away.Kinds == std::vector<PictureSurface>(away.Kinds.size(), PictureSurface::None));
		// From inside the back wall (its slab z -2.95 to -2.75) toward the room: the slab's faces are met from behind and passed, as
		// the renderer culls them, so the center pixel shows what stands in the room.
		const PictureSurfaces inside = FindPictureSurfaces(*tracer, MeasureCamera({ 2.0f, 3.0f, -2.85f }, { 2.0f, 3.0f, 0.0f }, 70.0f, c_Size), c_Size);
		for (size_t pixel = 0; pixel < inside.Kinds.size(); pixel++)
		{
			if (inside.Kinds[pixel] == PictureSurface::None)
				continue;
			CAPTURE(pixel);
			CHECK(glm::dot(inside.Points[pixel].Normal, inside.Points[pixel].Point - glm::vec3(2.0f, 3.0f, -2.85f)) < 0.0f);
			CHECK(inside.Points[pixel].Point.z > -2.75f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
