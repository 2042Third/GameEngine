#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Core/Profiling.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <algorithm>
#include <utility>

// Planar reflections (PlanarReflectionComponent; DeveloperGuide "Planar reflections"): each plane that shows is drawn as one more
// view of the scene, by a renderer of its own, before the frame that shows it. PlanarReflectionOrder decides which planes and
// where the mirrored camera stands; the view itself is an ordinary frame with a clip plane (SceneRenderOptions::ClipPlane) that
// ends with its HDR image.

namespace Strata
{

	SceneRendererSpecification SceneRendererSpecification::ForReflection(const SceneRendererSpecification& view)
	{
		SceneRendererSpecification specification = view;
		specification.DebugName = view.DebugName + ".Mirror";
		// The picture is another frame's input: nobody picks in it, the frame that shows it resolves its samples, and mirrors in
		// mirrors end here.
		specification.EntityIDs = false;
		specification.TemporalAntiAliasing = false;
		specification.MaxPlanarReflections = 0;
		// The view it belongs to prefetches around its own camera.
		specification.PrefetchDistance = 0.0f;
		RendererQualitySettings& quality = specification.Quality;
		quality.Preset = RendererQualityPreset::Custom;
		// What a reflection can do without, seen at half the size and through a surface: finer shadows, small objects and the most
		// detailed levels.
		const bool coarseShadows = view.Quality.ShadowResolution == ShadowMapResolution::Size1024;
		quality.ShadowResolution = coarseShadows ? ShadowMapResolution::Size1024 : ShadowMapResolution::Size2048;
		quality.LocalShadowAtlasSize = std::min(quality.LocalShadowAtlasSize, 1024u);
		quality.LocalShadowMaxTile = std::min(quality.LocalShadowMaxTile, 512u);
		quality.MaxShadowedLocalLights = std::min(quality.MaxShadowedLocalLights, 4u);
		quality.ContactShadows = 0;
		quality.AmbientOcclusionQuality = AmbientOcclusionLevel::Low;
		quality.LODErrorPixels = view.Quality.LODErrorPixels * 2.0f;
		quality.MinProjectedPixels = std::max(view.Quality.MinProjectedPixels, 2.0f);
		quality.ReflectionProbeResolution = 128;
		quality.Reflections = ReflectionsQuality::Off;
		// The field of the view that shows it lights it instead (GetLentField): both then agree, and nothing is traced twice.
		quality.GlobalIllumination = GlobalIlluminationLevel::Off;
		return specification;
	}

	bool SceneRenderer::IsMirroredPass(Pass pass)
	{
		return pass == Pass::Prepass || pass == Pass::Opaque || pass == Pass::Transparent || pass == Pass::Glass;
	}

	SceneRenderer::PipelineKey SceneRenderer::GetMirroredKey(const PipelineKey& key)
	{
		PipelineKey mirrored = key;
		mirrored.Clipped = true;
		mirrored.Velocity = false; // Its frames have no motion vectors...
		mirrored.Surface = false;  // ...and trace no reflections
		if (key.PassType == Pass::Prepass)
			mirrored.AreaLights = false;
		return mirrored;
	}

	bool SceneRenderer::PrepareScenePipeline(const PipelineKey& key)
	{
		for (const auto& [cachedKey, pipeline] : m_ScenePipelines)
		{
			if (cachedKey == key)
				return true;
		}
		const auto [desc, framebuffer] = DescribeScenePipeline(key);
		return framebuffer && Renderer::GetPipelines().PrepareGraphicsPipeline(desc, framebuffer->getFramebufferInfo());
	}

	bool SceneRenderer::PrepareMirroredPipeline(const PipelineKey& key)
	{
		PipelineKey mirrored = GetMirroredKey(key);
		SceneRenderer& renderer = *m_PlanarViews.front().Renderer;
		const bool ready = renderer.PrepareScenePipeline(mirrored);
		if (!m_PlanarDecals || key.PassType != Pass::Opaque)
			return ready;
		// Decals come into this view and into its mirrors at different times.
		mirrored.Decals = !mirrored.Decals;
		return renderer.PrepareScenePipeline(mirrored) && ready;
	}

	bool SceneRenderer::EnsurePlanarViews(uint32_t count, bool decals)
	{
		// Renderers of single images need theirs in this frame. The others spread the work: one renderer a frame, its pipelines
		// compiled on workers.
		const bool atOnce = !m_Specification.SpreadLightingUpdates;
		while (m_PlanarViews.size() < count)
		{
			PlanarView view;
			view.Renderer = CreateScope<SceneRenderer>(SceneRendererSpecification::ForReflection(m_Specification));
			m_PlanarViews.push_back(std::move(view));
			if (!atOnce)
				break;
		}
		// New ones, and those whose targets a hidden view let go; a drawn one takes its plane's size (RenderPlanarView).
		for (PlanarView& view : m_PlanarViews)
		{
			if (view.Renderer->GetViewportSize().x > 0)
				continue;
			const glm::uvec2 size = PlanarReflectionOrder::GetViewSize(m_ViewportSize, m_Specification.PlanarReflectionScale);
			view.Renderer->SetViewportSize(size.x, size.y);
		}
		// The mirrored views draw what this view draws with the clipped forms of its pipelines: those its earlier frames used, and
		// from then on each new one as this view meets it (GetScenePipeline). The pipelines are every renderer's, so the first view
		// has them compiled for all.
		const bool newDecals = decals && !m_PlanarDecals;
		m_PlanarDecals = m_PlanarDecals || decals;
		if ((!m_PlanarPipelinesReady || newDecals) && !m_PlanarViews.empty())
		{
			bool ready = m_RenderCount > m_PlanarSceneRender; // Nothing is known of what a scene needs before a frame of it
			for (const auto& [key, pipeline] : m_ScenePipelines)
			{
				if (IsMirroredPass(key.PassType))
					ready = PrepareMirroredPipeline(key) && ready;
			}
			m_PlanarPipelinesReady = m_PlanarPipelinesReady || ready; // The first decal of a scene does not take its mirrors away
		}
		return m_PlanarPipelinesReady || atOnce;
	}

	void SceneRenderer::RetirePlanarViews()
	{
		m_PlanarPipelinesReady = false;
		m_PlanarReflectionsReady = false;
		m_PlanarDecals = false;
		m_PlanarSceneId = 0;
		for (PlanarView& view : m_PlanarViews)
		{
			nvrhi::EventQueryHandle done = m_Device->createEventQuery();
			if (done)
				m_Device->setEventQuery(done, nvrhi::CommandQueue::Graphics);
			m_RetiredPlanarViews.push_back({ std::move(view.Renderer), std::move(done) });
		}
		m_PlanarViews.clear();
	}

	void SceneRenderer::ReleaseRetiredPlanarViews()
	{
		for (size_t index = 0; index < m_RetiredPlanarViews.size();)
		{
			RetiredPlanarView& retired = m_RetiredPlanarViews[index];
			if (retired.Done && !m_Device->pollEventQuery(retired.Done))
			{
				index++;
				continue;
			}
			// Without a query the destructor waits for the device, as any renderer's does.
			retired.Renderer->m_SubmittedWorkDone = retired.Done != nullptr;
			m_RetiredPlanarViews.erase(m_RetiredPlanarViews.begin() + static_cast<std::ptrdiff_t>(index));
		}
	}

	SceneRenderer::PlanarView* SceneRenderer::AssignPlanarView(entt::entity entity, std::span<const entt::entity> shown)
	{
		for (PlanarView& view : m_PlanarViews)
		{
			if (view.Entity == entity)
				return &view;
		}
		for (PlanarView& view : m_PlanarViews)
		{
			// A plane keeps its view while nothing else needs it, so that one that comes back finds its shadows and history.
			if (view.Entity != entt::null && std::find(shown.begin(), shown.end(), view.Entity) != shown.end())
				continue;
			view.Entity = entity;
			// Another plane's view is a camera cut.
			view.Renderer->m_HasPreviousCamera = false;
			return &view;
		}
		return nullptr;
	}

	bool SceneRenderer::RenderPlanarView(PlanarView& planarView, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options,
		const PlanarReflectionComponent& component, const std::optional<LentField>& field, PlanarReflection& reflection)
	{
		SceneRenderer& renderer = *planarView.Renderer;
		reflection.Size = PlanarReflectionOrder::GetViewSize(m_ViewportSize, m_Specification.PlanarReflectionScale * component.Resolution);
		renderer.SetViewportSize(reflection.Size.x, reflection.Size.y);
		renderer.SetQuality(SceneRendererSpecification::ForReflection(m_Specification).Quality);

		const PlanarReflectionOrder::MirroredCamera mirrored = PlanarReflectionOrder::MirrorCamera(reflection.Plane, camera.View, camera.Projection,
			glm::dvec3(camera.Position));
		reflection.Camera = camera;
		reflection.Camera.View = mirrored.View;
		reflection.Camera.Projection = mirrored.Projection;
		reflection.Camera.Position = mirrored.Position;

		SceneRenderOptions mirroredOptions;
		mirroredOptions.HDROutput = true;
		mirroredOptions.PreExposure = m_PreExposure;
		mirroredOptions.PreviewEnvironment = options.PreviewEnvironment;
		mirroredOptions.PreviewWhatIsMissing = options.PreviewWhatIsMissing;
		mirroredOptions.ExcludeProxyBits = options.ExcludeProxyBits;
		mirroredOptions.RequireProxyBits = options.RequireProxyBits;
		mirroredOptions.ReflectionProbeCaptures = options.ReflectionProbeCaptures;
		mirroredOptions.AdaptationSeconds = options.AdaptationSeconds;
		mirroredOptions.DrawEffects = options.DrawEffects && component.DrawEffects;
		mirroredOptions.ClipPlane = SceneClipPlane { .Point = reflection.Plane.Center + glm::dvec3(reflection.Plane.Normal) * PlanarReflectionOrder::GetClipOffset(reflection.Plane),
			.Normal = reflection.Plane.Normal };
		renderer.m_LentField = field;
		const bool rendered = renderer.Render(scene, reflection.Camera, nullptr, mirroredOptions);
		renderer.m_LentField.reset();
		if (!rendered)
			return false;
		reflection.Color = renderer.GetHDRTexture();
		reflection.Depth = renderer.GetDepthTexture();
		m_PlanarPendingAssets += renderer.GetStats().PendingAssets;
		return true;
	}

	void SceneRenderer::RenderPlanarReflections(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options)
	{
		m_PlanarReflections.clear();
		m_PlanarPendingAssets = 0;
		ReleaseRetiredPlanarViews();
		// Probe captures show the scene without its mirrors, whose pictures belong to one camera; the views that replace the lit image
		// have no use for them.
		const uint32_t limit = std::min(m_Specification.MaxPlanarReflections, SceneRendererSpecification::c_MaxPlanarReflections);
		if (limit == 0)
		{
			RetirePlanarViews();
			return;
		}
		if (options.ProbeCapture || IsLightingValueView(options.LightingView))
			return;
		ST_PROFILE_FUNCTION();

		// Every plane of the scene, and whether it would show.
		const bool supported = Renderer::GetGraphicsDevice().GetInfo().SupportsClipDistance;
		PlanarReflectionOrder::View view;
		view.Position = glm::dvec3(camera.Position);
		view.RelativeView = GetRelativeView(camera);
		view.Projection = camera.Projection;
		view.Orthographic = camera.Orthographic;
		std::vector<const PlanarReflectionComponent*> components;
		std::vector<PlanarReflectionOrder::Rank> ranks;
		std::vector<uint32_t> ranked; // The entries of m_PlanarReflections the ranks belong to
		for (auto [entity, component, world] : scene.GetRegistry().view<PlanarReflectionComponent, WorldTransformComponent>().each())
		{
			if (!world.ActiveInHierarchy)
				continue;
			const glm::mat4* drawn = scene.FindDrawnTransform(entity);
			PlanarReflection reflection;
			reflection.Entity = entity;
			if (!supported)
			{
				reflection.State = PlanarReflectionOrder::State::Unsupported;
			}
			else if (!PlanarReflectionOrder::MakePlane(drawn ? *drawn : world.Matrix, component.Size, reflection.Plane))
			{
				reflection.State = PlanarReflectionOrder::State::NoArea;
			}
			else
			{
				const bool held = std::any_of(m_PlanarViews.begin(), m_PlanarViews.end(), [this, entity = entity](const PlanarView& planarView)
				{
					return planarView.Entity == entity && planarView.DrawnRender == m_RenderCount && m_RenderCount > 0;
				});
				const PlanarReflectionOrder::Visibility visibility = PlanarReflectionOrder::Evaluate(reflection.Plane, view, component.MaxDistance, held);
				reflection.State = visibility.Result;
				reflection.Coverage = visibility.Coverage;
				reflection.Fade = visibility.Fade;
				reflection.Distance = visibility.Distance;
				if (visibility.Result == PlanarReflectionOrder::State::Drawn)
				{
					ranks.push_back({ component.Priority, visibility.Coverage, static_cast<uint32_t>(entity), held });
					ranked.push_back(static_cast<uint32_t>(m_PlanarReflections.size()));
				}
			}
			m_PlanarReflections.push_back(reflection);
			components.push_back(&component);
		}
		if (m_PlanarReflections.empty() || !supported)
		{
			RetirePlanarViews();
			return;
		}

		// Another scene draws with pipelines this renderer has not met: its planes wait for a frame of it.
		if (m_PlanarSceneId != renderScene.GetId())
		{
			m_PlanarSceneId = renderScene.GetId();
			m_PlanarSceneRender = m_RenderCount;
			m_PlanarPipelinesReady = false;
			m_PlanarReflectionsReady = false;
		}
		// The renderers and their pipelines are made while no plane shows yet.
		const uint32_t wanted = std::min(limit, static_cast<uint32_t>(m_PlanarReflections.size()));
		const bool ready = EnsurePlanarViews(wanted, renderScene.GetDecals().GetCount() > 0);
		const std::vector<uint32_t> selected = PlanarReflectionOrder::Select(ranks, limit);
		std::vector<entt::entity> shown;
		for (const uint32_t rank : selected)
			shown.push_back(m_PlanarReflections[ranked[rank]].Entity);
		for (const uint32_t index : ranked)
		{
			if (std::find(shown.begin(), shown.end(), m_PlanarReflections[index].Entity) == shown.end())
				m_PlanarReflections[index].State = PlanarReflectionOrder::State::OverLimit;
		}
		if (!ready)
		{
			for (const uint32_t rank : selected)
				m_PlanarReflections[ranked[rank]].State = PlanarReflectionOrder::State::Preparing;
			return;
		}

		const std::optional<LentField> field = GetLentField();
		for (const uint32_t rank : selected)
		{
			PlanarReflection& reflection = m_PlanarReflections[ranked[rank]];
			PlanarView* planarView = AssignPlanarView(reflection.Entity, shown);
			// Without a view its renderer comes in one of the next frames; what fails is reported by the mirrored renderer, and the
			// plane shows what it would without one.
			if (!planarView || !RenderPlanarView(*planarView, scene, camera, options, *components[ranked[rank]], field, reflection))
			{
				reflection.State = PlanarReflectionOrder::State::Preparing;
				continue;
			}
			planarView->DrawnRender = m_RenderCount + 1;
			m_Stats.PlanarReflections++;
		}

		// A view's first frame allocates what it draws with and computes the sky's light: drawn once, unseen, before its plane shows.
		m_PlanarReflectionsReady = m_PlanarViews.size() >= wanted;
		for (PlanarView& planarView : m_PlanarViews)
		{
			if (planarView.Renderer->GetRenderCount() > 0)
				continue;
			m_PlanarReflectionsReady = false;
			if (planarView.Entity != entt::null || !m_Specification.SpreadLightingUpdates)
				continue;
			for (size_t index = 0; index < m_PlanarReflections.size(); index++)
			{
				PlanarReflection unseen = m_PlanarReflections[index];
				const bool assigned = std::any_of(m_PlanarViews.begin(), m_PlanarViews.end(), [&unseen](const PlanarView& other) { return other.Entity == unseen.Entity; });
				if (assigned || unseen.State == PlanarReflectionOrder::State::NoArea)
					continue;
				planarView.Entity = unseen.Entity;
				RenderPlanarView(planarView, scene, camera, options, *components[index], field, unseen);
				break;
			}
			break; // One a frame
		}
		// The mirrored renderers may have brought the scene's GPU copy further; this frame draws with it as it is now.
		m_SceneGPU = &Renderer::GetRenderSceneGPUs().Get(renderScene);
	}

}
