#include "UI/KeymapInput.h"

#include <Strata/ImGui/ImGuiPlatform.h>

namespace Strata::KeymapInput
{

	namespace
	{

		const EditorKeymap* s_Keymap = nullptr;

		ImGuiKeyChord ToImGuiModifiers(uint8_t modifiers)
		{
			ImGuiKeyChord result = ImGuiKey_None;
			if (modifiers & KeyModifier::Ctrl)
				result |= ImGuiMod_Ctrl;
			if (modifiers & KeyModifier::Shift)
				result |= ImGuiMod_Shift;
			if (modifiers & KeyModifier::Alt)
				result |= ImGuiMod_Alt;
			if (modifiers & KeyModifier::Super)
				result |= ImGuiMod_Super;
			return result;
		}

		uint8_t GetHeldModifiers()
		{
			const ImGuiIO& io = ImGui::GetIO();
			uint8_t held = KeyModifier::None;
			if (io.KeyCtrl)
				held |= KeyModifier::Ctrl;
			if (io.KeyShift)
				held |= KeyModifier::Shift;
			if (io.KeyAlt)
				held |= KeyModifier::Alt;
			if (io.KeySuper)
				held |= KeyModifier::Super;
			return held;
		}

		bool AreHeld(uint8_t modifiers)
		{
			return (GetHeldModifiers() & modifiers) == modifiers;
		}

		// ImGui knows five mouse buttons; the engine's others never match.
		bool ToImGuiButton(MouseCode button, ImGuiMouseButton& outButton)
		{
			if (button >= ImGuiMouseButton_COUNT)
				return false;
			outButton = static_cast<ImGuiMouseButton>(button);
			return true;
		}

		bool IsChordPressed(const KeyChord& chord, Route route, bool repeat)
		{
			switch (chord.Kind)
			{
				case KeyChordKind::Key:
				{
					const ImGuiKeyChord imguiChord = ToImGuiChord(chord);
					if (imguiChord == ImGuiKey_None)
						return false;
					if (route == Route::Direct)
						return ImGui::IsKeyPressed(static_cast<ImGuiKey>(imguiChord & ~ImGuiMod_Mask_), repeat) && GetHeldModifiers() == chord.Modifiers;
					ImGuiInputFlags flags = route == Route::Global ? ImGuiInputFlags_RouteGlobal : ImGuiInputFlags_RouteFocused;
					if (repeat)
						flags |= ImGuiInputFlags_Repeat;
					return ImGui::Shortcut(imguiChord, flags);
				}
				case KeyChordKind::MouseButton:
				case KeyChordKind::MouseDrag:
				{
					ImGuiMouseButton button = ImGuiMouseButton_Left;
					return ToImGuiButton(chord.Button, button) && ImGui::IsMouseClicked(button) && AreHeld(chord.Modifiers);
				}
				case KeyChordKind::Wheel:
					return false;
			}
			return false;
		}

	}

	void SetKeymap(const EditorKeymap* keymap)
	{
		s_Keymap = keymap;
	}

	const EditorKeymap& GetKeymap()
	{
		if (s_Keymap)
			return *s_Keymap;
		static const EditorKeymap s_Default = EditorKeymap::CreateDefault();
		return s_Default;
	}

	bool IsPressed(std::string_view action, Route route, bool repeat)
	{
		for (const KeyChord& chord : GetKeymap().GetChords(action))
		{
			if (IsChordPressed(chord, route, repeat))
				return true;
		}
		return false;
	}

	bool IsDown(std::string_view action)
	{
		for (const KeyChord& chord : GetKeymap().GetChords(action))
		{
			if (!AreHeld(chord.Modifiers))
				continue;
			if (chord.Kind == KeyChordKind::Key)
			{
				const ImGuiKey key = ImGuiPlatform::ToImGuiKey(chord.Key);
				if (key != ImGuiKey_None && ImGui::IsKeyDown(key))
					return true;
			}
			else if (chord.Kind == KeyChordKind::MouseButton || chord.Kind == KeyChordKind::MouseDrag)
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

	float GetWheel(std::string_view action)
	{
		for (const KeyChord& chord : GetKeymap().GetChords(action))
		{
			if (chord.Kind == KeyChordKind::Wheel && AreHeld(chord.Modifiers))
				return ImGui::GetIO().MouseWheel;
		}
		return 0.0f;
	}

	const char* GetShortcutText(std::string_view action)
	{
		const std::string& text = GetKeymap().GetDisplay(action);
		return text.empty() ? nullptr : text.c_str();
	}

	std::string WithShortcut(std::string_view text, std::string_view action)
	{
		std::string result(text);
		if (const char* shortcut = GetShortcutText(action))
		{
			result += " (";
			result += shortcut;
			result += ')';
		}
		return result;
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
