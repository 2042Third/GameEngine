#include "Renderer/PictureCanvas.h"

#include "Strata/Renderer/Font.h"
#include "Strata/Renderer/FontAtlas.h"
#include "Strata/Renderer/ImageWriter.h"
#include "Strata/Renderer/TextLayout.h"

#include <algorithm>
#include <cmath>

namespace Strata::Tests
{

	namespace
	{

		// A glyph's distance field (FontFace::RasterizeGlyph) at a place of its page in texels, filtered between the four around it.
		float SampleDistance(const std::vector<uint8_t>& page, const glm::vec2& position)
		{
			const glm::vec2 corner = position - 0.5f;
			const glm::ivec2 base(static_cast<int>(std::floor(corner.x)), static_cast<int>(std::floor(corner.y)));
			const glm::vec2 fraction = corner - glm::vec2(base);
			const auto load = [&](int x, int y)
			{
				const int last = static_cast<int>(FontAtlas::c_PageSize) - 1;
				return static_cast<float>(page[static_cast<size_t>(std::clamp(y, 0, last)) * FontAtlas::c_PageSize + static_cast<size_t>(std::clamp(x, 0, last))]);
			};
			const float top = glm::mix(load(base.x, base.y), load(base.x + 1, base.y), fraction.x);
			const float bottom = glm::mix(load(base.x, base.y + 1), load(base.x + 1, base.y + 1), fraction.x);
			return glm::mix(top, bottom, fraction.y);
		}

	}

	PictureCanvas::PictureCanvas(const glm::uvec2& size, const glm::u8vec3& color)
		: m_Size(size), m_Pixels(static_cast<size_t>(size.x) * size.y, color), m_Font(FontAtlas::Create(Font::GetDefault()))
	{
	}

	PictureCanvas::~PictureCanvas() = default;

	glm::u8vec3 PictureCanvas::GetPixel(const glm::uvec2& position) const
	{
		if (position.x >= m_Size.x || position.y >= m_Size.y)
			return glm::u8vec3(0);
		return m_Pixels[static_cast<size_t>(position.y) * m_Size.x + position.x];
	}

	void PictureCanvas::DrawRectangle(const glm::ivec2& position, const glm::uvec2& size, const glm::u8vec3& color)
	{
		const glm::ivec2 minimum = glm::max(position, glm::ivec2(0));
		const glm::ivec2 maximum = glm::min(position + glm::ivec2(size), glm::ivec2(m_Size));
		for (int y = minimum.y; y < maximum.y; y++)
		{
			for (int x = minimum.x; x < maximum.x; x++)
				m_Pixels[static_cast<size_t>(y) * m_Size.x + static_cast<size_t>(x)] = color;
		}
	}

	void PictureCanvas::DrawPicture(const glm::ivec2& position, const glm::uvec2& size, const std::vector<glm::u8vec3>& pixels)
	{
		if (pixels.size() != static_cast<size_t>(size.x) * size.y)
			return;
		const glm::ivec2 minimum = glm::max(position, glm::ivec2(0));
		const glm::ivec2 maximum = glm::min(position + glm::ivec2(size), glm::ivec2(m_Size));
		for (int y = minimum.y; y < maximum.y; y++)
		{
			for (int x = minimum.x; x < maximum.x; x++)
			{
				m_Pixels[static_cast<size_t>(y) * m_Size.x + static_cast<size_t>(x)] =
					pixels[static_cast<size_t>(y - position.y) * size.x + static_cast<size_t>(x - position.x)];
			}
		}
	}

	uint32_t PictureCanvas::WriteText(const glm::ivec2& position, float height, std::string_view text, const glm::u8vec3& color, uint32_t wrapWidth)
	{
		if (!m_Font || !(height > 0.0f))
			return 0;
		m_Font->BeginFrame();
		TextShapeOptions options;
		options.WrapWidth = static_cast<float>(wrapWidth) / height;
		ShapedText shaped;
		ShapeText(m_Font->GetFace(), text, options, shaped);
		TextLayout layout;
		m_Font->Resolve(shaped, layout);
		// The field rises by 128 over c_DistancePadding texels toward the inside: a pixel's step of it is one pixel of coverage.
		constexpr float c_OnEdge = 128.0f;
		const float perPixel = c_OnEdge / static_cast<float>(FontAtlas::c_DistancePadding) * FontAtlas::c_GlyphEmSize / height;
		for (const TextGlyphQuad& quad : layout.Quads)
		{
			// The quad in the image: em units with +Y up become pixels with +Y down.
			const glm::vec2 minimum = glm::vec2(position) + glm::vec2(quad.Min.x, -quad.Max.y) * height;
			const glm::vec2 maximum = glm::vec2(position) + glm::vec2(quad.Max.x, -quad.Min.y) * height;
			const glm::vec2 texels = glm::vec2(quad.AtlasSize) / glm::max(maximum - minimum, glm::vec2(1e-6f));
			const std::vector<uint8_t>& page = m_Font->GetPagePixels(quad.Page);
			const glm::ivec2 first = glm::max(glm::ivec2(glm::floor(minimum)), glm::ivec2(0));
			const glm::ivec2 end = glm::min(glm::ivec2(glm::ceil(maximum)), glm::ivec2(m_Size));
			for (int y = first.y; y < end.y; y++)
			{
				for (int x = first.x; x < end.x; x++)
				{
					const glm::vec2 inside = glm::vec2(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f) - minimum;
					const glm::vec2 texel = inside * texels;
					if (texel.x < 0.0f || texel.y < 0.0f || texel.x > static_cast<float>(quad.AtlasSize.x) || texel.y > static_cast<float>(quad.AtlasSize.y))
						continue;
					const float distance = SampleDistance(page, glm::vec2(quad.AtlasPosition) + texel);
					const float coverage = std::clamp((distance - c_OnEdge) / perPixel + 0.5f, 0.0f, 1.0f);
					glm::u8vec3& pixel = m_Pixels[static_cast<size_t>(y) * m_Size.x + static_cast<size_t>(x)];
					pixel = glm::u8vec3(glm::mix(glm::vec3(pixel), glm::vec3(color), coverage) + 0.5f);
				}
			}
		}
		return static_cast<uint32_t>(std::ceil(shaped.Height * height));
	}

	bool PictureCanvas::SavePNG(const std::filesystem::path& path, std::string* outError) const
	{
		ReadbackImage image;
		image.Width = m_Size.x;
		image.Height = m_Size.y;
		image.Format = nvrhi::Format::SRGBA8_UNORM;
		image.BytesPerPixel = 4;
		image.Pixels.reserve(m_Pixels.size() * 4);
		for (const glm::u8vec3& pixel : m_Pixels)
		{
			image.Pixels.push_back(pixel.r);
			image.Pixels.push_back(pixel.g);
			image.Pixels.push_back(pixel.b);
			image.Pixels.push_back(255);
		}
		return ImageWriter::SavePNG(image, path, true, outError);
	}

}
