#include "Panels/PerformancePanel.h"

#include "Editor/CommandUtils.h"
#include "Editor/EditorKeymapActions.h"
#include "UI/EditorFonts.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/StringUtils.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// Above the stage table, the timeline takes this share of the height below the summary, at most this many text
		// heights; the table gets the rest.
		constexpr float c_TimelineShare = 0.4f;
		constexpr float c_MaxTimelineHeightInFontSizes = 9.0f;
		// A panel too short for the full timeline over this many table rows (header, the frame's totals and a stage), but this
		// many text heights wide, puts the timeline beside the table instead, both at the full height (the bottom dock at
		// large UI scales); the timeline then takes this share of the width.
		constexpr float c_StackedTableRows = 4.0f;
		constexpr float c_SideBySideWidthInFontSizes = 40.0f;
		constexpr float c_SideBySideTimelineShare = 0.45f;
		// The timeline's scale leaves this much room above the 95th percentile frame.
		constexpr float c_ScaleHeadroom = 1.25f;
		// A frame is a spike when it takes this many times the median frame, and at least a frame at 60 frames per second
		// (shorter frames do not hitch, however they compare to the median).
		constexpr float c_SpikeFactor = 2.0f;
		constexpr float c_MinSpikeMs = 1000.0f / 60.0f;
		// Reference lines: the frame times of 60 and 30 frames per second.
		constexpr float c_ReferenceFrameMs[] = { 1000.0f / 60.0f, 1000.0f / 30.0f };
		// The side of a color swatch, in text heights.
		constexpr float c_SwatchInFontSizes = 0.7f;
		// The summary's frame numbers, each right-aligned in a slot as wide as the widest it usually shows (UI::CalcDigitsWidth), so
		// that what follows them (the paused frames, the busy threads and jobs) stays in place as they change: average and p95
		// times up to 99.99 ms (10 frames per second), the longest frame up to 999.99 ms, frame rates up to 999. A rarer, longer
		// value widens its slot while it lasts: slots for those would leave wide gaps between the labels and their numbers in
		// every other frame, and what follows gives way (the busy threads end in an ellipsis before the buttons). The line's end
		// moves nothing (Pause and Copy as JSON are placed from the right), so its numbers keep their own widths.
		constexpr std::string_view c_SummaryMilliseconds = "00.00";
		constexpr std::string_view c_SummaryMaxMilliseconds = "000.00";
		constexpr std::string_view c_SummaryFramesPerSecond = "000";

		// The smallest of 1, 2 and 5 times a power of ten at or above `value` (at least 1 ms): the timeline's scale.
		float GetNiceScale(float value)
		{
			float scale = 1.0f;
			while (scale < value)
			{
				for (const float step : { 2.0f, 2.5f, 2.0f })
				{
					scale *= step;
					if (scale >= value)
						break;
				}
			}
			return scale;
		}

		// A square of the color, centered on the current text line, as an item (drawn, not a glyph: every font has it).
		void Swatch(const ImVec4& color)
		{
			const float side = ImGui::GetFontSize() * c_SwatchInFontSizes;
			const ImVec2 position = ImGui::GetCursorScreenPos();
			ImGui::Dummy(ImVec2(side, ImGui::GetTextLineHeight()));
			const ImVec2 min(position.x, position.y + (ImGui::GetTextLineHeight() - side) * 0.5f);
			ImGui::GetWindowDrawList()->AddRectFilled(min, ImVec2(min.x + side, min.y + side), UI::ToColorU32(color));
		}

	}

	float PerformancePanel::GetTimelineScale(const FrameProfileSummary& summary)
	{
		// One scale for the CPU's and the GPU's strips, so their heights compare.
		return GetNiceScale(std::max(summary.Work.P95, summary.GPU.Busy.P95) * c_ScaleHeadroom);
	}

	float PerformancePanel::GetSpikeThreshold(const FrameProfileSummary& summary)
	{
		return std::max(c_MinSpikeMs, summary.Work.P50 * c_SpikeFactor);
	}

	const ImVec4& PerformancePanel::GetStageColor(FrameStageID stage)
	{
		// The built-in stages in the order of c_BuiltinFrameStages: neighbors in the stack differ, the scene's systems get the
		// calm hues, and the stages that are usually large (rendering, the UI) stand apart from each other. Scene.Load shares
		// Present's color, the one stage the stack never shows (it is no work of the frame), so no two stages in the stack do.
		const UI::ThemePalette& palette = UI::GetThemePalette();
		const ImVec4* builtin[] = { &palette.Dust, &palette.Umber, &palette.Ochre, &palette.Limestone, &palette.Malachite, &palette.Azurite,
			&palette.Sandstone, &palette.Rust, &palette.Sulfur, &palette.Cinnabar, &palette.Ash, &palette.Limestone };
		static_assert(std::size(builtin) == c_BuiltinFrameStages.size(), "Every built-in stage needs a color");
		if (stage < std::size(builtin))
			return *builtin[stage];
		// Stages modules registered.
		const ImVec4* others[] = { &palette.Azurite, &palette.Malachite, &palette.Sandstone, &palette.Rust, &palette.Sulfur };
		return *others[(stage - std::size(builtin)) % std::size(others)];
	}

	const ImVec4& PerformancePanel::GetUntimedColor()
	{
		return UI::GetThemeColors().Border;
	}

	std::string PerformancePanel::DescribeProfile(uint32_t frames)
	{
		return CommandUtils::DescribeFrameProfile(FrameProfiler::Get().Summarize(frames), JobSystem::GetStats()).dump(2);
	}

	std::string PerformancePanel::DescribeSnapshot(const FrameProfileSnapshot& snapshot, const JobSystemStats& jobs)
	{
		nlohmann::json profile = CommandUtils::DescribeFrameProfile(snapshot.Summarize(snapshot.GetCapacity()), jobs);
		profile["paused"] = { { "firstFrame", snapshot.GetFirstFrameIndex() }, { "lastFrame", snapshot.GetLastFrameIndex() } };
		return profile.dump(2);
	}

	void PerformancePanel::OnHidden(EditorPanelContext&)
	{
		Resume();
	}

	void PerformancePanel::Pause()
	{
		const FrameProfiler& profiler = FrameProfiler::Get();
		if (profiler.GetRecordedFrameCount() == 0)
			return;
		m_PauseFrame = profiler.GetTotalFrameCount() - 1;
		m_PauseResets = profiler.GetResetCount();
		m_Snapshot.reset();
	}

	void PerformancePanel::Resume()
	{
		if (!IsPaused())
			return;
		m_PauseFrame.reset();
		m_Snapshot.reset();
		m_PausedLabel.clear();
		// The live statistics at once.
		m_LastSummaryTime = -1.0;
	}

	void PerformancePanel::UpdatePause(const FrameProfiler& profiler)
	{
		if (!m_PauseFrame || m_Snapshot)
			return;
		// Frame indices start again at a reset: the index no longer names the clicked frame.
		if (profiler.GetResetCount() != m_PauseResets)
		{
			Resume();
			return;
		}
		// The GPU times of the frames on screen arrive at most c_MaxGPULatencyFrames late.
		if (profiler.AreGPUTimesExpected() && profiler.GetTotalFrameCount() - 1 < *m_PauseFrame + FrameProfiler::c_MaxGPULatencyFrames)
			return;
		m_Snapshot = profiler.TakeSnapshot(*m_PauseFrame);
		if (m_Snapshot->GetRecordedFrameCount() == 0)
		{
			Resume();
			return;
		}
		m_SnapshotJobs = m_Jobs;
		m_Summary = m_Snapshot->Summarize(m_Snapshot->GetCapacity());
		UpdateTableRows();
		m_PausedLabel = fmt::format("Paused \xC2\xB7 frames {}-{}", StringUtils::FormatThousands(m_Snapshot->GetFirstFrameIndex()),
			StringUtils::FormatThousands(m_Snapshot->GetLastFrameIndex()));
	}

	bool PerformancePanel::ShowsGPUNow() const
	{
		if (m_Snapshot)
			return m_Summary->GPU.Frames > 0 || m_Snapshot->AreGPUTimesExpected();
		return ShowsGPU(*m_Summary);
	}

	void PerformancePanel::OnUpdate(EditorPanelContext&)
	{
		m_Jobs = JobSystem::GetStats();
		const uint64_t inFlight = m_Jobs.Workers.RunningJobs + m_Jobs.IO.RunningJobs + m_Jobs.Background.RunningJobs + m_Jobs.Workers.QueuedJobs
			+ m_Jobs.IO.QueuedJobs + m_Jobs.Background.QueuedJobs;
		m_JobSamples[m_JobCursor] = static_cast<float>(inFlight);
		m_JobCursor = (m_JobCursor + 1) % c_JobSamples;
		m_JobSampleCount = std::min(m_JobSampleCount + 1, c_JobSamples);
	}

	float PerformancePanel::GetAverageJobsInFlight() const
	{
		if (m_JobSampleCount == 0)
			return 0.0f;
		float sum = 0.0f;
		for (uint32_t sample = 0; sample < m_JobSampleCount; sample++)
			sum += m_JobSamples[sample];
		return sum / static_cast<float>(m_JobSampleCount);
	}

	void PerformancePanel::OnImGuiRender(EditorPanelContext&)
	{
		const FrameProfiler& profiler = FrameProfiler::Get();
		// Space toggles the pause while the panel (or a window inside it) has the keyboard focus, and only while ImGui's
		// navigation cursor is hidden: while it shows (after an arrow or Tab press) Space presses the item it is on, so one key
		// press never does two things.
		if (!ImGui::GetCurrentContext()->NavCursorVisible && KeymapInput::IsPressed(KeymapActions::c_PerformancePause, KeymapInput::Route::Focused))
		{
			if (IsPaused())
				Resume();
			else
				Pause();
		}
		UpdatePause(profiler);
		// The statistics move slowly over 600 frames: computed a few times per second, not every frame (but at once while the
		// last ones had no frames, e.g. when the panel opened with the editor). A paused panel keeps its snapshot's.
		const double now = ImGui::GetTime();
		if (!m_Snapshot && (!m_Summary || m_Summary->Frames == 0 || now - m_LastSummaryTime >= c_SummaryRefreshSeconds || now < m_LastSummaryTime))
		{
			m_Summary = profiler.Summarize(profiler.GetCapacity());
			m_LastSummaryTime = now;
			UpdateTableRows();
		}
		if ((m_Snapshot ? m_Snapshot->GetRecordedFrameCount() : profiler.GetRecordedFrameCount()) == 0)
		{
			ImGui::TextDisabled("No frames were profiled yet");
			return;
		}
		DrawSummary();

		// The stage table always keeps rows in view: a short, wide panel puts the timeline beside it, otherwise the timeline
		// above it takes at most a share of the height. The table fills the rest, so only the table scrolls.
		const ImVec2 available = ImGui::GetContentRegionAvail();
		const float fullTimeline = ImGui::GetFontSize() * c_MaxTimelineHeightInFontSizes;
		const bool sideBySide = available.x >= ImGui::GetFontSize() * c_SideBySideWidthInFontSizes
			&& available.y < fullTimeline + ImGui::GetFrameHeightWithSpacing() * c_StackedTableRows;
		if (sideBySide)
		{
			DrawTimeline(ImVec2(available.x * c_SideBySideTimelineShare, available.y));
			ImGui::SameLine();
		}
		else
		{
			DrawTimeline(ImVec2(available.x, std::clamp(available.y * c_TimelineShare, ImGui::GetFrameHeight(), fullTimeline)));
		}
		DrawStageTable();
	}

	void PerformancePanel::DrawSummary()
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const FrameProfileSummary& summary = *m_Summary;
		// Pause and Copy as JSON at the line's end, as wide as with the longer of Pause's labels, so the line does not move
		// when it toggles (measured in the buttons' font).
		const char* label = "Copy as JSON";
		const ImGuiStyle& style = ImGui::GetStyle();
		const float width = UI::GetToolbarButtonWidth(Icons::Pause, "Resume") + style.ItemSpacing.x + UI::GetToolbarButtonWidth(Icons::Copy, label);
		UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
		ImGui::AlignTextToFramePadding();
		const std::string average = fmt::format("{:.2f}", summary.Work.Average);
		const std::string p95 = fmt::format("{:.2f}", summary.Work.P95);
		const std::string longest = fmt::format("{:.2f}", summary.Work.Max);
		const std::string framesPerSecond = fmt::format("{:.0f}", summary.FramesPerSecond);
		const float milliseconds = UI::CalcDigitsWidth(c_SummaryMilliseconds);
		const std::array<UI::TextSlot, 9> frame = {
			UI::TextSlot { "Frame " },
			UI::TextSlot { average, milliseconds, true },
			UI::TextSlot { " ms \xC2\xB7 p95 " },
			UI::TextSlot { p95, milliseconds, true },
			UI::TextSlot { " \xC2\xB7 max " },
			UI::TextSlot { longest, UI::CalcDigitsWidth(c_SummaryMaxMilliseconds), true },
			UI::TextSlot { " \xC2\xB7 " },
			UI::TextSlot { framesPerSecond, UI::CalcDigitsWidth(c_SummaryFramesPerSecond), true },
			UI::TextSlot { " FPS" }
		};
		UI::SlottedText(frame, colors.Text);
		UI::ItemProbe::Record("Performance.Summary", true, 0, fmt::format("Frame {} ms \xC2\xB7 p95 {} \xC2\xB7 max {} \xC2\xB7 {} FPS", average, p95, longest,
			framesPerSecond));
		if (m_Snapshot)
		{
			ImGui::SameLine();
			ImGui::TextColored(colors.Accent, "%s", m_PausedLabel.c_str());
			UI::ItemProbe::Record("Performance.Paused", true, 0, m_PausedLabel);
		}
		// The jobs running and queued as they were when the paused frames were taken.
		const JobSystemStats& jobs = m_Snapshot ? m_SnapshotJobs : m_Jobs;
		// The busy threads and jobs take the room left before the buttons, cut with an ellipsis where they would reach them (a
		// narrow panel, or the paused frames' label beside the summary): the buttons stay whole at the line's end.
		const std::string busy = fmt::format("\xC2\xB7 workers {:.0f}% \xC2\xB7 I/O {:.0f}% \xC2\xB7 background {:.0f}% busy \xC2\xB7 {} jobs running, {} queued",
			summary.WorkerBusyPercent, summary.IOBusyPercent, summary.BackgroundBusyPercent,
			jobs.Workers.RunningJobs + jobs.IO.RunningJobs + jobs.Background.RunningJobs,
			jobs.Workers.QueuedJobs + jobs.IO.QueuedJobs + jobs.Background.QueuedJobs);
		ImGui::SameLine();
		const float room = std::max(ImGui::GetContentRegionAvail().x - width - style.ItemSpacing.x, 0.0f);
		const std::string shown = UI::ElideEnd(busy, room);
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextUnformatted(shown.c_str());
		ImGui::PopStyleColor();
		UI::ItemProbe::Record("Performance.Busy", true, 0, shown);
		ImGui::PopFont();
		// Cut short, the whole of it shows while hovered.
		if (shown != busy && UI::IsTooltipDue())
		{
			UI::Tooltip(busy);
			UI::ItemProbe::Record("Performance.BusyTooltip", true, 0, busy);
		}

		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width));
		const FrameProfiler& profiler = FrameProfiler::Get();
		const bool paused = IsPaused();
		if (UI::ToolbarButton("Performance.Pause", paused ? Icons::Play : Icons::Pause, paused ? "Resume" : "Pause",
			paused ? "Back to the latest frames (Space)" : "Hold the frame breakdown still to read it (Space); the profiler keeps measuring",
			UI::ButtonStyle { .Enabled = profiler.GetRecordedFrameCount() > 0, .Active = paused }))
		{
			if (paused)
				Resume();
			else
				Pause();
		}
		ImGui::SameLine();
		const bool copiedRecently = m_Copied && ImGui::GetTime() - m_CopiedTime < UI::c_CopiedFeedbackSeconds;
		if (UI::ToolbarButton("Performance.CopyJson", copiedRecently ? Icons::Check : Icons::Copy, label,
			m_Snapshot ? "Copy the statistics of the paused frames as JSON (editor.perf's form; editor.perf itself stays live)"
				: "Copy the statistics of the last 600 frames as JSON (what editor.perf returns)"))
		{
			ImGui::SetClipboardText((m_Snapshot ? DescribeSnapshot(*m_Snapshot, m_SnapshotJobs) : DescribeProfile(profiler.GetCapacity())).c_str());
			m_Copied = true;
			m_CopiedTime = ImGui::GetTime();
		}
	}

	bool PerformancePanel::ShowsGPU(const FrameProfileSummary& summary)
	{
		return summary.GPU.Frames > 0 || FrameProfiler::Get().AreGPUTimesExpected();
	}

	std::string PerformancePanel::DescribeBound(const FrameProfileSummary& summary)
	{
		const FrameGPUSummary& gpu = summary.GPU;
		switch (gpu.BoundBy)
		{
			case FrameBound::GPU:
				return fmt::format("GPU-bound: GPU {:.1f} ms busy of {:.1f} ms frames (CPU {:.1f} ms)", gpu.Busy.P50, summary.Interval.P50, summary.Work.P50);
			case FrameBound::CPU:
				return fmt::format("CPU-bound: CPU {:.1f} ms of {:.1f} ms frames (GPU {:.1f} ms busy)", summary.Work.P50, summary.Interval.P50, gpu.Busy.P50);
			case FrameBound::Capped:
				return fmt::format("Capped: {:.1f} ms frames, CPU {:.1f} ms, GPU {:.1f} ms busy (vsync, a frame-rate cap or idle redraws set the pace)",
					summary.Interval.P50, summary.Work.P50, gpu.Busy.P50);
			case FrameBound::Unknown:
				break;
		}
		return "Bound by: unknown (no GPU times: the GPU writes no timestamps, or no frame reached it yet)";
	}

	void PerformancePanel::DrawTimeline(const ImVec2& requestedSize)
	{
		const ImVec2 size(std::max(requestedSize.x, ImGui::GetFontSize()), std::max(requestedSize.y, ImGui::GetFrameHeight()));
		// The GPU's strip under the CPU's: the same frames in the same columns, at the same scale.
		const bool gpu = ShowsGPUNow();
		const float gap = gpu ? ImGui::GetStyle().ItemSpacing.y : 0.0f;
		const float stripHeight = gpu ? std::max((size.y - gap) * 0.5f, ImGui::GetFontSize()) : size.y;
		// The paused frames while paused (a still mouse stays on one frame), else the profiler's.
		const auto draw = [&](const auto& frames)
		{
			ImGui::BeginGroup();
			DrawTimelineStrip(frames, ImVec2(size.x, stripHeight), false);
			if (gpu)
				DrawTimelineStrip(frames, ImVec2(size.x, stripHeight), true);
			ImGui::EndGroup();
		};
		if (m_Snapshot)
			draw(*m_Snapshot);
		else
			draw(FrameProfiler::Get());
	}

	template<typename Frames>
	void PerformancePanel::DrawTimelineStrip(const Frames& profiler, const ImVec2& size, bool gpu)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const uint32_t capacity = profiler.GetCapacity();
		const uint32_t frames = profiler.GetRecordedFrameCount();
		const uint32_t stageCount = profiler.GetStageCount();

		// Scaled to the usual frames, not the slowest one (a hitch would flatten the rest for 600 frames): taller frames reach
		// the top edge, where their spike markers are.
		const float scale = GetTimelineScale(*m_Summary);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		ImGui::InvisibleButton(gpu ? "GPUTimeline" : "Timeline", size);
		UI::ItemProbe::Record(gpu ? "Performance.GPUTimeline" : "Performance.Timeline");
		const bool hovered = ImGui::IsItemHovered();
		const ImVec2 max(min.x + size.x, min.y + size.y);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, UI::ToColorU32(colors.Chrome), ImGui::GetStyle().FrameRounding);
		drawList->PushClipRect(min, max, true);

		// Newest frame at the right edge, one column per frame of the ring.
		const float columnWidth = size.x / static_cast<float>(capacity);
		const float pixelsPerMs = size.y / scale;
		const float spikeMs = GetSpikeThreshold(*m_Summary);
		const float markerSize = std::max(ImGui::GetFontSize() * 0.25f, 2.0f);
		const ImU32 untimed = UI::ToColorU32(GetUntimedColor());
		// The stages this strip stacks, in id order, with their colors: sorted out once, not for each of the 600 frames and
		// every registered stage (the other strip's included).
		std::array<FrameStageID, FrameProfiler::c_MaxStages> stacked;
		std::array<ImU32, FrameProfiler::c_MaxStages> stackedColors;
		uint32_t stackedCount = 0;
		for (FrameStageID stage = 0; stage < stageCount; stage++)
		{
			const bool gpuStage = profiler.GetStageKind(stage) == FrameStageKind::GPU;
			if (gpu ? !gpuStage : !profiler.IsStageInWorkTime(stage))
				continue;
			stacked[stackedCount] = stage;
			stackedColors[stackedCount] = UI::ToColorU32(GetStageColor(stage));
			stackedCount++;
		}
		for (uint32_t age = 0; age < frames; age++)
		{
			const FrameSample frame = profiler.GetFrame(age);
			// Frames whose GPU times did not arrive (yet) stay blank in the GPU's strip.
			if (gpu && !frame.HasGPU)
				continue;
			const std::span<const float> times = gpu ? frame.GPUStageMs : frame.StageMs;
			const float right = max.x - columnWidth * static_cast<float>(age);
			const float left = right - std::max(columnWidth, 1.0f);
			float y = max.y;
			float timed = 0.0f;
			for (uint32_t index = 0; index < stackedCount; index++)
			{
				const float ms = times[stacked[index]];
				if (ms <= 0.0f)
					continue;
				timed += ms;
				const float height = ms * pixelsPerMs;
				// Slivers below half a pixel are not drawn; they still count for the rest of the frame above them.
				if (height >= 0.5f)
					drawList->AddRectFilled(ImVec2(left, y - height), ImVec2(right, y), stackedColors[index]);
				y -= height;
			}
			if (gpu)
				continue;
			const float rest = std::max(frame.WorkMs - timed, 0.0f) * pixelsPerMs;
			if (rest >= 0.5f)
				drawList->AddRectFilled(ImVec2(left, y - rest), ImVec2(right, y), untimed);
			if (frame.WorkMs > spikeMs)
			{
				const float center = (left + right) * 0.5f;
				drawList->AddTriangleFilled(ImVec2(center - markerSize, min.y), ImVec2(center + markerSize, min.y), ImVec2(center, min.y + markerSize * 1.5f),
					UI::ToColorU32(colors.Error));
			}
		}

		// The frame times of 60 and 30 frames per second, where they fit; a label only where it does not cover the one below.
		float labelBottom = max.y + ImGui::GetFontSize();
		for (const float reference : c_ReferenceFrameMs)
		{
			if (reference > scale)
				continue;
			const float lineY = max.y - reference * pixelsPerMs;
			drawList->AddLine(ImVec2(min.x, lineY), ImVec2(max.x, lineY), UI::ToColorU32(colors.TextSecondary, 0.5f));
			if (labelBottom - lineY < ImGui::GetFontSize())
				continue;
			const std::string label = fmt::format("{:.1f} ms", reference);
			drawList->AddText(ImVec2(min.x + ImGui::GetStyle().FramePadding.x, lineY - ImGui::GetFontSize()), UI::ToColorU32(colors.TextSecondary), label.c_str());
			labelBottom = lineY;
		}
		const std::string top = fmt::format("{}{:g} ms", gpu ? "GPU \xC2\xB7 " : "CPU \xC2\xB7 ", scale);
		drawList->AddText(ImVec2(max.x - ImGui::CalcTextSize(top.c_str()).x - ImGui::GetStyle().FramePadding.x, min.y), UI::ToColorU32(colors.TextSecondary), top.c_str());
		drawList->PopClipRect();

		if (!hovered)
			return;
		const float mouseX = ImGui::GetIO().MousePos.x;
		const uint32_t age = static_cast<uint32_t>(std::max(0.0f, (max.x - mouseX) / columnWidth));
		if (age >= frames)
			return;
		const FrameSample frame = profiler.GetFrame(age);
		const float right = max.x - columnWidth * static_cast<float>(age);
		drawList->AddRectFilled(ImVec2(right - std::max(columnWidth, 1.0f), min.y), ImVec2(right, max.y), UI::ToColorU32(colors.Text, 0.15f));

		std::vector<std::pair<float, FrameStageID>> stages;
		std::vector<std::pair<float, FrameStageID>> gpuStages;
		float timed = 0.0f;
		for (FrameStageID stage = 0; stage < stageCount; stage++)
		{
			if (profiler.GetStageKind(stage) == FrameStageKind::GPU)
			{
				if (frame.HasGPU && frame.GPUStageMs[stage] > 0.0f)
					gpuStages.emplace_back(frame.GPUStageMs[stage], stage);
				continue;
			}
			if (frame.StageMs[stage] <= 0.0f)
				continue;
			stages.emplace_back(frame.StageMs[stage], stage);
			if (profiler.IsStageInWorkTime(stage))
				timed += frame.StageMs[stage];
		}
		const auto byTime = [](const auto& a, const auto& b) { return a.first > b.first; };
		std::sort(stages.begin(), stages.end(), byTime);
		std::sort(gpuStages.begin(), gpuStages.end(), byTime);
		if (!UI::BeginTooltip())
			return;
		ImGui::Text("Frame %llu: %.3f ms%s", static_cast<unsigned long long>(frame.Index), frame.WorkMs, frame.WorkMs > spikeMs ? " (spike)" : "");
		UI::ItemProbe::Record(gpu ? "Performance.GPUHoveredFrame" : "Performance.HoveredFrame", true, 0, std::to_string(frame.Index));
		ImGui::TextColored(colors.TextSecondary, "%.2f ms after the previous frame \xC2\xB7 workers %.0f%% \xC2\xB7 I/O %.0f%% \xC2\xB7 background %.0f%% busy",
			frame.IntervalMs, frame.WorkerBusyPercent, frame.IOBusyPercent, frame.BackgroundBusyPercent);
		for (const auto& [ms, stage] : stages)
		{
			Swatch(GetStageColor(stage));
			ImGui::SameLine();
			ImGui::Text("%s  %.3f ms%s", profiler.GetStageName(stage).c_str(), ms, profiler.IsStageInWorkTime(stage) ? "" : " (outside the work time)");
		}
		Swatch(GetUntimedColor());
		ImGui::SameLine();
		ImGui::Text("Untimed  %.3f ms", std::max(frame.WorkMs - timed, 0.0f));
		if (frame.HasGPU)
		{
			ImGui::Text("GPU %.3f ms busy", frame.GPUBusyMs);
			ImGui::SameLine();
			ImGui::TextColored(colors.TextSecondary, "(known %u frames later)", frame.GPULatencyFrames);
			for (const auto& [ms, stage] : gpuStages)
			{
				Swatch(GetStageColor(stage));
				ImGui::SameLine();
				ImGui::Text("%s  %.3f ms", profiler.GetStageName(stage).c_str(), ms);
			}
		}
		else if (profiler.AreGPUTimesExpected())
		{
			ImGui::TextColored(colors.TextSecondary, "GPU: no times for this frame (yet)");
		}
		UI::EndTooltip();
	}

	void PerformancePanel::UpdateTableRows()
	{
		m_TableBuilds++;
		const FrameProfileSummary& summary = *m_Summary;
		const auto makeRow = [](TableRow::SwatchColor swatch, FrameStageID stage, std::string name, const FrameTimeStats& time, bool secondary)
		{
			TableRow row;
			row.Swatch = swatch;
			row.Stage = stage;
			row.Name = std::move(name);
			const float values[] = { time.Average, time.P50, time.P95, time.Max };
			for (size_t column = 0; column < row.Values.size(); column++)
				row.Values[column] = fmt::format("{:.3f}", values[column]);
			row.Secondary = secondary;
			return row;
		};
		const auto makeLine = [](std::string text, bool secondary, const char* probe)
		{
			TableRow row;
			row.Swatch = TableRow::SwatchColor::None;
			row.Name = std::move(text);
			row.Secondary = secondary;
			row.Probe = probe;
			return row;
		};

		m_CPURows.clear();
		m_CPURows.push_back(makeRow(TableRow::SwatchColor::Text, c_InvalidFrameStage, "Frame", summary.Work, false));
		m_CPURows.back().Probe = "Performance.FrameRow";
		m_CPURows.push_back(makeRow(TableRow::SwatchColor::Untimed, c_InvalidFrameStage, "Untimed (rest of the frame)", summary.Untimed, true));
		for (FrameStageID stage = 0; stage < summary.Stages.size(); stage++)
		{
			const FrameStageSummary& entry = summary.Stages[stage];
			if (entry.Kind != FrameStageKind::CPU)
				continue; // The GPU's stages come in their own section
			const bool ran = entry.Time.Max > 0.0f;
			m_CPURows.push_back(makeRow(TableRow::SwatchColor::Stage, stage, entry.InWorkTime ? entry.Name : entry.Name + " (outside the work time)", entry.Time, !ran));
		}

		// The GPU's section: what bounds the frames, the GPU's busy time per frame, and its stages over the frames with GPU times
		// (they arrive a few frames late).
		m_GPURows.clear();
		m_GPURows.push_back(makeLine(fmt::format("GPU \xC2\xB7 {} frames, known {:.1f} frames late", summary.GPU.Frames, summary.GPU.LatencyFrames), false,
			"Performance.GPUSection"));
		m_GPURows.push_back(makeLine(DescribeBound(summary), summary.GPU.BoundBy == FrameBound::Unknown, "Performance.Bound"));
		m_GPURows.push_back(makeRow(TableRow::SwatchColor::Text, c_InvalidFrameStage, "GPU busy", summary.GPU.Busy, summary.GPU.Frames == 0));
		for (FrameStageID stage = 0; stage < summary.Stages.size(); stage++)
		{
			const FrameStageSummary& entry = summary.Stages[stage];
			if (entry.Kind == FrameStageKind::GPU)
				m_GPURows.push_back(makeRow(TableRow::SwatchColor::Stage, stage, entry.Name, entry.Time, entry.Time.Max <= 0.0f));
		}
	}

	void PerformancePanel::DrawStageTable()
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY
			| ImGuiTableFlags_NoSavedSettings;
		// The rest of the panel's height (the timeline left it room), so the panel itself never scrolls beside the table.
		if (!ImGui::BeginTable("Stages", 5, flags, ImVec2(0.0f, 0.0f)))
			return;
		// The totals come first and stay under the header while the stages scroll.
		ImGui::TableSetupScrollFreeze(0, 3);
		ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthStretch, 3.0f);
		for (const char* column : { "Avg ms", "p50 ms", "p95 ms", "Max ms" })
			ImGui::TableSetupColumn(column, ImGuiTableColumnFlags_WidthStretch, 1.0f);
		ImGui::TableHeadersRow();
		UI::ItemProbe::Record("Performance.StagesHeader");
		const auto drawRow = [&colors](const TableRow& row)
		{
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			const ImVec4& textColor = row.Secondary ? colors.TextSecondary : colors.Text;
			const bool hasValues = row.Swatch != TableRow::SwatchColor::None;
			if (hasValues)
			{
				Swatch(row.Swatch == TableRow::SwatchColor::Stage ? GetStageColor(row.Stage)
					: row.Swatch == TableRow::SwatchColor::Untimed ? GetUntimedColor() : colors.Text);
				ImGui::SameLine();
			}
			ImGui::TextColored(textColor, "%s", row.Name.c_str());
			if (hasValues)
			{
				for (size_t column = 0; column < row.Values.size(); column++)
				{
					ImGui::TableSetColumnIndex(static_cast<int>(column) + 1);
					ImGui::TextColored(textColor, "%s", row.Values[column].c_str());
				}
			}
			if (row.Probe)
				UI::ItemProbe::Record(row.Probe, true, 0, row.Name);
		};
		UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
		for (const TableRow& row : m_CPURows)
			drawRow(row);
		if (ShowsGPUNow())
		{
			for (const TableRow& row : m_GPURows)
				drawRow(row);
		}
		ImGui::PopFont();
		ImGui::EndTable();
	}

}
