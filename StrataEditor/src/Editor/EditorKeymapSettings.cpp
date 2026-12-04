#include "Editor/EditorKeymapSettings.h"

#include "Editor/EditorKeymap.h"
#include "Editor/EditorPreferences.h"

#include <Strata/Core/JsonUtils.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <string>
#include <utility>

namespace Strata::EditorKeymapSettings
{

	SettingsSection MakeSettingsSection()
	{
		SettingsSection section;
		section.Id = c_SettingsSection;
		section.Title = "Keymap";
		section.Category = "Editor";
		section.Description = "Which keys and mouse buttons do what in the editor: the Strata preset (Unity-like: Alt+left drag orbits, "
			"W/E/R pick the gizmos) or the Blender preset (the middle button orbits, G/R/S move, turn and scale at once, X deletes, "
			"A selects all, Shift+Space and period open the tool and pivot menus, Play on F5). It applies at once; editor.shortcuts "
			"lists the active map.";
		section.Scope = SettingsScope::User;
		section.Version = 1;

		SettingsField preset;
		preset.Name = c_PresetField;
		preset.Title = "Preset";
		preset.Description = "The keymap preset: \"Strata\" (the default) or \"Blender\".";
		preset.Type = SettingsFieldType::Enum;
		const EditorKeymap keymap;
		for (const std::string& name : keymap.GetPresets())
			preset.Options.push_back(name);
		preset.Default = std::string(EditorKeymap::c_StrataPreset);
		section.Fields.push_back(std::move(preset));
		return section;
	}

	std::string GetPreset(const EditorPreferences& preferences)
	{
		const nlohmann::json* value = preferences.FindSection(c_SettingsSection);
		const nlohmann::json* preset = value ? JsonUtils::Find(*value, c_PresetField) : nullptr;
		if (!preset || !preset->is_string())
			return EditorKeymap::c_StrataPreset;
		return preset->get<std::string>();
	}

	bool IsChosen(const EditorPreferences& preferences)
	{
		return preferences.IsStored(c_SettingsSection);
	}

	bool ApplyPreset(const EditorPreferences& preferences, EditorKeymap& keymap)
	{
		const std::string preset = GetPreset(preferences);
		if (keymap.GetPreset() == preset)
			return false;
		// The section's options are the keymap's presets, so a validated value is always one of them.
		return keymap.SetPreset(preset);
	}

	std::vector<Binding> ListBindings(const EditorKeymap& keymap, std::string_view preset)
	{
		std::vector<Binding> bindings;
		const std::vector<std::string>& presets = keymap.GetPresets();
		if (std::find(presets.begin(), presets.end(), preset) == presets.end())
			return bindings;
		bindings.reserve(keymap.GetActions().size());
		for (const KeymapAction& action : keymap.GetActions())
		{
			Binding binding;
			binding.Id = action.Id;
			binding.Name = action.DisplayName;
			binding.Scope = KeymapScopeToString(action.Scope);
			binding.Area = GetScopeTitle(action.Scope);
			for (const KeyChord& chord : keymap.GetChords(action.Id, preset))
			{
				binding.Chords.push_back(chord.ToDisplayString());
				binding.Keys.push_back(chord.ToString());
			}
			bindings.push_back(std::move(binding));
		}
		return bindings;
	}

	std::string FormatMarkdownTable(const EditorKeymap& keymap, std::string_view preset)
	{
		const std::vector<Binding> bindings = ListBindings(keymap, preset);
		if (bindings.empty())
			return std::string();
		std::string table = "| Action | Where | Keys |\n| --- | --- | --- |\n";
		for (const Binding& binding : bindings)
		{
			std::string keys;
			for (const std::string& chord : binding.Chords)
			{
				if (!keys.empty())
					keys += ", ";
				keys += chord;
			}
			table += fmt::format("| {} | {} | {} |\n", binding.Name, binding.Area, keys.empty() ? "unbound" : keys);
		}
		return table;
	}

	const char* GetScopeTitle(KeymapScope scope)
	{
		switch (scope)
		{
			case KeymapScope::Global:            return "Everywhere";
			case KeymapScope::Selection:         return "Scene view and Hierarchy";
			case KeymapScope::Viewport:          return "Scene view";
			case KeymapScope::ViewportFly:       return "Scene view, while flying";
			case KeymapScope::ViewportOperation: return "Scene view, while transforming";
			case KeymapScope::GameView:          return "Game view";
			case KeymapScope::Hierarchy:         return "Hierarchy";
			case KeymapScope::Timeline:          return "Timelines";
			case KeymapScope::ContentBrowser:    return "Content Browser";
			case KeymapScope::Graph:             return "Animation graph";
			case KeymapScope::Performance:       return "Performance panel";
		}
		return "Everywhere";
	}

}
