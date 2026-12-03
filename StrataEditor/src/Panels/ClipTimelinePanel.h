// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationClip.h,
// Code/EngineTools/Animation/Events/AnimationEventTimeline.h
#pragma once

#include "UI/EditorPanelRegistry.h"
#include "UI/Timeline.h"

#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>

#include <nlohmann/json_fwd.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class AnimationClip;
	class EditorContext;
	class Scene;
	class Skeleton;

	// The Clip Timeline: Esoterica's clip editor for an animation clip setup (".stclip"), the clip setup the Asset tab
	// inspected last (a double click in the Content Browser, the Asset tab's Edit Events, a clip's Set Up Events). Above
	// the timeline: the setup's options (loop, root motion), Add Track and the preview chip; the timeline (UI::Timeline)
	// shows its tracks and events; beside it the selected event's or track's fields. Every edit runs a clip.* command
	// (CommandSource::UI), one undo step each: a drag previews the setup as it goes (ClipSetupEdit::PreviewData, nothing
	// written) and commits one clip.moveEvent when released (Escape restores the setup). The playhead poses the selected
	// animator with the setup's clip (AnimationPreview) while the scene is edited, so events are placed on what the person
	// sees. Main thread only.
	class ClipTimelinePanel : public EditorPanel
	{
	public:
		// Its id in the panel registry (EditorPanels::c_ClipTimeline), for panels that open it through EditorShell::ShowPanel.
		static constexpr const char* c_PanelId = "ClipTimeline";

		ClipTimelinePanel();

		void OnUpdate(EditorPanelContext& context) override;
		void OnImGuiRender(EditorPanelContext& context) override;
		void OnHidden(EditorPanelContext& context) override;
		bool IsAnimating() const override { return m_Timeline.IsAnimating(); }

		// Shows a clip setup (the panel also follows the Asset tab to the clip setup inspected last).
		void ShowSetup(AssetHandle setup);
		AssetHandle GetSetup() const { return m_Setup; }
		const UI::Timeline& GetTimeline() const { return m_Timeline; }
		// Why the playhead poses no animator ("" while it does, or while the preview is turned off): shown in the toolbar.
		const std::string& GetPreviewNote() const { return m_PreviewNote; }
	private:
		// An event being dragged (on the timeline or in a field) and previewed, not written yet.
		struct PendingEdit
		{
			AssetHandle Setup = UUID::Null();
			AnimationClipSetupData Original; // As saved when the drag started: restored before the command commits
			// As shown: the event changed in place (not sorted again, so indices hold). Shared, so that the frame drawing it keeps
			// it while an edit ends the drag.
			std::shared_ptr<AnimationClipSetupData> Edited;
			uint32_t Track = 0;
			uint32_t Event = 0;
			// The loaded setup the drag published last: when another is loaded (a command, an undo or a reload replaced it)
			// the drag ends without writing or restoring anything, since its Original is no longer what is saved.
			std::weak_ptr<const AnimationClipSetup> Published;
		};

		// The pose this panel asked of an animator (AnimationPreview), to change and end only its own request.
		struct PreviewRequest
		{
			UUID EntityId = UUID::Null();
			AssetHandle Clip = UUID::Null();
			float Time = 0.0f;
			std::weak_ptr<Scene> EditScene;
		};

		void DrawToolbar(EditorPanelContext& panelContext, const std::string& setupName, const AnimationClipSetupData& data, const AnimationClip& clip);
		void DrawAddTrackPopup(EditorPanelContext& panelContext, const AnimationClipSetupData& data);
		void DrawContextMenu(EditorPanelContext& panelContext, const AnimationClipSetupData& data, float length);
		void DrawDetails(EditorPanelContext& panelContext, const AnimationClipSetupData& data, float length);
		void DrawEventDetails(EditorPanelContext& panelContext, const AnimationClipSetupData& data, UI::TimelineItemRef selected, float length);
		void DrawTrackDetails(EditorPanelContext& panelContext, const AnimationClipSetupData& data, uint32_t track);
		void HandleActions(EditorPanelContext& panelContext, const UI::TimelineActions& actions, const AnimationClipSetupData& data, float length);

		// The timeline's tracks for the data shown, made again only when it changes (another loaded setup, a drag's step).
		void UpdateView(const Ref<const AnimationClipSetup>& loaded, const AnimationClipSetupData& shown);

		// Drags: the first step keeps the data, every step previews the setup with the event's new times, the last commits
		// them through clip.moveEvent (one undo step) or restores the setup.
		void PreviewEventTimes(EditorContext& context, const AnimationClipSetupData& data, UI::TimelineItemRef event, float start, float duration);
		void CommitPending(EditorPanelContext& panelContext);
		void CancelPending(EditorContext& context);
		// Ends the drag leaving the loaded setup as it is (what replaced the drag's preview).
		void AbandonPending();

		// The clip.* commands the panel runs, as the person's (CommandSource::UI); the answer, or null when they failed.
		nlohmann::json RunCommand(EditorPanelContext& panelContext, const char* name, nlohmann::json parameters);
		void AddEvent(EditorPanelContext& panelContext, const AnimationClipSetupData& data, uint32_t track, float time, float length);
		void RemoveEvent(EditorPanelContext& panelContext, const AnimationClipSetupData& data, UI::TimelineItemRef event);
		// Replaces the tracks (clip.setEvents): renames, event fields, added and deleted tracks.
		void SetTracks(EditorPanelContext& panelContext, const std::vector<AnimationEventTrack>& tracks);
		void SetSyncTrack(EditorPanelContext& panelContext, const AnimationEventTrack* track, bool fillGaps);
		// Selects the event a command answered with ({"track", "event"}).
		void SelectAnswered(const AnimationClipSetupData& data, const nlohmann::json& answer);

		// Poses the selected animator with the clip at the playhead, or says why it does not (GetPreviewNote).
		void UpdatePreview(EditorContext& context, AssetHandle clipHandle, const Ref<AnimationClip>& clip);
		void StopPreview(EditorContext& context);
	private:
		UI::Timeline m_Timeline;
		AssetHandle m_Setup = UUID::Null();
		uint64_t m_InspectionVersion = 0;
		std::optional<PendingEdit> m_Pending;
		uint64_t m_PendingVersion = 0;
		std::string m_PendingProblem; // Why the drag's data would be refused (shown while it lasts)

		// The view of the data shown.
		std::shared_ptr<const AnimationClipSetup> m_ViewSource;
		uint64_t m_ViewPendingVersion = ~0ull;
		AssetHandle m_ViewSetup = UUID::Null();
		std::vector<std::vector<UI::TimelineItem>> m_ViewItems;
		std::vector<std::vector<std::string>> m_ViewLabels;
		std::vector<std::string> m_ViewDescriptions;
		std::vector<UI::TimelineTrack> m_ViewTracks;

		bool m_PreviewEnabled = true;
		std::optional<PreviewRequest> m_Previewed;
		std::string m_PreviewNote;
		// Whether the selected animator's skeleton has joints the clip moves, for the objects last checked.
		std::weak_ptr<const Skeleton> m_BindSkeleton;
		std::weak_ptr<const AnimationClip> m_BindClip;
		bool m_ClipBinds = true;
		// The clip whose frame rate the timeline counts in.
		std::weak_ptr<const AnimationClip> m_FrameRateClip;
		std::string m_NewTrackName;
	};

}
