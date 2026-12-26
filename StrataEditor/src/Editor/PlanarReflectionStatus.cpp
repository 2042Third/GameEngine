#include "Editor/PlanarReflectionStatus.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/UndoStack.h"

#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

namespace Strata
{

	namespace PlanarReflectionStatus
	{

		std::string DescribeState(const View& view, float maxDistance)
		{
			if (RendererQuality::GetPlanarReflectionCount(view.Quality.PlanarReflections) == 0)
				return "Not drawn: planar reflections are off in this graphics quality";
			if (!view.Report)
				return "Not drawn in this debug view";
			const PlanarReflectionReport& report = *view.Report;
			switch (report.State)
			{
				case PlanarReflectionOrder::State::Drawn:
				{
					std::string text = fmt::format("Drawn at {} x {}", report.Size.x, report.Size.y);
					if (report.Milliseconds && view.FrameMilliseconds)
						text += fmt::format(": {:.1f} ms of the frame's {:.1f} on the GPU", *report.Milliseconds, *view.FrameMilliseconds);
					return text;
				}
				case PlanarReflectionOrder::State::Preparing:
					return "Getting ready: it shows in a moment";
				case PlanarReflectionOrder::State::BehindMirror:
					return "Not drawn: the camera is behind it (it mirrors on the side of its green axis)";
				case PlanarReflectionOrder::State::OutsideView:
					return "Not drawn: it is not in view, and costs nothing";
				case PlanarReflectionOrder::State::TooSmall:
					return "Not drawn: too small on the screen from here";
				case PlanarReflectionOrder::State::TooFar:
					return fmt::format("Not drawn: farther away than its Max Distance ({:.4g} m)", maxDistance);
				case PlanarReflectionOrder::State::OverLimit:
					return fmt::format("Not drawn: this graphics quality draws {}, and {} in view with a higher Priority or larger on the screen. Raise "
						"its Priority to draw it instead", view.Drawn == 1 ? "one planar reflection" : fmt::format("{} planar reflections", view.Drawn),
						view.Drawn == 1 ? "another is" : "others are");
				case PlanarReflectionOrder::State::NoArea:
					return "Not drawn: its Size or its scale is zero";
				case PlanarReflectionOrder::State::Unsupported:
					return "Not drawn: this graphics card cannot cut the scene at a mirror (it has no clip distances)";
			}
			return {};
		}

		std::string DescribeCost(const View& view, float resolution)
		{
			if (!view.Report || !view.Report->Milliseconds || !view.FrameMilliseconds)
				return {};
			const float cost = *view.Report->Milliseconds;
			if (cost <= c_CostlyMilliseconds || cost <= c_CostlyShare * *view.FrameMilliseconds)
				return {};
			return fmt::format("It takes {:.0f}% of the frame's GPU time while it is in view. {}, or a shorter Max Distance, lowers that; a smaller Size hardly does",
				100.0f * cost / *view.FrameMilliseconds, resolution > 1.0f ? "Resolution 1" : "A lower Resolution, Draw Effects off");
		}

		const ViewportRenderer* FindShownRenderer(const EditorContext& context)
		{
			const EditorViewport& viewport = context.GetViewport();
			const auto shows = [&context](const ViewportRenderer* renderer, const glm::uvec2& size)
			{
				return renderer && size.x > 0 && size.y > 0 && renderer->GetStats().Rendered && renderer->GetRenderedScene().lock() == context.GetActiveScene();
			};
			if (const ViewportRenderer* renderer = viewport.FindRenderer(); shows(renderer, viewport.GetActiveView().GetSize()))
				return renderer;
			const ViewportRenderer* game = viewport.FindGameRenderer();
			return shows(game, viewport.GetGameViewSize()) ? game : nullptr;
		}

		View Look(const ViewportRenderer& renderer, Entity entity)
		{
			const SceneRendererStats& stats = renderer.GetStats();
			return { renderer.FindPlanarReflection(entity), stats.Quality, stats.PlanarReflections, renderer.GetFrameMilliseconds() };
		}

	}

	const PlanarReflectionWatch::Status& PlanarReflectionWatch::Update(EditorContext& context, Entity entity, double now)
	{
		const uint64_t editVersion = context.GetUndoStack().GetVersion();
		const bool other = entity.GetUUID() != m_Entity;
		// An edit shows sooner than the times, but not in every frame of a drag.
		const double due = editVersion == m_EditVersion ? m_Next : m_Next - 0.5 * c_RefreshSeconds;
		if (!other && now < due)
			return m_Status;
		if (other)
		{
			m_Milliseconds.reset();
			m_FrameMilliseconds.reset();
		}
		m_Entity = entity.GetUUID();
		m_EditVersion = editVersion;
		m_Next = now + c_RefreshSeconds;
		m_Status = {};
		const PlanarReflectionComponent& component = entity.GetComponent<PlanarReflectionComponent>();
		Scene& scene = *entity.GetScene();
		if (!scene.IsActiveInHierarchy(entity))
		{
			m_Status.State = "Not drawn: the entity is inactive";
			return m_Status;
		}
		if (const ViewportRenderer* renderer = PlanarReflectionStatus::FindShownRenderer(context))
		{
			PlanarReflectionStatus::View view = PlanarReflectionStatus::Look(*renderer, entity);
			const auto follow = [](std::optional<float>& shown, std::optional<float>& measured)
			{
				shown = shown && measured ? *shown + (*measured - *shown) * c_CostResponse : measured;
				measured = shown;
			};
			follow(m_FrameMilliseconds, view.FrameMilliseconds);
			if (view.Report)
				follow(m_Milliseconds, view.Report->Milliseconds);
			m_Status.QualityOff = RendererQuality::GetPlanarReflectionCount(view.Quality.PlanarReflections) == 0;
			m_Status.State = PlanarReflectionStatus::DescribeState(view, component.MaxDistance);
			m_Status.Cost = PlanarReflectionStatus::DescribeCost(view, component.Resolution);
		}
		m_Status.SurfaceReport = PlanarReflectionFit::JudgeSurface(scene, entity);
		m_Status.Surface = PlanarReflectionFit::Describe(m_Status.SurfaceReport);
		return m_Status;
	}

}
