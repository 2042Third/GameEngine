#include "UI/ArrayDialog.h"

#include "Editor/CommandJournal.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "UI/FieldDrag.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

namespace Strata
{

	namespace
	{

		// The labels' column and the dialog's width, in text heights.
		constexpr float c_LabelWidthInFontSizes = 8.0f;
		constexpr float c_WrapInFontSizes = 28.0f;

		constexpr const char* c_CopiesTooltip = "New entities besides the selection: five posts in a row are the post and 4 copies";
		constexpr const char* c_GapTooltip = "The space between one copy's bounds and the next one's: 0 makes them touch";
		constexpr const char* c_AlongTooltip = "The axis the copies follow; Strata's Y is up (Blender's Z)";
		constexpr const char* c_OffsetTooltip = "The step from one copy to the next along the world's axes; Y is up";
		constexpr const char* c_TurnTooltip = "Degrees each copy turns from the one before, about the world's axes: Y turns about the vertical (a ring of "
			"columns)";
		constexpr const char* c_AroundTooltip = "What the copies turn about: the first selected entity's origin, or the 3D cursor";

		// The Offset and Turn rows: a vector with its X, Y and Z labels in the axis colors, as the Inspector shows them.
		const PropertyInfo& GetVectorProperty(const char* name)
		{
			static const PropertyInfo s_Offset = []
			{
				PropertyInfo property;
				property.Name = "Offset";
				property.DisplayName = "Offset";
				property.Type = PropertyType::Vec3;
				property.Min = -100000.0f;
				property.Max = 100000.0f;
				property.Speed = 0.05f;
				return property;
			}();
			static const PropertyInfo s_Turn = []
			{
				PropertyInfo property;
				property.Name = "Turn";
				property.DisplayName = "Turn";
				property.Type = PropertyType::Vec3;
				property.Min = -360.0f;
				property.Max = 360.0f;
				property.Speed = 0.5f;
				return property;
			}();
			return std::string_view(name) == "Turn" ? s_Turn : s_Offset;
		}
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

		// An item active when the frame began (a field being typed in) takes Escape for itself: it reverts the field, and the
		// dialog stays. Asked before the fields draw, since the field lets go of the key in its own draw.
		const bool editing = ImGui::IsAnyItemActive();
		const float fontSize = ImGui::GetFontSize();
		const float wrap = fontSize * c_WrapInFontSizes;
		const float labelWidth = fontSize * c_LabelWidthInFontSizes;
		Scene& scene = *context.GetActiveScene();
		// Labels left, fields right, the table as wide as the dialog's text (the dialog sizes to its contents).
		if (ImGui::BeginTable("ArrayFields", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings, ImVec2(wrap, 0.0f)))
		{
			ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, labelWidth);
			ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthStretch);
			auto row = [](const char* label, const char* tooltip)
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted(label);
				if (tooltip)
					UI::ItemTooltip(tooltip);
				ImGui::TableNextColumn();
			};
			auto tooltip = [](const char* text) { UI::ItemTooltip(text); };

			row("Copies", c_CopiesTooltip);
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::InputInt("##Count", &m_Fields.Count);
			m_Fields.Count = std::clamp(m_Fields.Count, 1, c_MaxCount);
			UI::ItemProbe::Record("Array.Count", true, 0, std::to_string(m_Fields.Count));
			tooltip(c_CopiesTooltip);

			row("Step", nullptr);
			if (ImGui::RadioButton("Gap between bounds", m_Fields.Mode == StepMode::Gap))
				m_Fields.Mode = StepMode::Gap;
			UI::ItemProbe::Record("Array.Mode.Gap");
			tooltip("Each copy as far from the one before as its own size and the gap: a row of touching planks whatever their size");
			ImGui::SameLine();
			if (ImGui::RadioButton("Offset", m_Fields.Mode == StepMode::Offset))
				m_Fields.Mode = StepMode::Offset;
			UI::ItemProbe::Record("Array.Mode.Offset");
			tooltip("Each copy this far from the one before, in metres along the world's axes");
			if (m_Fields.Mode == StepMode::Gap)
			{
				row("Gap (m)", c_GapTooltip);
				ImGui::SetNextItemWidth(-FLT_MIN);
				const float shown = m_Fields.Gap;
				ImGui::DragFloat("##Gap", &m_Fields.Gap, 0.01f, -1000.0f, 1000.0f, "%.3f");
				if (const std::optional<PropertyValue> start = UI::FieldDrag::TrackLastItem(shown))
					m_Fields.Gap = std::get<float>(*start); // The drag was cancelled
				UI::ItemProbe::Record("Array.Gap", true, 0, fmt::format("{:g}", m_Fields.Gap));
				tooltip(c_GapTooltip);
				// Strata's axes, with the vertical named: a Blender user's Z is Strata's Y.
				row("Along", c_AlongTooltip);
				static constexpr const char* c_AxisNames[] = { "X", "Y", "Z" };
				static constexpr const char* c_AxisLabels[] = { "X", "Y (up)", "Z" };
				for (int axis = 0; axis < 3; axis++)
				{
					if (axis > 0)
						ImGui::SameLine();
					if (ImGui::RadioButton(c_AxisLabels[axis], m_Fields.Axis == axis))
						m_Fields.Axis = axis;
					UI::ItemProbe::Record(fmt::format("Array.Axis.{}", c_AxisNames[axis]));
					tooltip(c_AlongTooltip);
				}
				row("Axes", nullptr);
				if (ImGui::RadioButton("Its own", !m_Fields.WorldAxes))
					m_Fields.WorldAxes = false;
				UI::ItemProbe::Record("Array.Space.Own");
				tooltip("Along the entities' own axes and bounds, so a turned plank's copies follow it");
				ImGui::SameLine();
				if (ImGui::RadioButton("The world's", m_Fields.WorldAxes))
					m_Fields.WorldAxes = true;
				UI::ItemProbe::Record("Array.Space.World");
				tooltip("Along the world's axes, by the size of the entities' box in the world");
			}
			else
			{
				row("Offset (m)", c_OffsetTooltip);
				PropertyValue offset = m_Fields.Offset;
				PropertyWidgetOptions options;
				options.ProbeKey = "Array.Offset";
				DrawPropertyWidget(GetVectorProperty("Offset"), offset, scene, options);
				m_Fields.Offset = std::get<glm::vec3>(offset);
			}
			row("Turn per copy (\xc2\xb0)", c_TurnTooltip);
			PropertyValue turn = m_Fields.Rotation;
			PropertyWidgetOptions turnOptions;
			turnOptions.ProbeKey = "Array.Rotation";
			DrawPropertyWidget(GetVectorProperty("Turn"), turn, scene, turnOptions);
			m_Fields.Rotation = std::get<glm::vec3>(turn);

			const bool turns = m_Fields.Rotation != glm::vec3(0.0f);
			row("Around", c_AroundTooltip);
			ImGui::BeginDisabled(!turns);
			if (ImGui::RadioButton("Its origin", !m_Fields.AroundCursor))
				m_Fields.AroundCursor = false;
			UI::ItemProbe::Record("Array.Around.Origin", turns);
			tooltip(c_AroundTooltip);
			ImGui::SameLine();
			if (ImGui::RadioButton("3D Cursor", m_Fields.AroundCursor))
				m_Fields.AroundCursor = true;
			UI::ItemProbe::Record("Array.Around.Cursor", turns);
			tooltip(c_AroundTooltip);
			ImGui::EndDisabled();
			ImGui::EndTable();
		}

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
		// Escape cancels too (ImGui leaves modals open on it), unless a field was being typed in.
		if (UI::DialogButton("Array.Cancel", "Cancel") || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && !ImGui::IsAnyItemActive()))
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
			{
				// The row is the selection, the originals and every copy, as after Blender's Array: G moves it, Delete removes it.
				std::vector<UUID> row = m_Entities;
				if (const nlohmann::json* copies = result.Value.is_object() ? JsonUtils::Find(result.Value, "entities") : nullptr; copies && copies->is_array())
				{
					for (const nlohmann::json& id : *copies)
					{
						if (const std::optional<UUID> copy = UUIDFromJson(id))
							row.push_back(*copy);
					}
				}
				context.SetSelection(row);
				Close();
			}
			else
			{
				m_Error = result.Error;
			}
		}
		UI::EndModal();
	}

}
