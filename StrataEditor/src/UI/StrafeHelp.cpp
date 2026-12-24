#include "UI/StrafeHelp.h"

#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Scripting/ScriptEngine.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <string>

namespace Strata
{

	namespace
	{

		constexpr const char* c_LinesPopup = "Lines for the Script##StrafeHelp";
		constexpr float c_WidthInFontSizes = 46.0f;
		// The person may have been in their code editor.
		constexpr std::chrono::seconds c_OldAfter { 3 };

	}

	void StrafeHelp::Refresh(EditorPanelContext& context, AssetHandle controller)
	{
		const uint64_t undoVersion = context.Context.GetUndoStack().GetVersion();
		const uint64_t scriptLoads = context.Context.GetScriptEngine() ? context.Context.GetScriptEngine()->GetLoadCount() : 0;
		const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		const bool looksAgain = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && now - m_Read > c_OldAfter;
		if (m_Found && !looksAgain && m_Controller == controller && m_UndoVersion == undoVersion && m_ScriptLoads == scriptLoads)
			return;
		m_Strafe = PlayerStrafe::Find(context.Context, controller);
		m_Found = true;
		m_Controller = controller;
		m_UndoVersion = undoVersion;
		m_ScriptLoads = scriptLoads;
		m_Read = now;
	}

	void StrafeHelp::AddAimAction(EditorPanelContext& context)
	{
		if (!m_Strafe.HasAimMap && !RunEditorCommand(context.Context, context.Commands, "inputActions.setMap", { { "map", PlayerStrafe::c_AimMap } }).is_object())
			return;
		RunEditorCommand(context.Context, context.Commands, "inputActions.setAction",
			{ { "action", PlayerStrafe::c_AimAction }, { "kind", "Button" }, { "bindings", PlayerStrafe::GetAimControls() } });
	}

	void StrafeHelp::Draw(EditorPanelContext& context, std::string_view key, AssetHandle controller)
	{
		Refresh(context, controller);
		const std::string id(key);
		ImGui::PushID(id.c_str());
		if (m_Strafe.Strafes && m_Strafe.HasAimAction)
		{
			const std::string text = fmt::format("Its script does that while Aim is held ({}): press Play, hold it and walk", m_Strafe.AimControls);
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(text.c_str());
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record(id + ".Ready", true, 0, text);
		}
		else if (m_Strafe.Strafes)
		{
			if (UI::DialogButton((id + ".AddAim").c_str(), "Add the Aim Action", true))
				AddAimAction(context);
			UI::ItemTooltip("The script reads the input action Gameplay/Aim, which the project does not have: the right mouse button and the left trigger");
		}
		else
		{
			if (m_Strafe.CanUpdate)
			{
				if (UI::DialogButton((id + ".Update").c_str(), "Update the Player Script", true))
					RunEditorCommand(context.Context, context.Commands, "script.updatePlayer");
				UI::ItemTooltip("Nobody changed the sample's player here: it takes today's, which faces where the camera looks while the right mouse button is held, and "
					"steps to the side and back. Undo takes it back, and the old files go to the trash");
				ImGui::SameLine();
			}
			if (UI::DialogButton((id + ".ShowLines").c_str(), "Show Me the Lines", !m_Strafe.CanUpdate))
				UI::OpenModal(c_LinesPopup);
			UI::ItemTooltip("The few lines that let your own script do it");
		}
		DrawLines(context, id);
		ImGui::PopID();
	}

	void StrafeHelp::DrawLines(EditorPanelContext& context, const std::string& key)
	{
		bool open = true;
		if (!UI::BeginModal(c_LinesPopup, "Steps to the Side and Back", &open))
			return;
		const float width = ImGui::GetFontSize() * c_WidthInFontSizes;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		const std::string where = m_Strafe.File.empty() ? std::string("Paste these lines at the end of OnUpdate in the script on the character's entity.")
			: fmt::format("Paste these lines at the end of OnUpdate in {} (the class {}), after the place where it turns the character.", m_Strafe.File, m_Strafe.Class);
		ImGui::TextUnformatted(where.c_str());
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record(key + ".Where", true, 0, where);
		ImGui::Spacing();

		const std::string lines(PlayerStrafe::c_Lines);
		UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
		const ImVec2 size(width, ImGui::CalcTextSize(lines.c_str()).y + ImGui::GetStyle().WindowPadding.y * 2.0f);
		if (ImGui::BeginChild("##Lines", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar))
			ImGui::TextUnformatted(lines.c_str());
		ImGui::EndChild();
		UI::ItemProbe::Record(key + ".Lines", true, 0, lines);
		ImGui::PopFont();
		ImGui::Spacing();

		if (m_Strafe.HasAimAction)
		{
			const std::string text = fmt::format("{}  The project has the action Aim ({})", Icons::Check, m_Strafe.AimControls);
			ImGui::TextColored(colors.TextSecondary, "%s", text.c_str());
			UI::ItemProbe::Record(key + ".HasAim", true, 0, text);
		}
		else
		{
			if (UI::DialogButton((key + ".AddAim").c_str(), "Add the Aim Action"))
				AddAimAction(context);
			UI::ItemTooltip("Adds Gameplay/Aim to the project's input actions: the right mouse button and the left trigger (inputActions.setAction)");
		}
		ImGui::Spacing();
		if (UI::DialogButton((key + ".Copy").c_str(), "Copy", true))
			ImGui::SetClipboardText(lines.c_str());
		ImGui::SameLine();
		if (UI::DialogButton((key + ".Open").c_str(), "Open the Script", false, !m_Strafe.File.empty()))
			RunEditorCommand(context.Context, context.Commands, "script.open", { { "file", m_Strafe.File }, { "line", m_Strafe.Line } });
		UI::ItemTooltip(m_Strafe.File.empty() ? "No script was found on the character" : "In your code editor, where it turns the character (script.open)");
		ImGui::SameLine();
		if (UI::DialogButton((key + ".Close").c_str(), "Close") || !open || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
			ImGui::CloseCurrentPopup();
		UI::EndModal();
	}

}
