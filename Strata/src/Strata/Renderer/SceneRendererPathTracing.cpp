#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Math/AABB.h"
#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/PathTracing.h"
#include "Strata/Renderer/PostProcessMath.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <span>
#include <string>
#include <utility>
#include <vector>

// The path-traced view (SceneRenderOptions::PathTracing; Docs/DeveloperGuide.md, "The path-traced view"): the frame's samples
// (RayTracing/PathTrace.comp), their sum, and the average written over the HDR image before the exposure and the post effects.
namespace Strata
{

	namespace
	{

		constexpr uint32_t c_PathGroupSize = 8; // RayTracing/PathTrace.comp's numthreads
		constexpr nvrhi::Format c_AccumulationFormat = nvrhi::Format::RGBA32_FLOAT;
		constexpr uint64_t c_AccumulationTexelBytes = 16;
		// A failure (memory, most likely) is not tried again every frame.
		constexpr uint32_t c_PathTracingPauseFrames = 120;

		// ST_PATH_BACKGROUND_* of RayTracing/PathTrace.comp.
		constexpr uint32_t c_BackgroundColor = 0;
		constexpr uint32_t c_BackgroundEnvironment = 1;
		constexpr uint32_t c_BackgroundAtmosphere = 2;

		// ST_PATH_* of RayTracing/PathTrace.comp.
		constexpr uint32_t c_PathSunShadow = 1;

		// How far a light may stand off the bounds of a light surface that shows it: a share of its size, and meters.
		constexpr float c_LightSurfaceReach = 0.1f;
		constexpr float c_LightSurfaceReachMeters = 0.05f;

		// How much of a pixel the camera's rays read of a texture each. The samples spread over the pixel, which filters already: a
		// ray as wide as the pixel would blur it a second time. Four of them side by side cover it.
		constexpr float c_PathPixelShare = 0.25f;

		// What surfaces must be like for a picture to be compared with: nothing left out for its size or distance, nearly full detail,
		// and the textures' levels the camera's rays read.
		constexpr RaySceneSettings c_PathRayScene { .Reach = 0.0f, .MinAngle = 0.0f, .LevelError = 0.002f, .TextureDetail = 1.0f / c_PathPixelShare };

		// Mirrors RayTracing/PathTrace.comp's push constants.
		struct PathTraceParameters
		{
			glm::mat4 InverseViewProjection = glm::mat4(1.0f);
			uint32_t FirstSample = 0;
			uint32_t SampleCount = 0;
			uint32_t MaxBounces = PathTracing::c_MaxBounces;
			uint32_t Background = c_BackgroundColor;
			glm::vec3 ClearColor = glm::vec3(0.0f);
			float ConeWidth = 0.0f;
			float ConeSpread = 0.0f;
			uint32_t Flags = 0;
			uint32_t LampCount = 0;
			uint32_t LightSurfaces = 0;
		};
		static_assert(sizeof(PathTraceParameters) == 112);
		static_assert(sizeof(PathTraceParameters) <= 128, "The push constants every Vulkan device has");

		// Whether one of `lights` stands in or on a proxy: in a bulb, on the face of a panel.
		bool ShowsLight(const RenderScene& renderScene, uint32_t proxy, std::span<const RenderData::LightRecord> lights)
		{
			// One scaled flat has no space of its own to look in: its box in the world serves.
			const bool flat = glm::determinant(glm::mat3(renderScene.GetWorldTransform(proxy))) == 0.0f;
			const AABB& bounds = flat ? renderScene.GetWorldBounds(proxy) : renderScene.GetLocalBounds(proxy);
			if (!bounds.IsValid())
				return false;
			const glm::mat4 world = flat ? glm::mat4(1.0f) : renderScene.GetWorldTransform(proxy);
			const glm::mat4 inverse = glm::inverse(world);
			const float reach = c_LightSurfaceReachMeters + c_LightSurfaceReach * glm::length(glm::mat3(world) * (bounds.Max - bounds.Min));
			return std::any_of(lights.begin(), lights.end(), [&](const RenderData::LightRecord& light)
			{
				const glm::vec3 position(light.PositionRange);
				const glm::vec3 nearest = glm::clamp(glm::vec3(inverse * glm::vec4(position, 1.0f)), bounds.Min, bounds.Max);
				return glm::distance(glm::vec3(world * glm::vec4(nearest, 1.0f)), position) <= reach;
			});
		}

	}

	std::optional<RaySceneSettings> SceneRenderer::GetPathTracingScene(const SceneRenderOptions& options)
	{
		if (!options.PathTracing.Enabled || options.LightingView != SceneLightingView::None || options.ProbeCapture)
			return std::nullopt;
		return c_PathRayScene;
	}

	void SceneRenderer::ReleasePathTracing(std::vector<nvrhi::ResourceHandle>& released)
	{
		if (!m_PathTracing)
			return;
		const auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		release(m_PathTracing->TraceSet);
		release(m_PathTracing->ShowSet);
		release(m_PathTracing->Target);
		release(m_PathTracing->Accumulation);
		release(m_PathTracing->Lamps);
		release(m_PathTracing->NoAtmosphere);
		m_PathTracing.reset();
	}

	bool SceneRenderer::EnsurePathTracingResources(std::string& outError)
	{
		if (!m_PathTraceLayout)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Compute;
			layout.bindings = {
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(90), // The lights paths meet
				nvrhi::BindingLayoutItem::Texture_SRV(91),          // The atmosphere's transmittance
				nvrhi::BindingLayoutItem::Texture_SRV(92),          // ... and multiple scattering
				nvrhi::BindingLayoutItem::ConstantBuffer(6),        // ... and constants
				nvrhi::BindingLayoutItem::PushConstants(5, sizeof(PathTraceParameters))
			};
			m_PathTraceLayout = m_Device->createBindingLayout(layout);
			nvrhi::BindingLayoutDesc showLayout;
			showLayout.visibility = nvrhi::ShaderType::Pixel;
			showLayout.bindings = { nvrhi::BindingLayoutItem::Texture_SRV(0), nvrhi::BindingLayoutItem::PushConstants(0, sizeof(float)) };
			m_PathShowLayout = m_Device->createBindingLayout(showLayout);
		}
		if (!m_PathTracePipeline)
		{
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get("RayTracing/PathTrace.comp");
			m_PathShowPixelShader = Renderer::GetShaderLibrary().Get("RayTracing/ShowPathTrace.frag");
			ST_CORE_VERIFY(desc.CS && m_PathShowPixelShader, "SceneRenderer: the path-traced view's shaders are missing");
			desc.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout(), m_RayTracingPrograms->Layout, m_PathTraceLayout };
			m_PathTracePipeline = m_Device->createComputePipeline(desc);
			if (!m_PathTracePipeline)
			{
				outError = "failed to create the path-traced view's pipeline (see the previous error)";
				return false;
			}
		}
		if (m_PathTracing->Accumulation && m_PathTracing->Size == m_ViewportSize)
			return true;

		// A resize lets go of everything first (ReleaseRenderTargets), so there is nothing to replace here.
		outError = fmt::format("failed to create the path-traced view's {}x{} image (see the previous error)", m_ViewportSize.x, m_ViewportSize.y);
		nvrhi::TextureDesc desc;
		desc.width = m_ViewportSize.x;
		desc.height = m_ViewportSize.y;
		desc.format = c_AccumulationFormat;
		desc.debugName = m_Specification.DebugName + ".PathTracing";
		desc.isUAV = true;
		desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		desc.keepInitialState = true;
		const nvrhi::TextureHandle accumulation = m_Device->createTexture(desc);
		if (!accumulation)
			return false;
		nvrhi::BindingSetDesc showSet;
		showSet.bindings = { nvrhi::BindingSetItem::Texture_SRV(0, accumulation), nvrhi::BindingSetItem::PushConstants(0, sizeof(float)) };
		m_PathTracing->ShowSet = m_Device->createBindingSet(showSet, m_PathShowLayout);
		m_PathTracing->Target = m_Device->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(m_HDRTexture));
		m_PathTracing->NoAtmosphere = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(RenderData::AtmosphereConstants))
			.setIsConstantBuffer(true)
			.setInitialState(nvrhi::ResourceStates::ConstantBuffer)
			.setKeepInitialState(true)
			.setDebugName(m_Specification.DebugName + ".PathTracingNoAtmosphere"));
		if (!m_PathTracing->ShowSet || !m_PathTracing->Target || !m_PathTracing->NoAtmosphere)
			return false;
		m_PathTracing->Accumulation = accumulation;
		m_PathTracing->Size = m_ViewportSize;
		outError.clear();
		return true;
	}

	bool SceneRenderer::UpdatePathLamps(nvrhi::ICommandList* commandList, const RenderScene& renderScene, std::string& outError)
	{
		PathTracingState& state = *m_PathTracing;
		const RenderLights& lights = renderScene.GetLights();
		const uint64_t proxyVersion = renderScene.GetProxyVersion();
		if (state.Lamps && state.LightsSceneId == renderScene.GetId() && state.LightsVersion == lights.GetVersion() && state.LightsProxyVersion == proxyVersion)
			return true;

		// Effects' own lights go with their particles: left out, so that a flame's flicker does not start the picture again either.
		const std::span<const RenderData::LightRecord> records = lights.GetRecords();
		std::vector<uint32_t> words;
		std::vector<RenderData::LightRecord> met;
		for (uint32_t index = 0; index < records.size(); index++)
		{
			if (records[index].SpotAngles.z != RenderData::c_LightRecordDrawn || lights.GetEntity(index) == entt::null)
				continue;
			words.push_back(index);
			met.push_back(records[index]);
		}
		const uint32_t count = static_cast<uint32_t>(words.size());
		words.resize(count + std::max<size_t>(records.size(), 1), 0u);
		for (uint32_t index = 0; index < count; index++)
			words[count + words[index]] = 1u;
		// A light surface sends no light by itself while a light on it does. A panel whose light is switched off glows on.
		uint32_t lightSurfaces = 0;
		for (uint32_t proxy = 0; proxy < renderScene.GetProxyCapacity() && !met.empty(); proxy++)
		{
			if ((renderScene.GetProxyFlags(proxy) & RenderProxyFlags::LightSurface) == 0 || !ShowsLight(renderScene, proxy, met))
				continue;
			if (lightSurfaces == 0)
			{
				lightSurfaces = static_cast<uint32_t>(words.size());
				words.resize(words.size() + (renderScene.GetInstances().size() + 31) / 32, 0u);
			}
			const uint32_t first = renderScene.GetFirstInstance(proxy);
			for (uint32_t instance = first; instance < first + renderScene.GetInstanceCount(proxy); instance++)
				words[lightSurfaces + instance / 32] |= 1u << (instance % 32);
		}

		if (!state.Lamps || state.LampWords != words)
		{
			bool recreated = false;
			if (!EnsureBufferCapacity(state.Lamps, words.size(), sizeof(uint32_t), "PathTracingLamps", recreated))
			{
				outError = "failed to create the path-traced view's list of lights (see the previous error)";
				return false;
			}
			commandList->writeBuffer(state.Lamps, words.data(), words.size() * sizeof(uint32_t));
			state.LampWords = std::move(words);
			state.LampCount = count;
			state.LightSurfaces = lightSurfaces;
		}
		// The picture starts again only for these lights' own changes: records move when effects' lights come and go. They are plain
		// floats without padding, compared as they lie in memory.
		if (state.LampRecords.size() != met.size() || (!met.empty() && std::memcmp(state.LampRecords.data(), met.data(), met.size() * sizeof(RenderData::LightRecord)) != 0))
		{
			state.LampRecords = std::move(met);
			state.LampsVersion++;
		}
		state.LightsSceneId = renderScene.GetId();
		state.LightsVersion = lights.GetVersion();
		state.LightsProxyVersion = proxyVersion;
		return true;
	}

	bool SceneRenderer::EnsurePathTraceSet(std::string& outError)
	{
		PathTracingState& state = *m_PathTracing;
		const bool haze = m_AerialFrame && m_Atmosphere;
		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			nvrhi::BindingSetItem::Texture_UAV(0, state.Accumulation),
			nvrhi::BindingSetItem::StructuredBuffer_SRV(90, state.Lamps),
			nvrhi::BindingSetItem::Texture_SRV(91, haze ? m_Atmosphere->Transmittance.Get() : Renderer::GetBlackTexture()),
			nvrhi::BindingSetItem::Texture_SRV(92, haze ? m_Atmosphere->MultipleScattering.Get() : Renderer::GetBlackTexture()),
			nvrhi::BindingSetItem::ConstantBuffer(6, haze ? m_Atmosphere->Constants : state.NoAtmosphere),
			nvrhi::BindingSetItem::PushConstants(5, sizeof(PathTraceParameters))
		};
		if (state.TraceSet && *state.TraceSet->getDesc() == desc)
			return true;
		state.TraceSet = m_Device->createBindingSet(desc, m_PathTraceLayout);
		if (!state.TraceSet)
			outError = "failed to create the path-traced view's binding set (see the previous error)";
		return state.TraceSet != nullptr;
	}

	void SceneRenderer::CountPathTracingGaps(const RenderScene& renderScene)
	{
		auto& missing = m_Stats.PathTracing.Missing;
		const auto set = [&missing](PathTracingGap gap, uint32_t count) { missing[static_cast<size_t>(gap)] = count; };

		// A character is what one animator poses, however many meshes it wears; a skinned mesh without one stands alone. Those switched
		// off, or hidden from this view, are missing from the normal picture too.
		std::vector<entt::entity>& animators = m_PathTracing->Animators;
		animators.clear();
		uint32_t alone = 0;
		for (uint32_t skin = 0; skin < renderScene.GetSkinProxyCount(); skin++)
		{
			const uint32_t proxy = renderScene.GetSkinProxy(skin);
			if ((renderScene.GetProxyFlags(proxy) & RenderProxyFlags::Active) == 0 || m_ProxyFilter.Excludes(renderScene.GetVisibilityBits(renderScene.GetEntity(proxy))))
				continue;
			const entt::entity animator = renderScene.GetSkinAnimator(proxy);
			if (animator == entt::null)
				alone++;
			else
				animators.push_back(animator);
		}
		std::sort(animators.begin(), animators.end());
		const auto distinct = std::unique(animators.begin(), animators.end());
		set(PathTracingGap::Characters, alone + static_cast<uint32_t>(distinct - animators.begin()));

		const RaySceneStats& scene = m_RayTracingScene->GetStats();
		set(PathTracingGap::Refraction, scene.GlassMaterials);
		set(PathTracingGap::Blended, scene.BlendedMaterials);
		set(PathTracingGap::Clearcoat, scene.CoatedMaterials);
		set(PathTracingGap::OcclusionMaps, scene.OccludedMaterials);
		// A decal with every switch off changes nothing in the normal picture either.
		const std::span<const RenderData::DecalData> decals = renderScene.GetDecals().GetData();
		set(PathTracingGap::Decals, static_cast<uint32_t>(std::count_if(decals.begin(), decals.end(), RenderDecals::ChangesSurfaces)));
		set(PathTracingGap::Particles, m_Stats.Effects.AliveParticles);
	}

	bool SceneRenderer::RenderPathTracing(nvrhi::ICommandList* commandList, const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options,
		const RenderData::FrameConstants& frame, const PostProcessComponent& postProcess, GPUPassTimer& gpuTimer)
	{
		PathTracingStats& stats = m_Stats.PathTracing;
		if (!GetPathTracingScene(options) || !m_RayTracingFrame)
		{
			// Without rays although the frame asked for them: the scene for them could not be made.
			stats.Failed = GetPathTracingScene(options) && GetRayTracingSettings(options);
			std::vector<nvrhi::ResourceHandle> released;
			ReleasePathTracing(released);
			if (!released.empty())
				Renderer::ReleaseDeferred(std::move(released));
			m_PathTracingPause = 0;
			m_PathTracingFailed = false;
			return false;
		}
		stats.MaxSamples = std::max(options.PathTracing.MaxSamples, 1u);
		if (m_PathTracingPause > 0)
		{
			m_PathTracingPause--;
			stats.Failed = true;
			return false;
		}
		if (!m_PathTracing)
			m_PathTracing = CreateScope<PathTracingState>();
		std::string error;
		if (!EnsurePathTracingResources(error) || !UpdatePathLamps(commandList, renderScene, error) || !EnsurePathTraceSet(error))
		{
			// The normal picture is shown, and the log says why: once, however often it is tried again.
			if (!m_PathTracingFailed)
				m_Errors.Report(error);
			m_PathTracingFailed = true;
			stats.Failed = true;
			std::vector<nvrhi::ResourceHandle> released;
			ReleasePathTracing(released);
			Renderer::ReleaseDeferred(std::move(released));
			m_PathTracingPause = c_PathTracingPauseFrames;
			return false;
		}
		m_PathTracingFailed = false;
		PathTracingState& state = *m_PathTracing;
		stats.Bytes = static_cast<uint64_t>(state.Size.x) * state.Size.y * c_AccumulationTexelBytes;
		CountPathTracingGaps(renderScene);

		PathTraceParameters parameters;
		parameters.InverseViewProjection = glm::mat4(glm::inverse(glm::dmat4(frame.UnjitteredViewProjection)));
		parameters.ClearColor = glm::vec3(PostProcessMath::SRGBToLinear(camera.ClearColor.r), PostProcessMath::SRGBToLinear(camera.ClearColor.g),
			PostProcessMath::SRGBToLinear(camera.ClearColor.b));
		if (frame.EnvironmentParams.w > 0.0f && frame.SkyParams.y > 0.0f)
			parameters.Background = m_AtmosphereFrame ? c_BackgroundAtmosphere : c_BackgroundEnvironment;
		// The share of what a pixel spans: at every distance alike when orthographic, else a meter away.
		const float pixel = c_PathPixelShare * 2.0f / (std::max(std::abs(camera.Projection[1][1]), 1e-6f) * static_cast<float>(m_ViewportSize.y));
		(camera.Orthographic ? parameters.ConeWidth : parameters.ConeSpread) = pixel;
		parameters.Flags = m_ShadowLight.Enabled ? c_PathSunShadow : 0u;
		parameters.LampCount = state.LampCount;
		parameters.LightSurfaces = state.LightSurfaces;

		PathTracing::Inputs inputs;
		inputs.ViewProjection = frame.UnjitteredViewProjection;
		inputs.CameraPosition = frame.CameraPosition;
		inputs.Size = m_ViewportSize;
		inputs.SceneId = renderScene.GetId();
		inputs.ProxyVersion = renderScene.GetProxyVersion();
		inputs.InstanceVersion = renderScene.GetInstanceVersion();
		inputs.VisibilityVersion = renderScene.GetVisibilityVersion();
		inputs.Visibility = m_ProxyFilter;
		inputs.TablesVersion = m_SceneGPU->GetTablesVersion();
		inputs.TexturesVersion = m_RayTracingScene->FollowTextureLevels(m_Assets);
		inputs.GeometryVersion = m_RayTracingScene->GetGeometryVersion();
		inputs.LampsVersion = state.LampsVersion;
		inputs.Environment = m_Environment;
		inputs.SunDirection = frame.DirectionalLightDirection;
		inputs.SunColor = frame.DirectionalLightColor;
		inputs.Ambient = frame.AmbientColor;
		inputs.EnvironmentParams = frame.EnvironmentParams;
		inputs.Background = glm::vec4(parameters.ClearColor, static_cast<float>(parameters.Background));
		inputs.Details = glm::vec4(frame.SkyParams.x, frame.ShadowParams.x, frame.ReflectionParams.w, frame.MaterialParams.x);
		inputs.SunDiskDirection = frame.SunDiskDirection;
		inputs.SunDiskColor = frame.SunDiskColor;
		inputs.FogDensity = frame.FogDensity;
		inputs.FogColor = frame.FogColor;
		inputs.FogLight = frame.FogLight;
		inputs.FogParams = frame.FogParams;
		if (frame.SkyParams.z > 0.0f)
		{
			inputs.Rooms.reserve(m_Rooms.GetRooms().size() * std::size(RenderData::RoomData().Rows));
			for (const RenderData::RoomData& room : m_Rooms.GetRooms())
				inputs.Rooms.insert(inputs.Rooms.end(), std::begin(room.Rows), std::end(room.Rows));
		}
		inputs.Flags = parameters.Flags;
		// The atmosphere's tables are written in place, in frames that say so. New objects reach the GPU over several frames without a
		// change of any version: the picture starts again until the frame after the last came.
		const bool arriving = m_SceneGPU->GetDeferredProxies() > 0;
		state.Samples.Follow(inputs, m_Stats.AtmosphereSkyViewUpdates > 0 || m_Stats.AtmosphereTableUpdates > 0 || arriving || state.Arriving);
		state.Arriving = arriving;

		if (m_ResolvedGPURecord != 0 && m_ResolvedGPURecord != state.MeasuredRecord)
		{
			state.MeasuredRecord = m_ResolvedGPURecord;
			for (const GPUStageTime& stage : m_GPUStats.StageMs)
			{
				if (stage.Stage == RendererGPUStages::Get().PathTracing)
					state.FrameBudget.Measure(m_ResolvedGPURecord, stage.Milliseconds);
			}
		}

		// Rays would pass through what is still on its way: the normal picture stands in.
		const bool shown = m_RayTracingScene->IsReady() && !options.PathTracing.ShowNormal;
		const uint32_t limit = stats.MaxSamples;
		uint32_t samples = 0;
		if (shown)
			samples = state.FrameBudget.Choose(options.PathTracing.FrameMilliseconds, limit - std::min(state.Samples.GetSamples(), limit));
		state.FrameBudget.Record(m_GPURecords[m_GPURecordIndex].Slot, samples);
		if (!shown)
		{
			stats.Samples = state.Samples.GetSamples();
			stats.Finished = stats.Samples >= limit;
			stats.Restarts = state.Samples.GetRestarts();
			return false;
		}

		// The exposure meters the normal picture, so both are seen through the same one (and grain does not pump it).
		if (postProcess.AutoExposure && !options.HDROutput && !m_HistogramRecorded)
		{
			nvrhi::IBindingSet* metered = m_TemporalResolved ? m_TemporalExposureSets[m_HistoryIndex].Get() : m_ExposureBindingSet.Get();
			if (metered)
			{
				commandList->beginMarker("ExposureHistogram");
				RecordExposureHistogram(commandList, postProcess, metered);
				commandList->endMarker();
				m_HistogramRecorded = true;
			}
		}

		const FrameStageID stage = gpuTimer.GetStage();
		gpuTimer.Next(RendererGPUStages::Get().PathTracing);
		commandList->beginMarker("PathTracing");
		if (samples > 0)
		{
			parameters.FirstSample = state.Samples.Take(samples);
			parameters.SampleCount = samples;
			nvrhi::ComputeState compute;
			compute.pipeline = m_PathTracePipeline;
			compute.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable(), m_RayTracingScene->GetBindingSet(), state.TraceSet };
			commandList->setComputeState(compute);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch((m_ViewportSize.x + c_PathGroupSize - 1) / c_PathGroupSize, (m_ViewportSize.y + c_PathGroupSize - 1) / c_PathGroupSize);
		}
		DrawFullscreen(commandList, GetFullscreenPipeline(m_PathShowPipelines, m_PathShowPixelShader, m_PathShowLayout, state.Target->getFramebufferInfo()), state.Target,
			state.ShowSet, &m_PreExposure, sizeof(m_PreExposure));
		commandList->endMarker();
		gpuTimer.Next(stage);

		stats.Shown = true;
		stats.SamplesAdded = samples;
		stats.Samples = state.Samples.GetSamples();
		stats.Finished = stats.Samples >= limit;
		stats.Restarts = state.Samples.GetRestarts();
		return true;
	}

}
