// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Timeline/TimelineEditor.h
#pragma once

#include <imgui.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata::UI
{

	// An item of a timeline track, in seconds: a moment (Duration 0, drawn as a diamond) or a span (drawn as a bar).
	struct TimelineItem
	{
		float Start = 0.0f;
		float Duration = 0.0f;
		std::string_view Label; // Drawn in spans and shown as the tooltip
		ImVec4 Color;           // A theme token: what the item means (a foot phase, a transition rule)
		float Before = 0.0f;    // A span that began before the beginning, as the end of what repeats: how far it reaches, drawn faintly
	};

	// A track as the timeline draws it: a header (icon, name, the flag button) and a lane with its items.
	struct TimelineTrack
	{
		std::string_view Name;
		std::string_view Description; // The header's tooltip
		const char* Icon = nullptr;
		bool Immediate = true;             // Its items are moments: they move but have no ends to drag
		const char* FlagIcon = nullptr;    // The header's flag button (none when null), e.g. a clip's sync track
		const char* FlagTooltip = nullptr;
		bool Flagged = false;              // The flag button shows set
		std::span<const TimelineItem> Items; // By start time
	};

	struct TimelineItemRef
	{
		static constexpr uint32_t c_None = ~0u;
		uint32_t Track = c_None;
		uint32_t Item = c_None;

		bool IsValid() const { return Track != c_None && Item != c_None; }
		bool operator==(const TimelineItemRef&) const = default;
	};

	// What a drag of an item changes (Esoterica's ItemEditMode).
	enum class TimelineEditMode : uint8_t
	{
		None = 0,
		Move,        // The whole item: its start
		ResizeStart, // A span's start, its end staying
		ResizeEnd    // A span's end
	};

	// An item dragged: its start and duration where the drag leaves it, reported every frame the drag changes them (Finished
	// and Cancelled false: show it, write nothing), then once in the frame it ends: Finished when the button is released
	// (commit it), Cancelled when Escape ends it (restore what was there).
	struct TimelineItemDrag
	{
		TimelineItemRef Item;
		TimelineEditMode Mode = TimelineEditMode::None;
		float Start = 0.0f;
		float Duration = 0.0f;
		bool Finished = false;
		bool Cancelled = false;
	};

	struct TimelineAddRequest
	{
		uint32_t Track = TimelineItemRef::c_None;
		float Time = 0.0f;
	};

	// What the person asked of the timeline in a frame. The timeline changes no data: its owner makes the edits (through
	// commands) and draws the result in a later frame.
	struct TimelineActions
	{
		std::optional<TimelineItemDrag> Drag;
		std::optional<TimelineAddRequest> Add;    // A double click on a track's empty space, at that time
		std::optional<TimelineItemRef> Delete;    // Delete pressed with an item selected
		std::optional<uint32_t> ToggleFlag;       // A track's flag button clicked
	};

	// Where a context menu was opened: on an item (Item valid) or a track's empty space, at a time.
	struct TimelineContextMenu
	{
		uint32_t Track = TimelineItemRef::c_None;
		TimelineItemRef Item;
		float Time = 0.0f;
	};

	// Strata's timeline widget, a port of Esoterica's TimelineEditor: a row of playback controls (start, play or pause, end,
	// looping, snapping to frames, fit), a ruler in seconds with the playhead, and a lane per track whose items are selected,
	// moved and resized with the mouse. The ruler scrubs the playhead (a right click on a lane puts it there too); Ctrl and
	// the mouse wheel zoom around the mouse, Shift and the wheel (or a horizontal wheel) pan, the wheel scrolls the tracks; a
	// double click on a lane's empty space asks for an item there; Space plays or pauses, the arrows step a frame and Delete
	// asks to delete the selected item while the timeline's window has the keyboard focus. Times snap to frames of
	// the frame rate (SetFrameRate: the clip's own) while snapping is on. Sizes follow the font; every lane, item, header and control records its
	// rectangle in UI::ItemProbe under "<id>.Lane.<track>", "<id>.Item.<track>.<item>", "<id>.Header.<track>",
	// "<id>.Flag.<track>", "<id>.Ruler" and "<id>.<control>" (Start, Play, End, Loop, Snap, Fit). Main thread only.
	class Timeline
	{
	public:
		// Frames per second when nothing else is known.
		static constexpr float c_DefaultFrameRate = 30.0f;

		explicit Timeline(std::string id);

		// Draws the timeline in the rest of the current window for tracks of a length in seconds, advancing the playhead by
		// `deltaTime` while it plays. Returns what the person asked for this frame.
		TimelineActions Draw(std::span<const TimelineTrack> tracks, float length, float deltaTime);
		// After Draw: while the context menu the person opened (a right click on a lane) shows, where it was opened; the
		// caller draws its entries and calls EndContextMenu.
		std::optional<TimelineContextMenu> BeginContextMenu();
		void EndContextMenu();

		float GetPlayhead() const { return m_Playhead; }
		// Within the length of the last Draw.
		void SetPlayhead(float seconds);
		bool IsPlaying() const { return m_Playing; }
		void SetPlaying(bool playing) { m_Playing = playing; }
		// The toolbar's toggles (both on to begin with): playing loops at the end, and times snap to frames.
		bool IsLooping() const { return m_Looping; }
		bool IsSnapping() const { return m_Snapping; }
		// The frames times snap to, the arrows step by and the readout counts (frames per second; a value that is not
		// positive and finite restores c_DefaultFrameRate). Spans are at least a frame long.
		float GetFrameRate() const { return m_FrameRate; }
		void SetFrameRate(float framesPerSecond);
		float GetFrameLength() const { return 1.0f / m_FrameRate; }

		TimelineItemRef GetSelectedItem() const { return m_SelectedItem; }
		// The selected track: the selected item's, or a track whose header or empty space was clicked.
		uint32_t GetSelectedTrack() const { return m_SelectedTrack; }
		void SelectItem(TimelineItemRef item);
		void SelectTrack(uint32_t track);
		void ClearSelection();

		// A drag of an item is in progress.
		bool IsEditing() const { return m_Edit.Mode != TimelineEditMode::None; }
		// Ends a drag without reporting it (the data it edits went away).
		void CancelEdit() { m_Edit = {}; }
		// Shows the whole length at the next Draw.
		void FitView() { m_FitRequested = true; }
		float GetPixelsPerSecond() const { return m_PixelsPerSecond; }
		// The screen x of a time and back, as the last Draw laid the lanes out.
		float GetTimeX(float seconds) const;
		float GetTimeAt(float x) const;
		// Playing, dragging or scrubbing: frames are needed at the full rate.
		bool IsAnimating() const { return m_Playing || IsEditing() || m_Scrubbing; }
	private:
		struct EditState
		{
			TimelineEditMode Mode = TimelineEditMode::None;
			TimelineItemRef Item;
			float OriginalStart = 0.0f;
			float OriginalDuration = 0.0f;
			float GrabX = 0.0f;
			bool Moved = false; // Past the drag threshold: a drag, not a click
		};

		struct HoveredItem
		{
			TimelineItemRef Item;
			TimelineEditMode Mode = TimelineEditMode::None;
		};

		void DrawControls();
		void DrawRuler(const ImVec2& min, const ImVec2& max);
		void DrawTracks(std::span<const TimelineTrack> tracks, const ImVec2& size, TimelineActions& actions);
		void DrawLane(std::span<const TimelineTrack> tracks, uint32_t trackIndex, const ImVec2& min, const ImVec2& max, TimelineActions& actions);
		void DrawHeader(const TimelineTrack& track, uint32_t trackIndex, const ImVec2& min, const ImVec2& max, TimelineActions& actions);
		HoveredItem FindHoveredItem(const TimelineTrack& track, uint32_t trackIndex, const ImVec2& laneMin, const ImVec2& laneMax) const;
		void UpdateEdit(std::span<const TimelineTrack> tracks, TimelineActions& actions);
		void HandleKeyboard(TimelineActions& actions);
		// Zoom around the mouse (Ctrl and the wheel) and pan (Shift and the wheel, or a horizontal wheel) over the ruler or a
		// lane.
		void HandleWheel();
		void ClampView();
		// Fits the view when asked, or when it is fitted and the length or the room changed; keeps a playing playhead in view.
		void UpdateView();
		float GetFitPixelsPerSecond() const;
		void GetItemRect(bool immediate, const TimelineItem& item, const ImVec2& laneMin, const ImVec2& laneMax, ImVec2& outMin, ImVec2& outMax) const;
		float Snap(float seconds) const;
		// The probe key "<id>.<kind><track>", made once per track and kept (no allocation per frame).
		const std::string& GetTrackKey(std::vector<std::string>& keys, std::string_view kind, uint32_t track);
	private:
		std::string m_Id;
		std::string m_ControlIds[6]; // Start, Play, End, Loop, Snap, Fit
		std::string m_RulerId;
		std::vector<std::string> m_LaneKeys;
		std::vector<std::string> m_ItemKeyPrefixes;
		std::vector<std::string> m_HeaderKeys;
		std::vector<std::string> m_FlagKeys;
		ImGuiID m_MenuPopupId = 0;

		float m_Length = 0.0f;
		float m_Playhead = 0.0f;
		bool m_Playing = false;
		bool m_Looping = true;
		bool m_Snapping = true;
		float m_FrameRate = c_DefaultFrameRate;
		bool m_Scrubbing = false;
		bool m_WheelHovered = false; // The ruler or a lane was under the mouse this frame

		// The view: seconds at the lanes' left edge and pixels per second; refit when the length or the lanes' width changes
		// while the view is fitted.
		float m_ViewStart = 0.0f;
		float m_PixelsPerSecond = 0.0f;
		bool m_FitRequested = true;
		bool m_Fitted = false;
		float m_FittedWidth = 0.0f;
		float m_FittedLength = 0.0f;
		float m_LaneMinX = 0.0f;
		float m_LaneWidth = 0.0f;
		float m_Margin = 0.0f; // Pixels kept free before the start and after the end when fitted

		TimelineItemRef m_SelectedItem;
		uint32_t m_SelectedTrack = TimelineItemRef::c_None;
		EditState m_Edit;
		std::optional<TimelineContextMenu> m_Menu;
		bool m_OpenMenu = false;
	};

}
