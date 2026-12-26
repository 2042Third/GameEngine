#pragma once

#include "Editor/EditorKeymap.h"

#include <imgui.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace Strata::KeymapInput
{

	// How a key chord reaches its reader, as ImGui routes shortcuts (ImGui::Shortcut).
	enum class Route : uint8_t
	{
		Direct = 0, // No routing: the key's state as ImGui::IsKeyPressed reads it (the caller checked that its panel is the target)
		Focused,    // ImGuiInputFlags_RouteFocused: only while the calling window, or one inside it, has the keyboard focus
		Global,     // ImGuiInputFlags_RouteGlobal: anywhere, unless a focused window routes the chord to itself
		// ImGuiInputFlags_RouteGlobal | RouteOverFocused: ahead of the focused window's route (not of an item in use), for a
		// reader that asks only while the mouse is over what it acts on (an Inspector field): asked every frame it is hovered
		Hovered
	};

	// Which of an action's chords a read considers: a tool that may take only the keys or only the mouse of a frame (what
	// earlier tools left unclaimed) reads only those.
	enum class Device : uint8_t
	{
		Any = 0,
		Keyboard, // Key chords
		Mouse     // Mouse chords
	};

	// The keymap the editor's UI reads its chords from: EditorLayer sets its context's every frame (EditorContext::GetKeymap);
	// without one (widgets drawn alone) the built-in keymap (EditorKeymap::CreateDefault).
	void SetKeymap(const EditorKeymap* keymap);
	const EditorKeymap& GetKeymap();

	// Runs an action as if its chord had been pressed, for what offers actions by name (the action search, F3): from the next
	// frame on (BeginFrame), IsPressed answers true for it once, to the first reader that asks, whatever the route, the device
	// and the modifiers held, and GetTriggered names it until then, so that the panel of its scope reads it without the mouse
	// or the keyboard focus (the Scene view in the view last hovered). An action no reader asks for in that frame is dropped.
	// A later Trigger before BeginFrame replaces an earlier one. A trigger waiting or not taken when the keymap changes
	// (SetKeymap: another editor, or none) is dropped.
	void Trigger(std::string_view action);
	// Once a frame before anything reads chords (EditorLayer): the action triggered since the last call becomes this frame's.
	// Returns the one the frame before did not take (empty when every trigger was taken), which is dropped: its caller says
	// that it did nothing.
	[[nodiscard]] std::string BeginFrame();
	// The action triggered for this frame that no reader took yet; empty when there is none.
	std::string_view GetTriggered();

	// For a reader that takes keys ImGui's keyboard navigation uses too (Tab, the arrows): while it is asked every frame, the
	// navigation leaves the action's keys alone when the modifiers held are the chord's. IsPressed reads them as ever.
	void ClaimKeys(std::string_view action);

	// What a person types this frame at a list that filters itself without a text field (UI/MenuFilter): the keys ImGui's text
	// fields give a person, which are no actions of the keymap. The caller checks that the list has the keyboard.
	struct ListTyping
	{
		std::string Text; // The characters typed, as UTF-8; none while Ctrl or Cmd is held (AltGr, Ctrl with Alt, types)
		bool Erase = false;
		bool Up = false;
		bool Down = false;
		bool Choose = false; // Either Enter
	};
	ListTyping ReadListTyping();

	// While one lives, a chord of a numpad digit also takes the top row's digit (Blender's Emulate Numpad): the Scene view
	// reads its view keys inside one when the person's Editor.Navigation preference asks for it. Scopes nest.
	class EmulateNumpadScope
	{
	public:
		explicit EmulateNumpadScope(bool emulate);
		~EmulateNumpadScope();

		EmulateNumpadScope(const EmulateNumpadScope&) = delete;
		EmulateNumpadScope& operator=(const EmulateNumpadScope&) = delete;
	private:
		bool m_Previous = false;
	};

	// The action took an input this frame (EditorKeymap::Takes: its chord accepts the modifiers held, and no chord of an
	// action read with it takes them more specifically). Keys: the key went down, routed as asked; `repeat` also takes the
	// keyboard's repeats. Presses and drags: the button went down. Clicks: the button was released without having moved past
	// the drag threshold since it went down. Modifier and wheel chords never press.
	bool IsPressed(std::string_view action, Route route = Route::Direct, bool repeat = false, Device device = Device::Any);
	// A chord's key or button is held, or its modifiers alone are, with at least the chord's modifiers (more are allowed:
	// Shift flies faster while W flies forward).
	bool IsDown(std::string_view action);
	// The button of one of the action's drag chords is held, whatever the modifiers do now: a drag its caller started on
	// IsPressed lasts while this is true.
	bool IsDragging(std::string_view action);
	// Whether the modifiers held now are the ones one of the action's mouse chords takes (as IsPressed would judge them), for
	// a press the caller tracks itself (the 2D canvas's picks).
	bool AreModifiersHeld(std::string_view action);
	// The wheel's movement this frame when the action takes it with the modifiers held, else 0.
	float GetWheel(std::string_view action);

	// The action's first chord as a person reads it ("Ctrl+Z"), null when it has none: MenuItem's shortcut text.
	const char* GetShortcutText(std::string_view action);
	// The text with the action's first chord after it in parentheses ("Move the selection (W)"); the text alone when the
	// action has none: tooltips. Composed once per text, action and keymap version (no allocation in the frames after);
	// valid until the next call.
	const char* WithShortcut(std::string_view text, std::string_view action);
	// ImGui's chord of a key chord (ImGuiKey with ImGuiMod_ flags), ImGuiKey_None for other chords and keys ImGui lacks.
	ImGuiKeyChord ToImGuiChord(const KeyChord& chord);

}
