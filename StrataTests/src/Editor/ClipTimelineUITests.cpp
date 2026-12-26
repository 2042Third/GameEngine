#include <doctest/doctest.h>

#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "Panels/ClipTimelinePanel.h"
#include "Panels/ContentBrowserPanel.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"
#include "UI/Timeline.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <string_view>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The feature project's Swing clip (one second) and its setup: Feet (foot spans, the sync track), Steps (ID moments at
	// 0.25 and 0.75), Swoosh (an ID span 0.3 to 0.6) and Windows (transition windows).
	constexpr AssetHandle c_SwingSetup = UUID(0xF7A0000000000014ull);
	constexpr AssetHandle c_SwingClip = UUID(0xB24808E5B27B99CDull);
	constexpr AssetHandle c_WaveClip = UUID(0x149C5DE55254DA1Full);
	constexpr uint32_t c_Steps = 1;
	constexpr uint32_t c_Swoosh = 2;

	// An editor with a copy of the feature project and the Clip Timeline showing the Swing clip's setup. Tall enough that the
	// docked panel shows every track and field.
	struct TimelineEditor
	{
		HarnessEditor Editor;

		explicit TimelineEditor(const std::string& name, const ImGuiHarness::Specification& specification = { ImVec2(1600.0f, 1400.0f), 1.0f })
			: Editor(specification, WithFeatureProject(name))
		{
			Editor.Frames(2);
			LoadAllAssets(*Editor.Context().GetAssetManager());
		}

		void Show(AssetHandle setup = c_SwingSetup)
		{
			Editor.Context().SetInspectedAsset(setup);
			Editor.Layer->GetPanels().Focus(EditorPanels::c_ClipTimeline);
			REQUIRE(Editor.FramesUntil([this]() { return IsShown(); }));
			Editor.Frames(2);
		}

		// The panel's window shows (a tab brought forward is drawn hidden in its first frames) with the Swoosh span drawn.
		bool IsShown()
		{
			const ImGuiWindow* window = Editor.FindPanelWindow(EditorPanels::c_ClipTimeline);
			return window && !window->Hidden && (!window->DockIsActive || window->DockTabIsVisible)
				&& UI::ItemProbe::Find("ClipTimeline.Item.2.0").has_value();
		}

		ClipTimelinePanel& Panel()
		{
			ClipTimelinePanel* panel = Editor.Layer->GetPanels().Get<ClipTimelinePanel>(EditorPanels::c_ClipTimeline);
			REQUIRE(panel);
			return *panel;
		}

		const UI::Timeline& Timeline() { return Panel().GetTimeline(); }

		UI::ItemProbe::Item Probe(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No item ", std::string(key), " in the last frame");
			return *item;
		}

		// The loaded setup (what graphs and previews use).
		const AnimationClipSetupData& Loaded(AssetHandle setup = c_SwingSetup)
		{
			const Ref<AnimationClipSetup> loaded = AssetManager::GetAsset<AnimationClipSetup>(setup);
			REQUIRE(loaded);
			m_Loaded = loaded;
			return loaded->GetData();
		}

		// The setup as saved.
		std::string ReadFile()
		{
			const std::filesystem::path path = Editor.Context().GetAssetManager()->GetAbsolutePath(c_SwingSetup);
			const std::optional<std::string> text = FileSystem::ReadText(path);
			REQUIRE(text.has_value());
			return *text;
		}

		size_t GetHistorySize() { return Editor.Context().GetUndoStack().GetHistory().size(); }

		// Presses the left button at `from`, moves to `to` in steps and, unless `release` is false, lets go.
		void Drag(const ImVec2& from, const ImVec2& to, bool release = true)
		{
			Editor.Harness.MoveMouse(from);
			Editor.Frames(1);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Editor.Frames(1);
			for (int step = 1; step <= 4; step++)
			{
				const float t = static_cast<float>(step) / 4.0f;
				Editor.Harness.MoveMouse(ImVec2(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t));
				Editor.Frames(1);
			}
			if (!release)
				return;
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Editor.Frames(2);
		}

		void DoubleClickAt(const ImVec2& position)
		{
			Editor.Harness.MoveMouse(position);
			Editor.Frames(1);
			for (int click = 0; click < 2; click++)
			{
				Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
				Editor.Frames(1);
				Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
				Editor.Frames(1);
			}
			Editor.Frames(2);
		}

		void PressKey(ImGuiKey key)
		{
			Editor.Harness.SetKey(key, true);
			Editor.Frames(1);
			Editor.Harness.SetKey(key, false);
			Editor.Frames(2);
		}

		// Types a number into a drag field (Ctrl+click turns it into text) in place of its value and presses Enter.
		void TypeNumber(std::string_view probeKey, std::string_view text)
		{
			// The modifier in a frame of its own: ImGui applies input queued after a key change a frame later.
			Editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			Editor.Frames(1);
			Editor.ClickAt(Probe(probeKey).GetCenter());
			Editor.Harness.SetKey(ImGuiKey_A, true);
			Editor.Frames(1);
			Editor.Harness.SetKey(ImGuiKey_A, false);
			Editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			Editor.Frames(1);
			Editor.Harness.TypeText(text);
			Editor.Frames(1);
			PressKey(ImGuiKey_Enter);
		}

		// The screen point of a time on a track's lane.
		ImVec2 LanePoint(uint32_t track, float seconds)
		{
			const UI::ItemProbe::Item lane = Probe(fmt::format("ClipTimeline.Lane.{}", track));
			return ImVec2(Timeline().GetTimeX(seconds), (lane.Min.y + lane.Max.y) * 0.5f);
		}

	private:
		Ref<AnimationClipSetup> m_Loaded;
	};

}

TEST_SUITE("Editor.UI.ClipTimeline")
{
	TEST_CASE("The Clip Timeline shows the clip setup the Content Browser opens, a lane per track and an item per event")
	{
		TimelineEditor timeline("ClipTimelineShows");
		ContentBrowserPanel* browser = timeline.Editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		REQUIRE(browser);
		CHECK_FALSE(timeline.Editor.Layer->GetPanels().IsOpen(EditorPanels::c_ClipTimeline));

		// A double click on the clip setup's tile opens the panel on it.
		REQUIRE(browser->RevealAsset(timeline.Editor.Context(), c_SwingSetup));
		timeline.Editor.Frames(3);
		const std::optional<ContentBrowserPanel::ItemRect> tile = browser->FindItemRect(c_SwingSetup);
		REQUIRE(tile.has_value());
		timeline.DoubleClickAt(ImVec2((tile->Min.x + tile->Max.x) * 0.5f, (tile->Min.y + tile->Max.y) * 0.5f));
		CHECK(timeline.Editor.Layer->GetPanels().IsOpen(EditorPanels::c_ClipTimeline));
		REQUIRE(timeline.Editor.FramesUntil([&]() { return timeline.IsShown(); }));
		CHECK(timeline.Panel().GetSetup() == c_SwingSetup);

		CHECK(timeline.Probe("ClipTimeline.Title").Text == "Swing");
		for (uint32_t track = 0; track < 4; track++)
		{
			CHECK(UI::ItemProbe::Find(fmt::format("ClipTimeline.Lane.{}", track)).has_value());
			CHECK(UI::ItemProbe::Find(fmt::format("ClipTimeline.Header.{}", track)).has_value());
		}
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Lane.4").has_value());
		CHECK(UI::ItemProbe::Find("ClipTimeline.Item.0.1").has_value());
		CHECK(UI::ItemProbe::Find("ClipTimeline.Item.1.1").has_value());
		CHECK(UI::ItemProbe::Find("ClipTimeline.Item.3.1").has_value());
		// Items sit where their times are: the Swoosh span from 0.3 to 0.6 seconds.
		const UI::ItemProbe::Item swoosh = timeline.Probe("ClipTimeline.Item.2.0");
		CHECK(swoosh.Min.x == doctest::Approx(timeline.Timeline().GetTimeX(0.3f)).epsilon(0.01));
		CHECK(swoosh.Max.x == doctest::Approx(timeline.Timeline().GetTimeX(0.6f)).epsilon(0.01));
	}

	TEST_CASE("The phase before a measured track's first one is drawn faintly, until the track is somebody's own")
	{
		TimelineEditor timeline("ClipTimelineOver");
		const AssetHandle strider = timeline.Editor.Context().GetAssetManager()->FindAssetByPath("Models/Strider.gltf");
		REQUIRE(strider.IsValid());
		const nlohmann::json made = timeline.Editor.Run("clip.create", { { "path", "Animations/Over.stclip" }, { "source", UUIDToJson(DeriveSubAssetHandle(strider, "Animation/Walk")) } });
		const AssetHandle setup = UUIDFromJson(made["asset"]).value();
		timeline.Editor.Context().SetInspectedAsset(setup);
		timeline.Editor.Layer->GetPanels().Focus(EditorPanels::c_ClipTimeline);
		const nlohmann::json& events = made["setup"]["Tracks"][0]["Events"];
		const size_t last = events.size() - 1;
		REQUIRE(timeline.Editor.FramesUntil([&]() { return UI::ItemProbe::Find(fmt::format("ClipTimeline.Item.0.{}", last)).has_value() && timeline.Panel().GetSetup() == setup; }));
		timeline.Editor.Frames(3);
		const float first = events[0]["Start"].get<float>();
		REQUIRE(first > 0.02f);
		const UI::ItemProbe::Item rest = timeline.Probe("ClipTimeline.Item.0.Before");
		CHECK(rest.Min.x == doctest::Approx(timeline.Timeline().GetTimeX(0.0f)).epsilon(0.01));
		CHECK(rest.Max.x == doctest::Approx(timeline.Timeline().GetTimeX(first)).epsilon(0.01));
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Item.1.Before").has_value());
		// A track of one's own is what it shows.
		timeline.Editor.Run("clip.moveEvent", { { "clip", made["asset"] }, { "track", "Feet" }, { "event", 0 }, { "start", first + 0.01f } });
		CHECK(timeline.Editor.FramesUntil([]() { return !UI::ItemProbe::Find("ClipTimeline.Item.0.Before").has_value(); }));
	}

	TEST_CASE("Dragging an event previews it without writing and commits one undo step when released")
	{
		TimelineEditor timeline("ClipTimelineDrag");
		timeline.Show();
		const std::string saved = timeline.ReadFile();
		const size_t history = timeline.GetHistorySize();

		// Six frames to the right: the span moves from 0.3 to 0.5 seconds.
		const UI::ItemProbe::Item swoosh = timeline.Probe("ClipTimeline.Item.2.0");
		const ImVec2 from = swoosh.GetCenter();
		const float distance = 6.0f * timeline.Timeline().GetFrameLength() * timeline.Timeline().GetPixelsPerSecond();
		timeline.Drag(from, ImVec2(from.x + distance, from.y), false);
		// While the button is down the loaded setup follows (graphs and the preview see it), nothing is written.
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.5f));
		CHECK(timeline.ReadFile() == saved);
		CHECK(timeline.GetHistorySize() == history);
		CHECK(timeline.Panel().IsAnimating());

		timeline.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		timeline.Editor.Frames(2);
		REQUIRE(timeline.GetHistorySize() == history + 1);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.5f));
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].Duration == doctest::Approx(0.3f));
		CHECK(timeline.ReadFile() != saved);
		CHECK(timeline.Timeline().GetSelectedItem() == UI::TimelineItemRef { c_Swoosh, 0 });

		timeline.Editor.Run("edit.undo");
		timeline.Editor.Frames(2);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.3f));
		CHECK(timeline.ReadFile() == saved);

		// The end of a span resizes it: three frames longer.
		const UI::ItemProbe::Item restored = timeline.Probe("ClipTimeline.Item.2.0");
		const ImVec2 end(restored.Max.x - 2.0f, restored.GetCenter().y);
		timeline.Drag(end, ImVec2(end.x + 3.0f * timeline.Timeline().GetFrameLength() * timeline.Timeline().GetPixelsPerSecond(), end.y));
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.3f));
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].Duration == doctest::Approx(0.4f));
		CHECK(timeline.GetHistorySize() == history + 1);

		// An event dragged past the next one: the preview sorts them, yet the command moves the dragged one (the setup is
		// restored before clip.moveEvent finds the event by its index).
		const ImVec2 step = timeline.Probe("ClipTimeline.Item.1.0").GetCenter();
		// To 0.9 seconds, a frame (times snap to frames).
		timeline.Drag(step, ImVec2(step.x + 0.65f * timeline.Timeline().GetPixelsPerSecond(), step.y));
		CHECK(timeline.GetHistorySize() == history + 2);
		const AnimationEventTrack* steps = timeline.Loaded().FindTrack("Steps");
		REQUIRE(steps->Events.size() == 2);
		CHECK(steps->Events[0].StartTime == doctest::Approx(0.75f));
		CHECK(steps->Events[1].StartTime == doctest::Approx(0.9f));
	}

	TEST_CASE("Escape ends a drag where it started, writing nothing")
	{
		TimelineEditor timeline("ClipTimelineCancel");
		timeline.Show();
		const std::string saved = timeline.ReadFile();
		const size_t history = timeline.GetHistorySize();
		const ImVec2 from = timeline.Probe("ClipTimeline.Item.2.0").GetCenter();
		timeline.Drag(from, ImVec2(from.x + 6.0f * timeline.Timeline().GetFrameLength() * timeline.Timeline().GetPixelsPerSecond(), from.y), false);
		REQUIRE(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.5f));

		timeline.PressKey(ImGuiKey_Escape);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.3f));
		timeline.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		timeline.Editor.Frames(2);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.3f));
		CHECK(timeline.GetHistorySize() == history);
		CHECK(timeline.ReadFile() == saved);
		CHECK_FALSE(timeline.Panel().IsAnimating());
	}

	TEST_CASE("A double click on a lane adds an event like the one before it, and Delete removes the selected event")
	{
		TimelineEditor timeline("ClipTimelineAddDelete");
		timeline.Show();
		const size_t history = timeline.GetHistorySize();

		timeline.DoubleClickAt(timeline.LanePoint(c_Steps, 0.5f));
		REQUIRE(timeline.GetHistorySize() == history + 1);
		const AnimationEventTrack* steps = timeline.Loaded().FindTrack("Steps");
		REQUIRE(steps->Events.size() == 3);
		CHECK(steps->Events[1].StartTime == doctest::Approx(0.5f));
		CHECK(steps->Events[1].ID == "Step");
		CHECK(timeline.Timeline().GetSelectedItem() == UI::TimelineItemRef { c_Steps, 1 });
		CHECK(UI::ItemProbe::Find("ClipTimeline.Item.1.2").has_value());

		timeline.PressKey(ImGuiKey_Delete);
		CHECK(timeline.GetHistorySize() == history + 2);
		steps = timeline.Loaded().FindTrack("Steps");
		REQUIRE(steps->Events.size() == 2);
		CHECK(steps->Events[0].StartTime == doctest::Approx(0.25f));
		CHECK(steps->Events[1].StartTime == doctest::Approx(0.75f));
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Item.1.2").has_value());
	}

	TEST_CASE("A track's flag button makes it the sync track, and clicking it again clears it")
	{
		TimelineEditor timeline("ClipTimelineSync");
		timeline.Show();
		const size_t history = timeline.GetHistorySize();
		REQUIRE(timeline.Loaded().FindSyncTrack() == timeline.Loaded().FindTrack("Feet"));

		REQUIRE(timeline.Editor.Click("ClipTimeline.Flag.2"));
		timeline.Editor.Frames(2);
		CHECK(timeline.GetHistorySize() == history + 1);
		CHECK(timeline.Loaded().FindSyncTrack() == timeline.Loaded().FindTrack("Swoosh"));
		CHECK_FALSE(timeline.Loaded().FindTrack("Feet")->IsSyncTrack);

		REQUIRE(timeline.Editor.Click("ClipTimeline.Flag.2"));
		timeline.Editor.Frames(2);
		CHECK(timeline.GetHistorySize() == history + 2);
		CHECK(timeline.Loaded().FindSyncTrack() == nullptr);
	}

	TEST_CASE("Ctrl and the wheel zoom, the ruler scrubs, and the selected animator follows the playhead")
	{
		TimelineEditor timeline("ClipTimelinePreview");
		timeline.Editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
		REQUIRE(timeline.Editor.FramesUntil([&]() { return !timeline.Editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*timeline.Editor.Context().GetAssetManager());
		const std::string rig = timeline.Editor.Run("entity.find", { { "name", "Arm Rig" } })["entities"][0].get<std::string>();
		timeline.Editor.Run("selection.set", { { "entities", { rig } } });
		timeline.Show();

		// Zoom around the mouse: the time under it stays put.
		const float before = timeline.Timeline().GetPixelsPerSecond();
		const ImVec2 point = timeline.LanePoint(c_Swoosh, 0.25f);
		timeline.Editor.Harness.MoveMouse(point);
		timeline.Editor.Frames(1);
		timeline.Editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		timeline.Editor.Harness.ScrollMouse(1.0f);
		timeline.Editor.Frames(1);
		timeline.Editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		timeline.Editor.Frames(1);
		CHECK(timeline.Timeline().GetPixelsPerSecond() > before);
		CHECK(timeline.Timeline().GetTimeAt(point.x) == doctest::Approx(0.25f).epsilon(0.01));

		// A click on the ruler puts the playhead there (snapped to a frame), and the rig is posed with the clip at that time.
		const UI::ItemProbe::Item ruler = timeline.Probe("ClipTimeline.Ruler");
		timeline.Editor.ClickAt(ImVec2(timeline.Timeline().GetTimeX(0.4f), ruler.GetCenter().y));
		timeline.Editor.Frames(1);
		CHECK(timeline.Timeline().GetPlayhead() == doctest::Approx(0.4f).epsilon(0.001));
		const AnimationPreview* preview = timeline.Editor.Context().FindAnimationPreview();
		REQUIRE(preview);
		REQUIRE(preview->GetCount() == 1);
		const AnimationPreview::Request request = preview->GetRequests().front().second;
		CHECK(request.Clip == c_SwingClip);
		CHECK(request.Time == doctest::Approx(0.4f).epsilon(0.001));
		CHECK_FALSE(timeline.Editor.Context().IsSceneModified());

		// Playing advances the playhead and the pose with it.
		REQUIRE(timeline.Editor.Click("ClipTimeline.Play"));
		timeline.Editor.Frames(6);
		CHECK(timeline.Timeline().IsPlaying());
		CHECK(timeline.Timeline().GetPlayhead() > 0.45f);
		CHECK(preview->GetRequests().front().second.Time == doctest::Approx(timeline.Timeline().GetPlayhead()));
		REQUIRE(timeline.Editor.Click("ClipTimeline.Play"));
		CHECK_FALSE(timeline.Timeline().IsPlaying());

		// Turning the preview off ends the panel's request: the rig shows its own pose again.
		REQUIRE(timeline.Editor.Click("ClipTimeline.Preview"));
		timeline.Editor.Frames(1);
		CHECK(preview->GetCount() == 0);
	}

	TEST_CASE("While the game plays, a dragged event and a typed start are one step each, which Ctrl+Z takes back and Ctrl+Y redoes")
	{
		TimelineEditor timeline("ClipTimelinePlayUndo");
		timeline.Show();
		timeline.Editor.RunToCompletion("play.start", { { "build", false } });
		REQUIRE(timeline.Editor.Context().IsPlaying());
		timeline.Show();
		const size_t history = timeline.GetHistorySize();
		auto start = [&timeline]() { return timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime; };
		auto chord = [&timeline](ImGuiKey key)
		{
			timeline.Editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			timeline.Editor.Harness.SetKey(key, true);
			timeline.Editor.Frames(1);
			timeline.Editor.Harness.SetKey(key, false);
			timeline.Editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			timeline.Editor.Frames(2);
		};

		// Six frames to the right: the span moves from 0.3 to 0.5 seconds.
		const ImVec2 from = timeline.Probe("ClipTimeline.Item.2.0").GetCenter();
		timeline.Drag(from, ImVec2(from.x + 6.0f * timeline.Timeline().GetFrameLength() * timeline.Timeline().GetPixelsPerSecond(), from.y));
		CHECK(start() == doctest::Approx(0.5f));
		CHECK(timeline.GetHistorySize() == history + 1);
		CHECK(timeline.Editor.Context().GetUndoStack().GetUndoName() == "Move event in Swing");
		timeline.TypeNumber("ClipTimeline.Details.Start", "0.1");
		CHECK(start() == doctest::Approx(0.1f));
		CHECK(timeline.GetHistorySize() == history + 2);
		CHECK(timeline.Editor.Context().GetUndoStack().GetUndoName() == "Move event in Swing");

		// The running game's animators read the loaded setup, which the steps replace at once.
		chord(ImGuiKey_Z);
		CHECK(start() == doctest::Approx(0.5f));
		chord(ImGuiKey_Z);
		CHECK(start() == doctest::Approx(0.3f));
		chord(ImGuiKey_Y);
		chord(ImGuiKey_Y);
		CHECK(start() == doctest::Approx(0.1f));
		CHECK(timeline.GetHistorySize() == history + 2);
		CHECK_FALSE(timeline.Editor.Context().IsSceneModified());
		timeline.Editor.RunToCompletion("play.stop");
	}

	TEST_CASE("The details edit the selected event's id and start, one undo step each")
	{
		TimelineEditor timeline("ClipTimelineDetails");
		timeline.Show();
		const size_t history = timeline.GetHistorySize();
		REQUIRE(timeline.Editor.Click("ClipTimeline.Item.2.0"));
		timeline.Editor.Frames(1);
		REQUIRE(timeline.Timeline().GetSelectedItem() == UI::TimelineItemRef { c_Swoosh, 0 });
		CHECK(timeline.GetHistorySize() == history); // A click selects: nothing moved

		REQUIRE(timeline.Editor.ReplaceText("ClipTimeline.Details.ID", "Whoosh"));
		timeline.PressKey(ImGuiKey_Enter);
		CHECK(timeline.GetHistorySize() == history + 1);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].ID == "Whoosh");

		timeline.TypeNumber("ClipTimeline.Details.Start", "0.1");
		CHECK(timeline.GetHistorySize() == history + 2);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.1f));

		timeline.Editor.Run("edit.undo");
		timeline.Editor.Run("edit.undo");
		timeline.Editor.Frames(2);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].ID == "Swoosh");
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.3f));
	}

	TEST_CASE("The Asset tab sets up a clip's events and opens them in the Clip Timeline")
	{
		TimelineEditor timeline("ClipTimelineSetUp");
		timeline.Editor.Context().SetInspectedAsset(c_WaveClip);
		timeline.Editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
		REQUIRE(timeline.Editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.SetUpEvents").has_value(); }));
		timeline.Editor.Frames(2);

		REQUIRE(timeline.Editor.Click("AssetInspector.SetUpEvents"));
		timeline.Editor.Frames(2);
		CHECK(timeline.Editor.Layer->GetPanels().IsOpen(EditorPanels::c_ClipTimeline));
		const AssetHandle created = timeline.Panel().GetSetup();
		REQUIRE(created.IsValid());
		CHECK(created != c_SwingSetup);
		const nlohmann::json info = timeline.Editor.Run("clip.info", { { "clip", UUIDToJson(created) } });
		CHECK(info["setup"]["Clip"] == UUIDToJson(c_WaveClip));
		CHECK(info["setup"]["Tracks"].empty());
		CHECK(std::filesystem::exists(timeline.Editor.Context().GetAssetManager()->GetAbsolutePath(created)));
		// The Asset tab inspects the new setup, offering its events.
		REQUIRE(timeline.Editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.EditEvents").has_value(); }));

		// A track added from the toolbar, then an event on it.
		REQUIRE(timeline.Editor.FramesUntil([&]() { return timeline.Editor.FindPanelWindow(EditorPanels::c_ClipTimeline)
			&& UI::ItemProbe::Find("ClipTimeline.AddTrack").has_value(); }));
		timeline.Editor.Layer->GetPanels().Focus(EditorPanels::c_ClipTimeline);
		timeline.Editor.Frames(3);
		REQUIRE(timeline.Editor.Click("ClipTimeline.AddTrack"));
		timeline.Editor.Frames(1);
		REQUIRE(timeline.Editor.Click("ClipTimeline.AddTrack.Foot"));
		timeline.Editor.Frames(2);
		const AnimationClipSetupData& data = timeline.Loaded(created);
		REQUIRE(data.Tracks.size() == 1);
		CHECK(data.Tracks[0].Name == "Events");
		CHECK(data.Tracks[0].Type == AnimationEventType::Foot);
		CHECK(data.Tracks[0].Kind == AnimationEventTrackKind::Duration);
		timeline.DoubleClickAt(timeline.LanePoint(0, 0.0f));
		REQUIRE(timeline.Loaded(created).Tracks[0].Events.size() == 1);
		CHECK(timeline.Loaded(created).Tracks[0].Events[0].Foot == FootPhase::LeftFootDown);
		CHECK(timeline.Loaded(created).Tracks[0].Events[0].Duration == doctest::Approx(0.25f));
	}
	TEST_CASE("A command or an undo during a drag ends the drag instead of saving it over the change")
	{
		TimelineEditor timeline("ClipTimelineConcurrent");
		timeline.Show();
		const size_t history = timeline.GetHistorySize();

		// The person drags Swoosh; meanwhile an agent adds a step.
		const ImVec2 from = timeline.Probe("ClipTimeline.Item.2.0").GetCenter();
		const float frame = timeline.Timeline().GetFrameLength() * timeline.Timeline().GetPixelsPerSecond();
		timeline.Drag(from, ImVec2(from.x + 6.0f * frame, from.y), false);
		REQUIRE(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime != doctest::Approx(0.3f));
		const nlohmann::json added = timeline.Editor.Run("clip.addEvent", { { "clip", UUIDToJson(c_SwingSetup) }, { "track", "Steps" }, { "start", 0.5 },
			{ "id", "Step" } });
		CHECK(added["event"] == 1);
		// The agent's step saved the file as it was plus its event, not the drag's preview.
		CHECK(timeline.ReadFile().find("\"Start\": 0.5") != std::string::npos);
		CHECK(timeline.GetHistorySize() == history + 1);

		// The drag goes on and is let go: it ends without a step, and the agent's event stays (in the file and loaded).
		timeline.Editor.Harness.MoveMouse(ImVec2(from.x + 9.0f * frame, from.y));
		timeline.Editor.Frames(1);
		timeline.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		timeline.Editor.Frames(2);
		CHECK(timeline.GetHistorySize() == history + 1);
		CHECK_FALSE(timeline.Panel().IsAnimating());
		CHECK(timeline.Loaded().FindTrack("Steps")->Events.size() == 3);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.3f));
		const std::string file = timeline.ReadFile();
		const Ref<AnimationClipSetup> saved = AnimationClipSetup::Deserialize(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(file.data()), file.size()));
		REQUIRE(saved);
		CHECK(saved->GetData() == timeline.Loaded());

		// An undo pressed during a drag: the undone setup stays, the drag writes nothing.
		const ImVec2 again = timeline.Probe("ClipTimeline.Item.2.0").GetCenter();
		timeline.Drag(again, ImVec2(again.x + 6.0f * frame, again.y), false);
		timeline.Editor.Run("edit.undo");
		timeline.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		timeline.Editor.Frames(2);
		CHECK(timeline.Loaded().FindTrack("Steps")->Events.size() == 2);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.3f));
		CHECK(timeline.Editor.Context().GetUndoStack().CanRedo());
	}

	TEST_CASE("The timeline counts in the clip's frames, and the toolbar says why nothing is previewed")
	{
		TimelineEditor timeline("ClipTimelineFrames");
		timeline.Show();
		const Ref<AnimationClip> clip = AssetManager::GetAsset<AnimationClip>(c_SwingClip);
		REQUIRE(clip);
		const float rate = clip->EstimateFrameRate();
		CHECK(timeline.Timeline().GetFrameRate() == (rate > 0.0f ? rate : UI::Timeline::c_DefaultFrameRate));

		// Nothing selected: no pose, and the toolbar says what to do.
		CHECK(timeline.Editor.Context().FindAnimationPreview()->GetCount() == 0);
		CHECK(timeline.Panel().GetPreviewNote().find("select an entity with an Animator") != std::string::npos);
		CHECK(UI::ItemProbe::Find("ClipTimeline.PreviewNote").has_value());
		// Turned off: nothing to say.
		REQUIRE(timeline.Editor.Click("ClipTimeline.Preview"));
		timeline.Editor.Frames(1);
		CHECK(timeline.Panel().GetPreviewNote().empty());
	}

	TEST_CASE("At 150% the note on why nothing is previewed stays inside the panel")
	{
		// A narrow window at 150%: the bottom dock is narrower than the toolbar's chips and the note.
		TimelineEditor timeline("ClipTimelineNote150", { ImVec2(1700.0f, 2000.0f), 1.5f }); // Tall enough for the panel to show
		timeline.Show();
		const std::optional<UI::ItemProbe::Item> note = UI::ItemProbe::Find("ClipTimeline.PreviewNote");
		REQUIRE(note.has_value());
		const ImGuiWindow* window = timeline.Editor.FindPanelWindow(EditorPanels::c_ClipTimeline);
		REQUIRE(window);
		CHECK(note->Min.x >= window->InnerRect.Min.x);
		CHECK(note->Max.x <= window->InnerRect.Max.x);
	}

	TEST_CASE("The toolbar goes to the ends and toggles looping and snapping; Space plays and the arrows step a frame")
	{
		TimelineEditor timeline("ClipTimelineControls");
		timeline.Show();
		const float frame = 1.0f / timeline.Timeline().GetFrameRate();

		REQUIRE(timeline.Editor.Click("ClipTimeline.End"));
		timeline.Editor.Frames(1);
		CHECK(timeline.Timeline().GetPlayhead() == doctest::Approx(1.0f));
		REQUIRE(timeline.Editor.Click("ClipTimeline.Start"));
		timeline.Editor.Frames(1);
		CHECK(timeline.Timeline().GetPlayhead() == 0.0f);

		// The panel has the keyboard focus (the click): the arrows step a frame each way and stop playing, Space plays and
		// pauses.
		timeline.PressKey(ImGuiKey_RightArrow);
		CHECK(timeline.Timeline().GetPlayhead() == doctest::Approx(frame));
		timeline.PressKey(ImGuiKey_RightArrow);
		timeline.PressKey(ImGuiKey_LeftArrow);
		CHECK(timeline.Timeline().GetPlayhead() == doctest::Approx(frame));
		timeline.PressKey(ImGuiKey_Space);
		CHECK(timeline.Timeline().IsPlaying());
		timeline.PressKey(ImGuiKey_Space);
		CHECK_FALSE(timeline.Timeline().IsPlaying());
		REQUIRE(timeline.Editor.Click("ClipTimeline.Play"));
		timeline.Editor.Frames(1);
		CHECK(timeline.Timeline().IsPlaying());
		timeline.PressKey(ImGuiKey_LeftArrow);
		CHECK_FALSE(timeline.Timeline().IsPlaying());

		// Looping and snapping, both on to begin with, toggle; writing nothing.
		const size_t history = timeline.GetHistorySize();
		CHECK(timeline.Timeline().IsLooping());
		REQUIRE(timeline.Editor.Click("ClipTimeline.Loop"));
		timeline.Editor.Frames(1);
		CHECK_FALSE(timeline.Timeline().IsLooping());
		CHECK(timeline.Timeline().IsSnapping());
		REQUIRE(timeline.Editor.Click("ClipTimeline.Snap"));
		timeline.Editor.Frames(1);
		CHECK_FALSE(timeline.Timeline().IsSnapping());
		REQUIRE(timeline.Editor.Click("ClipTimeline.Snap"));
		timeline.Editor.Frames(1);
		CHECK(timeline.Timeline().IsSnapping());
		CHECK(timeline.GetHistorySize() == history);
	}

	TEST_CASE("The context menu deletes and expands events, adds one, sets the sync track and deletes a track, one undo step each")
	{
		TimelineEditor timeline("ClipTimelineMenu");
		timeline.Show();
		size_t history = timeline.GetHistorySize();
		const float length = AssetManager::GetAsset<AnimationClip>(c_SwingClip)->GetDuration();
		const auto rightClick = [&](const ImVec2& position)
		{
			timeline.Editor.Harness.MoveMouse(position);
			timeline.Editor.Frames(1);
			timeline.Editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			timeline.Editor.Frames(1);
			timeline.Editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			timeline.Editor.Frames(2);
		};
		const auto choose = [&](std::string_view item)
		{
			CAPTURE(item);
			REQUIRE(timeline.Editor.Click(fmt::format("ClipTimeline.Menu.{}", item)));
			timeline.Editor.Frames(2);
			CHECK(timeline.GetHistorySize() == ++history);
			CHECK_FALSE(UI::ItemProbe::Find(fmt::format("ClipTimeline.Menu.{}", item)).has_value());
		};

		// On an event: its own items, and a span's Expand.
		rightClick(timeline.Probe("ClipTimeline.Item.2.0").GetCenter());
		CHECK(UI::ItemProbe::Find("ClipTimeline.Menu.DeleteEvent").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Menu.AddEvent").has_value());
		choose("Expand");
		REQUIRE(timeline.Loaded().FindTrack("Swoosh")->Events.size() == 1);
		const AnimationClipEvent expanded = timeline.Loaded().FindTrack("Swoosh")->Events[0];
		CHECK(expanded.StartTime == doctest::Approx(0.3f));
		CHECK(expanded.StartTime + expanded.Duration == doctest::Approx(length));

		// A moment has nothing to expand.
		rightClick(timeline.Probe("ClipTimeline.Item.1.0").GetCenter());
		CHECK(UI::ItemProbe::Find("ClipTimeline.Menu.DeleteEvent").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Menu.Expand").has_value());
		timeline.PressKey(ImGuiKey_Escape);

		rightClick(timeline.Probe("ClipTimeline.Item.2.0").GetCenter());
		choose("DeleteEvent");
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events.empty());

		// On empty space: an event where it was opened, like the track's others.
		rightClick(timeline.LanePoint(c_Swoosh, 0.4f));
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Menu.DeleteEvent").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Menu.FillGaps").has_value()); // No events to fill between
		choose("AddEvent");
		REQUIRE(timeline.Loaded().FindTrack("Swoosh")->Events.size() == 1);
		CHECK(timeline.Loaded().FindTrack("Swoosh")->Events[0].StartTime == doctest::Approx(0.4f).epsilon(0.02));

		rightClick(timeline.LanePoint(c_Swoosh, 0.05f));
		choose("Sync");
		CHECK(timeline.Loaded().FindSyncTrack() == timeline.Loaded().FindTrack("Swoosh"));
		rightClick(timeline.LanePoint(c_Swoosh, 0.05f));
		choose("Sync");
		CHECK(timeline.Loaded().FindSyncTrack() == nullptr);

		// Fill the gaps of the Windows spans: they tile the clip, and make its sync track.
		rightClick(timeline.LanePoint(3, length - 0.01f));
		choose("FillGaps");
		const AnimationEventTrack* windows = timeline.Loaded().FindTrack("Windows");
		REQUIRE(windows);
		CHECK(timeline.Loaded().FindSyncTrack() == windows);
		REQUIRE(windows->Events.size() >= 2);
		for (size_t index = 1; index < windows->Events.size(); index++)
			CHECK(windows->Events[index - 1].StartTime + windows->Events[index - 1].Duration == doctest::Approx(windows->Events[index].StartTime));

		// A track header's menu deletes the track.
		rightClick(timeline.Probe("ClipTimeline.Header.1").GetCenter());
		choose("DeleteTrack");
		CHECK(timeline.Loaded().FindTrack("Steps") == nullptr);
		CHECK(timeline.Loaded().Tracks.size() == 3);
	}

	TEST_CASE("The track details rename the track, make it the sync track and delete it; a span's Duration is typed")
	{
		TimelineEditor timeline("ClipTimelineTrackDetails");
		timeline.Show();
		const size_t history = timeline.GetHistorySize();
		const float length = AssetManager::GetAsset<AnimationClip>(c_SwingClip)->GetDuration();

		REQUIRE(timeline.Editor.Click("ClipTimeline.Header.2"));
		timeline.Editor.Frames(2);
		REQUIRE(timeline.Timeline().GetSelectedTrack() == c_Swoosh);
		REQUIRE(timeline.Editor.ReplaceText("ClipTimeline.Details.Name", "Whoosh"));
		timeline.PressKey(ImGuiKey_Enter);
		CHECK(timeline.GetHistorySize() == history + 1);
		CHECK(timeline.Loaded().FindTrack("Swoosh") == nullptr);
		REQUIRE(timeline.Loaded().FindTrack("Whoosh") != nullptr);

		REQUIRE(timeline.Editor.Click("ClipTimeline.Details.Sync"));
		timeline.Editor.Frames(2);
		CHECK(timeline.GetHistorySize() == history + 2);
		CHECK(timeline.Loaded().FindSyncTrack() == timeline.Loaded().FindTrack("Whoosh"));
		REQUIRE(timeline.Editor.Click("ClipTimeline.Details.Sync"));
		timeline.Editor.Frames(2);
		CHECK(timeline.GetHistorySize() == history + 3);
		CHECK(timeline.Loaded().FindSyncTrack() == nullptr);

		// The span's Duration: typed, and kept within the clip.
		REQUIRE(timeline.Editor.Click("ClipTimeline.Item.2.0"));
		timeline.Editor.Frames(1);
		timeline.TypeNumber("ClipTimeline.Details.Duration", "0.2");
		CHECK(timeline.GetHistorySize() == history + 4);
		CHECK(timeline.Loaded().FindTrack("Whoosh")->Events[0].Duration == doctest::Approx(0.2f));
		timeline.TypeNumber("ClipTimeline.Details.Duration", "50");
		CHECK(timeline.GetHistorySize() == history + 5);
		const AnimationClipEvent& span = timeline.Loaded().FindTrack("Whoosh")->Events[0];
		CHECK(span.StartTime + span.Duration == doctest::Approx(length));

		REQUIRE(timeline.Editor.Click("ClipTimeline.Header.2"));
		timeline.Editor.Frames(2);
		REQUIRE(timeline.Editor.Click("ClipTimeline.Details.DeleteTrack"));
		timeline.Editor.Frames(2);
		CHECK(timeline.GetHistorySize() == history + 6);
		CHECK(timeline.Loaded().FindTrack("Whoosh") == nullptr);
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Details.Name").has_value());
	}

	TEST_CASE("A measured track says that it follows its clip, until one of its events is dragged")
	{
		TimelineEditor timeline("ClipTimelineMeasured");
		const AssetHandle model = timeline.Editor.Context().GetAssetManager()->FindAssetByPath("Models/Strider.gltf");
		REQUIRE(model.IsValid());
		const nlohmann::json created = timeline.Editor.Run("clip.create", { { "path", "Animations/Walk.stclip" }, { "source", UUIDToJson(DeriveSubAssetHandle(model, "Animation/Walk")) } });
		const AssetHandle setup = UUIDFromJson(created["asset"]).value();
		timeline.Editor.Context().SetInspectedAsset(setup);
		timeline.Editor.Layer->GetPanels().Focus(EditorPanels::c_ClipTimeline);
		REQUIRE(timeline.Editor.FramesUntil([]() { return UI::ItemProbe::Find("ClipTimeline.Item.1.0").has_value() && !UI::ItemProbe::Find("ClipTimeline.Item.2.0").has_value(); }));
		timeline.Editor.Frames(2);
		REQUIRE(timeline.Editor.Click("ClipTimeline.Header.1"));
		timeline.Editor.Frames(2);
		CHECK(UI::ItemProbe::Find("ClipTimeline.Details.Measured").has_value());

		const float start = timeline.Loaded(setup).Tracks[1].Events[0].StartTime;
		const ImVec2 from = timeline.Probe("ClipTimeline.Item.1.0").GetCenter();
		const float distance = 3.0f * timeline.Timeline().GetFrameLength() * timeline.Timeline().GetPixelsPerSecond();
		timeline.Drag(from, ImVec2(from.x + distance, from.y), false);
		// What plays is the drag, not the clip's steps.
		CHECK(timeline.Loaded(setup).Tracks[1].Events[0].StartTime > start);
		CHECK_FALSE(timeline.Loaded(setup).Tracks[1].Measured);
		timeline.Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		timeline.Editor.Frames(2);
		CHECK_FALSE(timeline.Loaded(setup).Tracks[1].Measured);
		CHECK(timeline.Loaded(setup).Tracks[0].Measured);
		REQUIRE(timeline.Editor.Click("ClipTimeline.Header.1"));
		timeline.Editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("ClipTimeline.Details.Measured").has_value());
		timeline.Editor.Run("edit.undo");
		timeline.Editor.Frames(2);
		CHECK(timeline.Loaded(setup).Tracks[1].Measured);
		CHECK(timeline.Loaded(setup).Tracks[1].Events[0].StartTime == start);
	}

	TEST_CASE("Shift and the wheel pan a zoomed timeline, and the view stays within the clip")
	{
		TimelineEditor timeline("ClipTimelinePan");
		timeline.Show();
		const float length = AssetManager::GetAsset<AnimationClip>(c_SwingClip)->GetDuration();
		const ImVec2 point = timeline.LanePoint(c_Swoosh, length * 0.5f);
		timeline.Editor.Harness.MoveMouse(point);
		timeline.Editor.Frames(1);
		const auto wheel = [&](ImGuiKey modifier, float notches)
		{
			timeline.Editor.Harness.SetKey(modifier, true);
			timeline.Editor.Frames(1);
			timeline.Editor.Harness.ScrollMouse(notches);
			timeline.Editor.Frames(1);
			timeline.Editor.Harness.SetKey(modifier, false);
			timeline.Editor.Frames(1);
		};
		// Fitted, the whole clip shows: there is nowhere to pan.
		const float fitted = timeline.Timeline().GetTimeAt(point.x);
		wheel(ImGuiMod_Shift, -1.0f);
		CHECK(timeline.Timeline().GetTimeAt(point.x) == doctest::Approx(fitted));

		wheel(ImGuiMod_Ctrl, 3.0f);
		const float zoomed = timeline.Timeline().GetTimeAt(point.x);
		// The wheel down moves the view later in the clip, up earlier; the lanes do not scroll.
		wheel(ImGuiMod_Shift, -1.0f);
		const float later = timeline.Timeline().GetTimeAt(point.x);
		CHECK(later > zoomed);
		wheel(ImGuiMod_Shift, 1.0f);
		CHECK(timeline.Timeline().GetTimeAt(point.x) == doctest::Approx(zoomed).epsilon(0.001));

		// Far past the start the view stops with the start in view, and past the end with the end in view.
		const UI::ItemProbe::Item lane = timeline.Probe("ClipTimeline.Lane.0");
		for (int notch = 0; notch < 20; notch++)
			wheel(ImGuiMod_Shift, 1.0f);
		const float start = timeline.Timeline().GetTimeX(0.0f);
		CHECK(start >= lane.Min.x);
		CHECK(timeline.Timeline().GetTimeAt(lane.Min.x) <= 0.0f);
		wheel(ImGuiMod_Shift, 1.0f);
		CHECK(timeline.Timeline().GetTimeX(0.0f) == doctest::Approx(start));
		for (int notch = 0; notch < 40; notch++)
			wheel(ImGuiMod_Shift, -1.0f);
		const float end = timeline.Timeline().GetTimeX(length);
		CHECK(end <= lane.Max.x);
		CHECK(timeline.Timeline().GetTimeAt(lane.Max.x) >= length);
		wheel(ImGuiMod_Shift, -1.0f);
		CHECK(timeline.Timeline().GetTimeX(length) == doctest::Approx(end));
	}
}
