#include "stpch.h"
#include "Strata/Renderer/BlockoutMaterial.h"

#include "Strata/Asset/BuiltinAssets.h"

#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// sRGB values: a light concrete gray (0.40 linear albedo), quarter-meter lines a little darker and the meter's edges
		// (two texels, one on each side of the tile's seam) darker still, so the grid reads without looking like a drawing.
		constexpr uint8_t c_Surface = 170;
		constexpr uint8_t c_QuarterLine = 150;
		constexpr uint8_t c_MeterLine = 118;
		constexpr uint32_t c_QuarterTexels = BlockoutMaterial::c_GridTexels / 4;

		bool IsMeterLine(uint32_t texel)
		{
			return texel == 0 || texel == BlockoutMaterial::c_GridTexels - 1;
		}

		bool IsQuarterLine(uint32_t texel)
		{
			return texel % c_QuarterTexels == 0;
		}

	}

	namespace BlockoutMaterial
	{

		Ref<Texture> CreateGridTexture()
		{
			TextureMip level0;
			level0.Width = c_GridTexels;
			level0.Height = c_GridTexels;
			level0.Data.reserve(static_cast<size_t>(c_GridTexels) * c_GridTexels * 4);
			for (uint32_t y = 0; y < c_GridTexels; y++)
			{
				for (uint32_t x = 0; x < c_GridTexels; x++)
				{
					uint8_t value = c_Surface;
					if (IsMeterLine(x) || IsMeterLine(y))
						value = c_MeterLine;
					else if (IsQuarterLine(x) || IsQuarterLine(y))
						value = c_QuarterLine;
					level0.Data.insert(level0.Data.end(), { value, value, value, 255 });
				}
			}

			TextureSpecification specification;
			specification.Format = TextureFormat::RGBA8SRGB;
			specification.Filter = TextureFilter::Linear;
			specification.Wrap = TextureWrap::Repeat;
			specification.DebugName = "BlockoutGrid";
			std::vector<TextureMip> mips;
			mips.push_back(std::move(level0));
			// The chain is built from a valid level 0 of a supported format: it cannot fail.
			const bool generated = TextureUtils::GenerateMips(mips, specification.Format, false);
			ST_CORE_VERIFY(generated, "The blockout grid's mip chain could not be built");
			std::string error;
			Ref<Texture> texture = Texture::Create(specification, std::move(mips), &error);
			ST_CORE_VERIFY(texture, "The blockout grid texture could not be created: {}", error);
			return texture;
		}

		MaterialProperties GetProperties()
		{
			MaterialProperties properties;
			properties.BaseColor = glm::vec4(1.0f);
			properties.BaseColorMap = BuiltinAssets::BlockoutGridTexture;
			properties.Metallic = 0.0f;
			properties.Roughness = 0.8f;
			properties.UVProjection = MaterialUVProjection::BoxObject;
			properties.UVTiling = glm::vec2(1.0f);
			return properties;
		}

	}

}
