#pragma once

#include <Strata/Core/SettingsRegistry.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorKeymap;
	class EditorPreferences;
	enum class KeymapScope : uint8_t;

	// Which keymap preset the person's hands know: the Editor.Keymap preference section (Preset: "Strata" or "Blender";
	// BlenderAxisKeys: whether the Blender preset's X, Y and Z keys name Blender's Z-up axes, on by default). A simple section
	// with a page of its own (UI/KeymapWindow: the preset, the axis keys, the active map and its conflicts). The editor makes
	// the chosen preset its keymap's whenever the preferences change (ApplyPreset); the launcher asks once while the section is
	// not stored (IsChosen).
	namespace EditorKeymapSettings
	{

		inline constexpr const char* c_SettingsSection = "Editor.Keymap";
		inline constexpr const char* c_PresetField = "Preset";
		inline constexpr const char* c_BlenderAxisKeysField = "BlenderAxisKeys";

		// The section (a user section, registered by EditorPreferences::RegisterSections). Its Preset's options are the keymap's
		// built-in presets.
		SettingsSection MakeSettingsSection();

		// The preset the preferences choose: the keymap's default (Strata) while the section is not set or its value is refused.
		std::string GetPreset(const EditorPreferences& preferences);
		// Whether the person chose a preset (the section is stored), so the launcher's question is answered.
		bool IsChosen(const EditorPreferences& preferences);
		// Makes the preferences' preset the keymap's active one when it is not already. True when it changed the keymap.
		bool ApplyPreset(const EditorPreferences& preferences, EditorKeymap& keymap);
		// Whether the X, Y and Z keys of a modal transform name Blender's axes (ModalAxisKeys::Blender): the keymap's active
		// preset is Blender's and the preferences leave BlenderAxisKeys on (its default).
		bool UsesBlenderAxisKeys(const EditorPreferences& preferences, const EditorKeymap& keymap);
		// The section's value with one field changed and the others as the preferences hold them (defaults where unset): what
		// preferences.set takes, which replaces the whole value.
		nlohmann::json WithField(const EditorPreferences& preferences, std::string_view field, const nlohmann::json& value);

		// An action of a preset as the lists of shortcuts show it (editor.shortcuts, Help > Keyboard Shortcuts and the Keymap
		// page draw the same rows).
		struct Binding
		{
			std::string Id;
			std::string Name;
			std::string Scope;               // KeymapScopeToString
			std::string Area;                // Where it works, as a person reads it (GetScopeTitle)
			std::vector<std::string> Chords; // As a person reads them (KeyChord::ToDisplayString); empty: unbound in the preset
			std::vector<std::string> Keys;   // As KeyChord::Parse reads them
		};

		// Every action of the keymap with its chords in `preset`, in registration order; nothing for an unknown preset.
		std::vector<Binding> ListBindings(const EditorKeymap& keymap, std::string_view preset);
		// The bindings of `preset` as a Markdown table (Action, Where, Keys; "unbound" for an action the preset leaves without
		// chords), one row per action in registration order, each line ending in a line break: the tables of
		// Docs/Manual/Keymap.md, which Docs.Manual.Keymap compares with it. Empty for an unknown preset.
		std::string FormatMarkdownTable(const EditorKeymap& keymap, std::string_view preset);
		// Where a scope's actions work, as a person reads it: "Everywhere", "Scene view", "Scene view, while flying"...
		const char* GetScopeTitle(KeymapScope scope);

	}

}
