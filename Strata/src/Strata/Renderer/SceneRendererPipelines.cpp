#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Profiling.h"
#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RenderDecals.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneEffect.h"
#include "Strata/Renderer/SceneOverlay.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/TextRenderer.h"
#include "Strata/Scene/Scene.h"

#include <algorithm>
#include <array>
#include <span>

// The pipelines of a scene's frames, asked for before the frames come (SceneRenderer::PreparePipelines): what a frame would
// otherwise compile when it first draws something, up to a second and a half for one pipeline where the driver has it nowhere
// stored. What is asked for follows from what the scene holds and what the quality draws, by the same rules as the frame's
// (GetFrameFeatures, CompletePipelineKey, the passes' Add functions); the tests "The first frames of a prepared scene compile
// nothing" (GPU.SceneRenderer.Pipelines) fail when a frame needs one more.

namespace Strata
{

	namespace
	{

		template<typename T>
		bool HasComponent(const Scene& scene)
		{
			const auto* storage = scene.GetRegistry().storage<T>();
			return storage && !storage->empty();
		}

	}

	SceneRenderer::MaterialKinds SceneRenderer::FindMaterialKinds(const RenderSceneGPU& mirror)
	{
		MaterialKinds kinds;
		for (uint32_t slot = 0; slot < mirror.GetMaterialSlotCount(); slot++)
		{
			const uint32_t flags = mirror.GetMaterialFlags(slot);
			if ((flags & RenderData::c_CullMaterialAvailable) == 0)
				continue;
			const bool transparent = (flags & RenderData::c_CullMaterialTransparent) != 0;
			const bool glass = (flags & RenderData::c_CullMaterialTransmissive) != 0;
			kinds.Opaque = kinds.Opaque || !transparent;
			kinds.Glass = kinds.Glass || glass;
			kinds.Blended = kinds.Blended || (transparent && !glass);
			kinds.Masked = kinds.Masked || (flags & RenderData::c_CullMaterialAlphaMask) != 0;
			kinds.DoubleSided = kinds.DoubleSided || (flags & RenderData::c_CullMaterialDoubleSided) != 0;
			kinds.Specialized = kinds.Specialized || (flags & RenderData::c_CullMaterialViewSpecialized) != 0;
		}
		return kinds;
	}

	SceneRenderer::FrameFeatures SceneRenderer::GetFrameFeatures(const PostProcessComponent& postProcess, const SceneRenderOptions& options) const
	{
		FrameFeatures features;
		features.TemporalAntiAliasing = m_Specification.TemporalAntiAliasing && postProcess.AntiAliasing && postProcess.AntiAliasingMethod == AntiAliasingMode::TAA;
		features.MotionBlur = options.MotionBlur && !options.HDROutput && postProcess.MotionBlur && postProcess.MotionBlurShutterAngle > 0.0f;
		const ReflectionsQuality quality = m_Specification.Quality.Reflections;
		if (postProcess.ScreenSpaceReflections && quality != ReflectionsQuality::Off)
		{
			// Rays whose light would count nothing (an intensity of 0) are never asked for.
			features.TracedReflections = RendererQuality::IsTracedReflections(quality) && postProcess.ScreenSpaceReflectionsIntensity > 0.0f
				&& Renderer::GetGraphicsDevice().GetInfo().SupportsRayQuery;
			features.SpatialReflections = RendererQuality::IsSpatialReflections(RendererQuality::GetReflectionsWithoutRays(quality));
			features.CheckerboardReflections = quality == ReflectionsQuality::Checkerboard;
		}
		features.ToolForms = NeedsToolForms(options);
		features.GlobalIllumination = postProcess.GlobalIllumination && m_Specification.Quality.GlobalIllumination != GlobalIlluminationLevel::Off;
		return features;
	}

	bool SceneRenderer::ReadsMaterials(Pass pass)
	{
		return pass == Pass::Opaque || pass == Pass::Transparent || pass == Pass::Glass || pass == Pass::Prepass || pass == Pass::SelectionMask
			|| pass == Pass::ShadowMasked || pass == Pass::LocalShadowMasked || pass == Pass::LocalShadowBackMasked;
	}

	SceneRenderer::PipelineKey SceneRenderer::CompletePipelineKey(PipelineKey key, const PipelineForms& forms)
	{
		const bool forward = key.PassType == Pass::Opaque || key.PassType == Pass::Transparent || key.PassType == Pass::Glass;
		// The forward passes of a frame whose scene has a rect light take the shaders' forms that shade them, and its prepass with
		// the surface target the form that marks light surfaces.
		key.AreaLights = forms.AreaLights && (forward || (key.PassType == Pass::Prepass && key.Surface && key.Velocity));
		// Those with the field's gather of a frame whose near probes are in use take its near twins.
		key.NearProbes = forms.NearProbes && key.Field;
		// The opaque pass of a frame with decals in view takes the forms that lay them.
		key.Decals = forms.Decals && key.PassType == Pass::Opaque;
		const bool castersPass = key.PassType == Pass::Shadow || key.PassType == Pass::ShadowMasked || key.PassType == Pass::LocalShadow
			|| key.PassType == Pass::LocalShadowMasked || key.PassType == Pass::LocalShadowBack || key.PassType == Pass::LocalShadowBackMasked;
		key.Clipped = forms.Clipped && !castersPass;
		// The box specialization only where the pixel shader reads materials (depth-only casters run none, the wireframe's reads
		// none): the others share one pipeline.
		key.BoxProjected = key.BoxProjected && ReadsMaterials(key.PassType);
		key.MaterialForms = GetMaterialForms(key, forms);
		return key;
	}

	nvrhi::FramebufferInfo SceneRenderer::GetScenePassFormats(const PipelineKey& key) const
	{
		nvrhi::FramebufferInfo info;
		switch (key.PassType)
		{
			case Pass::Shadow:
			case Pass::ShadowMasked:
				return info.setDepthFormat(c_ShadowMapFormat);
			case Pass::LocalShadow:
			case Pass::LocalShadowMasked:
			case Pass::LocalShadowBack:
			case Pass::LocalShadowBackMasked:
				return info.setDepthFormat(c_LocalShadowFormat);
			case Pass::SelectionMask:
			case Pass::Wireframe:
				ST_CORE_ASSERT(false, "The tools' passes are not prepared");
				return info;
			case Pass::Opaque:
			case Pass::Transparent:
				return info.addColorFormat(c_HDRFormat).setDepthFormat(c_DepthFormat);
			case Pass::Prepass:
			case Pass::Glass:
				info.addColorFormat(key.PassType == Pass::Glass ? c_HDRFormat : c_NormalFormat);
				if (m_Specification.EntityIDs)
					info.addColorFormat(c_EntityIDFormat);
				if (key.Velocity)
					info.addColorFormat(c_VelocityFormat);
				if (key.Surface)
					info.addColorFormat(c_SurfaceFormat);
				return info.setDepthFormat(c_DepthFormat);
		}
		return info;
	}

	void SceneRenderer::AddScenePipelines(PipelineRequests& pipelines, const Scene& scene, const RenderScene& renderScene, const RenderSceneGPU& mirror, const MaterialKinds& kinds,
		const FrameFeatures& features, bool motion, bool sunShadows, bool localShadows)
	{
		if (renderScene.GetProxyCapacity() == 0)
			return;
		PipelineForms forms;
		forms.AreaLights = renderScene.GetLights().GetTypeCount(RenderData::c_LightRect) > 0;
		forms.MaterialForms = GetSceneMaterialForms(mirror) | (features.ToolForms ? RenderData::c_MaterialFormTools : 0u);
		if (GoesOnWithMaterialForms(renderScene))
			forms.MaterialForms |= m_MaterialForms & ~RenderData::c_MaterialFormTools; // Those of materials that left stay (ChooseMaterialForms)
		forms.WholeMaterialForms = m_Specification.WholeMaterialForms;
		// Skinned meshes are drawn with their pose or, until they have one, as they were made. Characters come after the scene did
		// more often than not, spawned or with a world's cells: they are expected wherever the project has any.
		const AssetManagerBase* assets = scene.GetAssetManager();
		const bool skinned = mirror.GetArenaRecords(1) > 0 || (assets && assets->HasAssetOfType(AssetType::Skeleton));
		const bool mirrored = renderScene.GetStats().MirroredProxies > 0;
		// Every state a pass's draws can have, as the GPU's buckets do (PrepareGPUCulling).
		const auto addPass = [&](PipelineKey key)
		{
			for (uint32_t state = 0; state < 16; state++)
			{
				key.DoubleSided = (state & 1u) != 0;
				key.Mirrored = (state & 2u) != 0;
				key.Skinned = (state & 4u) != 0;
				key.BoxProjected = (state & 8u) != 0;
				if ((key.DoubleSided && !kinds.DoubleSided) || (key.Mirrored && !mirrored) || (key.Skinned && !skinned) || (key.BoxProjected && !kinds.Specialized))
					continue;
				const PipelineKey complete = CompletePipelineKey(key, forms);
				if (complete.BoxProjected == key.BoxProjected) // Else the one without it, which is there already
					pipelines.Add(DescribeScenePipeline(complete), GetScenePassFormats(complete));
			}
		};
		// The forward passes in each form a frame can come to need: with the field, and with its near probes, once it is there.
		const auto addForward = [&](Pass pass, bool velocity)
		{
			addPass({ .PassType = pass, .Velocity = velocity });
			if (!features.GlobalIllumination)
				return;
			addPass({ .PassType = pass, .Velocity = velocity, .Field = true });
			if (m_Specification.Quality.GlobalIllumination == GlobalIlluminationLevel::Ultra || m_Specification.Quality.GlobalIllumination == GlobalIlluminationLevel::UltraTraced)
			{
				forms.NearProbes = true;
				addPass({ .PassType = pass, .Velocity = velocity, .Field = true });
				forms.NearProbes = false;
			}
		};
		if (kinds.Opaque)
		{
			addPass({ .PassType = Pass::Prepass, .Velocity = motion });
			// Reflections begin a few frames after the scene does, and stop with it.
			if (motion && (features.SpatialReflections || features.TracedReflections || features.CheckerboardReflections))
			{
				LoadSurfaceShaders();
				addPass({ .PassType = Pass::Prepass, .Velocity = true, .Surface = true });
			}
			addForward(Pass::Opaque, motion);
			if (renderScene.GetDecals().GetCount() > 0)
			{
				// Decals come into view and leave it.
				forms.Decals = true;
				addForward(Pass::Opaque, motion);
				forms.Decals = false;
			}
		}
		if (kinds.Glass)
			addForward(Pass::Glass, motion);
		if (kinds.Blended)
			addForward(Pass::Transparent, false);
		if (sunShadows)
		{
			addPass({ .PassType = Pass::Shadow });
			if (kinds.Masked)
				addPass({ .PassType = Pass::ShadowMasked });
		}
		if (localShadows)
		{
			addPass({ .PassType = Pass::LocalShadow });
			if (kinds.Masked)
				addPass({ .PassType = Pass::LocalShadowMasked });
			if (forms.AreaLights)
			{
				addPass({ .PassType = Pass::LocalShadowBack });
				if (kinds.Masked)
					addPass({ .PassType = Pass::LocalShadowBackMasked });
			}
		}
	}

	bool SceneRenderer::PreparePipelines(Scene& scene, const SceneRenderOptions& options, const nvrhi::FramebufferInfo* target)
	{
		ST_PROFILE_FUNCTION();
		RenderScene& renderScene = RenderScene::Get(scene);
		const RenderSceneGPU* mirror = Renderer::GetRenderSceneGPUs().Find(renderScene.GetId());
		if (!mirror)
			return true;

		PipelineRequests pipelines(PipelineRequests::Purpose::Prepare);
		PostProcessComponent postProcess = GetPostProcessSettings(scene);
		ApplyQualityOverrides(postProcess, m_Specification.Quality);
		FrameFeatures features = GetFrameFeatures(postProcess, options);
		features.GlobalIllumination = features.GlobalIllumination || IsGlobalIlluminationView(options.LightingView); // It runs for its views
		const bool motion = options.MotionVectors || options.ShowMotionVectors || features.TemporalAntiAliasing || features.SpatialReflections || features.TracedReflections
			|| features.MotionBlur;
		const bool preview = UsesPreviewLighting(scene, options);
		if (motion)
			AddMotionPipelines(pipelines);

		// Lights that are off, by their entity or their intensity, count as well: what turns one on is the frame that must not wait.
		// The sun.
		bool sunShadows = preview;
		for (auto [entity, light] : scene.GetRegistry().view<DirectionalLightComponent>().each())
			sunShadows = sunShadows || light.CastShadows;
		if (sunShadows)
		{
			AddShadowRangePipelines(pipelines);
			AddScreenShadowPipelines(pipelines);
		}

		// Point, spot and rect lights, and those of effects, which come and go with them.
		const AssetManagerBase* assets = scene.GetAssetManager();
		bool localShadows = options.DrawEffects && assets && assets->HasAssetOfType(AssetType::ParticleSystem);
		bool softShadows = localShadows;
		bool areaShadows = false;
		for (auto [entity, light] : scene.GetRegistry().view<RectLightComponent>().each())
			areaShadows = areaShadows || light.CastShadows;
		const auto addRound = [&](const auto& light)
		{
			localShadows = localShadows || light.CastShadows;
			softShadows = softShadows || (light.CastShadows && light.SourceRadius > 0.0f);
		};
		for (auto [entity, light] : scene.GetRegistry().view<PointLightComponent>().each())
			addRound(light);
		for (auto [entity, light] : scene.GetRegistry().view<SpotLightComponent>().each())
			addRound(light);
		softShadows = softShadows && m_Specification.Quality.LocalShadowSoftness == LocalShadowFilter::LightSize;
		localShadows = (localShadows || areaShadows) && m_Specification.Quality.MaxShadowedLocalLights > 0;
		if (localShadows)
		{
			AddLocalShadowClearPipeline(pipelines);
			if (areaShadows || softShadows)
			{
				AddLocalShadowRangePipelines(pipelines);
				AddAreaShadowMaskPipelines(pipelines);
			}
			if (softShadows)
				AddSoftShadowMaskPipelines(pipelines);
		}

		// The sky and what reflects it.
		bool sky = preview; // Of an environment map or the procedural sky
		bool atmosphere = false;
		bool aerial = false;
		for (auto [entity, light] : scene.GetRegistry().view<SkyLightComponent>().each())
		{
			sky = sky || light.Source != SkyLightSource::Atmosphere;
			atmosphere = atmosphere || light.Source == SkyLightSource::Atmosphere;
			aerial = aerial || (light.Source == SkyLightSource::Atmosphere && light.AerialPerspective && light.AerialPerspectiveScale > 0.0f);
		}
		if (atmosphere)
		{
			AtmosphereState state; // The frames make their own
			if (AddAtmospherePipelines(pipelines, state) && aerial)
				static_cast<void>(AddAerialPipeline(pipelines, state)); // What fails is reported by the frame that needs it
		}
		if (sky)
			AddSkyboxPipeline(pipelines, false);
		if (atmosphere)
			AddSkyboxPipeline(pipelines, true);
		if (HasComponent<ReflectionProbeComponent>(scene) && m_Specification.MaxReflectionProbes > 0)
			static_cast<void>(AddReflectionProbePipelines(pipelines));
		if (features.GlobalIllumination)
			AddGlobalIlluminationPipelines(pipelines);
		if (features.SpatialReflections || features.TracedReflections)
			AddSpatialReflectionPipelines(pipelines);
		if (features.CheckerboardReflections && features.TemporalAntiAliasing)
			AddScreenReflectionPipelines(pipelines);
		const MaterialKinds kinds = FindMaterialKinds(*mirror);
		if (kinds.Glass || features.SpatialReflections || features.TracedReflections)
			AddSceneColorPipeline(pipelines);

		AddScenePipelines(pipelines, scene, renderScene, *mirror, kinds, features, motion, sunShadows, localShadows);

		// Effects are drawn into the HDR image with the depth and the reactive mask, overlays into the output image with the depth.
		if (options.DrawEffects && !options.ProbeCapture)
		{
			SceneEffectPipelineContext context;
			context.EffectScene = &scene;
			context.Framebuffer.addColorFormat(c_HDRFormat).addColorFormat(c_ReactiveFormat).setDepthFormat(c_DepthFormat);
			context.SceneBindingLayout = m_SceneBindingLayout;
			context.BindlessLayout = Renderer::GetBindlessTextures().GetLayout();
			for (const Scope<ISceneEffectPass>& pass : m_EffectPasses)
				pass->AddPipelines(context, pipelines);
		}
		if (!options.HDROutput && !m_Specification.HDROutputOnly)
		{
			const nvrhi::FramebufferInfo output = nvrhi::FramebufferInfo().addColorFormat(c_OutputFormat);
			const nvrhi::FramebufferInfo overlay = nvrhi::FramebufferInfo().addColorFormat(c_OutputFormat).setDepthFormat(c_DepthFormat);
			m_TextRenderer->AddPipelines(overlay, pipelines);
			for (const Scope<ISceneOverlayPass>& pass : m_OverlayPasses)
				pass->AddPipelines(overlay, features.TemporalAntiAliasing, pipelines);
			if (NeedsToolPipelines(options))
				AddToolPipelines(pipelines);
			// The passes that finish the image, for where they may draw: the target, or the image overlays are drawn over first.
			const auto addFullscreen = [&](nvrhi::IShader* shader, const nvrhi::BindingLayoutVector& layouts)
			{
				pipelines.Add(DescribeFullscreenPipeline(shader, layouts), output);
				if (target)
					pipelines.Add(DescribeFullscreenPipeline(shader, layouts), *target);
			};
			addFullscreen(m_TonemapPixelShader, { m_TonemapBindingLayout, m_TonemapInputLayout });
			if (postProcess.AntiAliasing && !features.TemporalAntiAliasing)
			{
				pipelines.Add(DescribeFullscreenPipeline(m_TonemapPixelShader, { m_TonemapBindingLayout, m_TonemapInputLayout }),
					nvrhi::FramebufferInfo().addColorFormat(c_LDRFormat));
				if (postProcess.AntiAliasingMethod == AntiAliasingMode::Morphological)
				{
					pipelines.Add(DescribeFullscreenPipeline(m_MorphologicalEdgesShader, { m_MorphologicalEdgesLayout }), nvrhi::FramebufferInfo().addColorFormat(c_MorphologicalEdgesFormat));
					pipelines.Add(DescribeFullscreenPipeline(m_MorphologicalWeightsShader, { m_MorphologicalWeightsLayout }), nvrhi::FramebufferInfo().addColorFormat(c_MorphologicalWeightsFormat));
					addFullscreen(m_MorphologicalBlendShader, { m_MorphologicalBlendLayout });
				}
				else
				{
					addFullscreen(m_FXAAPixelShader, { m_FXAABindingLayout });
				}
			}
			if (target)
				pipelines.Add(DescribeFullscreenPipeline(m_CopyPixelShader, { m_CopyBindingLayout }), *target);
		}
		return pipelines.Prepare(Renderer::GetPipelines());
	}

}
