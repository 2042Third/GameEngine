#include "stpch.h"
#include "Strata/Asset/TextureImporter.h"

#include "Strata/Asset/HDRSun.h"
#include "Strata/Asset/TextureCooker.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/StringUtils.h"

#include <stb_image.h>
#include <stb_image_resize2.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cmath>
#include <span>
#include <string_view>

namespace Strata
{

	namespace
	{

		// Decoding larger images would need more memory than any texture the GPU accepts is worth.
		constexpr uint64_t c_MaxDecodedPixels = 1ull << 28;

		const char* TextureFilterToString(TextureFilter filter)
		{
			return filter == TextureFilter::Nearest ? "Nearest" : "Linear";
		}

		std::optional<TextureFilter> TextureFilterFromString(std::string_view text)
		{
			if (text == "Linear")
				return TextureFilter::Linear;
			if (text == "Nearest")
				return TextureFilter::Nearest;
			return std::nullopt;
		}

		const char* TextureWrapToString(TextureWrap wrap)
		{
			switch (wrap)
			{
				case TextureWrap::Repeat: return "Repeat";
				case TextureWrap::Clamp:  return "Clamp";
				case TextureWrap::Mirror: return "Mirror";
			}
			return "Repeat";
		}

		std::optional<TextureWrap> TextureWrapFromString(std::string_view text)
		{
			if (text == "Repeat")
				return TextureWrap::Repeat;
			if (text == "Clamp")
				return TextureWrap::Clamp;
			if (text == "Mirror")
				return TextureWrap::Mirror;
			return std::nullopt;
		}

		// stb_image's reason, as valid UTF-8: some quote bytes of the file (a PNG chunk's type), which are no text.
		std::string GetDecodeFailureReason()
		{
			const char* reason = stbi_failure_reason();
			return reason ? StringUtils::MakeValidUTF8(reason) : std::string("unknown error");
		}

		struct StbImageDeleter
		{
			void operator()(void* pixels) const { stbi_image_free(pixels); }
		};

		template<typename T>
		void FlipRows(std::vector<T>& pixels, size_t rowElements, uint32_t height)
		{
			for (uint32_t row = 0; row < height / 2; row++)
			{
				T* top = pixels.data() + row * rowElements;
				T* bottom = pixels.data() + (height - 1 - row) * rowElements;
				std::swap_ranges(top, top + rowElements, bottom);
			}
		}

		// The channels to decode an 8-bit image with `sourceChannels` into for a usage (see TextureImporter::Decode).
		uint32_t GetDecodedChannels(TextureUsage usage, uint32_t sourceChannels)
		{
			const bool alpha = sourceChannels == 2 || sourceChannels == 4;
			switch (usage)
			{
				case TextureUsage::Color:     return alpha ? 4 : 3;
				case TextureUsage::NormalMap: return 3;
				case TextureUsage::Data:      return sourceChannels == 1 ? 1 : (alpha ? 4 : 3);
				case TextureUsage::HDR:       return 4;
			}
			return 4;
		}

		// What a picture is drawn on, for making its alpha: the paper's color, and how far from it a texel may be and still
		// count as paper (its grain).
		struct PicturePaper
		{
			glm::u8vec3 Color = glm::u8vec3(0);
			float Grain = static_cast<float>(TextureImporter::c_AlphaFloor);
		};

		// The paper of an RGBA picture, read from its border: scans are not quite white, photographs of black not quite black.
		// Where most of the border is even and near the clear end (black for Brightness, white for Darkness) its middle color is
		// the paper; else, for a picture that fills its frame, the clear end itself.
		PicturePaper FindPaper(std::span<const uint8_t> pixels, uint32_t width, uint32_t height, TextureAlpha source)
		{
			constexpr int c_MostPaperOffset = 96; // From the clear end: paper is 159 or lighter, black 96 or darker
			constexpr int c_EvenSpread = 24;      // From the border's middle color, for a texel to count as the same paper
			constexpr float c_EvenShare = 0.6f;   // Of the border: the picture may run out over the rest
			constexpr float c_MostGrain = 40.0f;

			const int clear = source == TextureAlpha::Darkness ? 255 : 0;
			PicturePaper paper;
			paper.Color = glm::u8vec3(static_cast<uint8_t>(clear));
			std::array<std::array<uint32_t, 256>, 3> histograms = {};
			uint32_t count = 0;
			const auto visitBorder = [&](const auto& visit)
			{
				const auto visitTexel = [&](uint32_t x, uint32_t y)
				{
					const uint8_t* pixel = pixels.data() + (static_cast<size_t>(y) * width + x) * 4;
					if (pixel[3] != 0) // What the file hides is no paper
						visit(pixel);
				};
				for (uint32_t x = 0; x < width; x++)
				{
					visitTexel(x, 0);
					if (height > 1)
						visitTexel(x, height - 1);
				}
				for (uint32_t y = 1; y + 1 < height; y++)
				{
					visitTexel(0, y);
					if (width > 1)
						visitTexel(width - 1, y);
				}
			};
			visitBorder([&](const uint8_t* pixel)
			{
				for (size_t channel = 0; channel < 3; channel++)
					histograms[channel][pixel[channel]]++;
				count++;
			});
			if (count == 0)
				return paper;

			glm::ivec3 middle(0);
			for (size_t channel = 0; channel < 3; channel++)
			{
				uint32_t below = histograms[channel][0];
				int value = 0;
				while (below * 2 < count && value < 255)
					below += histograms[channel][static_cast<size_t>(++value)];
				if (std::abs(value - clear) > c_MostPaperOffset)
					return paper;
				middle[static_cast<glm::length_t>(channel)] = value;
			}
			// How far the border's texels are from its middle color: the grain is what nearly all of the even ones stay within.
			std::array<uint32_t, c_EvenSpread + 1> spreads = {};
			uint32_t even = 0;
			visitBorder([&](const uint8_t* pixel)
			{
				const int spread = std::max({ std::abs(pixel[0] - middle.r), std::abs(pixel[1] - middle.g), std::abs(pixel[2] - middle.b) });
				if (spread > c_EvenSpread)
					return;
				spreads[static_cast<size_t>(spread)]++;
				even++;
			});
			if (static_cast<float>(even) < c_EvenShare * static_cast<float>(count))
				return paper;
			size_t grain = 0;
			for (uint32_t within = spreads[0]; static_cast<float>(within) < 0.95f * static_cast<float>(even) && grain < c_EvenSpread;)
				within += spreads[++grain];
			paper.Color = glm::u8vec3(middle);
			// The border is a sample: the grain inside the picture strays a little further than nearly all of it.
			if (middle != glm::ivec3(clear))
				paper.Grain = std::clamp(1.5f * static_cast<float>(grain) + 4.0f, paper.Grain, c_MostGrain);
			return paper;
		}

		// Gives RGBA texels the alpha TextureAlpha::Brightness or Darkness describes. The stored values are used as they are (a
		// file's middle gray, 128, is half clear), as painting programs show them.
		void MakeAlpha(std::span<uint8_t> pixels, uint32_t width, uint32_t height, TextureAlpha source)
		{
			constexpr float c_Floor = static_cast<float>(TextureImporter::c_AlphaFloor);
			const PicturePaper found = FindPaper(pixels, width, height, source);
			// The picture as it would be on white or black: every channel stretched so that the paper's color becomes that.
			std::array<std::array<uint8_t, 256>, 3> levels;
			for (size_t channel = 0; channel < 3; channel++)
			{
				const float level = static_cast<float>(found.Color[static_cast<glm::length_t>(channel)]);
				for (size_t value = 0; value < 256; value++)
				{
					const float stretched = source == TextureAlpha::Darkness ? static_cast<float>(value) * 255.0f / level
						: (static_cast<float>(value) - level) * 255.0f / (255.0f - level);
					levels[channel][value] = static_cast<uint8_t>(std::lround(std::clamp(stretched, 0.0f, 255.0f)));
				}
			}
			const float paper = source == TextureAlpha::Darkness ? 255.0f : 0.0f;
			glm::dvec3 sum(0.0);
			double weight = 0.0;
			for (size_t index = 0; index + 4 <= pixels.size(); index += 4)
			{
				uint8_t* pixel = pixels.data() + index;
				for (size_t channel = 0; channel < 3; channel++)
					pixel[channel] = levels[channel][pixel[channel]];
				const float ink = source == TextureAlpha::Darkness ? static_cast<float>(255 - std::min({ pixel[0], pixel[1], pixel[2] }))
					: static_cast<float>(std::max({ pixel[0], pixel[1], pixel[2] }));
				const float alpha = std::clamp((ink - found.Grain) / (255.0f - c_Floor - found.Grain), 0.0f, 1.0f);
				if (alpha > 0.0f)
				{
					// What the file itself hides has no say in the color of the clear texels.
					const double seen = static_cast<double>(alpha) * pixel[3];
					for (size_t channel = 0; channel < 3; channel++)
					{
						const float color = paper + (static_cast<float>(pixel[channel]) - paper) * 255.0f / ink;
						pixel[channel] = static_cast<uint8_t>(std::lround(std::clamp(color, 0.0f, 255.0f)));
						sum[static_cast<glm::length_t>(channel)] += static_cast<double>(pixel[channel]) * seen;
					}
					weight += seen;
				}
				pixel[3] = static_cast<uint8_t>(std::lround(alpha * static_cast<float>(pixel[3])));
			}
			// Clear texels take the average color, so that filtering and block compression bleed nothing foreign into the edges.
			const glm::dvec3 average = weight > 0.0 ? sum / weight : glm::dvec3(paper);
			for (size_t index = 0; index + 4 <= pixels.size(); index += 4)
			{
				uint8_t* pixel = pixels.data() + index;
				if (pixel[3] != 0)
					continue;
				for (size_t channel = 0; channel < 3; channel++)
					pixel[channel] = static_cast<uint8_t>(std::lround(average[static_cast<glm::length_t>(channel)]));
			}
		}

		// Whether an RGBA image has a texel that is not fully opaque.
		bool HasTranslucentTexels(const TextureCooker::Image& image)
		{
			for (size_t index = 3; index < image.Pixels.size(); index += 4)
			{
				if (image.Pixels[index] != 255)
					return true;
			}
			return false;
		}

		// Whether an RGB or RGBA image has the same value in red, green and blue everywhere, and is opaque.
		bool IsOpaqueGray(const TextureCooker::Image& image)
		{
			if (image.Channels != 3 && image.Channels != 4)
				return false;
			for (size_t index = 0; index + image.Channels <= image.Pixels.size(); index += image.Channels)
			{
				const uint8_t* pixel = image.Pixels.data() + index;
				if (pixel[0] != pixel[1] || pixel[0] != pixel[2] || (image.Channels == 4 && pixel[3] != 255))
					return false;
			}
			return true;
		}

		// The red channel of an image whose color channels are equal (IsOpaqueGray).
		TextureCooker::Image ToOneChannel(const TextureCooker::Image& image)
		{
			TextureCooker::Image gray;
			gray.Width = image.Width;
			gray.Height = image.Height;
			gray.Channels = 1;
			gray.Pixels.resize(image.Pixels.size() / image.Channels);
			for (size_t pixel = 0; pixel < gray.Pixels.size(); pixel++)
				gray.Pixels[pixel] = image.Pixels[pixel * image.Channels];
			return gray;
		}

		// Size after applying the size limit, preserving the aspect ratio.
		glm::uvec2 CalculateTargetSize(uint32_t width, uint32_t height, uint32_t maxSize)
		{
			const uint32_t limit = maxSize == 0 ? TextureImporter::c_MaxImageDimension : std::min(maxSize, TextureImporter::c_MaxImageDimension);
			const uint32_t longest = std::max(width, height);
			if (longest <= limit)
				return glm::uvec2(width, height);

			const double scale = static_cast<double>(limit) / static_cast<double>(longest);
			return glm::uvec2(std::max(1u, static_cast<uint32_t>(std::lround(width * scale))), std::max(1u, static_cast<uint32_t>(std::lround(height * scale))));
		}

	}

	const char* TextureAlphaToString(TextureAlpha alpha)
	{
		switch (alpha)
		{
			case TextureAlpha::Image:      return "Image";
			case TextureAlpha::Brightness: return "Brightness";
			case TextureAlpha::Darkness:   return "Darkness";
		}
		return "Image";
	}

	std::optional<TextureAlpha> TextureAlphaFromString(std::string_view text)
	{
		for (TextureAlpha alpha : { TextureAlpha::Image, TextureAlpha::Brightness, TextureAlpha::Darkness })
		{
			if (text == TextureAlphaToString(alpha))
				return alpha;
		}
		return std::nullopt;
	}

	const char* TextureUsageToString(TextureUsage usage)
	{
		switch (usage)
		{
			case TextureUsage::Color:     return "Color";
			case TextureUsage::NormalMap: return "NormalMap";
			case TextureUsage::Data:      return "Data";
			case TextureUsage::HDR:       return "HDR";
		}
		return "Color";
	}

	std::optional<TextureUsage> TextureUsageFromString(std::string_view text)
	{
		for (TextureUsage usage : { TextureUsage::Color, TextureUsage::NormalMap, TextureUsage::Data, TextureUsage::HDR })
		{
			if (text == TextureUsageToString(usage))
				return usage;
		}
		return std::nullopt;
	}

	const char* TextureCompressionToString(TextureCompression compression)
	{
		return compression == TextureCompression::Uncompressed ? "Uncompressed" : "Auto";
	}

	std::optional<TextureCompression> TextureCompressionFromString(std::string_view text)
	{
		if (text == "Auto")
			return TextureCompression::Auto;
		if (text == "Uncompressed")
			return TextureCompression::Uncompressed;
		return std::nullopt;
	}

	const char* TextureQualityToString(TextureQuality quality)
	{
		return quality == TextureQuality::Fast ? "Fast" : "High";
	}

	std::optional<TextureQuality> TextureQualityFromString(std::string_view text)
	{
		if (text == "High")
			return TextureQuality::High;
		if (text == "Fast")
			return TextureQuality::Fast;
		return std::nullopt;
	}

	nlohmann::json TextureImportSettings::ToJson() const
	{
		nlohmann::json json = nlohmann::json::object();
		json["Usage"] = TextureUsageToString(Usage);
		json["Alpha"] = TextureAlphaToString(Alpha);
		json["Compression"] = TextureCompressionToString(Compression);
		json["Quality"] = TextureQualityToString(Quality);
		json["GenerateMips"] = GenerateMips;
		json["Filter"] = TextureFilterToString(Filter);
		json["Wrap"] = TextureWrapToString(Wrap);
		json["MaxSize"] = MaxSize;
		json["FlipVertically"] = FlipVertically;
		json["FlipGreen"] = FlipGreen;
		json["RemoveSun"] = RemoveSun;
		json["FlipbookColumns"] = FlipbookColumns;
		json["FlipbookRows"] = FlipbookRows;
		return json;
	}

	TextureImportSettings TextureImportSettings::FromJson(const nlohmann::json& json, std::vector<std::string>* outWarnings)
	{
		TextureImportSettings settings;
		if (!json.is_object())
			return settings;

		auto warn = [outWarnings](const std::string& message)
		{
			if (outWarnings)
				outWarnings->push_back(message);
		};

		if (const nlohmann::json* usage = JsonUtils::Find(json, "Usage"))
		{
			std::optional<TextureUsage> value = usage->is_string() ? TextureUsageFromString(usage->get<std::string>()) : std::nullopt;
			if (value)
				settings.Usage = *value;
			else
				warn("Unknown texture usage; expected Color, NormalMap, Data or HDR");
		}
		if (const nlohmann::json* alpha = JsonUtils::Find(json, "Alpha"))
		{
			std::optional<TextureAlpha> value = alpha->is_string() ? TextureAlphaFromString(alpha->get<std::string>()) : std::nullopt;
			if (value)
				settings.Alpha = *value;
			else
				warn("Unknown texture alpha; expected Image, Brightness or Darkness");
		}
		if (const nlohmann::json* compression = JsonUtils::Find(json, "Compression"))
		{
			std::optional<TextureCompression> value = compression->is_string() ? TextureCompressionFromString(compression->get<std::string>()) : std::nullopt;
			if (value)
				settings.Compression = *value;
			else
				warn("Unknown texture compression; expected Auto or Uncompressed");
		}
		if (const nlohmann::json* quality = JsonUtils::Find(json, "Quality"))
		{
			std::optional<TextureQuality> value = quality->is_string() ? TextureQualityFromString(quality->get<std::string>()) : std::nullopt;
			if (value)
				settings.Quality = *value;
			else
				warn("Unknown texture compression quality; expected High or Fast");
		}
		if (const nlohmann::json* filter = JsonUtils::Find(json, "Filter"))
		{
			std::optional<TextureFilter> value = filter->is_string() ? TextureFilterFromString(filter->get<std::string>()) : std::nullopt;
			if (value)
				settings.Filter = *value;
			else
				warn("Unknown texture filter; expected Linear or Nearest");
		}
		if (const nlohmann::json* wrap = JsonUtils::Find(json, "Wrap"))
		{
			std::optional<TextureWrap> value = wrap->is_string() ? TextureWrapFromString(wrap->get<std::string>()) : std::nullopt;
			if (value)
				settings.Wrap = *value;
			else
				warn("Unknown texture wrap mode; expected Repeat, Clamp or Mirror");
		}

		settings.GenerateMips = JsonUtils::GetBool(json, "GenerateMips", settings.GenerateMips);
		settings.FlipVertically = JsonUtils::GetBool(json, "FlipVertically", settings.FlipVertically);
		settings.FlipGreen = JsonUtils::GetBool(json, "FlipGreen", settings.FlipGreen);
		settings.RemoveSun = JsonUtils::GetBool(json, "RemoveSun", settings.RemoveSun);
		const uint64_t maxSize = JsonUtils::GetUInt(json, "MaxSize", settings.MaxSize);
		if (maxSize > TextureImporter::c_MaxImageDimension)
			warn(fmt::format("MaxSize {} exceeds the engine limit of {}", maxSize, TextureImporter::c_MaxImageDimension));
		settings.MaxSize = static_cast<uint32_t>(std::min<uint64_t>(maxSize, TextureImporter::c_MaxImageDimension));
		auto readCells = [&](const char* name, uint32_t& target)
		{
			const uint64_t value = JsonUtils::GetUInt(json, name, target);
			// 0 is no flipbook, as 1 is.
			if (value > TextureImporter::c_MaxFlipbookCells)
				warn(fmt::format("{} {} exceeds the limit of {}", name, value, TextureImporter::c_MaxFlipbookCells));
			target = static_cast<uint32_t>(std::clamp<uint64_t>(value, 1, TextureImporter::c_MaxFlipbookCells));
		};
		readCells("FlipbookColumns", settings.FlipbookColumns);
		readCells("FlipbookRows", settings.FlipbookRows);
		return settings;
	}

	std::vector<std::string> TextureImportSettings::GetNameTokens(std::string_view stem, bool* outDirectX)
	{
		// Split at separators and where a lowercase letter is followed by an uppercase one ("NormalGL" -> "Normal", "GL").
		std::vector<std::string> tokens;
		std::string token;
		auto flush = [&tokens, &token]()
		{
			if (!token.empty())
				tokens.push_back(StringUtils::ToLower(token));
			token.clear();
		};
		for (size_t index = 0; index < stem.size(); index++)
		{
			const char character = stem[index];
			if (character == '_' || character == '-' || character == '.' || character == ' ')
			{
				flush();
				continue;
			}
			if (index > 0 && std::islower(static_cast<unsigned char>(stem[index - 1])) && std::isupper(static_cast<unsigned char>(character)))
				flush();
			token += character;
		}
		flush();

		// Resolutions ("1k" to "16k", powers of two from 256 to 16384, "<w>x<h>") and the normal map conventions ("gl", "dx")
		// say nothing about the usage.
		auto isNumber = [](std::string_view text) { return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }); };
		auto isResolution = [&isNumber](const std::string& text)
		{
			if (text.size() >= 2 && text.back() == 'k' && isNumber(std::string_view(text).substr(0, text.size() - 1)) && text.size() <= 3)
			{
				const int value = std::stoi(text.substr(0, text.size() - 1));
				return value >= 1 && value <= 16;
			}
			if (isNumber(text) && text.size() <= 5)
			{
				const int value = std::stoi(text);
				return value >= 256 && value <= 16384 && (value & (value - 1)) == 0;
			}
			const size_t x = text.find('x');
			return x != std::string::npos && x > 0 && isNumber(std::string_view(text).substr(0, x)) && isNumber(std::string_view(text).substr(x + 1));
		};
		bool directX = false;
		std::vector<std::string> kept;
		for (const std::string& part : tokens)
		{
			if (part == "dx" || part == "directx" || part == "normaldx")
				directX = true;
			if (isResolution(part) || part == "gl" || part == "ogl" || part == "opengl" || part == "dx" || part == "directx")
				continue;
			kept.push_back(part);
		}
		if (outDirectX)
			*outDirectX = directX;
		return kept;
	}

	TextureImportSettings TextureImportSettings::GetDefaults(const std::filesystem::path& path)
	{
		TextureImportSettings settings;
		const std::string extension = StringUtils::ToLower(FileSystem::ToUTF8(path.extension()));
		if (extension == ".hdr")
		{
			settings.Usage = TextureUsage::HDR;
			settings.Wrap = TextureWrap::Clamp;
			return settings;
		}

		bool directX = false;
		const std::vector<std::string> tokens = GetNameTokens(FileSystem::ToUTF8(path.stem()), &directX);
		auto any = [&tokens](std::span<const std::string_view> names)
		{
			return std::any_of(tokens.begin(), tokens.end(), [names](const std::string& token)
			{
				return std::find(names.begin(), names.end(), std::string_view(token)) != names.end();
			});
		};
		constexpr std::string_view c_NormalNames[] = { "nor", "nrm", "norm", "normal", "normals", "normalmap", "nml", "normalgl", "normaldx" };
		constexpr std::string_view c_DataNames[] = { "rough", "roughness", "metal", "metallic", "metalness", "occlusion", "ao", "orm", "arm", "rma", "mask",
			"height", "displacement", "disp", "bump", "spec", "specular", "gloss", "glossiness" };
		// The suffixes texture libraries end a map's name with for color ("metal_plate_diff_1k", "Bricks_Color", "T_Wall_BaseColor").
		constexpr std::string_view c_ColorSuffixes[] = { "diff", "diffuse", "albedo", "col", "color", "colour", "basecolor", "emission",
			"emissive" };
		auto contains = [](std::span<const std::string_view> names, std::string_view token)
		{
			return std::find(names.begin(), names.end(), token) != names.end();
		};
		auto normal = [&settings, directX]()
		{
			settings.Usage = TextureUsage::NormalMap;
			settings.FlipGreen = directX;
			return settings;
		};
		// The last token names the map ("metal_plate_diff_1k" is a color map of a metal plate): it wins over words inside the
		// name. A name without a known suffix is read by any of its tokens.
		if (!tokens.empty())
		{
			const std::string_view suffix = tokens.back();
			if (contains(c_ColorSuffixes, suffix))
				return settings;
			if (contains(c_NormalNames, suffix) || suffix == "n")
				return normal();
			if (contains(c_DataNames, suffix))
			{
				settings.Usage = TextureUsage::Data;
				return settings;
			}
		}
		if (any(c_NormalNames))
			return normal();
		if (any(c_DataNames))
			settings.Usage = TextureUsage::Data;
		return settings;
	}

	std::vector<std::string> TextureImporter::GetExtensions() const
	{
		return { ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".psd", ".gif", ".hdr" };
	}

	nlohmann::json TextureImporter::GetDefaultSettings(const std::filesystem::path& sourcePath) const
	{
		return TextureImportSettings::GetDefaults(sourcePath).ToJson();
	}

	std::string TextureImporter::GetInactiveReason(std::string_view setting, const nlohmann::json& settings) const
	{
		const TextureImportSettings values = TextureImportSettings::FromJson(settings);
		if (setting == "Alpha" && (values.Usage == TextureUsage::NormalMap || values.Usage == TextureUsage::HDR))
			return "Alpha From applies to color and data textures (Usage Color or Data)";
		if (setting == "Compression" && values.Usage == TextureUsage::HDR)
			return "HDR textures stay 16-bit float: they are not block-compressed yet";
		if (setting == "FlipGreen" && values.Usage != TextureUsage::NormalMap)
			return "Flip Green applies to normal maps only (Usage NormalMap)";
		if (setting == "RemoveSun" && values.Usage != TextureUsage::HDR)
			return "Remove Sun applies to HDR environment maps only (Usage HDR)";
		if ((setting == "FlipbookColumns" || setting == "FlipbookRows") && values.Usage == TextureUsage::HDR)
			return "Flipbooks need Usage Color, Normal Map or Data";
		if (setting == "Quality")
		{
			if (values.Usage == TextureUsage::HDR)
				return "HDR textures stay 16-bit float: they are not block-compressed yet";
			if (values.Compression == TextureCompression::Uncompressed)
				return "Quality only chooses how block compression encodes; with Compression Uncompressed every texel is kept exact";
			if (values.Usage != TextureUsage::Color)
				return "Normal maps and data are stored the same at either quality";
		}
		return {};
	}

	std::vector<PropertyInfo> TextureImporter::GetSettingsProperties() const
	{
		const TextureImportSettings defaults;
		std::vector<PropertyInfo> properties;
		ImportSettingsBuilder(properties)
			.Enum("Usage", { "Color", "NormalMap", "Data", "HDR" }, TextureUsageToString(defaults.Usage))
				.Tooltip("How the pixels are read: Color (sRGB albedo, emissive, UI), NormalMap (linear, mips renormalized), Data (linear roughness, "
					"metallic, occlusion, masks) or HDR (16-bit float, environment maps)")
			.Enum("Alpha", { "Image", "Brightness", "Darkness" }, TextureAlphaToString(defaults.Alpha)).DisplayName("Alpha From")
				.Tooltip("Where the picture is see-through. Image: the file's own alpha (none: opaque everywhere). Brightness: black is clear, "
					"for a light shape on black. Darkness: white is clear, for a dark shape on white, such as a scanned crack or a stamp. "
					"The paper need not be pure: an even border near black or white is taken as clear. Decals and cutouts take their shape from the alpha")
			.Enum("Compression", { "Auto", "Uncompressed" }, TextureCompressionToString(defaults.Compression))
				.Tooltip("Auto stores the texture block-compressed in the format its usage needs (BC7 for color and for data of several "
					"channels, BC4 for one channel, BC5 for normal maps; HDR stays 16-bit float); Uncompressed keeps every texel exact "
					"(pixel art, textures compared texel for texel)")
			.Enum("Quality", { "High", "Fast" }, TextureQualityToString(defaults.Quality))
				.Tooltip("How hard compression works on color: High searches every BC7 mode; Fast stores opaque color as BC1 (half the "
					"bytes, a little less exact) and imports large textures several times faster. Normal maps and data are stored the same "
					"either way")
			.UInt("MaxSize", defaults.MaxSize, c_MaxImageDimension).PowerOfTwoLimit()
				.Tooltip("Longest side in pixels: larger images are scaled down, keeping their aspect ratio. No limit (0): only the engine's limit")
			.Enum("Filter", { "Linear", "Nearest" }, TextureFilterToString(defaults.Filter))
				.Tooltip("Linear blends neighboring texels; Nearest keeps them sharp (pixel art)")
			.Enum("Wrap", { "Repeat", "Clamp", "Mirror" }, TextureWrapToString(defaults.Wrap))
				.Tooltip("What texture coordinates outside 0..1 show: the texture repeated, its edge, or the texture mirrored")
			.Bool("GenerateMips", defaults.GenerateMips)
				.Tooltip("Store the smaller versions of the image that keep distant surfaces from shimmering")
			.Bool("FlipVertically", defaults.FlipVertically)
				.Tooltip("Store the image upside down (for images whose rows start at the bottom)")
			.Bool("FlipGreen", defaults.FlipGreen).DisplayName("Flip Green (DirectX)")
				.Tooltip("Invert the green channel: normal maps made for DirectX (+Y down, names with \"dx\" such as \"rocks_nor_dx_2k\") "
					"store it the other way round from the OpenGL convention Strata reads")
			.Bool("RemoveSun", defaults.RemoveSun).DisplayName("Remove Sun")
				.Tooltip("Paint the sun's disk out of the sky (with the sky around it), for scenes whose directional light gives the sun's "
					"light instead: the Sky section's Extract Sun makes that light from this map and turns this on, so the sun does "
					"not light the scene twice")
			.UInt("FlipbookColumns", defaults.FlipbookColumns, c_MaxFlipbookCells).DisplayName("Flipbook Columns")
				.Tooltip("Frames across a particle flipbook (1: not a flipbook), as the effect's Flipbook module sets them. The image's "
					"width must be a whole multiple of it, e.g. 8 columns on a 2048-wide sheet. Each frame gets its own mip levels, so "
					"distant particles never show the frames beside theirs")
			.UInt("FlipbookRows", defaults.FlipbookRows, c_MaxFlipbookCells).DisplayName("Flipbook Rows")
				.Tooltip("Frames down a particle flipbook (1: not a flipbook), as the effect's Flipbook module sets them. The image's "
					"height must be a whole multiple of it");
		return properties;
	}

	namespace
	{

		// The decoded pixels (4 bytes each) and their working copies (16 bytes each) of the image whose first bytes these
		// are; null while its header is not among them.
		std::optional<uint64_t> EstimateFromImageHeader(std::span<const uint8_t> bytes)
		{
			int width = 0;
			int height = 0;
			int channels = 0;
			if (bytes.empty() || bytes.size() > static_cast<size_t>(INT_MAX)
				|| !stbi_info_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels) || width <= 0 || height <= 0)
				return std::nullopt;
			// Below 2^62 (both sides are below 2^31), so the factor of 20 saturates rather than wrapping around.
			const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
			constexpr uint64_t c_BytesPerPixel = 4 + 16;
			return pixels > UINT64_MAX / c_BytesPerPixel ? UINT64_MAX : pixels * c_BytesPerPixel;
		}

	}

	uint64_t TextureImporter::EstimateImportMemory(const ImportEstimateSource& source, const nlohmann::json&) const
	{
		return EstimateImageMemory(source, source.Path, 0, source.Size, source.Head);
	}

	uint64_t TextureImporter::EstimateImageMemory(const ImportEstimateSource& source, const std::filesystem::path& path, uint64_t offset, uint64_t size,
		std::span<const uint8_t> head)
	{
		if (std::optional<uint64_t> estimate = EstimateFromImageHeader(head))
			return *estimate;
		// stb_image reads at most INT_MAX bytes: a larger image does not decode.
		const uint64_t readable = std::min<uint64_t>(size, static_cast<uint64_t>(INT_MAX));
		uint64_t read = head.size();
		uint64_t prefix = head.empty() ? (64ull << 10) : static_cast<uint64_t>(head.size()) * 8;
		while (read < readable)
		{
			const std::optional<std::vector<uint8_t>> bytes = ReadEstimateBytes(source, path, offset, std::min(prefix, readable));
			if (!bytes || bytes->size() <= read)
				break; // Unreadable, or the file ends before the image does
			read = bytes->size();
			if (std::optional<uint64_t> estimate = EstimateFromImageHeader(*bytes))
				return *estimate;
			prefix = prefix > UINT64_MAX / 8 ? UINT64_MAX : prefix * 8;
		}
		return size > UINT64_MAX / c_UnknownImageFactor ? UINT64_MAX : size * c_UnknownImageFactor;
	}

	bool TextureImporter::Import(const ImportContext& context, ImportResult& result, std::string* outError) const
	{
		std::optional<std::vector<uint8_t>> encoded = ReadImportSource(context);
		if (!encoded)
		{
			if (outError)
				*outError = fmt::format("Could not read '{}'", FileSystem::ToUTF8(context.SourcePath));
			return false;
		}

		const TextureImportSettings settings = TextureImportSettings::FromJson(context.Settings, &result.Warnings);
		Ref<Texture> texture = Decode(*encoded, settings, FileSystem::ToUTF8(context.SourcePath.filename()), outError, context.Cancel, &result.Warnings);
		if (!texture)
			return false;

		result.Data = texture->Serialize();
		return true;
	}

	Ref<Texture> TextureImporter::Decode(std::span<const uint8_t> encoded, const TextureImportSettings& settings, const std::string& debugName, std::string* outError,
		const std::atomic<bool>* cancel, std::vector<std::string>* outWarnings)
	{
		auto fail = [outError, &debugName](const std::string& message) -> Ref<Texture>
		{
			if (outError)
				*outError = fmt::format("{}: {}", debugName, message);
			return nullptr;
		};
		auto cancelled = [cancel]() { return cancel && cancel->load(std::memory_order_relaxed); };

		if (cancelled())
			return fail(TextureCooker::c_CancelledError);
		if (encoded.empty() || encoded.size() > static_cast<size_t>(INT_MAX))
			return fail("image data is empty or too large");

		const stbi_uc* data = encoded.data();
		const int length = static_cast<int>(encoded.size());
		int width = 0;
		int height = 0;
		int sourceChannels = 0;
		if (!stbi_info_from_memory(data, length, &width, &height, &sourceChannels))
			return fail(fmt::format("unsupported or corrupt image ({})", GetDecodeFailureReason()));
		if (width <= 0 || height <= 0 || static_cast<uint64_t>(width) * static_cast<uint64_t>(height) > c_MaxDecodedPixels)
			return fail(fmt::format("image size {}x{} is not supported", width, height));

		const uint32_t sourceWidth = static_cast<uint32_t>(width);
		const uint32_t sourceHeight = static_cast<uint32_t>(height);
		const glm::uvec2 targetSize = CalculateTargetSize(sourceWidth, sourceHeight, settings.MaxSize);
		const bool resize = targetSize.x != sourceWidth || targetSize.y != sourceHeight;
		const int outputWidth = static_cast<int>(targetSize.x);
		const int outputHeight = static_cast<int>(targetSize.y);
		const size_t targetPixels = static_cast<size_t>(targetSize.x) * targetSize.y;

		TextureSpecification specification;
		specification.Filter = settings.Filter;
		specification.Wrap = settings.Wrap;
		specification.DebugName = debugName;
		std::vector<TextureMip> mips;
		std::string error;

		// Peak memory is the decoded image plus the final level 0 and the levels being cooked: stb's buffer is consumed
		// directly by the resize, never copied in between.
		int decodedWidth = 0;
		int decodedHeight = 0;
		int ignoredChannels = 0;
		if (settings.Usage == TextureUsage::HDR)
		{
			// LDR sources are converted to linear values with the sRGB-like gamma stb_image applies (2.2).
			std::unique_ptr<float, StbImageDeleter> decoded(stbi_loadf_from_memory(data, length, &decodedWidth, &decodedHeight, &ignoredChannels, 4));
			if (!decoded)
				return fail(fmt::format("decoding failed ({})", GetDecodeFailureReason()));
			if (decodedWidth != width || decodedHeight != height)
				return fail("decoded size differs from the image header");
			if (cancelled())
				return fail(TextureCooker::c_CancelledError);
			// The sun goes before the resize and the clamp to half floats: both would spread or cut what it gives.
			if (settings.RemoveSun)
			{
				const std::span<float> pixels(decoded.get(), static_cast<size_t>(sourceWidth) * sourceHeight * 4);
				std::string reason;
				if (const std::optional<HDRSun::Sun> sun = HDRSun::Find(pixels, sourceWidth, sourceHeight, &reason))
					HDRSun::Remove(pixels, sourceWidth, sourceHeight, *sun);
				else if (outWarnings)
					outWarnings->push_back(fmt::format("Remove Sun found no sun to remove: {}", reason));
				if (cancelled())
					return fail(TextureCooker::c_CancelledError);
			}

			TextureCooker::FloatImage level0;
			level0.Width = targetSize.x;
			level0.Height = targetSize.y;
			if (resize)
			{
				level0.Pixels.resize(targetPixels * 4);
				if (!stbir_resize_float_linear(decoded.get(), width, height, 0, level0.Pixels.data(), outputWidth, outputHeight, 0, STBIR_4CHANNEL))
					return fail("resizing failed");
			}
			else
			{
				level0.Pixels.assign(decoded.get(), decoded.get() + targetPixels * 4);
			}
			decoded.reset();
			if (settings.FlipVertically)
				FlipRows(level0.Pixels, static_cast<size_t>(targetSize.x) * 4, targetSize.y);

			specification.Format = TextureFormat::RGBA16F;
			if (!TextureCooker::CookHDRLevels(std::move(level0), settings.GenerateMips, settings.Wrap, mips, &error, cancel))
				return fail(error);
		}
		else
		{
			// Only the channels the stored format needs are decoded: color keeps RGB or RGBA (gray becomes RGB, as sRGB
			// formats are color), normal maps XYZ, data its own channels (gray and alpha become RGBA).
			const bool makesAlpha = settings.Alpha != TextureAlpha::Image && settings.Usage != TextureUsage::NormalMap;
			uint32_t channels = makesAlpha ? 4 : GetDecodedChannels(settings.Usage, static_cast<uint32_t>(sourceChannels));
			std::unique_ptr<stbi_uc, StbImageDeleter> decoded(stbi_load_from_memory(data, length, &decodedWidth, &decodedHeight, &ignoredChannels,
				static_cast<int>(channels)));
			if (!decoded)
				return fail(fmt::format("decoding failed ({})", GetDecodeFailureReason()));
			if (decodedWidth != width || decodedHeight != height)
				return fail("decoded size differs from the image header");
			if (cancelled())
				return fail(TextureCooker::c_CancelledError);

			if (makesAlpha)
			{
				MakeAlpha(std::span<uint8_t>(decoded.get(), static_cast<size_t>(sourceWidth) * sourceHeight * 4), sourceWidth, sourceHeight, settings.Alpha);
				if (cancelled())
					return fail(TextureCooker::c_CancelledError);
			}

			const bool color = settings.Usage == TextureUsage::Color;
			TextureCooker::Image level0;
			level0.Width = targetSize.x;
			level0.Height = targetSize.y;
			level0.Channels = channels;
			if (resize)
			{
				level0.Pixels.resize(targetPixels * channels);
				// Color is filtered in linear space with alpha weighting; data and normals channel by channel.
				const stbir_pixel_layout layout = channels == 1 ? STBIR_1CHANNEL : channels == 3 ? STBIR_RGB : (color ? STBIR_RGBA : STBIR_4CHANNEL);
				const bool success = color
					? stbir_resize_uint8_srgb(decoded.get(), width, height, 0, level0.Pixels.data(), outputWidth, outputHeight, 0, layout) != nullptr
					: stbir_resize_uint8_linear(decoded.get(), width, height, 0, level0.Pixels.data(), outputWidth, outputHeight, 0, layout) != nullptr;
				if (!success)
					return fail("resizing failed");
			}
			else
			{
				level0.Pixels.assign(decoded.get(), decoded.get() + targetPixels * channels);
			}
			decoded.reset();
			if (settings.FlipVertically)
				FlipRows(level0.Pixels, static_cast<size_t>(targetSize.x) * channels, targetSize.y);
			// A DirectX normal map's +Y points down: inverted before the mips are filtered from it.
			if (settings.Usage == TextureUsage::NormalMap && settings.FlipGreen && channels >= 2)
			{
				for (size_t pixel = 1; pixel < level0.Pixels.size(); pixel += channels)
					level0.Pixels[pixel] = static_cast<uint8_t>(255 - level0.Pixels[pixel]);
			}

			// Data that is gray in color channels (a texture library's roughness map saved as RGB) is stored as one channel, as a
			// grayscale image is: half of BC7's bytes, and marked grayscale (sampled as (r, r, r, 1)), which tells material slots
			// it holds one value (AssetEdit::FindGrayscaleSharedMaps).
			if (settings.Usage == TextureUsage::Data && IsOpaqueGray(level0))
			{
				level0 = ToOneChannel(level0);
				channels = 1;
			}

			const bool hasAlpha = channels == 4 && HasTranslucentTexels(level0);
			specification.Format = ChooseFormat(settings, channels, hasAlpha);
			specification.Grayscale = GetTextureFormatInfo(specification.Format).Channels == 1;

			TextureCooker::CookSettings cook;
			cook.Format = specification.Format;
			cook.GenerateMips = settings.GenerateMips;
			cook.SRGB = color;
			cook.AlphaWeighted = color && hasAlpha;
			cook.NormalMap = settings.Usage == TextureUsage::NormalMap;
			cook.Wrap = settings.Wrap;
			cook.FlipbookCells = glm::uvec2(settings.FlipbookColumns, settings.FlipbookRows);
			if (cook.FlipbookCells != glm::uvec2(1))
			{
				// A grid that does not divide the image (after MaxSize) cooks as an ordinary image, said in a warning: the texture
				// keeps working, only its distant mips blend neighboring frames.
				const uint32_t imageWidth = level0.Width;
				const uint32_t imageHeight = level0.Height;
				if (imageWidth % cook.FlipbookCells.x != 0 || imageHeight % cook.FlipbookCells.y != 0)
				{
					if (outWarnings)
					{
						outWarnings->push_back(fmt::format("Flipbook Columns {} and Rows {} do not divide the {} x {} image into whole frames: its mips are "
							"made over the whole image, so distant particles blend neighboring frames. Use a grid that divides it, or resize the "
							"image (MaxSize included)", cook.FlipbookCells.x, cook.FlipbookCells.y, imageWidth, imageHeight));
					}
					cook.FlipbookCells = glm::uvec2(1);
				}
				else if (settings.GenerateMips && outWarnings)
				{
					// Frames of an odd size (or small ones) stop their mips early: far particles then alias without TAA.
					const uint32_t levels = TextureCooker::CalculateFlipbookMipCount(imageWidth, imageHeight, cook.FlipbookCells);
					const uint32_t frameWidth = imageWidth / cook.FlipbookCells.x;
					const uint32_t frameHeight = imageHeight / cook.FlipbookCells.y;
					if (std::max(frameWidth, frameHeight) >> (levels - 1) >= 2 * TextureCooker::c_MinFlipbookCellTexels)
					{
						outWarnings->push_back(fmt::format("Flipbook frames of {} x {} texels stop making smaller mip levels at {} x {} (a frame's "
							"sides must stay even): distant particles may shimmer. Frames of a power of two (an image of 1024 or 2048 texels) "
							"make every level", frameWidth, frameHeight, frameWidth >> (levels - 1), frameHeight >> (levels - 1)));
					}
				}
			}
			// Fast's BC7 tries only the single-subset modes (6, and 5 when alpha varies), which keep a block's colors on one
			// line through RGB space as BC1 does. Color mostly follows such lines; the channels of data vary independently,
			// and a metallic edge would shift the roughness beside it (see ChooseFormat), so data is searched in full at
			// either quality.
			cook.HighQuality = settings.Quality == TextureQuality::High || settings.Usage == TextureUsage::Data;
			cook.Cancel = cancel;
			if (!TextureCooker::CookLevels(std::move(level0), cook, mips, &error))
				return fail(error);
		}

		Ref<Texture> texture = Texture::Create(specification, std::move(mips), &error);
		if (!texture)
			return fail(error);
		return texture;
	}

	TextureFormat TextureImporter::ChooseFormat(const TextureImportSettings& settings, uint32_t channels, bool hasAlpha)
	{
		const bool compress = settings.Compression == TextureCompression::Auto;
		switch (settings.Usage)
		{
			case TextureUsage::Color:
				if (!compress)
					return TextureFormat::RGBA8SRGB;
				// Fast trades quality for time and size where it can: opaque color as BC1 (half of BC7's bytes, colors on one
				// line per block). Alpha needs BC7 (BC3's color is BC1's).
				return settings.Quality == TextureQuality::Fast && !hasAlpha ? TextureFormat::BC1SRGB : TextureFormat::BC7SRGB;
			case TextureUsage::NormalMap:
				return compress ? TextureFormat::BC5 : TextureFormat::RGBA8;
			case TextureUsage::Data:
				// The channels of data vary independently (occlusion, roughness and metallic in one texture), which BC1 and
				// BC3 cannot store (the colors of one of their blocks lie on a line through RGB space, so a metallic edge
				// inside a block would shift the roughness next to it by up to a sixth); BC7 can, with partitions and a
				// channel stored apart. One channel is BC4.
				if (channels == 1)
					return compress ? TextureFormat::BC4 : TextureFormat::R8;
				return compress ? TextureFormat::BC7 : TextureFormat::RGBA8;
			case TextureUsage::HDR:
				return TextureFormat::RGBA16F;
		}
		return TextureFormat::RGBA8;
	}

}
