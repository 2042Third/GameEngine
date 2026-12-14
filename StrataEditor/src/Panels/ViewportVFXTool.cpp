#include "Panels/ViewportVFXTool.h"

#include "Editor/EditorContext.h"
#include "Editor/VFXPreview.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Scene/Entity.h>
#include <Strata/VFX/ParticleSystemAsset.h>
#include <Strata/VFX/VFXComponents.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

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
		if (!preview || !context.ShowsHints || editor.IsPlaying())
			return false;
		// Shown while an effect plays, and in a scene with effects when none does (Play All off, nothing selected), so that Play
		// All can be turned back on without selecting one. A storage's size, not a walk of the scene.
		const Ref<Scene>& editScene = editor.GetEditScene();
		if (preview->GetPreviewedCount() == 0 && !(editScene && !editScene->GetRegistry().view<ParticleSystemComponent>().empty()))
			return false;

		// The time within the first effect's cycle (a total since Play says nothing about what is on screen) and how many play.
		double time = 0.0;
		double cycle = 0.0;
		const std::vector<VFXPreview::EffectStatus> statuses = preview->GetStatus();
		if (!statuses.empty())
		{
			time = statuses.front().Time;
			EditorAssetManager* assets = editor.GetAssetManager();
			if (const Ref<ParticleSystemAsset> asset = assets ? assets->PeekLoadedAsset<ParticleSystemAsset>(statuses.front().Effect) : nullptr)
			{
				for (const ParticleEmitterSpawn& spawn : asset->GetEmitterSpawns())
				{
					if (spawn.Enabled && !spawn.Child && spawn.Looping && spawn.Speed > 0.0f)
						cycle = std::max(cycle, static_cast<double>(spawn.Duration) / static_cast<double>(spawn.Speed));
				}
			}
		}
		const uint32_t previewed = preview->GetPreviewedCount();
		const double shown = cycle > 0.0 ? std::fmod(time, cycle) : time;
		m_Status = fmt::format("{:.1f} s  {} {}", shown, previewed, previewed == 1 ? "effect" : "effects");
		// The effect of the selection, which Edit opens in the Asset tab.
		AssetHandle selectedEffect = UUID::Null();
		if (const Entity selected = editor.GetPrimarySelection(); selected && selected.HasComponent<ParticleSystemComponent>())
			selectedEffect = selected.GetComponent<ParticleSystemComponent>().Effect;

		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float fontSize = ImGui::GetFontSize();
		const float button = ImGui::GetFrameHeight();
		const float spacing = style.ItemSpacing.x * 0.5f;
		const float speedWidth = ImGui::CalcTextSize("0.25x").x + button + style.FramePadding.x * 2.0f;
		// The status's width is its widest form's, so the buttons after it never move as its numbers change.
		const float statusWidth = ImGui::CalcTextSize("00.0 s  000 effects").x;
		const float padding = fontSize * 0.4f;
		const float margin = fontSize * 0.6f;
		const glm::vec2 imageMax = context.ImageRect.Min + context.ImageRect.Size;
		const float room = imageMax.x - context.ImageRect.Min.x - margin * 2.0f;
		// What fits, dropped in this order as the view narrows: the status (it stays as the time's tooltip), the chips'
		// labels, the speed. Play, Restart and Stop always show.
		const float labeledChips = UI::ChipWidth(Icons::Box, "Bounds") + UI::ChipWidth(Icons::Layers, "Play All") + (selectedEffect.IsValid() ? UI::ChipWidth(Icons::Pencil, "Edit") : 0.0f);
		const float iconChips = UI::ChipWidth(Icons::Box, "") + UI::ChipWidth(Icons::Layers, "") + (selectedEffect.IsValid() ? UI::ChipWidth(Icons::Pencil, "") : 0.0f);
		const float buttons = button * 3.0f + spacing * 3.0f;
		const float chipsGap = style.ItemSpacing.x * 2.0f + spacing * 2.0f;
		const auto widthOf = [&](bool status, bool labels, bool speed)
		{
			return padding * 2.0f + buttons + (speed ? speedWidth + spacing : 0.0f) + (status ? statusWidth + spacing : 0.0f) + chipsGap + (labels ? labeledChips : iconChips);
		};
		bool showStatus = true;
		bool showLabels = true;
		bool showSpeed = true;
		if (widthOf(showStatus, showLabels, showSpeed) > room)
			showStatus = false;
		if (widthOf(showStatus, showLabels, showSpeed) > room)
			showLabels = false;
		if (widthOf(showStatus, showLabels, showSpeed) > room)
			showSpeed = false;
		const float width = widthOf(showStatus, showLabels, showSpeed);
		const float height = button + padding * 2.0f;
		m_Min = ImVec2(context.ImageRect.Min.x + margin, imageMax.y - margin - height);
		m_Max = ImVec2(std::min(m_Min.x + width, imageMax.x), m_Min.y + height);
		if (m_Min.y < context.ImageRect.Min.y)
			return false; // A view shorter than the bar: nothing of the view is left to show
		m_Shown = true;

		context.DrawList->AddRectFilled(m_Min, m_Max, UI::ToColorU32(colors.Overlay), style.FrameRounding);
		context.DrawList->PushClipRect(m_Min, m_Max, true);
		const ImVec2 cursor = ImGui::GetCursorScreenPos();
		ImGui::SetCursorScreenPos(ImVec2(m_Min.x + padding, m_Min.y + padding));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, style.ItemSpacing.y));

		const bool playing = preview->GetState() == VFXPreview::State::Playing;
		const std::string playTooltip = showStatus ? std::string(playing ? "Pause the effects' preview" : "Play the effects' preview")
			: fmt::format("{} ({})", playing ? "Pause the effects' preview" : "Play the effects' preview", m_Status);
		if (playing ? UI::IconButton("Viewport.VFX.Pause", Icons::Pause, playTooltip.c_str())
			: UI::IconButton("Viewport.VFX.Play", Icons::Play, playTooltip.c_str()))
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

		if (showSpeed)
		{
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
		}

		if (showStatus)
		{
			ImGui::AlignTextToFramePadding();
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			const ImVec2 statusAt = ImGui::GetCursorScreenPos();
			ImGui::TextUnformatted(m_Status.c_str());
			ImGui::PopStyleColor();
			ImGui::SetItemTooltip("%s", cycle > 0.0 ? "The time within the effect's cycle, and the effects previewed" : "The effect's time, and the effects previewed");
			UI::ItemProbe::Record("Viewport.VFX.Status", true, 0, m_Status);
			ImGui::SameLine();
			ImGui::SetCursorScreenPos(ImVec2(statusAt.x + statusWidth + spacing, statusAt.y));
		}
		ImGui::SameLine(0.0f, style.ItemSpacing.x * 2.0f);

		bool bounds = preview->GetShowBounds();
		if (UI::ToggleChip("Viewport.VFX.Bounds", Icons::Box, showLabels ? "Bounds" : "", &bounds, "Show the previewed effects' bounds"))
			RunPreview(context, { { "bounds", bounds } });
		ImGui::SameLine();
		bool all = preview->GetPlayAll();
		if (UI::ToggleChip("Viewport.VFX.All", Icons::Layers, showLabels ? "Play All" : "", &all, "Play every effect of the scene, not only the selected ones"))
			RunPreview(context, { { "all", all } });
		if (selectedEffect.IsValid())
		{
			ImGui::SameLine();
			if (UI::Chip("Viewport.VFX.Edit", Icons::Pencil, showLabels ? "Edit" : "", "Edit the selected entity's effect in the Asset tab"))
				editor.SetInspectedAsset(selectedEffect);
		}

		ImGui::PopStyleVar();
		context.DrawList->PopClipRect();
		ImGui::SetCursorScreenPos(cursor);
		return IsInside(ImGui::GetIO().MousePos, m_Min, m_Max);
	}

}
