#include "Editor/SceneView.h"

#include <Strata/Renderer/Renderer.h>

namespace Strata
{

	SceneView::~SceneView() = default;

	ViewportRenderer* SceneView::GetRenderer()
	{
		if (!m_Renderer && Renderer::IsInitialized())
			m_Renderer = CreateScope<ViewportRenderer>("Viewport");
		return m_Renderer.get();
	}

	bool SceneView::ReleaseIfHiddenSince(Clock::time_point now)
	{
		if (!m_Renderer || !m_LastShown || m_Renderer->GetSize() == glm::uvec2(0))
			return false;
		if (std::chrono::duration<double>(now - *m_LastShown).count() < c_HiddenViewReleaseSeconds)
			return false;
		m_Renderer->ReleaseTargets();
		return true;
	}

}
