#include "Panels/ViewportVFXTool.h"

#include "Editor/EditorContext.h"
#include "Editor/VFXPreview.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/Log.h>

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>

namespace Strata
{

	namespace
	{

		constexpr std::array<float, 6> c_Speeds = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f };

		void RunPreview(const ViewportToolContext& context, const nlohmann::json& parameters)
		{
			RunEditorCommandDeferred(context.Panel.Runner, context.Panel.Context, context.Panel.Commands, "vfx.preview", parameters);
		}

		bool IsInside(const ImVec2& point, const ImVec2& min, const ImVec2& max)
		{
			return point.x >= min.x && point.y >= min.y && point.x < max.x && point.y < max.y;
		}

	}

	ViewportToolInput ViewportVFXTool::HandleInput(const ViewportToolContext& context)
	{
		if (!m_Shown || !context.Hovered || context.MouseClaimed)
			return {};
		// Presses on the bar are its buttons', never a pick or a camera drag.
		return { IsInside(ImGui::GetIO().MousePos, m_Min, m_Max), false };
	}

	void ViewportVFXTool::Reset(EditorContext&)
	{
		m_Shown = false;
	}

	bool ViewportVFXTool::Draw(const ViewportToolContext& context)
	{
		m_Shown = false;
		EditorContext& editor = context.GetEditor();
		const VFXPreview* preview = editor.FindVFXPreview();
		if (!preview || !context.ShowsHints || editor.IsPlaying() || (preview->GetPreviewedCount() == 0 && !preview->GetPlayAll()))
			return false;

		double time = 0.0;
		uint64_t spawned = 0;
		bool first = true;
		for (const VFXPreview::EffectStatus& status : preview->GetStatus())
		{
			if (first)
				time = status.Time;
			first = false;
			for (const uint64_t count : status.SpawnCounts)
				spawned += count;
		}
		const uint32_t previewed = preview->GetPreviewedCount();
		m_Status = fmt::format("{:.2f} s  {} {}, {} spawned", time, previewed, previewed == 1 ? "effect" : "effects", spawned);

		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		const float button = ImGui::GetFrameHeight();
		const float spacing = style.ItemSpacing.x * 0.5f;
		const float speedWidth = ImGui::CalcTextSize("0.25x").x + button + style.FramePadding.x * 2.0f;
		const float statusWidth = ImGui::CalcTextSize(m_Status.c_str()).x;
		const float chips = UI::ChipWidth(Icons::Box, "Bounds") + UI::ChipWidth(Icons::Layers, "All");
		const float padding = fontSize * 0.4f;
		const float width = padding * 2.0f + button * 3.0f + speedWidth + statusWidth + chips + spacing * 7.0f + style.ItemSpacing.x * 2.0f;
		const float height = button + padding * 2.0f;
		const float margin = fontSize * 0.6f;
		const glm::vec2 imageMax = context.ImageRect.Min + context.ImageRect.Size;
		m_Min = ImVec2(context.ImageRect.Min.x + margin, imageMax.y - margin - height);
		m_Max = ImVec2(m_Min.x + width, m_Min.y + height);
		if (m_Max.x > imageMax.x || m_Min.y < context.ImageRect.Min.y)
			return false;
		m_Shown = true;

		context.DrawList->AddRectFilled(m_Min, m_Max, UI::ToColorU32(colors.Overlay), style.FrameRounding);
		const ImVec2 cursor = ImGui::GetCursorScreenPos();
		ImGui::SetCursorScreenPos(ImVec2(m_Min.x + padding, m_Min.y + padding));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, style.ItemSpacing.y));

		const bool playing = preview->GetState() == VFXPreview::State::Playing;
		if (playing ? UI::IconButton("Viewport.VFX.Pause", Icons::Pause, "Pause the effects' preview")
			: UI::IconButton("Viewport.VFX.Play", Icons::Play, "Play the effects' preview"))
		{
			RunPreview(context, { { "action", playing ? "pause" : "play" } });
		}
		ImGui::SameLine();
		if (UI::IconButton("Viewport.VFX.Restart", Icons::RotateCcw, "Play the effects from their start"))
			RunPreview(context, { { "action", "restart" } });
		ImGui::SameLine();
		if (UI::IconButton("Viewport.VFX.Stop", Icons::Square, "Stop the preview and remove its particles"))
			RunPreview(context, { { "action", "stop" } });
		ImGui::SameLine();

		ImGui::SetNextItemWidth(speedWidth);
		const std::string speed = fmt::format("{:g}x", preview->GetSpeed());
		if (ImGui::BeginCombo("##VFXSpeed", speed.c_str()))
		{
			for (size_t i = 0; i < c_Speeds.size(); ++i)
			{
				const bool chosen = ImGui::Selectable(fmt::format("{:g}x", c_Speeds[i]).c_str(), preview->GetSpeed() == c_Speeds[i]);
				UI::ItemProbe::Record(fmt::format("Viewport.VFX.Speed.{}", i));
				if (chosen)
					RunPreview(context, { { "speed", c_Speeds[i] } });
			}
			ImGui::EndCombo();
		}
		ImGui::SetItemTooltip("How fast the preview plays");
		UI::ItemProbe::Record("Viewport.VFX.Speed", true, 0, speed);
		ImGui::SameLine();

		ImGui::AlignTextToFramePadding();
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextUnformatted(m_Status.c_str());
		ImGui::PopStyleColor();
		UI::ItemProbe::Record("Viewport.VFX.Status", true, 0, m_Status);
		ImGui::SameLine(0.0f, style.ItemSpacing.x * 2.0f);

		bool bounds = preview->GetShowBounds();
		if (UI::ToggleChip("Viewport.VFX.Bounds", Icons::Box, "Bounds", &bounds, "Show the previewed effects' bounds"))
			RunPreview(context, { { "bounds", bounds } });
		ImGui::SameLine();
		bool all = preview->GetPlayAll();
		if (UI::ToggleChip("Viewport.VFX.All", Icons::Layers, "All", &all, "Play every effect of the scene, not only the selected ones"))
			RunPreview(context, { { "all", all } });

		ImGui::PopStyleVar();
		ImGui::SetCursorScreenPos(cursor);
		return IsInside(ImGui::GetIO().MousePos, m_Min, m_Max);
	}

}
