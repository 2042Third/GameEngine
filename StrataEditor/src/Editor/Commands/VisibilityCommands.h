#pragma once

#include <nlohmann/json_fwd.hpp>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorContext;

	// viewport.hide, viewport.reveal, viewport.lock, viewport.localView and viewport.getHidden: what the Scene views leave out
	// for editing (EditorVisibility). View changes: no undo step, the scene is unchanged. Registered by
	// RegisterViewportCommands.
	void RegisterVisibilityCommands(EditorCommandRegistry& registry);

	// What viewport.getHidden answers: {hidden, locked (the entities hidden or locked themselves), hiddenEntities (with their
	// descendants), localViews: [{view, entities}] of the views in local view}.
	nlohmann::json DescribeVisibility(EditorContext& context);

	// selection.box and selection.similar (Commands/SelectionCommands.cpp; ViewportSelection). Registered by
	// RegisterViewportCommands.
	void RegisterSelectionCommands(EditorCommandRegistry& registry);

}
