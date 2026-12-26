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
#include <cmath>
#include <utility>

// Planar reflections (PlanarReflectionComponent; DeveloperGuide "Planar reflections"): each plane that shows is drawn as one more
// view of the scene, by a renderer of its own, before the frame that shows it. PlanarReflectionOrder decides which planes and
// where the mirrored camera stands; the view itself is an ordinary frame with a clip plane (SceneRenderOptions::ClipPlane) that
// ends with its HDR image.

namespace Strata
{

	uint32_t SceneRendererSpecification::GetPlanarReflectionLimit() const
	{
		return std::min({ MaxPlanarReflections, c_MaxPlanarReflections, RendererQuality::GetPlanarReflectionCount(Quality.PlanarReflections) });
	}

	float SceneRendererSpecification::GetPlanarReflectionScale() const
	{
		return PlanarReflectionScale > 0.0f ? PlanarReflectionScale : RendererQuality::GetPlanarReflectionScale(Quality.PlanarReflections);
	}

	SceneRendererSpecification SceneRendererSpecification::ForReflection(const SceneRendererSpecification& view)
	{
		SceneRendererSpecification specification = view;
		specification.DebugName = view.DebugName + ".Mirror";
		// The picture is another frame's input: it ends as an HDR image, nobody picks in it, and mirrors in mirrors end here. Its
		// samples are resolved by the frame that shows it, whose jitter it takes (SceneRenderer::LentView).
		specification.HDROutputOnly = true;
		specification.EntityIDs = false;
		specification.TemporalAntiAliasing = false;
		specification.MaxPlanarReflections = 0;
		// The view it belongs to prefetches around its own camera.
		specification.PrefetchDistance = 0.0f;
		specification.Quality = GetReflectionQuality(view.Quality, view.GetPlanarReflectionScale());
		return specification;
	}

	RendererQualitySettings SceneRendererSpecification::GetReflectionQuality(const RendererQualitySettings& view, float scale)
	{
		RendererQualitySettings quality = view;
		quality.Preset = RendererQualityPreset::Custom;
		// What a reflection can do without, seen at half the size and through a surface: finer shadows, small objects and the most
		// detailed levels.
		const bool coarseShadows = view.ShadowResolution == ShadowMapResolution::Size1024;
		quality.ShadowResolution = coarseShadows ? ShadowMapResolution::Size1024 : ShadowMapResolution::Size2048;
		// Every light the view gives a shadow keeps it: one without would shine through walls, into a room it is not in. An atlas of
		// 1024 holds 56 of the smallest tiles, enough for Low's lights; one of 2048 holds 224 (37 point lights or 224 spot lights).
		constexpr uint32_t c_SmallAtlasLights = 9;
		quality.LocalShadowAtlasSize = std::min(view.LocalShadowAtlasSize, view.MaxShadowedLocalLights <= c_SmallAtlasLights ? 1024u : 2048u);
		quality.LocalShadowMaxTile = std::min(view.LocalShadowMaxTile, 512u);
		quality.ContactShadows = 0;
		quality.AmbientOcclusionQuality = AmbientOcclusionLevel::Low;
		// Twice the view's error, and nothing under two of its pixels, both in the picture's own pixels: a half-size picture's are twice
		// as large already.
		const float detail = std::isfinite(scale) ? std::clamp(scale * 2.0f, 1.0f, 2.0f) : 1.0f;
		quality.LODErrorPixels = view.LODErrorPixels * detail;
		quality.MinProjectedPixels = std::max(view.MinProjectedPixels, detail);
		quality.ReflectionProbeResolution = 128;
		quality.Reflections = ReflectionsQuality::Off;
		// The field of the view that shows it lights it instead (GetLentField): both then agree, and nothing is traced twice.
		quality.GlobalIllumination = GlobalIlluminationLevel::Off;
		return quality;
	}

	bool SceneRenderer::IsMirroredPass(Pass pass)
	{
		return pass == Pass::Prepass || pass == Pass::Opaque || pass == Pass::Transparent || pass == Pass::Glass;
	}

	SceneRenderer::PipelineKey SceneRenderer::GetMirroredKey(const PipelineKey& key)
	{
		PipelineKey mirrored = key;
		mirrored.Clipped = true;
		mirrored.Surface = false; // It traces no reflections; motion vectors it has when the view has (LentView::Motion)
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
		nvrhi::IFramebuffer* framebuffer = GetScenePassFramebuffer(key);
		return framebuffer && Renderer::GetPipelines().PrepareGraphicsPipeline(DescribeScenePipeline(key), framebuffer->getFramebufferInfo());
	}

	bool SceneRenderer::PrepareMirroredPipeline(const PipelineKey& key)
	{
		if (key.Velocity && !m_MotionFrame)
			return true; // Of frames with motion vectors: this one's mirrored views draw without, and may have no targets for them
		PipelineKey mirrored = GetMirroredKey(key);
		mirrored.Ripples = NeedsRipples(mirrored); // Of the same scene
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
		// Renderers of single images need theirs in this frame. The others spread the work: a renderer in one frame, its targets in the
		// next, its first picture in the one after, its pipelines compiled on workers.
		const bool atOnce = !m_Specification.SpreadLightingUpdates;
		const SceneRenderer* made = nullptr;
		while (m_PlanarViews.size() < count)
		{
			PlanarView view;
			view.Renderer = CreateScope<SceneRenderer>(SceneRendererSpecification::ForReflection(m_Specification));
			m_PlanarViews.push_back(std::move(view));
			if (!atOnce)
			{
				made = m_PlanarViews.back().Renderer.get();
				break;
			}
		}
		// New ones, and those whose targets a hidden view let go; a drawn one takes its plane's size (RenderPlanarView).
		for (PlanarView& view : m_PlanarViews)
		{
			if (view.Renderer->GetViewportSize().x > 0 || view.Renderer.get() == made)
				continue;
			const glm::uvec2 size = PlanarReflectionOrder::GetViewSize(m_ViewportSize, m_Specification.GetPlanarReflectionScale());
			view.Renderer->SetViewportSize(size.x, size.y);
			if (!atOnce && view.Renderer->GetRenderCount() == 0)
			{
				view.MadeRender = m_RenderCount + 1;
				// Its first picture would make its shadows' targets, its largest; one that could not be made is reported there. Those of a
				// kind of light this view does not shadow wait until it does.
				if (m_ShadowMaps[0])
					view.Renderer->EnsureShadowMap();
				if (m_LocalShadowAtlas)
					view.Renderer->EnsureLocalShadowAtlas();
			}
		}
		// What its pipelines with motion vectors draw into; a failure is reported by the view that draws without.
		if (m_MotionFrame)
		{
			for (PlanarView& view : m_PlanarViews)
			{
				if (view.Renderer->GetViewportSize().x > 0)
					view.Renderer->EnsureMotionTargets();
			}
		}
		// The mirrored views draw what this view draws with the clipped forms of its pipelines: those its earlier frames used, and
		// from then on each new one as this view meets it (GetScenePipeline). The pipelines are every renderer's, so the first view
		// has them compiled for all.
		bool& pipelinesReady = m_PlanarPipelinesReady[m_MotionFrame ? 1 : 0];
		const bool newDecals = decals && !m_PlanarDecals;
		m_PlanarDecals = m_PlanarDecals || decals;
		if ((!pipelinesReady || newDecals) && !m_PlanarViews.empty())
		{
			bool ready = m_RenderCount > *m_PlanarFormRenders[m_MotionFrame ? 1 : 0];
			for (const auto& [key, pipeline] : m_ScenePipelines)
			{
				if (IsMirroredPass(key.PassType))
					ready = PrepareMirroredPipeline(key) && ready;
			}
			pipelinesReady = pipelinesReady || ready; // The first decal of a scene does not take its mirrors away
		}
		return pipelinesReady || atOnce;
	}

	bool SceneRenderer::CanDrawPlanarView(const PlanarView& view) const
	{
		return view.Renderer->GetViewportSize().x > 0 && view.MadeRender != m_RenderCount + 1;
	}

	void SceneRenderer::RetirePlanarViews(size_t kept)
	{
		if (kept == 0)
		{
			m_PlanarPipelinesReady = {};
			m_PlanarDecals = false;
			m_PlanarSceneId = 0;
			if (m_PlanarSurfaceTexture)
			{
				std::vector<nvrhi::ResourceHandle> released;
				ReleasePlanarSurfaces(released);
				Renderer::ReleaseDeferred(std::move(released));
			}
		}
		while (m_PlanarViews.size() > kept)
		{
			nvrhi::EventQueryHandle done = m_Device->createEventQuery();
			if (done)
				m_Device->setEventQuery(done, nvrhi::CommandQueue::Graphics);
			PlanarView& view = m_PlanarViews.back();
			std::vector<nvrhi::ResourceHandle> released(view.LevelSets.begin(), view.LevelSets.end());
			released.insert(released.end(), { view.Blurred.Get(), view.Nearness.Get() });
			Renderer::ReleaseDeferred(std::move(released));
			m_RetiredPlanarViews.push_back({ std::move(view.Renderer), std::move(done) });
			m_PlanarViews.pop_back();
		}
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

	SceneRenderer::PlanarView* SceneRenderer::AssignPlanarView(entt::entity entity, const glm::uvec2& size, std::span<const entt::entity> shown)
	{
		PlanarView* free = nullptr;
		for (PlanarView& view : m_PlanarViews)
		{
			if (!CanDrawPlanarView(view))
				continue;
			if (view.Entity == entity)
				return &view;
			// A plane keeps its view while nothing else needs it, so that one that comes back finds its shadows and history. Of those
			// nothing needs, one of the right size makes no new targets, and one no plane had takes nothing away.
			if (view.Entity != entt::null && std::find(shown.begin(), shown.end(), view.Entity) != shown.end())
				continue;
			const auto rank = [&size](const PlanarView& other) { return (other.Renderer->GetViewportSize() == size ? 2 : 0) + (other.Entity == entt::null ? 1 : 0); };
			if (!free || rank(view) > rank(*free))
				free = &view;
		}
		if (free)
		{
			free->Entity = entity;
			free->DrawnRender = 0;
			// Another plane's view is a camera cut.
			free->Renderer->m_HasPreviousCamera = false;
		}
		return free;
	}

	SceneRenderer* SceneRenderer::FindPlanarRenderer(entt::entity plane)
	{
		for (const PlanarView& view : m_PlanarViews)
		{
			if (view.Entity == plane && m_RenderCount > 0 && view.DrawnRender == m_RenderCount)
				return view.Renderer.get();
		}
		return nullptr;
	}

	SceneRenderer::LentView SceneRenderer::GetLentView() const
	{
		LentView lent;
		lent.Mirrored = true;
		lent.Field = GetLentField();
		if (m_SceneGoesOn)
			lent.Environment = m_Environment;
		lent.Temporal = m_TemporalFrame;
		lent.Jitter = m_TemporalFrame ? glm::vec2(-m_Stats.Jitter.x, m_Stats.Jitter.y) : glm::vec2(0.0f); // The picture is turned left to right
		lent.NoiseTurn = m_NoiseTurn;
		lent.Motion = m_MotionFrame;
		if (m_MotionFrame && m_Stats.MotionHistory && !m_GrownPreviousInstances && !m_GrownPreviousPalette)
		{
			// Buffers that grew in this frame take their contents over only when the view draws: that frame has no motion.
			lent.MotionHistory = true;
			lent.PreviousInstances = m_PreviousInstances;
			lent.PreviousPalette = m_PreviousPalette;
		}
		return lent;
	}

	bool SceneRenderer::BorrowEnvironment(bool atmosphere)
	{
		const Ref<const EnvironmentMaps>& lent = m_Lent.Environment;
		if (lent && (atmosphere ? lent->Atmosphere.has_value() : lent->Procedural.has_value()))
		{
			m_Environment = lent;
			m_EnvironmentBorrowed = true;
			return true;
		}
		if (m_EnvironmentBorrowed)
			m_Environment = nullptr;
		m_EnvironmentBorrowed = false;
		return false;
	}

	bool SceneRenderer::RenderPlanarView(PlanarView& planarView, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options,
		const PlanarReflectionComponent& component, const LentView& lent, PlanarReflection& reflection)
	{
		SceneRenderer& renderer = *planarView.Renderer;
		const float scale = m_Specification.GetPlanarReflectionScale() * component.Resolution;
		reflection.Size = PlanarReflectionOrder::GetViewSize(m_ViewportSize, scale);
		renderer.SetViewportSize(reflection.Size.x, reflection.Size.y);
		renderer.SetQuality(SceneRendererSpecification::GetReflectionQuality(m_Specification.Quality, scale));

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
		mirroredOptions.LightSources = false;
		mirroredOptions.ClipPlane = SceneClipPlane { .Point = reflection.Plane.Center + glm::dvec3(reflection.Plane.Normal) * PlanarReflectionOrder::GetClipOffset(reflection.Plane),
			.Normal = reflection.Plane.Normal };
		// A view of light shows the light in the mirror too; the luminance is measured over the finished image.
		if (options.LightingView != SceneLightingView::Luminance)
			mirroredOptions.LightingView = options.LightingView;
		renderer.m_Lent = lent;
		renderer.m_Lent.MotionHistory = lent.MotionHistory && planarView.DrawnRender != 0 && planarView.DrawnRender == m_RenderCount;
		const bool rendered = renderer.Render(scene, reflection.Camera, nullptr, mirroredOptions);
		renderer.m_Lent = {};
		if (!rendered)
			return false;
		reflection.Jitter = lent.Jitter;
		reflection.Color = renderer.GetHDRTexture();
		reflection.Depth = renderer.GetDepthTexture();
		if (EnsurePictureLevels(planarView, reflection))
		{
			reflection.Blurred = planarView.Blurred;
			reflection.Nearness = planarView.Nearness;
			// As many as the widest lobe reads that takes the plane's reflection (Effects/PlanarSurfaces.comp's GetSpread, of the sky).
			const float roughness = std::isfinite(component.MaxRoughness) ? std::clamp(component.MaxRoughness, 0.0f, 1.0f) : 1.0f;
			const float texels = 2.0f * roughness * roughness * 0.5f * std::abs(camera.Projection[1][1]) * static_cast<float>(reflection.Size.y);
			constexpr float c_WidestTap = 2.0f;
			const float levels = std::ceil(std::log2(std::max(c_WidestTap * texels, 2.0f)));
			reflection.BlurredLevels = std::min(static_cast<uint32_t>(levels), planarView.Blurred->getDesc().mipLevels);
		}
		reflection.Motion = renderer.GetStats().MotionHistory ? renderer.m_VelocityTexture.Get() : nullptr;
		reflection.PreviousPlane = planarView.Plane;
		planarView.Plane = reflection.Plane;
		m_PlanarPendingAssets += renderer.GetStats().PendingAssets;
		return true;
	}

	bool SceneRenderer::GatherPlanarReflections(Scene& scene, const SceneCamera& camera, bool supported)
	{
		PlanarScratch& scratch = m_PlanarScratch;
		scratch.Candidates.clear();
		scratch.Ranks.clear();
		scratch.Ranked.clear();
		PlanarReflectionOrder::View view;
		view.Position = glm::dvec3(camera.Position);
		view.RelativeView = GetRelativeView(camera);
		view.Projection = camera.Projection;
		view.Orthographic = camera.Orthographic;
		bool any = false;
		for (auto [entity, component, world] : scene.GetRegistry().view<PlanarReflectionComponent, WorldTransformComponent>().each())
		{
			any = true;
			if (!world.ActiveInHierarchy)
				continue;
			const glm::mat4* drawn = scene.FindDrawnTransform(entity);
			PlanarReflection reflection;
			reflection.Entity = entity;
			PlanarCandidate candidate { &component, false };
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
				const bool held = FindPlanarRenderer(entity) != nullptr;
				const PlanarReflectionOrder::Visibility visibility = PlanarReflectionOrder::Evaluate(reflection.Plane, view, component.MaxDistance, held);
				reflection.State = visibility.Result;
				reflection.Coverage = visibility.Coverage;
				reflection.Fade = visibility.Fade;
				reflection.Distance = visibility.Distance;
				candidate.Whole = visibility.Whole;
				if (visibility.Result == PlanarReflectionOrder::State::Drawn)
				{
					scratch.Ranks.push_back({ component.Priority, visibility.Coverage, static_cast<uint32_t>(entity), held });
					scratch.Ranked.push_back(static_cast<uint32_t>(m_PlanarReflections.size()));
				}
			}
			m_PlanarReflections.push_back(reflection);
			scratch.Candidates.push_back(candidate);
		}
		return any;
	}

	// The lighting views a mirror shows with the image: those of light, and the lit image under its luminance. A picture of anything
	// else would lie as light over values.
	bool SceneRenderer::ShowsPlanarReflections(SceneLightingView view)
	{
		switch (view)
		{
			case SceneLightingView::None:
			case SceneLightingView::Lighting:
			case SceneLightingView::Indirect:
			case SceneLightingView::Luminance:
			case SceneLightingView::Specular:
			case SceneLightingView::Diffuse:
				return true;
			case SceneLightingView::AmbientOcclusion:
			case SceneLightingView::Albedo:
			case SceneLightingView::Voxels:
			case SceneLightingView::GlobalIllumination:
			case SceneLightingView::OpenShare:
			case SceneLightingView::Probes:
			case SceneLightingView::Clusters:
				return false;
		}
		return false;
	}

	void SceneRenderer::RenderPlanarReflections(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options,
		bool cameraCut)
	{
		m_PlanarReflections.clear();
		m_PlanarSurfaces.Counts.x = 0;
		m_PlanarPendingAssets = 0;
		ReleaseRetiredPlanarViews();
		DrawPlanarReflections(scene, renderScene, camera, options, cameraCut);

		// The planes this frame shows without their reflections: those a later frame gives one take it in over time. One the screen's
		// edge has only begun to show is no such plane, however little of it there is.
		m_PlanarWaiting.clear();
		for (size_t index = 0; index < m_PlanarReflections.size(); index++)
		{
			const PlanarReflectionOrder::State state = m_PlanarReflections[index].State;
			if (state == PlanarReflectionOrder::State::Preparing || state == PlanarReflectionOrder::State::OverLimit
				|| (state == PlanarReflectionOrder::State::TooSmall && m_PlanarScratch.Candidates[index].Whole))
				m_PlanarWaiting.push_back(m_PlanarReflections[index].Entity);
		}
		m_PlanarFrame = m_PlanarSurfaces.Counts.x > 0;
		m_Stats.PlanarViews = static_cast<uint32_t>(m_PlanarViews.size());
		m_Stats.RetiredPlanarViews = static_cast<uint32_t>(m_RetiredPlanarViews.size());
	}

	void SceneRenderer::DrawPlanarReflections(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options,
		bool cameraCut)
	{
		const uint32_t limit = options.PlanarReflections ? m_Specification.GetPlanarReflectionLimit() : 0;
		if (limit == 0)
		{
			RetirePlanarViews();
			m_PlanarReflectionsReady = true;
			return;
		}
		// Probe captures show the scene without its mirrors, whose pictures belong to one camera; the views that replace the lit image
		// have no use for them.
		if (options.ProbeCapture || !ShowsPlanarReflections(options.LightingView))
			return;
		ST_PROFILE_FUNCTION();

		// Every plane of the scene, and whether it would show. The views go with the last plane: one that is only inactive comes back.
		const bool supported = Renderer::GetGraphicsDevice().GetInfo().SupportsClipDistance;
		if (!GatherPlanarReflections(scene, camera, supported) || !supported)
		{
			RetirePlanarViews();
			m_PlanarReflectionsReady = true;
			return;
		}
		RetirePlanarViews(limit);

		// Another scene draws with pipelines this renderer has not met: its planes wait for a frame of it. A clone of the scene drawn
		// before (entering Play) goes on with what that had.
		if (m_PlanarSceneId != renderScene.GetId())
		{
			if (m_PlanarSceneId == 0 || renderScene.GetCloneSource() != m_PlanarSceneId)
			{
				m_PlanarFormRenders = {};
				m_PlanarPipelinesReady = {};
				m_PlanarSurfaceForms = SurfaceForms::None;
				for (PlanarView& view : m_PlanarViews)
				{
					view.Entity = entt::null;
					view.DrawnRender = 0;
				}
			}
			m_PlanarSceneId = renderScene.GetId();
		}
		if (std::optional<uint64_t>& first = m_PlanarFormRenders[m_MotionFrame ? 1 : 0]; !first)
			first = m_RenderCount;
		// The renderers and their pipelines are made while no plane shows yet. A plane without an area needs none.
		const auto drawable = static_cast<uint32_t>(std::count_if(m_PlanarReflections.begin(), m_PlanarReflections.end(),
			[](const PlanarReflection& reflection) { return reflection.State != PlanarReflectionOrder::State::NoArea; }));
		const uint32_t wanted = std::min(limit, drawable);
		if (wanted == 0)
		{
			m_PlanarReflectionsReady = true;
			return;
		}
		const bool viewsReady = EnsurePlanarViews(wanted, renderScene.GetDecals().GetCount() > 0);
		const bool ready = PreparePlanarSurfaces(!m_Specification.SpreadLightingUpdates) && viewsReady;
		PlanarScratch& scratch = m_PlanarScratch;
		PlanarReflectionOrder::Select(scratch.Ranks, static_cast<uint32_t>(scratch.Ranks.size()), scratch.Selected);
		const size_t selected = std::min<size_t>(limit, scratch.Selected.size());

		// A plane that loses its place keeps it while its reflection goes by time, and the one that takes it waits; both where lighting
		// updates spread over frames, and never over a camera cut.
		const float fadeStep = StepSeconds(m_LastPlanarFadeTime, options) / c_PlanarFadeSeconds;
		const bool fades = m_Specification.SpreadLightingUpdates && !cameraCut;
		size_t drawn = selected;
		for (size_t index = selected; index < scratch.Selected.size(); index++)
		{
			const uint32_t rank = scratch.Selected[index];
			PlanarReflection& reflection = m_PlanarReflections[scratch.Ranked[rank]];
			const auto view = std::find_if(m_PlanarViews.begin(), m_PlanarViews.end(), [&reflection](const PlanarView& other) { return other.Entity == reflection.Entity; });
			if (fades && scratch.Ranks[rank].Held && view != m_PlanarViews.end() && view->Weight > fadeStep)
			{
				scratch.Selected[drawn++] = rank;
				continue;
			}
			reflection.State = PlanarReflectionOrder::State::OverLimit;
			reflection.Fade = 0.0f;
		}
		scratch.Selected.resize(drawn);
		scratch.Shown.clear();
		for (const uint32_t rank : scratch.Selected)
			scratch.Shown.push_back(m_PlanarReflections[scratch.Ranked[rank]].Entity);
		if (!ready)
		{
			m_PlanarReflectionsReady = false;
			for (const uint32_t rank : scratch.Selected)
			{
				m_PlanarReflections[scratch.Ranked[rank]].State = PlanarReflectionOrder::State::Preparing;
				m_PlanarReflections[scratch.Ranked[rank]].Fade = 0.0f;
			}
			return;
		}

		const LentView lent = GetLentView();
		for (size_t index = 0; index < scratch.Selected.size(); index++)
		{
			PlanarReflection& reflection = m_PlanarReflections[scratch.Ranked[scratch.Selected[index]]];
			const PlanarReflectionComponent& component = *scratch.Candidates[scratch.Ranked[scratch.Selected[index]]].Component;
			PlanarView* planarView = AssignPlanarView(reflection.Entity, PlanarReflectionOrder::GetViewSize(m_ViewportSize,
				m_Specification.GetPlanarReflectionScale() * component.Resolution), scratch.Shown);
			// Without a view its renderer comes in one of the next frames, or once a plane that goes has let go of one; what fails is
			// reported by the mirrored renderer, and the plane shows what it would without one.
			if (!planarView || !RenderPlanarView(*planarView, scene, camera, options, component, lent, reflection))
			{
				reflection.State = PlanarReflectionOrder::State::Preparing;
				reflection.Fade = 0.0f;
				continue;
			}
			const bool held = planarView->DrawnRender == m_RenderCount && m_RenderCount > 0;
			const bool waited = std::find(m_PlanarWaiting.begin(), m_PlanarWaiting.end(), reflection.Entity) != m_PlanarWaiting.end();
			if (!fades)
				planarView->Weight = 1.0f;
			else if (index >= selected)
				planarView->Weight -= fadeStep;
			else if (held || waited)
				planarView->Weight = std::min((held ? planarView->Weight : 0.0f) + fadeStep, 1.0f);
			else
				planarView->Weight = 1.0f; // It comes into view
			reflection.Fade *= planarView->Weight;
			m_Stats.PlanarReflectionsFading += planarView->Weight < 1.0f ? 1u : 0u;
			planarView->DrawnRender = m_RenderCount + 1;
			m_Stats.PlanarReflections++;
			if (reflection.Fade > 0.0f)
			{
				const uint32_t shown = m_PlanarSurfaces.Counts.x++;
				m_PlanarSurfaces.Planes[shown] = GetPlanarSurfaceData(reflection, component, camera);
				m_PlanarPictures[shown] = { reflection.Color, reflection.Depth, reflection.Motion, reflection.Blurred, reflection.Nearness,
					static_cast<size_t>(planarView - m_PlanarViews.data()) };
			}
		}
		// The most important last: it lies over the others where two planes meet.
		std::reverse(m_PlanarSurfaces.Planes, m_PlanarSurfaces.Planes + m_PlanarSurfaces.Counts.x);
		std::reverse(m_PlanarPictures.begin(), m_PlanarPictures.begin() + m_PlanarSurfaces.Counts.x);

		// A view's first frame allocates what it draws with and computes the sky's light: drawn once, unseen, before its plane shows.
		// Renderers of single images need no such frame.
		m_PlanarReflectionsReady = !m_Specification.SpreadLightingUpdates || m_PlanarViews.size() >= wanted;
		for (PlanarView& planarView : m_PlanarViews)
		{
			if (planarView.Renderer->GetRenderCount() > 0 || !m_Specification.SpreadLightingUpdates)
				continue;
			m_PlanarReflectionsReady = false;
			if (!CanDrawPlanarView(planarView))
				continue; // In one of the next frames
			for (size_t index = 0; index < m_PlanarReflections.size(); index++)
			{
				PlanarReflection unseen = m_PlanarReflections[index];
				const bool assigned = std::any_of(m_PlanarViews.begin(), m_PlanarViews.end(), [&unseen](const PlanarView& other) { return other.Entity == unseen.Entity; });
				if (assigned || unseen.State == PlanarReflectionOrder::State::NoArea)
					continue;
				planarView.Entity = unseen.Entity;
				if (!RenderPlanarView(planarView, scene, camera, options, *scratch.Candidates[index].Component, lent, unseen))
					planarView.Entity = entt::null; // Reported; a later frame tries again
				break;
			}
			break; // One a frame
		}
		// The mirrored renderers may have brought the scene's GPU copy further; this frame draws with it as it is now.
		m_SceneGPU = &Renderer::GetRenderSceneGPUs().Get(renderScene);
	}

}
