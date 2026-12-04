#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorPreferences.h"

#include <Strata/Core/StringUtils.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <string>
#include <utility>

namespace Strata
{

	using namespace CommandUtils;

	void RegisterKeymapCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "editor.shortcuts",
			"The editor's keyboard shortcuts and mouse bindings, as Help > Keyboard Shortcuts lists them: every action (id, name, scope: where it is "
			"read, area: the same as a person reads it, chords: as a person reads them, keys: as the keymap writes them, e.g. \"Ctrl+Shift+Z\", "
			"\"Any+MiddleDrag\" (Any: whatever else is held), \"RightClick\", \"Shift\" (held)) in the active preset or in `preset`; an action "
			"without chords is unbound there on purpose. presets lists the built-in presets, active the one in use (the person's Editor.Keymap "
			"preference, which preferences.set changes), conflicts any input two actions would both take (none in the built-in presets). "
			"search narrows actions to those whose id, name or chords contain it (case ignored); markdown adds the whole preset as the Markdown "
			"table Docs/Manual/Keymap.md holds.",
			ObjectSchema({
				{ "preset", { { "type", "string" }, { "enum", { EditorKeymap::c_StrataPreset, EditorKeymap::c_BlenderPreset } },
					{ "description", "The preset to list (default: the active one)" } } },
				{ "search", StringSchema("Only actions whose id, name or chords contain this text (case ignored)") },
				{ "markdown", BoolSchema("Add 'markdown': the preset's every action as a Markdown table (Action, Where, Keys)") } }),
			[](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				const EditorKeymap& keymap = context.GetKeymap();
				// The active preset is the person's choice, which the editor's next frame applies to the keymap: a preferences.set
				// just before is listed without this query changing the keymap.
				const std::string active = EditorKeymapSettings::GetPreset(context.GetPreferences());
				const std::string preset = arguments.GetString("preset", active);
				const std::string search = StringUtils::ToLower(arguments.GetString("search", ""));
				const bool markdown = arguments.GetBool("markdown", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				const std::vector<std::string>& presets = keymap.GetPresets();
				if (std::find(presets.begin(), presets.end(), preset) == presets.end())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'preset': '{}' is no keymap preset (Strata, Blender)", preset));

				nlohmann::json actions = nlohmann::json::array();
				for (EditorKeymapSettings::Binding& binding : EditorKeymapSettings::ListBindings(keymap, preset))
				{
					if (!search.empty())
					{
						std::string text = binding.Id + '\n' + binding.Name;
						for (const std::string& chord : binding.Chords)
							text += '\n' + chord;
						if (StringUtils::ToLower(text).find(search) == std::string::npos)
							continue;
					}
					actions.push_back({ { "id", std::move(binding.Id) }, { "name", std::move(binding.Name) }, { "scope", std::move(binding.Scope) },
						{ "area", std::move(binding.Area) }, { "chords", std::move(binding.Chords) }, { "keys", std::move(binding.Keys) } });
				}
				nlohmann::json conflicts = nlohmann::json::array();
				for (const EditorKeymap::Conflict& conflict : keymap.FindConflicts())
				{
					if (conflict.Preset == preset)
						conflicts.push_back(keymap.DescribeConflict(conflict));
				}
				nlohmann::json result = { { "preset", preset }, { "active", active }, { "presets", presets },
					{ "actions", std::move(actions) }, { "conflicts", std::move(conflicts) } };
				if (markdown)
					result["markdown"] = EditorKeymapSettings::FormatMarkdownTable(keymap, preset);
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Query, EditorCommandResults::Session });
	}

}
