#pragma once

#include <Strata/Renderer/Renderer.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	// How far one picture of a view lies from another in its light (viewport.comparePathTraced: the normal picture from the path-traced
	// one). It compares luminance in nits as the renderer has it, before exposure and tone mapping, which would hide what is burned out
	// or black. No GPU, any thread.
	namespace PictureComparison
	{

		// The light of a picture, row by row from the top.
		struct Light
		{
			glm::uvec2 Size = { 0, 0 };
			std::vector<glm::vec3> Nits;
		};
		// The light of an RGBA16_FLOAT image read back, which holds it times `preExposure`. Values that are no number count as black.
		// Nullopt (with an error) for another format, an image without its pixels and a pre-exposure that is not positive.
		std::optional<Light> ReadLight(const ReadbackImage& image, float preExposure, std::string* outError = nullptr);
		// Adds a share of `light` to `sum`, which takes its size when it is empty: how pictures of one view are averaged. False (nothing
		// added) when the sizes differ.
		bool AddLight(Light& sum, const Light& light, float share);

		// Pixels are compared alone, and in areas of this many pixels a side: grain and the way edges are smoothed stay in a pixel, light
		// that is wrong fills areas.
		constexpr uint32_t c_AreaPixels = 8;

		// Colors of the difference picture (display values, 0 to 1).
		struct DifferenceColors
		{
			glm::vec3 Same = glm::vec3(0.12f);
			glm::vec3 Darker = { 0.30f, 0.56f, 0.88f };
			glm::vec3 Brighter = { 0.90f, 0.33f, 0.29f };
		};

		struct Area
		{
			glm::uvec2 Center = { 0, 0 }; // In pixels from the top left
			float Nits = 0.0f;
			float ReferenceNits = 0.0f;
			float Stops = 0.0f;
		};

		struct Result
		{
			// The most light an area counts with in everything below (Compare), 0 when there is no limit, and the share of the areas
			// that have more in one of the pictures.
			float BrightLimitNits = 0.0f;
			float BrightShare = 0.0f;
			float MeanNits = 0.0f;
			float ReferenceMeanNits = 0.0f;
			// The light of the whole picture over the reference's, less 1: above 0 it is too bright. And of each color.
			float Bias = 0.0f;
			glm::vec3 ColorBias = glm::vec3(0.0f);
			// The root of the mean square of each pixel's (each area's) relative difference.
			float PixelError = 0.0f;
			float AreaError = 0.0f;
			// Of the areas' differences in stops, whichever way they go.
			float MedianStops = 0.0f;
			float P95Stops = 0.0f;
			float BeyondRange = 0.0f; // The share of the areas further apart than `rangeStops`: the difference picture shows them alike
			Area Furthest; // The area that lies furthest off
			ReadbackImage Difference; // RGBA8: DifferenceColors::Same where both are alike, else colored by how many stops they are apart
		};

		// `picture` against `reference`, of one size. `rangeStops` (above 0): the difference that has its full color. What is darker than a
		// hundredth of the reference's mean counts little: a share of nothing says nothing. Neither does a light source the camera looks
		// into decide everything: the sun's disk is a hundred thousand times as bright as what it lights, so a few of its pixels would
		// outweigh the rest of the picture. Light therefore counts up to c_BrightFactor times what all but c_BrightShare of the reference's
		// areas stay below. Nullopt (with an error) for sizes that differ or are empty.
		constexpr double c_BrightShare = 0.02;
		constexpr double c_BrightFactor = 16.0;
		std::optional<Result> Compare(const Light& picture, const Light& reference, float rangeStops, const DifferenceColors& colors, std::string* outError = nullptr);

	}

}
