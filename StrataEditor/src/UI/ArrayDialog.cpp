#include "UI/ArrayDialog.h"

#include "Editor/CommandJournal.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Reflection/PropertyJson.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace Strata
{

	namespace
	{

		// The fields' width and the dialog's text width, in text heights.
		constexpr float c_FieldWidthInFontSizes = 14.0f;
		constexpr float c_WrapInFontSizes = 26.0f;
		// The largest count the field offers: entity.array's limit.
		constexpr int c_MaxCount = 1000;

		nlohmann::json ToJson(const glm::vec3& value)
		{
			return nlohmann::json::array({ value.x, value.y, value.z });
		}

	}

	void ArrayDialog::Open(std::vector<UUID> entities)
	{
		m_Entities = std::move(entities);
		m_Error.clear();
		m_OpenRequested = !m_Entities.empty();
	}

	void ArrayDialog::Close()
	{
		m_Open = false;
		m_OpenRequested = false;
		m_Entities.clear();
		ImGui::CloseCurrentPopup();
	}

	nlohmann::json ArrayDialog::MakeParameters() const
	{
		nlohmann::json entities = nlohmann::json::array();
		for (const UUID id : m_Entities)
			entities.push_back(UUIDToJson(id));
		static constexpr const char* c_Axes[] = { "x", "y", "z" };
		nlohmann::json parameters = { { "entities", std::move(entities) }, { "count", m_Fields.Count } };
		if (m_Fields.Mode == StepMode::Offset)
		{
			parameters["offset"] = ToJson(m_Fields.Offset);
		}
		else
		{
			parameters["gap"] = m_Fields.Gap;
			parameters["axis"] = c_Axes[std::clamp(m_Fields.Axis, 0, 2)];
			parameters["space"] = m_Fields.WorldAxes ? "world" : "local";
		}
		if (m_Fields.Rotation != glm::vec3(0.0f))
		{
			parameters["rotation"] = ToJson(m_Fields.Rotation);
			parameters["around"] = m_Fields.AroundCursor ? "cursor" : "origin";
		}
		return parameters;
	}

	void ArrayDialog::Draw(EditorContext& context, const EditorCommandRegistry& commands)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(c_PopupName);
			m_OpenRequested = false;
		}
		bool open = true;
		m_Open = UI::BeginModal(c_PopupName, "Array", &open);
		if (!m_Open)
			return;
		if (!open)
		{
			Close();
			UI::EndModal();
			return;
		}

		const float fontSize = ImGui::GetFontSize();
		const float fieldWidth = fontSize * c_FieldWidthInFontSizes;
		ImGui::SetNextItemWidth(fieldWidth);
		ImGui::InputInt("Copies", &m_Fields.Count);
		m_Fields.Count = std::clamp(m_Fields.Count, 1, c_MaxCount);
		UI::ItemProbe::Record("Array.Count", true, 0, std::to_string(m_Fields.Count));

		ImGui::TextUnformatted("Step");
		ImGui::SameLine();
		if (ImGui::RadioButton("Gap between bounds", m_Fields.Mode == StepMode::Gap))
			m_Fields.Mode = StepMode::Gap;
		UI::ItemProbe::Record("Array.Mode.Gap");
		ImGui::SameLine();
		if (ImGui::RadioButton("Offset", m_Fields.Mode == StepMode::Offset))
			m_Fields.Mode = StepMode::Offset;
		UI::ItemProbe::Record("Array.Mode.Offset");
		if (m_Fields.Mode == StepMode::Gap)
		{
			ImGui::SetNextItemWidth(fieldWidth);
			ImGui::DragFloat("Gap (m)", &m_Fields.Gap, 0.01f, -1000.0f, 1000.0f, "%.3f");
			UI::ItemProbe::Record("Array.Gap", true, 0, fmt::format("{:g}", m_Fields.Gap));
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("The space between one copy's bounds and the next one's: 0 makes them touch");
			static constexpr const char* c_AxisNames[] = { "X", "Y", "Z" };
			ImGui::TextUnformatted("Along");
			for (int axis = 0; axis < 3; axis++)
			{
				ImGui::SameLine();
				if (ImGui::RadioButton(c_AxisNames[axis], m_Fields.Axis == axis))
					m_Fields.Axis = axis;
				UI::ItemProbe::Record(fmt::format("Array.Axis.{}", c_AxisNames[axis]));
			}
			ImGui::SameLine();
			ImGui::Checkbox("World axes", &m_Fields.WorldAxes);
			UI::ItemProbe::Record("Array.WorldAxes");
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Off: along the entities' own axes, so a turned plank's copies follow it");
		}
		else
		{
			ImGui::SetNextItemWidth(fieldWidth);
			ImGui::DragFloat3("Offset (m)", &m_Fields.Offset.x, 0.05f, -100000.0f, 100000.0f, "%.3f");
			UI::ItemProbe::Record("Array.Offset", true, 0, fmt::format("{:g}, {:g}, {:g}", m_Fields.Offset.x, m_Fields.Offset.y, m_Fields.Offset.z));
		}
		ImGui::SetNextItemWidth(fieldWidth);
		ImGui::DragFloat3("Turn per copy (\xc2\xb0)", &m_Fields.Rotation.x, 0.5f, -360.0f, 360.0f, "%.1f");
		UI::ItemProbe::Record("Array.Rotation", true, 0, fmt::format("{:g}, {:g}, {:g}", m_Fields.Rotation.x, m_Fields.Rotation.y, m_Fields.Rotation.z));
		ImGui::BeginDisabled(m_Fields.Rotation == glm::vec3(0.0f));
		ImGui::TextUnformatted("Around");
		ImGui::SameLine();
		if (ImGui::RadioButton("Origin", !m_Fields.AroundCursor))
			m_Fields.AroundCursor = false;
		UI::ItemProbe::Record("Array.Around.Origin");
		ImGui::SameLine();
		if (ImGui::RadioButton("3D Cursor", m_Fields.AroundCursor))
			m_Fields.AroundCursor = true;
		UI::ItemProbe::Record("Array.Around.Cursor");
		ImGui::EndDisabled();

		const float wrap = fontSize * c_WrapInFontSizes;
		if (!m_Error.empty())
		{
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
			ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().Error);
			ImGui::TextUnformatted(m_Error.c_str());
			ImGui::PopStyleColor();
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record("Array.Error", true, 0, m_Error);
		}
		ImGui::Spacing();

		// Cancel, then the primary button at the right end, as the editor's other dialogs place them.
		const char* confirm = "Make Array";
		const float buttons = UI::DialogButtonWidth("Cancel") + ImGui::GetStyle().ItemSpacing.x + UI::DialogButtonWidth(confirm);
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(wrap - buttons, 0.0f));
		// Escape cancels too: ImGui leaves modals open on it.
		if (UI::DialogButton("Array.Cancel", "Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
		{
			Close();
			UI::EndModal();
			return;
		}
		ImGui::SameLine();
		if (UI::DialogButton("Array.Make", confirm, true))
		{
			const EditorCommandResult result = commands.Execute(context, "entity.array", MakeParameters(), CommandOrigin { CommandSource::UI });
			if (result.Success)
				Close();
			else
				m_Error = result.Error;
		}
		UI::EndModal();
	}

}
