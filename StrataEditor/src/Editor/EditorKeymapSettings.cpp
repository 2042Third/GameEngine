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
		// People read it at the top of the page, above the preset's own explanation: what the page is for, not the presets again.
		section.Description = "Which keys and mouse buttons do what in the editor. A preset applies at once; Help > Keyboard Shortcuts "
			"lists every key with a search field.";
		section.Scope = SettingsScope::User;
		// Version 2 added BlenderAxisKeys (a version 1 value takes its default).
		section.Version = 2;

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

		SettingsField axisKeys;
		axisKeys.Name = c_BlenderAxisKeysField;
		axisKeys.Title = "Blender's Axes";
		axisKeys.Description = "Blender preset only: whether X, Y and Z during a move, turn or scale (G, R, S) name Blender's axes, where Z is "
			"up and Y points away from the front (true, the default: G Z lifts, R Z turns about the vertical, G Y moves along Strata's -Z), "
			"or Strata's, where Y is up (false). The gizmo, the Inspector, commands and scripts use Strata's axes either way.";
		axisKeys.Type = SettingsFieldType::Bool;
		axisKeys.Default = true;
		section.Fields.push_back(std::move(axisKeys));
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

	bool UsesBlenderAxisKeys(const EditorPreferences& preferences, const EditorKeymap& keymap)
	{
		if (keymap.GetPreset() != EditorKeymap::c_BlenderPreset)
			return false;
		const nlohmann::json* value = preferences.FindSection(c_SettingsSection);
		const nlohmann::json* axisKeys = value ? JsonUtils::Find(*value, c_BlenderAxisKeysField) : nullptr;
		return !axisKeys || !axisKeys->is_boolean() || axisKeys->get<bool>();
	}

	nlohmann::json WithField(const EditorPreferences& preferences, std::string_view field, const nlohmann::json& value)
	{
		const nlohmann::json* stored = preferences.FindSection(c_SettingsSection);
		nlohmann::json result = stored && stored->is_object() ? *stored : MakeSettingsSection().GetDefault();
		result[std::string(field)] = value;
		return result;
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
			case KeymapScope::Inspector:         return "Inspector";
			case KeymapScope::Curve:             return "Curve and gradient editors";
		}
		return "Everywhere";
	}

}
