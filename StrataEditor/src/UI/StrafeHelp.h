#pragma once

#include "Editor/PlayerStrafe.h"

#include <Strata/Asset/AssetTypes.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace Strata
{

	struct EditorPanelContext;

	// What a person can do so that a character moves to the side and back without turning (PlayerStrafe), where the editor tells
	// that its clips for that never show: Update the Player Script while nobody changed the sample's, else Show Me the Lines, a dialog
	// with the lines, Copy, Open the Script and Add the Aim Action; and once the script does it, which control to hold. A game that
	// runs gets the new script too: the update builds it, and Build It Now does for lines the person pasted. One object per place.
	// Probe keys: `key` with ".Why", ".Update", ".ShowLines", ".AddAim", ".Unbound", ".InputActions", ".Updated", ".Building", ".Build",
	// ".BuildFailed", ".Outdated", ".Problems", ".Ready" and, in the dialog, ".Where", ".Lines", ".Reach", ".HasAim", ".Copy", ".Open", ".Close".
	class StrafeHelp
	{
	public:
		// `explains`: says first why something is needed, where nothing else does.
		void Draw(EditorPanelContext& context, std::string_view key, AssetHandle controller, bool explains = false);
		// Whether the character strafed as of the last Draw once the player holds the control: nothing is left to do.
		bool IsReady() const { return m_Ready; }
		// Whether the update was made here, and still holds.
		bool HasUpdated() const { return m_Updated && m_Strafe.Strafes; }
		// Whether the person still waits for what the update brings: a running game takes it a moment later, others with the next Play.
		// A place whose hint goes once the new script is there keeps drawing this until that game ends.
		bool IsFollowing(AssetHandle controller) const { return HasUpdated() && m_Controller == controller && !m_Ended; }
	private:
		// Reads the project's scripts again after everything that can change the answer, and as the mouse comes back to it.
		void Refresh(EditorPanelContext& context, AssetHandle controller);
		void DrawMissing(EditorPanelContext& context, const std::string& key, bool explains);
		// What the running game lacks of the script; false when it has it.
		bool DrawBuild(EditorPanelContext& context, const std::string& key);
		void DrawLines(EditorPanelContext& context, const std::string& key);
		void AddAimAction(EditorPanelContext& context);
	private:
		PlayerStrafe m_Strafe;
		bool m_Found = false;
		bool m_Outdated = false; // The scripts changed since the loaded module was built
		bool m_Ready = false;
		bool m_Updated = false;
		bool m_Played = false;   // A game ran since the update
		bool m_Ended = false;    // And ended
		double m_CopiedUntil = 0.0; // ImGui's time until which Copy says so
		AssetHandle m_Controller = UUID::Null();
		uint64_t m_UndoVersion = 0;
		uint64_t m_ScriptLoads = 0;
		uint64_t m_Build = 0;    // The last one that ended
		std::chrono::steady_clock::time_point m_Read;
	};

}
