#include "Renderer/FlickerMetrics.h"

#include "Strata/Math/Math.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

// The wave's flicker meter (Renderer/FlickerMetrics.h) on synthetic frames: a camera looking along -Z at surfaces whose depth,
// normal and value the case chooses per pixel.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 128;
	constexpr float c_FieldOfView = 60.0f;

	struct SurfacePoint
	{
		float Depth = 10.0f;                         // Along the view; 0: nothing drawn
		glm::vec3 Normal = glm::vec3(0.0f, 0.0f, 1.0f); // World space
	};

	// A frame of a camera at `camera` looking along -Z, its pixels' surfaces from `surfaceAt` and values from `valueAt` (of the
	// pixel's world point).
	FlickerFrame MakeFrame(const glm::dvec3& camera, const std::function<SurfacePoint(uint32_t, uint32_t)>& surfaceAt,
		const std::function<float(const glm::dvec3&, uint32_t, uint32_t)>& valueAt)
	{
		FlickerFrame frame;
		frame.Width = c_Size;
		frame.Height = c_Size;
		frame.CameraPosition = camera;
		frame.CameraForward = glm::vec3(0.0f, 0.0f, -1.0f);
		frame.ViewProjection = Math::PerspectiveReverseZ(glm::radians(c_FieldOfView), 1.0f, 0.1f, 1000.0f); // The view has no rotation
		const float tangent = std::tan(glm::radians(c_FieldOfView) * 0.5f);
		const size_t pixels = static_cast<size_t>(c_Size) * c_Size;
		frame.Value.resize(pixels);
		frame.ViewDepth.resize(pixels);
		frame.Normal.resize(pixels);
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
			{
				const size_t pixel = static_cast<size_t>(y) * c_Size + x;
				const SurfacePoint surface = surfaceAt(x, y);
				const double ndcX = 2.0 * (x + 0.5) / c_Size - 1.0;
				const double ndcY = 1.0 - 2.0 * (y + 0.5) / c_Size;
				const glm::dvec3 point = camera + static_cast<double>(surface.Depth) * glm::dvec3(ndcX * tangent, ndcY * tangent, -1.0);
				frame.ViewDepth[pixel] = surface.Depth;
				frame.Normal[pixel] = surface.Normal;
				frame.Value[pixel] = valueAt(point, x, y);
			}
		}
		return frame;
	}

	SurfacePoint Plane(uint32_t, uint32_t)
	{
		return SurfacePoint {};
	}

	// The world size of a pixel on the plane 10 m in front of the camera.
	double PixelMeters()
	{
		return 2.0 * 10.0 * std::tan(glm::radians(static_cast<double>(c_FieldOfView)) * 0.5) / c_Size;
	}

	FlickerFrame ConstantFrame(float value, const std::function<SurfacePoint(uint32_t, uint32_t)>& surfaceAt = Plane)
	{
		return MakeFrame(glm::dvec3(0.0, 0.0, 10.0), surfaceAt, [value](const glm::dvec3&, uint32_t, uint32_t) { return value; });
	}

	constexpr size_t c_InteriorPixels = static_cast<size_t>(c_Size - 4) * (c_Size - 4);

}

TEST_SUITE("Renderer.FlickerMetrics")
{
	TEST_CASE("A steady drift scores zero")
	{
		// A plane's values change linearly over it and in time, while the camera strafes 3.4 pixels a frame: what each world
		// point shows changes steadily, which is the view's real change, not flicker.
		std::vector<FlickerFrame> frames;
		for (int t = 0; t < 3; t++)
		{
			const glm::dvec3 camera(3.4 * PixelMeters() * t, 0.0, 10.0);
			frames.push_back(MakeFrame(camera, Plane, [t](const glm::dvec3& point, uint32_t, uint32_t)
			{
				return static_cast<float>(1.0 + 0.02 * point.x + 0.01 * point.y + 2.0 * t * 0.01);
			}));
		}
		const FlickerResult result = MeasureFlicker(frames[0], frames[1], frames[2]);
		CAPTURE(result.Mean);
		CAPTURE(result.Blocks);
		CHECK(result.MeasuredShare > 0.8);
		CHECK(result.Blocks < 1e-6);
		CHECK(result.Mean < 1e-5);
		CHECK(result.Frames == 1u);
	}

	TEST_CASE("An alternating value scores its amplitude")
	{
		const FlickerResult result = MeasureFlicker(ConstantFrame(1.0f), ConstantFrame(1.1f), ConstantFrame(1.0f));
		const double expected = 0.2 / (3.1 / 3.0);
		CHECK(result.Mean == doctest::Approx(expected).epsilon(1e-6));
		CHECK(result.P99 == doctest::Approx(expected).epsilon(1e-6));
		CHECK(result.Blocks == doctest::Approx(expected).epsilon(1e-6));
		CHECK(result.BlocksP99 == doctest::Approx(expected).epsilon(1e-6));
		CHECK(result.MeasuredShare == doctest::Approx(static_cast<double>(c_InteriorPixels) / (c_Size * c_Size)));
	}

	TEST_CASE("Depth and normal edges are left out")
	{
		// A still camera: every interior pixel of a plane is measured. A step in depth, or a crease in the normal, at the middle
		// column leaves out the pixels whose four texels straddle it (one or two columns) and no others.
		const FlickerResult flat = MeasureFlicker(ConstantFrame(1.0f), ConstantFrame(1.0f), ConstantFrame(1.0f));
		CHECK(flat.MeasuredShare == doctest::Approx(static_cast<double>(c_InteriorPixels) / (c_Size * c_Size)));
		const auto step = [](uint32_t x, uint32_t) { return SurfacePoint { x < c_Size / 2 ? 10.0f : 20.0f, glm::vec3(0.0f, 0.0f, 1.0f) }; };
		const auto crease = [](uint32_t x, uint32_t)
		{
			return SurfacePoint { 10.0f, x < c_Size / 2 ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::normalize(glm::vec3(0.5f, 0.0f, 0.866f)) };
		};
		for (const auto& surface : { std::function<SurfacePoint(uint32_t, uint32_t)>(step), std::function<SurfacePoint(uint32_t, uint32_t)>(crease) })
		{
			const FlickerResult result = MeasureFlicker(ConstantFrame(1.0f, surface), ConstantFrame(1.0f, surface), ConstantFrame(1.0f, surface));
			const double leftOut = (flat.MeasuredShare - result.MeasuredShare) * (c_Size * c_Size);
			CAPTURE(leftOut);
			CHECK(leftOut >= (c_Size - 4) - 0.5);
			CHECK(leftOut <= 2.0 * (c_Size - 4) + 0.5);
		}
	}

	TEST_CASE("A block of half its pixels measured is left out")
	{
		// The block from (32, 32) alternates; the newest frame draws only `drawn` of its 1,024 pixels. With half of them the
		// block does not count (every other block is steady: Blocks 0), with one more it does (one block of 16 alternates).
		const auto inBlock = [](uint32_t x, uint32_t y) { return x >= 32 && x < 64 && y >= 32 && y < 64; };
		const auto alternating = [&inBlock](float value)
		{
			return MakeFrame(glm::dvec3(0.0, 0.0, 10.0), Plane, [&inBlock, value](const glm::dvec3&, uint32_t x, uint32_t y) { return inBlock(x, y) ? value : 1.0f; });
		};
		const double amplitude = 0.2 / (3.1 / 3.0);
		for (const uint32_t drawn : { 512u, 513u })
		{
			CAPTURE(drawn);
			FlickerFrame newest = alternating(1.0f);
			uint32_t left = 1024 - drawn;
			for (uint32_t y = 32; y < 64 && left > 0; y++)
			{
				for (uint32_t x = 32; x < 64 && left > 0; x++, left--)
					newest.ViewDepth[static_cast<size_t>(y) * c_Size + x] = 0.0f;
			}
			const FlickerResult result = MeasureFlicker(alternating(1.0f), alternating(1.1f), newest);
			if (drawn == 512u)
				CHECK(result.Blocks < 1e-5);
			else
				CHECK(result.Blocks == doctest::Approx(amplitude / 16.0).epsilon(1e-3));
		}
	}

	TEST_CASE("The reprojection follows the camera")
	{
		// A plane textured by its world position, a camera moving 3 pixels a frame: every point keeps its value.
		const auto texture = [](const glm::dvec3& point, uint32_t, uint32_t)
		{
			return static_cast<float>(1.0 + 0.5 * std::sin(point.x * 3.0) * std::cos(point.y * 2.0));
		};
		std::vector<FlickerFrame> frames;
		for (int t = 0; t < 3; t++)
			frames.push_back(MakeFrame(glm::dvec3(3.0 * PixelMeters() * t, 0.0, 10.0), Plane, texture));
		const FlickerResult result = MeasureFlicker(frames[0], frames[1], frames[2]);
		CAPTURE(result.Mean);
		CHECK(result.MeasuredShare > 0.8);
		CHECK(result.Mean < 1e-4);
		// The same frames read as if the camera stood still measure the texture's change instead.
		for (FlickerFrame& frame : frames)
			frame.CameraPosition = glm::dvec3(0.0, 0.0, 10.0);
		CHECK(MeasureFlicker(frames[0], frames[1], frames[2]).Mean > 1e-2);
	}

	TEST_CASE("A sequence keeps three frames")
	{
		std::vector<FlickerFrame> frames;
		for (int t = 0; t < 6; t++)
		{
			frames.push_back(MakeFrame(glm::dvec3(2.5 * PixelMeters() * t, 0.0, 10.0), Plane, [t](const glm::dvec3& point, uint32_t, uint32_t)
			{
				return static_cast<float>(1.0 + 0.3 * std::sin(point.x * 2.0 + t * t * 0.1));
			}));
		}
		FlickerSequence sequence(2);
		for (const FlickerFrame& frame : frames)
			sequence.Add(frame);
		FlickerResult sum;
		for (size_t last = 2; last < frames.size(); last++)
		{
			const FlickerResult triple = MeasureFlicker(frames[last - 2], frames[last - 1], frames[last]);
			sum.Mean += triple.Mean;
			sum.P99 += triple.P99;
			sum.Blocks += triple.Blocks;
			sum.BlocksP99 += triple.BlocksP99;
			sum.MeasuredShare += triple.MeasuredShare;
		}
		const FlickerResult result = sequence.GetResult();
		CHECK(result.Frames == 4u);
		CHECK(result.Mean == sum.Mean / 4.0);
		CHECK(result.P99 == sum.P99 / 4.0);
		CHECK(result.Blocks == sum.Blocks / 4.0);
		CHECK(result.BlocksP99 == sum.BlocksP99 / 4.0);
		CHECK(result.MeasuredShare == sum.MeasuredShare / 4.0);
		CHECK(result.Mean > 0.0);
	}

	TEST_CASE("A display frame decodes sRGB")
	{
		const auto curve = [](double encoded) { return encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4); };
		CHECK(GetDisplayLuminance(0, 0, 0) == 0.0f);
		CHECK(std::abs(GetDisplayLuminance(128, 128, 128) - curve(128.0 / 255.0)) < 1e-6);
		CHECK(std::abs(GetDisplayLuminance(255, 255, 255) - 1.0) < 1e-6);
		// Rec. 709's weights of the decoded channels.
		CHECK(std::abs(GetDisplayLuminance(255, 0, 0) - 0.2126) < 1e-6);
		CHECK(std::abs(GetDisplayLuminance(0, 128, 0) - 0.7152 * curve(128.0 / 255.0)) < 1e-6);
	}

	TEST_CASE("Presented frames measure each material by itself")
	{
		// Three things side by side before a still camera: one stands still, one brightens evenly, one has a block of 8x8 pixels that is lit
		// in every other frame.
		constexpr uint32_t c_Still = 7;
		constexpr uint32_t c_Rising = 8;
		constexpr uint32_t c_Jumping = 9;
		constexpr int c_Frames = 9;
		PresentedFrames frames;
		for (int index = 0; index < c_Frames; index++)
		{
			FlickerFrame frame = ConstantFrame(100.0f);
			frame.EntityIDs.resize(frame.Value.size());
			for (uint32_t y = 0; y < c_Size; y++)
			{
				for (uint32_t x = 0; x < c_Size; x++)
				{
					const size_t pixel = static_cast<size_t>(y) * c_Size + x;
					frame.EntityIDs[pixel] = x < 40 ? c_Still : x < 80 ? c_Rising : c_Jumping;
					if (frame.EntityIDs[pixel] == c_Rising)
						frame.Value[pixel] += static_cast<float>(index);
					else if (x >= 96 && x < 104 && y >= 32 && y < 40 && index % 2 == 1)
						frame.Value[pixel] += 12.0f;
				}
			}
			frames.Add(std::move(frame));
		}
		const SurfaceSteadiness still = frames.Measure({ c_Still });
		CHECK(still.Pixels == 40u * c_Size);
		CHECK(still.MeanRange == 0.0);
		CHECK(still.LargestBlock == 0.0);
		CHECK(still.MeanSecondDifference == 0.0);
		const SurfaceSteadiness rising = frames.Measure({ c_Rising });
		CHECK(rising.MeanRange == doctest::Approx(c_Frames - 1));
		CHECK(rising.P99Range == doctest::Approx(c_Frames - 1));
		CHECK(rising.LargestBlock == doctest::Approx(c_Frames - 1));
		CHECK(rising.MeanSecondDifference == doctest::Approx(0.0));
		const SurfaceSteadiness jumping = frames.Measure({ c_Jumping });
		const double lit = 64.0 / (48.0 * c_Size); // The block's share of the thing
		CHECK(jumping.LargestBlock == doctest::Approx(12.0));
		CHECK(jumping.MeanRange == doctest::Approx(12.0 * lit));
		CHECK(jumping.MeanSecondDifference == doctest::Approx(24.0 * lit));
		CHECK(rising.P99BlockJump == doctest::Approx(0.0));
		CHECK(frames.Measure({ c_Still, c_Jumping }).Pixels == 88u * c_Size);
		CHECK(frames.Measure({ 5u }).Pixels == 0u);
	}

	TEST_CASE("Presented frames find a patch that jumps along another thing's outline")
	{
		// The wall begins at x = 58 and flickers in the eight pixels from 60 on: no block of a grid of eight shows it whole.
		constexpr uint32_t c_Crate = 5;
		constexpr uint32_t c_Wall = 6;
		PresentedFrames frames;
		for (int index = 0; index < 9; index++)
		{
			FlickerFrame frame = ConstantFrame(100.0f);
			frame.EntityIDs.resize(frame.Value.size());
			for (uint32_t y = 0; y < c_Size; y++)
			{
				for (uint32_t x = 0; x < c_Size; x++)
				{
					const size_t pixel = static_cast<size_t>(y) * c_Size + x;
					frame.EntityIDs[pixel] = x < 58 ? c_Crate : c_Wall;
					if (x >= 60 && x < 68 && y >= 36 && y < 44 && index % 2 == 1)
						frame.Value[pixel] += 12.0f;
				}
			}
			frames.Add(std::move(frame));
		}
		CHECK(frames.Measure({ c_Wall }).LargestBlock == doctest::Approx(12.0));
		CHECK(frames.Measure({ c_Crate }).LargestBlock == 0.0);
	}

	TEST_CASE("Presented frames leave out what another thing covers or stands beside")
	{
		constexpr uint32_t c_Wall = 3;
		constexpr uint32_t c_Lamp = 4;
		// A still view: a lamp ten codes brighter is before a part of the wall in one frame of nine.
		PresentedFrames still;
		for (int index = 0; index < 9; index++)
		{
			FlickerFrame frame = ConstantFrame(100.0f);
			frame.EntityIDs.assign(frame.Value.size(), c_Wall);
			for (uint32_t y = 0; y < c_Size && index == 4; y++)
			{
				for (uint32_t x = 32; x < 48; x++)
				{
					frame.EntityIDs[static_cast<size_t>(y) * c_Size + x] = c_Lamp;
					frame.Value[static_cast<size_t>(y) * c_Size + x] = 110.0f;
				}
			}
			still.Add(std::move(frame));
		}
		const SurfaceSteadiness wall = still.Measure({ c_Wall });
		CHECK(wall.Pixels == (c_Size - 16u) * c_Size);
		CHECK(wall.P99Range == 0.0);
		CHECK(wall.LargestBlock == 0.0);
		CHECK(wall.P99BlockJump == 0.0);
		CHECK(still.Measure({ c_Lamp }).Pixels == 0u);

		// A moving one: the plane's right half blinks, and is another entity.
		PresentedFrames moving;
		for (int index = 0; index < 6; index++)
		{
			const glm::dvec3 camera(3.4 * PixelMeters() * index, 0.0, 10.0);
			FlickerFrame frame = MakeFrame(camera, Plane, [&](const glm::dvec3& point, uint32_t, uint32_t)
			{
				return point.x > 0.0 && index % 2 == 1 ? 104.0f : 100.0f;
			});
			// Which half a pixel shows: the plane again, its places as values.
			const FlickerFrame places = MakeFrame(camera, Plane, [](const glm::dvec3& point, uint32_t, uint32_t) { return static_cast<float>(point.x); });
			frame.EntityIDs.resize(frame.Value.size());
			for (size_t pixel = 0; pixel < places.Value.size(); pixel++)
				frame.EntityIDs[pixel] = places.Value[pixel] > 0.0f ? c_Lamp : c_Wall;
			moving.Add(std::move(frame));
		}
		CHECK(moving.Measure({ c_Wall }).Pixels > 1000u);
		CHECK(moving.Measure({ c_Wall }).MeanRange < 0.05); // Of its last column alone, whose texels in the earlier frames are both things'
		CHECK(moving.Measure({ c_Wall }).P99BlockJump < 1.0);
		CHECK(moving.Measure({ c_Lamp }).MeanRange > 3.9);
		CHECK(moving.Measure({ c_Lamp }).P99BlockJump == doctest::Approx(8.0).epsilon(0.01));
	}

	TEST_CASE("Presented frames follow the surface under a camera that moves")
	{
		// A gradient on a plane passes by at 3.4 pixels a frame: each place keeps its value. With what lights every second frame it does not.
		const auto measure = [](float blinking)
		{
			PresentedFrames frames;
			for (int index = 0; index < 6; index++)
			{
				const glm::dvec3 camera(3.4 * PixelMeters() * index, 0.0, 10.0);
				FlickerFrame frame = MakeFrame(camera, Plane, [&](const glm::dvec3& point, uint32_t, uint32_t)
				{
					return static_cast<float>(100.0 + 5.0 * point.x) + (index % 2 == 1 ? blinking : 0.0f);
				});
				frame.EntityIDs.assign(frame.Value.size(), 3u);
				frames.Add(std::move(frame));
			}
			return frames.Measure({ 3u });
		};
		const SurfaceSteadiness steady = measure(0.0f);
		CHECK(steady.Pixels > c_InteriorPixels * 8 / 10);
		CHECK(steady.P99Range < 0.01);
		CHECK(steady.MeanSecondDifference < 0.01);
		const SurfaceSteadiness blinking = measure(4.0f);
		CHECK(blinking.MeanRange == doctest::Approx(4.0).epsilon(0.01));
		CHECK(blinking.MeanSecondDifference == doctest::Approx(8.0).epsilon(0.01));
		CHECK(steady.P99BlockJump < 0.01);
		CHECK(blinking.P99BlockJump == doctest::Approx(8.0).epsilon(0.01));
	}
}
