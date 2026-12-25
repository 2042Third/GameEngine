#pragma once

#include <imgui.h>

#include <optional>
#include <string>
#include <string_view>

namespace Strata::UI
{

	// Typing in an open menu leaves the items the text names, those of its submenus too, as Blender's Add menu does: Up and Down
	// move the highlight, Enter runs it, Backspace takes a letter back and Esc closes the menu. The menu's owner keeps one and
	// draws in the popup: Begin, then the items, then End. While IsFiltering, it draws every item through Item, submenus left
	// out, once for each of c_PassCount passes, the nearest matches first (Rank), so that Enter runs the nearest. Probes:
	// "<prefix>.Filter" (the text typed) and "<prefix>.NothingFound".
	class MenuFilter
	{
	public:
		static constexpr int c_PassCount = 3;

		// The menu's first row, a field with the text typed. Reads this frame's typing. A menu that just opened starts without a
		// text, and the keys that opened it type nothing until they are up.
		void Begin(std::string_view probePrefix);
		bool IsFiltering() const { return !m_Text.empty(); }
		void BeginPass(int pass) { m_Pass = pass; }
		// An item with the submenu it is from beside it, when the text matches and the pass is its own: every word of the text is
		// in its name, its group or its other words (Blender's names for it). True when it was chosen.
		bool Item(const char* icon, std::string_view label, std::string_view group, std::string_view otherWords, bool enabled);
		// Whether Item drew the item in the call just made (its probe and tooltip follow it).
		bool WasDrawn() const { return m_Drawn; }
		void End();

		const std::string& GetText() const { return m_Text; }
		// The pass an item belongs to: 0 when every word of the text (split at spaces, case ignored) starts a word of its name, 1
		// when one starts only a word of its group or its other words, 2 when one is only inside a word. Nothing when a word is
		// in none of them. Within a pass the menu's order holds.
		static std::optional<int> Rank(std::string_view text, std::string_view label, std::string_view group, std::string_view otherWords);
	private:
		void Open();
	private:
		std::string m_Probe;
		std::string m_Text;
		ImGuiKey m_OpeningKey = ImGuiKey_None; // Held since the menu opened: its letter and its repeats are not typed here
		int m_Pass = 0;
		int m_Highlighted = 0; // Into the items drawn, in their order
		int m_Count = 0;       // Items drawn this frame
		int m_LastCount = 0;   // And in the one before
		bool m_Enter = false;
		bool m_ScrollToHighlighted = false; // A key moved it: a list longer than the window shows it
		bool m_Drawn = false;
	};

}
