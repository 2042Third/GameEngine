// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Timeline/TimelineEditor.cpp, Code/EngineTools/Timeline/Timeline.cpp
#include "UI/Timeline.h"

#include "Editor/EditorKeymapActions.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>

namespace Strata::UI
{

	namespace
	{

		// Sizes in font sizes, so the timeline follows the UI scale.
		constexpr float c_HeaderWidth = 11.0f;    // The track headers' column
		constexpr float c_RulerHeight = 1.6f;
		constexpr float c_TrackHeight = 1.6f;
		constexpr float c_TrackSpacing = 0.25f;   // Between two tracks' rows
		constexpr float c_HandleWidth = 0.4f;     // The ends of a span that resize it
		constexpr float c_DiamondHalf = 0.45f;    // Half a moment's diamond
		constexpr float c_FitMargin = 0.75f;      // Kept free before the start and after the end of a fitted view
		constexpr float c_MajorTickSpacing = 4.0f; // At least this far between labeled ticks
		constexpr float c_MaxZoom = 400.0f;       // Font sizes per second at the closest zoom
		constexpr float c_PanStep = 3.0f;         // Font sizes per notch of the wheel
		constexpr float c_ZoomStep = 1.2f;        // Per notch of the wheel
		constexpr float c_ItemInset = 0.15f;      // Of a lane's height, above and below a span
		// The ruler's steps between labeled ticks, in seconds: the first that leaves c_MajorTickSpacing between labels.
		constexpr float c_TickSteps[] = { 0.001f, 0.002f, 0.005f, 0.01f, 0.02f, 0.05f, 0.1f, 0.2f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f,
			120.0f, 300.0f, 600.0f, 1800.0f, 3600.0f };
		// Ticks one ruler draws at most (an absurd zoom never stalls a frame).
		constexpr int c_MaxTicks = 4096;

		// Text without allocating: the frame's labels and tooltips.
		struct ShortText
		{
			char Text[64] = {};

			template<typename... Args>
			explicit ShortText(fmt::format_string<Args...> format, Args&&... args)
			{
				const auto result = fmt::format_to_n(Text, sizeof(Text) - 1, format, std::forward<Args>(args)...);
				*result.out = '\0';
			}
		};

		int GetDecimals(float step)
		{
			if (step >= 1.0f)
				return 0;
			if (step >= 0.1f)
				return 1;
			if (step >= 0.01f)
				return 2;
			return 3;
		}

	}

	Timeline::Timeline(std::string id)
		: m_Id(std::move(id))
	{
		static constexpr const char* c_Controls[] = { "Start", "Play", "End", "Loop", "Snap", "Fit" };
		for (size_t index = 0; index < std::size(c_Controls); index++)
			m_ControlIds[index] = fmt::format("{}.{}", m_Id, c_Controls[index]);
		m_RulerId = m_Id + ".Ruler";
	}

	void Timeline::SetPlayhead(float seconds)
	{
		m_Playhead = std::isfinite(seconds) ? std::clamp(seconds, 0.0f, m_Length) : 0.0f;
	}

	void Timeline::SelectItem(TimelineItemRef item)
	{
		m_SelectedItem = item;
		m_SelectedTrack = item.Track;
	}

	void Timeline::SelectTrack(uint32_t track)
	{
		m_SelectedItem = {};
		m_SelectedTrack = track;
	}

	void Timeline::ClearSelection()
	{
		m_SelectedItem = {};
		m_SelectedTrack = TimelineItemRef::c_None;
	}

	float Timeline::GetTimeX(float seconds) const
	{
		return m_LaneMinX + (seconds - m_ViewStart) * m_PixelsPerSecond;
	}

	float Timeline::GetTimeAt(float x) const
	{
		return m_PixelsPerSecond > 0.0f ? m_ViewStart + (x - m_LaneMinX) / m_PixelsPerSecond : 0.0f;
	}

	float Timeline::Snap(float seconds) const
	{
		return m_Snapping ? std::round(seconds * m_FrameRate) / m_FrameRate : seconds;
	}

	void Timeline::SetFrameRate(float framesPerSecond)
	{
		m_FrameRate = std::isfinite(framesPerSecond) && framesPerSecond > 0.0f ? framesPerSecond : c_DefaultFrameRate;
	}

	const std::string& Timeline::GetTrackKey(std::vector<std::string>& keys, std::string_view kind, uint32_t track)
	{
		while (keys.size() <= track)
			keys.push_back(fmt::format("{}.{}{}", m_Id, kind, keys.size()));
		return keys[track];
	}

	float Timeline::GetFitPixelsPerSecond() const
	{
		const float usable = std::max(m_LaneWidth - 2.0f * m_Margin, 1.0f);
		return m_Length > 0.0f ? usable / m_Length : usable;
	}

	void Timeline::ClampView()
	{
		const float fit = GetFitPixelsPerSecond();
		m_PixelsPerSecond = std::clamp(m_PixelsPerSecond, fit, std::max(ImGui::GetFontSize() * c_MaxZoom, fit));
		const float first = -m_Margin / m_PixelsPerSecond;
		const float last = std::max(m_Length + (m_Margin - m_LaneWidth) / m_PixelsPerSecond, first);
		m_ViewStart = std::clamp(m_ViewStart, first, last);
	}

	void Timeline::UpdateView()
	{
		// Esoterica's ShowFullTimeRange: the whole length in view, again whenever the length or the room changes while the
		// person has not zoomed.
		const bool refit = m_Fitted && (m_FittedWidth != m_LaneWidth || m_FittedLength != m_Length);
		if (m_FitRequested || refit || m_PixelsPerSecond <= 0.0f)
		{
			m_PixelsPerSecond = GetFitPixelsPerSecond();
			m_ViewStart = -m_Margin / m_PixelsPerSecond;
			m_Fitted = true;
			m_FitRequested = false;
		}
		m_FittedWidth = m_LaneWidth;
		m_FittedLength = m_Length;
		ClampView();
		// Esoterica's TrackPlayhead: a playing playhead stays in view.
		if (m_Playing && (GetTimeX(m_Playhead) < m_LaneMinX || GetTimeX(m_Playhead) > m_LaneMinX + m_LaneWidth))
		{
			m_ViewStart = m_Playhead - m_Margin / m_PixelsPerSecond;
			m_Fitted = false;
			ClampView();
		}
	}

	TimelineActions Timeline::Draw(std::span<const TimelineTrack> tracks, float length, float deltaTime)
	{
		TimelineActions actions;
		m_Length = std::isfinite(length) ? std::max(length, 0.0f) : 0.0f;
		const uint32_t trackCount = static_cast<uint32_t>(tracks.size());
		// The data may have changed under the selection (undo, an agent's edit): what is gone is let go.
		const auto exists = [&tracks, trackCount](TimelineItemRef item) { return item.Track < trackCount && item.Item < tracks[item.Track].Items.size(); };
		if (m_SelectedItem.IsValid() && !exists(m_SelectedItem))
			m_SelectedItem = {};
		if (m_SelectedTrack != TimelineItemRef::c_None && m_SelectedTrack >= trackCount)
			m_SelectedTrack = TimelineItemRef::c_None;
		if (IsEditing() && !exists(m_Edit.Item))
			m_Edit = {};
		if (m_Menu && (m_Menu->Track >= trackCount || (m_Menu->Item.IsValid() && !exists(m_Menu->Item))))
			m_Menu.reset();

		// Playback (Esoterica's UpdateAndDraw): looping wraps, otherwise the playhead stops at the end.
		if (m_Playing && !m_Scrubbing)
		{
			if (m_Length <= 0.0f)
			{
				m_Playing = false;
			}
			else
			{
				m_Playhead += std::max(deltaTime, 0.0f);
				if (m_Playhead >= m_Length)
				{
					if (m_Looping)
					{
						m_Playhead = std::fmod(m_Playhead, m_Length);
					}
					else
					{
						m_Playhead = m_Length;
						m_Playing = false;
					}
				}
			}
		}
		m_Playhead = std::clamp(m_Playhead, 0.0f, m_Length);

		ImGui::PushID(m_Id.c_str());
		m_MenuPopupId = ImGui::GetID("##ContextMenu");
		DrawControls();

		const ImGuiStyle& style = ImGui::GetStyle();
		const float fontSize = ImGui::GetFontSize();
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const ImVec2 available = ImGui::GetContentRegionAvail();
		const float headerWidth = fontSize * c_HeaderWidth;
		const float rulerHeight = fontSize * c_RulerHeight;
		const float rowHeight = fontSize * (c_TrackHeight + c_TrackSpacing);
		const float tracksHeight = std::max(available.y - rulerHeight, rowHeight);
		// The tracks' child window sizes its content exactly (SetNextWindowContentSize), so whether it has a scrollbar is
		// known here and the ruler lines up with the lanes.
		const bool scrollbar = rowHeight * static_cast<float>(trackCount) > tracksHeight;
		m_LaneMinX = origin.x + headerWidth;
		m_LaneWidth = std::max(available.x - headerWidth - (scrollbar ? style.ScrollbarSize : 0.0f), fontSize);
		m_Margin = fontSize * c_FitMargin;
		UpdateView();

		m_WheelHovered = false;
		DrawRuler(ImVec2(m_LaneMinX, origin.y), ImVec2(m_LaneMinX + m_LaneWidth, origin.y + rulerHeight));
		ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + rulerHeight));
		DrawTracks(tracks, ImVec2(available.x, tracksHeight), actions);
		if (m_WheelHovered)
			HandleWheel();
		UpdateEdit(tracks, actions);
		HandleKeyboard(actions);
		if (m_OpenMenu)
		{
			ImGui::OpenPopupEx(m_MenuPopupId);
			m_OpenMenu = false;
		}
		ImGui::PopID();
		return actions;
	}

	std::optional<TimelineContextMenu> Timeline::BeginContextMenu()
	{
		if (!m_Menu || m_MenuPopupId == 0)
			return std::nullopt;
		if (!ImGui::BeginPopupEx(m_MenuPopupId, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings))
		{
			m_Menu.reset();
			return std::nullopt;
		}
		return m_Menu;
	}

	void Timeline::EndContextMenu()
	{
		ImGui::EndPopup();
	}

	void Timeline::DrawControls()
	{
		// Esoterica's controls row: start, play or pause, end, looping, frame snapping, fit, and the time.
		ButtonStyle style;
		style.Enabled = m_Length > 0.0f;
		if (ToolbarButton(m_ControlIds[0].c_str(), Icons::SkipBack, nullptr, "Go to the start", style))
		{
			m_Playhead = 0.0f;
			m_Playing = false;
			m_ViewStart = -m_Margin / std::max(m_PixelsPerSecond, 1.0f);
		}
		ImGui::SameLine();
		ButtonStyle play = style;
		play.Active = m_Playing;
		if (ToolbarButton(m_ControlIds[1].c_str(), m_Playing ? Icons::Pause : Icons::Play, nullptr, m_Playing ? "Pause (Space)" : "Play (Space)", play))
			m_Playing = !m_Playing;
		ImGui::SameLine();
		if (ToolbarButton(m_ControlIds[2].c_str(), Icons::SkipForward, nullptr, "Go to the end", style))
		{
			m_Playhead = m_Length;
			m_Playing = false;
			m_ViewStart = m_Length;
		}
		ImGui::SameLine();
		ButtonStyle loop;
		loop.Active = m_Looping;
		if (ToolbarButton(m_ControlIds[3].c_str(), Icons::Repeat, nullptr, m_Looping ? "Playing loops: click to stop at the end" : "Playing stops at the end: click to loop",
			loop))
		{
			m_Looping = !m_Looping;
		}
		ImGui::SameLine();
		ButtonStyle snap;
		snap.Active = m_Snapping;
		const ShortText snapTooltip = m_Snapping ? ShortText("Times snap to frames ({:g} per second): click to place them freely", m_FrameRate)
			: ShortText("Times are placed freely: click to snap them to frames ({:g} per second)", m_FrameRate);
		if (ToolbarButton(m_ControlIds[4].c_str(), Icons::Magnet, nullptr, snapTooltip.Text, snap))
		{
			m_Snapping = !m_Snapping;
		}
		ImGui::SameLine();
		if (ToolbarButton(m_ControlIds[5].c_str(), Icons::ChevronsLeftRight, nullptr, "Fit the whole clip into view", style))
			m_FitRequested = true;
		ImGui::SameLine();
		const ShortText time("{:.3f} / {:.3f} s  \xC2\xB7  frame {} at {:g} fps", m_Playhead, m_Length,
			static_cast<int64_t>(std::floor(m_Playhead * m_FrameRate + 1.0e-3f)), m_FrameRate);
		PushFont(EditorFont::Mono, TextSize::Body);
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(GetThemeColors().TextSecondary, "%s", time.Text);
		ImGui::PopFont();
	}

	void Timeline::DrawRuler(const ImVec2& min, const ImVec2& max)
	{
		const ThemeColors& colors = GetThemeColors();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float fontSize = ImGui::GetFontSize();
		const float height = max.y - min.y;

		// Esoterica's playhead drag: pressing the ruler scrubs, pausing playback.
		ImGui::SetCursorScreenPos(min);
		ImGui::InvisibleButton(m_RulerId.c_str(), ImVec2(max.x - min.x, height));
		ItemProbe::Record(m_RulerId, m_Length > 0.0f);
		m_WheelHovered |= ImGui::IsItemHovered();
		m_Scrubbing = ImGui::IsItemActive() && m_Length > 0.0f;
		if (m_Scrubbing)
		{
			m_Playing = false;
			SetPlayhead(Snap(GetTimeAt(ImGui::GetIO().MousePos.x)));
		}

		drawList->AddRectFilled(min, max, ToColorU32(colors.Chrome));
		drawList->PushClipRect(min, max, true);
		float major = c_TickSteps[std::size(c_TickSteps) - 1];
		for (const float step : c_TickSteps)
		{
			if (step * m_PixelsPerSecond >= fontSize * c_MajorTickSpacing)
			{
				major = step;
				break;
			}
		}
		const float minor = major / 5.0f;
		const int decimals = GetDecimals(major);
		const float first = std::floor(std::max(GetTimeAt(min.x), 0.0f) / minor) * minor;
		const ImU32 minorColor = ToColorU32(colors.TextDisabled, 0.6f);
		const ImU32 majorColor = ToColorU32(colors.TextSecondary);
		for (int index = 0; index < c_MaxTicks; index++)
		{
			const float time = first + static_cast<float>(index) * minor;
			const float x = std::round(GetTimeX(time));
			if (x > max.x || time > m_Length + minor * 0.5f)
				break;
			const bool isMajor = std::fabs(time / major - std::round(time / major)) < 1.0e-3f;
			drawList->AddLine(ImVec2(x, isMajor ? min.y + height * 0.35f : min.y + height * 0.7f), ImVec2(x, max.y), isMajor ? majorColor : minorColor);
			if (isMajor)
			{
				const ShortText label("{:.{}f}", time, decimals);
				drawList->AddText(ImVec2(x + fontSize * 0.25f, min.y), majorColor, label.Text);
			}
		}
		if (m_Length > 0.0f)
		{
			// The clip's end, as Esoterica's range end line.
			const float end = std::round(GetTimeX(m_Length));
			drawList->AddLine(ImVec2(end, min.y), ImVec2(end, max.y), ToColorU32(colors.Error));
			// The playhead: a marker pointing down at the lanes.
			const float x = std::round(GetTimeX(m_Playhead));
			const float half = fontSize * 0.4f;
			const ImVec2 tip(x, max.y);
			const ImVec2 points[5] = { tip, ImVec2(x - half, max.y - half), ImVec2(x - half, min.y + height * 0.2f), ImVec2(x + half, min.y + height * 0.2f),
				ImVec2(x + half, max.y - half) };
			drawList->AddConvexPolyFilled(points, 5, ToColorU32(colors.Success));
		}
		drawList->PopClipRect();
	}

	void Timeline::DrawTracks(std::span<const TimelineTrack> tracks, const ImVec2& size, TimelineActions& actions)
	{
		const ThemeColors& colors = GetThemeColors();
		const ImGuiIO& io = ImGui::GetIO();
		const float fontSize = ImGui::GetFontSize();
		const float trackHeight = fontSize * c_TrackHeight;
		const float rowHeight = fontSize * (c_TrackHeight + c_TrackSpacing);
		const float headerWidth = fontSize * c_HeaderWidth;
		const uint32_t trackCount = static_cast<uint32_t>(tracks.size());

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowContentSize(ImVec2(0.0f, rowHeight * static_cast<float>(trackCount)));
		// The wheel zooms, pans and scrolls here (HandleWheel), not ImGui's scrolling.
		if (ImGui::BeginChild("Tracks", size, ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollWithMouse))
		{
			const ImVec2 start = ImGui::GetCursorScreenPos();
			const float width = ImGui::GetContentRegionAvail().x;
			const ImVec2 windowMin = ImGui::GetWindowPos();
			const ImVec2 windowMax(windowMin.x + ImGui::GetWindowWidth(), windowMin.y + ImGui::GetWindowHeight());
			for (uint32_t index = 0; index < trackCount; index++)
			{
				const ImVec2 rowMin(start.x, start.y + rowHeight * static_cast<float>(index));
				if (rowMin.y > windowMax.y || rowMin.y + trackHeight < windowMin.y)
					continue;
				ImGui::PushID(static_cast<int>(index));
				DrawHeader(tracks[index], index, rowMin, ImVec2(rowMin.x + headerWidth, rowMin.y + trackHeight), actions);
				DrawLane(tracks, index, ImVec2(rowMin.x + headerWidth, rowMin.y), ImVec2(start.x + width, rowMin.y + trackHeight), actions);
				ImGui::PopID();
			}
			if (ImGui::IsWindowHovered() && !io.KeyCtrl && !io.KeyShift && io.MouseWheel != 0.0f)
				ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseWheel * rowHeight);

			// The clip's end and the playhead across the lanes.
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->PushClipRect(ImVec2(start.x + headerWidth, windowMin.y), windowMax, true);
			if (m_Length > 0.0f)
			{
				const float end = std::round(GetTimeX(m_Length));
				drawList->AddLine(ImVec2(end, windowMin.y), ImVec2(end, windowMax.y), ToColorU32(colors.Error, 0.6f));
				const float playhead = std::round(GetTimeX(m_Playhead));
				drawList->AddLine(ImVec2(playhead, windowMin.y), ImVec2(playhead, windowMax.y), ToColorU32(colors.Success));
			}
			drawList->PopClipRect();
		}
		ImGui::EndChild();
		ImGui::PopStyleVar(2);
	}

	void Timeline::DrawHeader(const TimelineTrack& track, uint32_t trackIndex, const ImVec2& min, const ImVec2& max, TimelineActions& actions)
	{
		const ThemeColors& colors = GetThemeColors();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float fontSize = ImGui::GetFontSize();
		const float frameHeight = ImGui::GetFrameHeight();
		const float flagWidth = track.FlagIcon ? frameHeight : 0.0f;
		const bool selected = m_SelectedTrack == trackIndex;

		ImGui::SetCursorScreenPos(min);
		PushSelectionColors(selected);
		if (ImGui::Selectable("##Header", selected, ImGuiSelectableFlags_None, ImVec2(std::max(max.x - min.x - flagWidth, 1.0f), max.y - min.y)))
			SelectTrack(trackIndex);
		PopSelectionColors();
		ItemProbe::Record(GetTrackKey(m_HeaderKeys, "Header.", trackIndex));
		if (!track.Description.empty() && IsTooltipDue())
			Tooltip(track.Description);
		if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
		{
			SelectTrack(trackIndex);
			m_Menu = TimelineContextMenu { trackIndex, {}, m_Playhead };
			m_OpenMenu = true;
		}

		const float textY = (min.y + max.y - fontSize) * 0.5f;
		drawList->PushClipRect(min, ImVec2(max.x - flagWidth, max.y), true);
		float x = min.x + fontSize * 0.4f;
		if (track.Icon)
		{
			drawList->AddText(ImVec2(x, textY), ToColorU32(track.Flagged ? colors.Accent : colors.TextSecondary), track.Icon);
			x += ImGui::CalcTextSize(track.Icon).x + fontSize * 0.4f;
		}
		drawList->AddText(ImVec2(x, textY), ToColorU32(colors.Text), track.Name.data(), track.Name.data() + track.Name.size());
		drawList->PopClipRect();

		if (track.FlagIcon)
		{
			ImGui::SetCursorScreenPos(ImVec2(max.x - flagWidth, min.y + (max.y - min.y - frameHeight) * 0.5f));
			ButtonStyle style;
			style.Active = track.Flagged;
			if (ToolbarButton(GetTrackKey(m_FlagKeys, "Flag.", trackIndex).c_str(), track.FlagIcon, nullptr, track.FlagTooltip, style))
				actions.ToggleFlag = trackIndex;
		}
	}

	void Timeline::GetItemRect(bool immediate, const TimelineItem& item, const ImVec2& laneMin, const ImVec2& laneMax, ImVec2& outMin, ImVec2& outMax) const
	{
		const float x = GetTimeX(item.Start);
		if (immediate)
		{
			// Esoterica's CalculateImmediateItemRect: a diamond around the moment.
			const float half = ImGui::GetFontSize() * c_DiamondHalf;
			const float centerY = (laneMin.y + laneMax.y) * 0.5f;
			outMin = ImVec2(x - half, centerY - half);
			outMax = ImVec2(x + half, centerY + half);
			return;
		}
		const float inset = (laneMax.y - laneMin.y) * c_ItemInset;
		outMin = ImVec2(x, laneMin.y + inset);
		outMax = ImVec2(std::max(GetTimeX(item.Start + item.Duration), x + 2.0f), laneMax.y - inset);
	}

	Timeline::HoveredItem Timeline::FindHoveredItem(const TimelineTrack& track, uint32_t trackIndex, const ImVec2& laneMin, const ImVec2& laneMax) const
	{
		// The topmost item under the mouse: the last drawn. A span's ends resize it (Esoterica's item handles), inside
		// thirds of narrow spans.
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		for (size_t index = track.Items.size(); index-- > 0;)
		{
			ImVec2 min;
			ImVec2 max;
			GetItemRect(track.Immediate, track.Items[index], laneMin, laneMax, min, max);
			if (mouse.x < min.x || mouse.x > max.x || mouse.y < laneMin.y || mouse.y > laneMax.y)
				continue;
			HoveredItem hovered;
			hovered.Item = TimelineItemRef { trackIndex, static_cast<uint32_t>(index) };
			hovered.Mode = TimelineEditMode::Move;
			if (!track.Immediate)
			{
				const float handle = std::min(ImGui::GetFontSize() * c_HandleWidth, (max.x - min.x) / 3.0f);
				if (mouse.x <= min.x + handle)
					hovered.Mode = TimelineEditMode::ResizeStart;
				else if (mouse.x >= max.x - handle)
					hovered.Mode = TimelineEditMode::ResizeEnd;
			}
			return hovered;
		}
		return {};
	}

	void Timeline::DrawLane(std::span<const TimelineTrack> tracks, uint32_t trackIndex, const ImVec2& min, const ImVec2& max, TimelineActions& actions)
	{
		const ThemeColors& colors = GetThemeColors();
		const TimelineTrack& track = tracks[trackIndex];
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float fontSize = ImGui::GetFontSize();
		const ImGuiIO& io = ImGui::GetIO();

		ImGui::SetCursorScreenPos(min);
		ImGui::InvisibleButton("##Lane", ImVec2(std::max(max.x - min.x, 1.0f), max.y - min.y), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
		ItemProbe::Record(GetTrackKey(m_LaneKeys, "Lane.", trackIndex));
		const bool hovered = ImGui::IsItemHovered();
		const bool pressed = ImGui::IsItemActivated() && io.MouseClicked[ImGuiMouseButton_Left];
		m_WheelHovered |= hovered;
		const HoveredItem hover = hovered && !IsEditing() ? FindHoveredItem(track, trackIndex, min, max) : HoveredItem {};
		if (hover.Mode == TimelineEditMode::ResizeStart || hover.Mode == TimelineEditMode::ResizeEnd
			|| m_Edit.Mode == TimelineEditMode::ResizeStart || m_Edit.Mode == TimelineEditMode::ResizeEnd)
		{
			if (hovered || (IsEditing() && m_Edit.Item.Track == trackIndex))
				ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
		}

		const bool trackSelected = m_SelectedTrack == trackIndex && !m_SelectedItem.IsValid();
		drawList->AddRectFilled(min, max, ToColorU32(trackSelected ? colors.AccentMuted : colors.Control, trackSelected ? 0.6f : 0.5f));
		drawList->PushClipRect(min, max, true);
		const std::string& itemPrefix = GetTrackKey(m_ItemKeyPrefixes, "Item.", trackIndex);
		char prefix[NumberedProbeKey::c_MaxPrefix];
		const size_t prefixSize = std::min(itemPrefix.size() + 1, sizeof(prefix));
		std::copy_n(itemPrefix.data(), prefixSize - 1, prefix);
		prefix[prefixSize - 1] = '.';
		const std::string_view itemKeyPrefix(prefix, prefixSize);
		for (size_t index = 0; index < track.Items.size(); index++)
		{
			const TimelineItem& item = track.Items[index];
			const TimelineItemRef ref { trackIndex, static_cast<uint32_t>(index) };
			ImVec2 itemMin;
			ImVec2 itemMax;
			if (item.Before > 0.0f && !track.Immediate)
			{
				GetItemRect(false, TimelineItem { 0.0f, item.Before }, min, max, itemMin, itemMax);
				drawList->AddRectFilled(itemMin, itemMax, ToColorU32(item.Color, 0.14f), fontSize * 0.15f);
				drawList->PushClipRect(itemMin, itemMax, true);
				drawList->AddText(ImVec2(itemMin.x + fontSize * 0.3f, (itemMin.y + itemMax.y - fontSize) * 0.5f), ToColorU32(colors.TextSecondary), item.Label.data(), item.Label.data() + item.Label.size());
				drawList->PopClipRect();
				ItemProbe::RecordRect(fmt::format("{}Before", itemKeyPrefix), itemMin, itemMax);
			}
			GetItemRect(track.Immediate, item, min, max, itemMin, itemMax);
			if (itemMax.x < min.x || itemMin.x > max.x)
				continue;
			const bool selected = m_SelectedItem == ref;
			const bool itemHovered = hover.Item == ref || (IsEditing() && m_Edit.Item == ref);
			ItemProbe::RecordRect(NumberedProbeKey(itemKeyPrefix, index), itemMin, itemMax);
			if (track.Immediate)
			{
				const ImVec2 center((itemMin.x + itemMax.x) * 0.5f, (itemMin.y + itemMax.y) * 0.5f);
				const ImVec2 top(center.x, itemMin.y);
				const ImVec2 right(itemMax.x, center.y);
				const ImVec2 bottom(center.x, itemMax.y);
				const ImVec2 left(itemMin.x, center.y);
				drawList->AddQuadFilled(top, right, bottom, left, ToColorU32(item.Color, selected || itemHovered ? 1.0f : 0.8f));
				if (selected)
					drawList->AddQuad(top, right, bottom, left, ToColorU32(colors.Text), 2.0f);
			}
			else
			{
				// Esoterica's DrawDurationItem: a tinted bar with a line of the item's color along its bottom and its label.
				const float rounding = fontSize * 0.15f;
				drawList->AddRectFilled(itemMin, itemMax, ToColorU32(item.Color, selected ? 0.55f : (itemHovered ? 0.45f : 0.32f)), rounding);
				const float line = std::max(std::round(fontSize * 0.15f), 1.0f);
				drawList->AddRectFilled(ImVec2(itemMin.x, itemMax.y - line), itemMax, ToColorU32(item.Color), rounding, ImDrawFlags_RoundCornersBottom);
				if (selected)
					drawList->AddRect(itemMin, itemMax, ToColorU32(colors.Text), rounding);
				if (!item.Label.empty())
				{
					drawList->PushClipRect(itemMin, itemMax, true);
					drawList->AddText(ImVec2(itemMin.x + fontSize * 0.3f, (itemMin.y + itemMax.y - fontSize) * 0.5f), ToColorU32(colors.Text), item.Label.data(),
						item.Label.data() + item.Label.size());
					drawList->PopClipRect();
				}
			}
			if (hover.Item == ref && IsTooltipDue())
			{
				if (track.Immediate)
					Tooltip(fmt::format("{}\nat {:.3f} s", item.Label, item.Start));
				else
					Tooltip(fmt::format("{}\n{:.3f} s to {:.3f} s ({:.3f} s)", item.Label, item.Start, item.Start + item.Duration, item.Duration));
			}
		}
		drawList->PopClipRect();

		const float mouseTime = std::clamp(Snap(GetTimeAt(io.MousePos.x)), 0.0f, m_Length);
		if (pressed)
		{
			if (hover.Item.IsValid())
			{
				// Esoterica's item edit: the item's range when pressed; the drag starts past ImGui's drag threshold.
				SelectItem(hover.Item);
				const TimelineItem& item = track.Items[hover.Item.Item];
				m_Edit = {};
				m_Edit.Mode = hover.Mode;
				m_Edit.Item = hover.Item;
				m_Edit.OriginalStart = item.Start;
				m_Edit.OriginalDuration = track.Immediate ? 0.0f : item.Duration;
				m_Edit.GrabX = io.MousePos.x;
			}
			else
			{
				SelectTrack(trackIndex);
			}
		}
		if (hovered && !hover.Item.IsValid() && m_Length > 0.0f && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
			actions.Add = TimelineAddRequest { trackIndex, mouseTime };
		if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && !IsEditing())
		{
			// Esoterica's context menu: on an item, or on the track's empty space, where it also moves the playhead.
			if (hover.Item.IsValid())
			{
				SelectItem(hover.Item);
			}
			else
			{
				SelectTrack(trackIndex);
				m_Playing = false;
				SetPlayhead(mouseTime);
			}
			m_Menu = TimelineContextMenu { trackIndex, hover.Item, mouseTime };
			m_OpenMenu = true;
		}
	}

	void Timeline::UpdateEdit(std::span<const TimelineTrack> tracks, TimelineActions& actions)
	{
		if (!IsEditing())
			return;
		const TimelineTrack& track = tracks[m_Edit.Item.Track];
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
		{
			if (m_Edit.Moved)
				actions.Drag = TimelineItemDrag { m_Edit.Item, m_Edit.Mode, m_Edit.OriginalStart, m_Edit.OriginalDuration, false, true };
			m_Edit = {};
			return;
		}
		const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left);
		if (down && !m_Edit.Moved && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
			m_Edit.Moved = true;
		if (!m_Edit.Moved)
		{
			// A click: the item is selected, nothing moves.
			if (!down)
				m_Edit = {};
			return;
		}

		// Esoterica's HandleUserInput item edition: the mouse's way from where it was pressed, snapped, within the clip.
		const float offset = (ImGui::GetIO().MousePos.x - m_Edit.GrabX) / m_PixelsPerSecond;
		const float originalEnd = m_Edit.OriginalStart + m_Edit.OriginalDuration;
		// Spans are at least a frame long (Esoterica's items are at least one frame).
		const float minSpan = std::min(GetFrameLength(), m_Length);
		float start = m_Edit.OriginalStart;
		float duration = m_Edit.OriginalDuration;
		switch (m_Edit.Mode)
		{
			case TimelineEditMode::Move:
				start = std::clamp(Snap(m_Edit.OriginalStart + offset), 0.0f, std::max(m_Length - duration, 0.0f));
				break;
			case TimelineEditMode::ResizeStart:
				start = std::clamp(Snap(m_Edit.OriginalStart + offset), 0.0f, std::max(originalEnd - minSpan, 0.0f));
				duration = originalEnd - start;
				break;
			case TimelineEditMode::ResizeEnd:
				duration = std::clamp(Snap(originalEnd + offset), m_Edit.OriginalStart + minSpan, std::max(m_Length, m_Edit.OriginalStart + minSpan))
					- m_Edit.OriginalStart;
				break;
			case TimelineEditMode::None:
				break;
		}
		if (track.Immediate)
			duration = 0.0f;
		// The playhead follows the edited edge, so a preview shows the pose there.
		m_Playing = false;
		SetPlayhead(m_Edit.Mode == TimelineEditMode::ResizeEnd ? start + duration : start);
		actions.Drag = TimelineItemDrag { m_Edit.Item, m_Edit.Mode, start, duration, !down, false };
		if (!down)
			m_Edit = {};
	}

	void Timeline::HandleKeyboard(TimelineActions& actions)
	{
		// While the window (or one inside it) has the keyboard focus. Space and the arrows only while ImGui's navigation cursor
		// is hidden: while it shows, they move and press it.
		using namespace KeymapActions;
		constexpr KeymapInput::Route c_Focused = KeymapInput::Route::Focused;
		const bool navigating = ImGui::GetCurrentContext()->NavCursorVisible;
		if (!navigating && m_Length > 0.0f && KeymapInput::IsPressed(c_TimelinePlay, c_Focused))
			m_Playing = !m_Playing;
		if (!navigating && KeymapInput::IsPressed(c_TimelinePreviousFrame, c_Focused, true))
		{
			m_Playing = false;
			SetPlayhead(std::round(m_Playhead * m_FrameRate - 1.0f) / m_FrameRate);
		}
		if (!navigating && KeymapInput::IsPressed(c_TimelineNextFrame, c_Focused, true))
		{
			m_Playing = false;
			SetPlayhead(std::round(m_Playhead * m_FrameRate + 1.0f) / m_FrameRate);
		}
		if (m_SelectedItem.IsValid() && !IsEditing() && KeymapInput::IsPressed(c_TimelineDelete, c_Focused))
			actions.Delete = m_SelectedItem;
	}

	void Timeline::HandleWheel()
	{
		const ImGuiIO& io = ImGui::GetIO();
		const float fontSize = ImGui::GetFontSize();
		if (io.KeyCtrl && io.MouseWheel != 0.0f)
		{
			// Around the mouse: the time under it stays under it.
			const float mouseX = std::clamp(io.MousePos.x, m_LaneMinX, m_LaneMinX + m_LaneWidth);
			const float anchor = GetTimeAt(mouseX);
			m_PixelsPerSecond *= std::pow(c_ZoomStep, io.MouseWheel);
			m_Fitted = false;
			ClampView();
			m_ViewStart = anchor - (mouseX - m_LaneMinX) / m_PixelsPerSecond;
			ClampView();
			return;
		}
		const float pan = io.MouseWheelH != 0.0f ? io.MouseWheelH : (io.KeyShift ? io.MouseWheel : 0.0f);
		if (pan != 0.0f)
		{
			m_ViewStart -= pan * fontSize * c_PanStep / m_PixelsPerSecond;
			m_Fitted = false;
			ClampView();
		}
	}

}
