#include "Editor/EditorKeymap.h"

#include "Editor/EditorKeymapActions.h"

#include <Strata/Input/InputNames.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr std::array<std::pair<KeyModifier, const char*>, 4> c_ModifierNames = { {
			{ KeyModifier::Ctrl, "Ctrl" },
			{ KeyModifier::Shift, "Shift" },
			{ KeyModifier::Alt, "Alt" },
			{ KeyModifier::Super, "Super" } } };

		constexpr const char* c_Any = "Any";
		constexpr const char* c_Wheel = "Wheel";
		// The mouse kinds and how their parse form ends.
		constexpr std::array<std::pair<KeyChordKind, const char*>, 3> c_MouseSuffixes = { {
			{ KeyChordKind::MousePress, "Press" },
			{ KeyChordKind::MouseClick, "Click" },
			{ KeyChordKind::MouseDrag, "Drag" } } };
		// Keys whose names read like code, as a person reads them.
		constexpr std::array<std::pair<KeyCode, const char*>, 21> c_KeyDisplayNames = { {
			{ Key::Left, "Left arrow" }, { Key::Right, "Right arrow" }, { Key::Up, "Up arrow" }, { Key::Down, "Down arrow" },
			{ Key::KPDecimal, "Numpad ." }, { Key::KPDivide, "Numpad /" }, { Key::KPMultiply, "Numpad *" },
			{ Key::KPSubtract, "Numpad -" }, { Key::KPAdd, "Numpad +" }, { Key::KPEnter, "Numpad Enter" }, { Key::KPEqual, "Numpad =" },
			{ Key::KP0, "Numpad 0" }, { Key::KP1, "Numpad 1" }, { Key::KP2, "Numpad 2" }, { Key::KP3, "Numpad 3" },
			{ Key::KP4, "Numpad 4" }, { Key::KP5, "Numpad 5" }, { Key::KP6, "Numpad 6" }, { Key::KP7, "Numpad 7" },
			{ Key::KP8, "Numpad 8" }, { Key::KP9, "Numpad 9" } } };

		bool EqualsIgnoringCase(std::string_view a, std::string_view b)
		{
			return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y)
			{
				return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
			});
		}

		bool EndsWithIgnoringCase(std::string_view text, std::string_view suffix)
		{
			return text.size() > suffix.size() && EqualsIgnoringCase(text.substr(text.size() - suffix.size()), suffix);
		}

		std::optional<KeyChord> Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return std::nullopt;
		}

		std::optional<KeyModifier> FindModifier(std::string_view name)
		{
			const auto found = std::find_if(c_ModifierNames.begin(), c_ModifierNames.end(), [&](const auto& entry) { return EqualsIgnoringCase(name, entry.second); });
			if (found == c_ModifierNames.end())
				return std::nullopt;
			return found->first;
		}

		// "Ctrl+Shift" (without a separator after the last).
		std::string JoinModifiers(KeyModifier modifiers)
		{
			std::string result;
			for (const auto& [flag, name] : c_ModifierNames)
			{
				if (!HasModifiers(modifiers, flag))
					continue;
				if (!result.empty())
					result += '+';
				result += name;
			}
			return result;
		}

		std::string GetButtonName(MouseCode button)
		{
			const char* name = InputNames::GetMouseButtonName(button);
			return name ? std::string(name) : fmt::format("Button{}", button);
		}

		const char* FindKeyDisplayName(KeyCode key)
		{
			const auto found = std::find_if(c_KeyDisplayNames.begin(), c_KeyDisplayNames.end(), [key](const auto& entry) { return entry.first == key; });
			return found != c_KeyDisplayNames.end() ? found->second : nullptr;
		}

	}

	int CountModifiers(KeyModifier modifiers)
	{
		int count = 0;
		for (const auto& [flag, name] : c_ModifierNames)
			count += HasModifiers(modifiers, flag) ? 1 : 0;
		return count;
	}

	const char* KeymapScopeToString(KeymapScope scope)
	{
		switch (scope)
		{
			case KeymapScope::Global:            return "global";
			case KeymapScope::Selection:         return "selection";
			case KeymapScope::Viewport:          return "viewport";
			case KeymapScope::ViewportFly:       return "viewportFly";
			case KeymapScope::ViewportOperation: return "viewportOperation";
			case KeymapScope::GameView:          return "gameView";
			case KeymapScope::Hierarchy:         return "hierarchy";
			case KeymapScope::Timeline:          return "timeline";
			case KeymapScope::ContentBrowser:    return "contentBrowser";
			case KeymapScope::Graph:             return "graph";
			case KeymapScope::Performance:       return "performance";
			case KeymapScope::Inspector:         return "inspector";
			case KeymapScope::Curve:             return "curve";
		}
		return "global";
	}

	bool KeymapScopesOverlap(KeymapScope a, KeymapScope b)
	{
		if (a == b || a == KeymapScope::Global || b == KeymapScope::Global)
			return true;
		const auto selectionWith = [](KeymapScope selection, KeymapScope other)
		{
			return selection == KeymapScope::Selection && (other == KeymapScope::Viewport || other == KeymapScope::Hierarchy);
		};
		return selectionWith(a, b) || selectionWith(b, a);
	}

	////////////////////////////////////////////////////////////////////////////////
	// KeyChord
	////////////////////////////////////////////////////////////////////////////////

	KeyChord KeyChord::FromKey(KeyCode key, KeyModifier modifiers)
	{
		return KeyChord { KeyChordKind::Key, key, Mouse::ButtonLeft, modifiers };
	}

	KeyChord KeyChord::FromModifiers(KeyModifier modifiers)
	{
		return KeyChord { KeyChordKind::Modifiers, 0, Mouse::ButtonLeft, modifiers };
	}

	KeyChord KeyChord::FromMousePress(MouseCode button, KeyModifier modifiers)
	{
		return KeyChord { KeyChordKind::MousePress, 0, button, modifiers };
	}

	KeyChord KeyChord::FromMouseClick(MouseCode button, KeyModifier modifiers)
	{
		return KeyChord { KeyChordKind::MouseClick, 0, button, modifiers };
	}

	KeyChord KeyChord::FromMouseDrag(MouseCode button, KeyModifier modifiers)
	{
		return KeyChord { KeyChordKind::MouseDrag, 0, button, modifiers };
	}

	KeyChord KeyChord::FromWheel(KeyModifier modifiers)
	{
		return KeyChord { KeyChordKind::Wheel, 0, Mouse::ButtonLeft, modifiers };
	}

	KeyChord KeyChord::WithAnyModifiers() const
	{
		KeyChord chord = *this;
		chord.AnyModifiers = true;
		return chord;
	}

	bool KeyChord::Accepts(KeyModifier held) const
	{
		return AnyModifiers ? HasModifiers(held, Modifiers) : held == Modifiers;
	}

	bool KeyChord::IsSameInput(const KeyChord& other) const
	{
		const auto isButtonDown = [](KeyChordKind kind) { return kind == KeyChordKind::MousePress || kind == KeyChordKind::MouseDrag; };
		if (isButtonDown(Kind) && isButtonDown(other.Kind))
			return Button == other.Button;
		if (Kind != other.Kind)
			return false;
		switch (Kind)
		{
			case KeyChordKind::Key:        return Key == other.Key;
			case KeyChordKind::MouseClick: return Button == other.Button;
			case KeyChordKind::Modifiers:
			case KeyChordKind::Wheel:      return true;
			case KeyChordKind::MousePress:
			case KeyChordKind::MouseDrag:  break;
		}
		return false;
	}

	int KeyChord::GetSpecificity() const
	{
		return CountModifiers(Modifiers) * 2 + (AnyModifiers ? 0 : 1);
	}

	std::optional<KeyChord> KeyChord::Parse(std::string_view text, std::string* outError)
	{
		std::vector<std::string_view> parts;
		size_t start = 0;
		while (true)
		{
			const size_t plus = text.find('+', start);
			parts.push_back(text.substr(start, plus == std::string_view::npos ? std::string_view::npos : plus - start));
			if (plus == std::string_view::npos)
				break;
			start = plus + 1;
		}
		KeyModifier modifiers = KeyModifier::None;
		bool anyModifiers = false;
		size_t modifierCount = 0;
		for (; modifierCount < parts.size(); modifierCount++)
		{
			const std::string_view part = parts[modifierCount];
			if (EqualsIgnoringCase(part, c_Any))
			{
				if (anyModifiers)
					return Fail(outError, fmt::format("\"{}\" names Any twice", text));
				anyModifiers = true;
				continue;
			}
			const std::optional<KeyModifier> modifier = FindModifier(part);
			if (!modifier)
				break;
			if (HasModifiers(modifiers, *modifier))
				return Fail(outError, fmt::format("\"{}\" names {} twice", text, part));
			modifiers = modifiers | *modifier;
		}
		// Modifiers alone: a state, held.
		if (modifierCount == parts.size())
		{
			if (modifiers == KeyModifier::None)
				return Fail(outError, fmt::format("\"{}\" names no key or mouse input", text));
			if (anyModifiers)
				return Fail(outError, fmt::format("\"{}\": Any needs a key or mouse input after the modifiers", text));
			return FromModifiers(modifiers);
		}
		if (modifierCount + 1 < parts.size())
			return Fail(outError, fmt::format("'{}' in \"{}\" is no modifier (Ctrl, Shift, Alt, Super, Any)", parts[modifierCount], text));

		const std::string_view input = parts.back();
		if (input.empty())
			return Fail(outError, fmt::format("\"{}\" names no key or mouse input", text));
		std::optional<KeyChord> chord;
		if (EqualsIgnoringCase(input, c_Wheel))
			chord = FromWheel(modifiers);
		for (const auto& [kind, suffix] : c_MouseSuffixes)
		{
			if (chord || !EndsWithIgnoringCase(input, suffix))
				continue;
			if (const std::optional<MouseCode> button = InputNames::FindMouseButton(input.substr(0, input.size() - std::string_view(suffix).size())))
				chord = KeyChord { kind, 0, *button, modifiers };
		}
		if (!chord)
		{
			if (const std::optional<KeyCode> key = InputNames::FindKey(input))
				chord = FromKey(*key, modifiers);
		}
		if (!chord)
			return Fail(outError, fmt::format("'{}' in \"{}\" is no key (named as InputNames names them, e.g. \"F2\" or \"Delete\") or mouse input "
				"(\"LeftClick\", \"RightPress\", \"MiddleDrag\", \"Wheel\")", input, text));
		chord->AnyModifiers = anyModifiers;
		return chord;
	}

	std::string KeyChord::ToString() const
	{
		std::string result = AnyModifiers ? std::string(c_Any) : std::string();
		const std::string modifiers = JoinModifiers(Modifiers);
		if (!modifiers.empty())
		{
			if (!result.empty())
				result += '+';
			result += modifiers;
		}
		if (Kind == KeyChordKind::Modifiers)
			return result;
		if (!result.empty())
			result += '+';
		switch (Kind)
		{
			case KeyChordKind::Key:
			{
				const char* name = InputNames::GetKeyName(Key);
				result += name ? name : fmt::format("Key{}", Key);
				break;
			}
			case KeyChordKind::MousePress:
			case KeyChordKind::MouseClick:
			case KeyChordKind::MouseDrag:
			{
				result += GetButtonName(Button);
				const auto found = std::find_if(c_MouseSuffixes.begin(), c_MouseSuffixes.end(), [this](const auto& entry) { return entry.first == Kind; });
				result += found->second;
				break;
			}
			case KeyChordKind::Wheel:
				result += c_Wheel;
				break;
			case KeyChordKind::Modifiers:
				break;
		}
		return result;
	}

	std::string KeyChord::ToDisplayString() const
	{
		std::string result = JoinModifiers(Modifiers);
		if (Kind == KeyChordKind::Modifiers)
			return result;
		if (!result.empty())
			result += '+';
		switch (Kind)
		{
			case KeyChordKind::Key:
			{
				const char* name = FindKeyDisplayName(Key);
				if (!name)
					name = InputNames::GetKeyName(Key);
				result += name ? name : fmt::format("Key{}", Key);
				break;
			}
			case KeyChordKind::MousePress: result += GetButtonName(Button) + " button"; break;
			case KeyChordKind::MouseClick: result += GetButtonName(Button) + " click"; break;
			case KeyChordKind::MouseDrag:  result += GetButtonName(Button) + " drag"; break;
			case KeyChordKind::Wheel:      result += "Mouse wheel"; break;
			case KeyChordKind::Modifiers:  break;
		}
		return result;
	}

	////////////////////////////////////////////////////////////////////////////////
	// EditorKeymap
	////////////////////////////////////////////////////////////////////////////////

	EditorKeymap::EditorKeymap()
		: m_Presets { c_StrataPreset, c_BlenderPreset }, m_Preset(c_StrataPreset)
	{
	}

	EditorKeymap EditorKeymap::CreateDefault()
	{
		EditorKeymap keymap;
		RegisterEditorKeymapActions(keymap);
		return keymap;
	}

	std::optional<size_t> EditorKeymap::FindIndex(std::string_view id) const
	{
		const auto found = m_Index.find(id);
		if (found == m_Index.end())
			return std::nullopt;
		return found->second;
	}

	bool EditorKeymap::IsPreset(std::string_view preset) const
	{
		return std::find(m_Presets.begin(), m_Presets.end(), preset) != m_Presets.end();
	}

	bool EditorKeymap::AddAction(std::string id, std::string displayName, KeymapScope scope)
	{
		if (id.empty() || m_Index.contains(id))
			return false;
		m_Index.emplace(id, m_Actions.size());
		m_Actions.push_back(KeymapAction { std::move(id), std::move(displayName), scope });
		m_Bindings.emplace_back();
		m_Display.emplace_back();
		Changed();
		return true;
	}

	bool EditorKeymap::Bind(std::string_view action, const KeyChord& chord, std::string_view preset)
	{
		const std::optional<size_t> index = FindIndex(action);
		if (!index)
			return false;
		if (!preset.empty() && !IsPreset(preset))
			return false;
		ActionBindings& bindings = m_Bindings[*index];
		std::vector<KeyChord>* chords = &bindings.Chords;
		if (!preset.empty())
		{
			auto found = bindings.PresetChords.find(preset);
			if (found == bindings.PresetChords.end())
				found = bindings.PresetChords.emplace(std::string(preset), std::vector<KeyChord>()).first;
			chords = &found->second;
		}
		if (std::find(chords->begin(), chords->end(), chord) != chords->end())
			return false;
		chords->push_back(chord);
		Changed();
		return true;
	}

	bool EditorKeymap::Unbind(std::string_view action, std::string_view preset)
	{
		const std::optional<size_t> index = FindIndex(action);
		if (!index || !IsPreset(preset))
			return false;
		ActionBindings& bindings = m_Bindings[*index];
		auto found = bindings.PresetChords.find(preset);
		if (found == bindings.PresetChords.end())
			bindings.PresetChords.emplace(std::string(preset), std::vector<KeyChord>());
		else
			found->second.clear();
		Changed();
		return true;
	}

	const KeymapAction* EditorKeymap::FindAction(std::string_view id) const
	{
		const std::optional<size_t> index = FindIndex(id);
		return index ? &m_Actions[*index] : nullptr;
	}

	std::span<const KeyChord> EditorKeymap::GetChords(std::string_view action) const
	{
		return GetChords(action, m_Preset);
	}

	std::span<const KeyChord> EditorKeymap::GetChords(std::string_view action, std::string_view preset) const
	{
		const std::optional<size_t> index = FindIndex(action);
		if (!index)
			return {};
		const ActionBindings& bindings = m_Bindings[*index];
		if (const auto found = bindings.PresetChords.find(preset); found != bindings.PresetChords.end())
			return found->second;
		return bindings.Chords;
	}

	const std::string& EditorKeymap::GetDisplay(std::string_view action) const
	{
		static const std::string s_None;
		const std::optional<size_t> index = FindIndex(action);
		return index ? m_Display[*index] : s_None;
	}

	bool EditorKeymap::Takes(std::string_view action, const KeyChord& input) const
	{
		const std::optional<size_t> index = FindIndex(action);
		if (!index)
			return false;
		int specificity = -1;
		for (const KeyChord& chord : GetChords(action))
		{
			if (chord.IsSameInput(input) && chord.Accepts(input.Modifiers))
				specificity = std::max(specificity, chord.GetSpecificity());
		}
		if (specificity < 0)
			return false;
		// An exact chord is the most specific one there can be for the modifiers held (another can only be the same chord: a
		// conflict).
		if (specificity % 2 == 1)
			return true;
		const KeymapScope scope = m_Actions[*index].Scope;
		for (size_t other = 0; other < m_Actions.size(); other++)
		{
			if (other == *index || !KeymapScopesOverlap(scope, m_Actions[other].Scope))
				continue;
			// A running operation has the keys until it ends (the editor's own shortcuts wait meanwhile): Ctrl+Z constrains a
			// modal transform to Z while Ctrl snaps, more specific Global chords (undo) notwithstanding.
			if (scope == KeymapScope::ViewportOperation && m_Actions[other].Scope != KeymapScope::ViewportOperation)
				continue;
			for (const KeyChord& chord : GetChords(m_Actions[other].Id))
			{
				if (chord.IsSameInput(input) && chord.Accepts(input.Modifiers) && chord.GetSpecificity() > specificity)
					return false;
			}
		}
		return true;
	}

	bool EditorKeymap::SetPreset(std::string_view preset)
	{
		if (!IsPreset(preset))
			return false;
		m_Preset = std::string(preset);
		Changed();
		return true;
	}

	void EditorKeymap::Changed()
	{
		m_Version++;
		for (size_t index = 0; index < m_Actions.size(); index++)
		{
			const std::span<const KeyChord> chords = GetChords(m_Actions[index].Id);
			m_Display[index] = chords.empty() ? std::string() : chords.front().ToDisplayString();
		}
	}

	std::vector<EditorKeymap::Conflict> EditorKeymap::FindConflicts() const
	{
		// Two chords of one input both take some held modifiers with the same specificity: exact ones with the same modifiers,
		// AnyModifiers ones with as many (both take their union). An exact chord always beats an AnyModifiers one it shares
		// modifiers held with.
		const auto tie = [](const KeyChord& a, const KeyChord& b)
		{
			if (!a.IsSameInput(b) || a.AnyModifiers != b.AnyModifiers)
				return false;
			return a.AnyModifiers ? CountModifiers(a.Modifiers) == CountModifiers(b.Modifiers) : a.Modifiers == b.Modifiers;
		};
		std::vector<Conflict> conflicts;
		for (const std::string& preset : m_Presets)
		{
			for (size_t first = 0; first < m_Actions.size(); first++)
			{
				const std::span<const KeyChord> firstChords = GetChords(m_Actions[first].Id, preset);
				for (size_t second = first + 1; second < m_Actions.size(); second++)
				{
					if (!KeymapScopesOverlap(m_Actions[first].Scope, m_Actions[second].Scope))
						continue;
					for (const KeyChord& chord : GetChords(m_Actions[second].Id, preset))
					{
						if (std::any_of(firstChords.begin(), firstChords.end(), [&](const KeyChord& firstChord) { return tie(firstChord, chord); }))
							conflicts.push_back(Conflict { preset, chord, m_Actions[first].Id, m_Actions[second].Id });
					}
				}
			}
		}
		return conflicts;
	}

	std::string EditorKeymap::DescribeConflict(const Conflict& conflict) const
	{
		const KeymapAction* first = FindAction(conflict.First);
		const KeymapAction* second = FindAction(conflict.Second);
		return fmt::format("{}: {} is bound to {} ({}) and {} ({})", conflict.Preset, conflict.Chord.ToString(), conflict.First,
			first ? KeymapScopeToString(first->Scope) : "?", conflict.Second, second ? KeymapScopeToString(second->Scope) : "?");
	}

}
