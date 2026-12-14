#pragma once

#include <Strata/Core/UUID.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorContext;

	// Entity > Array...: copies of the selection in a row or around a point, through entity.array. The person gives the
	// count, the step (an offset in the world, or a gap between the copies' bounds along an axis, the entities' own or the
	// world's), the turn per copy and what it turns about (the first entity's origin or the 3D cursor); the axes carry Strata's
	// names with the vertical marked ("Y (up)"), the vectors their X, Y and Z labels. Make Array runs the command (one undo
	// step), selects the originals and their copies (G moves the row) and closes; Cancel or Escape makes nothing (Escape
	// while a field is typed in only reverts the field). The entities are the selection when it opened. Draw it every frame.
	class ArrayDialog
	{
	public:
		enum class StepMode : uint8_t { Offset = 0, Gap };

		// What the fields hold; kept between openings, as Blender keeps an operator's last values.
		struct Fields
		{
			int Count = 4;
			StepMode Mode = StepMode::Gap;
			glm::vec3 Offset = glm::vec3(2.0f, 0.0f, 0.0f);
			float Gap = 0.0f;
			int Axis = 0;            // 0, 1, 2: X, Y, Z of the entities' own axes (or the world's)
			bool WorldAxes = false;
			glm::vec3 Rotation = glm::vec3(0.0f);
			bool AroundCursor = false;
		};

		void Open(std::vector<UUID> entities);
		void Draw(EditorContext& context, const EditorCommandRegistry& commands);
		bool IsOpen() const { return m_Open || m_OpenRequested; }
		Fields& GetFields() { return m_Fields; }
		// The entity.array parameters the fields give for the entities (what Make Array runs).
		nlohmann::json MakeParameters() const;
		// The last error the command gave (empty after a success, and when opened).
		const std::string& GetError() const { return m_Error; }

		// The modal's ImGui name (UI tests find its fields as "Array.Count", "Array.Gap"..., its buttons as "Array.Make" and
		// "Array.Cancel").
		static constexpr const char* c_PopupName = "Array##ArrayDialog";
	private:
		void Close();
	private:
		bool m_Open = false;
		bool m_OpenRequested = false;
		std::vector<UUID> m_Entities;
		Fields m_Fields;
		std::string m_Error;
	};

}
