#include "UI/KeymapInput.h"

#include <Strata/ImGui/ImGuiPlatform.h>

#include <imgui_internal.h>

#include <deque>
#include <string>

namespace Strata::KeymapInput
{

	namespace
	{

		// Tooltips WithShortcut keeps composed. Past this many distinct ones (texts that change) it composes into a scratch
		// string instead, so the cache never grows without bound.
		constexpr size_t c_MaxCachedTooltips = 128;

		struct CachedTooltip
		{
			std::string Text;
			std::string Action;
			std::string Composed;
		};

		const EditorKeymap* s_Keymap = nullptr;
		// Cleared when the keymap or its version changes. A deque keeps the strings where they are as it grows.
		std::deque<CachedTooltip> s_Tooltips;
		const EditorKeymap* s_TooltipKeymap = nullptr;
		uint64_t s_TooltipVersion = 0;
		std::string s_ScratchTooltip;
		// Trigger's action, waiting for the next frame, and this frame's until a reader takes it.
		std::string s_PendingTrigger;
		std::string s_Triggered;
		bool s_EmulateNumpad = false;

		// The top row's digit a numpad digit's chord also takes while the numpad is emulated; ImGuiKey_None for other keys.
		ImGuiKey GetEmulatedDigit(KeyCode key)
		{
			if (!s_EmulateNumpad || key < Key::KP0 || key > Key::KP9)
				return ImGuiKey_None;
			return ImGuiPlatform::ToImGuiKey(static_cast<KeyCode>(Key::D0 + (key - Key::KP0)));
		}

		ImGuiKeyChord ToImGuiModifiers(KeyModifier modifiers)
		{
			ImGuiKeyChord result = ImGuiKey_None;
			if (HasModifiers(modifiers, KeyModifier::Ctrl))
				result |= ImGuiMod_Ctrl;
			if (HasModifiers(modifiers, KeyModifier::Shift))
				result |= ImGuiMod_Shift;
			if (HasModifiers(modifiers, KeyModifier::Alt))
				result |= ImGuiMod_Alt;
			if (HasModifiers(modifiers, KeyModifier::Super))
				result |= ImGuiMod_Super;
			return result;
		}

		KeyModifier GetHeldModifiers()
		{
			const ImGuiIO& io = ImGui::GetIO();
			KeyModifier held = KeyModifier::None;
			if (io.KeyCtrl)
				held = held | KeyModifier::Ctrl;
			if (io.KeyShift)
				held = held | KeyModifier::Shift;
			if (io.KeyAlt)
				held = held | KeyModifier::Alt;
			if (io.KeySuper)
				held = held | KeyModifier::Super;
			return held;
		}

		// ImGui knows five mouse buttons; the engine's others never match.
		bool ToImGuiButton(MouseCode button, ImGuiMouseButton& outButton)
		{
			if (button >= ImGuiMouseButton_COUNT)
				return false;
			outButton = static_cast<ImGuiMouseButton>(button);
			return true;
		}

		bool IsMouseKind(KeyChordKind kind)
		{
			return kind == KeyChordKind::MousePress || kind == KeyChordKind::MouseClick || kind == KeyChordKind::MouseDrag
				|| kind == KeyChordKind::Wheel;
		}

		// The chord's input with the modifiers held now, as EditorKeymap::Takes judges it.
		KeyChord WithHeld(const KeyChord& chord, KeyModifier held)
		{
			KeyChord input = chord;
			input.Modifiers = held;
			input.AnyModifiers = false;
			return input;
		}

		// Whether the chord's event happened this frame (its modifiers are judged by the caller).
		bool HasEvent(const KeyChord& chord, Route route, bool repeat, KeyModifier held)
		{
			switch (chord.Kind)
			{
				case KeyChordKind::Key:
				{
					const ImGuiKey key = ImGuiPlatform::ToImGuiKey(chord.Key);
					if (key == ImGuiKey_None)
						return false;
					if (route == Route::Direct)
					{
						const ImGuiKey digit = GetEmulatedDigit(chord.Key);
						return ImGui::IsKeyPressed(key, repeat) || (digit != ImGuiKey_None && ImGui::IsKeyPressed(digit, repeat));
					}
					// Routed shortcuts are asked every frame (ImGui gives the route in the frame after it was asked for), with
					// the modifiers the chord takes now: its own, or those held when it takes more.
					ImGuiInputFlags flags = route == Route::Focused ? ImGuiInputFlags_RouteFocused : ImGuiInputFlags_RouteGlobal;
					if (route == Route::Hovered)
						flags |= ImGuiInputFlags_RouteOverFocused;
					if (repeat)
						flags |= ImGuiInputFlags_Repeat;
					const KeyModifier modifiers = chord.Accepts(held) ? held : chord.Modifiers;
					return ImGui::Shortcut(key | ToImGuiModifiers(modifiers), flags);
				}
				case KeyChordKind::MousePress:
				case KeyChordKind::MouseDrag:
				{
					ImGuiMouseButton button = ImGuiMouseButton_Left;
					return ToImGuiButton(chord.Button, button) && ImGui::IsMouseClicked(button);
				}
				case KeyChordKind::MouseClick:
				{
					ImGuiMouseButton button = ImGuiMouseButton_Left;
					return ToImGuiButton(chord.Button, button) && ImGui::IsMouseReleased(button) && !ImGui::IsMouseDragPastThreshold(button);
				}
				case KeyChordKind::Modifiers:
				case KeyChordKind::Wheel:
					return false;
			}
			return false;
		}

	}

	void SetKeymap(const EditorKeymap* keymap)
	{
		// A trigger belongs to the editor whose search made it: another keymap (another editor, or none) never takes it.
		if (keymap != s_Keymap)
		{
			s_PendingTrigger.clear();
			s_Triggered.clear();
		}
		s_Keymap = keymap;
	}

	const EditorKeymap& GetKeymap()
	{
		if (s_Keymap)
			return *s_Keymap;
		static const EditorKeymap s_Default = EditorKeymap::CreateDefault();
		return s_Default;
	}

	void Trigger(std::string_view action)
	{
		s_PendingTrigger = std::string(action);
	}

	std::string BeginFrame()
	{
		std::string dropped = std::move(s_Triggered);
		s_Triggered = std::move(s_PendingTrigger);
		s_PendingTrigger.clear();
		return dropped;
	}

	std::string_view GetTriggered()
	{
		return s_Triggered;
	}

	void ClaimKeys(std::string_view action)
	{
		const KeyModifier held = GetHeldModifiers();
		for (const KeyChord& chord : GetKeymap().GetChords(action))
		{
			if (chord.Kind != KeyChordKind::Key || !chord.Accepts(held))
				continue;
			if (const ImGuiKey key = ImGuiPlatform::ToImGuiKey(chord.Key); key != ImGuiKey_None)
				ImGui::SetKeyOwner(key, ImGui::GetID("KeymapInput.ClaimKeys"));
		}
	}

	ListTyping ReadListTyping()
	{
		const ImGuiIO& io = ImGui::GetIO();
		ListTyping typing;
		if (!(io.KeyCtrl && !io.KeyAlt) && !io.KeySuper)
		{
			for (const ImWchar character : io.InputQueueCharacters)
			{
				if (character < 32 || character == 127)
					continue;
				char utf8[5] = {};
				ImTextCharToUtf8(utf8, character);
				typing.Text += utf8;
			}
		}
		typing.Erase = ImGui::IsKeyPressed(ImGuiKey_Backspace);
		typing.Up = ImGui::IsKeyPressed(ImGuiKey_UpArrow);
		typing.Down = ImGui::IsKeyPressed(ImGuiKey_DownArrow);
		typing.Choose = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
		return typing;
	}

	EmulateNumpadScope::EmulateNumpadScope(bool emulate)
		: m_Previous(s_EmulateNumpad)
	{
		s_EmulateNumpad = emulate;
	}

	EmulateNumpadScope::~EmulateNumpadScope()
	{
		s_EmulateNumpad = m_Previous;
	}

	bool IsPressed(std::string_view action, Route route, bool repeat, Device device)
	{
		if (!s_Triggered.empty() && s_Triggered == action)
		{
			s_Triggered.clear();
			return true;
		}
		const EditorKeymap& keymap = GetKeymap();
		const KeyModifier held = GetHeldModifiers();
		bool pressed = false;
		// Every chord is asked (routed shortcuts register their route by being asked), the first one that took the input wins.
		for (const KeyChord& chord : keymap.GetChords(action))
		{
			if ((device == Device::Keyboard && IsMouseKind(chord.Kind)) || (device == Device::Mouse && !IsMouseKind(chord.Kind)))
				continue;
			if (HasEvent(chord, route, repeat, held) && keymap.Takes(action, WithHeld(chord, held)))
				pressed = true;
		}
		return pressed;
	}

	bool IsDown(std::string_view action)
	{
		const KeyModifier held = GetHeldModifiers();
		for (const KeyChord& chord : GetKeymap().GetChords(action))
		{
			if (!HasModifiers(held, chord.Modifiers))
				continue;
			if (chord.Kind == KeyChordKind::Modifiers)
				return true;
			if (chord.Kind == KeyChordKind::Key)
			{
				const ImGuiKey key = ImGuiPlatform::ToImGuiKey(chord.Key);
				if (key != ImGuiKey_None && ImGui::IsKeyDown(key))
					return true;
			}
			else if (chord.Kind != KeyChordKind::Wheel)
			{
				ImGuiMouseButton button = ImGuiMouseButton_Left;
				if (ToImGuiButton(chord.Button, button) && ImGui::IsMouseDown(button))
					return true;
			}
		}
		return false;
	}

	bool IsDragging(std::string_view action)
	{
		for (const KeyChord& chord : GetKeymap().GetChords(action))
		{
			ImGuiMouseButton button = ImGuiMouseButton_Left;
			if (chord.Kind == KeyChordKind::MouseDrag && ToImGuiButton(chord.Button, button) && ImGui::IsMouseDown(button))
				return true;
		}
		return false;
	}

	bool AreModifiersHeld(std::string_view action)
	{
		const EditorKeymap& keymap = GetKeymap();
		const KeyModifier held = GetHeldModifiers();
		for (const KeyChord& chord : keymap.GetChords(action))
		{
			if (IsMouseKind(chord.Kind) && chord.Kind != KeyChordKind::Wheel && keymap.Takes(action, WithHeld(chord, held)))
				return true;
		}
		return false;
	}

	float GetWheel(std::string_view action)
	{
		const EditorKeymap& keymap = GetKeymap();
		const float wheel = ImGui::GetIO().MouseWheel;
		if (wheel == 0.0f)
			return 0.0f;
		return keymap.Takes(action, KeyChord::FromWheel(GetHeldModifiers())) ? wheel : 0.0f;
	}

	const char* GetShortcutText(std::string_view action)
	{
		const std::string& text = GetKeymap().GetDisplay(action);
		return text.empty() ? nullptr : text.c_str();
	}

	const char* WithShortcut(std::string_view text, std::string_view action)
	{
		const EditorKeymap& keymap = GetKeymap();
		if (s_TooltipKeymap != &keymap || s_TooltipVersion != keymap.GetVersion())
		{
			s_Tooltips.clear();
			s_TooltipKeymap = &keymap;
			s_TooltipVersion = keymap.GetVersion();
		}
		for (const CachedTooltip& tooltip : s_Tooltips)
		{
			if (tooltip.Text == text && tooltip.Action == action)
				return tooltip.Composed.c_str();
		}
		std::string composed(text);
		if (const char* shortcut = GetShortcutText(action))
		{
			composed += " (";
			composed += shortcut;
			composed += ')';
		}
		if (s_Tooltips.size() >= c_MaxCachedTooltips)
		{
			s_ScratchTooltip = std::move(composed);
			return s_ScratchTooltip.c_str();
		}
		s_Tooltips.push_back(CachedTooltip { std::string(text), std::string(action), std::move(composed) });
		return s_Tooltips.back().Composed.c_str();
	}

	ImGuiKeyChord ToImGuiChord(const KeyChord& chord)
	{
		if (chord.Kind != KeyChordKind::Key)
			return ImGuiKey_None;
		const ImGuiKey key = ImGuiPlatform::ToImGuiKey(chord.Key);
		if (key == ImGuiKey_None)
			return ImGuiKey_None;
		return key | ToImGuiModifiers(chord.Modifiers);
	}

}
