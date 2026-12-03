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

		constexpr std::array<std::pair<uint8_t, const char*>, 4> c_ModifierNames = { {
			{ KeyModifier::Ctrl, "Ctrl" },
			{ KeyModifier::Shift, "Shift" },
			{ KeyModifier::Alt, "Alt" },
			{ KeyModifier::Super, "Super" } } };

		constexpr const char* c_MouseSuffix = "Mouse";
		constexpr const char* c_DragSuffix = "Drag";
		constexpr const char* c_Wheel = "Wheel";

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

	}

	const char* KeymapScopeToString(KeymapScope scope)
	{
		switch (scope)
		{
			case KeymapScope::Global:         return "global";
			case KeymapScope::Selection:      return "selection";
			case KeymapScope::Viewport:       return "viewport";
			case KeymapScope::ViewportFly:    return "viewportFly";
			case KeymapScope::GameView:       return "gameView";
			case KeymapScope::Hierarchy:      return "hierarchy";
			case KeymapScope::Timeline:       return "timeline";
			case KeymapScope::ContentBrowser: return "contentBrowser";
			case KeymapScope::Graph:          return "graph";
			case KeymapScope::Performance:    return "performance";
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

	KeyChord KeyChord::FromKey(KeyCode key, uint8_t modifiers)
	{
		return KeyChord { KeyChordKind::Key, key, Mouse::ButtonLeft, modifiers };
	}

	KeyChord KeyChord::FromMouseButton(MouseCode button, uint8_t modifiers)
	{
		return KeyChord { KeyChordKind::MouseButton, 0, button, modifiers };
	}

	KeyChord KeyChord::FromMouseDrag(MouseCode button, uint8_t modifiers)
	{
		return KeyChord { KeyChordKind::MouseDrag, 0, button, modifiers };
	}

	KeyChord KeyChord::FromWheel(uint8_t modifiers)
	{
		return KeyChord { KeyChordKind::Wheel, 0, Mouse::ButtonLeft, modifiers };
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
		uint8_t modifiers = KeyModifier::None;
		for (size_t index = 0; index + 1 < parts.size(); index++)
		{
			const auto found = std::find_if(c_ModifierNames.begin(), c_ModifierNames.end(), [&](const auto& entry) { return EqualsIgnoringCase(parts[index], entry.second); });
			if (found == c_ModifierNames.end())
				return Fail(outError, fmt::format("'{}' in \"{}\" is no modifier (Ctrl, Shift, Alt, Super)", parts[index], text));
			if (modifiers & found->first)
				return Fail(outError, fmt::format("\"{}\" names {} twice", text, found->second));
			modifiers = static_cast<uint8_t>(modifiers | found->first);
		}

		const std::string_view input = parts.back();
		if (input.empty())
			return Fail(outError, fmt::format("\"{}\" names no key or mouse input", text));
		if (EqualsIgnoringCase(input, c_Wheel))
			return FromWheel(modifiers);
		for (const auto& [suffix, kind] : { std::pair<std::string_view, KeyChordKind> { c_MouseSuffix, KeyChordKind::MouseButton },
			{ c_DragSuffix, KeyChordKind::MouseDrag } })
		{
			if (!EndsWithIgnoringCase(input, suffix))
				continue;
			if (const std::optional<MouseCode> button = InputNames::FindMouseButton(input.substr(0, input.size() - suffix.size())))
				return KeyChord { kind, 0, *button, modifiers };
		}
		if (const std::optional<KeyCode> key = InputNames::FindKey(input))
			return FromKey(*key, modifiers);
		return Fail(outError, fmt::format("'{}' in \"{}\" is no key (named as InputNames names them, e.g. \"F2\" or \"Delete\") or mouse input "
			"(\"LeftMouse\", \"MiddleDrag\", \"Wheel\")", input, text));
	}

	std::string KeyChord::ToString() const
	{
		std::string result;
		for (const auto& [flag, name] : c_ModifierNames)
		{
			if (Modifiers & flag)
			{
				result += name;
				result += '+';
			}
		}
		switch (Kind)
		{
			case KeyChordKind::Key:
			{
				const char* name = InputNames::GetKeyName(Key);
				result += name ? name : fmt::format("Key{}", Key);
				break;
			}
			case KeyChordKind::MouseButton:
			case KeyChordKind::MouseDrag:
			{
				const char* name = InputNames::GetMouseButtonName(Button);
				result += name ? name : fmt::format("Button{}", Button);
				result += Kind == KeyChordKind::MouseDrag ? c_DragSuffix : c_MouseSuffix;
				break;
			}
			case KeyChordKind::Wheel:
				result += c_Wheel;
				break;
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

	bool EditorKeymap::AddAction(std::string id, std::string displayName, KeymapScope scope)
	{
		if (id.empty() || m_Index.contains(id))
			return false;
		m_Index.emplace(id, m_Actions.size());
		m_Actions.push_back(KeymapAction { std::move(id), std::move(displayName), scope });
		m_Bindings.emplace_back();
		m_Display.emplace_back();
		return true;
	}

	bool EditorKeymap::Bind(std::string_view action, const KeyChord& chord, std::string_view preset)
	{
		const std::optional<size_t> index = FindIndex(action);
		if (!index)
			return false;
		if (!preset.empty() && std::find(m_Presets.begin(), m_Presets.end(), preset) == m_Presets.end())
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
		UpdateDisplay();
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

	bool EditorKeymap::SetPreset(std::string_view preset)
	{
		if (std::find(m_Presets.begin(), m_Presets.end(), preset) == m_Presets.end())
			return false;
		m_Preset = std::string(preset);
		UpdateDisplay();
		return true;
	}

	void EditorKeymap::UpdateDisplay()
	{
		for (size_t index = 0; index < m_Actions.size(); index++)
		{
			const std::span<const KeyChord> chords = GetChords(m_Actions[index].Id);
			m_Display[index] = chords.empty() ? std::string() : chords.front().ToString();
		}
	}

	std::vector<EditorKeymap::Conflict> EditorKeymap::FindConflicts() const
	{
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
						if (std::find(firstChords.begin(), firstChords.end(), chord) != firstChords.end())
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
