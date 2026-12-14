#pragma once

#include "Editor/TransformSnap.h"
#include "Panels/ViewportTool.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class EditorContext;

	// The Measure tool of a Scene view (GizmoOperation::Measure, the tool setting every view shares: the toolbar's ruler, the
	// tool menu, viewport.measureTool, which no preset binds, as Blender binds none): a left drag from a point to a point
	// leaves a ruler (viewport.addRuler) between them; its ends land on the surface under the mouse, else on the ground
	// within the placement's reach, and with Ctrl (viewport.snapInvert) on the vertex, edge or edge center nearest the mouse
	// (TransformSnap). Escape or a right press ends a drag without a ruler. It draws every ruler of the edited scene in every
	// Scene view whose Rulers overlay is on (ViewportSettings::ShowRulers; while the tool is on, in every view), whichever
	// tool is on (Editor/ViewportRuler: the line, ticks at its ends and a label with the length, the rise, the run and the
	// slope), with a button on each label that removes it (viewport.clearRulers {index}) while the tool is on. Its hint line
	// names the way back to the Move tool. Never in the Game view: it is a Scene view's tool. Main thread only.
	class ViewportMeasureTool : public ViewportTool
	{
	public:
		// A drag shorter than this (meters) leaves no ruler.
		static constexpr float c_MinLength = 0.001f;
		// The ticks across a ruler's ends, in text heights, and its line's thickness.
		static constexpr float c_TickInFontSizes = 0.45f;
		static constexpr float c_ThicknessInFontSizes = 0.1f;

		ViewportToolInput HandleInput(const ViewportToolContext& context) override;
		bool Draw(const ViewportToolContext& context) override;
		bool IsActive() const override { return m_Drag.has_value(); }
		void Reset(EditorContext&) override
		{
			m_Drag.reset();
			m_RemoveButtons.clear();
			m_HoveredRemove = -1;
		}

		// Where a ruler's end goes for the mouse at a point of the view: the element nearest it with `snap` (a vertex, an edge,
		// an edge center), else the surface under it (not what the view leaves out), else the ground plane y = 0 within
		// EditorPlacement::c_GridFallbackDistance; nullopt when none is there. `outHit` is the element snapped to.
		static std::optional<glm::vec3> FindPoint(const ViewportToolContext& context, const glm::vec2& mouse, bool snap,
			std::optional<SnapHit>* outHit = nullptr);
	private:
		struct Drag
		{
			glm::vec3 Start { 0.0f };
			glm::vec3 End { 0.0f };
		};
		struct RemoveButton
		{
			glm::vec2 Min { 0.0f };
			glm::vec2 Max { 0.0f };
			size_t Index = 0;
		};

		void DrawRuler(const ViewportToolContext& context, const glm::vec3& start, const glm::vec3& end, const std::string& probe,
			std::optional<size_t> removable);
		void DrawHint(const ViewportToolContext& context);
	private:
		std::optional<Drag> m_Drag;
		std::optional<SnapHit> m_SnapHit;
		// The remove buttons the last Draw drew (the tool on), and the ruler whose button is under the mouse (-1: none).
		std::vector<RemoveButton> m_RemoveButtons;
		int m_HoveredRemove = -1;
		// The hint line with the keymap's chord back to the Move tool, built again when the keymap changes; and its short form
		// for narrow views.
		std::string m_Hint;
		std::string m_ShortHint;
		uint64_t m_HintKeymapVersion = 0;
		const void* m_HintKeymap = nullptr;
	};

}
