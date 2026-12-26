#pragma once

#include "Strata/Core/Base.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{
	class FontAtlas;
}

namespace Strata::Tests
{

	// An sRGB image drawn on the CPU: pictures, rectangles and text in the engine's built-in font, saved as a PNG. What is drawn
	// beyond its edges is left out.
	class PictureCanvas
	{
	public:
		PictureCanvas(const glm::uvec2& size, const glm::u8vec3& color);
		~PictureCanvas();

		PictureCanvas(const PictureCanvas&) = delete;
		PictureCanvas& operator=(const PictureCanvas&) = delete;

		const glm::uvec2& GetSize() const { return m_Size; }
		glm::u8vec3 GetPixel(const glm::uvec2& position) const;

		void DrawRectangle(const glm::ivec2& position, const glm::uvec2& size, const glm::u8vec3& color);
		// `pixels`: size.x * size.y colors, rows top first.
		void DrawPicture(const glm::ivec2& position, const glm::uvec2& size, const std::vector<glm::u8vec3>& pixels);
		// UTF-8 text from its top left corner, `height` pixels an em, wrapped at `wrapWidth` pixels (0: not). Its height in pixels.
		uint32_t WriteText(const glm::ivec2& position, float height, std::string_view text, const glm::u8vec3& color, uint32_t wrapWidth = 0);

		bool SavePNG(const std::filesystem::path& path, std::string* outError = nullptr) const;

	private:
		glm::uvec2 m_Size { 0 };
		std::vector<glm::u8vec3> m_Pixels;
		Scope<FontAtlas> m_Font;
	};

}
