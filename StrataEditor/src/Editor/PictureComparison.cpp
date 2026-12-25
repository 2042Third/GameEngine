#include "Editor/PictureComparison.h"

#include <glm/gtc/packing.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

namespace Strata
{

	namespace
	{

		// The share of the reference's mean luminance that is added to both sides of a ratio.
		constexpr double c_FloorShare = 0.01;

		void SetError(std::string* outError, std::string error)
		{
			if (outError)
				*outError = std::move(error);
		}

		// Of linear Rec. 709 colors.
		double GetLuminance(const glm::dvec3& color)
		{
			return glm::dot(color, glm::dvec3(0.2126, 0.7152, 0.0722));
		}

		uint8_t ToByte(float value)
		{
			return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
		}

		// Of sorted values.
		double GetShare(const std::vector<double>& sorted, double share)
		{
			return sorted[static_cast<size_t>(std::lround(share * static_cast<double>(sorted.size() - 1)))];
		}

	}

	std::optional<PictureComparison::Light> PictureComparison::ReadLight(const ReadbackImage& image, float preExposure, std::string* outError)
	{
		const size_t texels = static_cast<size_t>(image.Width) * image.Height;
		if (image.Format != nvrhi::Format::RGBA16_FLOAT || image.Pixels.size() != texels * 4 * sizeof(uint16_t))
		{
			SetError(outError, "the picture came back in another format or size");
			return std::nullopt;
		}
		if (!(preExposure > 0.0f) || !std::isfinite(preExposure))
		{
			SetError(outError, fmt::format("the picture's pre-exposure {} is not usable", preExposure));
			return std::nullopt;
		}
		Light light;
		light.Size = { image.Width, image.Height };
		light.Nits.resize(texels);
		for (size_t texel = 0; texel < texels; texel++)
		{
			uint16_t half[4];
			std::memcpy(half, image.Pixels.data() + texel * sizeof(half), sizeof(half));
			for (int channel = 0; channel < 3; channel++)
			{
				const float value = glm::unpackHalf1x16(half[channel]) / preExposure;
				light.Nits[texel][channel] = std::isfinite(value) ? std::max(value, 0.0f) : 0.0f;
			}
		}
		return light;
	}

	bool PictureComparison::AddLight(Light& sum, const Light& light, float share)
	{
		if (sum.Nits.empty())
		{
			sum.Size = light.Size;
			sum.Nits.assign(light.Nits.size(), glm::vec3(0.0f));
		}
		if (sum.Size != light.Size || sum.Nits.size() != light.Nits.size())
			return false;
		for (size_t texel = 0; texel < light.Nits.size(); texel++)
			sum.Nits[texel] += light.Nits[texel] * share;
		return true;
	}

	std::optional<PictureComparison::Result> PictureComparison::Compare(const Light& picture, const Light& reference, float rangeStops, const DifferenceColors& colors,
		std::string* outError)
	{
		const size_t texels = static_cast<size_t>(picture.Size.x) * picture.Size.y;
		if (picture.Size != reference.Size || texels == 0 || picture.Nits.size() != texels || reference.Nits.size() != texels)
		{
			SetError(outError, fmt::format("a picture of {}x{} pixels cannot be compared with one of {}x{}", picture.Size.x, picture.Size.y, reference.Size.x, reference.Size.y));
			return std::nullopt;
		}

		// The areas, row by row.
		struct AreaLight
		{
			glm::uvec2 Center;
			double Pixels;
			glm::dvec3 Light;
			glm::dvec3 ReferenceLight;
		};
		std::vector<AreaLight> areas;
		for (uint32_t top = 0; top < picture.Size.y; top += c_AreaPixels)
		{
			for (uint32_t left = 0; left < picture.Size.x; left += c_AreaPixels)
			{
				const uint32_t bottom = std::min(top + c_AreaPixels, picture.Size.y);
				const uint32_t right = std::min(left + c_AreaPixels, picture.Size.x);
				AreaLight area { glm::uvec2((left + right) / 2, (top + bottom) / 2), static_cast<double>(bottom - top) * (right - left), glm::dvec3(0.0), glm::dvec3(0.0) };
				for (uint32_t y = top; y < bottom; y++)
				{
					for (uint32_t x = left; x < right; x++)
					{
						const size_t texel = static_cast<size_t>(y) * picture.Size.x + x;
						area.Light += glm::dvec3(picture.Nits[texel]);
						area.ReferenceLight += glm::dvec3(reference.Nits[texel]);
					}
				}
				area.Light /= area.Pixels;
				area.ReferenceLight /= area.Pixels;
				areas.push_back(area);
			}
		}

		std::vector<double> sorted;
		sorted.reserve(areas.size());
		for (const AreaLight& area : areas)
			sorted.push_back(GetLuminance(area.ReferenceLight));
		std::sort(sorted.begin(), sorted.end());
		const double usual = GetShare(sorted, 1.0 - c_BrightShare);
		const double limit = usual > 0.0 ? usual * c_BrightFactor : std::numeric_limits<double>::infinity();

		Result result;
		size_t bright = 0;
		glm::dvec3 sum(0.0);
		glm::dvec3 referenceSum(0.0);
		for (AreaLight& area : areas)
		{
			const double value = GetLuminance(area.Light);
			const double expected = GetLuminance(area.ReferenceLight);
			bright += value > limit || expected > limit ? 1 : 0;
			if (value > limit)
				area.Light *= limit / value;
			if (expected > limit)
				area.ReferenceLight *= limit / expected;
			sum += area.Light * area.Pixels;
			referenceSum += area.ReferenceLight * area.Pixels;
		}
		result.BrightLimitNits = std::isfinite(limit) ? static_cast<float>(limit) : 0.0f;
		result.BrightShare = static_cast<float>(static_cast<double>(bright) / static_cast<double>(areas.size()));
		const double mean = GetLuminance(sum) / static_cast<double>(texels);
		const double referenceMean = GetLuminance(referenceSum) / static_cast<double>(texels);
		result.MeanNits = static_cast<float>(mean);
		result.ReferenceMeanNits = static_cast<float>(referenceMean);
		// Against a black reference the picture itself gives the measure; two black pictures are alike.
		const double basis = referenceMean > 0.0 ? referenceMean : mean;
		const double floor = basis > 0.0 ? basis * c_FloorShare : 1.0;
		result.Bias = static_cast<float>((mean - referenceMean) / std::max(referenceMean, floor));
		for (int channel = 0; channel < 3; channel++)
		{
			const double expected = referenceSum[channel] / static_cast<double>(texels);
			result.ColorBias[channel] = static_cast<float>((sum[channel] / static_cast<double>(texels) - expected) / std::max(expected, floor));
		}

		const auto getSquare = [floor](double value, double expected) { return (value - expected) * (value - expected) / (expected * expected + floor * floor); };
		const auto getStops = [floor](double value, double expected) { return std::log2((value + floor) / (expected + floor)); };

		result.Difference.Width = picture.Size.x;
		result.Difference.Height = picture.Size.y;
		result.Difference.Format = nvrhi::Format::RGBA8_UNORM;
		result.Difference.BytesPerPixel = 4;
		result.Difference.Pixels.resize(texels * 4);
		double squares = 0.0;
		for (size_t texel = 0; texel < texels; texel++)
		{
			const double value = std::min(GetLuminance(glm::dvec3(picture.Nits[texel])), limit);
			const double expected = std::min(GetLuminance(glm::dvec3(reference.Nits[texel])), limit);
			squares += getSquare(value, expected);
			const float share = std::clamp(static_cast<float>(getStops(value, expected)) / rangeStops, -1.0f, 1.0f);
			const glm::vec3 color = glm::mix(colors.Same, share < 0.0f ? colors.Darker : colors.Brighter, std::abs(share));
			uint8_t* pixel = result.Difference.Pixels.data() + texel * 4;
			for (int channel = 0; channel < 3; channel++)
				pixel[channel] = ToByte(color[channel]);
			pixel[3] = 255;
		}
		result.PixelError = static_cast<float>(std::sqrt(squares / static_cast<double>(texels)));

		double areaSquares = 0.0;
		size_t beyond = 0;
		std::vector<double> stops;
		stops.reserve(areas.size());
		for (const AreaLight& area : areas)
		{
			const double value = GetLuminance(area.Light);
			const double expected = GetLuminance(area.ReferenceLight);
			areaSquares += getSquare(value, expected);
			const double apart = getStops(value, expected);
			stops.push_back(std::abs(apart));
			beyond += std::abs(apart) > rangeStops ? 1 : 0;
			if (stops.size() == 1 || std::abs(apart) > std::abs(static_cast<double>(result.Furthest.Stops)))
				result.Furthest = { area.Center, static_cast<float>(value), static_cast<float>(expected), static_cast<float>(apart) };
		}
		result.BeyondRange = static_cast<float>(static_cast<double>(beyond) / static_cast<double>(stops.size()));
		result.AreaError = static_cast<float>(std::sqrt(areaSquares / static_cast<double>(stops.size())));
		std::sort(stops.begin(), stops.end());
		result.MedianStops = static_cast<float>(GetShare(stops, 0.5));
		result.P95Stops = static_cast<float>(GetShare(stops, 0.95));
		return result;
	}

}
