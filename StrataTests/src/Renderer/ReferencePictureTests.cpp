#include <doctest/doctest.h>

#include "Renderer/GIScenes.h"
#include "Renderer/PictureCanvas.h"
#include "Renderer/ReferencePicture.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Core/FileSystem.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// Pixels of a floor in a row, 10 cm apart.
	PictureSurfaces MakeFloor(const glm::uvec2& size)
	{
		PictureSurfaces surfaces;
		surfaces.Size = size;
		for (uint32_t pixel = 0; pixel < size.x * size.y; pixel++)
		{
			surfaces.Kinds.push_back(PictureSurface::Diffuse);
			surfaces.Points.push_back({ { 0.1f * static_cast<float>(pixel % size.x), 0.0f, 0.1f * static_cast<float>(pixel / size.x) }, { 0.0f, 1.0f, 0.0f } });
			surfaces.Albedos.emplace_back(0.5f);
		}
		return surfaces;
	}

	float GetLuminance(const glm::vec3& color)
	{
		return glm::dot(color, glm::vec3(0.2126f, 0.7152f, 0.0722f));
	}

	// The files a sheet consists of are there and hold images.
	void CheckPictureFiles(const ReferenceScene& pictures)
	{
		const std::filesystem::path alone = pictures.Directory / pictures.Name;
		for (const std::filesystem::path& path : { pictures.Directory / (pictures.Name + ".png"), alone / "Reference.png", alone / "GIHigh.png",
			alone / "GIHighDifference.png", alone / "GIOff.png", alone / "GIOffDifference.png" })
		{
			CAPTURE(FileSystem::ToUTF8(path));
			std::error_code error;
			CHECK(std::filesystem::file_size(path, error) > 100);
			CHECK_FALSE(error);
		}
	}

}

// What the reference pictures (Renderer/ReferencePicture.h, the suite ReferencePictures) show: their parts, and two tiny sheets.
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
		CHECK(GetDifferenceColor(std::numeric_limits<float>::infinity()) == brightest);
		CHECK(GetDifferenceColor(std::numeric_limits<float>::quiet_NaN()) == darkest);
		// Half a stop lies halfway between equal and a stop.
		const glm::u8vec3 brighter = GetDifferenceColor(std::sqrt(2.0f));
		CHECK(std::abs(static_cast<int>(brighter.g) - 190) <= 1);
		CHECK(brighter.r > brighter.b);
		const glm::u8vec3 darker = GetDifferenceColor(std::sqrt(0.5f));
		CHECK(darker.b > darker.r);
	}

	TEST_CASE("Light shows linear up to the white, which is the 98th percentile of the diffuse pixels' brightest channels")
	{
		CHECK(GetLightColor(glm::vec3(50.0f), 50.0f) == glm::u8vec3(255));
		CHECK(GetLightColor(glm::vec3(500.0f, 0.0f, -1.0f), 50.0f) == glm::u8vec3(255, 0, 0));
		CHECK(GetLightColor(glm::vec3(0.2158605f * 50.0f), 50.0f) == glm::u8vec3(128)); // sRGB 128 / 255
		CHECK(GetLightColor(glm::vec3(std::numeric_limits<float>::quiet_NaN()), 50.0f) == glm::u8vec3(0));
		PictureSurfaces surfaces;
		surfaces.Size = { 101, 1 };
		surfaces.Kinds.assign(101, PictureSurface::Diffuse);
		std::vector<glm::vec3> values;
		for (int pixel = 0; pixel <= 100; pixel++)
			values.emplace_back(static_cast<float>(pixel) * 1.234f);
		CHECK(ChooseWhite(surfaces, values) == doctest::Approx(130.0f)); // 98 * 1.234 = 120.9 up to two digits
		CHECK(GetClippedShare(surfaces, values, 98.5f * 1.234f) == doctest::Approx(2.0f / 101.0f));
		// A blue light clips by its blue, not by its luminance (0.49 of it here).
		for (glm::vec3& value : values)
			value *= glm::vec3(0.3f, 0.5f, 1.0f);
		const float white = ChooseWhite(surfaces, values);
		CHECK(white == doctest::Approx(130.0f));
		CHECK(GetClippedShare(surfaces, values, white) <= 0.02f);
		surfaces.Kinds.assign(101, PictureSurface::Lamp);
		CHECK(ChooseWhite(surfaces, values) == 1.0f);
		CHECK(GetClippedShare(surfaces, values, 1.0f) == 0.0f);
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

	TEST_CASE("The difference is the renderer's light over the reference's, where both measure one surface")
	{
		PictureSurfaces surfaces = MakeFloor({ 6, 1 });
		surfaces.Kinds[3] = PictureSurface::Lamp;
		surfaces.Kinds[4] = PictureSurface::None;
		const std::vector<glm::vec3> references = { glm::vec3(8.0f), glm::vec3(8.0f), glm::vec3(8.0f), glm::vec3(8.0f), glm::vec3(8.0f), glm::vec3(0.0f) };
		const std::vector<glm::vec3> values = { glm::vec3(4.0f), glm::vec3(8.0f), glm::vec3(2.0f), glm::vec3(800.0f), glm::vec3(800.0f), glm::vec3(8.0f) };
		const PictureDifference difference = ComparePictures(surfaces, values, references);
		REQUIRE(difference.Pixels.size() == 6);
		CHECK(difference.Pixels[0] == GetDifferenceColor(0.5f)); // Darker: blue
		CHECK(difference.Pixels[1] == GetDifferenceColor(1.0f));
		CHECK(difference.Pixels[2] == GetDifferenceColor(0.25f));
		CHECK(difference.Pixels[3] == GetMarkColor(PictureSurface::Lamp, 3, 6));
		CHECK(difference.Pixels[4] == GetMarkColor(PictureSurface::None, 4, 6));
		CHECK(difference.Pixels[5] == GetMarkColor(PictureSurface::LeftOut, 5, 6)); // The reference found no light
		CHECK(difference.Statistics.Count == 3);
		CHECK(difference.Statistics.MedianRatio == doctest::Approx(0.5f));
		CHECK(difference.Statistics.MedianAbsLog2 == doctest::Approx(1.0f));
		// The marks tell the kinds apart, on the stripes and between them.
		for (const size_t pixel : { size_t(0), size_t(5) })
		{
			CHECK(GetMarkColor(PictureSurface::None, pixel, 10) != GetMarkColor(PictureSurface::Lamp, pixel, 10));
			CHECK(GetMarkColor(PictureSurface::None, pixel, 10) != GetMarkColor(PictureSurface::LeftOut, pixel, 10));
			CHECK(GetMarkColor(PictureSurface::Lamp, pixel, 10) != GetMarkColor(PictureSurface::LeftOut, pixel, 10));
		}
	}

	TEST_CASE("A view is read pixel for pixel without its pre-exposure, but for other surfaces and what is no number")
	{
		constexpr glm::uvec2 c_Size { 3, 2 };
		PictureSurfaces surfaces = MakeFloor(c_Size);
		surfaces.Kinds[1] = PictureSurface::Lamp;
		MeasuredView view;
		view.PreExposure = 0.25f;
		view.Camera.Position = glm::vec3(0.0f, 1.0f, 0.0f);
		view.Image.Width = c_Size.x;
		view.Image.Height = c_Size.y;
		view.Image.Format = nvrhi::Format::RGBA16_FLOAT;
		view.Image.BytesPerPixel = 8;
		view.Image.Pixels.resize(6 * 8);
		for (uint32_t pixel = 0; pixel < 6; pixel++)
		{
			const float value = pixel == 4 ? std::numeric_limits<float>::quiet_NaN() : static_cast<float>(pixel + 1);
			const uint16_t texel[4] = { glm::packHalf1x16(value), glm::packHalf1x16(2.0f * value), glm::packHalf1x16(4.0f * value), glm::packHalf1x16(1.0f) };
			std::memcpy(view.Image.Pixels.data() + pixel * sizeof(texel), texel, sizeof(texel));
			view.Positions.emplace_back(surfaces.Points[pixel].Point + glm::vec3(0.01f, 0.0f, 0.0f));
		}
		view.Positions[2] = surfaces.Points[2].Point - glm::vec3(0.0f, 0.5f, 0.0f); // Something below the floor
		view.Positions[3].reset();                                                 // The sky
		const PictureView picture = ReadPictureView(view, surfaces);
		CHECK(picture.Apart == 2);
		CHECK(picture.NonFinite == 1);
		CHECK(surfaces.Kinds == std::vector<PictureSurface> { PictureSurface::Diffuse, PictureSurface::Lamp, PictureSurface::LeftOut, PictureSurface::LeftOut,
			PictureSurface::LeftOut, PictureSurface::Diffuse });
		REQUIRE(picture.Values.size() == 6);
		CHECK(picture.Values[0] == glm::vec3(4.0f, 8.0f, 16.0f));
		CHECK(picture.Values[1] == glm::vec3(0.0f));
		CHECK(picture.Values[5] == glm::vec3(24.0f, 48.0f, 96.0f)); // The second row's last
	}

	TEST_CASE("A run's settings: each scene's own unless asked, and nothing malformed passes")
	{
		const std::optional<ReferencePictureSettings> defaults = ParseReferencePictureSettings("", "", "", "");
		REQUIRE(defaults.has_value());
		CHECK(defaults->Directory.empty());
		CHECK(defaults->Size == glm::uvec2(0));
		CHECK(defaults->Paths == 0);
		CHECK(defaults->Level == GlobalIlluminationLevel::High);
		const std::optional<ReferencePictureSettings> asked = ParseReferencePictureSettings("pictures", "960x540", "2048", "Low");
		REQUIRE(asked.has_value());
		CHECK(asked->Directory == std::filesystem::path("pictures"));
		CHECK(asked->Size == glm::uvec2(960, 540));
		CHECK(asked->Paths == 2048);
		CHECK(asked->Level == GlobalIlluminationLevel::Low);
		const std::optional<ReferencePictureSettings> traced = ParseReferencePictureSettings("", "", "", "HighTraced");
		REQUIRE(traced.has_value());
		CHECK(traced->Level == GlobalIlluminationLevel::HighTraced);
		for (const char* size : { "960", "960x", "x540", "0x540", "960x540x2", "-1x540", "960 x 540" })
		{
			CAPTURE(size);
			CHECK_FALSE(ParseReferencePictureSettings("", size, "", "").has_value());
		}
		for (const char* paths : { "0", "-5", "many", "12.5" })
		{
			CAPTURE(paths);
			CHECK_FALSE(ParseReferencePictureSettings("", "", paths, "").has_value());
		}
		for (const char* level : { "Off", "Medium", "1" })
		{
			CAPTURE(level);
			CHECK_FALSE(ParseReferencePictureSettings("", "", "", level).has_value());
		}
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
		// Over the rows above and below too: a 3 x 3 floor's corner, edge and middle.
		const PictureSurfaces square = MakeFloor({ 3, 3 });
		std::vector<glm::vec3> rows;
		for (int pixel = 0; pixel < 9; pixel++)
			rows.emplace_back(static_cast<float>(pixel));
		const std::vector<glm::vec3> squareAveraged = AverageOnSurface(square, rows, 1);
		CHECK(squareAveraged[0].g == doctest::Approx(2.0f)); // 0, 1, 3, 4
		CHECK(squareAveraged[1].g == doctest::Approx(2.5f)); // 0 to 5
		CHECK(squareAveraged[4].g == doctest::Approx(4.0f)); // All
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

		// The pixels' rays from CornellCamera's words: from (0, 2.75, 4.6) toward (0, 2.4, 0), 70 degrees high.
		const glm::vec3 position(0.0f, 2.75f, 4.6f);
		const glm::vec3 forward = glm::normalize(glm::vec3(0.0f, 2.4f, 0.0f) - position);
		const glm::vec3 right(1.0f, 0.0f, 0.0f);
		const glm::vec3 up = glm::cross(right, forward);
		const float halfHeight = std::tan(glm::radians(35.0f));
		size_t diffuse = 0;
		size_t lamps = 0;
		std::vector<float> errors;
		std::vector<glm::vec3> firstHalf(surfaces.Kinds.size(), glm::vec3(0.0f));
		std::vector<glm::vec3> secondHalf(surfaces.Kinds.size(), glm::vec3(0.0f));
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
			firstHalf[pixel] = first;
			secondHalf[pixel] = second;
			if (GetLuminance(first) > 0.0f && GetLuminance(second) > 0.0f)
				errors.push_back(0.5f * std::abs(std::log2(GetLuminance(first) / GetLuminance(second))));
		}
		CHECK(diffuse > 300);
		CHECK(lamps >= 1);
		// The noise: the median pixel's half |log2| between the paths' halves.
		REQUIRE(errors.size() > 200);
		std::nth_element(errors.begin(), errors.begin() + static_cast<std::ptrdiff_t>(errors.size() / 2), errors.end());
		CHECK(picture.Noise == doctest::Approx(errors[errors.size() / 2]).epsilon(0.02));
		// Averaged, each half is, and the noise falls.
		const ReferencePicture averaged = TraceReferencePicture(*tracer, surfaces, c_Paths, 2, c_Seed);
		const std::vector<glm::vec3> firstAveraged = AverageOnSurface(surfaces, firstHalf, 2);
		const std::vector<glm::vec3> secondAveraged = AverageOnSurface(surfaces, secondHalf, 2);
		size_t wrong = 0;
		for (size_t pixel = 0; pixel < surfaces.Kinds.size(); pixel++)
		{
			const glm::vec3 sum = firstAveraged[pixel] + secondAveraged[pixel];
			wrong += glm::distance(averaged.Values[pixel], 0.5f * sum) > 1e-4f * glm::length(sum) ? 1 : 0;
		}
		CHECK(wrong == 0);
		CHECK(averaged.Noise < picture.Noise);

		// Turned away from the box the camera sees nothing.
		const PictureSurfaces away = FindPictureSurfaces(*tracer, MeasureCamera(position, position + glm::vec3(0.0f, 0.0f, 1.0f), 70.0f, c_Size), c_Size);
		CHECK(away.Kinds == std::vector<PictureSurface>(away.Kinds.size(), PictureSurface::None));
		// From inside the back wall (its slab z -2.95 to -2.75) toward the room: the slab's faces are met from behind and passed, as
		// the renderer culls them, so the pixels show what stands in the room.
		const PictureSurfaces inside = FindPictureSurfaces(*tracer, MeasureCamera({ 2.0f, 3.0f, -2.85f }, { 2.0f, 3.0f, 0.0f }, 70.0f, c_Size), c_Size);
		size_t inRoom = 0;
		for (size_t pixel = 0; pixel < inside.Kinds.size(); pixel++)
		{
			if (inside.Kinds[pixel] == PictureSurface::None)
				continue;
			inRoom++;
			CAPTURE(pixel);
			CHECK(inside.Points[pixel].Point.z > -2.74f);
		}
		CHECK(inRoom > 150); // The others look out of the box's open front
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A reference picture shows a face from behind only when its material is double-sided")
	{
		constexpr glm::uvec2 c_Size { 8, 8 };
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const bool doubleSided : { false, true })
		{
			CAPTURE(doubleSided);
			Scene scene;
			MaterialProperties properties;
			properties.BaseColor = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
			properties.Metallic = 0.0f;
			properties.DoubleSided = doubleSided;
			AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(properties), glm::vec3(0.0f), "Plane").GetComponent<TransformComponent>().Scale =
				glm::vec3(100.0f);
			std::string error;
			const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
			REQUIRE_MESSAGE(tracer.has_value(), error);
			const SceneCamera below = MeasureCamera({ 0.0f, -2.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, 40.0f, c_Size);
			const PictureSurfaces surfaces = FindPictureSurfaces(*tracer, below, c_Size);
			CHECK(surfaces.Kinds == std::vector<PictureSurface>(64, doubleSided ? PictureSurface::Diffuse : PictureSurface::None));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// Whole sheets, tiny: what Tools/ReferencePictures.py makes of the suite's scenes.
	TEST_CASE("The sheet of open ground shows the sky's light equal in the reference, with GI and without")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// Colored, so that light without GI is right only over the albedo, under a sun it must leave out.
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(0.2f, 0.5f, 0.8f, 1.0f);
		properties.Roughness = 0.9f;
		properties.Metallic = 0.0f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(properties), glm::vec3(0.0f), "Ground").GetComponent<TransformComponent>().Scale =
			glm::vec3(60.0f, 1.0f, 60.0f);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(300.0f, 500.0f, 1000.0f);
		Entity sun = AddSun(scene, glm::normalize(glm::vec3(0.3f, -1.0f, 0.4f)), 10000.0f);
		ReferenceScene pictures;
		pictures.Directory = CreateTemporaryDirectory("ReferencePictureGround");
		pictures.Name = "Ground";
		pictures.Size = { 48, 27 };
		pictures.Paths = 4; // Every path leaves for the sky
		pictures.PreExposure = 1.0f / 256.0f;
		pictures.Camera = MeasureCamera({ 0.0f, 1.5f, 0.0f }, { 0.0f, 0.0f, -2.0f }, 50.0f, pictures.Size);
		const ReferenceDifferences differences = WriteReferencePictures(scene, pictures);
		CHECK(differences.GI.Count == 48 * 27);
		CHECK(differences.GI.MedianRatio > 0.94f); // 1.01
		CHECK(differences.GI.MedianRatio < 1.06f);
		CHECK(differences.GI.Within125 > 0.99f);
		CHECK(differences.GIOff.Count == 48 * 27);
		CHECK(differences.GIOff.MedianRatio > 0.94f); // 1.04
		CHECK(differences.GIOff.MedianRatio < 1.06f);
		CHECK(differences.GIOff.Within125 > 0.99f);
		CHECK(sun.GetComponent<DirectionalLightComponent>().Intensity == 10000.0f); // The scene's sun is back
		CheckPictureFiles(pictures);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Cornell box's sheet shows its light with GI and next to none without")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		ReferenceScene pictures;
		pictures.Directory = CreateTemporaryDirectory("ReferencePictureCornell");
		pictures.Name = "Cornell";
		pictures.Size = { 48, 27 };
		pictures.Paths = 64;
		pictures.Camera = CornellCamera(48.0f / 27.0f);
		const ReferenceDifferences differences = WriteReferencePictures(scene, pictures);
		CHECK(differences.GI.Count > 1200);
		CHECK(differences.GI.Count < 48 * 27); // The panel is no light arriving on a surface
		CHECK(differences.GI.MedianRatio > 0.75f);
		CHECK(differences.GI.MedianRatio < 1.33f);
		CHECK(differences.GIOff.MedianRatio < 0.01f);
		CheckPictureFiles(pictures);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
