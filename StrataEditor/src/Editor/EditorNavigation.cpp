#include "Editor/EditorNavigation.h"

#include "Editor/EditorPreferences.h"

#include <Strata/Core/JsonUtils.h>

#include <nlohmann/json.hpp>

#include <string>
#include <utility>

namespace Strata::EditorNavigation
{

	namespace
	{

		SettingsField MakeBool(const char* name, const char* title, const char* description, bool value)
		{
			SettingsField field;
			field.Name = name;
			field.Title = title;
			field.Description = description;
			field.Type = SettingsFieldType::Bool;
			field.Default = value;
			return field;
		}

		bool ReadBool(const nlohmann::json& section, const char* name, bool fallback)
		{
			const nlohmann::json* value = JsonUtils::Find(section, name);
			return value && value->is_boolean() ? value->get<bool>() : fallback;
		}

	}

	SettingsSection MakeSettingsSection()
	{
		const Options defaults;
		SettingsSection section;
		section.Id = c_SettingsSection;
		section.Title = "Navigation";
		section.Category = "Editor";
		section.Description = "How the Scene view's camera answers the mouse wheel, orbit drags and the axis keys (Blender's options), whether it highlights what a click would pick, whether each view shows Blender's navigation gizmo, and whether the top row's digits act as the numpad.";
		section.Scope = SettingsScope::User;
		section.Fields.push_back(MakeBool(c_ZoomToMousePositionField, "Zoom to Mouse Position",
			"The mouse wheel zooms toward the point under the cursor instead of the center of the view.", defaults.ZoomToMousePosition));
		section.Fields.push_back(MakeBool(c_OrbitAroundSelectionField, "Orbit Around Selection",
			"Orbit drags turn around the center of the selection instead of the view's target (with nothing selected, around the target).",
			defaults.OrbitAroundSelection));
		section.Fields.push_back(MakeBool(c_AutoPerspectiveField, "Auto Perspective",
			"The axis views (the numpad keys and the view menu) turn a perspective view orthographic, and orbiting away turns it back.",
			defaults.AutoPerspective));
		section.Fields.push_back(MakeBool(c_HoverHighlightField, "Highlight What a Click Picks",
			"A faint tint on what a click in the Scene view would select, while the mouse rests over it.", defaults.HoverHighlight));
		section.Fields.push_back(MakeBool(c_NavigationGizmoField, "Navigation Gizmo",
			"Blender's navigation gizmo at the top right of each Scene view: click an axis to look along it, drag the ball to orbit, "
			"and drag or click the buttons below it to zoom, pan, switch the projection and look through the game's camera.",
			defaults.NavigationGizmo));
		section.Fields.push_back(MakeBool(c_EmulateNumpadField, "Emulate Numpad",
			"The digits above the letters act as the numpad's over the Scene view (1 Front, 3 Right, 7 Top, 5 the projection...), "
			"for keyboards without a numpad.", defaults.EmulateNumpad));
		return section;
	}

	Options GetOptions(const EditorPreferences& preferences)
	{
		Options options;
		const nlohmann::json* section = preferences.FindSection(c_SettingsSection);
		if (!section || !section->is_object())
			return options;
		options.ZoomToMousePosition = ReadBool(*section, c_ZoomToMousePositionField, options.ZoomToMousePosition);
		options.OrbitAroundSelection = ReadBool(*section, c_OrbitAroundSelectionField, options.OrbitAroundSelection);
		options.AutoPerspective = ReadBool(*section, c_AutoPerspectiveField, options.AutoPerspective);
		options.HoverHighlight = ReadBool(*section, c_HoverHighlightField, options.HoverHighlight);
		options.NavigationGizmo = ReadBool(*section, c_NavigationGizmoField, options.NavigationGizmo);
		options.EmulateNumpad = ReadBool(*section, c_EmulateNumpadField, options.EmulateNumpad);
		return options;
	}

}
