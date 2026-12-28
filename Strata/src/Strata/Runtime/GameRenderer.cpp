#include "stpch.h"
#include "Strata/Runtime/GameRenderer.h"

#include "Strata/Core/JobSystem.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <algorithm>

namespace Strata
{

	namespace
	{

		// Background of the missing-camera message (sRGB), shown unchanged thanks to neutral post-processing.
		const glm::vec4 c_MessageBackground = { 0.16f, 0.05f, 0.05f, 1.0f };
		const glm::vec4 c_MessageColor = { 1.0f, 0.85f, 0.6f, 1.0f };
		// The frame of a game that has no scene to show yet (its start scene loads without a loading scene).
		const glm::vec4 c_EmptyBackground = { 0.0f, 0.0f, 0.0f, 1.0f };

	}

	GameRenderer::GameRenderer()
	{
		SceneRendererSpecification specification;
		specification.DebugName = "Game";
		// A game neither picks by pixel nor outlines a selection: no entity-ID buffer (a 32-bit target of the window's size).
		specification.EntityIDs = false;
		specification.MaxPlanarReflections = SceneRendererSpecification::c_MaxPlanarReflections; // As many as the quality says
		m_Renderer = CreateScope<SceneRenderer>(specification);

		// The message frame is a scene of its own: centered screen-space text over a plain background.
		m_MessageScene = CreateScope<Scene>("Message");
		PostProcessComponent& postProcess = m_MessageScene->CreateEntity("PostProcess").AddComponent<PostProcessComponent>();
		postProcess.Tonemapper = TonemapOperator::None;
		postProcess.AutoExposure = false;
		postProcess.Exposure = 0.0f;
		postProcess.Vignette = 0.0f;
		postProcess.Bloom = false;
		postProcess.AmbientOcclusion = false;
		postProcess.AntiAliasing = false;
		m_MessageText = m_MessageScene->CreateEntity("Message");
		TextComponent& text = m_MessageText.AddComponent<TextComponent>();
		text.ScreenSpace = true;
		text.ScreenAnchor = glm::vec2(0.5f, 0.5f);
		text.Alignment = TextAlignment::Center;
		text.Color = c_MessageColor;
	}

	GameRenderer::~GameRenderer() = default;

	void GameRenderer::SetQualityOverride(std::optional<RendererQualitySettings> quality, std::string_view source)
	{
		m_QualityOverride = std::move(quality);
		m_QualitySource = source;
		m_LoggedPreset.reset();
	}

	const RendererQualitySettings& GameRenderer::FollowQuality(IGameGraphics& graphics)
	{
		const uint64_t version = graphics.GetVersion();
		if (version != m_GraphicsVersion)
		{
			m_GraphicsQuality = RendererQuality::FromEffectiveValue(graphics.GetEffectiveValue());
			m_GraphicsPresetSource = graphics.GetSource("Preset").value_or(GameGraphicsSource::Project);
			m_GraphicsVersion = version;
		}
		return m_GraphicsQuality;
	}

	void GameRenderer::ApplyQuality()
	{
		IGameGraphics* graphics = m_QualityOverride ? nullptr : EngineServices::Get<IGameGraphics>();
		if (graphics && !graphics->GetSection())
			graphics = nullptr;
		const RendererQualitySettings& quality = m_QualityOverride ? *m_QualityOverride : graphics ? FollowQuality(*graphics)
			: RendererQuality::GetProjectQuality();
		// Equal knobs cost one comparison; a change makes again only what it sizes (SceneRenderer::SetQuality).
		m_Renderer->SetQuality(quality);
		// Where the preset comes from, for the log line written when it or its source changes.
		std::string_view source = "the project's";
		if (m_QualityOverride)
			source = m_QualitySource;
		else if (graphics && m_GraphicsPresetSource == GameGraphicsSource::Player)
			source = "the player's";
		else if (graphics && m_GraphicsPresetSource == GameGraphicsSource::CommandLine)
			source = "--quality";
		else if (graphics && m_GraphicsPresetSource == GameGraphicsSource::Recommended)
			source = "recommended for this graphics card";
		if (m_LoggedPreset != quality.Preset || m_LoggedSource != source)
		{
			ST_CORE_INFO("Graphics quality: {} ({})", RendererQuality::PresetToString(quality.Preset), source);
			m_LoggedPreset = quality.Preset;
			m_LoggedSource = source;
		}
		// Traced rows on a device without rays draw as their neighbors: said once, with the reason (another card, or a game that
		// started without ray tracing since nothing asked for it then).
		const GraphicsDeviceInfo& device = Renderer::GetGraphicsDevice().GetInfo();
		const bool misses = RendererQuality::UsesRays(quality) && !device.SupportsRayQuery;
		if (misses && !m_LoggedMissingRays)
			ST_CORE_INFO("The graphics quality asks for ray tracing, which this run does without. {}", device.RayQueryUnavailable);
		m_LoggedMissingRays = misses;
	}

	bool GameRenderer::Render(const Ref<Scene>& scene, nvrhi::IFramebuffer* target, const glm::uvec2& size)
	{
		ST_PROFILE_FUNCTION();
		m_Renderer->SetViewportSize(size.x, size.y);
		ApplyQuality();
		if (!scene || !target || size.x == 0 || size.y == 0)
			return false;
		m_TargetFormats = target->getFramebufferInfo();

		// Another scene (a level was loaded) starts at its own brightness instead of adapting from the previous one, and its
		// temporal anti-aliasing without the previous one's history.
		if (m_LastScene.lock() != scene)
		{
			m_Renderer->ResetExposureAdaptation();
			m_Renderer->ResetHistory();
			m_LastScene = scene;
			m_ShowingMessage = false; // A new scene without a camera is reported again
		}

		const float aspectRatio = static_cast<float>(size.x) / static_cast<float>(size.y);
		if (Entity camera = scene->GetPrimaryCameraEntity())
		{
			if (m_ShowingMessage)
			{
				ST_CORE_INFO("The scene '{}' has a primary camera again", scene->GetName());
				m_Renderer->ResetExposureAdaptation();
				m_Renderer->ResetHistory();
				m_ShowingMessage = false;
			}
			// The camera's lens defocuses the game's view when its Depth Of Field is on.
			SceneRenderOptions options;
			options.Lens = CameraLens::FromEntity(*scene, camera);
			return m_Renderer->Render(*scene, SceneCamera::FromEntity(*scene, camera, aspectRatio), target, options);
		}

		// A scene without a camera that has screen-space UI (a main menu needs no camera): its UI over an empty frame.
		if (m_Renderer->HasOverlayContent(*scene))
		{
			m_ShowingMessage = false;
			m_MessageText.GetComponent<TextComponent>().Text.clear();
			SceneCamera camera;
			camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, aspectRatio, camera.Near, camera.Far);
			camera.ClearColor = c_EmptyBackground;
			SceneRenderOptions options;
			options.OverlayScene = scene.get();
			return m_Renderer->Render(*m_MessageScene, camera, target, options);
		}

		if (!m_ShowingMessage)
		{
			ST_CORE_ERROR("The scene '{}' has no active entity with a Camera component marked Primary: showing a message instead", scene->GetName());
			m_ShowingMessage = true;
		}
		UpdateMessage(*scene, size);
		SceneCamera camera;
		camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, aspectRatio, camera.Near, camera.Far);
		camera.ClearColor = c_MessageBackground;
		return m_Renderer->Render(*m_MessageScene, camera, target);
	}

	bool GameRenderer::RenderEmpty(nvrhi::IFramebuffer* target, const glm::uvec2& size)
	{
		ST_PROFILE_FUNCTION();
		m_Renderer->SetViewportSize(size.x, size.y);
		ApplyQuality();
		m_ShowingMessage = false;
		m_LastScene.reset();
		if (!target || size.x == 0 || size.y == 0)
			return false;
		m_TargetFormats = target->getFramebufferInfo();
		m_MessageText.GetComponent<TextComponent>().Text.clear();
		SceneCamera camera;
		camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, static_cast<float>(size.x) / static_cast<float>(size.y), camera.Near, camera.Far);
		camera.ClearColor = c_EmptyBackground;
		return m_Renderer->Render(*m_MessageScene, camera, target);
	}

	bool GameRenderer::PrepareScene(Scene& scene)
	{
		ApplyQuality();
		// Half the workers: the others go on loading what the scene uses.
		const uint32_t maxPending = std::max(JobSystem::GetWorkerThreadCount() / 2, 1u);
		return m_Renderer->PreparePipelines(scene, {}, m_TargetFormats ? &*m_TargetFormats : nullptr, maxPending);
	}

	void GameRenderer::UpdateMessage(const Scene& scene, const glm::uvec2& size)
	{
		TextComponent& text = m_MessageText.GetComponent<TextComponent>();
		text.Text = fmt::format("No camera to show\n\nThe scene '{}' has no active entity\nwith a Camera component marked Primary.", scene.GetName());
		// Readable at any window size.
		text.FontSize = std::clamp(static_cast<float>(size.y) / 24.0f, 12.0f, 64.0f);
	}

	FramePerfColumnGroup GameRenderer::MakePerfLogColumns(const GameRenderer* renderer)
	{
		FramePerfColumnGroup group;
		group.Names = { "DrawCalls", "Instances", "Triangles", "VisibleProxies", "OccludedProxies", "InstanceUploadMB", "LocalShadowLights",
			"LocalShadowViewsDrawn" };
		group.Write = [renderer, count = group.Names.size()](FramePerfRow& row)
		{
			if (!renderer || !renderer->GetStats().Rendered)
			{
				for (size_t column = 0; column < count; column++)
					row.AddEmpty();
				return;
			}
			const SceneRenderer& scene = renderer->GetSceneRenderer();
			const SceneRendererStats stats = AddGPUCounts(scene.GetStats(), scene.GetGPUStats());
			row.Add(static_cast<double>(stats.DrawCalls), 0);
			row.Add(static_cast<double>(stats.Instances), 0);
			row.Add(static_cast<double>(stats.Triangles), 0);
			row.Add(static_cast<double>(stats.VisibleProxies), 0);
			row.Add(static_cast<double>(stats.OccludedProxies), 0);
			row.Add(static_cast<double>(stats.InstanceBytesUploaded + stats.ProxyBytesUploaded) / (1024.0 * 1024.0), 3);
			row.Add(static_cast<double>(stats.LocalShadowLights), 0);
			row.Add(static_cast<double>(stats.LocalShadowViewsDrawn), 0);
		};
		return group;
	}

	FramePerfColumnGroup GameRenderer::MakeDevicePerfLogColumns()
	{
		FramePerfColumnGroup group;
		group.Names = { "Renderer.DeviceFrames", "Renderer.CompletedSubmissions", "Renderer.SwapchainCreations", "Renderer.FramesInFlight",
			"Renderer.PooledFrameQueries", "Renderer.FrameNumber", "Renderer.BindlessSlots", "Renderer.BindlessCapacity", "Renderer.DeferredReleases",
			"Renderer.StagingBuffersCreated", "Renderer.StagingIdleMB", "Renderer.StagingPendingMB", "Renderer.TimestampSlots", "Renderer.UploadBatches" };
		group.Write = [count = group.Names.size()](FramePerfRow& row)
		{
			if (!Renderer::IsInitialized())
			{
				for (size_t column = 0; column < count; column++)
					row.AddEmpty();
				return;
			}
			const GraphicsDeviceCounters counters = Renderer::GetGraphicsDevice().GetCounters();
			const BindlessTextureTable& bindless = Renderer::GetBindlessTextures();
			const StagingPool& staging = Renderer::GetStagingPool();
			constexpr double megabyte = 1024.0 * 1024.0;
			row.Add(static_cast<double>(counters.FrameIndex), 0);
			row.Add(static_cast<double>(counters.CompletedSubmissions), 0);
			row.Add(static_cast<double>(counters.SwapchainCreations), 0);
			row.Add(static_cast<double>(counters.FramesInFlight), 0);
			row.Add(static_cast<double>(counters.PooledFrameQueries), 0);
			row.Add(static_cast<double>(Renderer::GetFrameNumber()), 0);
			row.Add(static_cast<double>(bindless.GetAllocatedCount()), 0);
			row.Add(static_cast<double>(bindless.GetCapacity()), 0);
			row.Add(static_cast<double>(Renderer::GetDeferredReleases().GetPendingCount()), 0);
			row.Add(static_cast<double>(staging.GetCreatedCount()), 0);
			row.Add(static_cast<double>(staging.GetIdleBytes()) / megabyte, 3);
			row.Add(static_cast<double>(staging.GetPendingBytes()) / megabyte, 3);
			row.Add(static_cast<double>(Renderer::GetGPUProfiler().GetSlotCount()), 0);
			row.Add(static_cast<double>(Renderer::GetUploadQueue().GetStats().Batches), 0);
		};
		return group;
	}

}
