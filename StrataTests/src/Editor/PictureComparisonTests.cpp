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

		// The right half twice as bright, red alone a little more.
		PictureComparison::Light picture = reference;
		for (uint32_t y = 0; y < 16; y++)
		{
			for (uint32_t x = 16; x < 32; x++)
				picture.Nits[y * 32 + x] = glm::vec3(20.0f, 40.0f, 60.0f);
		}
		const std::optional<PictureComparison::Result> twice = PictureComparison::Compare(picture, reference, 1.0f, colors);
		REQUIRE(twice);
		CHECK(twice->Bias == doctest::Approx(0.5f));
		CHECK(twice->ColorBias.b == doctest::Approx(0.5f));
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
