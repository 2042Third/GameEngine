#pragma once

#include <Strata/Reflection/Property.h>

#include <imgui.h>

#include <optional>

namespace Strata::UI
{

	// The drag of a value field that is going on: which item holds the mouse and the value it started from, so that Undo,
	// Escape or a right click during a drag cancels it (EditorLayer) instead of undoing an earlier step under it. DrawPropertyWidget tracks its
	// fields; a field drawn with ImGui itself calls TrackLastItem after it. One drag runs at a time (there is one mouse). Main
	// thread only.
	class FieldDrag
	{
	public:
		// Once per frame before the shortcuts are read and the panels draw: forgets a drag that ended, and a cancel whose field
		// is gone.
		static void BeginFrame();
		// Whether a field's value is being dragged now: text selected with the mouse in a field is no drag of its value.
		static bool IsActive();
		// Whether Escape was pressed this frame during the drag (which BeginFrame claims it for: ImGui itself would end the drag
		// as an ordinary edit).
		static bool IsEscapePressed();
		// Whether the right button was pressed this frame during the drag, as Blender cancels one. The press is taken: no widget or
		// window hears of it or of its release (no menu opens, no popup closes, no camera flies).
		static bool TakeRightClick();
		// Ends the drag, before the panels draw: its field lets go of the mouse and gives its starting value back when it is
		// drawn this frame (Track). An undo step the drag recorded is the caller's to drop first.
		static void Cancel();

		// The active item if it was drawn already this frame, else 0: what a widget passes to Track, asked before it draws.
		static ImGuiID GetDrawnActiveItem();
		// After a widget was drawn: `owner` identifies it, `before` is the value it was given this frame and `activeBefore`
		// GetDrawnActiveItem before it was drawn. Remembers a drag that starts in it. Returns the value to put back when its drag
		// was cancelled this frame.
		static std::optional<PropertyValue> Track(ImGuiID owner, const PropertyValue& before, ImGuiID activeBefore);
		// Track for the last item ImGui submitted.
		static std::optional<PropertyValue> TrackLastItem(const PropertyValue& before);
		// Whether the drag that is going on is this widget's.
		static bool IsHeldBy(ImGuiID owner);
	};

}
