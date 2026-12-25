#pragma once

#include "Panels/ViewportTool.h"

#include <imgui.h>

#include <string>

namespace Strata
{

	// The particle preview's bar in a Scene view's bottom left corner, shown while the edit scene previews effects (an
	// effect is selected, or Play All is on; Editor/VFXPreview): Play or Pause, Restart, Stop, the speed, the time within the
	// effect's cycle and the effects it shows, Show Bounds, Play All and, with an effect selected, Edit (the Asset tab shows
	// its effect). Its buttons run vfx.preview, as agents do. A narrow view drops the status (then in Play's tooltip), the
	// chips' labels and the speed, in that order, never the play buttons. It shows in one view of a layout (the one showing
	// hints) and never while the game plays; presses on it are its own (no pick, no camera drag). Main thread only.
	class ViewportVFXTool : public ViewportTool
	{
	public:
		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		std::optional<float> GetCornerBarTop() const override { return m_Shown ? std::optional<float>(m_Min.y) : std::nullopt; }
		bool IsActive() const override { return false; }
		void Reset(EditorContext& context) override;

	private:
		// Where the bar was drawn last (UI units), for HandleInput's claim; empty while it is not shown.
		ImVec2 m_Min = ImVec2(0.0f, 0.0f);
		ImVec2 m_Max = ImVec2(0.0f, 0.0f);
		bool m_Shown = false;
		std::string m_Status;
	};

}
