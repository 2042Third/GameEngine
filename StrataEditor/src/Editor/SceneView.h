#pragma once

#include "Editor/ViewportRenderer.h"

#include <Strata/Core/Base.h>

#include <chrono>
#include <cstdint>
#include <optional>

namespace Strata
{

	// One view of the Scene view's layout: its renderer, made on first use, and when it was last shown. A view hidden for
	// c_HiddenViewReleaseSeconds (outside the layout, its panel behind another tab, collapsed or closed) lets its renderer's
	// GPU memory go: targets, cascades, probes and GI (ViewportRenderer::ReleaseTargets). The delay keeps a quick tab switch
	// from losing the temporal history and the GI's warm-up. Main thread only.
	class SceneView
	{
	public:
		static constexpr double c_HiddenViewReleaseSeconds = 5.0;
		using Clock = std::chrono::steady_clock;

		SceneView() = default;
		~SceneView();

		SceneView(const SceneView&) = delete;
		SceneView& operator=(const SceneView&) = delete;

		// The view's renderer, made on first use; null without an initialized renderer (headless editors).
		ViewportRenderer* GetRenderer();
		// The renderer when it exists (never made here).
		ViewportRenderer* FindRenderer() { return m_Renderer.get(); }
		const ViewportRenderer* FindRenderer() const { return m_Renderer.get(); }

		// The view was drawn at `now` (its panel rendered it): the release waits again.
		void MarkShown(Clock::time_point now) { m_LastShown = now; }
		// Releases the renderer's GPU memory when the view was last shown c_HiddenViewReleaseSeconds or more before `now` and it
		// still holds targets. A renderer that was never shown (one tests render through directly) is left alone. True when it
		// released them now.
		bool ReleaseIfHiddenSince(Clock::time_point now);
	private:
		Scope<ViewportRenderer> m_Renderer;
		std::optional<Clock::time_point> m_LastShown;
	};

}
