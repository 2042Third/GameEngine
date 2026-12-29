#include "Editor/CommandUtils.h"
#include "Editor/Commands/ViewLayoutCommands.h"
#include "Editor/Commands/VisibilityCommands.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/PictureComparison.h"
#include "Editor/ProjectThumbnail.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportRenderer.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/FrameProfiler.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Renderer/RenderLights.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Renderer/TextureReadback.h>
#include <Strata/Renderer/VoxelClipmap.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		constexpr int64_t c_MinCaptureSize = 16;
		constexpr int64_t c_MaxCaptureSize = 4096;
		// A capture whose GPU readback has not finished after this long fails (a lost or hung device).
		constexpr std::chrono::seconds c_CaptureReadbackTimeout { 30 };
		// Frames a capture may render again while glyphs of its text are still being rasterized (a budget per render, see
		// TextRenderer::c_FrameRasterBudget); enough for thousands of distinct glyphs.
		constexpr uint32_t c_MaxCaptureTextFrames = 120;
		// Frames a capture may render again while meshes, materials or textures of its view are still loading (waitForAssets):
		// about five seconds at the editor's 60 frames per second, enough for a scene's first loads after opening or playing;
		// what still loads then is reported (pendingAssets).
		constexpr uint32_t c_MaxCaptureAssetFrames = 300;
		// Frames a capture may render again (waitForAssets) while textures it draws are coarser than the level its view wants:
		// a texture counts as loaded with its mip tail, and the finer levels stream in over the next frames. A texture budget
		// may keep a view from ever getting them: then the picture shows what fits after about two seconds.
		constexpr uint32_t c_MaxCaptureMipFrames = 120;
		// Frames a capture may render again (waitForAssets) while animators it draws show a pose older than their time: an
		// animator that animates only while seen (WhenVisible) and that no renderer drew before skipped its poses, and the
		// capture's report poses it in the next frame (also while the game is paused).
		constexpr uint32_t c_MaxCapturePoseFrames = 8;
		// Frames a capture may render again (waitForAssets) while mesh renderers new to the scene wait for their upload to its
		// GPU copy, which takes SceneRendererSpecification::NewInstanceBytesPerFrame (16 MiB) of them a frame: a scene of a
		// million cubes opened a moment ago arrives in about eight frames.
		constexpr uint32_t c_MaxCaptureInstanceFrames = 120;
		// Frames a capture may render again while temporal anti-aliasing settles (c_TemporalSettleFrames): enough for its eight
		// phases even when another user of the capture renderer started its history again in between.
		constexpr uint32_t c_MaxCaptureTemporalFrames = 16;
		// Frames a capture may render again while spatial screen-space reflections wait for a previous frame's color
		// (SceneRendererStats::ScreenSpaceReflectionsPending): the capture renderer's first frame of a view makes it, the second
		// reads it.
		constexpr uint32_t c_MaxCaptureReflectionFrames = 2;
		// Frames a capture may render again while shadow views of point and spot lights wait to be drawn, or reflection probes'
		// captures to be converted: none for the capture renderer, which draws every view and converts every loaded capture in its
		// first frame (SceneRendererSpecification::SpreadLightingUpdates is off); captures still loading count as pending assets.
		constexpr uint32_t c_MaxCaptureLightingFrames = 16;
		// Frames a capture may render again while its pre-exposure settles (SceneRendererStats::PreExposureSettled): automatic
		// exposure reads its metering back frames later, and a scene far from 1 nit (daylight in real units) needs a second
		// readback once its pre-exposure moved.
		constexpr uint32_t c_MaxCaptureExposureFrames = 8;
		// Frames a capture may render again while global illumination settles (SceneRendererStats::GlobalIlluminationSettled):
		// the capture renderer voxelizes everything in its first frame, but meshes still uploading join the voxels as they arrive,
		// and the bounces and the field's history settle up to c_GIMaxSettleFrames frames after the last of them.
		constexpr uint32_t c_MaxCaptureGIFrames = RenderData::c_GIMaxSettleFrames + 16;
		// A path-traced capture: the samples it takes by default (grain still shows, the light is right), the most, the GPU time a
		// frame may spend on them, the frames it waits for the meshes and textures rays meet (a capture whose global illumination
		// traces rays waits as long for them), and the frames without progress
		// (the scene changes and the picture starts again) or the time after which it takes the picture as it is.
		constexpr uint32_t c_DefaultCapturePathSamples = 256;
		constexpr int64_t c_MaxCapturePathSamples = PathTracingOptions::c_DefaultMaxSamples;
		constexpr float c_CapturePathMilliseconds = 25.0f;
		constexpr uint32_t c_MaxCaptureRaySceneFrames = 300;
		constexpr uint32_t c_MaxCapturePathStalls = 120;
		constexpr std::chrono::seconds c_MaxCapturePathTime(60);
		// Polls a finished capture waits for its frame's GPU times (they are resolved 1-3 frames after the GPU finished it).
		constexpr uint32_t c_MaxCaptureGPUStatsPolls = 8;
		// The most frames one live capture records (viewport.capture {live, frames}).
		constexpr int64_t c_MaxLiveCaptureFrames = 16;
		// The stops at which viewport.comparePathTraced's difference picture has its full color.
		constexpr float c_MinCompareRange = 0.05f;
		constexpr float c_MaxCompareRange = 10.0f;
		// How often it takes both pictures again because the scene changed between them.
		constexpr uint32_t c_MaxComparisonRestarts = 2;
		// The most staging memory the frames of the normal picture's light may wait in: very large pictures are averaged from fewer.
		constexpr uint64_t c_MaxLightFrameBytes = 512ull << 20;
		// The largest step a live capture waits for: the largest integer JSON numbers hold exactly.
		constexpr int64_t c_MaxLiveCaptureStep = 9'007'199'254'740'991;

		nlohmann::json ToJson(const glm::vec3& value)
		{
			return { value.x, value.y, value.z };
		}

		nlohmann::json DescribeCamera(const EditorCamera& camera);

		// A view's camera as camera.get answers it: the camera, and the view it belongs to.
		nlohmann::json DescribeViewCamera(const EditorCamera& camera, uint32_t slot)
		{
			nlohmann::json result = DescribeCamera(camera);
			result["view"] = slot;
			return result;
		}

		nlohmann::json DescribeCamera(const EditorCamera& camera)
		{
			return {
				{ "position", ToJson(camera.GetPosition()) },
				{ "target", ToJson(camera.GetTarget()) },
				{ "forward", ToJson(camera.GetForward()) },
				{ "yaw", camera.GetYaw() },
				{ "pitch", camera.GetPitch() },
				{ "distance", camera.GetDistance() },
				{ "fov", camera.GetFOV() },
				{ "near", camera.GetNear() },
				{ "far", camera.GetFar() },
				{ "flySpeed", camera.GetFlySpeed() },
				{ "projection", CameraProjectionToString(camera.GetProjection()) },
				{ "orthographicHeight", camera.GetOrthographicHeight() },
				{ "axis", SceneViewAxisToString(camera.GetAxis()) },
				{ "locked", camera.IsRotationLocked() }
			};
		}

		nlohmann::json ProjectionSchema(std::string description)
		{
			return { { "type", "string" }, { "enum", { "perspective", "orthographic" } }, { "description", std::move(description) } };
		}

		nlohmann::json AxisSchema(std::string description)
		{
			return { { "type", "string" }, { "enum", { "free", "top", "bottom", "front", "back", "right", "left" } }, { "description", std::move(description) } };
		}

		// Where a capture looked from: position, forward direction and vertical field of view in degrees (null for orthographic
		// cameras).
		nlohmann::json DescribeView(const SceneCamera& camera)
		{
			// The view matrix maps the camera's forward direction to -Z: its third row, negated.
			const glm::vec3 forward = -glm::vec3(camera.View[0][2], camera.View[1][2], camera.View[2][2]);
			return { { "position", ToJson(camera.Position) }, { "forward", ToJson(forward) },
				{ "fov", camera.Orthographic ? nlohmann::json(nullptr) : nlohmann::json(glm::degrees(camera.VerticalFOV)) } };
		}

		// viewport.setSettings parameters and the ViewportSettings keys they set (the tools' are ViewportToolSettings').
		constexpr std::pair<const char*, const char*> c_ViewportSettingNames[] = {
			{ "grid", "ShowGrid" },
			{ "selectionOutline", "ShowSelectionOutline" },
			{ "sceneGizmos", "ShowSceneGizmos" },
			{ "allColliders", "AllColliders" },
			{ "joints", "ShowJoints" },
			{ "stats", "ShowStats" },
			{ "rulers", "ShowRulers" },
			{ "previewLighting", "PreviewLighting" },
			{ "gameUI", "ShowGameUI" },
			{ "canvasMode", "CanvasMode" },
			{ "debugView", "DebugView" },
			{ "pilotGameCamera", "PilotGameCamera" },
			{ "cellBounds", "CellBounds" },
			{ "navigation", "Navigation" },
			{ "selectThrough", "SelectThrough" },
			{ "quality", "Quality" }
		};

		nlohmann::json QualitySchema(std::string description)
		{
			return { { "type", "string" }, { "enum", { "project", "low", "medium", "high", "ultra" } }, { "description", std::move(description) } };
		}

		nlohmann::json DebugViewSchema(std::string description)
		{
			return { { "type", "string" }, { "enum", { "none", "streaming", "lod", "mip", "motion", "shadows", "lighting", "ao", "indirect", "luminance",
				"albedo", "voxels", "gi", "open", "probes", "specular", "diffuse", "clusters", "culled", "wireframe", "pathTraced" } }, { "description", std::move(description) } };
		}

		// What the shadows debug view counted (SceneRenderer::GetShadowViewStats): shares of the image's pixels, and screen pixels
		// per shadow texel over the covered receivers, overall and per cascade with its layout. `complete`: the counts are the
		// captured frame's (else the newest that arrived).
		nlohmann::json DescribeShadowView(const ShadowViewStats& stats, bool complete)
		{
			const double imagePixels = static_cast<double>(stats.ViewportSize.x) * static_cast<double>(stats.ViewportSize.y);
			const auto share = [&](uint64_t pixels) { return imagePixels > 0.0 ? static_cast<double>(pixels) / imagePixels : 0.0; };
			const auto ratioShare = [](const ShadowViewRatioStats& ratio)
			{
				return ratio.Pixels > 0 ? static_cast<double>(ratio.AboveFourPixels) / static_cast<double>(ratio.Pixels) : 0.0;
			};
			nlohmann::json cascades = nlohmann::json::array();
			for (uint32_t cascade = 0; cascade < stats.CascadeCount; cascade++)
			{
				const ShadowCascadeStats& layout = stats.Cascades[cascade];
				const ShadowViewRatioStats& ratio = stats.PerCascade[cascade];
				cascades.push_back({ { "index", cascade }, { "near", layout.Near }, { "far", layout.Far }, { "texelSize", layout.WorldPerTexel },
					{ "screenShare", share(ratio.Pixels) }, { "medianPixelsPerTexel", ratio.MedianPixelsPerTexel },
					{ "p10PixelsPerTexel", ratio.P10PixelsPerTexel }, { "p90PixelsPerTexel", ratio.P90PixelsPerTexel },
					{ "aboveFourShare", ratioShare(ratio) } });
			}
			nlohmann::json result = {
				{ "complete", complete },
				{ "shadowMapSize", stats.ShadowMapSize },
				{ "surfaceShare", share(stats.SurfacePixels) },
				{ "skyShare", share(stats.SkyPixels) },
				{ "uncoveredShare", share(stats.UncoveredPixels) },
				{ "medianPixelsPerTexel", stats.Covered.MedianPixelsPerTexel },
				{ "p10PixelsPerTexel", stats.Covered.P10PixelsPerTexel },
				{ "p90PixelsPerTexel", stats.Covered.P90PixelsPerTexel },
				{ "aboveFourShare", ratioShare(stats.Covered) },
				{ "cascades", std::move(cascades) } };
			if (stats.CascadeCount == 0)
				result["note"] = "no shadowed directional light";
			return result;
		}

		// A measured value, null where nothing was measured (NaN).
		nlohmann::json MeasuredValue(float value)
		{
			return std::isfinite(value) ? nlohmann::json(value) : nlohmann::json(nullptr);
		}

		// What a lighting view measured (SceneRenderer::GetLightingViewStats), in the names of the debug views.
		nlohmann::json DescribeLightingViewStats(ViewportDebugView view, const LightingViewStats& stats)
		{
			const bool albedo = stats.View == SceneLightingView::Albedo;
			return {
				{ "view", ViewportDebugViewToString(view) },
				{ "surfaceShare", stats.SurfaceShare },
				{ "surfaceEv100", { { "p05", MeasuredValue(stats.SurfaceEV100.x) }, { "p50", MeasuredValue(stats.SurfaceEV100.y) },
					{ "p95", MeasuredValue(stats.SurfaceEV100.z) } } },
				{ "backgroundEv100", MeasuredValue(stats.BackgroundEV100) },
				{ "value", { { "median", MeasuredValue(stats.ValueMedian) }, { "p05", MeasuredValue(stats.ValueP05) } } },
				{ "belowRangeShare", albedo ? nlohmann::json(stats.BelowRangeShare) : nlohmann::json(nullptr) },
				{ "aboveRangeShare", albedo ? nlohmann::json(stats.AboveRangeShare) : nlohmann::json(nullptr) },
				{ "sunIlluminance", stats.SunIlluminance },
				{ "skyIlluminance", stats.SkyIlluminance },
				{ "sunToSkyRatio", stats.SunToSkyRatio } };
		}

		// What the debug view of a render found; `shadows` (the shadows view's counts, null for the other views) and whether they
		// are the rendered frame's; for a lighting view also its statistics (null, with lightingPending, when they did not arrive in
		// time).
		// What global illumination ran with in a GI view's frame (debugView.globalIllumination).
		nlohmann::json DescribeGlobalIllumination(const SceneRenderer& renderer)
		{
			const SceneRendererStats& stats = renderer.GetStats();
			nlohmann::json result = { { "ran", stats.GlobalIllumination }, { "pending", stats.GlobalIlluminationPending },
				{ "settled", stats.GlobalIlluminationSettled }, { "rays", stats.GlobalIlluminationRays }, { "rayBoost", stats.GIRayBoost }, { "voxelizedTriangles", stats.GIVoxelizedTriangles }, { "queuedRegions", stats.GIQueuedRegions },
				{ "waitingProxies", stats.GIWaitingProxies }, { "movingProxies", stats.GIMovingProxies },
				{ "memoryMiB", static_cast<double>(renderer.GetGlobalIlluminationMemoryBytes()) / (1024.0 * 1024.0) } };
			nlohmann::json levels = nlohmann::json::array();
			if (const VoxelClipmap* clipmap = renderer.GetVoxelClipmap())
			{
				const GlobalIlluminationLayout& layout = clipmap->GetLayout();
				for (uint32_t level = 0; level < layout.Levels.size(); level++)
				{
					const glm::uvec3 dimensions = layout.Levels[level].Dimensions;
					levels.push_back({ { "voxelSize", layout.Levels[level].VoxelSize }, { "dimensions", { dimensions.x, dimensions.y, dimensions.z } },
						{ "valid", !clipmap->GetLevel(level).Valid.IsEmpty() } });
				}
			}
			result["voxelLevels"] = std::move(levels);
			if (const GlobalIlluminationLayout* layout = renderer.GetGlobalIlluminationLayout(); layout && !layout->Cascades.empty())
			{
				const glm::uvec3 grid = layout->Cascades.front().Grid;
				nlohmann::json directions = nlohmann::json::array();
				for (const ProbeCascadeLayout& cascade : layout->Cascades)
					directions.push_back(cascade.DirectionsPerAxis * cascade.DirectionsPerAxis);
				result["probeSpacing"] = layout->Cascades.front().Spacing;
				result["probeGrid"] = { grid.x, grid.y, grid.z };
				result["cascades"] = layout->Cascades.size();
				result["directions"] = std::move(directions);
				const SceneRendererGPUStats& gpuStats = renderer.GetGPUStats();
				if (gpuStats.HasGICounters)
				{
					result["liveProbes"] = gpuStats.GILiveProbes;
					result["deadProbes"] = gpuStats.GIDeadProbes;
				}
			}
			return result;
		}

		// What a capture of the path-traced view holds: its samples of those asked for, what rays still waited for, and what this
		// scene has that the view leaves out ("" when it shows everything).
		nlohmann::json DescribePathTracing(const SceneRendererStats& stats, uint32_t coarseTextures, uint32_t samples)
		{
			return {
				{ "samples", stats.PathTracing.Shown ? stats.PathTracing.Samples : 0u },
				{ "requestedSamples", samples },
				{ "maxBounces", PathTracing::c_MaxBounces },
				{ "waitingMeshes", stats.RayScene.MeshesWaiting },
				{ "waitingTextures", CountPathTracedWaitingTextures(stats, coarseTextures) },
				{ "notShown", PathTracing::DescribeMissing(stats.PathTracing.Missing) } };
		}

		nlohmann::json DescribeDebugView(ViewportDebugView view, const StreamingViewStats& stats, uint32_t tintedEntities, const ShadowViewStats* shadows,
			bool shadowsComplete, const std::optional<LightingViewStats>& lighting, const nlohmann::json& globalIllumination, nlohmann::json pathTracing)
		{
			nlohmann::json result = {
				{ "view", ViewportDebugViewToString(view) },
				{ "tintedEntities", tintedEntities },
				{ "pendingEntities", stats.PendingEntities },
				{ "failedEntities", stats.FailedEntities },
				{ "placeholderBoxes", stats.PlaceholderBoxes },
				{ "entitiesPerLOD", stats.EntitiesPerLOD },
				{ "lodErrorPixels", stats.MaxErrorPixelsPerLOD },
				{ "entitiesPerMipShortfall", stats.EntitiesPerMipShortfall } };
			if (shadows)
				result["shadows"] = DescribeShadowView(*shadows, shadowsComplete);
			if (SceneRenderer::IsGlobalIlluminationView(GetLightingView(view)))
				result["globalIllumination"] = globalIllumination;
			if (view == ViewportDebugView::PathTraced)
				result["pathTracing"] = std::move(pathTracing);
			// The gi and open views are drawn by the forward pass and measured as the other lighting views; the voxels and probes
			// views are overlays the renderer does not measure.
			if (GetLightingView(view) != SceneLightingView::None && !SceneRenderer::IsGlobalIlluminationOverlayView(GetLightingView(view)))
			{
				result["lighting"] = lighting ? DescribeLightingViewStats(view, *lighting) : nlohmann::json(nullptr);
				result["lightingPending"] = !lighting;
			}
			return result;
		}

		nlohmann::json DescribeViewportSettings(const ViewportSettings& settings, const ViewportToolSettings& toolSettings)
		{
			const nlohmann::json values = settings.ToJson();
			nlohmann::json result = nlohmann::json::object();
			for (const auto& [parameter, key] : c_ViewportSettingNames)
				result[parameter] = values[key];
			toolSettings.DescribeForCommand(result);
			return result;
		}

		// viewport.setSettings' parameters: the view settings', and the tools' (ViewportToolSettings).
		nlohmann::json SetViewportSettingsSchema(nlohmann::json schema)
		{
			ViewportToolSettings::AddCommandSchema(schema["properties"]);
			return schema;
		}

		// An optional number parameter within [minimum, maximum]; problems are recorded in `arguments`.
		std::optional<float> ReadNumber(const nlohmann::json& parameters, CommandArguments& arguments, const char* name, float minimum, float maximum)
		{
			const auto it = parameters.find(name);
			if (it == parameters.end() || it->is_null())
				return std::nullopt;
			const double value = it->is_number() ? it->get<double>() : std::nan("");
			if (!std::isfinite(value) || value < minimum || value > maximum)
			{
				arguments.SetError(fmt::format("Parameter '{}' must be a number between {} and {}", name, minimum, maximum));
				return std::nullopt;
			}
			return static_cast<float>(value);
		}

		std::optional<glm::vec3> ReadVec3(const nlohmann::json& parameters, CommandArguments& arguments, const char* name)
		{
			const auto it = parameters.find(name);
			if (it == parameters.end() || it->is_null())
				return std::nullopt;
			if (it->is_array() && it->size() == 3 && (*it)[0].is_number() && (*it)[1].is_number() && (*it)[2].is_number())
			{
				const glm::dvec3 value((*it)[0].get<double>(), (*it)[1].get<double>(), (*it)[2].get<double>());
				const double limit = EditorCamera::c_MaxCoordinate;
				if (std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && glm::all(glm::lessThanEqual(glm::abs(value), glm::dvec3(limit))))
					return glm::vec3(value);
			}
			arguments.SetError(fmt::format("Parameter '{}' must be an array of three finite numbers within +-{}", name, EditorCamera::c_MaxCoordinate));
			return std::nullopt;
		}

		// A camera of the capture's own: the editor camera with these changes, which the person's camera never sees.
		struct CaptureCamera
		{
			std::optional<glm::vec3> Position;
			std::optional<glm::vec3> Target;
			std::optional<float> FOV;

			bool IsSet() const { return Position || Target || FOV; }

			// Applies the changes to a copy of the editor camera; false when position and target are too close or too far apart.
			// The capture's own camera always draws in perspective with the view's lens, whatever the view it starts from shows
			// (a camera looking from a point at a point; the active view may be an orthographic axis view).
			bool Apply(EditorCamera& camera) const
			{
				camera.SetProjection(CameraProjection::Perspective);
				camera.SetRotationLocked(false);
				if (FOV)
					camera.SetFOV(*FOV);
				if (Position && Target)
					return camera.LookAt(*Position, *Target);
				if (Position)
					camera.SetPosition(*Position);
				else if (Target)
					camera.SetTarget(*Target);
				return true;
			}
		};

		struct CaptureRequest
		{
			glm::uvec2 Size = { 0, 0 };
			ViewportCameraSource Camera = ViewportCameraSource::Automatic;
			uint32_t View = 1; // The Scene view's view whose camera, settings and quality it starts from
			CaptureCamera OwnCamera; // Set: renders through it instead of the viewport's cameras
			bool WaitForAssets = true;
			uint32_t PathSamples = c_DefaultCapturePathSamples; // Of the path-traced view
			std::optional<bool> Overlays;
			std::optional<ViewportDebugView> DebugView; // Unset: the viewport's
			// Unset: the view's (the Scene view's setting; for the scene's camera the game's quality, EditorContext::GetGameQuality:
			// the project's, with the players' options while playing)
			std::optional<ViewportQuality> Quality;
			// Switches of the renderer for this capture alone: set ones render through a renderer of their own
			// (EditorViewport::GetSwitchedCaptureRenderer), never the views' or the capture renderer.
			CaptureRendererSwitches Renderer;
			std::filesystem::path Path; // Empty: the image is only returned
			bool Overwrite = false;
			// Reads back the picture's light instead of the picture (CaptureProgress::Light).
			bool ReadLight = false;
			// Set: the view to draw instead of the camera's, which may have moved since (a comparison's second picture).
			std::optional<ViewportView> FixedView;
		};

		// A frame's HDR image before its post-processing, times its pre-exposure.
		struct LightFrame
		{
			Scope<TextureReadback> Readback;
			float PreExposure = 1.0f;
		};

		struct CaptureProgress
		{
			// The renderer of a capture with switches (CaptureRequest::Renderer), held until the capture finished.
			Ref<ViewportRenderer> SwitchedRenderer;
			Scope<TextureReadback> Readback;
			// CaptureRequest::ReadLight: the picture's light, averaged from these once LightTaken (GetLightFrameCount).
			std::vector<LightFrame> Light;
			bool LightTaken = false;
			ViewportView View;
			bool Overlays = false;
			ViewportDebugView DebugView = ViewportDebugView::None;
			StreamingViewStats DebugViewStats;
			// The shadows view's counts (DebugView Shadows), once those of the captured frame arrived or the wait ended, and whether
			// they are that frame's.
			ShadowViewStats ShadowView;
			bool ShadowViewComplete = false;
			uint32_t TintedEntities = 0;
			uint32_t PendingAssets = 0;
			uint32_t PendingTextGlyphs = 0;
			bool PreviewLighting = false;
			// The editor camera's picture of a prefab in prefab edit mode, which the preview sun and sky light by design.
			bool PrefabEdit = false;
			uint32_t ScreenSpaceTexts = 0;
			uint32_t HiddenScreenSpaceTexts = 0;
			SceneOverlayStats UI;     // The game UI's canvases (the overlay passes)
			uint32_t TextFrames = 0;  // Renders repeated so far to complete the text
			uint32_t AssetFrames = 0; // Renders repeated so far while assets of the view were loading
			uint32_t MipFrames = 0;   // Renders repeated so far while textures were coarser than the view wants
			uint32_t PoseFrames = 0;  // Renders repeated so far while animators showed poses older than their time
			uint32_t InstanceFrames = 0; // Renders repeated so far while new mesh renderers waited for their upload to the GPU
			uint32_t MotionFrames = 0;   // Renders repeated for the motion view's previous frame
			uint32_t TemporalFrames = 0; // Renders repeated while temporal anti-aliasing settled
			uint32_t ReflectionFrames = 0; // Renders repeated while spatial reflections waited for a previous frame's color
			uint32_t LightingFrames = 0; // Renders repeated while shadow views of point and spot lights waited to be drawn
			// A lighting view's statistics of the captured frame (SceneRenderer::GetLightingViewStats), which come back from the GPU
			// with its image: the capture renderer keeps its targets (and their readbacks) while they are pending. Empty when they
			// never arrived.
			bool LightingStatsPending = false;
			std::optional<LightingViewStats> LightingStats;
			uint32_t ExposureFrames = 0; // Renders repeated while the pre-exposure settled
			uint32_t GIFrames = 0;        // Renders repeated while global illumination settled
			uint32_t RaySceneFrames = 0;  // Renders repeated while what rays meet was loading (the path-traced view, traced global illumination)
			uint32_t PathFrames = 0;      // Renders repeated while its samples were taken
			uint32_t PathStalls = 0;      // Those of them that had no more than the frame before: nothing was added, or it started again
			uint32_t PathSamples = 0;     // The latest frame's
			std::optional<std::chrono::steady_clock::time_point> PathStart; // When the first of them were taken
			// A GI view's debugView.globalIllumination, described with the captured frame (the renderer lets the GI go with its targets).
			nlohmann::json GlobalIllumination;
			bool Rendered = false;       // A first frame was rendered (it started the exposure again)
			uint32_t TexturesBelowWanted = 0;
			uint32_t StalePoses = 0;
			uint32_t DeferredProxies = 0;
			uint32_t LocalShadowViewsPending = 0;
			uint32_t ReflectionProbesPending = 0;
			SceneRendererStats Stats;     // The captured frame's
			uint64_t RenderFrame = 0;     // The frame profiler's frame that rendered it
			uint64_t RenderCount = 0;     // The capture renderer's frame (SceneRenderer::GetRenderCount), whose GPU counts it waits for
			uint32_t GPUStatsPolls = 0;   // Polls that waited for its GPU times
			nlohmann::json RenderStats;   // renderStats, once its GPU times are known
			std::chrono::steady_clock::time_point Submitted;
			Ref<EncodedImage> Encoded; // Set once the pixels are on the CPU
			JobHandle EncodeJob;
			JobHandle SaveJob;
			bool SaveStarted = false;
		};

		// The renderer a capture draws with: the capture renderer, or for a capture with switches the renderer made with them, and
		// for one of the path-traced view a renderer no other capture draws with, which the capture holds until it finished. Null
		// without a renderer.
		ViewportRenderer* GetCaptureRenderer(EditorContext& context, const CaptureRequest& request, CaptureProgress& progress)
		{
			const bool pathTraced = request.DebugView == ViewportDebugView::PathTraced;
			if (!request.Renderer.IsSet() && !pathTraced)
				return context.GetViewport().GetCaptureRenderer();
			if (!progress.SwitchedRenderer)
			{
				progress.SwitchedRenderer = pathTraced ? context.GetViewport().GetPathTracedCaptureRenderer(request.Renderer)
					: context.GetViewport().GetSwitchedCaptureRenderer(request.Renderer);
			}
			return progress.SwitchedRenderer.get();
		}

		// The view of a capture: the viewport's choice of camera, or the capture's own camera (an editor view while the game
		// is not playing, like the editor camera it starts from).
		std::optional<ViewportView> ResolveCaptureCamera(EditorContext& context, const CaptureRequest& request, float aspectRatio, std::string* outError)
		{
			if (!request.OwnCamera.IsSet())
				return ResolveViewportView(context, request.Camera, aspectRatio, outError, request.View);
			EditorCamera camera = context.GetViewport().GetView(request.View).GetCamera();
			if (!request.OwnCamera.Apply(camera))
			{
				if (outError)
					*outError = fmt::format("position and target must be between {} and {} apart", EditorCamera::c_MinDistance, EditorCamera::c_MaxDistance);
				return std::nullopt;
			}
			ViewportView view;
			view.Camera = camera.GetSceneCamera(aspectRatio);
			view.SetEditorGrid(camera);
			view.EditorOverlays = true;
			view.EditorView = context.GetSceneState() != SceneState::Play;
			return view;
		}

		// ResolveCaptureCamera's view; an editor view leaves out what its view hides for editing or its local view does not
		// isolate, as the Scene view does (the game's camera shows everything).
		std::optional<ViewportView> ResolveCaptureView(EditorContext& context, const CaptureRequest& request, float aspectRatio, std::string* outError)
		{
			std::optional<ViewportView> view = ResolveCaptureCamera(context, request, aspectRatio, outError);
			if (view && view->EditorView)
				view->Visibility = context.GetViewport().GetVisibility().GetViewFilter(request.View);
			return view;
		}

		// viewport.capture {live}: what a view presents, read back from its own output, with its history as it is.
		struct LiveCaptureRequest
		{
			ViewportCameraSource Camera = ViewportCameraSource::Scene; // Editor: the Scene view; Scene: the Game view
			uint32_t View = 1; // The Scene view's view read back for camera Editor
			std::optional<uint64_t> AtFixedStep;
			uint32_t Frames = 1;
			uint64_t PlaySession = 0; // The game's session when the capture was armed (0: editing)
			std::vector<std::filesystem::path> Paths; // Empty, or one per frame
			bool Overwrite = false;
		};

		struct LiveCaptureFrame
		{
			Scope<TextureReadback> Readback;
			uint64_t FixedSteps = 0;
			uint32_t TemporalFrames = 0;
			std::chrono::steady_clock::time_point Submitted;
			Ref<EncodedImage> Encoded; // Set once the pixels are on the CPU
			JobHandle EncodeJob;
			JobHandle SaveJob;
			bool SaveStarted = false;
		};

		struct LiveCaptureProgress
		{
			uint64_t SeenRenders = 0; // The view's render count at the last poll (or when the capture was armed)
			bool Polled = false;
			std::vector<LiveCaptureFrame> Frames;
		};

		const char* GetLiveViewName(ViewportCameraSource camera)
		{
			return camera == ViewportCameraSource::Editor ? "Scene view" : "Game view";
		}

		// The view's renderer, never created here: a view that never rendered has none.
		const ViewportRenderer* FindLiveRenderer(const EditorContext& context, const LiveCaptureRequest& request)
		{
			const EditorViewport& viewport = context.GetViewport();
			return request.Camera == ViewportCameraSource::Editor ? viewport.GetView(request.View).FindRenderer() : viewport.FindGameRenderer();
		}

		// Every poll (one per frame) runs before the views render in that frame, so the view's output still holds the frame it
		// rendered in the previous one: a new frame is read back then, before the view renders again. A poll that finds no new
		// frame means the view stopped rendering, except at the first poll of a command given after the view rendered in its
		// frame.
		std::optional<EditorCommandResult> PollLiveCapture(EditorContext& context, const LiveCaptureRequest& request, LiveCaptureProgress& progress)
		{
			if (progress.Frames.size() < request.Frames)
			{
				const char* view = GetLiveViewName(request.Camera);
				const auto sessionChanged = [&]()
				{
					return EditorCommandResult::Fail(fmt::format("Play mode {} before the capture recorded its {} frames ({} recorded)",
						request.PlaySession != 0 ? "stopped" : "started", request.Frames, progress.Frames.size()));
				};
				if ((context.IsPlaying() ? context.GetPlaySession() : 0) != request.PlaySession)
					return sessionChanged();
				const ViewportRenderer* renderer = FindLiveRenderer(context, request);
				const uint64_t renders = renderer ? renderer->GetRenderStamp().RenderCount : 0;
				const bool firstPoll = !progress.Polled;
				progress.Polled = true;
				if (!renderer || renders == progress.SeenRenders)
				{
					if (renderer && firstPoll)
						return std::nullopt;
					return EditorCommandResult::Fail(fmt::format("The {} stopped rendering (hidden, collapsed, closed or minimized) before the capture "
						"recorded its {} frames ({} recorded)", view, request.Frames, progress.Frames.size()));
				}
				if (renders != progress.SeenRenders + 1)
				{
					return EditorCommandResult::Fail(fmt::format("The {} rendered {} frames between two editor frames, so they cannot all be read back",
						view, renders - progress.SeenRenders));
				}
				progress.SeenRenders = renders;
				const ViewportRenderStamp& stamp = renderer->GetRenderStamp();
				// A session that started and ended between two polls (a game quitting in its first update, a UI command after
				// the views rendered) leaves the current session as it was, but not the frame's.
				if (stamp.PlaySession != request.PlaySession)
					return sessionChanged();
				if (progress.Frames.empty() && request.AtFixedStep && stamp.FixedSteps < *request.AtFixedStep)
					return std::nullopt;

				std::string error;
				LiveCaptureFrame frame;
				frame.Readback = TextureReadback::Create(renderer->GetOutputTexture(), {}, &error);
				if (!frame.Readback)
					return EditorCommandResult::Fail(fmt::format("Reading the {} back failed: {}", view, error));
				frame.FixedSteps = stamp.FixedSteps;
				frame.TemporalFrames = renderer->GetStats().TemporalFrames;
				frame.Submitted = std::chrono::steady_clock::now();
				progress.Frames.push_back(std::move(frame));
			}

			// Each frame's copy is waited for, encoded on a worker thread and saved on an I/O thread, while later frames record.
			bool finished = progress.Frames.size() == request.Frames;
			for (size_t index = 0; index < progress.Frames.size(); index++)
			{
				LiveCaptureFrame& frame = progress.Frames[index];
				if (!frame.Encoded)
				{
					finished = false;
					if (!frame.Readback->IsReady())
					{
						if (std::chrono::steady_clock::now() - frame.Submitted > c_CaptureReadbackTimeout)
							return EditorCommandResult::Fail(fmt::format("The GPU did not finish the capture within {} seconds", c_CaptureReadbackTimeout.count()));
						continue;
					}
					Ref<EncodedImage> encoded = CreateRef<EncodedImage>();
					if (!frame.Readback->GetResult(encoded->Image))
						return EditorCommandResult::Fail("Mapping the captured image failed");
					frame.Readback.reset();
					frame.Encoded = encoded;
					frame.EncodeJob = SubmitEncodePNG(encoded, request.Frames == 1); // Several frames go to files only
					continue;
				}
				if (!frame.EncodeJob.IsComplete())
				{
					finished = false;
					continue;
				}
				if (!frame.Encoded->Error.empty())
					return EditorCommandResult::Fail(frame.Encoded->Error);
				if (request.Paths.empty())
					continue;
				if (!frame.SaveStarted)
				{
					frame.SaveStarted = true;
					frame.SaveJob = SubmitSavePNG(frame.Encoded, request.Paths[index], request.Overwrite);
					finished = false;
					continue;
				}
				if (!frame.SaveJob.IsComplete())
				{
					finished = false;
					continue;
				}
				if (!frame.Encoded->SaveError.empty())
					return EditorCommandResult::Fail(frame.Encoded->SaveError);
			}
			if (!finished)
				return std::nullopt;

			nlohmann::json images = nlohmann::json::array();
			for (size_t index = 0; index < progress.Frames.size(); index++)
			{
				const LiveCaptureFrame& frame = progress.Frames[index];
				nlohmann::json image = { { "fixedSteps", frame.FixedSteps }, { "temporalFrames", frame.TemporalFrames },
					{ "width", frame.Encoded->Image.Width }, { "height", frame.Encoded->Image.Height } };
				if (!request.Paths.empty())
					image["path"] = FileSystem::ToUTF8(request.Paths[index]);
				images.push_back(std::move(image));
			}
			nlohmann::json result = { { "live", true }, { "camera", request.Camera == ViewportCameraSource::Editor ? "editor" : "scene" },
				{ "sceneView", request.Camera == ViewportCameraSource::Editor ? nlohmann::json(request.View) : nlohmann::json() },
				{ "images", std::move(images) } };
			if (request.Frames == 1)
				result["Image"] = { { "MimeType", "image/png" }, { "Data", std::move(progress.Frames.front().Encoded->Base64) } };
			return EditorCommandResult::Ok(std::move(result));
		}

		// viewport.capture {live}: checks the parameters and the view, then polls PollLiveCapture from the next frame on.
		EditorCommandResult StartLiveCapture(EditorContext& context, const nlohmann::json& parameters)
		{
			CommandArguments arguments(parameters);
			for (const char* refused : { "width", "height", "overlays", "position", "target", "fov", "debugView", "samples", "quality", "waitForAssets",
				"renderer" })
			{
				if (arguments.Has(refused) && arguments.IsValid())
					arguments.SetError(fmt::format("Parameter '{}' does not apply to live captures, which return what the view presented", refused));
			}
			LiveCaptureRequest request;
			const std::string camera = arguments.GetString("camera", "");
			if (camera == "editor")
				request.Camera = ViewportCameraSource::Editor;
			else if (camera == "scene")
				request.Camera = ViewportCameraSource::Scene;
			else if (arguments.IsValid())
				arguments.SetError("Live captures need parameter 'camera': \"editor\" (the Scene view) or \"scene\" (the Game view)");
			request.View = ReadViewParameter(context, arguments);
			if (arguments.Has("view") && request.Camera == ViewportCameraSource::Scene && arguments.IsValid())
				arguments.SetError("Parameter 'view' picks one of the Scene view's views: it does not apply to camera \"scene\" (the Game view)");
			if (arguments.Has("atFixedStep"))
				request.AtFixedStep = static_cast<uint64_t>(arguments.GetInt("atFixedStep", 1, 1, c_MaxLiveCaptureStep));
			request.Frames = static_cast<uint32_t>(arguments.GetInt("frames", 1, 1, c_MaxLiveCaptureFrames));
			request.Overwrite = arguments.GetBool("overwrite", false);
			if (arguments.Has("path"))
			{
				const std::string path = arguments.GetString("path");
				std::string error;
				if (arguments.IsValid())
				{
					// Several frames never write the path itself, only the numbered files beside it (checked below), so a file
					// already there is no reason to refuse.
					const bool numbered = request.Frames > 1;
					if (std::optional<std::filesystem::path> resolved = ResolveOutputPath(context, path, ".png", request.Overwrite || numbered, &error))
					{
						if (!numbered)
						{
							request.Paths.push_back(std::move(*resolved));
						}
						else
						{
							// Numbered files beside the path: <name>-1.png to <name>-<frames>.png.
							for (uint32_t index = 1; index <= request.Frames && arguments.IsValid(); index++)
							{
								const std::filesystem::path numberedPath = resolved->parent_path()
									/ FileSystem::FromUTF8(fmt::format("{}-{}.png", FileSystem::ToUTF8(resolved->stem()), index));
								if (std::optional<std::filesystem::path> file = ResolveOutputPath(context, FileSystem::ToUTF8(numberedPath), ".png", request.Overwrite, &error))
									request.Paths.push_back(std::move(*file));
								else
									arguments.SetError(fmt::format("Parameter 'path': {}", error));
							}
						}
					}
					else
					{
						arguments.SetError(fmt::format("Parameter 'path': {}", error));
					}
				}
			}
			else if (request.Frames > 1 && arguments.IsValid())
			{
				arguments.SetError("Parameter 'frames' above 1 needs 'path': the images are saved as numbered files");
			}
			if (!arguments.IsValid())
				return arguments.Fail();
			if (!Renderer::IsInitialized())
				return EditorCommandResult::Fail("viewport.capture needs a GPU, but this editor runs without a graphics device (--no-gpu or no usable GPU)");

			const char* view = GetLiveViewName(request.Camera);
			const EditorViewport& viewport = context.GetViewport();
			const glm::uvec2 size = request.Camera == ViewportCameraSource::Editor ? viewport.GetView(request.View).GetSize() : viewport.GetGameViewSize();
			const ViewportRenderer* renderer = FindLiveRenderer(context, request);
			if (!renderer || size.x == 0 || size.y == 0)
				return EditorCommandResult::Fail(fmt::format("The {} does not render (hidden behind another tab, collapsed, closed or minimized): show it first", view));
			request.PlaySession = context.IsPlaying() ? context.GetPlaySession() : 0;
			if (request.AtFixedStep)
			{
				if (!context.IsPlaying())
					return EditorCommandResult::Fail("atFixedStep needs a running game (play.start, with paused: true to arm the capture before the first step)");
				const uint64_t steps = context.GetFixedStepCount();
				if (steps >= *request.AtFixedStep)
					return EditorCommandResult::Fail(fmt::format("Step {} already ran (fixedSteps is {})", *request.AtFixedStep, steps));
			}

			auto progress = std::make_shared<LiveCaptureProgress>();
			progress->SeenRenders = renderer->GetRenderStamp().RenderCount;
			return EditorCommandResult::Defer([request, progress](EditorContext& context) -> std::optional<EditorCommandResult>
			{
				return PollLiveCapture(context, request, *progress);
			});
		}

		// How many frames a picture's light is averaged from: under temporal anti-aliasing one for each phase of its jitter, all counting
		// alike. The history it resolves them into is no sum of light: it weighs bright samples down (TAA.comp), so the edges of the sun or
		// a lamp come out far too dark there. The path-traced picture averages its samples itself.
		uint32_t GetLightFrameCount(const glm::uvec2& size, const SceneRendererStats& stats, bool pathTraced)
		{
			if (pathTraced || !stats.TemporalAntiAliasing)
				return 1;
			const uint64_t frameBytes = std::max<uint64_t>(static_cast<uint64_t>(size.x) * size.y * 4 * sizeof(uint16_t), 1);
			return static_cast<uint32_t>(std::clamp<uint64_t>(c_MaxLightFrameBytes / frameBytes, 1, SceneRenderer::c_TemporalJitterPhases));
		}

		// First poll (the frame after the command): renders the image and starts reading it back. While glyphs of the
		// scene's text are still being rasterized, or (waitForAssets) assets of the view are still loading, textures it draws
		// lack the levels the view wants or new mesh renderers wait for their upload to the GPU, the image would lack them: the
		// next polls render again until it is complete, or c_MaxCaptureTextFrames, c_MaxCaptureAssetFrames,
		// c_MaxCaptureMipFrames and c_MaxCaptureInstanceFrames ran out. The motion view renders a second frame, the first one's
		// motion being none.
		std::optional<EditorCommandResult> StartCapture(EditorContext& context, const CaptureRequest& request, CaptureProgress& progress)
		{
			EditorViewport& viewport = context.GetViewport();
			ViewportRenderer* renderer = GetCaptureRenderer(context, request, progress);
			if (!renderer)
				return EditorCommandResult::Fail("viewport.capture needs a GPU: the renderer is not running");
			// The project's picture renders through this renderer in the frames after a save, at a size of its own: in shared
			// frames each would start the other's history again, and both would be read back with a single frame of it. The
			// picture ends by itself (ProjectThumbnail's limits), so the capture renders after it. A capture that had rendered
			// starts over: the picture settled the pre-exposure for its own view and released the targets, so nothing the
			// capture had rendered or waited for holds afterwards. Its first frame after the picture starts the pre-exposure
			// again, and its waits have their whole budgets. Its progress holds nothing else yet: these polls end where its
			// readback starts.
			if (context.GetProjectThumbnail().IsRendering())
			{
				if (progress.Rendered)
				{
					Ref<ViewportRenderer> switched = std::move(progress.SwitchedRenderer);
					progress = CaptureProgress {};
					progress.SwitchedRenderer = std::move(switched);
				}
				return std::nullopt;
			}

			std::string error;
			const float aspectRatio = static_cast<float>(request.Size.x) / static_cast<float>(request.Size.y);
			std::optional<ViewportView> view = request.FixedView ? request.FixedView : ResolveCaptureView(context, request, aspectRatio, &error);
			if (!view)
			{
				renderer->ReleaseTargets(); // An earlier render of this capture may have created them
				return EditorCommandResult::Fail(error);
			}
			progress.Overlays = request.Overlays.value_or(view->EditorOverlays);
			ViewportSettings settings = viewport.GetView(request.View).GetSettings();
			if (request.DebugView)
				settings.DebugView = *request.DebugView;
			progress.DebugView = settings.DebugView;
			const bool pathTraced = settings.DebugView == ViewportDebugView::PathTraced;
			if (pathTraced)
				renderer->SetPathTracing({ .FrameMilliseconds = c_CapturePathMilliseconds, .MaxSamples = request.PathSamples });

			// A capture's exposure is metered from its own frames alone, not adapted from an earlier one; its first frame starts the
			// pre-exposure again too, which the later ones keep while it settles.
			if (progress.Rendered)
			{
				renderer->GetSceneRenderer().JumpExposureAdaptation();
			}
			else
			{
				renderer->GetSceneRenderer().ResetExposureAdaptation();
			}
			progress.Rendered = true;
			// The quality asked for, else the view's, as the panel showing it draws: the Scene view's setting for the editor camera
			// and cameras of the capture's own, the game's for the scene's camera (the project's, with the players' options while
			// playing).
			const RendererQualitySettings quality = request.Quality ? ResolveViewportQuality(*request.Quality)
				: GetSceneViewQuality(*view, settings.Quality, context.GetGameQuality());
			if (!renderer->Render(context, request.Size, *view, settings, progress.Overlays, quality))
			{
				renderer->ReleaseTargets();
				return EditorCommandResult::Fail("Rendering the capture failed (see the log)");
			}
			const SceneRendererStats& stats = renderer->GetStats();
			progress.Stats = stats;
			progress.RenderFrame = FrameProfiler::Get().GetTotalFrameCount();
			progress.RenderCount = renderer->GetSceneRenderer().GetRenderCount();
			progress.DebugViewStats = renderer->GetDebugViewStats();
			progress.TintedEntities = stats.TintedEntities;
			progress.PendingAssets = stats.PendingAssets;
			progress.PendingTextGlyphs = stats.PendingTextGlyphs;
			progress.PreviewLighting = stats.PreviewLighting;
			progress.PrefabEdit = context.IsEditingPrefab() && !view->FromScene;
			progress.ScreenSpaceTexts = stats.ScreenSpaceTexts;
			progress.HiddenScreenSpaceTexts = stats.HiddenScreenSpaceTexts;
			progress.UI = stats.Overlays;
			progress.TexturesBelowWanted = renderer->CountTexturesBelowWanted();
			progress.StalePoses = stats.StalePoses;
			progress.DeferredProxies = stats.DeferredProxies;
			progress.LocalShadowViewsPending = stats.LocalShadowViewsPending;
			progress.ReflectionProbesPending = stats.ReflectionProbesPending;
			// The UI's glyphs complete like the text's (its fonts and textures count in pendingAssets).
			const bool textPending = progress.PendingTextGlyphs + progress.UI.PendingGlyphs > 0 && progress.TextFrames < c_MaxCaptureTextFrames;
			const bool assetsPending = request.WaitForAssets && progress.PendingAssets > 0 && progress.AssetFrames < c_MaxCaptureAssetFrames;
			const bool mipsPending = request.WaitForAssets && progress.TexturesBelowWanted > 0 && progress.MipFrames < c_MaxCaptureMipFrames;
			const bool posesPending = request.WaitForAssets && progress.StalePoses > 0 && progress.PoseFrames < c_MaxCapturePoseFrames;
			const bool instancesPending = request.WaitForAssets && progress.DeferredProxies > 0 && progress.InstanceFrames < c_MaxCaptureInstanceFrames;
			// The motion view shows the motion since the capture renderer's previous frame, which its first frame lacks.
			const bool motionPending = progress.DebugView == ViewportDebugView::Motion && !stats.MotionHistory && progress.MotionFrames == 0;
			// Probes wait only for their captures to load (the capture renderer converts every one at once): an asset wait.
			const uint32_t probesPending = request.WaitForAssets ? progress.ReflectionProbesPending : 0u;
			const bool lightingPending = progress.LocalShadowViewsPending + probesPending > 0 && progress.LightingFrames < c_MaxCaptureLightingFrames;
			// Until its pre-exposure settled the frame's brightest and darkest values may have clamped or lost bits.
			const bool exposurePending = !stats.PreExposureSettled && progress.ExposureFrames < c_MaxCaptureExposureFrames;
			// Global illumination: until nothing is left to voxelize and its light stands. A traced level first waits for all its rays
			// meet, as long as the path-traced view does, and settles after that.
			const bool giRaysPending = request.WaitForAssets && stats.GlobalIlluminationWaitsForRays && progress.RaySceneFrames < c_MaxCaptureRaySceneFrames;
			const bool giPending = !stats.GlobalIlluminationSettled && !giRaysPending && progress.GIFrames < c_MaxCaptureGIFrames;
			// The path-traced view: until rays meet all the scene has, then until its samples are taken. A scene that keeps changing
			// (a running game) never gets them.
			const RaySceneStats& rays = stats.RayScene;
			const bool pathsPending = pathTraced && (!stats.PathTracing.Shown || rays.MeshesWaiting + rays.MaterialsWaiting + rays.TexturesWaiting > 0);
			// Traced reflections likewise: until then the frames show screen-space ones.
			const bool raysPending = giRaysPending || (request.WaitForAssets && progress.RaySceneFrames < c_MaxCaptureRaySceneFrames
				&& (pathsPending || stats.TracedReflectionsPending));
			const bool contentPending = textPending || assetsPending || mipsPending || posesPending || instancesPending || motionPending || lightingPending
				|| exposurePending || giPending || raysPending;
			if (pathTraced && !contentPending)
			{
				progress.PathStalls += stats.PathTracing.Samples > progress.PathSamples ? 0 : 1;
				progress.PathSamples = stats.PathTracing.Samples;
				if (!progress.PathStart)
					progress.PathStart = std::chrono::steady_clock::now();
			}
			const bool samplesPending = pathTraced && !contentPending && !stats.PathTracing.Finished && progress.PathStalls < c_MaxCapturePathStalls
				&& std::chrono::steady_clock::now() - *progress.PathStart < c_MaxCapturePathTime;
			// Never the normal picture under the path-traced one's name.
			if (pathTraced && (stats.PathTracing.Failed || (!contentPending && !samplesPending && !stats.PathTracing.Shown)))
			{
				renderer->ReleaseTargets();
				return EditorCommandResult::Fail(stats.PathTracing.Failed
					? std::string("The path-traced picture could not be made, most likely for want of GPU memory (see the log); a smaller picture needs less")
					: fmt::format("The scene did not get ready for rays in time ({} meshes and {} materials are still on their way): try again once it has loaded",
						rays.MeshesWaiting, rays.MaterialsWaiting));
			}
			// Temporal anti-aliasing: the mean of the jitter's phases of the complete view, as the viewport shows a still view once it
			// settled. A frame still incomplete starts the history again (the capture's targets are released after each picture,
			// so each one starts it anyway), so the picture blends complete frames only.
			const bool temporalPending = !contentPending && stats.TemporalAntiAliasing && stats.TemporalFrames < c_TemporalSettleFrames
				&& progress.TemporalFrames < c_MaxCaptureTemporalFrames;
			// Spatial screen-space reflections read the previous frame's color, which a view's first frame lacks.
			const bool reflectionsPending = !contentPending && stats.ScreenSpaceReflectionsPending && progress.ReflectionFrames < c_MaxCaptureReflectionFrames;
			bool lightPending = false;
			if (request.ReadLight)
			{
				// The light of complete frames only, one after another: each has the jitter's next phase.
				if (contentPending)
					progress.Light.clear();
				const size_t wanted = GetLightFrameCount(request.Size, stats, pathTraced);
				if (!contentPending && !reflectionsPending && !samplesPending && !(pathTraced && temporalPending) && progress.Light.size() < wanted)
				{
					Scope<TextureReadback> readback = TextureReadback::Create(renderer->GetSceneRenderer().GetHDRTexture(), {}, &error);
					if (!readback)
					{
						renderer->ReleaseTargets();
						return EditorCommandResult::Fail(fmt::format("Reading the picture's light back failed: {}", error));
					}
					progress.Light.push_back({ std::move(readback), stats.PreExposure });
				}
				lightPending = progress.Light.size() < wanted;
			}
			if (contentPending || temporalPending || reflectionsPending || samplesPending || lightPending)
			{
				if (contentPending)
					renderer->GetSceneRenderer().ResetHistory();
				progress.MotionFrames += motionPending ? 1 : 0;
				progress.LightingFrames += lightingPending ? 1 : 0;
				progress.ExposureFrames += exposurePending ? 1 : 0;
				progress.GIFrames += giPending ? 1 : 0;
				progress.RaySceneFrames += raysPending ? 1 : 0;
				progress.PathFrames += samplesPending ? 1 : 0;
				progress.TemporalFrames += temporalPending ? 1 : 0;
				progress.ReflectionFrames += reflectionsPending ? 1 : 0;
				progress.TextFrames += textPending ? 1 : 0;
				progress.AssetFrames += assetsPending ? 1 : 0;
				progress.MipFrames += mipsPending ? 1 : 0;
				progress.PoseFrames += posesPending ? 1 : 0;
				progress.InstanceFrames += instancesPending ? 1 : 0;
				return std::nullopt;
			}
			if (request.ReadLight)
			{
				renderer->ReleaseTargets();
				progress.LightTaken = true;
				progress.View = std::move(*view);
				progress.Submitted = std::chrono::steady_clock::now();
				return std::nullopt;
			}
			progress.Readback = TextureReadback::Create(renderer->GetOutputTexture(), {}, &error);
			if (SceneRenderer::IsGlobalIlluminationView(GetLightingView(progress.DebugView)))
				progress.GlobalIllumination = DescribeGlobalIllumination(renderer->GetSceneRenderer());
			// Captures are occasional and may be large: their render targets are not kept between them. A lighting view's
			// statistics of this frame come back with its image, read back with the targets' readbacks: they are released once
			// those arrived (ContinueCapture), so the statistics describe the captured image, never an earlier frame.
			progress.LightingStatsPending = progress.Readback && GetLightingView(progress.DebugView) != SceneLightingView::None
				&& !SceneRenderer::IsGlobalIlluminationOverlayView(GetLightingView(progress.DebugView));
			if (!progress.LightingStatsPending)
				renderer->ReleaseTargets();
			if (!progress.Readback)
				return EditorCommandResult::Fail(fmt::format("Reading the capture back failed: {}", error));
			progress.View = std::move(*view);
			progress.Submitted = std::chrono::steady_clock::now();
			return std::nullopt;
		}

		// Later polls: wait for the GPU copy, encode the image on a worker thread (PNG compression and Base64 of a large
		// image take long enough to hitch the editor), save it on an I/O thread when asked to, then report.
		std::optional<EditorCommandResult> ContinueCapture(EditorContext& context, const CaptureRequest& request, CaptureProgress& progress)
		{
			// The targets a lighting view's capture kept for its statistics: released once they arrived, or when the capture fails.
			const auto releaseTargets = [&context, &request, &progress]()
			{
				if (!progress.LightingStatsPending)
					return;
				if (ViewportRenderer* renderer = GetCaptureRenderer(context, request, progress))
					renderer->ReleaseTargets();
				progress.LightingStatsPending = false;
			};
			if (!progress.Encoded)
			{
				if (!progress.Readback->IsReady())
				{
					if (std::chrono::steady_clock::now() - progress.Submitted > c_CaptureReadbackTimeout)
					{
						releaseTargets();
						return EditorCommandResult::Fail(fmt::format("The GPU did not finish the capture within {} seconds", c_CaptureReadbackTimeout.count()));
					}
					return std::nullopt;
				}
				// The GPU finished the capture: its GPU times are known once the profiler resolved its frame (a frame or two).
				if (progress.RenderStats.is_null())
				{
					ViewportRenderer* renderer = GetCaptureRenderer(context, request, progress);
					SceneRenderer& sceneRenderer = renderer->GetSceneRenderer();
					sceneRenderer.ResolveGPUStats(false);
					// The capture renderer renders no frame while the capture waits: its shadows view's counts are read here.
					sceneRenderer.ResolveShadowViewStats();
					const SceneRendererGPUStats& gpu = sceneRenderer.GetGPUStats();
					// The GPU-driven path's counts come back with the frame's culling counters: the capture waits for those too, and
					// for the shadows view's.
					const bool timesKnown = !Renderer::GetGPUProfiler().IsEnabled() || (gpu.HasTimes && gpu.Frame >= progress.RenderFrame);
					const bool countsKnown = !progress.Stats.GPUDriven || (gpu.HasCounters && gpu.CountersRender >= progress.RenderCount);
					const bool shadowsKnown = progress.DebugView != ViewportDebugView::Shadows || sceneRenderer.GetShadowViewStats().Render >= progress.RenderCount;
					// The lighting view's statistics of the captured frame come back with it (ResolveGPUStats polled them).
					const std::optional<LightingViewStats>& lighting = sceneRenderer.GetLightingViewStats();
					const bool lightingKnown = !progress.LightingStatsPending || (lighting && lighting->Render >= progress.RenderCount);
					if (!(timesKnown && countsKnown && shadowsKnown && lightingKnown) && progress.GPUStatsPolls++ < c_MaxCaptureGPUStatsPolls)
						return std::nullopt;
					progress.ShadowView = sceneRenderer.GetShadowViewStats();
					progress.ShadowViewComplete = shadowsKnown;
					if (progress.LightingStatsPending)
					{
						// Those of another frame (a use of the capture renderer in between) are not reported.
						if (lighting && lighting->Render == progress.RenderCount)
							progress.LightingStats = lighting;
						releaseTargets();
					}
					SceneRendererGPUStats known = gpu;
					if (!(gpu.HasTimes && gpu.Frame >= progress.RenderFrame))
					{
						known.HasTimes = false;
						known.StageMs.clear();
						known.BusyMs = 0.0f;
					}
					if (!(gpu.HasCounters && gpu.CountersRender >= progress.RenderCount))
						known.HasCounters = false;
					progress.RenderStats = DescribeRenderStats(progress.Stats, known);
				}
				Ref<EncodedImage> encoded = CreateRef<EncodedImage>();
				if (!progress.Readback->GetResult(encoded->Image))
				{
					releaseTargets();
					return EditorCommandResult::Fail("Mapping the captured image failed");
				}
				progress.Readback.reset();
				progress.Encoded = encoded;
				progress.EncodeJob = SubmitEncodePNG(encoded, true);
				return std::nullopt;
			}

			if (!progress.EncodeJob.IsComplete())
				return std::nullopt;
			EncodedImage& encoded = *progress.Encoded;
			if (!encoded.Error.empty())
				return EditorCommandResult::Fail(encoded.Error);
			if (!request.Path.empty() && !progress.SaveStarted)
			{
				progress.SaveStarted = true;
				progress.SaveJob = SubmitSavePNG(progress.Encoded, request.Path, request.Overwrite);
				return std::nullopt;
			}
			if (!progress.SaveJob.IsComplete())
				return std::nullopt;
			if (!encoded.SaveError.empty())
				return EditorCommandResult::Fail(encoded.SaveError);

			nlohmann::json result = {
				{ "Image", { { "MimeType", "image/png" }, { "Data", std::move(encoded.Base64) } } },
				{ "width", encoded.Image.Width },
				{ "height", encoded.Image.Height },
				{ "camera", request.OwnCamera.IsSet() ? "custom" : (progress.View.FromScene ? "scene" : "editor") },
				{ "view", DescribeView(progress.View.Camera) },
				// The Scene view's view whose camera, settings and quality it started from (null for the scene's camera).
				{ "sceneView", request.Camera == ViewportCameraSource::Scene ? nlohmann::json() : nlohmann::json(request.View) },
				{ "waitedFrames", std::max({ progress.TextFrames, progress.AssetFrames, progress.MipFrames, progress.PoseFrames, progress.InstanceFrames,
					progress.MotionFrames, progress.TemporalFrames, progress.LightingFrames, progress.ExposureFrames,
					progress.ReflectionFrames, progress.GIFrames, progress.RaySceneFrames, progress.PathFrames }) },
				{ "temporalFrames", progress.Stats.TemporalFrames },
				{ "overlays", progress.Overlays },
				{ "pendingAssets", progress.PendingAssets },
				{ "texturesBelowWanted", progress.TexturesBelowWanted },
				{ "stalePoses", progress.StalePoses },
				{ "pendingTextGlyphs", progress.PendingTextGlyphs },
				{ "localShadowViewsPending", progress.LocalShadowViewsPending },
				{ "reflectionProbesPending", progress.ReflectionProbesPending },
				{ "preExposureSettled", progress.Stats.PreExposureSettled },
				{ "globalIlluminationSettled", progress.Stats.GlobalIlluminationSettled },
				{ "previewLighting", progress.PreviewLighting },
				{ "prefabEdit", progress.PrefabEdit },
				{ "screenSpaceTexts", progress.ScreenSpaceTexts },
				{ "hiddenScreenSpaceTexts", progress.HiddenScreenSpaceTexts },
				{ "ui", { { "canvases", progress.UI.Canvases }, { "hiddenCanvases", progress.UI.HiddenCanvases },
					{ "excludedCanvases", progress.UI.ExcludedCanvases }, { "elements", progress.UI.Elements },
					{ "drawCalls", progress.UI.DrawCalls }, { "pendingGlyphs", progress.UI.PendingGlyphs } } },
				{ "debugView", DescribeDebugView(progress.DebugView, progress.DebugViewStats, progress.TintedEntities,
					progress.DebugView == ViewportDebugView::Shadows ? &progress.ShadowView : nullptr, progress.ShadowViewComplete, progress.LightingStats,
					progress.GlobalIllumination, progress.DebugView == ViewportDebugView::PathTraced
						? DescribePathTracing(progress.Stats, progress.TexturesBelowWanted, request.PathSamples) : nlohmann::json()) },
				{ "renderStats", std::move(progress.RenderStats) },
				{ "screenSpaceReflectionsPending", progress.Stats.ScreenSpaceReflectionsPending },
				{ "tracedReflectionsPending", progress.Stats.TracedReflectionsPending },
				{ "renderer", request.Renderer.ToJson() }
			};
			if (!progress.View.Notice.empty())
				result["notice"] = progress.View.Notice;
			if (!request.Path.empty())
				result["path"] = FileSystem::ToUTF8(request.Path);
			result["incomplete"] = ListIncompleteCapture(result, progress.Stats);
			result["complete"] = result["incomplete"].empty();
			return EditorCommandResult::Ok(std::move(result));
		}

		// What the picture shows and where it is saved, as viewport.capture and viewport.comparePathTraced share it: camera, view, overlays,
		// position, target, fov, waitForAssets, quality, path and overwrite.
		void ReadCaptureView(EditorContext& context, const nlohmann::json& parameters, CommandArguments& arguments, CaptureRequest& request)
		{
			const std::string camera = arguments.GetString("camera", "");
			if (camera == "editor")
				request.Camera = ViewportCameraSource::Editor;
			else if (camera == "scene")
				request.Camera = ViewportCameraSource::Scene;
			else if (arguments.Has("camera"))
				arguments.SetError("Parameter 'camera' must be \"editor\" or \"scene\"");
			request.View = ReadViewParameter(context, arguments);
			if (arguments.Has("view") && request.Camera == ViewportCameraSource::Scene && arguments.IsValid())
				arguments.SetError("Parameter 'view' picks one of the Scene view's views: it does not apply to camera \"scene\"");
			if (arguments.Has("overlays"))
				request.Overlays = arguments.GetBool("overlays", true);
			request.OwnCamera.Position = ReadVec3(parameters, arguments, "position");
			request.OwnCamera.Target = ReadVec3(parameters, arguments, "target");
			request.OwnCamera.FOV = ReadNumber(parameters, arguments, "fov", EditorCamera::c_MinFOV, EditorCamera::c_MaxFOV);
			request.WaitForAssets = arguments.GetBool("waitForAssets", true);
			if (arguments.IsValid() && request.OwnCamera.IsSet())
			{
				EditorCamera check = context.GetViewport().GetView(request.View).GetCamera();
				if (request.Camera == ViewportCameraSource::Scene)
					arguments.SetError("position, target and fov set a camera of the capture's own: they cannot be combined with camera \"scene\"");
				else if (!request.OwnCamera.Apply(check))
					arguments.SetError(fmt::format("Parameters 'position' and 'target' must be between {} and {} apart", EditorCamera::c_MinDistance, EditorCamera::c_MaxDistance));
			}
			if (arguments.Has("quality"))
			{
				request.Quality = ViewportQualityFromString(arguments.GetString("quality"));
				if (!request.Quality && arguments.IsValid())
					arguments.SetError("Parameter 'quality' must be \"project\", \"low\", \"medium\", \"high\" or \"ultra\"");
			}
			request.Overwrite = arguments.GetBool("overwrite", false);
			if (arguments.Has("path"))
			{
				const std::string path = arguments.GetString("path");
				std::string error;
				if (arguments.IsValid())
				{
					if (std::optional<std::filesystem::path> resolved = ResolveOutputPath(context, path, ".png", request.Overwrite, &error))
						request.Path = std::move(*resolved);
					else
						arguments.SetError(fmt::format("Parameter 'path': {}", error));
				}
			}
		}

		// The size of a picture asked for with these sides (0: not given).
		glm::uvec2 ResolveCaptureSize(EditorContext& context, const CaptureRequest& request, int64_t width, int64_t height)
		{
			// The size: as given, the missing side from the viewport's aspect ratio, or the viewport's own size. The scene's
			// camera takes the Game view's when it keeps an aspect ratio or a size: its fixed size, else its image's (or the
			// default width at its aspect ratio while it is hidden).
			float aspectRatio = context.GetViewport().GetView(request.View).GetAspectRatio();
			glm::uvec2 viewportSize = context.GetViewport().GetView(request.View).GetSize();
			if (request.Camera == ViewportCameraSource::Scene)
			{
				const GameViewSettings& gameView = context.GetViewport().GetToolSettings().GameView;
				const std::optional<glm::uvec2> gameRequest = context.GetGameWindow().GetRequestedResolution();
				if (const std::optional<float> gameAspect = GetGameViewAspectRatio(gameView, gameRequest))
				{
					aspectRatio = *gameAspect;
					const glm::uvec2 shown = context.GetViewport().GetGameViewSize();
					const std::optional<glm::uvec2> fixed = GetGameViewFixedSize(gameView, gameRequest);
					viewportSize = fixed ? *fixed : (shown.x > 0 && shown.y > 0 ? shown
						: glm::uvec2(EditorViewport::c_DefaultWidth, static_cast<uint32_t>(std::lround(EditorViewport::c_DefaultWidth / *gameAspect))));
				}
			}
			int64_t captureWidth = width;
			int64_t captureHeight = height;
			if (width == 0 && height == 0)
			{
				captureWidth = viewportSize.x > 0 ? viewportSize.x : EditorViewport::c_DefaultWidth;
				captureHeight = viewportSize.y > 0 ? viewportSize.y : EditorViewport::c_DefaultHeight;
			}
			else if (height == 0)
			{
				captureHeight = static_cast<int64_t>(std::lround(static_cast<double>(width) / aspectRatio));
			}
			else if (width == 0)
			{
				captureWidth = static_cast<int64_t>(std::lround(static_cast<double>(height) * aspectRatio));
			}
			const int64_t deviceLimit = static_cast<int64_t>(Renderer::GetGraphicsDevice().GetInfo().MaxTextureDimension2D);
			const int64_t limit = std::min(c_MaxCaptureSize, deviceLimit);
			// Larger images (a viewport on a very large display) shrink to the limit, keeping their shape.
			const int64_t largest = std::max(captureWidth, captureHeight);
			if (largest > limit)
			{
				const double scale = static_cast<double>(limit) / static_cast<double>(largest);
				captureWidth = static_cast<int64_t>(std::lround(static_cast<double>(captureWidth) * scale));
				captureHeight = static_cast<int64_t>(std::lround(static_cast<double>(captureHeight) * scale));
			}
			return glm::uvec2(static_cast<uint32_t>(std::clamp<int64_t>(captureWidth, 1, limit)), static_cast<uint32_t>(std::clamp<int64_t>(captureHeight, 1, limit)));
		}

		// viewport.comparePathTraced: the normal picture, then the path-traced one of the same view, then how far they lie apart.
		struct ComparisonRequest
		{
			CaptureRequest Normal;
			CaptureRequest PathTraced;
			float RangeStops = 1.0f;
			PictureComparison::DifferenceColors Colors;
		};

		// The scene a picture shows, to tell whether the next one shows it unchanged. The previews of effects, which paths do not meet,
		// are no change; what no undo step records (a paused game's sky) the path-traced picture notices by starting again.
		struct ComparedScene
		{
			std::weak_ptr<Scene> Shown;
			uint64_t PlaySession = 0; // 0: editing
			uint64_t FixedSteps = 0;
			uint64_t UndoRecords = 0;
			uint64_t UndoSerial = 0;
			uint64_t TransformsVersion = 0;
			std::vector<RenderData::LightRecord> Lights; // The drawn point, spot and rect lights that components hold
		};

		template<typename Function>
		void ForEachComponentLight(Scene& scene, const Function& function)
		{
			const RenderScene* renderScene = RenderScene::Find(scene);
			if (!renderScene)
				return;
			const RenderLights& lights = renderScene->GetLights();
			const std::span<const RenderData::LightRecord> records = lights.GetRecords();
			for (uint32_t index = 0; index < records.size(); index++)
			{
				if (records[index].SpotAngles.z == RenderData::c_LightRecordDrawn && lights.GetEntity(index) != entt::null)
					function(records[index]);
			}
		}

		ComparedScene DescribeComparedScene(EditorContext& context)
		{
			Scene& scene = *context.GetActiveScene();
			ComparedScene shown;
			shown.Shown = context.GetActiveScene();
			shown.PlaySession = context.IsPlaying() ? context.GetPlaySession() : 0;
			shown.FixedSteps = scene.GetFixedStepCount();
			shown.UndoRecords = context.GetUndoStack().GetRecordCount();
			shown.UndoSerial = context.GetUndoStack().GetLatestSerial();
			shown.TransformsVersion = scene.GetTransformsVersion();
			ForEachComponentLight(scene, [&shown](const RenderData::LightRecord& light) { shown.Lights.push_back(light); });
			return shown;
		}

		// Another scene, or another run of the game: no picture of the first can be taken any more.
		bool IsOtherScene(EditorContext& context, const ComparedScene& shown)
		{
			return shown.Shown.lock() != context.GetActiveScene() || shown.PlaySession != (context.IsPlaying() ? context.GetPlaySession() : 0);
		}

		bool HasSceneChanged(EditorContext& context, const ComparedScene& shown)
		{
			Scene& scene = *context.GetActiveScene();
			if (shown.FixedSteps != scene.GetFixedStepCount() || shown.UndoRecords != context.GetUndoStack().GetRecordCount()
				|| shown.UndoSerial != context.GetUndoStack().GetLatestSerial() || shown.TransformsVersion != scene.GetTransformsVersion())
				return true;
			// Records are plain floats without padding, compared as they lie in memory.
			size_t count = 0;
			bool same = true;
			ForEachComponentLight(scene, [&](const RenderData::LightRecord& light)
			{
				same = same && count < shown.Lights.size() && std::memcmp(&light, &shown.Lights[count], sizeof(light)) == 0;
				count++;
			});
			return !same || count != shown.Lights.size();
		}

		struct ComparisonProgress
		{
			CaptureProgress Normal;
			CaptureProgress PathTraced;
			std::optional<ComparedScene> Compared; // Since the first frame of the normal picture's light
			std::optional<uint64_t> PathRestarts;  // PathTracingStats::Restarts when the samples began
			uint32_t Restarts = 0;                 // Times both pictures were begun again
			// Shared with the job that compares them.
			struct Work
			{
				struct Picture
				{
					std::vector<ReadbackImage> Frames;
					std::vector<float> PreExposures;
				};
				Picture Normal;
				Picture PathTraced;
				std::optional<PictureComparison::Result> Result;
				std::string Error;
			};
			Ref<Work> Shared;
			JobHandle CompareJob;
			Ref<EncodedImage> Encoded; // The difference picture
			JobHandle EncodeJob;
			JobHandle SaveJob;
			bool SaveStarted = false;
		};

		// The evenly weighed average of a picture's frames; any thread.
		std::optional<PictureComparison::Light> AverageLight(ComparisonProgress::Work::Picture& picture, std::string* outError)
		{
			PictureComparison::Light average;
			const float share = 1.0f / static_cast<float>(picture.Frames.size());
			for (size_t frame = 0; frame < picture.Frames.size(); frame++)
			{
				const std::optional<PictureComparison::Light> light = PictureComparison::ReadLight(picture.Frames[frame], picture.PreExposures[frame], outError);
				picture.Frames[frame] = {};
				if (!light)
					return std::nullopt;
				if (!PictureComparison::AddLight(average, *light, share))
				{
					*outError = "the picture's frames differ in size";
					return std::nullopt;
				}
			}
			return average;
		}

		// Moves a picture's frames to the job's data; false when one cannot be mapped.
		bool TakeLight(CaptureProgress& progress, ComparisonProgress::Work::Picture& picture)
		{
			for (LightFrame& frame : progress.Light)
			{
				if (!frame.Readback->GetResult(picture.Frames.emplace_back()))
					return false;
				picture.PreExposures.push_back(frame.PreExposure);
			}
			progress.Light.clear();
			return true;
		}

		bool IsLightReady(const CaptureProgress& progress)
		{
			return std::all_of(progress.Light.begin(), progress.Light.end(), [](const LightFrame& frame) { return frame.Readback->IsReady(); });
		}

		// What a comparison's picture lacks, by the names viewport.capture gives them; the path-traced picture's own under /pathTraced,
		// where the comparison's answer has them.
		nlohmann::json ListIncompletePicture(const CaptureProgress& progress, uint32_t samples)
		{
			const nlohmann::json pathTracing = DescribePathTracing(progress.Stats, progress.TexturesBelowWanted, samples);
			nlohmann::json debugView = nlohmann::json::object();
			if (progress.DebugView == ViewportDebugView::PathTraced)
				debugView["pathTracing"] = pathTracing;
			nlohmann::json described = {
				{ "pendingAssets", progress.PendingAssets },
				{ "texturesBelowWanted", progress.TexturesBelowWanted },
				{ "stalePoses", progress.StalePoses },
				{ "pendingTextGlyphs", progress.PendingTextGlyphs },
				{ "ui", { { "pendingGlyphs", progress.UI.PendingGlyphs } } },
				{ "localShadowViewsPending", progress.LocalShadowViewsPending },
				{ "reflectionProbesPending", progress.ReflectionProbesPending },
				{ "renderStats", { { "deferredInstanceBytes", progress.Stats.DeferredInstanceBytes } } },
				{ "previewLighting", progress.PreviewLighting },
				{ "prefabEdit", progress.PrefabEdit },
				{ "debugView", std::move(debugView) } };
			if (!progress.View.Notice.empty())
				described["notice"] = progress.View.Notice;
			nlohmann::json incomplete = ListIncompleteCapture(described, progress.Stats);
			constexpr std::string_view c_CapturePlace = "/debugView/pathTracing/";
			for (nlohmann::json& name : incomplete)
			{
				const std::string place = name.get<std::string>();
				if (place.starts_with(c_CapturePlace))
					name = fmt::format("/pathTraced/{}", place.substr(c_CapturePlace.size()));
			}
			return incomplete;
		}

		// Takes a comparison's pictures, the normal one first: false while they are on their way or in `outFailed`'s case.
		bool TakeComparedPictures(EditorContext& context, ComparisonRequest& request, ComparisonProgress& progress, std::optional<EditorCommandResult>& outFailed)
		{
			const auto fail = [&](std::string error)
			{
				for (CaptureProgress* picture : { &progress.Normal, &progress.PathTraced })
				{
					ViewportRenderer* renderer = picture->Rendered && !picture->LightTaken
						? GetCaptureRenderer(context, picture == &progress.Normal ? request.Normal : request.PathTraced, *picture) : nullptr;
					if (renderer)
						renderer->ReleaseTargets();
				}
				outFailed = EditorCommandResult::Fail(std::move(error));
				return false;
			};
			if (context.IsPlaying() && !context.IsPaused())
				return fail("The game started to run while its pictures were taken: they would show different moments. Pause it first (play.pause)");
			if (progress.Compared && IsOtherScene(context, *progress.Compared))
				return fail("Another scene was shown before both pictures were taken: ask again");

			CaptureProgress& picture = progress.Normal.LightTaken ? progress.PathTraced : progress.Normal;
			outFailed = StartCapture(context, progress.Normal.LightTaken ? request.PathTraced : request.Normal, picture);
			if (outFailed)
				return false;
			if (!progress.Normal.LightTaken && progress.Normal.Light.empty())
				progress.Compared.reset();
			else if (!progress.Compared)
				progress.Compared = DescribeComparedScene(context);
			// The view stays the one the command found, whatever becomes of the camera.
			if (progress.Normal.LightTaken && !request.PathTraced.FixedView)
				request.Normal.FixedView = request.PathTraced.FixedView = progress.Normal.View;
			if (progress.PathTraced.PathStart && !progress.PathRestarts)
				progress.PathRestarts = progress.PathTraced.Stats.PathTracing.Restarts;
			if (progress.Compared && (HasSceneChanged(context, *progress.Compared)
				|| (progress.PathRestarts && *progress.PathRestarts != progress.PathTraced.Stats.PathTracing.Restarts)))
			{
				// The pictures would show the scene before and after a change: both again.
				if (progress.Restarts == c_MaxComparisonRestarts)
					return fail("The scene kept changing between the two pictures: ask again when nothing moves");
				ComparisonProgress again;
				again.Restarts = progress.Restarts + 1;
				again.PathTraced.SwitchedRenderer = std::move(progress.PathTraced.SwitchedRenderer);
				if (again.PathTraced.SwitchedRenderer)
					again.PathTraced.SwitchedRenderer->ReleaseTargets();
				progress = std::move(again);
				return false;
			}
			return progress.PathTraced.LightTaken;
		}

		std::optional<EditorCommandResult> ContinueComparison(EditorContext& context, ComparisonRequest& request, ComparisonProgress& progress)
		{
			if (!progress.PathTraced.LightTaken)
			{
				std::optional<EditorCommandResult> failed;
				TakeComparedPictures(context, request, progress, failed);
				return failed;
			}
			if (!progress.Shared)
			{
				if (!IsLightReady(progress.Normal) || !IsLightReady(progress.PathTraced))
				{
					if (std::chrono::steady_clock::now() - progress.PathTraced.Submitted > c_CaptureReadbackTimeout)
						return EditorCommandResult::Fail(fmt::format("The GPU did not finish the pictures within {} seconds", c_CaptureReadbackTimeout.count()));
					return std::nullopt;
				}
				auto work = CreateRef<ComparisonProgress::Work>();
				if (!TakeLight(progress.Normal, work->Normal) || !TakeLight(progress.PathTraced, work->PathTraced))
					return EditorCommandResult::Fail("Mapping the pictures failed");
				progress.Shared = work;
				progress.CompareJob = JobSystem::Submit([work, range = request.RangeStops, colors = request.Colors]()
				{
					const std::optional<PictureComparison::Light> normal = AverageLight(work->Normal, &work->Error);
					const std::optional<PictureComparison::Light> traced = AverageLight(work->PathTraced, &work->Error);
					if (normal && traced)
						work->Result = PictureComparison::Compare(*normal, *traced, range, colors, &work->Error);
				});
				return std::nullopt;
			}
			if (!progress.Encoded)
			{
				if (!progress.CompareJob.IsComplete())
					return std::nullopt;
				if (!progress.Shared->Result)
					return EditorCommandResult::Fail(fmt::format("Comparing the pictures failed: {}", progress.Shared->Error));
				progress.Encoded = CreateRef<EncodedImage>();
				progress.Encoded->Image = std::move(progress.Shared->Result->Difference);
				progress.EncodeJob = SubmitEncodePNG(progress.Encoded, true);
				return std::nullopt;
			}
			if (!progress.EncodeJob.IsComplete())
				return std::nullopt;
			EncodedImage& encoded = *progress.Encoded;
			if (!encoded.Error.empty())
				return EditorCommandResult::Fail(encoded.Error);
			const std::filesystem::path& path = request.Normal.Path;
			if (!path.empty() && !progress.SaveStarted)
			{
				progress.SaveStarted = true;
				progress.SaveJob = SubmitSavePNG(progress.Encoded, path, request.Normal.Overwrite);
				return std::nullopt;
			}
			if (!progress.SaveJob.IsComplete())
				return std::nullopt;
			if (!encoded.SaveError.empty())
				return EditorCommandResult::Fail(encoded.SaveError);

			const PictureComparison::Result& compared = *progress.Shared->Result;
			const PictureComparison::Area& furthest = compared.Furthest;
			const uint32_t samples = request.PathTraced.PathSamples;
			const nlohmann::json normalLacks = ListIncompletePicture(progress.Normal, samples);
			const nlohmann::json tracedLacks = ListIncompletePicture(progress.PathTraced, samples);
			nlohmann::json pathTraced = DescribePathTracing(progress.PathTraced.Stats, progress.PathTraced.TexturesBelowWanted, samples);
			pathTraced["meanNits"] = compared.ReferenceMeanNits;
			pathTraced["incomplete"] = tracedLacks;
			nlohmann::json result = {
				{ "Image", { { "MimeType", "image/png" }, { "Data", std::move(encoded.Base64) } } },
				{ "width", encoded.Image.Width },
				{ "height", encoded.Image.Height },
				{ "camera", request.Normal.OwnCamera.IsSet() ? "custom" : (progress.Normal.View.FromScene ? "scene" : "editor") },
				{ "view", DescribeView(progress.Normal.View.Camera) },
				{ "error", { { "areas", compared.AreaError }, { "pixels", compared.PixelError } } },
				{ "bias", compared.Bias },
				{ "colorBias", ToJson(compared.ColorBias) },
				{ "stops", { { "median", compared.MedianStops }, { "p95", compared.P95Stops }, { "range", request.RangeStops }, { "beyondRange", compared.BeyondRange } } },
				{ "bright", { { "limitNits", compared.BrightLimitNits }, { "areas", compared.BrightShare } } },
				{ "furthest", { { "x", furthest.Center.x }, { "y", furthest.Center.y }, { "nits", furthest.Nits }, { "pathTracedNits", furthest.ReferenceNits },
					{ "stops", furthest.Stops } } },
				{ "normal", { { "meanNits", compared.MeanNits }, { "incomplete", normalLacks } } },
				{ "pathTraced", std::move(pathTraced) },
				{ "complete", normalLacks.empty() && tracedLacks.empty() }
			};
			if (!progress.Normal.View.Notice.empty())
				result["notice"] = progress.Normal.View.Notice;
			if (!path.empty())
				result["path"] = FileSystem::ToUTF8(path);
			return EditorCommandResult::Ok(std::move(result));
		}

	}

	nlohmann::json ListIncompleteCapture(const nlohmann::json& result, const SceneRendererStats& stats)
	{
		nlohmann::json incomplete = nlohmann::json::array();
		const auto note = [&incomplete](bool pending, const char* pointer)
		{
			if (pending)
				incomplete.push_back(pointer);
		};
		note(result["pendingAssets"].get<uint32_t>() > 0, "/pendingAssets");
		note(result["texturesBelowWanted"].get<uint32_t>() > 0, "/texturesBelowWanted");
		note(result["stalePoses"].get<uint32_t>() > 0, "/stalePoses");
		note(result["pendingTextGlyphs"].get<uint32_t>() > 0, "/pendingTextGlyphs");
		note(result["ui"]["pendingGlyphs"].get<uint32_t>() > 0, "/ui/pendingGlyphs");
		note(result["localShadowViewsPending"].get<uint32_t>() > 0, "/localShadowViewsPending");
		note(result["reflectionProbesPending"].get<uint32_t>() > 0, "/reflectionProbesPending");
		note(result["renderStats"].value("deferredInstanceBytes", uint64_t(0)) > 0, "/renderStats/deferredInstanceBytes");
		note(!stats.PreExposureSettled, "/preExposureSettled");
		note(!stats.GlobalIlluminationSettled, "/globalIlluminationSettled");
		// A prefab in prefab edit mode is shown under the preview sun and sky on purpose: that is its finished picture.
		note(result["previewLighting"].get<bool>() && !result.value("prefabEdit", false), "/previewLighting");
		note(stats.TemporalAntiAliasing && stats.TemporalFrames < c_TemporalSettleFrames, "/temporalFrames");
		note(stats.ScreenSpaceReflectionsPending, "/screenSpaceReflectionsPending");
		note(stats.TracedReflectionsPending, "/tracedReflectionsPending");
		const nlohmann::json& debugView = result["debugView"];
		note(debugView.contains("shadows") && !debugView["shadows"]["complete"].get<bool>(), "/debugView/shadows/complete");
		note(debugView.value("lightingPending", false), "/debugView/lightingPending");
		if (debugView.contains("pathTracing"))
		{
			// What it leaves out of the scene (notShown) no wait would bring.
			const nlohmann::json& path = debugView["pathTracing"];
			note(path["samples"].get<uint32_t>() < path["requestedSamples"].get<uint32_t>(), "/debugView/pathTracing/samples");
			note(path["waitingMeshes"].get<uint32_t>() > 0, "/debugView/pathTracing/waitingMeshes");
			note(path["waitingTextures"].get<uint32_t>() > 0, "/debugView/pathTracing/waitingTextures");
		}
		note(result.contains("notice"), "/notice");
		return incomplete;
	}

	void RegisterViewportCommands(EditorCommandRegistry& registry)
	{
		////////////////////////////////////////////////////////////////////////////////
		// Editor camera
		////////////////////////////////////////////////////////////////////////////////

		registry.Register({ "camera.get",
			"The editor camera: position, target (orbit pivot), forward direction, yaw and pitch in degrees, distance to the target, vertical field of view, clip planes, "
			"fly speed, projection (\"perspective\" or \"orthographic\"; orthographicHeight: the height in world units an orthographic view shows, "
			"2 * distance * tan(fov / 2)), axis (\"free\", or the world axis an axis view looks along: \"top\", \"bottom\", \"front\", \"back\", "
			"\"right\", \"left\") and locked (orbit and fly drags pan instead). Each of the Scene view's views has its own camera: view picks one "
			"(default: the active view), and the answer's view names it.",
			ObjectSchema({ { "view", ViewParameterSchema() } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const uint32_t slot = ReadViewParameter(context, arguments);
				if (!arguments.IsValid())
					return arguments.Fail();
				return EditorCommandResult::Ok(DescribeViewCamera(context.GetViewport().GetView(slot).GetCamera(), slot));
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "camera.set",
			"Moves or configures the editor camera (a view change: no undo step, the scene is unchanged). position + target looks from one point at the other; "
			"otherwise yaw/pitch orbit around the target, distance sets how far the camera is from it, and position or target moves the camera keeping its orientation. "
			"axis looks along a world axis around the target (Blender's numpad views: top looks down from +Y, front along -Z from +Z, right along -X from +X), "
			"turning a perspective view orthographic unless projection is given (orbiting away returns it to perspective); projection sets how the view "
			"projects (an orthographic view shows what the perspective one shows at the target, so switching keeps the framing). "
			"view picks the Scene view's view (default: the active one). Returns the camera like camera.get.",
			ObjectSchema({
				{ "view", ViewParameterSchema() },
				{ "position", Vec3Schema("Camera position in world space") },
				{ "target", Vec3Schema("Point the camera looks at and orbits around") },
				{ "yaw", NumberRangeSchema("Degrees around world +Y; 0 looks along -Z, 90 along -X", -1.0e6, 1.0e6) },
				{ "pitch", NumberRangeSchema("Degrees up (positive) or down (negative)", -EditorCamera::c_MaxPitch, EditorCamera::c_MaxPitch) },
				{ "distance", NumberRangeSchema("Distance from the camera to the target", EditorCamera::c_MinDistance, EditorCamera::c_MaxDistance) },
				{ "fov", NumberRangeSchema("Vertical field of view in degrees", EditorCamera::c_MinFOV, EditorCamera::c_MaxFOV) },
				{ "near", NumberRangeSchema("Near clip plane distance", EditorCamera::c_MinNear, EditorCamera::c_MaxFar) },
				{ "far", NumberRangeSchema("Far clip plane distance (above near)", EditorCamera::c_MinNear, EditorCamera::c_MaxFar) },
				{ "flySpeed", NumberRangeSchema("Fly mode speed in units per second", EditorCamera::c_MinFlySpeed, EditorCamera::c_MaxFlySpeed) },
				{ "projection", ProjectionSchema("\"perspective\" or \"orthographic\"") },
				{ "axis", AxisSchema("Look along a world axis (conflicts with yaw, pitch and position + target), or \"free\" to leave the axis view "
					"keeping the orientation") },
				{ "locked", BoolSchema("Lock the view's rotation: orbit and fly drags pan instead (the quad view's axis views are locked)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const std::optional<glm::vec3> position = ReadVec3(parameters, arguments, "position");
				const std::optional<glm::vec3> target = ReadVec3(parameters, arguments, "target");
				const std::optional<float> yaw = ReadNumber(parameters, arguments, "yaw", -1.0e6f, 1.0e6f);
				const std::optional<float> pitch = ReadNumber(parameters, arguments, "pitch", -EditorCamera::c_MaxPitch, EditorCamera::c_MaxPitch);
				const std::optional<float> distance = ReadNumber(parameters, arguments, "distance", EditorCamera::c_MinDistance, EditorCamera::c_MaxDistance);
				const std::optional<float> fov = ReadNumber(parameters, arguments, "fov", EditorCamera::c_MinFOV, EditorCamera::c_MaxFOV);
				const std::optional<float> nearClip = ReadNumber(parameters, arguments, "near", EditorCamera::c_MinNear, EditorCamera::c_MaxFar);
				const std::optional<float> farClip = ReadNumber(parameters, arguments, "far", EditorCamera::c_MinNear, EditorCamera::c_MaxFar);
				const std::optional<float> flySpeed = ReadNumber(parameters, arguments, "flySpeed", EditorCamera::c_MinFlySpeed, EditorCamera::c_MaxFlySpeed);
				std::optional<CameraProjection> projection;
				if (arguments.Has("projection"))
				{
					projection = CameraProjectionFromString(arguments.GetString("projection"));
					if (!projection && arguments.IsValid())
						return EditorCommandResult::InvalidParameters("Parameter 'projection' must be \"perspective\" or \"orthographic\"");
				}
				std::optional<SceneViewAxis> axis;
				if (arguments.Has("axis"))
				{
					axis = SceneViewAxisFromString(arguments.GetString("axis"));
					if (!axis && arguments.IsValid())
						return EditorCommandResult::InvalidParameters("Parameter 'axis' must be \"free\", \"top\", \"bottom\", \"front\", \"back\", \"right\" or \"left\"");
				}
				const std::optional<bool> locked = arguments.Has("locked") ? std::optional<bool>(arguments.GetBool("locked", false)) : std::nullopt;
				const uint32_t slot = ReadViewParameter(context, arguments);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (position && target && (yaw || pitch || distance))
					return EditorCommandResult::Fail("position and target define the orientation and distance: give either them or yaw, pitch and distance");
				if (axis && *axis != SceneViewAxis::Free && (yaw || pitch || (position && target)))
					return EditorCommandResult::Fail("axis sets the orientation: give either it or yaw, pitch and position + target");

				// Applied to a copy, so a rejected combination changes nothing.
				EditorCamera camera = context.GetViewport().GetView(slot).GetCamera();
				if ((nearClip || farClip) && !camera.SetClipPlanes(nearClip.value_or(camera.GetNear()), farClip.value_or(camera.GetFar())))
				{
					return EditorCommandResult::Fail(fmt::format("near ({}) must be below far ({})", nearClip.value_or(camera.GetNear()),
						farClip.value_or(camera.GetFar())));
				}
				if (fov)
					camera.SetFOV(*fov);
				if (flySpeed)
					camera.SetFlySpeed(*flySpeed);
				if (position && target)
				{
					if (!camera.LookAt(*position, *target))
					{
						return EditorCommandResult::Fail(fmt::format("position and target must be between {} and {} apart", EditorCamera::c_MinDistance,
							EditorCamera::c_MaxDistance));
					}
				}
				else
				{
					if (yaw || pitch)
						camera.SetOrientation(yaw.value_or(camera.GetYaw()), pitch.value_or(camera.GetPitch()));
					if (distance)
						camera.SetDistance(*distance);
					if (position)
						camera.SetPosition(*position);
					else if (target)
						camera.SetTarget(*target);
				}
				// The axis after the orientation: a free axis keeps what was set; a projection given decides it instead of Auto Perspective.
				if (axis)
					camera.SetAxisView(*axis, !projection);
				if (projection)
					camera.SetProjection(*projection);
				if (locked)
					camera.SetRotationLocked(*locked);
				context.GetViewport().GetView(slot).GetCamera() = camera;
				return EditorCommandResult::Ok(DescribeViewCamera(camera, slot));
			}, EditorCommandKind::Session });

		registry.Register({ "camera.focus",
			"Points the editor camera at entities (with their descendants) and backs it off until their bounds fit the view, keeping its orientation; without entities it frames the whole scene. No undo step. view picks the Scene view's view (default: the active one). Returns the camera like camera.get.",
			ObjectSchema({ { "entities", EntityArraySchema("Entities to frame (default: every active entity)") }, { "view", ViewParameterSchema() } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				std::vector<Entity> entities;
				if (arguments.Has("entities"))
					entities = arguments.GetEntities(*context.GetActiveScene(), "entities");
				const uint32_t slot = ReadViewParameter(context, arguments);
				if (!arguments.IsValid())
					return arguments.Fail();
				SceneView& view = context.GetViewport().GetView(slot);
				if (!view.Focus(context, entities))
					return EditorCommandResult::Fail("Nothing to frame: the scene has no active entities");
				return EditorCommandResult::Ok(DescribeViewCamera(view.GetCamera(), slot));
			}, EditorCommandKind::Session });

		////////////////////////////////////////////////////////////////////////////////
		// Settings
		////////////////////////////////////////////////////////////////////////////////

		registry.Register({ "viewport.getSettings",
			"The viewport's view settings (saved with the project's editor state): which editor overlays are drawn (grid, selectionOutline, sceneGizmos, "
			"stats, rulers; allColliders: collider shapes of every entity instead of only the selection's; joints: physics joints, their anchors and the "
			"selection's whole shapes), previewLighting (editor views light scenes without any light of their own with a preview sun and sky), gameUI (editor views draw the "
			"game's screen-space UI, its HUD text and UI canvases, and a click selects a UI element), canvasMode (the 2D canvas mode for placing game "
			"UI), the gizmo mode and space, whether gizmo drags snap, the snap steps, debugView (\"none\", or \"streaming\" / \"lod\" / \"mip\" / "
			"\"motion\" / \"shadows\": the image colored by streaming state, level of detail, the mip levels textures lack, motion or shadow texels "
			"per pixel; or a lighting view: \"lighting\", \"ao\", \"indirect\", \"luminance\", \"albedo\", or global illumination's \"voxels\", "
			"\"gi\", \"open\", \"probes\"; \"specular\" and \"diffuse\" the light of one kind, \"clusters\" the lights each pixel's light "
			"cluster lists; \"culled\" boxes of what culling left out, \"wireframe\" the triangles' edges; or \"pathTraced\", a path-traced "
			"reference of the scene's light), gameView (the Game view's image: {mode, width, "
			"height}, width and height for mode \"custom\"), pilotGameCamera (the Scene view looks through the scene's primary camera) and editPose "
			"(\"rest\" or \"clipStart\": what skinned characters of the edited scene show while it does not play). Each of the Scene view's views "
			"has its own view settings (the gizmo's, snapping's and the Game view's are shared): view picks one (default: the active view), and "
			"the answer's view names it.",
			ObjectSchema({ { "view", ViewParameterSchema() } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const uint32_t slot = ReadViewParameter(context, arguments);
				if (!arguments.IsValid())
					return arguments.Fail();
				const EditorViewport& viewport = context.GetViewport();
				nlohmann::json result = DescribeViewportSettings(viewport.GetView(slot).GetSettings(), viewport.GetToolSettings());
				result["view"] = slot;
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		const nlohmann::json setSettingsSchema = SetViewportSettingsSchema(ObjectSchema({
			{ "view", ViewParameterSchema() },
			{ "grid", BoolSchema("Draw the grid (the ground, or the plane an axis view faces)") },
			{ "selectionOutline", BoolSchema("Outline the selected entities") },
			{ "sceneGizmos", BoolSchema("Draw light, camera, collider and joint shapes (far away lights and cameras as small icons, joints outside the selection as their anchor)") },
			{ "allColliders", BoolSchema("Draw the collider shapes of every entity; off (the default), only those of the selection and its descendants") },
			{ "joints", BoolSchema("Draw physics joints with the scene gizmos (default on): every joint's anchor, the whole shape of the selection's "
				"joints and of the joints of selected bodies") },
			{ "stats", BoolSchema("Show frame time, draw calls and loading assets over the image") },
			{ "rulers", BoolSchema("Draw the edited scene's rulers (viewport.addRuler); off, only while the Measure tool is on") },
			{ "selectThrough", BoolSchema("A box drawn in the view (a left drag) also selects what lies hidden behind other things, as Blender's X-ray "
				"select (selection.box {through})") },
			{ "previewLighting", BoolSchema("Editor views light scenes without any light of their own (no directional, point, spot or sky light) "
				"with a preview sun and sky (never part of the scene or the game)") },
			{ "gameUI", BoolSchema("Editor views draw the game's screen-space UI (its HUD text and UI canvases), and a click in the view selects "
				"a UI element; off by default so the HUD does not cover the scene") },
			{ "canvasMode", BoolSchema("The 2D canvas mode (edit mode): the viewport shows the selection's UI canvas (else the first) at its reference "
				"aspect ratio through the scene's camera with the game UI, with handles to move and resize UI elements") },
			{ "debugView", DebugViewSchema("Color every view of the viewport: \"streaming\" tints entities whose mesh, material or textures are still "
				"loading (Sulfur; failed ones Cinnabar; entities whose mesh is not there are drawn as boxes), \"lod\" tints entities by the level of "
				"detail they are drawn at (0 to 3+), \"mip\" tints entities with textures by the mip levels their worst texture lacks against what "
				"their view needs (none Malachite, 1 Azurite, 2 Sulfur, 3 or more or still loading Cinnabar), \"motion\" colors every pixel by its motion "
				"since the view's previous frame (hue: the direction, right red, up yellow-green, left cyan, down violet; strength: the speed, full at "
				"16 pixels a frame; still pixels darkened), \"shadows\" colors receivers by screen pixels per shadow texel (green at most 1, yellow 2, "
				"red 4 and more), outlines the sun's cascades and hatches their blend bands, \"lighting\" shades every lit surface white (the light "
				"alone), \"ao\" shows the occlusion that darkens indirect light (white: none), \"indirect\" only the sky's, probes' and reflected light, "
				"\"luminance\" the scene's luminance in EV100 bands (log2 nits + 3; the legend names them), \"albedo\" the base colors with values "
				"below 0.03 marked Azurite and above 0.85 striped Cinnabar, \"voxels\" global illumination's voxels: the scene as the GI sees it, "
				"each surface its voxels' albedo, two-sided voxels (no bounce) Cinnabar, \"gi\" global illumination's diffuse light on white "
				"surfaces (its field near the camera, today's light beyond), \"open\" the share of the sky each surface sees through the world "
				"as gray, \"probes\" its first cascade's probes, dead ones (inside solids) dark red, \"specular\" only the specular light (the "
				"lights' highlights and image light's reflections) and \"diffuse\" only the diffuse light, both without emission and fog, "
				"\"clusters\" how many lights each pixel's light cluster lists (bands: none, 1, 2-3, 4-7, ...; what its shading walks), "
				"\"culled\" the bounds of the mesh renderers in view that culling left out, as boxes over everything: Sulfur those too small "
				"on screen (grown to about 6 pixels across), Cinnabar those hidden behind what is drawn (occlusion culling, on the GPU-driven "
				"path only), \"wireframe\" the edges of every triangle drawn (all levels of detail, skins as posed) over the image, "
				"\"pathTraced\" the scene as a path tracer lights it, a reference to compare the picture with: grainy at first, clean within "
				"seconds while nothing moves (it names over the image what of the scene it leaves out, needs a GPU with "
				"ray tracing and fails without), \"none\" shows the image as rendered") },
			{ "pilotGameCamera", BoolSchema("The Scene view looks through the scene's primary camera, with the editor's overlays (F8)") },
			{ "cellBounds", BoolSchema("While a world is open (or the game streams one), draw the squares of its cells loading (Sulfur), loaded (Ochre) "
				"and unloading (gray) around the camera") },
			{ "navigation", BoolSchema("The NavMesh chip: draw the scene's navigation mesh (its NavMesh Surface's baked asset, navigation.bake) "
				"around the camera whatever is selected (it is drawn anyway while a NavMesh Surface or a NavAgent is the selection's primary "
				"entity): the walkable surface filled in Azurite, its borders as lines, within 150 m") },
			{ "quality", QualitySchema("What the Scene view draws with: the project's Graphics Quality (Renderer.Quality, the default) or a preset "
				"of this editor's for the view (a view setting, saved with the editor's state, no undo step); the Game view and the scene's camera "
				"always draw at the game's: the project's, and while playing the players' options over it") } }));
		registry.Register({ "viewport.setSettings",
			"Changes view settings of the viewport (a view change: no undo step, the scene is unchanged) and returns all of them like viewport.getSettings. "
			"Editor views are the Scene view's editor camera (also while the game plays); the Game view and the scene's camera always show the scene as "
			"the game does. view picks the Scene view's view whose settings change (default: the active one); enum values are matched without "
			"regard to case.",
			setSettingsSchema,
			[setSettingsSchema](EditorContext& context, const nlohmann::json& given)
			{
				// Enum values in any case: "High" and "LOD" read as "high" and "lod".
				nlohmann::json parameters = given;
				MatchEnumCase(setSettingsSchema, parameters);
				CommandArguments arguments(parameters);
				const uint32_t slot = ReadViewParameter(context, arguments);
				if (!arguments.IsValid())
					return arguments.Fail();
				nlohmann::json changes = nlohmann::json::object();
				for (const auto& [parameter, key] : c_ViewportSettingNames)
				{
					if (const auto it = parameters.find(parameter); it != parameters.end())
						changes[key] = *it;
				}
				// Applied to a copy, so an invalid value changes nothing.
				ViewportSettings settings = context.GetViewport().GetView(slot).GetSettings();
				std::string error;
				if (!settings.FromJson(changes, &error))
				{
					// The settings name their values like the saved state does; the parameters are camelCase.
					for (const auto& [parameter, key] : c_ViewportSettingNames)
					{
						const std::string quoted = fmt::format("'{}'", key);
						if (const size_t position = error.find(quoted); position != std::string::npos)
							error.replace(position, quoted.size(), fmt::format("Parameter '{}'", parameter));
					}
					return EditorCommandResult::InvalidParameters(error);
				}
				if (parameters.contains("debugView") && settings.DebugView == ViewportDebugView::PathTraced)
				{
					if (const std::string unavailable = GetPathTracedViewUnavailable(); !unavailable.empty())
						return EditorCommandResult::Fail(unavailable);
				}
				ViewportToolSettings toolSettings = context.GetViewport().GetToolSettings();
				if (!toolSettings.ApplyCommandParameters(parameters, &error))
					return EditorCommandResult::InvalidParameters(error);
				SceneView& sceneView = context.GetViewport().GetView(slot);
				sceneView.GetSettings() = settings;
				if (parameters.contains("debugView"))
					sceneView.SetDebugView(settings.DebugView);
				context.GetViewport().GetToolSettings() = toolSettings;
				// Choosing the 3D cursor as the pivot shows it (where it is: the origin in a scene that never had one), so what turns
				// and scales does so around a point the view draws.
				if (parameters.contains("pivot") && toolSettings.Pivot == TransformPivot::Cursor)
					context.GetSceneCursor().Visible = true;
				nlohmann::json result = DescribeViewportSettings(settings, toolSettings);
				result["view"] = slot;
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Session });

		////////////////////////////////////////////////////////////////////////////////
		// Capture
		////////////////////////////////////////////////////////////////////////////////

		registry.Register(MayDefer({ "viewport.capture",
			"Renders the scene on the next frame and returns the picture as a PNG image, with its width and height. By default it looks like the viewport: "
			"its size (1280x720 while the viewport is hidden), the scene's primary camera while playing (the editor camera otherwise) and the editor overlays "
			"(grid, selection outline, light/camera/collider shapes) for the editor camera; camera \"scene\" takes the Game view's size when it keeps an "
			"aspect ratio or a fixed size (viewport.setSettings gameView). position, target and fov look through a camera of the "
			"capture's own (the editor camera with those changes; camera.get stays as it was): position + target looks from one at the other, either "
			"alone moves the editor camera's view keeping its direction; the result's camera is then \"custom\", and view has the position, forward "
			"direction and fov used. With the editor camera outside play mode, a scene without any light "
			"of its own is lit by preview lighting (previewLighting: true in the result; the game will be unlit; a prefab in prefab edit mode, prefabEdit: true, "
			"gets the preview sun and sky it lacks by design, so it counts as complete) and the game's screen-space text and UI canvases are "
			"hidden (hiddenScreenSpaceTexts and ui.hiddenCanvases count them): see viewport.setSettings, or use camera \"scene\" to see what the game shows. "
			"ui reports the game UI drawn: {canvases, hiddenCanvases, excludedCanvases (hidden for editing, viewport.hide), elements, drawCalls, pendingGlyphs}. Text and UI whose glyphs are still being "
			"prepared delay the picture by a few frames, so they are complete, and so do meshes, materials and textures of the view that are still loading "
			"(waitForAssets, default true: up to about five seconds of frames; waitedFrames counts the extra renders), and textures it draws that still "
			"lack the finer mip levels the view wants (up to about two seconds, as a texture budget may keep them out), and animators that animate only "
			"while seen (WhenVisible) until they show the pose of their time (a few frames, also while paused), and mesh renderers the scene just "
			"gained until they reached the GPU (a few frames for a million; renderStats.deferredInstanceBytes says what still waited), and the "
			"renderer's pre-exposure (the power of two its HDR values are scaled by, chosen from automatic exposure's metering read back frames "
			"later) until it settled (a few frames, also without waitForAssets; preExposureSettled false if it did not within 8), and a scene "
			"drawn with temporal anti-aliasing (PostProcess AntiAliasingMethod TAA), also without waitForAssets, until 8 frames of the complete "
			"view, the mean of its jitter's phases (temporalFrames: the frames the picture's history holds, 0 without it). Reports what was still "
			"loading when the picture was taken (pendingAssets), the textures drawn coarser than the view wants (texturesBelowWanted), animators "
			"drawn with an older pose (stalePoses), glyphs that could not be prepared in time (pendingTextGlyphs) and point and spot lights' shadow "
			"views not drawn (localShadowViewsPending; captures draw them all at once) and reflection probes whose capture was not loaded "
			"(reflectionProbesPending; waited for as assets are, with waitForAssets; captures convert loaded ones at once), and whether spatial "
			"screen-space reflections still lacked a previous frame's color (screenSpaceReflectionsPending), and whether screen-space reflections show "
			"because the scene was not ready for traced ones (tracedReflectionsPending). Every wait is bounded and the "
			"command succeeds when a bound runs out: complete is true when the picture lacks nothing, else incomplete lists the JSON pointers "
			"of the result's fields that say what it lacks (\"/pendingAssets\", \"/preExposureSettled\", \"/temporalFrames\" under TAA, "
			"\"/debugView/shadows/complete\", \"/notice\" when the view fell back to another camera, ...). debugView colors "
			"the picture "
			"by streaming state, level of detail, mip levels, motion or shadow texels, or shows a lighting view (default: the viewport's, "
			"viewport.setSettings) and the result's debugView says what it found: {view, tintedEntities, pendingEntities, failedEntities, "
			"placeholderBoxes, entitiesPerLOD: [LOD0, LOD1, LOD2, LOD3+], lodErrorPixels: [the largest error drawn at each of those, in pixels, "
			"where levels are chosen by their errors; else 0], entitiesPerMipShortfall: [at the wanted level, 1 level coarser, 2, 3+ or loading]} "
			"among the entities in view; with \"shadows\" also shadows: {complete, shadowMapSize, surfaceShare, skyShare, uncoveredShare (of the "
			"image), median/p10/p90PixelsPerTexel, aboveFourShare (of covered receivers), cascades: [{index, near, far, texelSize, screenShare, "
			"median/p10/p90PixelsPerTexel, aboveFourShare}]}; with a lighting view debugView.lighting holds what it measured (EV100 percentiles, "
			"albedo shares, sunToSkyRatio). debugView \"pathTraced\" traces the scene's light paths instead, a reference to judge the picture by: "
			"it waits for samples samples of every pixel (default 256: some grain; 4096 is usually clean, a room lit by small glowing surfaces "
			"needs more) and for the meshes and textures rays meet, "
			"needs a GPU with ray tracing, and debugView.pathTracing says {samples, requestedSamples, maxBounces, waitingMeshes, waitingTextures, "
			"notShown: what this scene has that the view leaves out, e.g. \"clear coat, 4 decals\"; compare "
			"only what it does not name (viewport.comparePathTraced does, in numbers)}; pause a running game first, as every change starts it again. renderStats is what the "
			"captured frame drew, as editor.perf's renderStats without its planes (draws, instances, shadow casters, triangles, proxies, lights, timings), with gpuMs: "
			"the GPU's milliseconds per stage of the captured frame (empty, with gpuStatsFrame null, where the GPU writes no timestamps). quality "
			"draws the picture at a preset (default: the view's); renderStats.quality says what it drew with. "
			"Needs a GPU (fails in editors started with --no-gpu). live: true renders nothing: it reads back what the Scene view (camera "
			"\"editor\") or the Game view (\"scene\") presented, as it played, to see motion (trails, smearing, crawling) at exact steps: arm it "
			"after play.start {paused: true}, then run input.sequence or play.step. It fails when the view does not render, play stops or step "
			"atFixedStep already ran; images: [{fixedSteps, temporalFrames, width, height, path}]. renderer switches techniques of the renderer "
			"for this one picture, to show what they do (SpecularAntiAliasing, SpecularEnergyCompensation, DitherOutput, GPUDriven, "
			"OcclusionCulling, SpatialReflectionResolve, FXAASubpixel 0.75, GlobalIlluminationBounceGain 0 for one bounce, ...): it renders "
			"through a renderer of its own, so no view of the editor or game frame changes; the result's renderer echoes the switches set.",
			ObjectSchema({
				{ "width", IntegerSchema("Image width in pixels; without height the viewport's aspect ratio is kept", c_MinCaptureSize, c_MaxCaptureSize) },
				{ "height", IntegerSchema("Image height in pixels; without width the viewport's aspect ratio is kept", c_MinCaptureSize, c_MaxCaptureSize) },
				{ "camera", { { "type", "string" }, { "enum", { "editor", "scene" } },
					{ "description", "\"editor\": the editor camera; \"scene\": the scene's primary camera (fails without one)" } } },
				{ "view", IntegerSchema("The Scene view's view (1 to 4; default: the active one) whose camera, settings, quality and size the "
					"picture starts from; the answer's sceneView names it (null for camera \"scene\")", 1, EditorViewport::c_MaxViews) },
				{ "overlays", BoolSchema("Draw the editor overlays enabled in the viewport (default: on for the editor camera, off for the scene camera)") },
				{ "position", Vec3Schema("Look from this point (a perspective camera of the capture's own, starting from the view's; the editor camera "
					"does not move)") },
				{ "target", Vec3Schema("Look at this point (a perspective camera of the capture's own, starting from the view's; the editor camera does "
					"not move)") },
				{ "fov", NumberRangeSchema("Vertical field of view in degrees of the capture's own camera", EditorCamera::c_MinFOV, EditorCamera::c_MaxFOV) },
				{ "waitForAssets", BoolSchema("Render again on the following frames while assets of the view are still loading, up to about five seconds, "
					"while textures lack the mip levels the view wants, up to about two, and while new mesh renderers are on their way to the GPU (default "
					"true); false takes the picture at once") },
				{ "debugView", DebugViewSchema("\"streaming\" tints entities by streaming state (pending Sulfur, failed Cinnabar, missing meshes as boxes), "
					"\"lod\" by level of detail, \"mip\" by the mip levels their textures lack, \"motion\" colors pixels by their motion since the capture's "
					"previous frame (rendered twice for it: still scenes show none), \"shadows\" colors receivers by screen pixels per shadow texel and "
					"outlines the cascades; \"lighting\" white surfaces, \"ao\" ambient occlusion, \"indirect\" indirect light only, \"luminance\" EV100 "
					"bands, \"albedo\" base colors (outside 0.03-0.85 marked), each with debugView.lighting: {view, surfaceShare, surfaceEv100 {p05, p50, "
					"p95}, backgroundEv100, value {median, p05} (ao, albedo), belowRangeShare, aboveRangeShare (albedo), sunIlluminance, skyIlluminance "
					"(lux on flat ground), sunToSkyRatio}; \"voxels\" the GI's voxels, with debugView.globalIllumination {ran, settled, voxelLevels, memoryMiB}; \"specular\" and "
					"\"diffuse\" the light of one kind (no emission, no fog), \"clusters\" the lights each pixel's light cluster lists as bands "
					"(none, 1, 2-3, 4-7, ...; debugView.lighting.value: shares of a cluster's capacity); \"culled\" boxes of the mesh renderers in "
					"view that culling left out (too small: Sulfur, about 6 pixels across; hidden behind what is drawn: Cinnabar, the GPU-driven "
					"path's occlusion culling; renderStats.sizeCulledProxies counts the first, occludedProxies all found hidden, also those the "
					"frame drew once more while the camera moves), \"wireframe\" the edges of every "
					"triangle drawn over the image (it needs the device's non-solid fill mode: without it the lines are left out and the log "
					"says why); "
					"\"pathTraced\" the path-traced reference (samples; see the command's description); "
					"\"none\" not at all (default: the viewport's debug view)") },
				{ "samples", IntegerSchema("debugView \"pathTraced\": the samples of every pixel the picture averages (default 256); a 1280x720 "
					"picture takes thousands a second on a fast GPU, a 4K one hundreds: many samples of a large picture take longer than clients wait by "
					"default (StrataCLI: --timeout). After 60 seconds of samples it returns the picture it has", 1, c_MaxCapturePathSamples) },
				{ "quality", QualitySchema("The quality the picture is drawn at (default: the quality of the view it shows: the Scene view's for the "
					"editor camera and cameras of the capture's own, the game's for the scene's camera: the project's, with the players' options "
					"while playing)") },
				{ "path", StringSchema("Also save the PNG to this .png file: relative to the project directory (needs an open project) or absolute; folders are "
					"created, network and device paths are refused") },
				{ "overwrite", BoolSchema("Replace an existing file at path (default false: an existing file is an error)") },
				{ "live", BoolSchema("Return what the view (camera: required) presented, with its history as it is, instead of rendering") },
				{ "atFixedStep", IntegerSchema("live: the first frame the view renders once the game's fixedSteps reached this", 1, c_MaxLiveCaptureStep) },
				{ "frames", IntegerSchema("live: that frame and the next ones, as numbered files beside path above 1 (default 1)", 1, c_MaxLiveCaptureFrames) },
				{ "renderer", CaptureRendererSwitches::GetSchema("Switches of the renderer for this capture alone, named as SceneRendererSpecification's "
					"fields, to show what a technique does (e.g. {\"SpecularAntiAliasing\": false}); the editor's views, other captures and the game "
					"never draw with them. Unset ones keep the capture's own values. Automatic exposure meters each capture alone: compare "
					"switches that change the light with a fixed exposure") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				if (arguments.GetBool("live", false) && arguments.IsValid())
					return StartLiveCapture(context, parameters);
				for (const char* liveOnly : { "atFixedStep", "frames" })
				{
					if (arguments.Has(liveOnly) && arguments.IsValid())
						arguments.SetError(fmt::format("Parameter '{}' needs live: true", liveOnly));
				}
				const int64_t width = arguments.GetInt("width", 0, c_MinCaptureSize, c_MaxCaptureSize);
				const int64_t height = arguments.GetInt("height", 0, c_MinCaptureSize, c_MaxCaptureSize);
				CaptureRequest request;
				ReadCaptureView(context, parameters, arguments, request);
				if (arguments.Has("debugView"))
				{
					request.DebugView = ViewportDebugViewFromString(arguments.GetString("debugView"));
					if (!request.DebugView && arguments.IsValid())
						arguments.SetError("Parameter 'debugView' must be \"none\", \"streaming\", \"lod\", \"mip\", \"motion\", \"shadows\", \"lighting\", "
							"\"ao\", \"indirect\", \"luminance\", \"albedo\", \"voxels\", \"gi\", \"open\", \"probes\", \"specular\", \"diffuse\", "
							"\"clusters\", \"culled\", \"wireframe\" or \"pathTraced\"");
				}
				// The view's path-traced picture is the capture's from the start, whatever the viewport shows meanwhile. A saved one on a
				// device that cannot draw it is the normal picture, as in the viewport; one asked for fails.
				const ViewportDebugView debugView = request.DebugView.value_or(context.GetViewport().GetView(request.View).GetSettings().DebugView);
				if (debugView == ViewportDebugView::PathTraced && arguments.IsValid())
				{
					const std::string unavailable = GetPathTracedViewUnavailable();
					if (!unavailable.empty() && request.DebugView)
						return EditorCommandResult::Fail(unavailable);
					request.DebugView = unavailable.empty() ? ViewportDebugView::PathTraced : ViewportDebugView::None;
				}
				if (arguments.Has("samples"))
				{
					request.PathSamples = static_cast<uint32_t>(arguments.GetInt("samples", c_DefaultCapturePathSamples, 1, c_MaxCapturePathSamples));
					if (debugView != ViewportDebugView::PathTraced && arguments.IsValid())
						arguments.SetError("Parameter 'samples' needs debugView: \"pathTraced\"");
				}
				if (arguments.Has("renderer") && arguments.IsValid())
				{
					std::string error;
					if (std::optional<CaptureRendererSwitches> switches = CaptureRendererSwitches::FromJson(parameters["renderer"], &error))
						request.Renderer = *switches;
					else
						arguments.SetError(fmt::format("Parameter 'renderer' {}", error));
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!Renderer::IsInitialized())
					return EditorCommandResult::Fail("viewport.capture needs a GPU, but this editor runs without a graphics device (--no-gpu or no usable GPU)");

				request.Size = ResolveCaptureSize(context, request, width, height);

				// Polled from the next frame on: the first poll renders, the later ones wait for the readback and the jobs.
				auto progress = std::make_shared<CaptureProgress>();
				return EditorCommandResult::Defer([request, progress](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					if (!progress->Readback && !progress->Encoded)
						return StartCapture(context, request, *progress);
					return ContinueCapture(context, request, *progress);
				});
			}, EditorCommandKind::Query }));

		registry.Register(MayDefer({ "viewport.comparePathTraced",
			"Says how far the normal picture lies from the path-traced reference of the same view, and returns the difference as a PNG image: gray "
			"where both are alike, toward red where the normal picture is too bright, toward blue where it is too dark, in full color at rangeStops. It "
			"compares the light itself in nits, before exposure and tone mapping, so nothing is hidden by burning out or by the exposure; the "
			"normal picture's is averaged over the frames of its anti-aliasing. Use it to "
			"judge a scene's lighting settings (probes, global illumination, shadows, ambient light) and changes to the renderer by a number. The "
			"result: bias (the whole picture's light over the reference's, less 1: 0.1 is 10% too bright, -0.3 is 30% too dark) and colorBias (of red, "
			"green and blue); error.areas (the root mean square of the relative difference over areas of 8 x 8 pixels: 0.05 is close, above 0.3 light is "
			"plainly missing or too much) and error.pixels (of single pixels, which grain of few samples and smoothed edges raise too); stops (how "
			"many stops the areas are apart: median, and p95, which 5% of them pass; beyondRange: the share of areas further apart than range, "
			"which the image shows in the same full color); bright (a light source the camera looks into, such as the sun's disk, would outweigh "
			"all the rest: limitNits is the most an area counts with in every number here and in the image, areas the share of the areas that "
			"have more: judge those by eye); furthest (the area furthest off, in pixels from the top left, with both luminances); normal and "
			"pathTraced with their mean luminance and incomplete (what the picture still lacked: the names are places in viewport.capture's "
			"answer, those under /pathTraced in this one), and complete when neither lacked anything. pathTraced.notShown names what this scene "
			"has that the path-traced view leaves out, e.g. \"clear coat, 4 decals\": the difference there is not an error of the normal "
			"picture. Takes the pictures of viewport.capture without overlays, both of the view as it was when it began and of one state of the "
			"scene: a change in between makes it take both again, and it fails when the scene keeps changing, another one is opened or the game "
			"starts to run. Renders over many frames and takes a second or more; pause a running game first. Needs a GPU with ray tracing, and "
			"says so where there is none.",
			ObjectSchema({
				{ "width", IntegerSchema("Width of both pictures in pixels; without height the viewport's aspect ratio is kept", c_MinCaptureSize, c_MaxCaptureSize) },
				{ "height", IntegerSchema("Height of both pictures in pixels; without width the viewport's aspect ratio is kept", c_MinCaptureSize, c_MaxCaptureSize) },
				{ "camera", { { "type", "string" }, { "enum", { "editor", "scene" } },
					{ "description", "\"editor\": the editor camera; \"scene\": the scene's primary camera (fails without one)" } } },
				{ "view", IntegerSchema("The Scene view's view (1 to 4; default: the active one) whose camera, quality and size are compared", 1, EditorViewport::c_MaxViews) },
				{ "position", Vec3Schema("Look from this point (a perspective camera of the comparison's own; the editor camera does not move)") },
				{ "target", Vec3Schema("Look at this point (a perspective camera of the comparison's own; the editor camera does not move)") },
				{ "fov", NumberRangeSchema("Vertical field of view in degrees of the comparison's own camera", EditorCamera::c_MinFOV, EditorCamera::c_MaxFOV) },
				{ "samples", IntegerSchema("Samples of every pixel of the path-traced picture (default 256; more for a room lit by small lights or by "
					"light that bounced often). After 60 seconds of samples it compares with the picture it has", 1, c_MaxCapturePathSamples) },
				{ "rangeStops", NumberRangeSchema("The difference in stops that has its full color in the picture (default 1: twice or half the light)", c_MinCompareRange,
					c_MaxCompareRange) },
				{ "quality", QualitySchema("The quality the normal picture is drawn at (default: the quality of the view it shows)") },
				{ "path", StringSchema("Also save the difference picture to this .png file: relative to the project directory (needs an open project) or absolute; "
					"folders are created, network and device paths are refused") },
				{ "overwrite", BoolSchema("Replace an existing file at path (default false: an existing file is an error)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const int64_t width = arguments.GetInt("width", 0, c_MinCaptureSize, c_MaxCaptureSize);
				const int64_t height = arguments.GetInt("height", 0, c_MinCaptureSize, c_MaxCaptureSize);
				ComparisonRequest request;
				CaptureRequest& normal = request.Normal;
				ReadCaptureView(context, parameters, arguments, normal);
				normal.Overlays = false;
				normal.DebugView = ViewportDebugView::None;
				normal.ReadLight = true;
				const uint32_t samples = static_cast<uint32_t>(arguments.GetInt("samples", c_DefaultCapturePathSamples, 1, c_MaxCapturePathSamples));
				request.RangeStops = ReadNumber(parameters, arguments, "rangeStops", c_MinCompareRange, c_MaxCompareRange).value_or(1.0f);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!Renderer::IsInitialized())
					return EditorCommandResult::Fail("viewport.comparePathTraced needs a GPU, but this editor runs without a graphics device (--no-gpu or no usable GPU)");
				if (const std::string unavailable = GetPathTracedViewUnavailable(); !unavailable.empty())
					return EditorCommandResult::Fail(unavailable);
				if (context.IsPlaying() && !context.IsPaused())
					return EditorCommandResult::Fail("The game is running: its pictures would show different moments. Pause it first (play.pause)");
				normal.Size = ResolveCaptureSize(context, normal, width, height);
				request.PathTraced = normal;
				request.PathTraced.DebugView = ViewportDebugView::PathTraced;
				request.PathTraced.PathSamples = samples;
				// The theme's marks for too dark and too bright, over its gray.
				const LightingViewColors& theme = context.GetViewport().GetToolSettings().DebugColors.Lighting;
				request.Colors.Darker = glm::vec3(theme.AlbedoLow);
				request.Colors.Brighter = glm::vec3(theme.AlbedoHigh);

				auto shared = std::make_shared<std::pair<ComparisonRequest, ComparisonProgress>>(std::move(request), ComparisonProgress {});
				return EditorCommandResult::Defer([shared](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					return ContinueComparison(context, shared->first, shared->second);
				});
			}, EditorCommandKind::Query }));

		RegisterViewLayoutCommands(registry);
		RegisterVisibilityCommands(registry);
		RegisterSelectionCommands(registry);
	}

}
