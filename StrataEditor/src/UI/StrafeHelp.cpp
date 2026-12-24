#include "UI/StrafeHelp.h"

#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Input/InputActionSet.h>
#include <Strata/Scripting/ScriptEngine.h>

#include <imgui.h>
#include <imgui_internal.h>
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
		constexpr double c_CopiedSeconds = 2.0;
		constexpr const char* c_ProblemsPanel = "Problems"; // EditorPanels::c_Problems

		void Text(const std::string& probe, const std::string& text)
		{
			// Where the place wraps its text, else at the window's edge.
			const bool wraps = ImGui::GetCurrentWindow()->DC.TextWrapPos >= 0.0f;
			if (!wraps)
				ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(text.c_str());
			if (!wraps)
				ImGui::PopTextWrapPos();
			UI::ItemProbe::Record(probe, true, 0, text);
		}

	}

	void StrafeHelp::Refresh(EditorPanelContext& context, AssetHandle controller)
	{
		const uint64_t undoVersion = context.Context.GetUndoStack().GetVersion();
		const uint64_t scriptLoads = context.Context.GetScriptEngine() ? context.Context.GetScriptEngine()->GetLoadCount() : 0;
		const uint64_t build = context.Context.GetScriptBuilder().GetLastResult().ID;
		const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		const bool looksAgain = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && now - m_Read > c_OldAfter;
		if (m_Found && !looksAgain && m_Controller == controller && m_UndoVersion == undoVersion && m_ScriptLoads == scriptLoads && m_Build == build)
			return;
		m_Strafe = PlayerStrafe::Find(context.Context, controller);
		m_Outdated = context.Context.GetPlayBuildReason().has_value();
		m_Found = true;
		m_Controller = controller;
		m_UndoVersion = undoVersion;
		m_ScriptLoads = scriptLoads;
		m_Build = build;
		m_Read = now;
	}

	void StrafeHelp::AddAimAction(EditorPanelContext& context)
	{
		if (!m_Strafe.HasAimMap && !RunEditorCommand(context.Context, context.Commands, "inputActions.setMap", { { "map", PlayerStrafe::c_AimMap } }).is_object())
			return;
		RunEditorCommand(context.Context, context.Commands, "inputActions.setAction",
			{ { "action", PlayerStrafe::c_AimAction }, { "kind", "Button" }, { "bindings", PlayerStrafe::GetAimControls() } });
	}

	void StrafeHelp::Draw(EditorPanelContext& context, std::string_view key, AssetHandle controller, bool explains)
	{
		if (context.Context.IsPlaying())
			m_Played = true;
		else if (m_Played)
			m_Ended = true;
		Refresh(context, controller);
		m_Ready = false;
		const std::string id(key);
		ImGui::PushID(id.c_str());
		if (HasUpdated())
			Text(id + ".Updated", fmt::format("{}  The player's script is today's now.", Icons::Check));
		if (!m_Strafe.Strafes)
		{
			DrawMissing(context, id, explains);
		}
		else if (!m_Strafe.HasAimAction)
		{
			if (explains)
				Text(id + ".Why", "The character's script reads the input action Aim (Gameplay/Aim), which the project does not have yet.");
			if (UI::DialogButton((id + ".AddAim").c_str(), "Add the Aim Action", true))
				AddAimAction(context);
			UI::ItemTooltip("The script reads the input action Gameplay/Aim, which the project does not have: the right mouse button and the left trigger");
		}
		else if (m_Strafe.AimControls.empty())
		{
			Text(id + ".Unbound", "The character steps to the side and back while the player holds Aim (Gameplay/Aim), and no key or button is bound to it yet.");
			if (context.Shell && UI::LinkButton((id + ".InputActions").c_str(), "Bind one in Project Settings > Input Actions", Icons::ArrowRight))
			{
				context.Shell->ShowProjectSettings(InputActionSet::c_SectionId);
				// A dialog this is drawn in would lie over it.
				if (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_Popup)
					ImGui::CloseCurrentPopup();
			}
		}
		else if (!context.Context.IsPlaying())
		{
			m_Ready = true;
			Text(id + ".Ready", fmt::format("In the game, hold {} (Aim) and walk to the side or back.", m_Strafe.AimNames));
		}
		else if (!DrawBuild(context, id))
		{
			m_Ready = true;
			Text(id + ".Ready", fmt::format("The running game has it: hold {} (Aim) and walk to the side or back.", m_Strafe.AimNames));
		}
		DrawLines(context, id);
		ImGui::PopID();
	}

	void StrafeHelp::DrawMissing(EditorPanelContext& context, const std::string& key, bool explains)
	{
		if (explains)
		{
			Text(key + ".Why", m_Strafe.CanUpdate ? "In the game it does not show yet: the player's script always turns the robot to where it walks. The sample's player of today "
				"faces where the camera looks while the player aims."
				: "In the game it shows only while the character moves without turning to where it walks, for example while the player aims. That is up to its script.");
		}
		if (m_Strafe.CanUpdate)
		{
			if (UI::DialogButton((key + ".Update").c_str(), "Update the Player Script", true)
				&& RunEditorCommand(context.Context, context.Commands, "script.updatePlayer").is_object())
			{
				m_Updated = true;
				m_Played = context.Context.IsPlaying();
				m_Ended = false;
				// Play builds it; a game that runs already takes it as it is built.
				if (m_Played && !context.Context.GetScriptBuilder().IsRunning())
					RunEditorCommandDeferred(context.Runner, context.Context, context.Commands, "script.build");
			}
			UI::ItemTooltip("Nobody changed the sample's player here: it takes today's, which faces where the camera looks while the right mouse button is held, and "
				"steps to the side and back. Undo takes it back, and the old files go to the trash");
			ImGui::SameLine();
		}
		if (UI::DialogButton((key + ".ShowLines").c_str(), "Show Me the Lines", !m_Strafe.CanUpdate))
			UI::OpenModal(c_LinesPopup);
		UI::ItemTooltip("The few lines that let your own script do it");
	}

	bool StrafeHelp::DrawBuild(EditorPanelContext& context, const std::string& key)
	{
		const ScriptBuilder& builder = context.Context.GetScriptBuilder();
		if (builder.IsRunning())
		{
			Text(key + ".Building", "The script is being built for the running game...");
			return true;
		}
		if (!m_Outdated)
			return false;
		const bool failed = m_Build != 0 && !builder.GetLastResult().Success && !builder.GetLastResult().Cancelled;
		if (failed)
			Text(key + ".BuildFailed", "The script did not build, so the running game keeps the one of before. The Problems panel lists why.");
		else
			Text(key + ".Outdated", "The running game still has the script of before.");
		if (UI::DialogButton((key + ".Build").c_str(), failed ? "Build Again" : "Build It Now", !failed))
			RunEditorCommandDeferred(context.Runner, context.Context, context.Commands, "script.build");
		UI::ItemTooltip("Builds the scripts and gives them to the running game (script.build)");
		if (failed && context.Shell)
		{
			ImGui::SameLine();
			if (UI::DialogButton((key + ".Problems").c_str(), "Show Problems", true))
			{
				context.Shell->ShowPanel(c_ProblemsPanel);
				if (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_Popup)
					ImGui::CloseCurrentPopup();
			}
		}
		return true;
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

		// The lines cannot do that: every script moves its character in its own way.
		const std::string reach = m_Strafe.Reach > 0.0f
			? fmt::format("While it aims, let it move no faster than its steps reach, or its feet slide: {:.1f} m a second with these clips. That is the speed the script gives Move.", m_Strafe.Reach)
			: std::string("While it aims, let it move no faster than its steps reach, or its feet slide. That is the speed the script gives Move.");
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		ImGui::TextUnformatted(reach.c_str());
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record(key + ".Reach", true, 0, reach);
		ImGui::Spacing();

		if (m_Strafe.HasAimAction)
		{
			const std::string text = fmt::format("{}  The project has the action Aim ({})", Icons::Check, m_Strafe.AimNames.empty() ? "nothing is bound to it yet" : m_Strafe.AimNames);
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
		const bool copied = ImGui::GetTime() < m_CopiedUntil;
		if (UI::DialogButton((key + ".Copy").c_str(), copied ? "Copied" : "Copy", true))
		{
			ImGui::SetClipboardText(lines.c_str());
			m_CopiedUntil = ImGui::GetTime() + c_CopiedSeconds;
		}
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
