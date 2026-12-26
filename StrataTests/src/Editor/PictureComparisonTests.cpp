#include <doctest/doctest.h>

#include "Editor/PictureComparison.h"

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>

using namespace Strata;

namespace
{

	PictureComparison::Light MakeLight(const glm::uvec2& size, const glm::vec3& nits)
	{
		PictureComparison::Light light;
		light.Size = size;
		light.Nits.assign(static_cast<size_t>(size.x) * size.y, nits);
		return light;
	}

	glm::ivec3 GetPixel(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		const uint8_t* pixel = image.Pixels.data() + (static_cast<size_t>(y) * image.Width + x) * 4;
		return { pixel[0], pixel[1], pixel[2] };
	}

}

// How far two pictures' light lies apart (Editor/PictureComparison.h), which viewport.comparePathTraced answers with.
TEST_SUITE("Editor.Viewport")
{
	TEST_CASE("Two pictures alike are no stop apart, and one with twice the light in a half is, there")
	{
		const PictureComparison::DifferenceColors colors { .Same = glm::vec3(0.0f), .Darker = glm::vec3(0.0f, 0.0f, 1.0f), .Brighter = glm::vec3(1.0f, 0.0f, 0.0f) };
		const PictureComparison::Light reference = MakeLight({ 32, 16 }, glm::vec3(10.0f, 20.0f, 30.0f));
		const std::optional<PictureComparison::Result> same = PictureComparison::Compare(reference, reference, 1.0f, colors);
		REQUIRE(same);
		CHECK(same->Bias == 0.0f);
		CHECK(same->ColorBias == glm::vec3(0.0f));
		CHECK(same->PixelError == 0.0f);
		CHECK(same->AreaError == 0.0f);
		CHECK(same->MedianStops == 0.0f);
		CHECK(same->P95Stops == 0.0f);
		CHECK(same->MeanNits == doctest::Approx(0.2126f * 10.0f + 0.7152f * 20.0f + 0.0722f * 30.0f));
		CHECK(same->Difference.Width == 32);
		CHECK(same->Difference.Height == 16);
		CHECK(GetPixel(same->Difference, 5, 5) == glm::ivec3(0));

		// The right half twice as bright.
		PictureComparison::Light picture = reference;
		for (uint32_t y = 0; y < 16; y++)
		{
			for (uint32_t x = 16; x < 32; x++)
				picture.Nits[y * 32 + x] = glm::vec3(20.0f, 40.0f, 60.0f);
		}
		const std::optional<PictureComparison::Result> twice = PictureComparison::Compare(picture, reference, 1.0f, colors);
		REQUIRE(twice);
		CHECK(twice->Bias == doctest::Approx(0.5f));
		for (int channel = 0; channel < 3; channel++)
			CHECK(twice->ColorBias[channel] == doctest::Approx(0.5f));
		CHECK(twice->BeyondRange < 0.1f);
		CHECK(twice->AreaError == doctest::Approx(std::sqrt(0.5f)).epsilon(0.001));
		CHECK(twice->PixelError == doctest::Approx(std::sqrt(0.5f)).epsilon(0.001));
		CHECK(twice->P95Stops == doctest::Approx(1.0f).epsilon(0.02));
		CHECK(twice->Furthest.Center.x >= 16);
		CHECK(twice->Furthest.Nits == doctest::Approx(2.0f * twice->Furthest.ReferenceNits));
		CHECK(twice->Furthest.Stops == doctest::Approx(1.0f).epsilon(0.02));
		CHECK(GetPixel(twice->Difference, 5, 5) == glm::ivec3(0));
		CHECK(GetPixel(twice->Difference, 20, 5).r > 245);
		CHECK(GetPixel(twice->Difference, 20, 5).b == 0);

		// The other way about it is too dark, in the other color; a wider range pales it.
		const std::optional<PictureComparison::Result> half = PictureComparison::Compare(reference, picture, 2.0f, colors);
		REQUIRE(half);
		CHECK(half->Bias == doctest::Approx(-1.0f / 3.0f));
		CHECK(half->Furthest.Stops == doctest::Approx(-1.0f).epsilon(0.02));
		CHECK(GetPixel(half->Difference, 20, 5).b == doctest::Approx(127).epsilon(0.03));
		CHECK(GetPixel(half->Difference, 20, 5).r == 0);
	}

	TEST_CASE("A color's own error, areas cut off at the edges and the median are what they are by hand")
	{
		// Red alone half as much again: 10 of 30.
		const PictureComparison::Light reference = MakeLight({ 9, 5 }, glm::vec3(20.0f, 20.0f, 20.0f));
		const std::optional<PictureComparison::Result> red = PictureComparison::Compare(MakeLight({ 9, 5 }, glm::vec3(30.0f, 20.0f, 20.0f)), reference, 1.0f, {});
		REQUIRE(red);
		CHECK(red->ColorBias.r == doctest::Approx(0.5f));
		CHECK(red->ColorBias.g == 0.0f);
		CHECK(red->ColorBias.b == 0.0f);
		CHECK(red->Bias == doctest::Approx(0.5f * 0.2126f));

		// Two areas of 8 x 5 and 1 x 5 pixels: the narrow one counts by its own pixels, and by its share of the picture.
		PictureComparison::Light edge = reference;
		for (uint32_t y = 0; y < 5; y++)
			edge.Nits[y * 9 + 8] = glm::vec3(40.0f);
		const std::optional<PictureComparison::Result> narrow = PictureComparison::Compare(edge, reference, 0.5f, {});
		REQUIRE(narrow);
		CHECK(narrow->Furthest.Center == glm::uvec2(8, 2));
		CHECK(narrow->Furthest.Nits == doctest::Approx(40.0f));
		CHECK(narrow->Furthest.ReferenceNits == doctest::Approx(20.0f));
		CHECK(narrow->Bias == doctest::Approx(1.0f / 9.0f));
		CHECK(narrow->BeyondRange == doctest::Approx(0.5f));

		// Three of four areas a stop too bright.
		const PictureComparison::Light four = MakeLight({ 32, 8 }, glm::vec3(20.0f));
		PictureComparison::Light three = four;
		for (uint32_t y = 0; y < 8; y++)
		{
			for (uint32_t x = 8; x < 32; x++)
				three.Nits[y * 32 + x] = glm::vec3(40.0f);
		}
		const std::optional<PictureComparison::Result> most = PictureComparison::Compare(three, four, 1.0f, {});
		REQUIRE(most);
		CHECK(most->MedianStops == doctest::Approx(1.0f).epsilon(0.02));
	}

	TEST_CASE("The sun in view does not hide what is wrong with the rest of the picture, nor stand for it")
	{
		// 8000 nits everywhere and a few pixels of the sun's disk.
		constexpr float c_Sun = 1.0e9f;
		const glm::uvec2 size(320, 180);
		const PictureComparison::Light reference = [&]()
		{
			PictureComparison::Light light = MakeLight(size, glm::vec3(8000.0f));
			for (uint32_t pixel = 0; pixel < 5; pixel++)
				light.Nits[50 * 320 + 100 + pixel] = glm::vec3(c_Sun);
			return light;
		}();
		PictureComparison::Light half = reference;
		for (glm::vec3& nits : half.Nits)
			nits *= nits.g < c_Sun ? 0.5f : 1.0f;
		const std::optional<PictureComparison::Result> dark = PictureComparison::Compare(half, reference, 1.0f, {});
		REQUIRE(dark);
		CHECK(std::abs(dark->Bias + 0.5f) < 0.02f);
		CHECK(std::abs(dark->ColorBias.g + 0.5f) < 0.02f);
		CHECK(dark->BrightLimitNits == doctest::Approx(16.0f * 8000.0f));
		CHECK(dark->BrightShare == doctest::Approx(1.0f / 920.0f).epsilon(0.01)); // One of 40 x 23 areas
		CHECK(dark->MeanNits < 5000.0f);
		CHECK(dark->Furthest.Stops == doctest::Approx(-1.0f).epsilon(0.03));

		// The same light, and an edge of the disk that lies a pixel further out: nothing is wrong.
		PictureComparison::Light larger = reference;
		larger.Nits[50 * 320 + 99] = glm::vec3(c_Sun);
		const std::optional<PictureComparison::Result> same = PictureComparison::Compare(larger, reference, 1.0f, {});
		REQUIRE(same);
		CHECK(std::abs(same->Bias) < 0.001f);
		CHECK(same->AreaError < 0.001f);
		CHECK(same->MedianStops == 0.0f);
		CHECK(same->P95Stops == 0.0f);

		// A lamp that lights a twentieth of a dark picture is no such source: half its light is half the light.
		PictureComparison::Light night = MakeLight(size, glm::vec3(0.001f));
		for (uint32_t y = 0; y < 48; y++)
		{
			for (uint32_t x = 0; x < 64; x++)
				night.Nits[y * 320 + x] = glm::vec3(10.0f);
		}
		PictureComparison::Light dimmer = night;
		for (glm::vec3& nits : dimmer.Nits)
			nits *= 0.5f;
		const std::optional<PictureComparison::Result> lamp = PictureComparison::Compare(dimmer, night, 1.0f, {});
		REQUIRE(lamp);
		CHECK(std::abs(lamp->Bias + 0.5f) < 0.001f);
		CHECK(lamp->BrightShare == 0.0f);
	}

	TEST_CASE("Pictures of one view are averaged evenly, whatever their light")
	{
		PictureComparison::Light sum;
		CHECK(PictureComparison::AddLight(sum, MakeLight({ 4, 2 }, glm::vec3(1.0e6f)), 0.25f));
		for (int frame = 0; frame < 3; frame++)
			CHECK(PictureComparison::AddLight(sum, MakeLight({ 4, 2 }, glm::vec3(0.0f)), 0.25f));
		CHECK(sum.Size == glm::uvec2(4, 2));
		CHECK(sum.Nits[7] == glm::vec3(2.5e5f));
		CHECK_FALSE(PictureComparison::AddLight(sum, MakeLight({ 2, 4 }, glm::vec3(1.0f)), 0.25f));
		CHECK(sum.Nits[0] == glm::vec3(2.5e5f));
	}

	TEST_CASE("Grain is a difference of pixels, not of areas, and black says nothing")
	{
		const PictureComparison::Light reference = MakeLight({ 64, 64 }, glm::vec3(10.0f));
		PictureComparison::Light grain = reference;
		for (size_t pixel = 0; pixel < grain.Nits.size(); pixel++)
			grain.Nits[pixel] = glm::vec3((pixel + pixel / 64) % 2 == 0 ? 5.0f : 15.0f);
		const std::optional<PictureComparison::Result> grainy = PictureComparison::Compare(grain, reference, 1.0f, {});
		REQUIRE(grainy);
		CHECK(grainy->PixelError == doctest::Approx(0.5f).epsilon(0.001));
		CHECK(grainy->AreaError < 1.0e-5f);
		CHECK(std::abs(grainy->Bias) < 1.0e-5f);

		// Two black pictures are alike; light where the reference has none is finite, and what is a thousandth of the mean counts for little.
		const PictureComparison::Light black = MakeLight({ 9, 5 }, glm::vec3(0.0f));
		const std::optional<PictureComparison::Result> nothing = PictureComparison::Compare(black, black, 1.0f, {});
		REQUIRE(nothing);
		CHECK(nothing->Bias == 0.0f);
		CHECK(nothing->AreaError == 0.0f);
		const std::optional<PictureComparison::Result> lit = PictureComparison::Compare(MakeLight({ 9, 5 }, glm::vec3(1.0f)), black, 1.0f, {});
		REQUIRE(lit);
		CHECK(std::isfinite(lit->Bias));
		CHECK(lit->Bias > 1.0f);
		CHECK(std::isfinite(lit->Furthest.Stops));
		PictureComparison::Light dim = reference;
		PictureComparison::Light dimmer = reference;
		dim.Nits[0] = glm::vec3(0.01f);
		dimmer.Nits[0] = glm::vec3(0.0f);
		const std::optional<PictureComparison::Result> dark = PictureComparison::Compare(dim, dimmer, 1.0f, { .Same = glm::vec3(0.0f) });
		REQUIRE(dark);
		CHECK(GetPixel(dark->Difference, 0, 0).r < 40);
	}

	TEST_CASE("Pictures that cannot be compared say why, and light is read without its pre-exposure")
	{
		std::string error;
		CHECK_FALSE(PictureComparison::Compare(MakeLight({ 4, 4 }, glm::vec3(1.0f)), MakeLight({ 4, 5 }, glm::vec3(1.0f)), 1.0f, {}, &error));
		CHECK(error.find("4x4") != std::string::npos);
		CHECK_FALSE(PictureComparison::Compare({}, {}, 1.0f, {}, &error));

		ReadbackImage image;
		image.Width = 2;
		image.Height = 1;
		image.Format = nvrhi::Format::RGBA16_FLOAT;
		image.BytesPerPixel = 8;
		const uint16_t halves[8] = { glm::packHalf1x16(2.0f), glm::packHalf1x16(4.0f), glm::packHalf1x16(-1.0f), glm::packHalf1x16(1.0f),
			glm::packHalf1x16(std::numeric_limits<float>::quiet_NaN()), glm::packHalf1x16(std::numeric_limits<float>::infinity()), 0, 0 };
		image.Pixels.resize(sizeof(halves));
		std::memcpy(image.Pixels.data(), halves, sizeof(halves));
		const std::optional<PictureComparison::Light> light = PictureComparison::ReadLight(image, 0.5f, &error);
		REQUIRE(light);
		CHECK(light->Size == glm::uvec2(2, 1));
		CHECK(light->Nits[0] == glm::vec3(4.0f, 8.0f, 0.0f));
		CHECK(light->Nits[1] == glm::vec3(0.0f));
		CHECK_FALSE(PictureComparison::ReadLight(image, 0.0f, &error));
		CHECK(error.find("pre-exposure") != std::string::npos);
		image.Pixels.pop_back();
		CHECK_FALSE(PictureComparison::ReadLight(image, 1.0f, &error));
		image.Pixels.push_back(0);
		image.Format = nvrhi::Format::RGBA8_UNORM;
		CHECK_FALSE(PictureComparison::ReadLight(image, 1.0f, &error));
	}
}
