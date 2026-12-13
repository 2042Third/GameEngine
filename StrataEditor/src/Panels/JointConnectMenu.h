#pragma once

#include <Strata/Scene/SceneServices.h>

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorContext;

	// Connect, as Blender's Object > Rigid Body > Connect: physics joints between the selected bodies (physics.connect), from the
	// Scene view's context menu, the Entity menu and the keymap's Connect Menu (unbound in both presets, as in Blender). Main
	// thread, inside an ImGui menu or popup.
	namespace JointConnectMenu
	{

		// The physics.connect request for the selection: its entities in selection order, the primary as the active body, at
		// the toolbar's pivot (the 3D cursor for Cursor, the active element for Active Element, the median otherwise; a chain
		// at the median for Cursor, its joints going between their pairs).
		nlohmann::json MakeRequest(const EditorContext& context, PhysicsJointType type, bool chain);

		// Why the selection cannot be connected (nothing selected, a selected entity owning no body), or nullopt when it can.
		// Walks the selection: call it while a menu shows, never every frame.
		std::optional<std::string> CheckSelection(const EditorContext& context);

		// Connects the selection (MakeRequest) as the person's command: the new joints come out selected with the move gizmo,
		// as Blender leaves them ready to place. False when the command failed (its toast says why).
		bool Connect(EditorContext& context, const EditorCommandRegistry& commands, PhysicsJointType type, bool chain);

		// The "Connect" submenu (a joint type each, recorded as "<probePrefix>.<Type>") and, for three bodies or more, "Connect
		// as Chain" (recorded as "<probePrefix>.Chain.<Type>"), disabled with the reason when the selection cannot be connected.
		void DrawMenus(EditorContext& context, const EditorCommandRegistry& commands, std::string_view probePrefix);

		// The joint types as items of a popup of their own (the keymap's Connect Menu), recorded as "<probePrefix>.<Type>".
		void DrawItems(EditorContext& context, const EditorCommandRegistry& commands, std::string_view probePrefix, bool chain);

	}

}
