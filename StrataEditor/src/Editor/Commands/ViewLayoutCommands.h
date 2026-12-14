#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstdint>

namespace Strata
{

	class CommandArguments;
	class EditorCommandRegistry;
	class EditorContext;
	class EditorViewport;

	// viewport.getLayout and viewport.setLayout: the Scene view's layout of views (EditorViewport::SetLayout), its active
	// view, split and maximized view. Registered by RegisterViewportCommands.
	void RegisterViewLayoutCommands(EditorCommandRegistry& registry);

	// The layout as viewport.getLayout answers it (also editor.status' sceneLayout section).
	nlohmann::json DescribeSceneLayout(const EditorViewport& viewport);

	// The "view" parameter of commands that work through one of the Scene view's views (camera.*, viewport.getSettings,
	// setSettings and capture, scene.raycast, asset.place): its schema, and the slot it names (1 to 4), else the active
	// view's. An invalid value is recorded in the arguments.
	nlohmann::json ViewParameterSchema();
	uint32_t ReadViewParameter(const EditorContext& context, CommandArguments& arguments);

	// Gives string values of the schema's enum parameters (nested objects too) the schema's spelling when they match one
	// without regard to case, so "High" or "LOD" read as "high" and "lod"; also in lists ("items") and in each form of a
	// parameter that takes several ("oneOf", "anyOf"). Other values are left for validation to reject.
	void MatchEnumCase(const nlohmann::json& schema, nlohmann::json& value);

}
