#pragma once

#include "Editor/EditorKeymap.h"

#include <imgui.h>

#include <string>
#include <string_view>

namespace Strata::KeymapInput
{

	// How a key chord reaches its reader, as ImGui routes shortcuts (ImGui::Shortcut).
	enum class Route : uint8_t
	{
		Direct = 0, // No routing: the key's state as ImGui::IsKeyPressed reads it (the caller checked that its panel is the target)
		Focused,    // ImGuiInputFlags_RouteFocused: only while the calling window, or one inside it, has the keyboard focus
		Global      // ImGuiInputFlags_RouteGlobal: anywhere, unless a focused window routes the chord to itself
	};

	// The keymap the editor's UI reads its chords from: EditorLayer sets its context's every frame (EditorContext::GetKeymap);
	// without one (widgets drawn alone) the built-in keymap (EditorKeymap::CreateDefault).
	void SetKeymap(const EditorKeymap* keymap);
	const EditorKeymap& GetKeymap();

	// A chord of the action, in the keymap's preset, was pressed this frame. Keys: the key went down with exactly the chord's
	// modifiers held, routed as asked; `repeat` also takes the keyboard's repeats. Mouse chords (buttons and drags): the
	// button was clicked with at least the chord's modifiers held. Wheel chords never press.
	bool IsPressed(std::string_view action, Route route = Route::Direct, bool repeat = false);
	// A chord's key or button is held with at least its modifiers (more are allowed: Shift flies faster).
	bool IsDown(std::string_view action);
	// The button of one of the action's drag chords is held, whatever the modifiers do now: a drag its caller started on
	// IsPressed lasts while this is true.
	bool IsDragging(std::string_view action);
	// The wheel's movement this frame when the action has a wheel chord whose modifiers are held, else 0.
	float GetWheel(std::string_view action);

	// The action's first chord as menus show it ("Ctrl+Z"), null when it has none: MenuItem's shortcut text.
	const char* GetShortcutText(std::string_view action);
	// The text with the action's first chord after it in parentheses ("Move the selection (W)"); the text alone when the
	// action has none: tooltips.
	std::string WithShortcut(std::string_view text, std::string_view action);
	// ImGui's chord of a key chord (ImGuiKey with ImGuiMod_ flags), ImGuiKey_None for mouse chords and keys ImGui lacks.
	ImGuiKeyChord ToImGuiChord(const KeyChord& chord);

}
