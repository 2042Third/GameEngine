// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationClip.cpp,
// Code/EngineTools/Animation/Events/AnimationEventTimeline.cpp, Code/EngineTools/Animation/Events/AnimationEventTracks.cpp
#include "Panels/ClipTimelinePanel.h"

#include "Editor/ClipSetupEdit.h"
#include "Editor/EditorContext.h"
#include "UI/BlenderActions.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr float c_DetailsWidth = 20.0f; // Font sizes: the fields beside the timeline
		constexpr float c_DefaultSpan = 0.25f;  // Seconds: a span added with a double click
		// Esoterica's order of the foot phases in a walk cycle: an event added after one takes the next phase.
		constexpr FootPhase c_FootCycle[] = { FootPhase::LeftFootDown, FootPhase::RightFootPassing, FootPhase::RightFootDown, FootPhase::LeftFootPassing };

		PropertyInfo MakeProperty(std::string name, PropertyType type, std::string tooltip)
		{
			PropertyInfo property;
			property.Name = name;
			property.DisplayName = std::move(name);
			property.Type = type;
			property.Tooltip = std::move(tooltip);
			return property;
		}

		PropertyInfo MakeSecondsProperty(std::string name, std::string tooltip)
		{
			PropertyInfo property = MakeProperty(std::move(name), PropertyType::Float, std::move(tooltip));
			property.Speed = 0.005f;
			return property;
		}

		const PropertyInfo& GetFootProperty()
		{
			static const PropertyInfo c_Foot = []()
			{
				PropertyInfo property = MakeProperty("Foot", PropertyType::Enum, "The foot phase the span marks (which foot is down or passing): "
					"foot IK locks a planted foot by it, and scripts receive its name (OnAnimationEvent)");
				for (const FootPhase phase : { FootPhase::LeftFootDown, FootPhase::RightFootPassing, FootPhase::RightFootDown, FootPhase::LeftFootPassing, FootPhase::None })
					property.EnumValues.push_back({ FootPhaseToString(phase), static_cast<int32_t>(phase), {} });
				return property;
			}();
			return c_Foot;
		}

		const PropertyInfo& GetRuleProperty()
		{
			static const PropertyInfo c_Rule = []()
			{
				PropertyInfo property = MakeProperty("Rule", PropertyType::Enum, "What the window allows while it is sampled: any transition out of the "
					"state, those that accept conditional markers, or none");
				for (const TransitionRule rule : { TransitionRule::AllowTransition, TransitionRule::ConditionallyAllowTransition, TransitionRule::BlockTransition })
					property.EnumValues.push_back({ TransitionRuleToString(rule), static_cast<int32_t>(rule), {} });
				return property;
			}();
			return c_Rule;
		}

		// Esoterica's item colors (FootEvent::GetPhaseColor, GetTransitionMarkerColor) in the theme's tokens.
		ImVec4 GetEventColor(const AnimationEventTrack& track, const AnimationClipEvent& event)
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			if (track.Type == AnimationEventType::Foot)
			{
				switch (event.Foot)
				{
					case FootPhase::LeftFootDown:
						return colors.Info;
					case FootPhase::RightFootPassing:
						return colors.Warning;
					case FootPhase::RightFootDown:
						return colors.Success;
					case FootPhase::LeftFootPassing:
						return colors.Accent;
					case FootPhase::None:
						return colors.TextDisabled;
				}
			}
			if (track.Type == AnimationEventType::Transition)
			{
				switch (event.Rule)
				{
					case TransitionRule::AllowTransition:
						return colors.Success;
					case TransitionRule::ConditionallyAllowTransition:
						return colors.Warning;
					case TransitionRule::BlockTransition:
						return colors.Error;
				}
			}
			return colors.Accent;
		}

		std::string GetEventLabel(const AnimationEventTrack& track, const AnimationClipEvent& event)
		{
			switch (track.Type)
			{
				case AnimationEventType::Foot:
					return FootPhaseToString(event.Foot);
				case AnimationEventType::Transition:
					return event.ID.empty() ? std::string(TransitionRuleToString(event.Rule)) : fmt::format("{} ({})", event.ID, TransitionRuleToString(event.Rule));
				case AnimationEventType::ID:
					break;
			}
			return event.ID;
		}

		const char* GetTrackIcon(const AnimationEventTrack& track)
		{
			switch (track.Type)
			{
				case AnimationEventType::Foot:
					return Icons::Footprints;
				case AnimationEventType::Transition:
					return Icons::Signpost;
				case AnimationEventType::ID:
					break;
			}
			return track.Kind == AnimationEventTrackKind::Immediate ? Icons::Diamond : Icons::MoveHorizontal;
		}

		std::string DescribeTrack(const AnimationEventTrack& track)
		{
			std::string text;
			switch (track.Type)
			{
				case AnimationEventType::ID:
					text = track.Kind == AnimationEventTrackKind::Immediate ? "ID events: named moments, such as footstep sounds"
						: "ID spans: named stretches of the clip";
					break;
				case AnimationEventType::Foot:
					text = "Foot phases: which foot is planted or passing";
					break;
				case AnimationEventType::Transition:
					text = "Transition windows: where transitions may leave the state";
					break;
			}
			if (track.IsSyncTrack)
				text += "\nThe sync track: its events keep clips blended with this one in phase";
			return text;
		}

		bool IsValidEvent(const AnimationClipSetupData& data, UI::TimelineItemRef event)
		{
			return event.Track < data.Tracks.size() && event.Item < data.Tracks[event.Track].Events.size();
		}

		// A track name the setup does not have yet: the base, then "<base> 2", "<base> 3"...
		std::string MakeUniqueTrackName(const AnimationClipSetupData& data, const std::string& base)
		{
			const std::string name = base.empty() ? std::string("Events") : base;
			if (!data.FindTrack(name))
				return name;
			for (uint32_t number = 2;; number++)
			{
				std::string candidate = fmt::format("{} {}", name, number);
				if (!data.FindTrack(candidate))
					return candidate;
			}
		}

		void DrawEmptyState(const char* text)
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize()));
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Display);
			const float iconWidth = ImGui::CalcTextSize(Icons::Clapperboard).x;
			ImGui::SetCursorPosX(std::max((ImGui::GetContentRegionAvail().x - iconWidth) * 0.5f, 0.0f) + ImGui::GetCursorPosX());
			ImGui::TextColored(colors.TextDisabled, "%s", Icons::Clapperboard);
			ImGui::PopFont();
			UI::CenteredText("ClipTimeline.Empty", text, colors.TextSecondary);
		}

	}

	ClipTimelinePanel::ClipTimelinePanel()
		: m_Timeline("ClipTimeline")
	{
	}

	void ClipTimelinePanel::ShowSetup(AssetHandle setup)
	{
		if (setup == m_Setup)
			return;
		m_Setup = setup;
		m_Timeline.CancelEdit();
		m_Timeline.ClearSelection();
		m_Timeline.SetPlaying(false);
		m_Timeline.SetPlayhead(0.0f);
		m_Timeline.FitView();
		m_PendingProblem.clear();
	}

	void ClipTimelinePanel::OnUpdate(EditorPanelContext& panelContext)
	{
		// The clip setup the Asset tab inspected last, also while the panel is closed: opening it shows that one.
		EditorContext& context = panelContext.Context;
		if (context.GetInspectionVersion() == m_InspectionVersion)
			return;
		m_InspectionVersion = context.GetInspectionVersion();
		const AssetHandle inspected = context.GetInspectedAsset();
		if (inspected.IsValid() && AssetManager::GetAssetType(inspected) == AssetType::AnimationClipSetup)
			ShowSetup(inspected);
	}

	void ClipTimelinePanel::OnHidden(EditorPanelContext& panelContext)
	{
		CancelPending(panelContext.Context);
		m_Timeline.CancelEdit();
		m_Timeline.SetPlaying(false);
		StopPreview(panelContext.Context);
	}

	void ClipTimelinePanel::OnImGuiRender(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		EditorAssetManager* assets = context.GetAssetManager();
		// A drag of another setup (shown before this one) never finished: that setup is restored.
		if (m_Pending && m_Pending->Setup != m_Setup)
			CancelPending(context);

		const std::optional<AssetMetadata> metadata = assets && m_Setup.IsValid() ? assets->GetMetadata(m_Setup) : std::nullopt;
		if (!metadata || metadata->Type != AssetType::AnimationClipSetup)
		{
			m_Pending.reset();
			StopPreview(context);
			DrawEmptyState(assets ? "No clip setup shown. Double-click a clip setup (.stclip) in the Content Browser, or set up an animation clip's events "
				"from its Asset tab (Set Up Events), to place its events and sync track here."
				: "Open a project to edit the events of its animation clips.");
			return;
		}
		const Ref<AnimationClipSetup> setup = AssetManager::GetAsset<AnimationClipSetup>(m_Setup);
		if (!setup)
		{
			StopPreview(context);
			if (AssetManager::GetAssetState(m_Setup) == AssetState::Failed)
				ImGui::TextColored(colors.Error, "%s  The clip setup could not be loaded: %s", Icons::TriangleAlert, assets->GetAssetError(m_Setup).c_str());
			else
				ImGui::TextColored(colors.TextSecondary, "Loading %s...", metadata->Name.c_str());
			return;
		}
		// Something else replaced the setup during a drag (an agent's clip.* command, an undo, the file reloaded): the drag
		// started from data that is no longer saved, so it ends here; committing or restoring it would overwrite that change.
		if (m_Pending && m_Pending->Published.lock() != setup)
			AbandonPending();
		const AssetHandle clipHandle = setup->GetClip();
		const Ref<AnimationClip> clip = AssetManager::GetAssetType(clipHandle) == AssetType::AnimationClip ? AssetManager::GetAsset<AnimationClip>(clipHandle) : nullptr;
		if (!clip)
		{
			StopPreview(context);
			const bool failed = AssetManager::GetAssetType(clipHandle) != AssetType::AnimationClip || AssetManager::GetAssetState(clipHandle) == AssetState::Failed;
			if (failed)
				ImGui::TextColored(colors.Error, "%s  %s names an animation clip that does not load (clip.setOptions changes it)", Icons::TriangleAlert, metadata->Name.c_str());
			else
				ImGui::TextColored(colors.TextSecondary, "Loading the clip of %s...", metadata->Name.c_str());
			return;
		}
		// What plays: measured tracks with the steps the clip has now.
		const Ref<const AnimationClipSetup> bound = setup->GetBound(clip);
		const Ref<const AnimationClipSetup> source = bound ? bound : Ref<const AnimationClipSetup>(setup);
		const AnimationClipSetupData& loaded = source->GetData();
		const float length = clip->GetDuration();
		// Times count in the clip's own frames (the rate its keys were sampled at), or 30 a second when its keys do not tell.
		if (m_FrameRateClip.lock() != clip)
		{
			m_FrameRateClip = clip;
			m_Timeline.SetFrameRate(clip->EstimateFrameRate());
		}
		// Held for the frame: an edit made while drawing may end the drag.
		const std::shared_ptr<const AnimationClipSetupData> pendingData = m_Pending ? m_Pending->Edited : nullptr;
		const AnimationClipSetupData& shown = pendingData ? *pendingData : loaded;
		UpdateView(source, shown);

		DrawToolbar(panelContext, metadata->Name, loaded, *clip);

		const float fontSize = ImGui::GetFontSize();
		const ImVec2 available = ImGui::GetContentRegionAvail();
		const float detailsWidth = std::min(fontSize * c_DetailsWidth, available.x * 0.4f);
		UI::TimelineActions actions;
		if (ImGui::BeginChild("Timeline", ImVec2(std::max(available.x - detailsWidth - ImGui::GetStyle().ItemSpacing.x, fontSize), available.y)))
		{
			actions = m_Timeline.Draw(m_ViewTracks, length, ImGui::GetIO().DeltaTime);
			DrawContextMenu(panelContext, shown, length);
		}
		ImGui::EndChild();
		ImGui::SameLine();
		if (ImGui::BeginChild("Details", ImVec2(0.0f, available.y), ImGuiChildFlags_Borders))
			DrawDetails(panelContext, shown, length);
		ImGui::EndChild();

		HandleActions(panelContext, actions, shown, length);
		UpdatePreview(context, clipHandle, clip);
	}

	void ClipTimelinePanel::UpdateView(const Ref<const AnimationClipSetup>& loaded, const AnimationClipSetupData& shown)
	{
		const uint64_t pendingVersion = m_Pending ? m_PendingVersion : ~0ull;
		if (m_ViewSource == loaded && m_ViewPendingVersion == pendingVersion && m_ViewSetup == m_Setup)
			return;
		m_ViewSource = loaded;
		m_ViewPendingVersion = pendingVersion;
		m_ViewSetup = m_Setup;
		m_ViewItems.assign(shown.Tracks.size(), {});
		m_ViewLabels.assign(shown.Tracks.size(), {});
		m_ViewDescriptions.assign(shown.Tracks.size(), {});
		m_ViewTracks.assign(shown.Tracks.size(), {});
		// The labels first: the items' views point into them.
		for (size_t trackIndex = 0; trackIndex < shown.Tracks.size(); trackIndex++)
		{
			const AnimationEventTrack& track = shown.Tracks[trackIndex];
			for (const AnimationClipEvent& event : track.Events)
				m_ViewLabels[trackIndex].push_back(GetEventLabel(track, event));
			m_ViewDescriptions[trackIndex] = DescribeTrack(track);
		}
		for (size_t trackIndex = 0; trackIndex < shown.Tracks.size(); trackIndex++)
		{
			const AnimationEventTrack& track = shown.Tracks[trackIndex];
			std::vector<UI::TimelineItem>& items = m_ViewItems[trackIndex];
			for (size_t index = 0; index < track.Events.size(); index++)
			{
				const AnimationClipEvent& event = track.Events[index];
				// The clip is in a measured track's last phase until the first one begins (AnimationClipSetup::Bind).
				const bool goesOn = track.Measured && track.Type == AnimationEventType::Foot && index + 1 == track.Events.size();
				items.push_back({ event.StartTime, event.Duration, m_ViewLabels[trackIndex][index], GetEventColor(track, event), goesOn ? track.Events.front().StartTime : 0.0f });
			}
			UI::TimelineTrack& view = m_ViewTracks[trackIndex];
			view.Name = track.Name;
			view.Description = m_ViewDescriptions[trackIndex];
			view.Icon = GetTrackIcon(track);
			view.Immediate = track.Kind == AnimationEventTrackKind::Immediate;
			view.FlagIcon = Icons::RefreshCw;
			view.FlagTooltip = track.IsSyncTrack ? "The sync track: its events keep clips blended with this one in phase. Click to clear it"
				: "Make this the sync track: its events keep clips blended with this one in phase";
			view.Flagged = track.IsSyncTrack;
			view.Items = items;
		}
	}

	void ClipTimelinePanel::DrawToolbar(EditorPanelContext& panelContext, const std::string& setupName, const AnimationClipSetupData& data, const AnimationClip& clip)
	{
		EditorContext& context = panelContext.Context;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
		ImGui::AlignTextToFramePadding();
		ImGui::Text("%s  %s", Icons::Clapperboard, setupName.c_str());
		ImGui::PopFont();
		UI::ItemProbe::Record("ClipTimeline.Title", true, 0, setupName);
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(colors.TextSecondary, "%s, %.3f s", clip.GetName().c_str(), clip.GetDuration());

		ImGui::SameLine();
		bool loop = data.Loop;
		if (UI::ToggleChip("ClipTimeline.Setup.Loop", Icons::Repeat, "Loop", &loop, "Whether animation graphs play the clip looping (clip.setOptions)"))
			RunCommand(panelContext, "clip.setOptions", { { "loop", loop } });
		ImGui::SameLine();
		bool rootMotion = data.RootMotion;
		if (UI::ToggleChip("ClipTimeline.Setup.RootMotion", Icons::Footprints, "Root Motion", &rootMotion,
			"Whether animation graphs sample the clip's root motion, which moves the character (clip.setOptions)"))
		{
			RunCommand(panelContext, "clip.setOptions", { { "rootMotion", rootMotion } });
		}
		ImGui::SameLine();
		UI::ButtonStyle addStyle;
		addStyle.Enabled = data.Tracks.size() < AnimationClipSetup::c_MaxTracks;
		if (UI::ToolbarButton("ClipTimeline.AddTrack", Icons::ListPlus, "Add Track", "Add a track of events: ID events or spans, foot phases or "
			"transition windows", addStyle))
		{
			m_NewTrackName = MakeUniqueTrackName(data, "Events");
			ImGui::OpenPopup("AddTrack");
		}
		DrawAddTrackPopup(panelContext, data);
		if (panelContext.Shell && context.GetAssetManager() && BlenderActions::FindModel(*context.GetAssetManager(), data.Clip).IsValid())
		{
			// At the frame the playhead is on. A menu, since a mirrored clip leaves a choice.
			ImGui::SameLine();
			if (UI::ToolbarButton("ClipTimeline.Blender", Icons::Bone, "Blender", "Edit the clip in Blender at the playhead, or start a new one from the pose there"))
				ImGui::OpenPopup("ClipTimeline.BlenderMenu");
			if (ImGui::BeginPopup("ClipTimeline.BlenderMenu"))
			{
				BlenderActions::DrawClipItems(context, *panelContext.Shell, data.Clip, "ClipTimeline.Menu", m_Timeline.GetPlayhead());
				ImGui::EndPopup();
			}
		}

		// The preview: the selected animator posed at the playhead.
		const Entity primary = context.IsPlaying() ? Entity() : context.GetPrimarySelection();
		const bool hasAnimator = primary && primary.HasComponent<AnimatorComponent>();
		const std::string label = hasAnimator ? fmt::format("Preview on {}", primary.GetName()) : std::string("Preview");
		ImGui::SameLine();
		UI::ToggleChip("ClipTimeline.Preview", Icons::Bone, label.c_str(), &m_PreviewEnabled, hasAnimator
			? "Pose the selected animator with this clip at the playhead (the scene does not change)"
			: "Select an entity with an Animator while the scene is edited to pose it with this clip at the playhead", hasAnimator);

		if (!m_PreviewNote.empty())
		{
			// Beside the chips while it fits, else on a line of its own, wrapped within the panel (it ran past the panel's edge
			// at 150%).
			ImGui::SameLine();
			if (ImGui::CalcTextSize(m_PreviewNote.c_str()).x > ImGui::GetContentRegionAvail().x)
				ImGui::NewLine();
			ImGui::AlignTextToFramePadding();
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(m_PreviewNote.c_str());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("ClipTimeline.PreviewNote", true, 0, m_PreviewNote);
		}

		if (m_Pending && !m_PendingProblem.empty())
		{
			ImGui::TextColored(colors.Warning, "%s  %s", Icons::TriangleAlert, m_PendingProblem.c_str());
			UI::ItemProbe::Record("ClipTimeline.Problem", true, 0, m_PendingProblem);
		}
	}

	void ClipTimelinePanel::DrawAddTrackPopup(EditorPanelContext& panelContext, const AnimationClipSetupData& data)
	{
		if (!ImGui::BeginPopup("AddTrack"))
			return;
		UI::TextField("ClipTimeline.AddTrack.Name", "Name", m_NewTrackName, "A name unique in the clip", ImGui::GetFontSize() * 14.0f);
		struct Choice
		{
			const char* Id;
			const char* Label;
			AnimationEventType Type;
			AnimationEventTrackKind Kind;
		};
		static constexpr Choice c_Choices[] = {
			{ "ClipTimeline.AddTrack.IDEvents", "ID Events (moments)", AnimationEventType::ID, AnimationEventTrackKind::Immediate },
			{ "ClipTimeline.AddTrack.IDSpans", "ID Spans", AnimationEventType::ID, AnimationEventTrackKind::Duration },
			{ "ClipTimeline.AddTrack.Foot", "Foot Phases", AnimationEventType::Foot, AnimationEventTrackKind::Duration },
			{ "ClipTimeline.AddTrack.Transition", "Transition Windows", AnimationEventType::Transition, AnimationEventTrackKind::Duration },
		};
		for (const Choice& choice : c_Choices)
		{
			const bool clicked = ImGui::MenuItem(choice.Label);
			UI::ItemProbe::Record(choice.Id);
			if (!clicked)
				continue;
			std::vector<AnimationEventTrack> tracks = data.Tracks;
			AnimationEventTrack& track = tracks.emplace_back();
			track.Name = m_NewTrackName;
			track.Type = choice.Type;
			track.Kind = choice.Kind;
			SetTracks(panelContext, tracks);
			m_Timeline.SelectTrack(static_cast<uint32_t>(tracks.size() - 1));
		}
		ImGui::EndPopup();
	}

	void ClipTimelinePanel::DrawContextMenu(EditorPanelContext& panelContext, const AnimationClipSetupData& data, float length)
	{
		// A menu item, recorded as "ClipTimeline.Menu.<probe>".
		const auto item = [](const char* probe, const char* icon, std::string_view label)
		{
			const bool clicked = ImGui::MenuItem(fmt::format("{}  {}", icon, label).c_str());
			UI::ItemProbe::Record(fmt::format("ClipTimeline.Menu.{}", probe));
			return clicked;
		};
		const std::optional<UI::TimelineContextMenu> menu = m_Timeline.BeginContextMenu();
		if (!menu)
			return;
		if (menu->Track < data.Tracks.size())
		{
			const AnimationEventTrack& track = data.Tracks[menu->Track];
			const bool spans = track.Kind == AnimationEventTrackKind::Duration;
			if (menu->Item.IsValid() && IsValidEvent(data, menu->Item))
			{
				const AnimationClipEvent& event = track.Events[menu->Item.Item];
				if (item("DeleteEvent", Icons::Trash2, "Delete Event"))
					RemoveEvent(panelContext, data, menu->Item);
				// Esoterica's GrowItemToFillGap: to the next event's start, the last to the clip's end.
				if (spans && item("Expand", Icons::ArrowLeftRight, "Expand to Fill the Gap"))
				{
					const float end = menu->Item.Item + 1 < track.Events.size() ? track.Events[menu->Item.Item + 1].StartTime : length;
					if (end - event.StartTime >= m_Timeline.GetFrameLength())
					{
						SelectAnswered(data, RunCommand(panelContext, "clip.moveEvent", { { "track", track.Name }, { "event", menu->Item.Item },
							{ "duration", end - event.StartTime } }));
					}
				}
			}
			else
			{
				if (item("AddEvent", Icons::Plus, "Add Event Here"))
					AddEvent(panelContext, data, menu->Track, menu->Time, length);
				if (item("Sync", Icons::RefreshCw, track.IsSyncTrack ? "Clear the Sync Track" : "Use as the Sync Track"))
					SetSyncTrack(panelContext, track.IsSyncTrack ? nullptr : &track, false);
				// Esoterica's FillGapsForDurationItems, as foot phases tile a walk.
				if (spans && !track.Events.empty() && item("FillGaps", Icons::ArrowLeftRight, "Fill the Gaps and Use as the Sync Track"))
					SetSyncTrack(panelContext, &track, true);
				if (item("DeleteTrack", Icons::Trash2, "Delete Track"))
				{
					std::vector<AnimationEventTrack> tracks = data.Tracks;
					tracks.erase(tracks.begin() + menu->Track);
					SetTracks(panelContext, tracks);
					m_Timeline.ClearSelection();
				}
			}
		}
		m_Timeline.EndContextMenu();
	}

	void ClipTimelinePanel::DrawDetails(EditorPanelContext& panelContext, const AnimationClipSetupData& data, float length)
	{
		const UI::TimelineItemRef selected = m_Timeline.GetSelectedItem();
		if (selected.IsValid() && IsValidEvent(data, selected))
		{
			DrawEventDetails(panelContext, data, selected, length);
			return;
		}
		const uint32_t track = m_Timeline.GetSelectedTrack();
		if (track < data.Tracks.size())
		{
			DrawTrackDetails(panelContext, data, track);
			return;
		}
		ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
		ImGui::TextWrapped("Select an event or a track to change it. Double-click a track to add an event there, drag events to move them and the "
			"ends of spans to resize them; right-click for more. The ruler moves the playhead, which poses the selected animator.");
		ImGui::PopStyleColor();
	}

	void ClipTimelinePanel::DrawEventDetails(EditorPanelContext& panelContext, const AnimationClipSetupData& data, UI::TimelineItemRef selected, float length)
	{
		EditorContext& context = panelContext.Context;
		// The property widgets take a scene (for entity and asset fields, none here); there is one while a project is open.
		const Ref<Scene>& activeScene = context.GetActiveScene();
		if (!activeScene)
			return;
		Scene& scene = *activeScene;
		const AnimationEventTrack& track = data.Tracks[selected.Track];
		const AnimationClipEvent& event = track.Events[selected.Item];
		const bool spans = track.Kind == AnimationEventTrackKind::Duration;
		static const PropertyInfo c_Start = MakeSecondsProperty("Start", "Seconds from the clip's start");
		static const PropertyInfo c_Duration = MakeSecondsProperty("Duration", "Seconds the span lasts");
		static const PropertyInfo c_ID = MakeProperty("ID", PropertyType::String, "The event's id: animation graphs playing the setup sample it, "
			"and listeners and scripts receive it (OnAnimationEvent)");
		static const PropertyInfo c_Marker = MakeProperty("Marker", PropertyType::String, "An optional id that transitions can ask for");

		UI::Heading("Event", UI::TextSize::Body);
		if (!UI::BeginPropertyTable("ClipTimeline.Event"))
			return;
		UI::PropertyLabel("Track", "The track the event is on");
		ImGui::TextUnformatted(track.Name.c_str());

		UI::PropertyLabel(c_Start.DisplayName, c_Start.Tooltip);
		PropertyWidgetOptions options;
		options.ProbeKey = "ClipTimeline.Details.Start";
		PropertyValue start = event.StartTime;
		const PropertyEditResult startResult = DrawPropertyWidget(c_Start, start, scene, options);
		if (startResult.Changed || startResult.Finished)
		{
			const float seconds = std::clamp(std::get<float>(start), 0.0f, std::max(length - event.Duration, 0.0f));
			PreviewEventTimes(context, data, selected, seconds, event.Duration);
			if (startResult.Finished)
				CommitPending(panelContext);
		}
		if (spans)
		{
			UI::PropertyLabel(c_Duration.DisplayName, c_Duration.Tooltip);
			options.ProbeKey = "ClipTimeline.Details.Duration";
			PropertyValue duration = event.Duration;
			const PropertyEditResult durationResult = DrawPropertyWidget(c_Duration, duration, scene, options);
			if (durationResult.Changed || durationResult.Finished)
			{
				const float seconds = std::clamp(std::get<float>(duration), std::min(m_Timeline.GetFrameLength(), length),
					std::max(length - event.StartTime, m_Timeline.GetFrameLength()));
				PreviewEventTimes(context, data, selected, event.StartTime, seconds);
				if (durationResult.Finished)
					CommitPending(panelContext);
			}
		}

		// The other fields replace the tracks (clip.setEvents): one step each.
		std::vector<AnimationEventTrack> edited;
		if (track.Type != AnimationEventType::Foot)
		{
			const PropertyInfo& property = track.Type == AnimationEventType::ID ? c_ID : c_Marker;
			UI::PropertyLabel(property.DisplayName, property.Tooltip);
			options.ProbeKey = "ClipTimeline.Details.ID";
			PropertyValue id = event.ID;
			if (DrawPropertyWidget(property, id, scene, options).Finished && std::get<std::string>(id) != event.ID)
			{
				edited = data.Tracks;
				edited[selected.Track].Events[selected.Item].ID = std::get<std::string>(id);
			}
		}
		if (track.Type == AnimationEventType::Foot)
		{
			const PropertyInfo& property = GetFootProperty();
			UI::PropertyLabel(property.DisplayName, property.Tooltip);
			options.ProbeKey = "ClipTimeline.Details.Foot";
			PropertyValue foot = static_cast<int32_t>(event.Foot);
			if (DrawPropertyWidget(property, foot, scene, options).Finished && std::get<int32_t>(foot) != static_cast<int32_t>(event.Foot))
			{
				edited = data.Tracks;
				edited[selected.Track].Events[selected.Item].Foot = static_cast<FootPhase>(std::get<int32_t>(foot));
			}
		}
		if (track.Type == AnimationEventType::Transition)
		{
			const PropertyInfo& property = GetRuleProperty();
			UI::PropertyLabel(property.DisplayName, property.Tooltip);
			options.ProbeKey = "ClipTimeline.Details.Rule";
			PropertyValue rule = static_cast<int32_t>(event.Rule);
			if (DrawPropertyWidget(property, rule, scene, options).Finished && std::get<int32_t>(rule) != static_cast<int32_t>(event.Rule))
			{
				edited = data.Tracks;
				edited[selected.Track].Events[selected.Item].Rule = static_cast<TransitionRule>(std::get<int32_t>(rule));
			}
		}
		UI::EndPropertyTable();
		if (!edited.empty())
			SetTracks(panelContext, edited);

		ImGui::Spacing();
		if (UI::ActionButton("ClipTimeline.Details.Delete", Icons::Trash2, "Delete Event", "Remove the event (Delete; clip.removeEvent)"))
			RemoveEvent(panelContext, data, selected);
	}

	void ClipTimelinePanel::DrawTrackDetails(EditorPanelContext& panelContext, const AnimationClipSetupData& data, uint32_t trackIndex)
	{
		EditorContext& context = panelContext.Context;
		// The property widgets take a scene (for entity and asset fields, none here); there is one while a project is open.
		const Ref<Scene>& activeScene = context.GetActiveScene();
		if (!activeScene)
			return;
		Scene& scene = *activeScene;
		const AnimationEventTrack& track = data.Tracks[trackIndex];
		static const PropertyInfo c_Name = MakeProperty("Name", PropertyType::String, "Unique in the clip: commands name the track by it");
		static const PropertyInfo c_Sync = MakeProperty("Sync Track", PropertyType::Bool, "Its events make the clip's sync track, which keeps clips "
			"blended with this one in phase (at most one track)");

		UI::Heading("Track", UI::TextSize::Body);
		if (!UI::BeginPropertyTable("ClipTimeline.Track"))
			return;
		PropertyWidgetOptions options;
		UI::PropertyLabel(c_Name.DisplayName, c_Name.Tooltip);
		options.ProbeKey = "ClipTimeline.Details.Name";
		PropertyValue name = track.Name;
		const bool renamed = DrawPropertyWidget(c_Name, name, scene, options).Finished && std::get<std::string>(name) != track.Name;
		UI::PropertyLabel("Type", DescribeTrack(track));
		ImGui::Text("%s %s", AnimationEventTypeToString(track.Type), track.Kind == AnimationEventTrackKind::Immediate ? "moments" : "spans");
		UI::PropertyLabel(c_Sync.DisplayName, c_Sync.Tooltip);
		options.ProbeKey = "ClipTimeline.Details.Sync";
		PropertyValue sync = track.IsSyncTrack;
		const bool syncChanged = DrawPropertyWidget(c_Sync, sync, scene, options).Finished && std::get<bool>(sync) != track.IsSyncTrack;
		UI::PropertyLabel("Events", "How many events the track holds");
		ImGui::Text("%zu", track.Events.size());
		if (track.Measured)
		{
			UI::PropertyLabel("Measured", "What the clip's feet do. When the clip is exported again the track follows it, as long as the clip carries its steps: clips "
				"from Blender, and a model's own with Clip Steps in its import settings");
			ImGui::TextWrapped("Follows the clip until you change an event");
			UI::ItemProbe::Record("ClipTimeline.Details.Measured");
		}
		UI::EndPropertyTable();

		if (renamed)
		{
			std::vector<AnimationEventTrack> tracks = data.Tracks;
			tracks[trackIndex].Name = std::get<std::string>(name);
			SetTracks(panelContext, tracks);
		}
		if (syncChanged)
			SetSyncTrack(panelContext, std::get<bool>(sync) ? &track : nullptr, false);
		ImGui::Spacing();
		if (UI::ActionButton("ClipTimeline.Details.DeleteTrack", Icons::Trash2, "Delete Track", "Remove the track and its events (clip.setEvents)"))
		{
			std::vector<AnimationEventTrack> tracks = data.Tracks;
			tracks.erase(tracks.begin() + trackIndex);
			SetTracks(panelContext, tracks);
			m_Timeline.ClearSelection();
		}
	}

	void ClipTimelinePanel::HandleActions(EditorPanelContext& panelContext, const UI::TimelineActions& actions, const AnimationClipSetupData& data, float length)
	{
		EditorContext& context = panelContext.Context;
		if (actions.Drag)
		{
			const UI::TimelineItemDrag& drag = *actions.Drag;
			if (drag.Cancelled)
			{
				CancelPending(context);
			}
			else
			{
				PreviewEventTimes(context, data, drag.Item, drag.Start, drag.Duration);
				if (drag.Finished)
					CommitPending(panelContext);
			}
		}
		if (actions.Add)
			AddEvent(panelContext, data, actions.Add->Track, actions.Add->Time, length);
		if (actions.Delete && IsValidEvent(data, *actions.Delete))
			RemoveEvent(panelContext, data, *actions.Delete);
		if (actions.ToggleFlag && *actions.ToggleFlag < data.Tracks.size())
		{
			const AnimationEventTrack& track = data.Tracks[*actions.ToggleFlag];
			SetSyncTrack(panelContext, track.IsSyncTrack ? nullptr : &track, false);
		}
	}

	void ClipTimelinePanel::PreviewEventTimes(EditorContext& context, const AnimationClipSetupData& data, UI::TimelineItemRef event, float start, float duration)
	{
		if (!IsValidEvent(data, event))
			return;
		if (!m_Pending || m_Pending->Setup != m_Setup || m_Pending->Track != event.Track || m_Pending->Event != event.Item)
		{
			// Another event's drag that never ended starts from what was saved, as this one does.
			AnimationClipSetupData original = m_Pending && m_Pending->Setup == m_Setup ? m_Pending->Original : data;
			CancelPending(context);
			auto edited = std::make_shared<AnimationClipSetupData>(original);
			m_Pending = PendingEdit { m_Setup, std::move(original), std::move(edited), event.Track, event.Item,
				AssetManager::GetAsset<AnimationClipSetup>(m_Setup) };
			m_PendingVersion++;
		}
		AnimationClipEvent& edited = m_Pending->Edited->Tracks[event.Track].Events[event.Item];
		if (edited.StartTime == start && edited.Duration == duration)
			return;
		edited.StartTime = start;
		edited.Duration = duration;
		m_Pending->Edited->Tracks[event.Track].Measured = false; // It shows the drag, not what the clip has
		m_PendingVersion++;
		// The loaded setup follows the drag (previews, graphs), sorted as a saved one would be; nothing is written.
		std::string error;
		if (ClipSetupEdit::PreviewData(context, m_Setup, *m_Pending->Edited, &error))
		{
			m_PendingProblem.clear();
			m_Pending->Published = AssetManager::GetAsset<AnimationClipSetup>(m_Setup);
		}
		else
		{
			m_PendingProblem = error;
		}
	}

	void ClipTimelinePanel::CommitPending(EditorPanelContext& panelContext)
	{
		if (!m_Pending)
			return;
		const PendingEdit pending = std::move(*m_Pending);
		m_Pending.reset();
		m_PendingVersion++;
		m_PendingProblem.clear();
		// The setup as the drag found it, so that the command finds the event at its index and records one step from the saved
		// document to the moved event.
		std::string error;
		if (!ClipSetupEdit::PreviewData(panelContext.Context, pending.Setup, pending.Original, &error))
			ST_WARN("Restoring the clip setup before the move: {}", error);
		const AnimationEventTrack& track = pending.Original.Tracks[pending.Track];
		const AnimationClipEvent& before = track.Events[pending.Event];
		const AnimationClipEvent& after = pending.Edited->Tracks[pending.Track].Events[pending.Event];
		if (before.StartTime == after.StartTime && before.Duration == after.Duration)
			return;
		nlohmann::json parameters = { { "track", track.Name }, { "event", pending.Event }, { "start", after.StartTime } };
		if (track.Kind == AnimationEventTrackKind::Duration)
			parameters["duration"] = after.Duration;
		SelectAnswered(pending.Original, RunCommand(panelContext, "clip.moveEvent", std::move(parameters)));
	}

	void ClipTimelinePanel::CancelPending(EditorContext& context)
	{
		if (!m_Pending)
			return;
		const PendingEdit pending = std::move(*m_Pending);
		m_Pending.reset();
		m_PendingVersion++;
		m_PendingProblem.clear();
		// The setup as saved, unless it went away (the project closed).
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(pending.Setup) : std::nullopt;
		std::string error;
		if (metadata && metadata->Type == AssetType::AnimationClipSetup && !ClipSetupEdit::PreviewData(context, pending.Setup, pending.Original, &error))
			ST_WARN("Restoring the clip setup after a cancelled drag: {}", error);
	}

	void ClipTimelinePanel::AbandonPending()
	{
		if (!m_Pending)
			return;
		m_Pending.reset();
		m_PendingVersion++;
		m_PendingProblem.clear();
		m_Timeline.CancelEdit();
	}

	nlohmann::json ClipTimelinePanel::RunCommand(EditorPanelContext& panelContext, const char* name, nlohmann::json parameters)
	{
		parameters["clip"] = UUIDToJson(m_Setup);
		return RunEditorCommand(panelContext.Context, panelContext.Commands, name, parameters);
	}

	void ClipTimelinePanel::AddEvent(EditorPanelContext& panelContext, const AnimationClipSetupData& data, uint32_t trackIndex, float time, float length)
	{
		if (trackIndex >= data.Tracks.size() || length <= 0.0f)
			return;
		const AnimationEventTrack& track = data.Tracks[trackIndex];
		float start = std::clamp(time, 0.0f, length);
		nlohmann::json parameters = { { "track", track.Name } };
		if (track.Kind == AnimationEventTrackKind::Duration)
		{
			// A span of c_DefaultSpan, moved back where the clip's end leaves it less than a frame.
			const float span = std::min(c_DefaultSpan, length);
			if (length - start < m_Timeline.GetFrameLength())
				start = length - span;
			parameters["duration"] = std::min(span, length - start);
		}
		parameters["start"] = start;
		// The event before the new one decides what it is: the same id, the next foot phase.
		const AnimationClipEvent* previous = nullptr;
		for (const AnimationClipEvent& event : track.Events)
		{
			if (event.StartTime <= start)
				previous = &event;
		}
		if (track.Type == AnimationEventType::ID)
			parameters["id"] = previous && !previous->ID.empty() ? previous->ID : (track.Events.empty() || track.Events.front().ID.empty() ? track.Name : track.Events.front().ID);
		if (track.Type == AnimationEventType::Foot)
		{
			FootPhase phase = c_FootCycle[0];
			if (previous)
			{
				for (size_t index = 0; index < std::size(c_FootCycle); index++)
				{
					if (c_FootCycle[index] == previous->Foot)
						phase = c_FootCycle[(index + 1) % std::size(c_FootCycle)];
				}
			}
			parameters["foot"] = FootPhaseToString(phase);
		}
		SelectAnswered(data, RunCommand(panelContext, "clip.addEvent", std::move(parameters)));
	}

	void ClipTimelinePanel::RemoveEvent(EditorPanelContext& panelContext, const AnimationClipSetupData& data, UI::TimelineItemRef event)
	{
		if (!IsValidEvent(data, event))
			return;
		if (!RunCommand(panelContext, "clip.removeEvent", { { "track", data.Tracks[event.Track].Name }, { "event", event.Item } }).is_null())
			m_Timeline.SelectTrack(event.Track);
	}

	void ClipTimelinePanel::SetTracks(EditorPanelContext& panelContext, const std::vector<AnimationEventTrack>& tracks)
	{
		nlohmann::json documents = nlohmann::json::array();
		for (const AnimationEventTrack& track : tracks)
			documents.push_back(AnimationClipSetup::TrackToJson(track));
		RunCommand(panelContext, "clip.setEvents", { { "tracks", std::move(documents) } });
	}

	void ClipTimelinePanel::SetSyncTrack(EditorPanelContext& panelContext, const AnimationEventTrack* track, bool fillGaps)
	{
		nlohmann::json parameters = { { "track", track ? nlohmann::json(track->Name) : nlohmann::json() } };
		if (fillGaps)
			parameters["fillGaps"] = true;
		RunCommand(panelContext, "clip.setSyncTrack", std::move(parameters));
	}

	void ClipTimelinePanel::SelectAnswered(const AnimationClipSetupData& data, const nlohmann::json& answer)
	{
		if (!answer.is_object() || !answer.contains("track") || !answer.contains("event") || !answer["track"].is_string() || !answer["event"].is_number_unsigned())
			return;
		// Tracks keep their order through the clip.* commands (addEvent appends a new one).
		const std::string name = answer["track"].get<std::string>();
		uint32_t index = static_cast<uint32_t>(data.Tracks.size());
		for (size_t trackIndex = 0; trackIndex < data.Tracks.size(); trackIndex++)
		{
			if (data.Tracks[trackIndex].Name == name)
				index = static_cast<uint32_t>(trackIndex);
		}
		m_Timeline.SelectItem(UI::TimelineItemRef { index, answer["event"].get<uint32_t>() });
	}

	void ClipTimelinePanel::UpdatePreview(EditorContext& context, AssetHandle clipHandle, const Ref<AnimationClip>& clip)
	{
		m_PreviewNote.clear();
		if (!m_PreviewEnabled)
		{
			StopPreview(context);
			return;
		}
		AnimationPreview* preview = context.FindAnimationPreview();
		if (!preview || context.IsPlaying())
		{
			StopPreview(context);
			m_PreviewNote = "No preview while the game plays";
			return;
		}
		const Entity target = context.GetPrimarySelection();
		if (!target || !target.HasComponent<AnimatorComponent>())
		{
			StopPreview(context);
			m_PreviewNote = "No preview: select an entity with an Animator to pose it with this clip";
			return;
		}
		// An animator whose skeleton has none of the clip's joints would only show its rest pose: say so instead.
		const AssetHandle skeletonHandle = target.GetComponent<AnimatorComponent>().Skeleton;
		const Ref<Skeleton> skeleton = AssetManager::GetAssetType(skeletonHandle) == AssetType::Skeleton ? AssetManager::GetAsset<Skeleton>(skeletonHandle) : nullptr;
		if (skeleton && (m_BindSkeleton.lock() != skeleton || m_BindClip.lock() != clip))
		{
			m_BindSkeleton = skeleton;
			m_BindClip = clip;
			m_ClipBinds = clip->Bind(*skeleton).BoundChannels > 0;
		}
		if (skeleton && !m_ClipBinds)
		{
			StopPreview(context);
			m_PreviewNote = fmt::format("No preview: the skeleton of {} has none of the joints this clip moves", target.GetName());
			return;
		}

		if (m_Previewed && (m_Previewed->EntityId != target.GetUUID() || m_Previewed->EditScene.lock() != context.GetEditScene()))
			StopPreview(context);
		const float time = m_Timeline.GetPlayhead();
		if (!m_Previewed || m_Previewed->Clip != clipHandle || m_Previewed->Time != time)
		{
			AnimationPreview::Request request;
			request.Clip = clipHandle;
			request.Time = time;
			std::string error;
			if (!preview->Set(target, request, &error))
			{
				m_PreviewNote = fmt::format("No preview: {}", error);
				return;
			}
			m_Previewed = PreviewRequest { target.GetUUID(), clipHandle, time, context.GetEditScene() };
		}
		std::string error;
		if (preview->GetStatus(target, &error) == AnimationPreview::Status::Failed)
			m_PreviewNote = fmt::format("The preview failed: {}", error);
	}

	void ClipTimelinePanel::StopPreview(EditorContext& context)
	{
		if (!m_Previewed)
			return;
		const PreviewRequest previewed = *m_Previewed;
		m_Previewed.reset();
		// Only this panel's own request ends: one an agent made since (animation.preview) stays.
		const Ref<Scene> scene = previewed.EditScene.lock();
		AnimationPreview* preview = context.FindAnimationPreview();
		if (!scene || scene != context.GetEditScene() || !preview)
			return;
		const Entity entity = scene->GetEntityByUUID(previewed.EntityId);
		if (!entity)
			return;
		for (const auto& [handle, request] : preview->GetRequests())
		{
			if (handle == entity.GetHandle() && request.State.empty() && request.Clip == previewed.Clip && request.Time == previewed.Time)
				preview->Clear(entity);
		}
	}

}
