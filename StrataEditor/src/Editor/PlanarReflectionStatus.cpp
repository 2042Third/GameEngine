#include "Editor/PlanarReflectionStatus.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/UndoStack.h"

#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <chrono>
#include <utility>

namespace Strata
{

	namespace PlanarReflectionStatus
	{

		std::string DescribeState(const View& view, float maxDistance)
		{
			if (RendererQuality::GetPlanarReflectionCount(view.Quality.PlanarReflections) == 0)
				return "Not drawn: planar reflections are off in this graphics quality";
			if (!view.Shows)
				return "Not drawn in this debug view";
			constexpr const char* c_Preparing = "Getting ready: it shows in a moment";
			if (!view.Report)
				return c_Preparing;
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
					return c_Preparing;
				case PlanarReflectionOrder::State::BehindMirror:
					return "Not drawn: the camera is behind it (it mirrors on the side of its green axis)";
				case PlanarReflectionOrder::State::OutsideView:
					return "Not drawn: it is not in view, and costs nothing";
				case PlanarReflectionOrder::State::TooSmall:
					return "Not drawn: too small on the screen from here";
				case PlanarReflectionOrder::State::TooFar:
					return fmt::format("Not drawn: farther away than its Max Distance ({:.4g} m)", maxDistance);
				case PlanarReflectionOrder::State::OverLimit:
				{
					const uint32_t count = RendererQuality::GetPlanarReflectionCount(view.Quality.PlanarReflections);
					return fmt::format("Not drawn: this graphics quality draws {}, and {} in view with a higher Priority or larger on the screen. Raise its "
						"Priority to draw it instead{}", count == 1 ? "one planar reflection" : fmt::format("{} planar reflections", count),
						count == 1 ? "another is" : "others are",
						count < SceneRendererSpecification::c_MaxPlanarReflections ? ", or draw more of them: Graphics Quality's Planar reflections, with Custom" : "");
				}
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

		Entity FindOfSurface(Entity surface)
		{
			if (!surface || !surface.HasComponent<MeshRendererComponent>() || surface.HasComponent<PlanarReflectionComponent>())
				return {};
			for (const Entity child : surface.GetChildren())
			{
				if (child.HasComponent<PlanarReflectionComponent>())
					return child;
			}
			return {};
		}

		std::string DescribeTooMany(const Scene& scene, const RendererQualitySettings& quality)
		{
			const uint32_t shown = RendererQuality::GetPlanarReflectionCount(quality.PlanarReflections);
			const size_t count = scene.GetRegistry().view<const PlanarReflectionComponent>().size();
			if (count <= shown)
				return {};
			if (shown == 0)
				return "This graphics quality draws no mirrors and planar reflections: they show the blurred light of the room instead";
			return fmt::format("The scene has {} mirrors and planar reflections, and this graphics quality draws {} at once. While more are in view, the others show the "
				"blurred light of the room: those with the highest Priority, then the largest on the screen, are drawn", count, shown == 1 ? "one" : std::to_string(shown));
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
			return { renderer.ShowsPlanarReflections(), renderer.FindPlanarReflection(entity), stats.Quality, renderer.GetFrameMilliseconds() };
		}

	}

	void PlanarReflectionWatch::Judge(Scene& scene, Entity entity, bool anew, bool edited, double now)
	{
		const PlanarReflectionComponent& component = entity.GetComponent<PlanarReflectionComponent>();
		const Judged state { SceneQuery::GetState(scene), scene.GetWorldTransform(entity), component.Size, component.Thickness, component.MaxRoughness };
		if (!anew && m_JudgedState == state)
			return;
		if (!anew && now < m_JudgedAt + m_JudgingSeconds / (edited ? c_EditJudgingShare : c_JudgingShare))
			return;
		const auto start = std::chrono::steady_clock::now();
		m_Status.SurfaceReport = PlanarReflectionFit::JudgeSurface(scene, entity);
		m_JudgingSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		m_JudgedAt = now;
		m_JudgedState = state;
		m_Judged++;
	}

	const PlanarReflectionWatch::Status& PlanarReflectionWatch::Update(EditorContext& context, Entity entity, double now)
	{
		const uint64_t editVersion = context.GetUndoStack().GetVersion();
		const bool other = entity.GetUUID() != m_Entity || m_Scene.lock() != context.GetActiveScene();
		// An edit shows sooner than the times, but not in every frame of a drag.
		const bool edited = editVersion != m_EditVersion;
		if (!other && now < (edited ? m_Next - 0.5 * c_RefreshSeconds : m_Next))
			return m_Status;
		if (other)
		{
			m_Status = {};
			m_Milliseconds.reset();
			m_FrameMilliseconds.reset();
		}
		m_Scene = context.GetActiveScene();
		m_Entity = entity.GetUUID();
		m_EditVersion = editVersion;
		m_Next = now + c_RefreshSeconds;
		Status status;
		status.SurfaceReport = m_Status.SurfaceReport;
		m_Status = std::move(status);
		const PlanarReflectionComponent& component = entity.GetComponent<PlanarReflectionComponent>();
		Scene& scene = *entity.GetScene();
		if (!scene.IsActiveInHierarchy(entity))
		{
			m_Status.State = "Not drawn: the entity is inactive";
			m_Status.SurfaceReport = {};
			m_JudgedState.reset();
			return m_Status;
		}
		Judge(scene, entity, other || !m_JudgedState, edited, now);
		m_Status.Surface = PlanarReflectionFit::Describe(m_Status.SurfaceReport);
		m_Status.Hint = PlanarReflectionFit::DescribeEdge(m_Status.SurfaceReport);
		const bool single = m_Status.SurfaceReport.SingleMaterial && !m_Status.SurfaceReport.Rippling; // Water stays water
		m_Status.OfferMirror = single && m_Status.SurfaceReport.Problem == PlanarReflectionFit::SurfaceProblem::TooRough;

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
			m_Status.OfferQuality = RendererQuality::GetPlanarReflectionCount(view.Quality.PlanarReflections) == 0;
			m_Status.State = PlanarReflectionStatus::DescribeState(view, component.MaxDistance);
			m_Status.Cost = PlanarReflectionStatus::DescribeCost(view, component.Resolution);
			// What a next frame may answer is asked again then.
			if (view.Shows && (!view.Report || view.Report->State == PlanarReflectionOrder::State::Preparing))
				m_Next = now;
			if (view.Report && view.Report->State == PlanarReflectionOrder::State::OverLimit)
				m_Status.OfferQuality = true;
			PlanarReflectionOrder::Plane plane;
			if (view.Report && view.Report->State == PlanarReflectionOrder::State::Drawn && PlanarReflectionOrder::MakePlane(scene.GetWorldTransform(entity), component.Size, plane))
			{
				const glm::vec3 toEye = glm::vec3(glm::dvec3(renderer->GetViewPosition()) - plane.Center);
				const float distance = glm::length(toEye);
				const std::string faint = distance > 0.0f ? PlanarReflectionFit::DescribeFaint(m_Status.SurfaceReport, glm::dot(toEye, plane.Normal) / distance) : std::string();
				if (!faint.empty())
				{
					m_Status.Hint += (m_Status.Hint.empty() ? "" : ". ") + faint;
					m_Status.OfferMirror = single;
				}
			}
		}
		return m_Status;
	}

}
