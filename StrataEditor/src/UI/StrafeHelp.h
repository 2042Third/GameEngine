#pragma once

#include "Editor/PlayerStrafe.h"

#include <Strata/Asset/AssetTypes.h>

#include <chrono>
#include <cstdint>
#include <string_view>

namespace Strata
{

	struct EditorPanelContext;

	// What a person can do so that a character moves to the side and back without turning (PlayerStrafe), where the editor tells
	// that its clips for that never show: Update the Player Script while nobody changed the sample's, else Show Me the Lines, a dialog
	// with the lines, Copy, Open the Script and Add the Aim Action; and once the script does it, which control to hold. One object
	// per place. Probe keys: `key` with ".Update", ".ShowLines", ".AddAim", ".Ready" and, in the dialog, ".Lines", ".Copy", ".Open",
	// ".Close".
	class StrafeHelp
	{
	public:
		void Draw(EditorPanelContext& context, std::string_view key, AssetHandle controller);
	private:
		// Reads the project's scripts again after everything that can change the answer, and as the mouse comes back to it.
		void Refresh(EditorPanelContext& context, AssetHandle controller);
		void DrawLines(EditorPanelContext& context, const std::string& key);
		void AddAimAction(EditorPanelContext& context);
	private:
		PlayerStrafe m_Strafe;
		bool m_Found = false;
		AssetHandle m_Controller = UUID::Null();
		uint64_t m_UndoVersion = 0;
		uint64_t m_ScriptLoads = 0;
		std::chrono::steady_clock::time_point m_Read;
	};

}
