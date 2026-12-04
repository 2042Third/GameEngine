#pragma once

namespace Strata
{

	class EditorCommandRegistry;

	// viewport.getLayout and viewport.setLayout: the Scene view's layout of views (EditorViewport::SetLayout), its active
	// view, split and maximized view. Registered by RegisterViewportCommands.
	void RegisterViewLayoutCommands(EditorCommandRegistry& registry);

}
