#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Core/ErrorThrottle.h"
#include "Strata/Core/RadixSort.h"
#include "Strata/Math/Frustum.h"
#include "Strata/Renderer/AssetResolveCache.h"
#include "Strata/Renderer/BufferReadback.h"
#include "Strata/Renderer/DebugDraw.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/PathTracing.h"
#include "Strata/Renderer/PlanarReflectionOrder.h"
#include "Strata/Renderer/PostProcessMath.h"
#include "Strata/Renderer/ProxyVisibility.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/RoomList.h"
#include "Strata/Renderer/SceneEffect.h"
#include "Strata/Renderer/SceneOverlay.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/SceneVertexLayouts.h"
#include "Strata/Renderer/ShadowAtlasAllocator.h"
#include "Strata/Renderer/ShadowCascades.h"
#include "Strata/Renderer/ShadowView.h"
#include "Strata/Renderer/TextureReadback.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <array>
#include <chrono>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Strata
{

	class FontAtlasCache;
	class Material;
	class Mesh;
	class PipelineRequests;
	class RenderLights;
	class RenderScene;
	class RenderSceneGPU;
	class Scene;
	class TextRenderer;
	class Texture;
	class VoxelClipmap;
	struct HeightFogComponent;
	struct PostProcessComponent;
	struct SkyLightComponent;
	struct Submesh;
	struct TemporalAntiAliasingSettings;
	struct TextureHold;

	// The view a scene is rendered from.
	struct SceneCamera
	{
		glm::mat4 View = glm::mat4(1.0f);
		glm::mat4 Projection = glm::mat4(1.0f); // Strata clip space: reversed-Z, depth [0, 1]
		glm::vec3 Position = glm::vec3(0.0f);
		float Near = 0.1f;
		float Far = 1000.0f;
		// Vertical field of view in radians (perspective) or vertical extent in world units (orthographic); used
		// for level-of-detail selection.
		float VerticalFOV = glm::radians(60.0f);
		bool Orthographic = false;
		// Background where nothing is drawn and no sky is shown, as an sRGB-encoded color. It becomes part of the HDR
		// image (linearized), so exposure, tone mapping and grading apply to it like to the rest of the scene: it shows
		// unchanged only with neutral post-processing (manual exposure 0, no tone curve, no vignette).
		glm::vec4 ClearColor = { 0.05f, 0.05f, 0.07f, 1.0f };

		// Camera of a scene entity with a CameraComponent (view from its world transform).
		static SceneCamera FromEntity(const Scene& scene, Entity entity, float aspectRatio);
	};

	// The world plane through the origin the editor grid lies on (SceneRenderOptions::GridPlane): the ground, or the plane
	// an orthographic front or side view faces.
	enum class SceneGridPlane : uint8_t
	{
		XZ = 0, // The ground, y = 0
		XY,     // The front plane, z = 0
		YZ      // The side plane, x = 0
	};

	// A camera's lens, for depth of field (SceneRenderOptions::Lens). It stays out of SceneCamera, whose whole value is the
	// shadow cascades' cache key, so focusing never redraws shadows.
	struct CameraLens
	{
		float FocusDistance = 10.0f; // Meters from the camera to the sharpest plane
		float FocalLength = 20.78f;  // Millimeters
		float FNumber = 2.8f;
		float SensorHeight = 24.0f;  // Millimeters

		// The lens of a scene entity's CameraComponent with DepthOfField on and a perspective projection (none otherwise): the
		// focal length follows from the field of view (0.5 * SensorHeight / tan(fov / 2)); a FocusEntity of the scene sets the
		// focus distance (along the camera's forward axis to its world position, at least the near plane).
		static std::optional<CameraLens> FromEntity(const Scene& scene, Entity entity);

		// The signed circle of confusion of a point `distance` meters from the camera, in pixels of an image `height` pixels
		// tall: f^2 / (N (zf - f)) * (z - zf) / z on the sensor, negative in front of the focus. GetCircleOfConfusionScale is
		// its value for a point infinitely far, which the passes multiply by 1 - zf / z.
		float GetCircleOfConfusion(float distance, float height) const;
		float GetCircleOfConfusionScale(float height) const;
	};

	// How a renderer issues its draws (SceneRendererSpecification::IndirectMode).
	enum class IndirectDrawMode : uint8_t
	{
		Auto = 0, // What the device allows
		NoCount,  // Indirect draws without a draw count the GPU writes
		PerDraw   // A draw call per batch (the GPU-driven path: an indirect draw per draw slot)
	};

	// Whether the GPU culls and builds the draws (SceneRendererSpecification::GPUDriven).
	enum class GPUDrivenMode : uint8_t
	{
		Auto = 0, // Where the device can (indirect draws that set their first instance)
		Off       // The CPU path: culling, batching and draw lists on the CPU
	};

	// What a view chooses levels of detail by (SceneRenderer::GetLODCriteria, LODSelection::SelectLOD).
	struct LODCriteria
	{
		float LODThreshold = 0.5f;   // SceneRendererSpecification::LODThreshold: submeshes whose levels have no errors halve by it
		float ErrorThreshold = 0.0f; // LODSelection::GetErrorThreshold: the largest screen fraction times relative error drawn
		float ViewportHeight = 0.0f; // In pixels (LODSelection::GetErrorPixels)
	};

	// A plane a frame starts at (SceneRenderOptions::ClipPlane): only what lies on the side its normal points to is drawn.
	struct SceneClipPlane
	{
		glm::dvec3 Point = glm::dvec3(0.0);               // A world position on it
		glm::vec3 Normal = glm::vec3(0.0f, 1.0f, 0.0f); // Any length but 0
	};

	struct SceneRendererSpecification
	{
		std::string DebugName = "SceneRenderer";
		// The costly knobs (Renderer/RendererQuality.h): the sun's shadow resolution and cascades, the point and spot
		// lights' shadow atlas, its largest tile and how many lights cast shadows, the levels of detail's error and the
		// smallest size drawn. Medium, Strata 0.6.0's costs, by default; SceneRenderer::SetQuality changes them while the
		// renderer lives (the programs follow the project's Graphics Quality through it).
		RendererQualitySettings Quality;
		// Levels without errors (meshes cooked before they had them, levels made by other means): screen fraction (projected
		// bounding sphere diameter / viewport height) below which each further level is used: LOD n is chosen while the
		// fraction is below LODThreshold / 2^(n-1).
		float LODThreshold = 0.5f;
		// A mesh renderer whose level of detail changes draws both levels for RenderData::c_LODFadeFrames frames, the new one
		// on more pixels each frame (complementary dither masks, LODSelection::UpdateLODFade), instead of popping. Camera cuts
		// switch at once. Renderers of single images (the editor's captures, thumbnails) turn it off.
		bool FadeLevelsOfDetail = true;
		// Point and spot lights rendered per frame (after frustum culling). When more are visible, the most relevant ones
		// are kept: lights whose range contains the camera, then by the projected size of their range.
		uint32_t MaxLights = 4096;
		// Clustered light assignment: the view is split into LightClusterGrid.x by .y screen tiles and .z depth slices
		// (exponentially spaced). Each cluster lists up to MaxLightsPerCluster lights, the most relevant ones when more
		// reach it. A 1x1x1 grid shades every pixel with every visible light.
		glm::uvec3 LightClusterGrid = { 16, 9, 24 };
		uint32_t MaxLightsPerCluster = 256;
		// The GPU-driven path (Auto, where the device has drawIndirectFirstInstance): compute shaders cull the proxies of the
		// render scene's GPU copy against the view and the shadow cascades, choose their levels of detail and build the draws
		// (Scene/Cull.comp, CullBuild.comp); the CPU draws a fixed number of indirect draws per pass and bucket, and only
		// transparent surfaces itself (sorted back to front). Off: the CPU path (culling, batching and draw lists on the CPU),
		// the reference the GPU path's pixels are compared with.
		GPUDrivenMode GPUDriven = GPUDrivenMode::Auto;
		// How batches are drawn. CPU path: Auto draws each bucket of batches (one pipeline state and vertex arena) with one
		// indirect call where the device has multiDrawIndirect and drawIndirectFirstInstance, else with a direct draw per
		// batch; PerDraw always draws per batch. GPU path: Auto draws each bucket with one drawIndexedIndirectCount where the
		// device has drawIndirectCount, NoCount with one drawIndexedIndirect over the bucket's draw slots (those the GPU did not
		// fill have no instances), PerDraw with one drawIndexedIndirect per slot (also without multiDrawIndirect). Tests force
		// each to compare them.
		IndirectDrawMode IndirectMode = IndirectDrawMode::Auto;
		// The most draws one indirect call issues; 0 (or more) means the device's limit (GraphicsDeviceInfo::
		// MaxDrawIndirectCount), which always bounds it. A bucket with more draws is drawn by several calls, and a GPU-driven
		// frame whose buckets could hold more draws than the limit draws without a GPU-written count (NoCount, split alike).
		// Tests set it low to check the splits.
		uint32_t MaxDrawsPerIndirectCall = 0;
		// The most texels each way of the sun's shadow cascades, whatever the quality resolves to (a power of two from 256; 0:
		// no limit beyond RendererQuality::c_MaxShadowMapSize and the device's texture limit, which always bound it). Tests
		// set it low to check the limit.
		uint32_t MaxShadowMapSize = 0;
		// The bytes each of the sun's shadow cascades' depth textures stays below, where the cascades then share two of them
		// (ShadowCascades::GetNearMapLayers). Tests change it to compare one texture with two at the same size.
		uint64_t ShadowMapByteLimit = ShadowCascades::c_MapTextureByteLimit;
		// The most texels each way of the cascades' second depth texture (0: no limit). A larger one counts as an allocation the
		// device refused: the cascades fall back to half the size each way, both textures together. Tests set it.
		uint32_t MaxSecondShadowMapSize = 0;
		// The largest shadow atlas of point, spot and rect lights the renderer allocates, in texels each way (0: no limit beyond
		// the quality's size). A larger one counts as an allocation the device refused, as on a device short of memory: the atlas
		// falls back to half the size each way, down to 2048, and below that local lights cast no shadows. Tests set it to check
		// those paths.
		uint32_t MaxLocalShadowAtlasSize = 0;
		// The local shadow atlas's depth ranges count as a resource the device refused (tests: rect lights then render unshadowed
		// and soft point and spot lights keep the fixed filter, reported).
		bool RefuseLocalShadowRanges = false;
		// The depth prepass writes the entity-ID buffer (a 32-bit render target of the viewport's size): picking (GetEntityAt,
		// ReadEntityIDAsync), the selection outline and entity tints read it. Renderers that do none of these (games) turn it
		// off; outlines and tints asked of them are then left out, with an error.
		bool EntityIDs = true;
		// Storage images of the extended formats where the device has them (GraphicsDeviceInfo::SupportsExtendedStorageFormats):
		// the half-precision ambient occlusion and the B10G11R11 scene-color copy transmissive surfaces read. False uses their
		// fallbacks (R32F, RGBA16F) on every device: tests compare them.
		bool ExtendedStorageFormats = true;
		// Ambient occlusion's far samples read coarser levels of the depth where the quality asks for it (from Medium on:
		// AmbientOcclusionSamples::DepthLevels). False reads the full depth at every quality, as a frame does whose levels could
		// not be made: tests compare the two.
		bool AmbientOcclusionDepthLevels = true;
		// Those levels count as a texture the device refused (tests: the frame then reads the full depth, reported once).
		bool RefuseAmbientOcclusionDepthLevels = false;

		// Asset requests follow visibility: mesh renderers in the view request their mesh and materials at High priority
		// when their projected size (bounding sphere diameter / viewport height) exceeds this fraction, at Normal priority
		// otherwise; nothing else is requested for drawing.
		float HighPriorityScreenFraction = 0.05f;
		// Mesh renderers outside the view within this distance of the camera request their mesh and materials at Low
		// priority (prefetch), so turning the camera finds them loaded. 0 turns prefetching off. Shadow casters outside
		// the view and this distance are drawn into the shadow cascades only while their assets are resident.
		float PrefetchDistance = 100.0f;
		// Instances of a mesh share draw calls whatever their materials (shaders read the material of each instance):
		// batches are split only by pipeline state, mesh, submesh and level of detail. Off, the CPU path's batches are also
		// split by material, as renderers without per-instance materials draw; for comparisons and debugging (the GPU-driven
		// path always draws across materials).
		bool BatchAcrossMaterials = true;
		// Textures stream at the mip levels the screen needs (TextureStreamer): the renderer reports what it drew after each
		// frame (VisibleMaterialUse), and a texture whose mip tail is resident is drawn with what it has. Off, every texture
		// it draws is made resident at full resolution and counts as pending until it is (SceneRendererStats::PendingAssets):
		// exact-pixel tests and the baseline streaming is measured against.
		bool TextureStreaming = true;
		// Texture levels the streamer raises fade in over TextureTable::c_FadeInSeconds instead of popping in. Renderers of
		// single images that wait for the levels they need (the editor's captures, thumbnails) turn it off: they show the
		// finest resident levels at once.
		bool FadeTextureLevels = true;
		// Geometric specular anti-aliasing (MaterialParams.z): the forward pass widens each surface's specular lobe by how much
		// its shading normal changes across the pixel, so highlights narrower than a pixel spread over it with their energy
		// instead of sparkling (Include/PBR.slang, WidenRoughness). Off only to compare with and without it (tests).
		bool SpecularAntiAliasing = true;
		// The render scene's GPU copy (RenderSceneGPU, shared by the scene's renderers) uploads new proxies' records and
		// instances within this many bytes per frame, at least one proxy per frame; the others wait, undrawn
		// (SceneRendererStats::DeferredInstanceBytes). Changes of proxies already on the GPU always upload at once.
		uint64_t NewInstanceBytesPerFrame = 16ull << 20;
		// GPU-driven frames take their asset requests (and the screen sizes texture streaming follows) from the GPU's
		// visibility feedback of a frame two or three frames earlier instead of walking the view's proxies on the CPU: what
		// each mesh and material is used for, in the view (above HighPriorityScreenFraction or not), within PrefetchDistance
		// or casting shadows. The CPU's marks still run on a renderer's first frames, after camera cuts
		// (TextureStreamingPolicy::IsCameraCut), and after a frame whose draws overflowed the slots the feedback foresaw;
		// meshes of unknown bounds, transparent surfaces and skinned proxies are always the CPU's. Off: the CPU's marks every
		// frame.
		bool VisibilityFeedback = true;
		// GPU-driven frames leave out of the view what lies behind what the view draws, in two phases: the first draws what
		// was visible in the previous frame into the depth prepass, a depth pyramid of that (Scene/HZBBuild.comp) tests every
		// other proxy in the frustum, and the second phase draws those found visible (in the same frame: nothing appears a
		// frame late). Camera cuts and a renderer's first frame start without history (the first phase draws nothing).
		// The shadow cascades are culled alike, each against a pyramid of its own first phase's shadow map (a quarter of
		// the cascades' size each way): casters hidden from the light behind other casters are left out. That costs GPU time of
		// its own, which grows with the cascades' texels, so it runs while it pays: while the latest frame that culled the
		// cascades found enough triangles hidden for the maps' texels (ShadowOcclusionTexels), otherwise for a frame now and then
		// to look again (every 16 to 128 frames: ShadowCascades::c_MinOcclusionWait; SceneRendererStats::ShadowOcclusionCulled). It
		// is off until a first look says so.
		bool OcclusionCulling = true;
		// How many of the cascades' shadow map texels one triangle left out pays for (ShadowCascades::DoesOcclusionPay). Tests
		// raise it to cull for a single hidden box.
		uint32_t ShadowOcclusionTexels = ShadowCascades::c_OcclusionTexelsPerTriangle;
		// The depth pyramids occlusion culling tests against are built with a minimum-filtering sampler where the device has
		// one (GraphicsDeviceInfo::SupportsSamplerMinMax): one sample per 2x2 texels. False builds them with four loads per
		// 2x2 on every device, as devices without one do: tests compare them.
		bool MinimumSamplerPyramids = true;
		// GPU-driven frames redraw a shadow cascade only when something that reaches it changed since the frame that drew it:
		// the camera (any part of SceneCamera or the viewport), the light or the cascade's square, a caster whose bounds before or
		// after its change reach the cascade (a caster's first change, the frames before which it was not followed, redraws
		// every cascade), or what the casters are drawn with (the scene's GPU copy's mesh and material tables, the geometry pool's
		// tables and, while materials are alpha-masked, the texture table's entries). Other cascades keep their shadow map
		// layer (SceneRendererStats::CachedCascadeMask): a still camera over a still or local change costs no shadow draws.
		bool CacheShadowCascades = true;
		// Scenes whose PostProcessComponent chooses AntiAliasingMode::TAA are drawn with temporal anti-aliasing: each frame
		// offsets its samples by a sub-pixel jitter (8 phases of a Halton (2, 3) sequence, from the history's latest reset on,
		// in the frame's copy of the camera only: culling, levels of detail, the shadow cascades and the overlays keep the
		// camera's own matrices) and blends with the renderer's history of earlier frames. The history is the renderer's own and
		// starts again (SceneRendererStats::HistoryResets) on its first frame, after a camera cut, with a render scene that is
		// neither the previous one nor a clone of it, after a resize, after a device frame (Renderer::GetFrameNumber) in which it
		// did not render, and after ResetHistory. Off: such scenes are drawn with FXAA (renderers of single images that do not
		// render a view several times, such as thumbnails).
		bool TemporalAntiAliasing = true;
		// The 8-bit (or 10-bit) output is dithered: triangular noise of one code per channel in the encoded domain
		// (Include/Dither.slang), the same every frame, so gradients show no bands, black and white stay exact and every value
		// keeps its mean. The last pass that writes the display image dithers it (the tone mapping, or FXAA after it); the
		// overlays and the copy into a target are exact display colors. Tests that compare exact pixels turn it off
		// (Tests::ExactSpecification).
		bool DitherOutput = true;

		// Switches only the editor's captures turn off (viewport.capture {renderer}), to show what a technique does; every other
		// renderer keeps them on, and its frames are as without them, to the bit. SpecularEnergyCompensation: the forward pass
		// scales specular light by GetSpecularEnergy (Include/PBR.slang), which restores what single scattering loses on rough
		// surfaces; off, the specular light is the single-scattering lobe's. HorizonFade: normals a normal map turns so far that
		// they would reflect what lies under the surface are turned back (GetReflectingNormal); off, they are not. HorizonCut: image light
		// is read from where a lobe reaches over its surface (GetImageLobe); off, as wide round the mirror direction as the cubes are blurred. The three reach the
		// forward pass as FrameConstants::CaptureSwitches bits, in the tools' form of its shaders (NeedsToolForms). SpatialReflectionResolve: the
		// spatial screen-space reflections' 5x5 resolve (Effects/ReflectionResolve.comp); off, the forward pass reads each pixel's
		// traced reflection as the march found it.
		bool SpecularEnergyCompensation = true;
		bool HorizonFade = true;
		bool HorizonCut = true;
		bool SpatialReflectionResolve = true;
		// FXAA's sub-pixel aliasing removal: 0.25, or 0.75 (PostProcess/FXAAWideSubpixel.frag, a variant compiled with it:
		// the default's shader is unchanged); other values draw at 0.25. Only captures change it.
		float FXAASubpixel = c_DefaultFXAASubpixel;
		static constexpr float c_DefaultFXAASubpixel = 0.25f;
		static constexpr float c_WideFXAASubpixel = 0.75f;
		// The spatial screen-space reflections' march looks at the depth of a step's pixel only where the nearest depth of the 8x8 pixels
		// around says something could be crossed (Effects/ReflectionDepth.comp). Off, it looks at every step's: the same picture for
		// more time, which the tests and a capture's renderer switches compare it with.
		bool SpatialReflectionSkips = true;
		// Every forward draw takes the form of its shader that holds everything a material or a tool can ask for (PipelineKey::MaterialForms):
		// the same picture for more time, which the tests compare the others with.
		bool WholeMaterialForms = false;

		// A shadow view (a light's tile) is drawn again only when what it shows changed: the light (its position, direction,
		// range, cone, tile or filter), a shadow caster whose bounds before or after its change reach the light's range and
		// view, or what the casters are drawn with (the scene's GPU copy's mesh and material tables and new proxies, the
		// geometry pool's content and, while materials are alpha-masked, the texture table's entries). Off: every view of
		// every shadowed light is drawn every frame (perf tests measure that), and nothing fades (SpreadLightingUpdates).
		bool CacheLocalShadows = true;
		// Lighting work is spread over frames, for renderers that draw views continuously: at most
		// Quality.LocalShadowViewsPerFrame shadow views are drawn per frame (views without content first, then by how long they
		// waited and how much their light matters, so none starves); a light whose views were not all drawn yet casts no shadow,
		// and a light that gains or loses its shadow (Quality.MaxShadowedLocalLights, the atlas) fades it in or out over
		// c_LocalShadowFadeSeconds (at least c_LocalShadowFadeFrames frames), so shadows do not pop. Off (renderers of single
		// images: captures, thumbnails): each frame draws every view that is not up to date, and nothing fades
		// (SceneRendererStats::LocalShadowViewsPending is 0 after every frame). Reflection probes likewise: at most
		// SceneRenderer::c_ReflectionProbeConversionsPerFrame captures are converted per frame, else every one in view at once
		// (SceneRendererStats::ReflectionProbesPending then counts only captures still loading).
		bool SpreadLightingUpdates = true;
		// Whether a frame waits for the pipelines a scene that is already drawn comes to need and nothing prepared, up to seconds where the
		// graphics driver has none of them stored: single pictures must. Off, for the views of a running program, they are compiled on
		// workers, and until all are there
		// - global illumination that was switched on, or whose quality changed, is left out or drawn at the quality it had
		//   (SceneRendererStats::GlobalIlluminationWaitsForPipelines),
		// - the scene's first coated, rippling or box-projected material is drawn without that (PipelineKey::MaterialForms,
		//   SceneRendererStats::MaterialFormsPending),
		// - a lighting view shows the lit picture (SceneRendererStats::LightingViewPending).
		bool WaitForPipelines = true;
		// Reflection probes (ReflectionProbeComponent): the renderer keeps this many in view (at most
		// RenderData::c_MaxReflectionProbes; ReflectionProbeOrder: the boxes holding the camera, then the nearest, then by
		// priority and the smaller box), each capture converted into a slot of its cube
		// array (made with the first probe in view, released with the render targets or once the scene has none: about 1 MiB a
		// slot at a ReflectionProbeResolution of 128, 4 MiB at 256). 0: no probes.
		uint32_t MaxReflectionProbes = RenderData::c_MaxReflectionProbes;
		// Global illumination's tuning (Docs/DeveloperGuide.md, "Global illumination"): the triangles its voxel clipmap
		// voxelizes per frame, and on a frame that rebuilds or jumps a window; 0 for no limit (renderers of single images: their
		// first frame is complete).
		GlobalIlluminationSettings GlobalIllumination;

		// Planar reflections (PlanarReflectionComponent; DeveloperGuide "Planar reflections"): a frame draws the most
		// important of the scene's planes in view (PlanarReflectionOrder), as many as the quality says (PlanarReflectionsLevel) but at
		// most this many, each as one more view of the scene by a renderer of its own (ForReflection). 0 (the default: tests, tools,
		// thumbnails and bakes): none, and a frame costs nothing for them. The programs' views ask for c_MaxPlanarReflections.
		// PlanarReflectionScale: the pictures' size, of the viewport's each way; 0: as the quality says.
		uint32_t MaxPlanarReflections = 0;
		float PlanarReflectionScale = 0.0f;
		static constexpr uint32_t c_MaxPlanarReflections = 4;
		// The two with the quality's say.
		uint32_t GetPlanarReflectionLimit() const;
		float GetPlanarReflectionScale() const;

		// Every frame asks for its HDR image alone (SceneRenderOptions::HDROutput): the targets of what follows it (bloom, tone
		// mapping) are not made, and a frame that asks for more is refused.
		bool HDROutputOnly = false;

		// The editor's renderers of fixed purpose, whose quality is their own (Custom; they never follow the project's):
		// Thumbnails draws asset thumbnails and previews (one 1024-texel cascade, every shadow view in the frame into a
		// 2048 atlas, no fades or temporal anti-aliasing); ProbeBake draws a reflection probe bake's views at Strata
		// 0.6.0's values, so that a bake's result never depends on a person's settings.
		static SceneRendererSpecification ForThumbnails();
		static SceneRendererSpecification ForBake();
		// The renderer of a view's planar reflections: the view's specification without what a mirrored picture does not need (entity
		// IDs, a history of its own, planes of its own, GI of its own: the view lends it its field) and with coarser shadows,
		// occlusion and levels of detail. It follows the view's quality.
		static SceneRendererSpecification ForReflection(const SceneRendererSpecification& view);
		// The quality of such a view of `scale` of the viewport's size each way, from the view's own.
		static RendererQualitySettings GetReflectionQuality(const RendererQualitySettings& view, float scale);
	};

	// A material the last frame drew, for streaming its textures at the resolution the screen needs.
	struct VisibleMaterialUse
	{
		AssetHandle Material = UUID::Null();
		float PixelSize = 0.0f;  // Largest projected size (bounding sphere diameter, in pixels of viewport height) drawn with it
		float MaxUVScale = 1.0f; // Its largest texture coordinate tiling (MaterialProperties::UVTiling)
		// The most pixels one unit of the meshes' texture coordinates spans where it is drawn, at the surfaces' points nearest
		// the camera (TextureStreamingPolicy::GetWorldPixels, GetUVPixels): what its textures' mip levels follow. 0 for a
		// material without a loaded texture map, for which nothing streams and nothing is computed.
		float UVPixels = 0.0f;
	};

	// A loaded texture map of a material the last frame drew, as the frame resolved it, with that material's use
	// (VisibleMaterialUse): what the texture streamer needs of it (TextureStreamer::ReportView), so streaming looks nothing
	// up per material or texture.
	struct VisibleTextureUse
	{
		AssetHandle Texture = UUID::Null();
		uint32_t Size = 0;      // Its larger side at level 0, in texels
		uint32_t MipCount = 0;
		float PixelSize = 0.0f; // VisibleMaterialUse::PixelSize of its material
		float UVScale = 1.0f;   // VisibleMaterialUse::MaxUVScale
		float UVPixels = 0.0f;  // VisibleMaterialUse::UVPixels
	};

	// An entity tinted over the finished image (SceneRenderOptions::EntityTints).
	struct SceneEntityTint
	{
		Entity Target;
		glm::vec4 Color = glm::vec4(0.0f); // Display color (sRGB-encoded); alpha is the tint's opacity
	};

	// What a lighting debug view shows instead of the lit image (SceneRenderOptions::LightingView). The values follow the order
	// of the editor's debug view names and Include/Scene.slang's ST_LIGHTING_VIEW_* constants; nothing stores them.
	enum class SceneLightingView : uint8_t
	{
		None = 0,
		Lighting,         // Every lit surface shaded white (albedo 1, metallic and roughness kept, no emission), through the scene's exposure
		AmbientOcclusion, // The occlusion the forward pass applies to indirect light (material x screen), as gray
		Indirect,         // Only the indirect light (sky, probes, screen-space reflections), through the scene's exposure
		Luminance,        // The scene's luminance as EV100 bands (log2 nits + 3)
		Albedo,           // The base color, with values outside [RenderData::c_AlbedoLow, c_AlbedoHigh] marked
		Voxels,           // Global illumination's voxels as the GI sees the scene, lit (GI/VoxelView.frag over the lit image)
		GlobalIllumination, // Global illumination's diffuse light on white surfaces (the field, today's light beyond it), through the scene's exposure
		OpenShare,        // The cosine-weighted share of the sky each surface sees through the world, as gray (1 beyond the field)
		Probes,           // Global illumination's first cascade of probes over the lit image (GI/ProbeView.frag): live ones lit, dead ones red
		Specular,         // Only the specular light (the lights' highlights, image light's reflections), through the scene's exposure
		Diffuse,          // Only the diffuse light (the lights' and image light's, global illumination's field), through the scene's exposure
		Clusters          // The lights the pixel's light cluster lists (what its shading walks), as bands of counts
	};

	// Display colors of the lighting views that show values (sRGB; alpha unused). Not saved: the editor sets them from its theme.
	struct LightingViewColors
	{
		// EV100 bands from LuminanceFirstEV100 on, one EV wide: below the first band its color, above the last the last's. An
		// even ramp from dark blue through green and yellow to white.
		std::array<glm::vec4, RenderData::c_LightingViewLuminanceColors> Luminance = { {
			{ 0.06f, 0.06f, 0.30f, 1.0f },
			{ 0.08f, 0.16f, 0.55f, 1.0f },
			{ 0.10f, 0.30f, 0.78f, 1.0f },
			{ 0.10f, 0.48f, 0.82f, 1.0f },
			{ 0.10f, 0.62f, 0.62f, 1.0f },
			{ 0.16f, 0.70f, 0.38f, 1.0f },
			{ 0.40f, 0.78f, 0.22f, 1.0f },
			{ 0.68f, 0.84f, 0.18f, 1.0f },
			{ 0.92f, 0.86f, 0.20f, 1.0f },
			{ 0.98f, 0.70f, 0.24f, 1.0f },
			{ 1.00f, 0.86f, 0.62f, 1.0f },
			{ 1.00f, 1.00f, 1.00f, 1.0f } } };
		// The first band's lower edge: from 5 (4 nits, a dim interior) the bands reach 17 (16,000 nits, sunlit snow).
		float LuminanceFirstEV100 = 5.0f;
		glm::vec4 AlbedoLow = { 0.20f, 0.40f, 0.95f, 1.0f };  // Over albedo below RenderData::c_AlbedoLow (blended at 0.7)
		glm::vec4 AlbedoHigh = { 0.95f, 0.20f, 0.18f, 1.0f }; // Over albedo above RenderData::c_AlbedoHigh (diagonal stripes, 0.7)
		glm::vec4 Background = { 0.5f, 0.5f, 0.5f, 1.0f };    // Pixels without a surface in the occlusion, albedo and voxels views
		glm::vec4 TwoSided = { 1.0f, 0.0f, 1.0f, 1.0f };      // The voxels view's two-sided voxels (lit from neither side)
	};

	// What a lighting view measured in one frame, read back frames later (a readback, never waited for:
	// SceneRenderer::GetLightingViewStats).
	struct LightingViewStats
	{
		SceneLightingView View = SceneLightingView::None;
		uint64_t Render = 0;       // The renderer's frame the statistics belong to (its GetRenderCount once that frame was rendered)
		float SurfaceShare = 0.0f; // Share of the image's pixels that show a surface (a depth was drawn)
		// Lighting, Indirect, Luminance: EV100 of the surfaces' pixels at the 5th, 50th and 95th percentile, and the median of the
		// background's (the sky or the clear color); NaN where there are no such pixels or the view does not measure them.
		glm::vec3 SurfaceEV100 = glm::vec3(std::numeric_limits<float>::quiet_NaN());
		float BackgroundEV100 = std::numeric_limits<float>::quiet_NaN();
		// AmbientOcclusion and Albedo (the albedo's luminance): the surfaces' median and 5th percentile; Albedo: the shares of the
		// surface pixels below RenderData::c_AlbedoLow and above c_AlbedoHigh.
		float ValueMedian = std::numeric_limits<float>::quiet_NaN();
		float ValueP05 = std::numeric_limits<float>::quiet_NaN();
		float BelowRangeShare = 0.0f;
		float AboveRangeShare = 0.0f;
		// Every view: illuminance in lux on a horizontal surface from the directional light at the ground (after the atmosphere,
		// before shadows) and from the sky (pi times the irradiance map at +Y times the sky's intensity, or pi times the constant
		// ambient without an environment), and their ratio (0 without either).
		float SunIlluminance = 0.0f;
		float SkyIlluminance = 0.0f;
		float SunToSkyRatio = 0.0f;
	};

	// A reflection probe's capture for one frame in place of its ReflectionProbeComponent::Capture
	// (SceneRenderOptions::ReflectionProbeCaptures): the editor's bake until settled lights each bake with the captures of the
	// bake before, held in memory, never in the project.
	struct ReflectionProbeCaptureOverride
	{
		Entity Probe;           // An entity of the rendered scene with a ReflectionProbe component
		Ref<Texture> Capture;   // An equirectangular HDR texture, uploaded whole (until then the probe waits, counted as pending)
		AssetHandle Key;        // Names the capture in the renderer's cube slots: a new one for every new texture
		Ref<Texture> RoomLight; // In place of ReflectionProbeComponent::RoomLight, uploaded whole; null: none
	};

	// The rays a frame traces beyond what its settings ask for (SceneRenderOptions::RayTracing; SceneRendererRayTracing.cpp).
	struct SceneRayTracingOptions
	{
		// The frame has the scene ready to trace (SceneRenderer::GetRayTracingScene) also when nothing of its own does. Without ray
		// queries (GraphicsDeviceInfo::SupportsRayQuery) it is ignored.
		bool Enabled = false;
		RaySceneSettings Scene;
		// Rays the frame traces for the caller, with Enabled: what each met and the light it sends back
		// (SceneRenderer::GetRayQueryResults). For tests and tools; the span must stay valid during Render.
		std::span<const RenderData::RayQueryInput> Queries;
	};

	// How a scene is shown, beyond its own data: mainly editor views. With the defaults a scene renders exactly as a game
	// shows it.
	struct SceneRenderOptions
	{
		// Editor preview lighting: a scene without any active light (directional, point, spot, rect or sky light;
		// SceneRenderer::NeedsPreviewLighting) is lit by a preview sun (a default directional light shining from
		// SceneRenderer::GetPreviewSunDirection) and a procedural sky with the default SkyLightComponent colors, so unlit
		// content shows its shape. Scenes with any lighting of their own, also a dark one lit by a torch, render unchanged.
		// Never part of the scene (not saved, not in games).
		bool PreviewEnvironment = false;
		// With PreviewEnvironment, also scenes that have lights of their own get what they lack: the preview sun when they have
		// no active directional light, the preview sky when they have no active sky light, their own lights adding to them.
		// The editor's prefab edit mode shows a prefab this way: a lamp prefab under the sun and sky, its own light on as well.
		bool PreviewWhatIsMissing = false;
		// The game's screen-space UI: the HUD text and screen-space canvases (the overlay passes, SceneOverlayRegistry). Editor
		// views turn it off so the HUD does not cover the scene being edited; world-space text and canvases are always drawn.
		bool DrawScreenSpaceText = true;
		// Where the game's screen lies in the image, for that screen-space UI: by default the whole image. The editor's 2D
		// canvas mode zooms and pans it (SceneScreenView).
		SceneScreenView ScreenView;
		// The scene whose overlay passes (the game UI) are drawn, when not the rendered scene's: GameRenderer shows a scene
		// without a camera as its UI over an empty frame. Must stay valid during Render.
		Scene* OverlayScene = nullptr;
		// Entities whose visibility bits (RenderScene::SetVisibilityBits, ProxyVisibilityBits) meet ExcludeProxyBits, or lack a
		// bit of RequireProxyBits (ProxyVisibilityFilter), are left out of the frame as if they were not there: their mesh
		// renderers are not drawn (opaque, transparent, glass, skinned), cast no shadow in the cascades or the point, spot and
		// rect lights' views, write no entity ID (so no pick and no outline) and request nothing (but for meshes whose bounds
		// are not known yet, requested while any proxy of them is active); their world-space text is not drawn. Lights, global
		// illumination and reflection probe captures are the scene's and stay: a hidden light still lights, a hidden object
		// still bounces light. A Scene view passes its own (EditorHidden, and InLocalView(pane) as RequireProxyBits while the
		// pane is in local view), and so does a capture of it; the Game view, game captures, thumbnails and games pass 0.
		// Exclusions no entity has cost nothing (RenderScene::GetVisibilityBitsInUse). A change of these, or of an entity's
		// bits, redraws the cached shadows it reaches.
		uint32_t ExcludeProxyBits = 0;
		uint32_t RequireProxyBits = 0;
		// Motion vectors: the frame writes each opaque or alpha-masked surface's motion since the renderer's previous frame into
		// the velocity target (SceneRenderer::GetVelocityTexture): its unjittered position in this frame's UV space minus its
		// position in the previous frame's (moved entities, skinned poses and the camera alike; nothing is written where nothing
		// is drawn). The renderer keeps its own copy of the render scene's instances and joint palettes as its latest frame drew
		// them (its motion history: GetPreviousInstanceBuffer, GetPreviousPaletteBuffer), made by the first frame that asks and
		// kept with the velocity target until the render targets are released: the size of the scene's instance and palette
		// buffers (64 bytes per instance slot, 48 per joint matrix). At the end of each such frame it copies what the scene's GPU
		// copy wrote since its previous frame (RenderSceneGPU::GetInstanceWrites), so a still scene costs no copy. Its previous
		// frame is the renderer's latest, whenever that was rendered (renderers of one scene keep their own); a frame after one
		// that did not ask, or of another render scene than the latest (but a clone of it), has none
		// (SceneRendererStats::MotionHistory) and no motion. An instance slot another entity held in the previous frame, and a new
		// instance, move with the camera only. The image is the same with and without motion vectors.
		bool MotionVectors = false;
		// Forces the frame's pre-exposure (SceneRendererStats::PreExposure): a power of two (another value is rounded to the
		// nearest one in stops; zero, negative or non-finite values to 1). Tests, bakes and renderers whose images are compared
		// with each other's set it, so their HDR values match without waiting for each one's metering.
		std::optional<float> PreExposure;
		// The frame ends with its HDR image (GetHDRTexture): no exposure, bloom, tone mapping, text, overlays or output texture,
		// and no target (Render fails with one). Tools that read the scene's light back (the reflection probe bake) set it with
		// a forced PreExposure, which they divide out.
		bool HDROutput = false;
		// A reflection probe's view (the bake sets it): no sun disk in the atmosphere's background, and the lights' diffuse light
		// without their specular. The directional light lights the scene; a disk in a capture would light surfaces again from
		// the probe, unshadowed and box-projected to the wrong place. A highlight depends on where it is seen from: seen from the
		// probe's center and looked up from elsewhere, a polished tank's sun streak showed on wet ground as a bright patch in the
		// wrong place (lookdev.patch). (The procedural sky's disk is part of its environment cube, as for every surface's image
		// light, and surfaces keep the image light's specular.)
		bool ProbeCapture = false;
		// The frame starts at this plane: surfaces, transparent ones and particles are cut off behind it, exactly, and what lies
		// behind it is culled, while the lights there and the shadows cast from there stay (a mirrored view's scene: what stands
		// behind the mirror must not show in it). World-space text and canvases, which a frame with HDROutput does not draw, are not
		// cut. The outdoor air (haze, height fog) begins at the plane too, its distances still measured from the camera. Needs
		// GraphicsDeviceInfo::SupportsClipDistance: on a device without it Render fails.
		std::optional<SceneClipPlane> ClipPlane;
		// The faces of the scene's lights show: the atmosphere's sun disk, and the glow of area lights' surfaces
		// (LightSurfaceComponent), which are black without. Off in a mirrored view: a light's highlight on the mirror is its face's
		// reflection already.
		bool LightSources = true;
		// The scene's planar reflections are drawn where the renderer has them (SceneRendererSpecification::MaxPlanarReflections). Off, the
		// frame shows their surfaces with the other reflections, and the memory they take goes.
		bool PlanarReflections = true;
		// The modules' effects (particles) are drawn. Off, no effect pass runs in the frame, as in a ProbeCapture.
		bool DrawEffects = true;
		// Probes shown with these captures instead of their own (a probe without a Capture of its own too); the span must stay
		// valid during Render.
		std::span<const ReflectionProbeCaptureOverride> ReflectionProbeCaptures;
		// The time since this renderer's previous frame: what automatic exposure adapts over, point and spot shadows fade over
		// (SceneRenderer::c_LocalShadowFadeSeconds) and global illumination's moving objects rest and fade by
		// (RenderData::c_GIMoverRestSeconds, c_GIMoverFadeSeconds); unset, the wall clock between its frames (at most 0.25 s, so
		// pauses do not turn into one huge step). Tests and tools that step time, and tests that compare two renderers' frames,
		// set it.
		std::optional<float> AdaptationSeconds;
		// The scene's motion blur applies (PostProcessComponent::MotionBlur, unless the quality turns it off). Editor views and
		// renderers of single images (captures, thumbnails) turn it off: they never blur.
		bool MotionBlur = true;
		// Depth of field through this lens (unless the quality's DepthOfField row turns it off): programs set it when they view
		// through a scene camera with DepthOfField on (CameraLens::FromEntity); unset, nothing is defocused.
		std::optional<CameraLens> Lens;
		// The film grain's pattern (PostProcessComponent::FilmGrain): unset, the renderer's frame count, so the grain changes
		// every frame as film's; set, that seed. Renderers of single images (captures, thumbnails) set it so a picture taken
		// again is the same.
		std::optional<uint32_t> GrainSeed;

		// The overlays below are drawn over the finished image (after tone mapping and anti-aliasing) with exact display
		// colors; all of them are off by default.

		// Infinite grid on a world plane through the origin (GridPlane: the ground, y = 0, by default), hidden behind scene
		// geometry: minor lines every GridSpacing world units, a major line every GridMajorEvery lines, the axes in their
		// colors (GridAxisXColor, GridAxisYColor, GridAxisZColor). Where lines get denser than the pixels, the next coarser
		// level (GridMajorEvery times the spacing) takes over, so some level always shows. It fades out between half the fade
		// distance and the fade distance from the camera; 0 never fades (orthographic views, whose distance means nothing).
		// GridBehindScene makes it the scene's backdrop instead: it shows only where no geometry was drawn, wherever the plane
		// lies (orthographic front and side views, whose upright plane would otherwise cross the level).
		bool ShowGrid = false;
		SceneGridPlane GridPlane = SceneGridPlane::XZ;
		bool GridBehindScene = false;
		float GridSpacing = 1.0f;
		uint32_t GridMajorEvery = 10;
		float GridFadeDistance = 100.0f;
		glm::vec4 GridMinorColor = { 0.5f, 0.5f, 0.5f, 0.35f };
		glm::vec4 GridMajorColor = { 0.6f, 0.6f, 0.6f, 0.6f };
		glm::vec4 GridAxisXColor = { 0.9f, 0.2f, 0.2f, 1.0f };
		glm::vec4 GridAxisYColor = { 0.3f, 0.8f, 0.25f, 1.0f };
		glm::vec4 GridAxisZColor = { 0.2f, 0.35f, 0.95f, 1.0f };

		// Entities outlined as selected: OutlineWidth pixels around their visible silhouette. The outline follows the
		// entity-ID buffer, so it covers opaque and alpha-masked surfaces (not alpha-blended ones). Entities of other scenes
		// are ignored. The span must stay valid during Render.
		std::span<const Entity> SelectedEntities;
		glm::vec4 SelectionColor = { 1.0f, 0.55f, 0.1f, 1.0f };
		uint32_t OutlineWidth = 2; // 1-8 pixels

		// Debug lines to draw this frame (null for none); see DebugDraw.
		const DebugDraw* DebugShapes = nullptr;

		// Entities tinted first, under the other overlays (debug views such as the editor's streaming and LOD views): every
		// pixel whose entity-ID buffer entry is a listed entity is blended with its color, every other pixel stays exactly as
		// it was. Like the outline it follows the entity-ID buffer (opaque and alpha-masked surfaces). Entities of other
		// scenes and invalid ones are ignored; an entity listed twice keeps its first color. The span must stay valid during
		// Render.
		std::span<const SceneEntityTint> EntityTints;

		// The motion debug view, drawn first (Overlay/MotionView.frag): every pixel's motion since the renderer's previous frame
		// (MotionVectors, which it implies) as a color over the image, its hue the direction on screen (right red, up
		// yellow-green, left cyan, down violet) and its strength the speed, full at 16 pixels a frame; still pixels show the
		// image darkened. Where nothing was drawn (the sky) the motion is the camera's.
		bool ShowMotionVectors = false;
		// The shadows debug view, drawn first (Overlay/ShadowView.frag): every pixel the scene drew colored by the screen pixels
		// one texel of the sun's cascade that shades it spans there (a texel's world size over a pixel's facing the camera at the
		// pixel's view distance, Include/ShadowView.slang), from ShadowViewColors[0] at one or fewer through [1] at two to [2] at
		// four or more, linear in stops; a checker of the texels where they span more than about 1.4 pixels, white cascade edges
		// and hatched blend bands. Pixels no cascade covers show the image under a gray veil, the sky the image darkened. The
		// frame also counts its pixels by cascade and ratio (SceneRenderer::GetShadowViewStats, read back frames later).
		bool ShowShadowView = false;
		// Display colors (sRGB; alpha unused) of the ramp: green, yellow and red by default (the editor passes its theme's).
		std::array<glm::vec4, 3> ShadowViewColors = { { { 0.24f, 0.75f, 0.55f, 1.0f }, { 0.91f, 0.76f, 0.30f, 1.0f }, { 0.90f, 0.33f, 0.29f, 1.0f } } };

		// The wireframe debug view (SceneRendererGeometryViews.cpp): the edges of every triangle the frame drew (opaque, alpha-masked,
		// glass and blended surfaces, at the levels of detail and with the skins drawn) in WireframeColor (sRGB, alpha its opacity) over
		// the image, where no surface lies in front of them. It needs the device's non-solid fill mode (GraphicsDeviceInfo::
		// SupportsWireframe): without it the image is drawn without the lines, and the frame reports why.
		bool ShowWireframe = false;
		glm::vec4 WireframeColor = { 0.93f, 0.92f, 0.89f, 0.8f };
		// The culled debug view (SceneRendererGeometryViews.cpp): the bounds of the mesh renderers in the frustum that the frame's
		// culling left out, as boxes over everything: CulledColors[0] those below RendererQualitySettings::MinProjectedPixels (each
		// box grown to RenderData::c_CulledViewMinPixels across its diagonal), [1] those hidden behind what the view drew (occlusion culling, which only
		// the GPU-driven path does). Both paths record them where they decide (the CPU's extraction, Scene/Cull.comp's counting
		// passes). Display colors (sRGB; alpha unused).
		bool ShowCulled = false;
		std::array<glm::vec4, 2> CulledColors = { { { 0.91f, 0.76f, 0.30f, 1.0f }, { 0.90f, 0.33f, 0.29f, 1.0f } } };

		// A lighting debug view (SceneLightingView). Lighting and Indirect change what the forward pass shades and are exposed and
		// tone mapped as the image is; AmbientOcclusion and Albedo write their values (unexposed) and Luminance keeps the lit
		// image, and the three replace the finished image with their values in LightingColors (Overlay/LightingView.frag,
		// first among the overlays; the motion view is left out with one). Every view measures its frame
		// (SceneRenderer::GetLightingViewStats). A change of the view starts the temporal history again, and while
		// AmbientOcclusion or Albedo shows, whose values are not light, the automatic pre-exposure holds its value. Frames with
		// HDROutput shade with the view but measure and replace nothing.
		SceneLightingView LightingView = SceneLightingView::None;
		LightingViewColors LightingColors;

		SceneRayTracingOptions RayTracing;
		// The path-traced view instead of the lit image (PathTracing.h).
		PathTracingOptions PathTracing;
	};

	// One of the scene's planar reflections as a renderer's latest frame saw it (SceneRenderer::GetPlanarReflections).
	struct PlanarReflection
	{
		entt::entity Entity = entt::null;
		PlanarReflectionOrder::State State = PlanarReflectionOrder::State::OutsideView;
		PlanarReflectionOrder::Plane Plane;
		float Coverage = 0.0f; // Share of the screen it covers
		// How much of the reflection shows: 1, falling to 0 toward the component's MaxDistance and, by time, in the plane that loses
		// its place to another; one that was seen without its reflection rises from 0 (SceneRenderer::c_PlanarFadeSeconds, where
		// lighting updates spread over frames; a camera cut shows every plane as it stays).
		float Fade = 0.0f;
		double Distance = 0.0; // Meters from the camera to its nearest point
		// Drawn planes: the camera that saw the reflection and what it saw, in Size texels: luminance in nits times the frame's
		// pre-exposure (RGBA16F) and depth (reversed-Z). A point the plane shows at (u, v) of Camera's view of the scene (without the
		// frame's own jitter) lies at (1 - u, v) + Jitter / Size of them: in frames temporal anti-aliasing resolves the picture is
		// jittered too, by Jitter of its own texels (+y down): the frame's own offset, turned left to right as the picture is. At the
		// view's size each pixel then finds its sample at a texel's center, and a smaller picture gives the history what a single one
		// cannot hold. The textures are valid until the renderer's next frame.
		SceneCamera Camera;
		glm::vec2 Jitter = glm::vec2(0.0f);
		glm::uvec2 Size = glm::uvec2(0);
		nvrhi::ITexture* Color = nullptr;
		nvrhi::ITexture* Depth = nullptr;
		// What rough surfaces read (null when there is no memory for it: they then show the picture sharp), from half the picture's
		// size on (Effects/PlanarPicture.comp): the light of what belongs to the mirror, and how near it is, in every level they have.
		// They are written as the frame shows the plane.
		nvrhi::ITexture* Blurred = nullptr;
		nvrhi::ITexture* Nearness = nullptr;
		// Where the picture has motion vectors, how far each texel's surface moved in it since the previous frame (UV units, as the
		// velocity target); null otherwise. PreviousPlane is where the plane was then.
		nvrhi::ITexture* Motion = nullptr;
		PlanarReflectionOrder::Plane PreviousPlane;
	};

	struct SceneRendererStats
	{
		static constexpr size_t c_LODStatCount = 8;

		// The frame has the scene ready to trace (SceneRenderer::GetRayTracingScene), and what it holds; RayTracingReady is
		// RayTracingScene::IsReady.
		bool RayTracing = false;
		bool RayTracingReady = false;
		RaySceneStats RayScene;
		PathTracingStats PathTracing; // SceneRenderOptions::PathTracing

		bool Rendered = false; // False when the last Render call drew nothing (see Render)
		// The GPU culled and drew the opaque and alpha-masked instances and the shadows (SceneRendererSpecification::GPUDriven):
		// their counts arrive frames later in SceneRendererGPUStats, and Instances, Triangles, DrawCalls, OpaqueDrawCalls,
		// InstancesPerLOD, SkinnedInstances, ShadowCasters and ShadowDrawCalls count only what the CPU drew (transparent
		// surfaces). DrawCommands counts every draw call the CPU recorded.
		bool GPUDriven = false;
		// The GPU-driven frame culled the render scene's proxies on the GPU. A render scene without proxies has nothing to cull:
		// its frames record none of the culling's passes, no occlusion culling and no visibility feedback (only the counters
		// the lights' culling writes, and with them the statistics, keep coming).
		bool GPUCulled = false;
		// The frame's requests came from the GPU's visibility feedback (SceneRendererSpecification::VisibilityFeedback); its
		// VisibleProxies and CulledInstances then count only the proxies the CPU still looked at.
		bool FeedbackRequests = false;
		// The frame's cascades were occlusion culled (SceneRendererSpecification::OcclusionCulling, while it pays); never in a frame
		// that kept every cascade.
		bool ShadowOcclusionCulled = false;
		uint32_t PlanarReflections = 0; // Planes drawn for the frame, each a view of the scene (their own draws are not counted here)
		uint32_t PlanarReflectionsFading = 0; // Of those, planes whose Fade still changes by time: the image is not what it settles at
		uint32_t PlanarViews = 0;             // Renderers kept for planes, in view or not
		uint32_t RetiredPlanarViews = 0;      // Those of planes that went, until the GPU has finished with them
		uint32_t DrawCalls = 0;       // Draw calls of the forward passes (opaque and transparent)
		uint32_t OpaqueDrawCalls = 0; // Of those, opaque batches: also the draw calls of the depth prepass
		uint32_t ShadowDrawCalls = 0; // Draw calls into the shadow cascades
		uint32_t DrawCommands = 0;    // Draw commands the CPU recorded for the scene's meshes in every pass (shadows, prepass, forward)
		uint32_t Instances = 0;       // Drawn submesh instances
		uint32_t CulledInstances = 0; // Mesh renderers outside the view frustum
		// CPU path: mesh renderers in the view smaller than RendererQualitySettings::MinProjectedPixels (not drawn).
		uint32_t SizeCulledProxies = 0;
		// GPU-driven frames: mesh renderers in the frustum hidden behind what the view draws (OcclusionCulling; with
		// AddGPUCounts).
		uint32_t OccludedProxies = 0;
		// GPU-driven frames: casters hidden in a cascade behind what it draws, summed over cascades (OcclusionCulling; with
		// AddGPUCounts).
		uint32_t OccludedCasters = 0;
		uint64_t Triangles = 0;
		// Drawn submesh instances per selected level of detail; the last entry also counts all higher levels.
		std::array<uint32_t, c_LODStatCount> InstancesPerLOD = {};
		uint32_t Lights = 0;          // Rendered lights: the directional light plus the point, spot and rect lights (the GPU-driven
		                              // path's are counted on the GPU: SceneRendererGPUStats::Lights, AddGPUCounts)
		uint32_t AreaLights = 0;      // Of Lights, the rect lights (the GPU-driven path's: SceneRendererGPUStats::AreaLights)
		uint32_t CulledLights = 0;    // Point, spot and rect lights outside the view frustum
		uint32_t DroppedLights = 0;   // Visible point, spot and rect lights beyond SceneRendererSpecification::MaxLights
		// The scene's transient lights (effects' Light modules: RenderLights::GetTransientCount), in or out of view, and those its
		// cap left out (RenderLights::GetDroppedTransientCount: the farthest from the scene's view).
		uint32_t TransientLights = 0;
		uint32_t DroppedTransientLights = 0;
		uint32_t Materials = 0;       // Distinct materials drawn
		// Of the materials drawn and casting shadows, those whose flags and texture maps the frame took over from an earlier
		// frame's (the same materials and textures used the same ways: still frames), with their assets looked up in one call
		// to the asset manager (AssetResolveCache::Replay) instead of one by one.
		uint32_t ReusedMaterials = 0;
		uint32_t PendingAssets = 0;   // Distinct meshes, materials and textures still loading (drawn with fallbacks or skipped)

		// The render scene (RenderScene) and what the frame cost.
		uint32_t VisibleProxies = 0;         // Mesh renderers whose bounds intersect the view frustum
		uint32_t ProxyUpdates = 0;           // Render proxies updated since this renderer's previous frame (changed components, transforms, mesh layouts)
		uint64_t InstanceBytesUploaded = 0;  // Instance data and draw lists uploaded this frame (nothing when nothing changed)
		uint32_t InstanceUploadRanges = 0;   // Separate ranges of instance data uploaded
		uint64_t ProxyBytesUploaded = 0;     // Culling records of the render scene's GPU copy uploaded this frame (RenderData::GPUProxy)
		uint64_t VisibilityBytesUploaded = 0; // Proxies' visibility bits uploaded to the GPU copy this frame (RenderScene::GetProxyVisibility)
		// New proxies whose records and instances wait for a later frame's upload (NewInstanceBytesPerFrame): not drawn yet.
		uint64_t DeferredInstanceBytes = 0;
		uint32_t DeferredProxies = 0;
		// Material data the render scene's GPU copy uploaded in this frame's update (materials built again: loaded, edited,
		// dropped, or a texture of theirs was).
		uint64_t MaterialBytesUploaded = 0;
		float ExtractMs = 0.0f;              // CPU time of culling, asset resolution and gathering draws (view and shadows)
		float SortMs = 0.0f;                 // CPU time of sorting the draws into batches and draw lists
		uint32_t RequestsByVisibility = 0;   // Distinct meshes, materials and textures requested for drawing
		uint32_t PrefetchRequests = 0;       // Distinct meshes and materials requested at Low priority within the prefetch distance
		uint32_t GetAssetCalls = 0;          // Asset manager lookups: at most one per distinct asset
		// Meshes requested as if in view because their bounds are not known yet (RenderScene::GetMeshesWithoutBounds:
		// never loaded, none recorded), counted in RequestsByVisibility too.
		uint32_t MeshesWithoutBounds = 0;
		bool EnvironmentLighting = false; // A sky light's environment (map or procedural sky) lights the scene
		// Environment cubes computed this frame (with their irradiance and prefiltered maps): 1 when the environment map
		// or the procedural sky's parameters (colors, sun size and intensity, the sun's direction and color) changed, also when a
		// new EnvironmentResolution filtered only the prefiltered map again. An environment map's environment that another
		// renderer computed is taken over, not computed (0).
		uint32_t EnvironmentUpdates = 0;
		// The atmosphere (SkyLightSource::Atmosphere): whether the frame's sky is it; its tables computed this frame (1 when
		// its settings or the sun's color changed: transmittance and multiple scattering) and its sky-view tables (when the
		// sun moved, the camera changed height band or the settings changed); the steps of an environment refresh recorded
		// this frame (SceneRenderer::c_AtmosphereRefreshSteps make one: the cube's six faces, its levels, the irradiance and
		// each prefiltered level; at most 1 a frame with SceneRendererSpecification::SpreadLightingUpdates), and whether one
		// is still under way. The directional light's color is multiplied by SunTransmittance, the share of its light that
		// reaches the ground through the atmosphere (1 without one).
		bool Atmosphere = false;
		// The frame drew aerial perspective (SkyLightComponent::AerialPerspective under the atmosphere, a perspective camera).
		bool AerialPerspective = false;
		uint32_t AtmosphereTableUpdates = 0;
		uint32_t AtmosphereSkyViewUpdates = 0;
		uint32_t EnvironmentRefreshSteps = 0;
		bool EnvironmentRefreshPending = false;
		glm::vec3 SunTransmittance = glm::vec3(1.0f);
		bool PreviewLighting = false;     // SceneRenderOptions::PreviewEnvironment lit the scene (UsesPreviewLighting)
		// The forward passes drew with the shaders that shade rect lights: the scene has a rect light (a RectLightComponent,
		// drawn or not, in view or not)
		bool AreaLightShading = false;
		// Decals drawn: in view, within their fade distance, their materials loaded (both draw paths; RenderDecals)
		uint32_t Decals = 0;
		// The opaque pass drew with the shaders that lay decals (PipelineKey::Decals): Decals above 0
		bool DecalShading = false;
		bool HeightFog = false;           // The scene's height fog (SceneRenderer::FindHeightFog) was drawn
		uint32_t ShadowCasters = 0;       // Instances drawn into shadow cascades (summed over cascades)
		// GPU-driven frames: the cascades (a bit each) that kept their shadow map layer from the previous frame
		// (SceneRendererSpecification::CacheShadowCascades); the GPU's counts still count their casters.
		uint32_t CachedCascadeMask = 0;
		// Casters left out of cascades in which they would span less than a texel (summed over cascades): they would only flicker.
		uint32_t SubTexelCasters = 0;
		uint32_t SkinnedInstances = 0;    // Drawn instances of posed skinned meshes (view; also counted in Instances)
		// Animators whose meshes the frame drew (in view or by their shadows) with a pose older than their time: WhenVisible
		// ones that skipped their poses while unseen; the next frame shows them posed (a capture renders again for it).
		uint32_t StalePoses = 0;
		uint64_t PaletteBytesUploaded = 0; // Joint matrices uploaded this frame (only palettes that changed)
		uint32_t DebugLines = 0;          // Lines drawn from SceneRenderOptions::DebugShapes
		uint32_t DebugTriangles = 0;      // Triangles drawn from SceneRenderOptions::DebugShapes
		uint32_t OutlinedEntities = 0;    // Selected entities of the rendered scene
		uint32_t TintedEntities = 0;      // Entities of SceneRenderOptions::EntityTints in the rendered scene
		uint32_t Texts = 0;               // Text components drawn
		uint32_t ScreenSpaceTexts = 0;    // Of those, screen-space ones (the HUD)
		uint32_t HiddenScreenSpaceTexts = 0; // Screen-space text left out (SceneRenderOptions::DrawScreenSpaceText is off)
		uint32_t ExcludedTexts = 0;       // World-space text left out by its entity's visibility bits (ExcludeProxyBits)
		uint32_t TextGlyphs = 0;
		uint32_t PendingTextGlyphs = 0;   // Glyphs waiting for rasterization (budgeted per frame), drawn on a later frame
		uint32_t RasterizedTextGlyphs = 0; // Glyphs added to font atlases this frame (see TextRenderer::c_FrameRasterBudget)
		SceneOverlayStats Overlays;       // The overlay passes (the game UI); their PendingAssets count in PendingAssets too
		SceneEffectStats Effects;         // The effect passes (particles); their PendingAssets count in PendingAssets too
		// Motion (SceneRenderOptions::MotionVectors): whether the frame had the renderer's previous frame to compare with, and
		// what it copied into the motion history at its end: instances and joint matrices, all of them (MotionFullCopy) without
		// a history or when the scene's GPU copy wrote more since the previous frame than its write log remembers.
		bool MotionHistory = false;
		bool MotionFullCopy = false;
		uint32_t MotionCopiedInstances = 0;
		uint32_t MotionCopiedJoints = 0;
		// Temporal anti-aliasing (SceneRendererSpecification::TemporalAntiAliasing): whether the frame was drawn with it, the
		// frames its history holds (1 on a frame that reset it, 0 without it), the history's resets since the renderer was
		// made, and the frame's jitter in pixels (+x right, +y down; SceneRenderer::GetTemporalJitter of phase
		// (TemporalFrames - 1) modulo c_TemporalJitterPhases, 0 without it).
		bool TemporalAntiAliasing = false;
		uint32_t TemporalFrames = 0;
		uint32_t HistoryResets = 0;
		glm::vec2 Jitter = glm::vec2(0.0f);
		// Ambient occlusion's samples per pixel (slices x steps per side x 2, RendererQualitySettings::AmbientOcclusionQuality);
		// 0 in frames without it.
		uint32_t AmbientOcclusionSamples = 0;
		// Local light shadows (RendererQualitySettings::LocalShadowAtlasSize): the shadowed point and spot lights in view (those
		// that ask for a shadow), those given one (atlas tiles: at most Quality.MaxShadowedLocalLights, and what the atlas holds),
		// those still fading out the shadow they lost, those of the lights given one whose shadow is still fading in, the shadow
		// views (tiles) drawn this frame, and those of the lights given a shadow still waiting to be drawn (their lights cast no
		// shadow until all of theirs are drawn, or keep the shadows drawn before they changed).
		uint32_t LocalShadowRequested = 0;
		uint32_t LocalShadowLights = 0;
		uint32_t LocalShadowFading = 0;
		uint32_t LocalShadowFadingIn = 0;
		uint32_t LocalShadowViewsDrawn = 0;
		uint32_t LocalShadowViewsPending = 0;
		// Of the lights given a shadow, the atlas tiles the rect lights hold: six each, a face no receiver needs (behind a
		// one-sided light) keeping its cleared tile.
		uint32_t AreaShadowTiles = 0;
		// CPU time of deciding the frame's local shadows, a part of ExtractMs: the lights' ranks and tiles, the changes that
		// reach their views, the views to draw and those views' casters (what grows with lights times moved proxies).
		float LocalShadowFindMs = 0.0f;
		// The tile size of the first of the lights given a shadow, by rank (the first min(LocalShadowLights,
		// c_LocalShadowStatsLights) entries; 128 to RendererQualitySettings::LocalShadowMaxTile texels), and how many of them have
		// tiles of each size (entry i: 128 << i texels). A light given a shadow counts once it has its tiles (when the atlas has
		// no room for a new one, it waits).
		static constexpr size_t c_LocalShadowStatsLights = 64;
		static constexpr size_t c_LocalShadowSizeClasses = 7;
		std::array<uint16_t, c_LocalShadowStatsLights> LocalShadowTileSizes = {};
		std::array<uint32_t, c_LocalShadowSizeClasses> LocalShadowSizeCounts = {};
		// The quality the frame drew with (SceneRenderer::GetQuality), and the sun's cascades' texels each way
		// (SceneRenderer::GetShadowMapSize: the resolution resolved for the viewport's rows, after the limits and an
		// allocation's fallback).
		RendererQualitySettings Quality;
		uint32_t ShadowMapSize = 0;
		// Reflection probes (SceneRendererSpecification::MaxReflectionProbes): those the frame shaded with, the captures it
		// converted into the renderer's cube array, and the probes kept in view still waiting for their capture to load or be
		// converted (the sky lights their surfaces meanwhile), or, after a new resolution, for its cubes to take over (every
		// probe in view: those the old cubes still shade too).
		uint32_t ReflectionProbes = 0;
		uint32_t ReflectionProbeConversions = 0;
		uint32_t ReflectionProbesPending = 0;
		uint32_t RoomLights = 0; // Of ReflectionProbes, the rooms lit by place (ReflectionProbeComponent::RoomLight)
		// The rooms the frame kept the haze and the fog out of (RoomList): 0 in a frame with neither.
		uint32_t Rooms = 0;
		// Whether the frame traced screen-space reflections (PostProcessComponent::ScreenSpaceReflections, scaled by
		// RendererQualitySettings::Reflections): Checkerboard only with temporal anti-aliasing, from the second frame of its
		// history on (they read the previous frame's resolved image); Spatial and SpatialHigh with or without it, from the
		// second frame on (they read that image too, or without it the previous frame's color copy). ScreenSpaceReflectionsPending:
		// a Spatial frame that asked for them had no previous picture to read (the first frame, a camera cut, a reset); it kept
		// one for the next.
		bool ScreenSpaceReflections = false;
		bool ScreenSpaceReflectionsPending = false;
		// Whether the frame's reflections were traced through the scene (Traced, TracedHigh); ScreenSpaceReflections is false then. While
		// the scene is not ready for rays yet (meshes load, structures build) they are pending and the screen-space ones show.
		bool TracedReflections = false;
		bool TracedReflectionsPending = false;
		// Global illumination (world-space radiance cascades over a voxel clipmap; Docs/DeveloperGuide.md, "Global
		// illumination"): the frame ran it (a GI view showed); its voxel levels 0-2 were incomplete (a rebuild or a jump under
		// way: what reads them falls back); settled (nothing left to voxelize, not pending, and with every bounce GISettleFrames
		// frames since the light last changed; true without GI); the triangles it voxelized, the regions left for later frames,
		// the proxies left out until resident with their mesh or while they move, and the submeshes its regions left out
		// (VoxelFrame::UnvoxelizedSubmeshes: past a mesh's 256th, or past a frame's limits; logged the first time while the
		// renderer's GI lives). GISettleFrames: the frames the scene's bounces take to settle (GlobalIllumination::GetSettleFrames
		// of its brightest albedo; 0 with one bounce).
		bool GlobalIllumination = false;
		bool GlobalIlluminationPending = false;
		bool GlobalIlluminationSettled = true;
		bool GlobalIlluminationRays = false; // Its rays were traced against the scene's triangles this frame, not marched through the voxels
		// Its light changes yet without a change of the scene, so it is not settled: a traced level marches until the scene's structures
		// are built, or traces while meshes, materials or textures its rays meet are loading. False where rays cannot be traced.
		bool GlobalIlluminationWaitsForRays = false;
		// Asked for, or at another level, but its pipelines are not compiled yet (SceneRendererSpecification::WaitForPipelines off): the
		// frame drew without it, or at the level before (GlobalIllumination says which), and it is pending and not settled.
		bool GlobalIlluminationWaitsForPipelines = false;
		// The frame's forward passes drew with the shaders that read global illumination's field (PipelineKey::Field): the field
		// was joined into the image, or one of its views showed. False in every other frame, the pending ones too: those draw
		// with shaders that hold nothing of the field.
		bool GlobalIlluminationShaded = false;
		// ...with the near probes' gather as well (PipelineKey::NearProbes; Ultra's GI): they ran this frame and were read.
		bool GINearProbesShaded = false;
		uint32_t GIVoxelizedTriangles = 0;
		uint32_t GIQueuedRegions = 0;
		uint32_t GIWaitingProxies = 0;
		uint32_t GIMovingProxies = 0;      // In the dynamic layer: moving, or resting for less than c_GIMoverRestSeconds
		uint32_t GIMoverBricks = 0;        // Bricks of voxels the dynamic layer writes its boxes and fades into this frame
		uint32_t GIMoverFades = 0;         // Of those: bricks fading, where a proxy started to move or rested within c_GIMoverFadeSeconds
		// Moving proxies the layer does not hold: past its boxes or bricks, or not ready (their mesh or instances not resident). In
		// no voxel until they rest.
		uint32_t GIMoversLeftOut = 0;
		// The dynamic layer's dispatches the frame recorded: 0 when none of its passes ran. The frame after the layer's last bricks
		// still puts back what they held, with GIMoverBricks 0.
		uint32_t GIMoverDispatches = 0;
		uint32_t GIUnvoxelizedSubmeshes = 0;
		uint32_t GISettleFrames = 0;
		// The frames the field's history has accumulated, this one included, since it last started again (a cut, a pending frame,
		// another render scene, its first frame; ResetHistory leaves it: Docs/DeveloperGuide.md, "Global illumination": History).
		// Settled waits for GetGIHistorySettleFrames of them, and as many since the light's inputs last changed.
		uint32_t GIHistoryFrames = 0;
		// The frame's regions where something moves, for the field's history (RenderData::GIHistoryRegion: movers where they are, where
		// they were, hand-overs, in that order), and those past c_GIMaxHistoryRegions left out (the last hand-overs).
		uint32_t GIHistoryRegions = 0;
		uint32_t GIHistoryRegionsLeftOut = 0;
		// The turn of the field's rays this frame (GlobalIllumination::GetFrameRotation's frame): 0 where the history started again,
		// one more each frame, held while the light jumps frame after frame (a dragged sun).
		uint32_t GITurn = 0;
		// How many times as many sub-rays per axis the frame's finest probes traced (GlobalIllumination::GetRayBoost; 1 while they march,
		// 0 before the first light).
		uint32_t GIRayBoost = 0;
		// Copies of the scene's color the frame made for transmissive surfaces and spatial reflections (CopySceneColor): 0 or 1, and 2 in a
		// frame that TAA resolves which has both (the glass sees what is behind it, the next frame's reflections the finished picture).
		uint32_t SceneColorCopies = 0;
		// Instances drawn into shadow views (summed over views) and their draw calls (the GPU-driven path's are counted on the
		// GPU: SceneRendererGPUStats::LocalShadowInstances, LocalShadowDraws, AddGPUCounts).
		uint32_t LocalShadowCasters = 0;
		uint32_t LocalShadowDrawCalls = 0;
		// The pre-exposure: the power of two every writer of the frame's HDR target multiplied its luminance by (shading, the sky,
		// fog and the clear color; the temporal history holds the same scale), so real luminance such as a 100,000 lux sun stays
		// within half floats (the exposure divides it out again). Forced (SceneRenderOptions::PreExposure); with manual exposure
		// the power of two nearest 2^Exposure; with automatic exposure the one nearest a quarter of the renderer's own metered
		// multiplier (two stops of headroom: the sun's disk), read back frames later without a stall, changed only when off by
		// more than a stop; 1 after ResetExposureAdaptation until a readback arrived. Settled when forced, with manual exposure,
		// or once a readback of the renderer's metering of a frame drawn with the current value arrived and kept it: until
		// then the brightest and darkest values of the frame may have overflowed or lost precision (captures wait for it).
		float PreExposure = 1.0f;
		bool PreExposureSettled = false;
		// The sun's cascades the frame laid out (SceneRenderer::FindShadowCasters): the first CascadeCount entries, 0 without a
		// shadowed sun (the shadows debug view reports them).
		std::array<ShadowCascadeStats, RenderData::c_MaxCascades> Cascades = {};
		uint32_t CascadeCount = 0;
		// The frame drew the sun's screen-space shadow mask (SceneRenderer::GetScreenShadowTexture): every frame with a shadowed sun.
		bool ScreenShadows = false;
		// The shadowed rect lights the frame drew area shadow masks for (at most RenderData::c_MaxAreaShadowMasks; opaque
		// surfaces take their shadows from them, SceneRenderer::GetAreaShadowMasks).
		uint32_t AreaShadowMasks = 0;
		// The point and spot lights whose shadows the soft filter draws (RendererQualitySettings::LocalShadowSoftness LightSize,
		// a SourceRadius, every view drawn for it: LocalShadowData::Penumbra), and those of them whose opaque surfaces take it
		// from a screen-space mask (at most RenderData::c_MaxSoftLocalShadowMasks; the others keep the fixed filter there).
		uint32_t LocalShadowSoftLights = 0;
		uint32_t LocalShadowSoftMasks = 0;
		// Automatic exposure, from the newest readback of the renderer's metering (frames late, as the pre-exposure's): the
		// adapted log2 average luminance, the exposure key's stops and the log2 luminance of the sun's gray card the key compares
		// with (unset without a directional light). Unset with manual exposure and until a readback arrived.
		std::optional<float> ExposureLog2Luminance;
		float ExposureKeyStops = 0.0f;
		std::optional<float> ExposureKeyReferenceLog2;
		// Motion blur (PostProcessComponent::MotionBlur): whether the frame's passes ran (not without a motion history or on a
		// camera cut), their samples per pixel and their tile size in pixels.
		bool MotionBlurred = false;
		uint32_t MotionBlurSamples = 0;
		uint32_t MotionBlurTileSize = 0;
		// Depth of field (SceneRenderOptions::Lens): whether the frame's passes ran, with the lens they used and the circle of
		// confusion (diameter, pixels) of a point infinitely far through it.
		bool DepthOfField = false;
		CameraLens DepthOfFieldLens;
		float DepthOfFieldInfinityCoC = 0.0f;
		// The bloom levels the frame used (PostProcessComponent::BloomRadius; 0 without bloom).
		uint32_t BloomLevels = 0;
		// The frame's last pass that wrote the display image dithered it (SceneRendererSpecification::DitherOutput, and an 8-bit
		// or 10-bit UNORM target).
		bool Dithered = false;
		// The frame was anti-aliased morphologically (AntiAliasingMode::Morphological).
		bool MorphologicalAntiAliasing = false;
		// The Post Process's color lookup was applied (PostProcessComponent::ColorLookup at an intensity above 0, loaded).
		bool ColorLookup = false;
		// The lens flare pass ran (PostProcessComponent::LensFlare above 0), and whether the directional light's disk was in
		// front of the camera for its starburst.
		bool LensFlare = false;
		bool LensFlareSun = false;
		// A lighting view is on (SceneRenderOptions::LightingView) and no statistics of a frame drawn with it since it was chosen
		// arrived yet (SceneRenderer::GetLightingViewStats).
		bool LightingViewPending = false;
		// The scene has a kind of material whose pipelines are still being compiled (SceneRendererSpecification::WaitForPipelines off): its
		// draws lack the coat, the ripples or the box projection until then.
		bool MaterialFormsPending = false;
	};

	// What the GPU did for a frame of a renderer, known frames later (SceneRenderer::GetGPUStats).
	struct SceneRendererGPUStats
	{
		bool HasTimes = false;
		uint64_t Frame = 0;    // The frame profiler's frame the times belong to (FrameSample::Index)
		float BusyMs = 0.0f;   // The renderer's GPU stages added up
		std::vector<GPUStageTime> StageMs; // Per GPU stage the renderer timed (FrameProfiler::Get()'s stage ids)

		// The GPU-driven path's counts (SceneRendererStats::GPUDriven) of the latest frame whose culling completed, and which
		// of the renderer's frames that was (its RenderCount).
		bool HasCounters = false;
		uint64_t CountersRender = 0;
		uint32_t Instances = 0;        // Opaque and alpha-masked instances drawn in the view
		uint32_t ShadowInstances = 0;  // Instances drawn into cascades (summed over cascades)
		uint32_t Draws = 0;            // Indirect draws with instances in the view
		uint32_t ShadowDraws = 0;
		// Of ShadowDraws, those of the cascades' second occlusion phase: of casters a cascade did not draw the frame before (new to
		// it, or found visible again). A record drawn in both phases is two draws where the CPU path makes one.
		uint32_t SecondPhaseShadowDraws = 0;
		uint32_t LocalShadowInstances = 0; // Instances drawn into the local shadow views (summed over views)
		uint32_t LocalShadowDraws = 0;
		uint32_t VisibleProxies = 0;   // Mesh renderers that passed the view's frustum and size tests
		uint32_t SizeCulledProxies = 0; // In the frustum, below RendererQualitySettings::MinProjectedPixels
		uint32_t OccludedProxies = 0;  // In the frustum, hidden behind what the view draws (SceneRendererSpecification::OcclusionCulling)
		uint32_t OccludedCasters = 0;  // In a cascade's box, hidden behind what the cascade draws (summed over cascades)
		// The triangles of those casters in the cascades the frame drew (not in those kept from the frame before), drawn by its first
		// phase or not: what leaving them out saves the next frame.
		uint64_t OccludedCasterTriangles = 0;
		uint32_t SubTexelCasters = 0;
		uint32_t SkinnedInstances = 0;
		uint32_t Lights = 0;           // Point, spot and rect lights in the view (all of them: no SceneRendererSpecification::MaxLights)
		uint32_t AreaLights = 0;       // Of Lights, the rect lights
		uint32_t CulledLights = 0;     // Point, spot and rect lights outside the view
		uint64_t Triangles = 0;        // Of the view's instances
		uint32_t DrawListEntries = 0;  // Instances in the draw list (view and cascades)
		uint32_t Overflow = 0;         // Instances there was no room for (not drawn): 0 unless the buffers could not grow
		std::array<uint32_t, 8> InstancesPerLOD = {};

		// Global illumination's counts of the latest frame that ran it whose copy completed, and which of the renderer's frames
		// that was: tiles of large triangles the voxelizer made, and the triangles that found the tile list full and walked
		// their tiles themselves.
		bool HasGICounters = false;
		uint64_t GICountersRender = 0;
		uint32_t GITiles = 0;
		uint32_t GITileOverflow = 0;
		uint32_t GIDeadProbes = 0;    // Cascade 0's probes inside solids (validity 0)
		uint32_t GILiveProbes = 0;    // Cascade 0's other probes
		uint32_t GISurfaceVoxels = 0; // Voxels of every level that hold a surface (lit or two-sided)
	};

	// A frame's statistics with what the GPU drew added (for SceneRendererStats::GPUDriven frames, as far as the GPU's counts
	// are known: those of frame `gpu.CountersRender`, usually two or three frames older): instances, draws, triangles,
	// levels of detail, shadow casters and visible proxies as the CPU path counts them. Other frames' statistics unchanged.
	SceneRendererStats AddGPUCounts(const SceneRendererStats& stats, const SceneRendererGPUStats& gpu);

	// One instanced draw of a frame: instances of a submesh at one level of detail with one pipeline state.
	struct SceneDrawBatch
	{
		uint32_t MeshSlot = 0; // The render scene's mesh slot (RenderScene::GetMeshHandle)
		uint32_t SubmeshIndex = 0;
		uint32_t LOD = 0;
		bool DoubleSided = false;
		bool Mirrored = false;  // Instances with a mirroring transform: front faces wind clockwise
		bool Skinned = false;   // Posed skinned instances: the skinned pipelines blend their palettes
		bool AlphaMask = false; // Shadow batches: alpha-tested casters
		// Box-projected (MaterialUVProjection) and in the view also rippling and coated materials (MaterialProperties::Ripples, Clearcoat):
		// the pixel shaders' specialization. Shadow batches: alpha-tested casters only (the others run no pixel shader).
		bool BoxProjected = false;
		uint32_t Cascade = 0;   // Shadow batches
		uint32_t FirstInstance = 0; // Into the draw list (SceneRenderer::GetDrawList, GetShadowDrawList)
		uint32_t InstanceCount = 0;

		bool operator==(const SceneDrawBatch&) const = default;
	};

	// Renders a scene: depth/normal/entity-id prepass, ground-truth ambient occlusion, forward physically based
	// shading into an HDR target (directional light with cascaded soft shadows, clustered point and spot lights,
	// image-based lighting from a sky light's HDR environment map or procedural sky), the environment background and
	// transparent surfaces; then post-processing from the scene's PostProcessComponent: automatic exposure, bloom, tone
	// mapping, color grading and FXAA into a display target. Meshes, materials and textures come from the active asset
	// manager and render as soon as they are loaded (fallback textures and the default material are used meanwhile).
	// Editor views (preview lighting, hidden HUD, grid, selection outline, debug lines) are optional; see
	// SceneRenderOptions. Main thread only.
	class SceneRenderer
	{
	public:
		// Unit direction toward the sun of a procedural sky in a scene without a directional light: 45 degrees above the
		// horizon, between +X and +Z.
		static glm::vec3 GetDefaultSunDirection();
		// Unit direction toward the preview sun (SceneRenderOptions::PreviewEnvironment): 55 degrees above the horizon,
		// between +X and +Z, so the faces of a box seen from the editor camera's default direction (from +X+Z, above) get
		// clearly different amounts of light.
		static glm::vec3 GetPreviewSunDirection();
		// Whether SceneRenderOptions::PreviewEnvironment lights the scene: it has no active light of any kind.
		static bool NeedsPreviewLighting(Scene& scene);
		// Whether the preview lights the scene with these options: as NeedsPreviewLighting, or with PreviewWhatIsMissing while the
		// scene lacks a directional light or a sky light (SceneRendererStats::PreviewLighting reports it).
		static bool UsesPreviewLighting(Scene& scene, const SceneRenderOptions& options);
		// The height fog the scene is rendered with: its first active HeightFogComponent, or null.
		static const HeightFogComponent* FindHeightFog(Scene& scene);

		explicit SceneRenderer(const SceneRendererSpecification& specification = {});
		~SceneRenderer();

		SceneRenderer(const SceneRenderer&) = delete;
		SceneRenderer& operator=(const SceneRenderer&) = delete;

		// Sizes the internal render targets. A size beyond the device's texture limit (or a failed allocation) is
		// logged, and Render then fails until a valid size is set.
		void SetViewportSize(uint32_t width, uint32_t height);
		glm::uvec2 GetViewportSize() const { return m_ViewportSize; }

		// Renders the scene into the output texture, or into `target` when given. A target must have the viewport size
		// (the renderer never rescales) and exactly one color attachment, single-sampled non-sRGB UNORM, e.g. the swapchain:
		// values are written sRGB-encoded. Returns false, with GetStats().Rendered false, when nothing was rendered: an
		// empty viewport, or an invalid target or render targets (both logged). Updates the scene's cached world
		// transforms. With overlays or text and a target, the image is composed in the output texture and then copied;
		// without them, a renderer that only renders into targets (a game) never allocates the output texture. The
		// meshes, materials and textures the frame used are let go when it returns, so a renderer that stops rendering
		// keeps none of them resident; only the sky light's environment map stays, in the environment cache, until the
		// environment changes (and the text renderer's glyph atlases keep their fonts).
		bool Render(Scene& scene, const SceneCamera& camera, nvrhi::IFramebuffer* target = nullptr, const SceneRenderOptions& options = {});

		// Has the pipelines the frames of `scene` will draw with compiled on the job system's compiler threads, and returns true
		// once they are there: called every frame while a loaded scene waits to be shown (after RenderScene::PrepareLoadedScene, whose
		// copy of the scene says what its materials are; without one there is nothing to go by, and it returns true), so that the
		// frame that shows it compiles nothing. `target`: the formats of what Render will draw into, null for the output texture.
		// Draws nothing and changes nothing of the renderer's image. Planar reflections and traced reflections have pipelines of their
		// own that this leaves to them.
		bool PreparePipelines(Scene& scene, const SceneRenderOptions& options, const nvrhi::FramebufferInfo* target);

		// RGBA8 UNORM with sRGB-encoded values (display-ready), valid after Render without a target (null until a frame
		// needed it, see Render).
		nvrhi::ITexture* GetOutputTexture() const { return m_OutputTexture; }
		// The frame's HDR scene color (RGBA16_FLOAT): luminance times the frame's pre-exposure (SceneRendererStats::PreExposure).
		nvrhi::ITexture* GetHDRTexture() const { return m_HDRTexture; }
		nvrhi::ITexture* GetDepthTexture() const { return m_DepthTexture; }
		nvrhi::ITexture* GetNormalTexture() const { return m_NormalTexture; }
		nvrhi::ITexture* GetEntityIDTexture() const { return m_EntityIDTexture; } // Null without one (SceneRendererSpecification::EntityIDs)
		nvrhi::ITexture* GetAmbientOcclusionTexture() const { return m_AOTexture; } // 1 = unoccluded
		// The depth's levels ambient occlusion reads from Medium on (Effects/AODepthMips.comp: R32F, RenderData::
		// c_AODepthLevels levels, the viewport's size rounded up to whole groups); null until a frame needs them, and again once a
		// quality without them or a new size released them.
		nvrhi::ITexture* GetAmbientOcclusionDepthTexture() const { return m_AODepthTexture; }
		// The atmosphere's transmittance and sky-view tables (RGBA16_FLOAT, Include/Atmosphere.slang): null while the sky is not
		// the atmosphere.
		nvrhi::ITexture* GetAtmosphereTransmittanceTable() const { return m_Atmosphere ? m_Atmosphere->Transmittance.Get() : nullptr; }
		nvrhi::ITexture* GetAtmosphereSkyViewTable() const { return m_Atmosphere ? m_Atmosphere->SkyView.Get() : nullptr; }
		nvrhi::ITexture* GetAtmosphereMultipleScatteringTable() const { return m_Atmosphere ? m_Atmosphere->MultipleScattering.Get() : nullptr; }
		// Aerial perspective's volume (RGBA16F, 32 x 32 x 64: in-scattered light per lux of sun, then transmittance), null until a
		// frame drew it.
		nvrhi::ITexture* GetAerialVolume() const { return m_Atmosphere ? m_Atmosphere->AerialVolume.Get() : nullptr; }
		// The atmosphere's environment is computed again once the sun moved more than this many degrees, in this many steps.
		static constexpr float c_AtmosphereRefreshAngle = 0.5f;
		static constexpr uint32_t c_AtmosphereRefreshSteps = 6 + 2 + 6; // Faces, the cube's levels and irradiance, prefiltered levels
		// The sky-view table follows the camera's height above the ground in bands of this many meters.
		static constexpr float c_AtmosphereHeightBand = 250.0f;
		// Image-based lighting data of the current environment (null without one); the BRDF lookup table always exists.
		nvrhi::ITexture* GetEnvironmentCube() const { return m_Environment ? m_Environment->Cube.Get() : nullptr; }
		nvrhi::ITexture* GetIrradianceMap() const { return m_Environment ? m_Environment->Irradiance.Get() : nullptr; }
		nvrhi::ITexture* GetPrefilteredMap() const { return m_Environment ? m_Environment->Prefiltered.Get() : nullptr; }
		nvrhi::ITexture* GetBRDFLut() const { return m_BRDFLut; }

		nvrhi::ITexture* GetBloomTexture() const { return m_BloomTexture; } // Level 0 of the bloom chain (half resolution)
		// The bloom chain's span for a radius (PostProcessComponent::BloomRadius, a fraction of the height): log2(radius * height)
		// levels, within [1, `levels`], snapped to a whole number within 1e-4; a frame uses ceil(span) levels.
		static float GetBloomSpan(float radius, uint32_t height, uint32_t levels);
		// The tangents of a camera's half field of view per axis, the lens vignette's (orthographic views: a 60 degree view's).
		static glm::vec2 GetVignetteTangents(const SceneCamera& camera, glm::uvec2 viewportSize);
		// The tone-mapped image FXAA reads (c_LDRFormat, sRGB-encoded, not dithered): null until the render targets exist.
		nvrhi::ITexture* GetLDRTexture() const { return m_LDRTexture; }
		// The motion blur's output (RGBA16F, pre-exposed, alpha 1 where it blurred): null until a frame blurred, and again once
		// the render targets are released.
		nvrhi::ITexture* GetMotionBlurTexture() const { return m_MotionBlurTexture; }
		// The depth of field's output (RGBA16F, pre-exposed, alpha 1 where it changed the image): null until a frame had a lens,
		// and again once the render targets are released.
		nvrhi::ITexture* GetDepthOfFieldTexture() const { return m_DepthOfFieldTexture; }
		// Morphological anti-aliasing's blend weights (RGBA8: the top edge's in rg, the left edge's in ba): null until a frame used
		// it, and again once the render targets are released.
		nvrhi::ITexture* GetMorphologicalWeightsTexture() const { return m_MorphologicalWeights; }
		// The lens flare at a quarter of the resolution (RGBA16F, exposed): null until a frame flared, and again once the render
		// targets are released.
		nvrhi::ITexture* GetLensFlareTexture() const { return m_LensFlareTexture; }
		// The exposure of the latest frame (Include/Exposure.slang): the adapted log2 average luminance and the multiplier of
		// luminance the tone mapping applies.
		nvrhi::IBuffer* GetExposureBuffer() const { return m_ExposureBuffer; }
		// The view's depth pyramid occlusion culling tests against (R32_FLOAT, every level): null without the GPU-driven path.
		nvrhi::ITexture* GetDepthPyramid() const { return m_DepthPyramid; }
		// The motion vectors of the latest frame that asked for them (SceneRenderOptions::MotionVectors): RG16_FLOAT, in UV units
		// (current minus previous position), 0 where nothing was drawn. Null until a frame asks, and again once the render
		// targets are released.
		nvrhi::ITexture* GetVelocityTexture() const { return m_VelocityTexture; }
		// Screen-space reflections' targets (SceneRendererStats::ScreenSpaceReflections): the surface target the prepass writes for
		// them (RGBA16F: the normal-mapped view-space normal, octahedral, the roughness and the metallic factor) and their
		// half-resolution result (RGBA16F: the reflected luminance, pre-exposed and multiplied by the confidence, and the
		// confidence). Null until a frame traces them; released with the other targets.
		nvrhi::ITexture* GetSurfaceTexture() const { return m_SurfaceTexture; }
		nvrhi::ITexture* GetScreenReflectionTexture() const { return m_ScreenReflectionTexture; }
		// What the view's surfaces show of planar reflections (Effects/PlanarSurfaces.comp; RGBA16F: the reflected light, pre-exposed, and how
		// much of the surface's reflections it is), before the frame's own reflections join it. Null until a frame shows one.
		nvrhi::ITexture* GetPlanarSurfaceTexture() const { return m_PlanarSurfaceTexture; }
		// How the images in planar reflections moved (Include/PlanarMotion.slang; R32_UINT): null until a frame with motion vectors shows one.
		nvrhi::ITexture* GetPlanarMotionTexture() const { return m_PlanarMotionTexture; }
		// Spatial and SpatialHigh's trace before the resolve (the same layout at full resolution); null in the other modes.
		nvrhi::ITexture* GetTracedReflectionTexture() const { return m_TracedReflectionTexture; }
		// The scene-color copy transmissive surfaces read (SceneRendererStats::SceneColorCopies): the HDR image before the
		// transparent pass, at half resolution with mips, B10G11R11 or RGBA16F (SceneRendererSpecification::
		// ExtendedStorageFormats). Null until a frame draws a transmissive surface; released with the other targets.
		nvrhi::ITexture* GetSceneColorTexture() const { return m_SceneColorTexture; }
		// The motion history (SceneRenderOptions::MotionVectors): the render scene's instances (RenderData::InstanceData) and
		// joint matrices as this renderer's latest frame with motion drew them, indexed like the scene's GPU copy. Null until a
		// frame asks for motion, and again once the render targets are released.
		nvrhi::IBuffer* GetPreviousInstanceBuffer() const { return m_PreviousInstances; }
		nvrhi::IBuffer* GetPreviousPaletteBuffer() const { return m_PreviousPalette; }
		// The temporal anti-aliasing history's newest image (RGBA16_FLOAT, the resolved HDR scene color of the latest frame drawn
		// with it): null until a frame draws a scene with TAA (SceneRendererSpecification::TemporalAntiAliasing), and again
		// once the render targets are released. Two textures of the viewport's size, used in turn.
		nvrhi::ITexture* GetTemporalHistoryTexture() const { return m_HistoryTextures[m_HistoryIndex]; }
		// The HDR image the latest frame's post-processing read: the resolved one with temporal anti-aliasing, else the HDR target.
		nvrhi::ITexture* GetResolvedHDRTexture() const { return m_TemporalResolved ? m_HistoryTextures[m_HistoryIndex].Get() : m_HDRTexture.Get(); }
		// The local light shadows' depth atlas (RendererQualitySettings::LocalShadowAtlasSize): null until a frame draws a
		// point or spot light that casts shadows, and again once the render targets are released.
		nvrhi::ITexture* GetLocalShadowAtlas() const { return m_LocalShadowAtlas; }
		// Where a cascade of the sun's shadow lies: a layer of one of the renderer's depth arrays (Quality.ShadowCascades layers in
		// all, in two textures where one would reach 1 GiB: ShadowCascades::GetNearMapLayers). Everything that names the maps asks
		// here. No texture until a frame draws a shadowed sun, again once the cascades were released (a zero viewport releases them
		// with the render targets), and for a cascade the maps do not hold.
		struct ShadowMapLayer
		{
			nvrhi::ITexture* Texture = nullptr;
			uint32_t Layer = 0;
		};
		ShadowMapLayer GetShadowMapLayer(uint32_t cascade) const;
		// The cascades' depth ranges (Include/Shadows.slang, Scene/ShadowRanges.comp): made and released with the shadow map.
		nvrhi::ITexture* GetShadowRanges() const { return m_ShadowRanges; }
		// The sun's screen-space shadow mask the forward pass read (RG8_UNORM: red the square root of the sun's visibility, green
		// the pixel's blur radius over c_ScreenShadowMaxBlurPixels; Effects/ScreenShadows.frag): null until a frame draws a
		// shadowed sun, and again once the render targets are released.
		nvrhi::ITexture* GetScreenShadowTexture() const { return m_ScreenShadowTextures[0]; }
		// Rect lights' shadow masks (R8_UNORM array, a layer per masked light: the square root of its visibility; Effects/
		// AreaScreenShadows.frag) and the last masked light's evaluation before its blur (RG8_UNORM: red as the mask's, green
		// the blur radius over c_ScreenShadowMaxBlurPixels, at least 1/255 wherever the filter compared depths: lit and umbra
		// pixels the depth ranges classified hold 0). Null until a frame draws a mask, and again once the targets are released.
		nvrhi::ITexture* GetAreaShadowMasks() const { return m_AreaShadowMaskArray; }
		nvrhi::ITexture* GetAreaShadowEvaluation() const { return m_AreaShadowScratch[0]; }
		// The rect lights' depth ranges over the local shadow atlas (Scene/LocalShadowRanges.comp), with the atlas once a frame
		// drew a shadowed rect light.
		nvrhi::ITexture* GetLocalShadowRanges() const { return m_LocalShadowRanges; }
		// The rect lights' back faces (D32, the local shadow atlas's size and tiles), made with the ranges by the first frame in
		// which a rect light holds tiles, released with the atlas.
		nvrhi::ITexture* GetLocalShadowBackAtlas() const { return m_LocalShadowBackAtlas; }
		static constexpr float c_ScreenShadowMaxBlurPixels = 8.0f;
		// The mask's blur keeps taps within this fraction of a pixel's view distance of its plane.
		static constexpr float c_ScreenShadowPlaneTolerance = 0.01f;
		// Contact shadows: the march's reach on screen as a share of the image's height, and how thick (meters, plus a share of
		// the view distance) what it passes behind must be to occlude.
		static constexpr float c_ContactShadowMaxScreenShare = 0.05f;
		static constexpr float c_ContactShadowThickness = 0.02f;
		static constexpr float c_ContactShadowThicknessScale = 0.005f;
		// How long a light's shadow takes to fade in once all its views are drawn, and out once it lost its shadow while in view
		// (SceneRendererSpecification::SpreadLightingUpdates): c_LocalShadowFadeSeconds of the time between the renderer's
		// frames (SceneRenderOptions::AdaptationSeconds), and at least c_LocalShadowFadeFrames frames, so that where frames
		// are slow a shadow still changes by at most 1 / c_LocalShadowFadeFrames a frame.
		static constexpr float c_LocalShadowFadeSeconds = 0.2f;
		static constexpr uint32_t c_LocalShadowFadeFrames = 8;
		// A light holding a shadow (or a soft shadow's mask) ranks as if it mattered this much more, and in the order sizes are
		// fitted in a light passes one it matters this much more than: lights near the cut or near each other do not trade places
		// every frame.
		static constexpr float c_LocalShadowKeepRatio = 1.25f;
		// The share of a shadow's fade a frame `seconds` after the renderer's previous one takes.
		static float GetLocalShadowFadeStep(float seconds);
		// Where lighting updates are spread, the share of the shadow views drawn per frame (1 / this of
		// Quality.LocalShadowViewsPerFrame, at least one) given to the views with content that waited longest.
		static constexpr uint32_t c_LocalShadowAgedShare = 4;
		// The reflection probes' cube array (RGBA16_FLOAT, RendererQualitySettings::ReflectionProbeResolution texels across, one level per
		// roughness step, a cube per slot of SceneRendererSpecification::MaxReflectionProbes): null until a frame has a probe in
		// view, and again once the render targets are released or a frame's scene has no probe. The array frames shade with:
		// after SetQuality changed the resolution, the old size's until the captures in view are converted at the new one.
		nvrhi::ITexture* GetReflectionProbeArray() const { return m_ReflectionProbes ? m_ReflectionProbes->Array.Get() : nullptr; }
		// Captures converted per frame with SceneRendererSpecification::SpreadLightingUpdates.
		static constexpr uint32_t c_ReflectionProbeConversionsPerFrame = 2;

		// Entity visible at a pixel of the last rendered frame (invalid when none, when no frame was rendered since the last
		// resize, or without an entity-ID buffer). Blocks until the GPU is done; meant for tests and tools (editors use
		// ReadEntityIDAsync).
		Entity GetEntityAt(Scene& scene, uint32_t x, uint32_t y);
		// Starts reading the entity ID at a pixel of the last rendered frame without waiting for the GPU. Null when no
		// frame was rendered since the last resize, the renderer writes no entity IDs, the pixel is outside the viewport or
		// the copy cannot be made. Once
		// the readback is ready, its single R32_UINT pixel resolves with GetEntityFromID (against the scene that was
		// rendered: entities destroyed meanwhile resolve to an invalid entity).
		Scope<TextureReadback> ReadEntityIDAsync(uint32_t x, uint32_t y);
		// Starts reading the entity IDs of a rectangle of the last rendered frame (top-left origin, clipped to the viewport;
		// box selection): R32_UINT pixels, rows top first, each resolved with GetEntityFromID. Null as ReadEntityIDAsync, and
		// when the clipped rectangle is empty.
		Scope<TextureReadback> ReadEntityIDRegionAsync(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
		// The entity an entity-ID buffer value refers to; invalid for 0 (nothing drawn) or entities that no longer exist.
		static Entity GetEntityFromID(Scene& scene, uint32_t id);

		// Whether an overlay pass would draw screen-space content of the scene (its game UI). GameRenderer asks it of scenes
		// without a camera.
		bool HasOverlayContent(Scene& scene) const;

		// Automatic exposure adapts gradually; this makes the next frame jump to the scene's brightness (camera cuts, scene loads,
		// a capture's first frame) and starts the pre-exposure again from 1 (SceneRendererStats::PreExposure).
		// While reflection probes in view wait for their captures (SceneRendererStats::ReflectionProbesPending) the sky lights
		// their rooms, so every frame jumps until the first without one, for at most c_MaxExposureResetWait seconds.
		void ResetExposureAdaptation()
		{
			JumpExposureAdaptation();
			m_ResetPreExposure = true;
		}
		static constexpr float c_MaxExposureResetWait = 1.0f;
		// Only the jump of ResetExposureAdaptation: the next frame's automatic exposure is the brightness it meters, and the
		// pre-exposure keeps its value (the later frames of a capture, each metered alone, wait for it to settle).
		void JumpExposureAdaptation()
		{
			m_ResetExposure = true;
			m_ExposureResetWait = 0.0f;
		}
		// The entity whose Post Process a scene is drawn with, the first active one (null without any).
		static entt::entity FindPostProcess(Scene& scene);

		// Stops of headroom the automatic pre-exposure keeps above the metered exposure (SceneRendererStats::PreExposure).
		static constexpr int32_t c_PreExposureHeadroomStops = 2;
		// The pre-exposure stays within 2^-c_MaxPreExposureStops and 2^c_MaxPreExposureStops.
		static constexpr int32_t c_MaxPreExposureStops = 24;
		// The power of two nearest 2^stops within that range (1 for a non-finite value).
		static float GetPreExposureFor(float stops);
		// Temporal anti-aliasing starts its history again with the next frame (scene loads; SceneRendererSpecification::
		// TemporalAntiAliasing).
		void ResetHistory() { m_ResetHistory = true; }
		// The sub-pixel offset of temporal anti-aliasing's samples in a phase (0 to c_TemporalJitterPhases - 1), in pixels (+x
		// right, +y down): a Halton (2, 3) point in (-0.5, 0.5).
		static constexpr uint32_t c_TemporalJitterPhases = 8;
		static glm::vec2 GetTemporalJitter(uint32_t phase);

		const SceneRendererSpecification& GetSpecification() const { return m_Specification; }
		// Changes the quality knobs (RendererQualitySettings, clamped as the constructor clamps the specification's) while
		// the renderer lives. Only what a changed knob sizes is made again, released through Renderer::ReleaseDeferred: the
		// cascades (their ShadowCascades layers at the resolved size, framebuffers, occlusion pyramids and cache) when the
		// resolved size or the count changed, the local shadows' atlas (with its tiles, views and cache) when its size
		// changed; a changed tile cap draws every light's views again in new tiles, and a changed LODErrorPixels in
		// theirs (as a caster's change does: LocalShadowContent); the reflection probes' cubes are made at a new resolution
		// beside the old ones, which shade until the captures in view are converted (nothing is released here, and the change
		// alone returns false); the other knobs apply from the next frame. Returns
		// whether the cascades or the atlas were released (the temporal history then starts again). Call it after
		// SetViewportSize in a frame, so that Auto resolves for the rows the frame draws at. GetQuality() is the result.
		bool SetQuality(const RendererQualitySettings& quality);
		const RendererQualitySettings& GetQuality() const { return m_Specification.Quality; }
		// The cascades' texels each way at the current viewport: the quality's resolution resolved for the viewport's rows
		// (RendererQuality::ResolveShadowMapSize), limited by MaxShadowMapSize and the device, or less once an allocation of
		// that size failed (the next resize or change of the resolution tries it again).
		uint32_t GetShadowMapSize() const { return m_ShadowMapSize; }
		// What the renderer chooses levels of detail by at its viewport size (LODSelection::SelectLOD): tools showing the level
		// it draws use these.
		LODCriteria GetLODCriteria() const;
		const SceneRendererStats& GetStats() const { return m_Stats; }
		// The active planar reflections of the scene of the latest frame, drawn or not and why (empty where the specification asks for
		// none).
		std::span<const PlanarReflection> GetPlanarReflections() const { return m_PlanarReflections; }
		// Whether a lighting view shows the scene's planar reflections. The views of values do not look at them.
		static bool ShowsPlanarReflections(SceneLightingView view);
		// Whether what the scene's planes need is made: one that comes into view is drawn in its first frame. True without planes.
		bool ArePlanarReflectionsReady() const { return m_PlanarReflectionsReady; }
		// The renderer that drew a plane's view in the latest frame, for its statistics (null: the plane was not drawn). It renders for
		// this one: never call its Render.
		SceneRenderer* FindPlanarRenderer(entt::entity plane);
		// How long a plane's reflection takes to come or go by time (PlanarReflection::Fade).
		static constexpr float c_PlanarFadeSeconds = 0.25f;
		// The GPU's side of the latest frame whose GPU work completed (2-3 frames late; Render resolves them without waiting).
		const SceneRendererGPUStats& GetGPUStats() const { return m_GPUStats; }
		// Resolves the GPU stats of the frames rendered so far; with `wait`, waits for the GPU first so the last frame's are
		// known (tests and tools).
		void ResolveGPUStats(bool wait);
		// The newest statistics of the current lighting view (SceneRenderOptions::LightingView) measured since it was chosen:
		// empty without a view and until the first readback of a frame drawn with it arrived (SceneRendererStats::
		// LightingViewPending). Render polls the readbacks without waiting; ResolveGPUStats(true) waits for them.
		const std::optional<LightingViewStats>& GetLightingViewStats() const { return m_LightingViewStats; }
		// Global illumination (SceneRendererGlobalIllumination.cpp; Docs/DeveloperGuide.md, "Global illumination"): the views that
		// run it, the layout and voxel clipmap of the renderer's (null while it has none: no frame wanted it since its last
		// release) and the bytes of its GPU resources (0 without).
		static bool IsGlobalIlluminationView(SceneLightingView view);
		// The GI's views drawn over the image (voxels, probes) rather than by the forward pass (gi, open).
		static bool IsGlobalIlluminationOverlayView(SceneLightingView view);
		// The lighting view the forward pass draws: none where the view is an overlay over the finished picture.
		static SceneLightingView GetForwardLightingView(const SceneRenderOptions& options);
		const GlobalIlluminationLayout* GetGlobalIlluminationLayout() const;
		const VoxelClipmap* GetVoxelClipmap() const;
		uint64_t GetGlobalIlluminationMemoryBytes() const;
		// A voxel level's texture as the GPU holds it, texels in rows of x, then y, then z, in its format (Material RGBA8,
		// Emission R32_UINT, Normal RGBA8_SNORM: 4 bytes each): waits for the GPU (tests and tools only). False without GI, for
		// a level it does not have, or for the cells of a layout without them.
		enum class GlobalIlluminationTexture : uint8_t
		{
			Material = 0,
			Emission,
			Normal,
			Radiance, // RGBA16F: 8 bytes a texel
			Cells     // RGBA16_UINT holding two words: 8 bytes a texel, the voxel's cells (bit x + 4 y + 16 z, the low word first); false unless the layout keeps them
		};
		bool ReadGlobalIlluminationVoxels(uint32_t level, GlobalIlluminationTexture texture, std::vector<uint8_t>& outTexels) const;
		// The probes' textures as the GPU holds them (tests and tools only, waiting for the GPU), texels in rows of x, then y, then z:
		// a cascade's validity (RGBA8, r the validity, gba the probe's move off a surface: GI/ProbeValidity.comp), the field
		// (RGBA16F, (3 x, 2 y, z) per cascade-0 probe: faces +X, -X, +Y in the first row, -Y, +Z, -Z in the second; rgb
		// irradiance over pi times c_GIRadianceScale, a the face's sky share), the field's irradiance as drawn surfaces read it
		// (RGBA16F, (3 x, 3 y, z) per cascade-0 probe: coefficient c of the spherical harmonics at (c % 3, c / 3), scaled as the
		// faces are, band 0 times its basis function: the mean of the probe's light), the field's depth moments (two halves, a
		// tile of c_GIFieldDepthTexels a side at (probe.xy * texels + texel, probe.z): the mean distance to the first hit around
		// the texel's octahedral direction and its variance, meters).
		bool ReadGlobalIlluminationValidity(uint32_t cascade, std::vector<uint8_t>& outTexels) const;
		bool ReadGlobalIlluminationField(std::vector<uint8_t>& outTexels) const;
		bool ReadGlobalIlluminationFieldIrradiance(std::vector<uint8_t>& outTexels) const;
		bool ReadGlobalIlluminationFieldDepth(std::vector<uint8_t>& outTexels) const;
		// The forward pass's GI constants of the latest frame (zero without GI).
		const RenderData::GIFieldConstants& GetGlobalIlluminationFieldConstants() const { return m_GIFieldConstants; }
		// Frames rendered (Render calls that returned true) since the renderer was created.
		uint64_t GetRenderCount() const { return m_RenderCount; }
		// What the shadows debug view (SceneRenderOptions::ShowShadowView) counted in the newest frame that showed it whose counts
		// came back from the GPU (2-3 frames later, read without waiting; Render resolves them at the start of each frame). Its
		// Render is 0 until one arrived.
		const ShadowViewStats& GetShadowViewStats() const { return m_ShadowViewStats; }
		// Reads the counts of frames whose GPU work completed (never waits): tools that wait for a frame's statistics without
		// rendering another one call it.
		void ResolveShadowViewStats();
		// Whether the shadows debug view's resources exist (made by the first frame that shows it).
		bool HasShadowViewResources() const { return m_ShadowViewCountBuffer != nullptr; }
		// Whether frames are culled and drawn by the GPU (SceneRendererSpecification::GPUDriven and the device).
		bool IsGPUDriven() const;

		// The materials the last frame drew, with the largest size on screen of what they cover (for mip streaming).
		std::span<const VisibleMaterialUse> GetVisibleMaterials() const { return m_VisibleMaterials; }
		// Their loaded texture maps, one entry per material and map (what the renderer reports to the texture streamer).
		std::span<const VisibleTextureUse> GetVisibleTextures() const { return m_VisibleTextures; }

		// The scene as rays meet it, of the latest frame that traced; null after a frame that did not.
		const RayTracingScene* GetRayTracingScene() const { return m_RayTracingScene.get(); }
		// While set, the ray tracing scene's structures stay unready, or the scene, or what global illumination traces it with, cannot
		// be made, as on a device out of memory: tests of what stands in for the rays (GeometryPool::SetTablesUnavailable does the
		// same for the geometry's tables).
		enum class RayTracingRefusal
		{
			None,
			Structures,
			Scene,
			GlobalIllumination,
			ReflectionAir // What lays haze and fog along the reflections' rays
		};
		void SetRayTracingRefusal(RayTracingRefusal refusal) { m_RayTracingRefusal = refusal; }
		// The latest frame's SceneRenderOptions::RayTracing::Queries: a RenderData::RayQueryResult each (null without queries).
		nvrhi::IBuffer* GetRayQueryResults() const { return m_RayQueryResults; }
		// What the last frame drew: its batches and draw lists, which hold the index of every drawn instance
		// (RenderScene::GetInstances) in batch order: opaque batches, then transparent ones back to front; shadow batches
		// cascade by cascade. The GPU-driven path builds its draws on the GPU: there the opaque and shadow batches are empty,
		// and the transparent batches and the draw list are the CPU's transparent draws.
		std::span<const SceneDrawBatch> GetOpaqueBatches() const { return m_OpaqueBatches; }
		std::span<const SceneDrawBatch> GetTransparentBatches() const { return m_TransparentBatches; }
		std::span<const SceneDrawBatch> GetShadowBatches() const { return m_ShadowBatches; }
		std::span<const uint32_t> GetDrawList() const { return m_DrawInstances; }
		std::span<const uint32_t> GetShadowDrawList() const { return m_ShadowDrawInstances; }
	private:
		enum class Pass : uint8_t
		{
			Prepass = 0,
			Opaque,
			Transparent,
			Shadow,
			ShadowMasked,
			SelectionMask, // The selected instances into the selection mask (temporal anti-aliasing's outline)
			Glass,         // Transmissive surfaces: the transparent pass's first draws, unblended, writing depth, entity ids and motion
			LocalShadow,   // Into a point or spot light's shadow view (a tile of the local shadows' atlas)
			LocalShadowMasked,
			// A rect light's view's back faces into its tile of the back faces' atlas (EnsureLocalShadowBackAtlas): the winding
			// reversed, no depth bias
			LocalShadowBack,
			LocalShadowBackMasked,
			Wireframe      // The wireframe debug view's edges into the output texture (SceneRenderOptions::ShowWireframe)
		};

		struct PipelineKey
		{
			Pass PassType = Pass::Opaque;
			bool DoubleSided = false;
			bool Mirrored = false; // Instances with a mirroring transform: front faces wind clockwise
			bool Skinned = false;  // The skinned vertex shaders and the skin vertex stream
			// The prepass and the forward pass of a frame with motion vectors: the velocity vertex shaders (both passes, so their
			// depths agree), and the prepass writes the velocity target.
			bool Velocity = false;
			// The prepass of a frame with screen-space reflections (always with Velocity): it writes the surface target too.
			bool Surface = false;
			// The forward passes (opaque, glass, alpha-blended) of a frame whose shading reads global illumination's field, for the
			// join or one of its views (m_FieldFrame): the pixel shaders with the field's gather (ST_FORWARD_FIELD). Every other
			// frame's hold nothing of it, so a frame without global illumination pays nothing for it. With AreaLights beside it,
			// the forms with both (ST_AREA_LIGHTS and ST_FORWARD_FIELD).
			bool Field = false;
			// The forward passes (Opaque, Transparent, Glass) of a frame whose scene has a rect light: the shaders' forms that
			// shade rect lights (ST_AREA_LIGHTS); its prepass with the surface target: the form that marks light surfaces
			// (ST_PREPASS_LIGHT_SURFACES). GetScenePipeline sets it from the frame. It comes last so that the keys written in
			// order (pass, ..., Velocity, Surface, Field) leave it to GetScenePipeline.
			bool AreaLights = false;
			// The forward passes with Field of a frame whose field has its near probes in use (m_NearFieldFrame: Ultra's,
			// GlobalIlluminationLayout::NearProbes): the field forms' near twins (ST_FORWARD_FIELD_NEAR), which also gather the near
			// probes. GetScenePipeline sets it from the frame, so that High's frames draw with the field forms alone, as before the
			// near probes.
			bool NearProbes = false;
			// Draws of box-projected, rippling and coated materials (SceneDrawBatch::BoxProjected): their pixel shader's specialization
			// holds what the scene's such materials need (MaterialForms), so the others run a shader without any of it.
			bool BoxProjected = false;
			// The opaque pass of a frame with decals in view (m_DecalsFrame): the forms that lay them (ST_DECALS). GetScenePipeline
			// sets it from the frame, so frames without decals draw with the shaders of before them.
			bool Decals = false;
			// Every pass that draws meshes in the view of a frame with a clip plane (m_ClipPlane): the vertex shaders that write the
			// distance from it (ST_CLIP_PLANE). GetScenePipeline sets it from the frame.
			bool Clipped = false;
			// What the pixel shader's specialization holds (RenderData::c_MaterialForm* bits; GetMaterialForms). With BoxProjected, those of
			// the box projections, ripples and clear coats that the scene has a material of and the pass reads; in the forward passes of a
			// frame that draws with what only tools ask for (NeedsToolForms), its bit in every draw. GetScenePipeline sets it from
			// m_MaterialForms, so that a game's pipelines hold none of the tools' code and most draws' none of the materials'.
			uint32_t MaterialForms = 0;
			bool operator==(const PipelineKey&) const = default;
		};

		// What a frame gives the keys of its draws (CompletePipelineKey): what its scene holds and what its view shows.
		struct PipelineForms
		{
			bool AreaLights = false; // The scene has a rect light
			bool NearProbes = false; // The field's near probes are in use
			bool Decals = false;     // Decals are in view
			bool Clipped = false;    // The frame has a clip plane
			uint32_t MaterialForms = 0; // m_MaterialForms, or what they are to become
			bool WholeMaterialForms = false; // SceneRendererSpecification::WholeMaterialForms
		};

		// What the scene's Post Process, the quality and the device ask of every frame, before what a frame can deliver.
		struct FrameFeatures
		{
			bool TemporalAntiAliasing = false;
			bool MotionBlur = false;
			bool SpatialReflections = false; // Also what traced reflections show until their rays are ready
			bool TracedReflections = false;
			bool CheckerboardReflections = false;
			bool GlobalIllumination = false;
			bool ToolForms = false; // NeedsToolForms
		};

		// What materials a scene's proxies are drawn with (PreparePipelines).
		struct MaterialKinds
		{
			bool Opaque = false;
			bool Masked = false;
			bool Blended = false;
			bool Glass = false;
			bool DoubleSided = false;
			bool Specialized = false; // Box-projected, rippling or coated (PipelineKey::BoxProjected)
		};

		struct ShadowLight
		{
			bool Enabled = false;
			glm::vec3 Direction = { 0.0f, -1.0f, 0.0f };
			float Distance = 80.0f;
			float Softness = 1.0f;
			float Bias = 1.0f;
			float NormalBias = 1.5f;
			float CascadeBlend = 0.1f; // DirectionalLightComponent::CascadeBlend, within [0, 0.5]
			float ContactLength = 0.3f; // DirectionalLightComponent::ContactShadowLength, within [0, 2]
			float Distribution = 0.9f;  // DirectionalLightComponent::CascadeDistribution, within [0, 1]
		};

		// A transparent submesh instance, drawn on its own, back to front.
		struct TransparentDraw
		{
			float ViewDepth = 0.0f;
			uint32_t EntityID = 0;     // Breaks ties of equal depth, with the submesh
			uint32_t SubmeshIndex = 0;
			uint32_t Instance = 0;
			uint32_t MeshSlot = 0;
			uint32_t LOD = 0;
			bool DoubleSided = false;
			bool Mirrored = false;
			bool Skinned = false;
			bool Transmissive = false; // Drawn as glass, before the blended surfaces (m_GlassBatchCount)
			bool BoxProjected = false; // SceneDrawBatch::BoxProjected
		};

		// A render proxy found by the shadow cascade queries.
		struct ShadowCaster
		{
			uint32_t Proxy = 0;
			uint32_t CascadeMask = 0; // Cascades whose box it overlaps
			float LightNearZ = 0.0f;  // Its nearest point toward the light (light view space)
		};

		// A cascade: a box in light view space (looking along the light: -Z points away from it). Its square covers the
		// bounding sphere of a view frustum slice; its depth range is fitted to the casters.
		// A cascade's square and depth in light view space: absolute (the CPU's caster queries and tests), and relative to the
		// camera's light-space position (what the GPU culls and fits with, Docs/Architecture.md, "Camera-relative rendering").
		struct CascadeBox
		{
			bool operator==(const CascadeBox&) const = default;

			glm::vec2 Min = glm::vec2(0.0f);
			glm::vec2 Max = glm::vec2(0.0f);
			float FarZ = 0.0f;        // Far side of the slice's bounding sphere
			float SphereNearZ = 0.0f; // Near side (toward the light)
			float WorldPerTexel = 0.0f;
			float Radius = 0.0f;
			glm::vec2 RelativeMin = glm::vec2(0.0f);
			glm::vec2 RelativeMax = glm::vec2(0.0f);
			float RelativeFarZ = 0.0f;
			float RelativeSphereNearZ = 0.0f;
		};

		// How large a material slot's draws are on screen (VisibleMaterialUse): the largest projected size, and the most
		// pixels a unit of texture coordinates spans.
		struct MaterialScreenUse
		{
			uint32_t Slot = 0;
			float PixelSize = 0.0f;
			float UVPixels = 0.0f;
		};

		// A loaded texture map of a material the frame draws, as ResolveAssets resolved it (for VisibleTextureUse), and a
		// material slot's range of them.
		struct ResolvedTexture
		{
			AssetHandle Handle;
			uint32_t Size = 0;
			uint32_t MipCount = 0;
		};
		struct ResolvedTextureRange
		{
			uint32_t First = 0;
			uint32_t Count = 0;
		};

		// The materials a frame resolved one by one (ResolveMaterials), for later frames that use the same material slots in
		// the same ways (ReuseResolvedMaterials): when the materials and their textures are still the loaded objects that
		// frame found (materials are not changed in place: edits publish new objects), the materials' flags and texture maps
		// are what that frame found. Their GPU data is the render scene's GPU copy's (RenderSceneGPU), which follows content
		// changes by itself.
		struct MaterialResolution
		{
			struct Slot
			{
				uint32_t Index = 0; // The material slot
				uint32_t Usage = 0; // How the frame used it (usage bits)
				AssetHandle Handle;
				uint32_t Flags = 0; // m_MaterialFlags
			};

			bool Valid = false;
			uint64_t RenderSceneId = 0;
			std::vector<Slot> Slots; // In the order of m_UsedMaterialSlots
			AssetResolveCache::Recording Lookups;        // The materials and textures, replayed by later frames
		};

		// What one chunk of the parallel extraction produced; chunks are merged in order, so the result does not depend on
		// how they were spread over threads.
		struct ExtractionChunk
		{
			std::vector<SortItem> Draws;
			std::vector<TransparentDraw> Transparent;
			std::vector<std::pair<uint32_t, uint32_t>> MeshMarks;      // (mesh slot, usage bits), runs merged
			std::vector<std::pair<uint32_t, uint32_t>> MaterialMarks;  // (material slot, usage bits), runs merged
			std::vector<MaterialScreenUse> MaterialScreenUses;         // Runs of a material slot merged
			std::array<uint32_t, SceneRendererStats::c_LODStatCount> InstancesPerLOD = {};
			std::array<float, RenderData::c_MaxCascades> CasterNearZ = {};
			uint32_t Skipped = 0; // Submeshes beyond what a sort key can address
			std::vector<entt::entity> Animators; // Animators of the chunk's visible Skin proxies (WhenVisible culling), or of its casters
			std::vector<ShadowCaster> Casters;   // The chunk's shadow casters (FindShadowCasters)
			uint32_t SubTexelCasters = 0;
			uint32_t SizeCulled = 0;             // Visible proxies below RendererQualitySettings::MinProjectedPixels
			std::vector<uint32_t> Culled;        // Those proxies, for the culled debug view (SceneRenderOptions::ShowCulled)
			AABB Receivers; // The world bounds of the chunk's visible proxies (scenes with Skin proxies only)
			uint32_t SkinnedInstances = 0;
		};

		struct LightCandidate
		{
			RenderData::LightData Data;
			RenderData::LightShape Shape; // A rect light's face (zero for point and spot lights)
			glm::vec4 Bounds; // World-space bounding sphere of the lit region (xyz: center, w: radius)
			float Relevance = 0.0f;
			uint32_t Order = 0; // Registry order, which breaks ties between equally relevant lights
		};

		// Local light shadows (SceneRendererLocalShadows.cpp). What a shadow view shows, in world space (the camera is not part
		// of it: the matrices that draw and sample a view are made relative to the frame's camera from it).
		struct LocalShadowViewKey
		{
			glm::vec3 Position = glm::vec3(0.0f);  // The light's
			glm::vec3 Direction = glm::vec3(0.0f); // The view's axis: the spot light's, or a cube face's
			float Range = 0.0f;                    // The far plane
			float Near = 0.0f;
			float TanHalfAngle = 0.0f;             // Of the view's field of view, widened by the tile's guard band
			ShadowAtlasTile Tile;
			// A point or spot light's soft filter (RenderData::c_LocalShadowSoftReach; 0: the fixed filter): its guard band holds the
			// penumbrae's reach and its depth ranges are built when it is drawn
			float SoftReach = 0.0f;
			bool operator==(const LocalShadowViewKey&) const = default;
		};
		// A shadow view's tile: what it should show this frame, what it holds, and whether a caster's change reached what it holds.
		// DrawnKey.Tile is the tile its content lies in: after its light's tiles changed size, the old one until the view is drawn
		// into the new one (Key.Tile), which frees the old one (CommitLocalShadows).
		struct LocalShadowView
		{
			LocalShadowViewKey Key;
			LocalShadowViewKey DrawnKey;      // Valid while HasContent
			std::array<glm::vec4, 6> DrawnPlanes = {}; // DrawnKey's frustum in world space (what changes it)
			AABB DrawnBox;                    // A box no change that reaches DrawnKey's content misses (GetLocalShadowChangeBox)
			uint64_t DrawnEpoch = 0;          // m_LocalShadowEpoch when it was drawn
			uint32_t WaitedFrames = 0;        // Frames it has not been up to date without being drawn
			bool HasContent = false;
			bool Dirty = false;
			bool Drawing = false;             // Drawn this frame (FindLocalShadowCasters to CommitLocalShadows)
			// False for the cube face that lies wholly behind a one-sided rect light's plane: no receiver it lights sees it, so
			// it is never drawn and its tile only cleared (to the far plane: unshadowed), which ClearedTile names once done. A
			// face that the light's turn makes needed again is drawn first and, until then, reads unshadowed from that tile
			// while its light stays complete.
			bool Needed = true;
			ShadowAtlasTile ClearedTile;      // The tile cleared while the view was not needed (invalid once drawn into)
		};
		// A point or spot light with shadows: its tiles and views, kept from frame to frame while it holds a shadow. Ranked
		// lights were given a shadow this frame (in the order the atlas's sizes are fitted in); the others lost theirs while in
		// view and fade it out, keeping their tiles until it is gone.
		struct LocalShadowLight
		{
			uint64_t Key = 0;                 // Which light it is (RenderLights::GetShadowKey)
			uint32_t Type = 0;
			uint32_t Record = 0;              // RenderLights' record this frame
			float Importance = 0.0f;          // GetLocalShadowImportance this frame
			bool Ranked = false;
			uint32_t WantedSize = 0;          // The tile size its size on screen asks for (with hysteresis)
			uint32_t TileSize = 0;            // The size of its tiles (0: none yet)
			uint32_t ViewCount = 0;
			std::array<ShadowAtlasTile, RenderData::c_LocalShadowFaces> Tiles = {};
			std::array<LocalShadowView, RenderData::c_LocalShadowFaces> Views = {};
			glm::vec3 ShadowSettings = glm::vec3(0.0f); // LightShadowSettings: depth bias, normal bias, filter radius
			float SourceRadius = 0.0f;        // A point or spot light's, where its shadows soften with it (0 otherwise)
			float Fade = 0.0f;                // Its strength in the last frame drawn (where lighting updates are spread)
			bool Complete = false;            // This frame: every view holds content (or is drawn)
			float Strength = 0.0f;            // This frame's (RenderData::LocalShadowData::Parameters.w)
			// A rect light's layer of the area shadow masks plus one this frame (0: none; RenderData::c_MaxAreaShadowMasks)
			uint32_t MaskLayer = 0;
			// A soft point or spot light's mask (AssignSoftShadowMasks): the soft filter's share in it (0: the fixed filter, 1:
			// the soft one; it changes by the fade's step), and its layer of the masks plus one this frame (0: none)
			float SoftShare = 0.0f;
			uint32_t SoftMaskLayer = 0;
		};
		// A light as the change tracking asks it, beside m_LocalShadowLights in their order (a change passes most lights
		// without reading more than this): the box its range and its drawn views' ranges lie in, its views a change can still
		// reach (a bit per view that holds content and is not dirty) with the box of their DrawnBoxes, and its range now.
		struct LocalShadowReach
		{
			AABB Box;
			AABB CleanBox;                    // Invalid while CleanViews is 0. Views marked since it was made stay in it
			glm::vec4 PositionRange = glm::vec4(0.0f);
			uint32_t CleanViews = 0;
			bool DrawnElsewhere = false;      // A view holds content drawn from another position or range than PositionRange
		};
		// A shadow view the frame draws: its light (shadow slot) and face, the casters the CPU found in it, and its batches.
		struct LocalShadowDrawView
		{
			uint32_t Light = 0;
			uint32_t Face = 0;
			std::array<glm::vec4, 6> Planes = {}; // Its frustum, camera-relative (as the culling's positions are)
			LODCriteria LOD;                      // Levels of detail chosen as for a viewport of its tile's height
			uint32_t FirstCaster = 0;             // m_LocalShadowCasters
			uint32_t CasterCount = 0;
			uint32_t FirstBatch = 0;              // m_LocalShadowBatches
			uint32_t BatchCount = 0;
			uint32_t FirstCandidate = 0;          // m_LocalShadowCandidates: the proxies within its light's range
			uint32_t CandidateCount = 0;
		};
		// A shadow caster the CPU found in a view, with its screen fraction there (projected diameter over the view's height).
		struct LocalShadowCaster
		{
			uint32_t Proxy = 0;
			float Fraction = 0.0f;
		};
		// What the shadow views' content depends on beyond the casters' placement (see SceneRendererSpecification::
		// CacheLocalShadows): a change redraws every view.
		struct LocalShadowContent
		{
			uint64_t RenderSceneId = 0;
			uint64_t TablesVersion = 0;
			uint64_t PoolContentVersion = 0;
			uint64_t TextureEntryVersion = 0;  // While the scene has alpha-masked materials (0 otherwise)
			bool BoxProjections = false;       // While it has them: whether the casters' pipelines hold them yet (m_MaterialForms)
			uint64_t DeferredFrame = 0;        // The frame while the scene's GPU copy defers new proxies (0 otherwise)
			float LODErrorPixels = 0.0f;       // The quality's (SetQuality): the views chose their casters' levels by it
			ProxyVisibilityFilter Visibility;  // The casters left out (the frame's filter, SceneRenderOptions::ExcludeProxyBits)
			bool operator==(const LocalShadowContent&) const = default;
		};

		// What an atmosphere's tables are computed for (SkyLightSource::Atmosphere): its settings and the light's color (not
		// its intensity) over its largest component (the tables hold the sky per lux of it).
		struct AtmosphereSettings
		{
			float Density = 1.0f;
			float Haze = 1.0f;
			float GroundAlbedo = 0.3f;
			glm::vec3 SunColor = glm::vec3(1.0f);

			bool operator==(const AtmosphereSettings&) const = default;
		};
		struct EnvironmentMaps
		{
			Ref<Texture> Source; // Equirectangular HDR texture the maps were computed from (null for a procedural sky)
			std::optional<RenderData::ProceduralSkyParameters> Procedural; // The procedural sky the maps were computed from
			// The atmosphere the maps were computed from, and its sun's direction (toward it) then
			std::optional<AtmosphereSettings> Atmosphere;
			glm::vec3 AtmosphereSun = glm::vec3(0.0f);
			nvrhi::TextureHandle Cube;        // Radiance cubemap with mips (background, irradiance source)
			nvrhi::TextureHandle Irradiance;  // Diffuse irradiance
			nvrhi::TextureHandle Prefiltered; // Specular radiance, one mip per roughness level
			uint32_t PrefilteredSize = 256;   // Texels each way of Prefiltered's first level (RendererQualitySettings::EnvironmentResolution)
		};
		// The atmosphere (SceneRendererAtmosphere.cpp): made with the first frame whose sky uses it, released with the first that
		// does not. Its tables (Include/Atmosphere.slang) are computed when what they depend on changes; its environment is
		// double-buffered: while the sun moved more than c_AtmosphereRefreshAngle since the current one was computed, or the
		// settings changed, the other set of maps is computed in c_AtmosphereRefreshSteps steps (one per frame with
		// SceneRendererSpecification::SpreadLightingUpdates, else all at once) and then takes over; changes meanwhile wait for
		// the next refresh, which starts once it is done.
		struct AtmosphereState
		{
			nvrhi::BindingLayoutHandle Layout;
			nvrhi::ComputePipelineHandle TransmittancePipeline;
			nvrhi::ComputePipelineHandle MultipleScatteringPipeline;
			nvrhi::ComputePipelineHandle SkyViewPipeline;
			nvrhi::ComputePipelineHandle CubePipeline;
			nvrhi::SamplerHandle Sampler; // Linear, repeating along u (the sky view's azimuth), clamped along v
			nvrhi::BufferHandle Constants; // RenderData::AtmosphereConstants
			nvrhi::TextureHandle Transmittance;
			nvrhi::TextureHandle MultipleScattering;
			nvrhi::TextureHandle SkyView;
			nvrhi::BindingSetHandle TransmittanceSet;
			nvrhi::BindingSetHandle MultipleScatteringSet;
			nvrhi::BindingSetHandle SkyViewSet;
			// Aerial perspective (IBL/AtmosphereAerial.comp, RenderAerialPerspective): made by its first frame.
			nvrhi::BindingLayoutHandle AerialLayout;
			nvrhi::ComputePipelineHandle AerialPipeline;
			nvrhi::TextureHandle AerialVolume;
			nvrhi::BindingSetHandle AerialSet;
			std::optional<AtmosphereSettings> TableSettings; // What the transmittance and multiple-scattering tables hold
			glm::vec3 SkyViewSun = glm::vec3(0.0f);          // What the sky-view table holds, with TableSettings
			int32_t SkyViewBand = -1;
			bool SkyViewValid = false;
			// The sun's transmittance to the ground (Atmosphere::ComputeSunTransmittance) for these, computed once per change.
			std::optional<AtmosphereSettings> SunSettings;
			glm::vec3 SunDirection = glm::vec3(0.0f);
			float SunRadius = 0.0f;
			glm::vec3 SunTransmittance = glm::vec3(1.0f);
			// The environment being computed (its settings and sun in Atmosphere and AtmosphereSun) and its next step; the
			// maps of the set not in use, which a refresh writes into.
			std::optional<EnvironmentMaps> Refresh;
			uint32_t RefreshStep = 0;
			std::optional<EnvironmentMaps> Spare;
			// Whether the previous atmosphere frame had a sun (empty before the first): a sun turned on or off computes the next
			// environment at once instead of lighting the scene with the old one for a refresh's frames.
			std::optional<bool> HadSun;
		};
		// The environments computed from environment map textures, by texture, while a renderer lights with them
		// (FindSharedEnvironment); defined with the functions that use it.
		struct SharedEnvironments;
		// Reflection probes (SceneRendererReflectionProbes.cpp): the cube array, a slot per capture, and what converts captures
		// into it. A slot holds the capture it was converted from (a reload of it converts again) and is given to another capture
		// only when the frame does not use it, least recently used first.
		struct ReflectionProbeSlot
		{
			AssetHandle Capture = 0;             // 0: free
			AssetHandle RoomLight = 0;           // The light by place converted with it (ReflectionProbeComponent::RoomLight); 0: none
			std::weak_ptr<const Texture> Source; // The texture object converted into it (expired or another: not converted)
			std::weak_ptr<const Texture> RoomLightSource; // And its light by place's
			uint64_t LastUsed = 0;               // The latest gather (m_ReflectionProbeGathers) that used it
		};
		struct ReflectionProbeState
		{
			nvrhi::TextureHandle Array;   // The slots' prefiltered cubes
			nvrhi::TextureHandle Scratch; // A capture's cube with its whole chain (the row's size), filtered into a slot
			// The slots' irradiance cubes (RenderData::c_ReflectionProbeIrradianceSize across, a cube per slot, RGBA16_FLOAT).
			// The scene binding sets follow Array, which is made and released with it.
			nvrhi::TextureHandle Irradiance;
			nvrhi::TextureHandle RoomLight; // The room probes' light by place: RenderData::c_RoomLightGrid points a slot
			std::vector<ReflectionProbeSlot> Slots;
		};
		// A capture the frame converts (its texture, held by the frame) into a slot.
		struct ReflectionProbeConversion
		{
			uint32_t Slot = 0;
			Ref<Texture> Source;
			Ref<Texture> RoomLight; // Null: none
		};

		void CreateResources();
		// `pipelines` receives what the resources are drawn with (CreateResources), here and in the functions like it.
		void CreateIBLResources(PipelineRequests& pipelines);
		// Once the pipelines are there: the environment BRDF, and the empty list of reflection probes.
		void FillIBLResources();
		// Recreates the viewport-sized targets; false (targets released, error logged) when they cannot be created. The
		// output texture is not among them: EnsureOutputTarget creates it once a frame needs it.
		bool CreateRenderTargets();
		void ReleaseRenderTargets();
		// The output texture, with its framebuffers and its copy binding: created at the viewport size by the first frame
		// rendered without a target or composing overlays or text, and kept until the targets are recreated or released.
		// False (error logged) when it cannot be created.
		bool EnsureOutputTarget();
		bool ValidateTarget(nvrhi::IFramebuffer* target);
		// Finds the scene's sky light (or the preview sky); (re)computes the environment maps when its environment texture
		// or its procedural sky's parameters changed. False when the atmosphere's resources could not be made (reported; the
		// scene then has no environment).
		bool UpdateEnvironment(Scene& scene, bool preview, RenderData::FrameConstants& frame, nvrhi::ICommandList* commandList);
		// The frame's fog constants from the scene's height fog (FindHeightFog), after the lights and the environment, whose
		// light it scatters.
		void SetHeightFog(Scene& scene, const SceneCamera& camera, RenderData::FrameConstants& frame);
		// Keeps the sky light's environment map whole in the active asset manager's texture streamer until this renderer has
		// computed (or taken over) its environment, also through frames it does not draw (TextureStreamer::Hold).
		void HoldEnvironmentMap(AssetHandle map);
		// Reports what the frame drew to the active asset manager's texture streamer, for the levels its textures need.
		void ReportTextureUse(const SceneCamera& camera);
		// New environment textures (radiance cube with mips, irradiance, prefiltered).
		EnvironmentMaps CreateEnvironmentMaps(nvrhi::ICommandList* commandList);
		// A new environment cube texture of `size` texels each way and `mips` levels, out of its undefined layout whole (written
		// level by level by the passes).
		nvrhi::TextureHandle CreateEnvironmentTexture(nvrhi::ICommandList* commandList, uint32_t size, uint32_t mips, const char* name);
		// Gives `maps` a new prefiltered cube of the quality's EnvironmentResolution (the old one goes to `released`): the radiance
		// cube and the irradiance do not depend on it.
		void ReplacePrefilteredMap(nvrhi::ICommandList* commandList, EnvironmentMaps& maps, std::vector<nvrhi::ResourceHandle>& released);
		// A new EnvironmentResolution: the current environment's prefiltered cube made at the new size and filtered from its
		// radiance cube within the frame, so the environment keeps lighting the scene (an environment map's, which nothing reads
		// any more once computed, could not be computed again before its levels streamed back in). Shared as a map's is.
		void ResizePrefilteredMap(nvrhi::ICommandList* commandList);
		// The environment maps of an equirectangular texture (new textures, so maps of the previous source are never
		// overwritten while it may still be in use), shared with the renderers that start lighting with the same texture.
		void ProcessEnvironment(nvrhi::ICommandList* commandList, const Ref<Texture>& source);
		// The environment another renderer computed from `source` and still lights with, or null. Shared, so a renderer
		// that starts drawing a scene lit by a map (a capture renderer, a second view) neither waits for the map's levels,
		// which drop to its tail once the environment is computed, nor computes it again. Maps written in place (procedural
		// skies) are never shared.
		static Ref<const EnvironmentMaps> FindSharedEnvironment(const Texture& source, uint32_t prefilteredSize);
		static void ShareEnvironment(const Ref<const EnvironmentMaps>& environment);
		static SharedEnvironments& GetSharedEnvironments();
		// The environment maps of a procedural sky, computed into the current procedural sky's textures when there are
		// some (parameter changes, such as a moving sun, then allocate nothing).
		void GenerateProceduralSky(nvrhi::ICommandList* commandList, const RenderData::ProceduralSkyParameters& parameters);
		// Mips of the radiance cube from its mip 0, then the irradiance and prefiltered maps from the cube: all of
		// c_EnvironmentFilterSteps steps, or one of them (the cube's mips, the irradiance, each prefiltered level).
		void FilterEnvironment(nvrhi::ICommandList* commandList, const EnvironmentMaps& maps);
		void FilterEnvironmentStep(nvrhi::ICommandList* commandList, const EnvironmentMaps& maps, uint32_t step);
		// The atmosphere's tables, light and environment for the frame (SceneRendererAtmosphere.cpp): false (reported) when its
		// resources could not be made, and the scene then has no environment.
		bool UpdateAtmosphere(const SkyLightComponent& sky, RenderData::FrameConstants& frame, nvrhi::ICommandList* commandList);
		bool EnsureAtmosphereResources();
		void WriteAtmosphereConstants(nvrhi::ICommandList* commandList, const AtmosphereSettings& settings, const glm::vec3& towardSun, int32_t band);
		// Step `step` of computing an atmosphere environment into `maps`: a face of the cube's level 0 from the sky-view table
		// (steps 0 to 5), then FilterEnvironmentStep.
		void RecordAtmosphereEnvironmentStep(nvrhi::ICommandList* commandList, const EnvironmentMaps& maps, uint32_t step);
		RenderData::ProceduralSkyParameters GetProceduralSkyParameters(const SkyLightComponent& sky, const RenderData::FrameConstants& frame) const;
		void DispatchIBL(nvrhi::ICommandList* commandList, nvrhi::IComputePipeline* pipeline, nvrhi::ITexture* source, const nvrhi::TextureSubresourceSet& sourceSubresources,
			nvrhi::TextureDimension sourceDimension, nvrhi::ITexture* output, uint32_t outputMip, nvrhi::TextureDimension outputDimension,
			const RenderData::IBLParameters& parameters, uint32_t layers, uint32_t outputFirstLayer = 0);
		bool CreateSceneBindingSets();
		// What the scene binding sets bind as the sky-view table: the atmosphere's in its frames, else a black texture.
		nvrhi::ITexture* GetBoundSkyView() const;
		// What they bind as aerial perspective's volume (SRV 29): the atmosphere's in frames that draw it, else a black 3D texture.
		nvrhi::ITexture* GetBoundAerialVolume() const;
		// What passes whose rays do not start at the camera add the haze up from (Include/PathAir.slang): the atmosphere's tables in frames
		// with aerial perspective, else stand-ins. Constants is null when those could not be made.
		struct AirBindings
		{
			nvrhi::ITexture* Transmittance = nullptr;
			nvrhi::ITexture* MultipleScattering = nullptr;
			nvrhi::IBuffer* Constants = nullptr;
		};
		AirBindings GetAirBindings();
		// Whether the frame draws aerial perspective (m_AerialScale under the atmosphere, a perspective camera, its resources
		// made), and FogParams.z and w for it (0 without): after SetHeightFog, which writes FogParams.x and y. False when its
		// resources could not be made (reported; the frame draws without the haze and counts as degraded, so the report is not
		// logged again every frame).
		bool SetAerialPerspective(const SceneCamera& camera, RenderData::FrameConstants& frame);
		bool EnsureAerialResources();
		// Computes the frame's aerial perspective volume for the unjittered camera (SceneRendererAtmosphere.cpp).
		void RenderAerialPerspective(nvrhi::ICommandList* commandList, const SceneCamera& camera);
		// What the scene binding sets bind as the reflection probes' cube array: a one-slot black array without probes.
		nvrhi::ITexture* GetBoundReflectionProbes() const;
		// What they bind as the probes' irradiance cubes (the same state's as GetBoundReflectionProbes), the black array without.
		nvrhi::ITexture* GetBoundReflectionProbeIrradiance() const;
		// What they bind as the room probes' light by place (the same state's), the black 3D texture without.
		nvrhi::ITexture* GetBoundRoomLight() const;
		// The frame's reflection probes (SceneRendererReflectionProbes.cpp), on the CPU after the lights: the strongest in view,
		// their captures resolved and held whole until converted, the conversions the frame records and the probes it shades
		// with (those whose capture is converted, or is this frame; after a new resolution, those the old cubes show until the
		// new ones take over: m_ReflectionProbesNext).
		// False (reported) when its resources cannot be made: the scene is then lit without probes.
		bool GatherReflectionProbes(Scene& scene, const SceneCamera& camera, std::span<const ReflectionProbeCaptureOverride> captures);
		// The cube array at the quality's resolution and the conversion's pipeline: false (reported) when they cannot be made.
		// After a new resolution the array is made as m_ReflectionProbesNext beside the shown one (which keeps shading if the new
		// one cannot be made).
		bool EnsureReflectionProbeResources();
		// Writes the frame's probe list into the probe buffer (when it has probes, or the previous upload had some).
		void UploadReflectionProbes(nvrhi::ICommandList* commandList);
		// Lists the scene's rooms in view for a frame with haze or fog (m_Rooms, FrameConstants::SkyParams); every room, in view or
		// not, with `everyRay` (rays that do not start at the camera, or a bake), and after the view's in frames that trace reflections.
		// UploadRooms writes the list into the room buffer.
		void SetRooms(Scene& scene, const SceneCamera& camera, bool everyRay, RenderData::FrameConstants& frame);
		void UploadRooms(nvrhi::ICommandList* commandList, const RenderData::FrameConstants& frame);
		// Converts the frame's captures into their slots (GPU.Reflections) of the cubes being filled (m_ReflectionProbesNext, else
		// m_ReflectionProbes): each into a cube with its levels, prefiltered into the slot's levels, and integrated into the slot's
		// irradiance cube.
		void ConvertReflectionProbes(nvrhi::ICommandList* commandList);
		// Releases both sets of cubes, the holds and the frame's list and conversions.
		void ReleaseReflectionProbes();
		// Releases one set of cubes (through Renderer::ReleaseDeferred: frames in flight may sample them) and empties it.
		static void ReleaseReflectionProbeState(std::optional<ReflectionProbeState>& state);
		// The prepass's framebuffer of the frame: with the velocity target in a frame with motion vectors, and the surface target
		// in one with screen-space or planar reflections.
		nvrhi::IFramebuffer* GetPrepassFramebuffer() const
		{
			if (IsSurfaceFrame())
				return m_MotionFrame ? m_SurfacePrepassFramebuffer.Get() : m_SurfaceStillFramebuffer.Get();
			return m_MotionFrame ? m_MotionPrepassFramebuffer.Get() : m_PrepassFramebuffer.Get();
		}
		// Screen-space reflections' targets, their prepass framebuffer, the trace's layout, pipeline and binding sets (per history
		// texture), made by the first frame that traces them; false (reported) when they cannot be created. Checkerboard
		// (RendererQualitySettings::Reflections): half-resolution targets that the trace and its resolve write.
		bool EnsureScreenReflectionResources();
		// Traces the frame's screen-space reflections into their target (Effects/ScreenSpaceReflections.comp, GPU.Reflections).
		void TraceScreenReflections(nvrhi::ICommandList* commandList, const PostProcessComponent& settings);
		// Spatial and SpatialHigh: the surface target and its prepass framebuffer, the full-resolution trace and resolve targets,
		// the scene-color copy (EnsureSceneColorResources), and the pipelines and the resolve's binding set; false (reported) when they
		// cannot be created.
		bool EnsureSpatialReflectionResources();
		// What the frame keeps its picture in for the next (KeepReflectionColor), beside the resources above, made for the way it is drawn: frames
		// with TAA hold the depth with its narrow gaps closed, the others a color copy, and what is no longer read is released.
		bool EnsureReflectionColorSource();
		// The depths every screen-space trace marches against, and their pass. `closed`: with the narrow gaps closed, for traces that read a
		// picture TAA resolved; without its offset nothing narrow comes and goes in a still view.
		bool EnsureReflectionDepths(bool closed);
		void MakeReflectionDepths(nvrhi::ICommandList* commandList, bool closed);
		// Traces every pixel against the depth with the previous frame's color copy (Effects/ScreenSpaceReflectionsSpatial.comp)
		// and resolves the result into the target the forward pass reads (Effects/ReflectionResolve.comp), in GPU.Reflections.
		void TraceSpatialReflections(nvrhi::ICommandList* commandList, const PostProcessComponent& settings);
		RenderData::ScreenReflectionParameters GetScreenReflectionParameters(const PostProcessComponent& settings, float historyScale) const;
		// The last pass of both screen-space traces.
		void ResolveScreenReflections(nvrhi::ICommandList* commandList, nvrhi::IComputePipeline* pipeline);
		// Traced and TracedHigh (Effects/ReflectionRays.comp, TracedReflections.comp, ReflectionGather.comp): the same for at most a ray per
		// pixel through the ray tracing scene, its light gathered over the surface's lobe, on flat ones from the picture that their mirror
		// rays make together, then the resolve and, where the lobe is wide, a second one
		// (Effects/ReflectionSpread.comp). Without a color copy. The pipelines are compiled on workers while the scene gets ready (at once
		// where SceneRendererSpecification::SpreadLightingUpdates is off): true when they are. TraceReflections returns false in a frame
		// whose structures could not be made after all: it shows the probes and the sky, and the next ones screen-space reflections.
		bool PrepareTracedReflectionPipelines();
		bool EnsureTracedReflectionResources();
		nvrhi::ComputePipelineDesc GetTraceReflectionDesc(size_t form) const;
		bool TraceReflections(nvrhi::ICommandList* commandList, const PostProcessComponent& settings, bool outdoorAir);
		// The outdoor air along the rays that TraceReflections sent, once they brought their light. False, reported, when it could not be bound.
		bool AddReflectionAir(nvrhi::ICommandList* commandList);
		// Hands every screen-space reflection resource of the viewport's size (both modes', with the color copy's history) to
		// `released`: with the render targets, and when the quality's Reflections mode changes.
		void ReleaseScreenReflections(std::vector<nvrhi::ResourceHandle>& released);
		// The surface target and the prepass framebuffer that writes it, with the velocity target or without; made once.
		bool EnsureSurfaceTarget(bool motion);
		void LoadSurfaceShaders(); // Of the prepass that writes it
		// The frame's prepass writes the surface target, for the reflections that read it.
		bool IsSurfaceFrame() const { return m_ReflectionFrame || m_PlanarFrame; }
		// The traces' binding sets.
		bool CreateScreenReflectionSets();
		nvrhi::BindingSetHandle CreateSpatialReflectionSet(nvrhi::ITexture* color, nvrhi::ITexture* depth);
		// What only traces of that source need (c_ReflectionColorCopy, c_ReflectionHistory).
		void ReleaseReflectionSource(uint32_t source, std::vector<nvrhi::ResourceHandle>& released);
		// Planar reflections on surfaces (SceneRendererPlanarSurfaces.cpp). Has the targets made and, unless `atOnce`, the pipelines
		// compiled that a frame which shows a plane needs beside those of the frames before; true once they are there.
		bool PreparePlanarSurfaces(bool atOnce);
		// Has the prepass's other form compiled: with the surface target for one without, and the other way around.
		bool PrepareSurfaceTwin(const PipelineKey& key, const PipelineForms& forms);
		nvrhi::ComputePipelineDesc GetPlanarSurfaceDesc(bool moving) const;
		nvrhi::ComputePipelineDesc GetPlanarTemporalDesc() const;
		nvrhi::ComputePipelineDesc GetPlanarMergeDesc(bool traced) const;
		nvrhi::ComputePipelineDesc GetPlanarPictureDesc(bool downsample) const;
		void CreatePlanarSurfacePipelines(bool moving);
		// The binding set of the resolve that follows the reflected images, reading the history's texture `index`.
		nvrhi::IBindingSet* GetPlanarTemporalSet(uint32_t index);
		// What the pass needs of a drawn plane in a frame of `camera`.
		RenderData::PlanarSurfaceData GetPlanarSurfaceData(const PlanarReflection& reflection, const PlanarReflectionComponent& component, const SceneCamera& camera) const;
		// Lays the frame's planes (m_PlanarSurfaces) on the surfaces that take them, and what the screen-space trace found below them.
		bool ComposePlanarSurfaces(nvrhi::ICommandList* commandList);
		// Writes the levels rough surfaces read of a picture (PlanarReflection::Blurred), the frame's `plane`-th.
		void BlurPlanarPicture(nvrhi::ICommandList* commandList, uint32_t plane);
		bool MergeScreenReflections(nvrhi::ICommandList* commandList);
		void ReleasePlanarSurfaces(std::vector<nvrhi::ResourceHandle>& released);
		// What the scene binding sets bind at SRV 18: the reflections' target once made, else a black texture.
		nvrhi::ITexture* GetBoundScreenReflections() const;
		// The scene-color copy, its layout, pipeline and binding sets (one per level), made by the first frame that draws a
		// transmissive surface; false (reported) when they cannot be created.
		void CreateSceneColorLayout();
		nvrhi::ComputePipelineDesc GetSceneColorDesc() const;
		bool EnsureSceneColorResources();
		// Copies the HDR image (the opaque surfaces and the sky) into the scene-color copy's levels (Effects/SceneColorCopy.comp,
		// in GPU.Transparent), before the glass that reads it. `firstLevel` makes the first level of another image.
		void CopySceneColor(nvrhi::ICommandList* commandList, nvrhi::IBindingSet* firstLevel);
		// Keeps the frame's picture for the next frame's spatial reflections (m_ReflectionCopyFrame): the scene-color copy's levels with, beside
		// them, the color copy at full resolution, or in a frame TAA resolved, after it, the levels of its history.
		void KeepReflectionColor(nvrhi::ICommandList* commandList, uint64_t sceneId);
		// What the scene binding sets bind at SRV 19: the scene-color copy once made, else a black texture.
		nvrhi::ITexture* GetBoundSceneColor() const;
		// The framebuffer glass draws into: with the velocity target in a frame with motion vectors.
		nvrhi::IFramebuffer* GetGlassFramebuffer() const { return m_MotionFrame ? m_GlassMotionFramebuffer.Get() : m_GlassFramebuffer.Get(); }
		// The motion history's buffers (SceneRenderOptions::MotionVectors) at the size of the scene's GPU copy's, and the velocity
		// target with its prepass framebuffer; with `keepContents` a buffer that grows keeps what it held (copied at the frame's
		// start, RecordMotionGrowth). False (logged) when they cannot be created.
		bool EnsureMotionResources(bool keepContents);
		// Its shaders, the velocity target and the framebuffers that write it.
		bool EnsureMotionTargets();
		// The buffers of the previous frame's instances and joints the scene's binding sets name.
		nvrhi::IBuffer* GetBoundPreviousInstances() const;
		nvrhi::IBuffer* GetBoundPreviousPalette() const;
		void RecordMotionGrowth(nvrhi::ICommandList* commandList);
		// After the frame's draws: copies into the motion history what the scene's GPU copy wrote since the renderer's previous
		// frame, or all of it with `full`.
		void RecordMotionCopy(nvrhi::ICommandList* commandList, const RenderScene& renderScene, bool full);
		// The temporal anti-aliasing history's textures and the binding sets that read them, made by the first frame with TAA;
		// false (reported) when they cannot be created.
		bool EnsureTemporalResources();
		// Blends the frame's HDR image into the history's other texture, which becomes its newest (PostProcess/TAA.comp), with
		// the settings of the scene's TAA (GetTemporalAntiAliasingSettings). Disocclusion rejection compares distances along
		// `previousForward` (xyz: the previous camera's forward, w: the scale of the margin), offset by `previousDepthOffset`.
		void ResolveTemporal(nvrhi::ICommandList* commandList, const TemporalAntiAliasingSettings& settings, const glm::vec4& previousForward,
			float previousDepthOffset);
		// Meters the HDR image (automatic exposure) through `bindingSet` (the HDR target's or the resolved image's) or writes the
		// manual exposure into the exposure buffer. A histogram the frame recorded before its effects drew (RecordExposureHistogram)
		// is the one metered.
		void UpdateExposure(nvrhi::ICommandList* commandList, const PostProcessComponent& settings, const SceneRenderOptions& options, nvrhi::IBindingSet* bindingSet,
			std::optional<float> keyReferenceLog2);
		// Counts the frame's luminance histogram (PostProcess/Histogram.comp) of the image `bindingSet` reads, for UpdateExposure.
		void RecordExposureHistogram(nvrhi::ICommandList* commandList, const PostProcessComponent& settings, nvrhi::IBindingSet* bindingSet);
		// Seconds since `last`, which becomes now: the wall clock, at most c_MaxStepSeconds so that pauses (breakpoints, minimized
		// windows) never become one long step, or SceneRenderOptions::AdaptationSeconds when set (a non-finite value: 0). 0 the
		// first time.
		static float StepSeconds(std::optional<std::chrono::steady_clock::time_point>& last, const SceneRenderOptions& options);
		static constexpr float c_MaxStepSeconds = 0.25f;
		// The frame's pre-exposure (m_PreExposure) from the options, the settings and the readbacks of earlier frames' metering.
		// `hold` (frames of a lighting view whose values are not light): automatic exposure keeps the value it has, settled.
		void ChoosePreExposure(const PostProcessComponent& settings, const SceneRenderOptions& options, bool hold);
		// A new stretch of the pre-exposure (a reset, automatic exposure turned off, a lighting view of values shown or left): its
		// readbacks and metering start empty.
		void StartPreExposureEpoch();
		// After the executed command list of a frame that recorded the exposure's copy: the copy is pending.
		void SubmitExposureReadback();
		// Ends the holds of captures no gather of this frame or the previous one waited for.
		void ReleaseStaleReflectionProbeHolds();
		// Pacing of the volatile FrameConstants buffer. NVRHI gives each write a version that stays in use until the GPU
		// finishes the command list, and fails a write when every version is in use. A program's frame loop keeps the GPU at
		// most GraphicsDevice::GetMaxFramesInFlight frames behind, but callers that render back to back (tests, tools,
		// renderers drawing several views per frame) do not: before a frame is recorded, the renderer waits for its own
		// oldest frames until the frame's writes have versions free (a renderer drawing one frame per frame loop's frame never
		// waits).
		void ReserveFrameConstantVersions();
		void WriteFrameConstants(nvrhi::ICommandList* commandList, const RenderData::FrameConstants& frame);
		// Executes the frame's command list, after which its FrameConstants versions stay in use until the GPU finishes it.
		void ExecuteFrame(nvrhi::ICommandList* commandList);
		void ReleaseOldestFrameConstants();
		// Ambient occlusion (SceneRendererAmbientOcclusion.cpp): its layout and pipelines (verified), its targets of the viewport's
		// size (false when they cannot be made), the depth's levels the qualities from Medium on read (made by the first frame
		// that needs them; false, reported, when they cannot be), and its passes (those levels, GTAO, then the blur; false when the
		// levels were wanted and could not be made: the occlusion then reads the full depth, and the frame is degraded).
		void CreateAmbientOcclusionResources(PipelineRequests& pipelines);
		bool CreateAmbientOcclusionTargets(uint32_t width, uint32_t height);
		// GTAO's and the denoiser's bindings: what slot 10 reads, and the target.
		nvrhi::BindingSetHandle CreateAmbientOcclusionSet(nvrhi::ITexture* input, nvrhi::ITexture* output);
		bool EnsureAmbientOcclusionDepth();
		// The denoiser's form for frames with a clip plane (m_ClipPlane), whose surface occludes though the frame leaves it out.
		nvrhi::ComputePipelineDesc GetClippedDenoiseDesc() const;
		void ReleaseAmbientOcclusionTargets(std::vector<nvrhi::ResourceHandle>& released);
		void ReleaseAmbientOcclusionDepth(std::vector<nvrhi::ResourceHandle>& released);
		bool RenderAmbientOcclusion(nvrhi::ICommandList* commandList, const PostProcessComponent& settings);
		// Post-processing (SceneRendererPost.cpp). The pipelines and layouts of the exposure, bloom, tone mapping and FXAA,
		// verified (CreateResources).
		void CreatePostResources(PipelineRequests& pipelines);
		// The LDR target and the post passes' bindings and bloom chain for the viewport; false with what failed.
		bool CreatePostTargets(uint32_t width, uint32_t height, std::string& outFailure);
		void ReleasePostTargets(std::vector<nvrhi::ResourceHandle>& released);
		// What post-processing reads after the TAA resolve: the HDR target, the TAA's newest history texture, or the output of the
		// depth of field or of the motion blur. Each pass that reads it has a binding set per source.
		enum class PostSource : uint8_t
		{
			HDR,
			History,
			DepthOfField,
			MotionBlur
		};
		// The set of `source` among a pass's sets per source (the history's: the newest texture's).
		nvrhi::IBindingSet* SelectPostSet(PostSource source, nvrhi::IBindingSet* hdr, const std::array<nvrhi::BindingSetHandle, 2>& history,
			nvrhi::IBindingSet* depthOfField, nvrhi::IBindingSet* motionBlur) const;
		// The exposure and the bloom of the post source; returns whether bloom ran. `keyReferenceLog2`: log2 of the luminance of a
		// gray card facing the frame's directional light (unset without one).
		// `sunUV`: where the directional light's disk is, when it is in front of the camera (the lens flare's starburst). Sets
		// `degraded` when a step failed (reported) and the frame goes on without it (the lens flare).
		bool RenderPostHDR(nvrhi::ICommandList* commandList, const PostProcessComponent& postProcess, const SceneRenderOptions& options, PostSource source,
			std::optional<float> keyReferenceLog2, std::optional<glm::vec2> sunUV, bool& degraded);
		// The lens flare of the bloom chain's level 1 (as its downsample left it) into m_LensFlareTexture, with the share of the disk at `sunUV` that sees the
		// sky in alpha, and the starburst the tone mapping draws there (m_Starburst: c_LensFlareRayGain times a white card's
		// luminance in its light, 2^keyReferenceLog2 / 0.18). False (reported) when its resources cannot be made.
		bool RenderLensFlare(nvrhi::ICommandList* commandList, std::optional<float> keyReferenceLog2, std::optional<glm::vec2> sunUV);
		bool EnsureLensFlareResources();
		// Depth of field of the post source (HDR or History) through `lens` into m_DepthOfFieldTexture: the half-resolution image
		// and circles of confusion, the near field's tile maxima and their neighborhoods', the gather of both fields and the
		// full-resolution composite. False (reported) when its resources cannot be made: the frame shows the image in focus.
		bool RenderDepthOfField(nvrhi::ICommandList* commandList, const CameraLens& lens, PostSource source);
		bool EnsureDepthOfFieldResources();
		// The depth of field's targets and sets, and the motion blur's gather of its output (made again by the next frame that
		// focuses).
		void ReleaseDepthOfFieldTargets(std::vector<nvrhi::ResourceHandle>& released);
		// Morphological anti-aliasing's targets, sets and area table (written by `commandList` the first time); false (reported)
		// when they cannot be made: the frame takes FXAA instead.
		bool EnsureMorphologicalResources(nvrhi::ICommandList* commandList);
		// Motion blur of the post source (HDR, History or DepthOfField) into m_MotionBlurTexture: the tile maxima, their
		// neighborhoods' and the gather. False (reported) when its resources cannot be made: the frame shows the image unblurred.
		bool RenderMotionBlur(nvrhi::ICommandList* commandList, const PostProcessComponent& postProcess, PostSource source);
		bool EnsureMotionBlurResources();
		// The motion blur's targets and sets (made again by the next frame that blurs).
		void ReleaseMotionBlurTargets(std::vector<nvrhi::ResourceHandle>& released);
		// The players' quality rows applied to the scene's settings: the anti-aliasing method they chose and their motion blur.
		static void ApplyQualityOverrides(PostProcessComponent& settings, const RendererQualitySettings& quality);
		// Tone mapping of the post source into `output`, or into the LDR target and FXAA from it into `output` (FXAA unless the frame
		// was `resolved` temporally). `colorLookup`: the texture of the Post Process's color lookup (ResolveColorLookup), or null.
		// Sets `degraded` when a step failed (reported) and the image was drawn without it (the morphological anti-aliasing, drawn
		// as FXAA; the color lookup or the lens flare); false (reported) when the tone mapping could not run: nothing was written
		// into `output`.
		bool RenderPostDisplay(nvrhi::ICommandList* commandList, const PostProcessComponent& postProcess, const TemporalAntiAliasingSettings& temporalSettings,
			bool resolved, PostSource source, bool bloom, const glm::vec2& vignetteTangents, uint32_t grainSeed, nvrhi::ITexture* colorLookup,
			nvrhi::IFramebuffer* output, bool& degraded);
		// The texture of the Post Process's color lookup, requested every frame it is used (through the frame's asset resolve
		// cache, which holds it until the frame ends); null without one, at intensity 0, and while it loads.
		nvrhi::ITexture* ResolveColorLookup(const PostProcessComponent& postProcess);
		// The tone mapping's second set (set 1, slots t3, t4 and s2): the color lookup's texture and the lens flare's, each
		// replaced by a dummy when null (the dummies made by the first frame, written by `commandList`); kept while frames use
		// the same pair. Null (reported) when they cannot be made.
		nvrhi::IBindingSet* GetTonemapInputSet(nvrhi::ICommandList* commandList, nvrhi::ITexture* lookup, nvrhi::ITexture* flare);
		// The Post Process's grading (white balance, slope, offset, power), the white balance's part cached per temperature and tint.
		PostProcessMath::ColorGrading GetColorGrading(const PostProcessComponent& postProcess);
		// The bloom chain of the image `prefilterSet` reads (the first downsample: the HDR target's or the resolved image's): its
		// downsamples, as deep as BloomRadius asks (only levels 0 and 1, the lens flare's, without `bloom`), which return the
		// levels written, then its upsamples back to level 0, which the tone mapping reads.
		uint32_t RenderBloomDownsamples(nvrhi::ICommandList* commandList, const PostProcessComponent& settings, nvrhi::IBindingSet* prefilterSet, bool bloom);
		void RenderBloomUpsamples(nvrhi::ICommandList* commandList, const PostProcessComponent& settings, uint32_t levels);
		void DispatchBloom(nvrhi::ICommandList* commandList, const PostProcessComponent& settings, nvrhi::IBindingSet* bindingSet, uint32_t mode, uint32_t level,
			float upsampleWeight);
		// A fullscreen triangle with `pipeline` into `framebuffer` (post passes, the overlays' copy); `secondSet` is bound at set 1
		// for pipelines of two layouts.
		void DrawFullscreen(nvrhi::ICommandList* commandList, nvrhi::IGraphicsPipeline* pipeline, nvrhi::IFramebuffer* framebuffer, nvrhi::IBindingSet* bindingSet,
			const void* pushConstants, size_t pushConstantSize, nvrhi::IBindingSet* secondSet = nullptr);
		// A compute pipeline of the shader library's `shader` with one binding layout (verified: the shader exists).
		nvrhi::ComputePipelineHandle CreateComputePipeline(const char* shader, nvrhi::IBindingLayout* layout);
		// The same asked for with others: `outPipeline` is there once the requests are created, which fails without the shader.
		static void AddComputePipeline(PipelineRequests& pipelines, const char* shader, nvrhi::IBindingLayout* layout, nvrhi::ComputePipelineHandle& outPipeline);
		// A render target of the viewport's kind (depth or color, in its render state).
		static nvrhi::TextureHandle CreateRenderTarget(nvrhi::IDevice* device, uint32_t width, uint32_t height, nvrhi::Format format, const std::string& name, bool depth);
		// The prepass's surfaces: the normal-mapped view-space normal (octahedral), the roughness and the metallic factor.
		static constexpr nvrhi::Format c_SurfaceFormat = nvrhi::Format::RGBA16_FLOAT;
		static constexpr nvrhi::Format c_LocalShadowFormat = nvrhi::Format::D32; // Of the point, spot and rect lights' atlas
		static constexpr nvrhi::Format c_ShadowMapFormat = nvrhi::Format::D32;   // Of the sun's cascades
		static constexpr nvrhi::Format c_DepthFormat = nvrhi::Format::D32;
		static constexpr nvrhi::Format c_NormalFormat = nvrhi::Format::RG16_FLOAT;
		static constexpr nvrhi::Format c_EntityIDFormat = nvrhi::Format::R32_UINT;
		// Motion vectors in UV units: 11 significant bits keep a motion to about 2^-11 of its length.
		static constexpr nvrhi::Format c_VelocityFormat = nvrhi::Format::RG16_FLOAT;
		static constexpr nvrhi::Format c_ReactiveFormat = nvrhi::Format::R8_UNORM; // SceneEffectFrame::TranslucentFramebuffer's mask
		static constexpr nvrhi::Format c_MorphologicalEdgesFormat = nvrhi::Format::RG8_UNORM;
		static constexpr nvrhi::Format c_MorphologicalWeightsFormat = nvrhi::Format::RGBA8_UNORM;
		// The formats of the HDR image (and of the bloom chain and the temporal history) and of the display images.
		static constexpr nvrhi::Format c_HDRFormat = nvrhi::Format::RGBA16_FLOAT;
		static constexpr nvrhi::Format c_OutputFormat = nvrhi::Format::RGBA8_UNORM;
		// The tone mapping's image before FXAA: 10 bits per channel in the 4 bytes RGBA8 takes, so the bands an undithered
		// 8-bit intermediate would bake in stay out (FXAA dithers its 8-bit output once).
		static constexpr nvrhi::Format c_LDRFormat = nvrhi::Format::R10G10B10A2_UNORM;
		// Versions of the volatile FrameConstants buffer, and the most a frame writes: the frame's constants and, under TAA,
		// the overlays' unjittered copy. ReserveFrameConstantVersions waits only when a caller outruns the GPU by more. The
		// tone mapping's constant buffer (written once by every frame that writes these) has as many versions.
		static constexpr uint32_t c_FrameConstantVersions = 16;
		static constexpr uint32_t c_MaxFrameConstantWrites = 2;
		static_assert(c_MaxFrameConstantWrites <= c_FrameConstantVersions);
		static PostProcessComponent GetPostProcessSettings(Scene& scene); // FindPostProcess's, or the defaults
		nvrhi::IGraphicsPipeline* GetScenePipeline(const PipelineKey& key);
		// What the scene's materials ask of specialized pixel shaders (RenderData::c_MaterialForm* bits).
		static uint32_t GetSceneMaterialForms(const RenderSceneGPU& mirror);
		// Whether a frame's forward passes draw with what only tools ask for: a lighting debug view, a reflection probe's capture or a
		// technique a capture turned off. No game's frames do.
		bool NeedsToolForms(const SceneRenderOptions& options) const;
		// PipelineKey::MaterialForms of a key that is whole but for it: of `forms` what its pass reads and its draws have. What makes one
		// key from another asks again: the prepass reads the ripples only with the surface target.
		static uint32_t GetMaterialForms(const PipelineKey& key, const PipelineForms& forms);
		static bool ReadsMaterials(Pass pass); // Whether its pixel shaders do: only those have specializations
		// The forms the frames draw with (m_MaterialForms). ChooseMaterialForms takes what the scene and the options need, and keeps what
		// earlier frames of the scene (or of the one it is a clone of: GoesOnWithMaterialForms) needed; with
		// SceneRendererSpecification::WaitForPipelines off only once PrepareMaterialForms has the pipelines of the frames before in them, those
		// of the mirrored views and of the frames that begin or cease to show a plane too. True once all are there.
		bool GoesOnWithMaterialForms(const RenderScene& renderScene) const;
		void ChooseMaterialForms(const RenderScene& renderScene, const SceneRenderOptions& options);
		bool PrepareMaterialForms(uint32_t materialForms);
		// The pipelines the earlier frames drew with, in `materialForms`: their mirrored and surface twins too, and those with the field of
		// a light of `light`'s layout, which frames begin to read some time after its passes began (null: without). True once all are there.
		bool PrepareRunningPipelines(uint32_t materialForms, const GlobalIlluminationLayout* light);
		// `key`, and for a forward pass its forms with the field and the near probes that `light` has.
		static std::vector<PipelineKey> GetFieldForms(const PipelineKey& key, const GlobalIlluminationLayout* light);
		// Whether the frame shows the lit picture because its lighting view's pipelines are not there yet: of a view of global
		// illumination that light's too, which the scene need not have.
		bool WaitsForLightingView(Scene& scene, const SceneRenderOptions& options, const nvrhi::FramebufferInfo* target);
		PipelineForms GetFramePipelineForms() const; // What the frame gives GetScenePipeline's keys
		// The key a frame with `forms` draws `key`'s submeshes with: only the forms its pass has.
		static PipelineKey CompletePipelineKey(PipelineKey key, const PipelineForms& forms);
		FrameFeatures GetFrameFeatures(const PostProcessComponent& postProcess, const SceneRenderOptions& options) const;
		// The formats GetScenePassFramebuffer's framebuffer has, which need not exist (the scene's passes, not the tools').
		nvrhi::FramebufferInfo GetScenePassFormats(const PipelineKey& key) const;
		static MaterialKinds FindMaterialKinds(const RenderSceneGPU& mirror);
		// Of PreparePipelines: what the scene's submeshes are drawn with.
		void AddScenePipelines(PipelineRequests& pipelines, const Scene& scene, const RenderScene& renderScene, const RenderSceneGPU& mirror, const MaterialKinds& kinds,
			const FrameFeatures& features, bool motion, bool sunShadows, bool localShadows);
		bool NeedsToolPipelines(const SceneRenderOptions& options) const; // AddToolPipelines'
		// A pipeline's description from a key as m_ScenePipelines holds it (with what GetScenePipeline takes from the frame).
		nvrhi::GraphicsPipelineDesc DescribeScenePipeline(const PipelineKey& key);
		// The framebuffer whose formats such a pipeline is made for; null until this renderer has what the pass draws into. The shaders of
		// a pass whose targets come late come with them.
		nvrhi::IFramebuffer* GetScenePassFramebuffer(const PipelineKey& key) const;
		// Has the pipeline of such a key compiled on a worker; true once it is there. The scene's passes, not the tools'. False, and nothing
		// asked for, without its shaders: those with motion vectors come to a new mirrored view after its targets (EnsureMotionTargets).
		bool PrepareScenePipeline(const PipelineKey& key);
		// A scene pixel shader's form that holds `forms` (RenderData::c_MaterialForm* bits, not 0; Include/MaterialTextures.slang's
		// c_MaterialForms), made once.
		nvrhi::IShader* GetMaterialSpecialization(nvrhi::IShader* shader, uint32_t forms);
		// Fullscreen-triangle pipeline for a pixel shader and target format, cached per format.
		nvrhi::IGraphicsPipeline* GetFullscreenPipeline(std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>>& cache, nvrhi::IShader* pixelShader,
			nvrhi::IBindingLayout* layout, const nvrhi::FramebufferInfo& framebufferInfo);
		// The same with several binding layouts, set 0 first.
		nvrhi::IGraphicsPipeline* GetFullscreenPipeline(std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>>& cache, nvrhi::IShader* pixelShader,
			const nvrhi::BindingLayoutVector& layouts, const nvrhi::FramebufferInfo& framebufferInfo);
		nvrhi::GraphicsPipelineDesc DescribeFullscreenPipeline(nvrhi::IShader* pixelShader, const nvrhi::BindingLayoutVector& layouts) const;
		// The pipelines of the passes that not every scene has, asked for by the first frame with such a pass and before it by what
		// prepares a scene. Each makes its pass's layouts, which the pipelines are made from; those that return a bool return false
		// where the device failed to.
		void AddMotionPipelines(PipelineRequests& pipelines); // And the shaders that write motion vectors
		void AddShadowRangePipelines(PipelineRequests& pipelines);
		void AddScreenShadowPipelines(PipelineRequests& pipelines);
		void AddLocalShadowClearPipeline(PipelineRequests& pipelines);
		void AddLocalShadowRangePipelines(PipelineRequests& pipelines);
		void AddAreaShadowMaskPipelines(PipelineRequests& pipelines);
		void AddSoftShadowMaskPipelines(PipelineRequests& pipelines);
		void AddSceneColorPipeline(PipelineRequests& pipelines);
		void AddScreenReflectionPipelines(PipelineRequests& pipelines);  // Checkerboard's
		void AddReflectionDepthPipeline(PipelineRequests& pipelines);
		void CreateReflectionResolveLayout();
		// The set of Effects/ReflectionResolve.comp and its half-size form.
		nvrhi::BindingSetHandle CreateReflectionResolveSet(nvrhi::ITexture* traced, nvrhi::ITexture* resolved);
		void AddSpatialReflectionPipelines(PipelineRequests& pipelines); // Spatial's and SpatialHigh's, with their nearest depths and their resolve
		[[nodiscard]] bool AddReflectionProbePipelines(PipelineRequests& pipelines);
		[[nodiscard]] static bool AddAtmospherePipelines(PipelineRequests& pipelines, AtmosphereState& atmosphere);
		[[nodiscard]] static bool AddAerialPipeline(PipelineRequests& pipelines, AtmosphereState& atmosphere);
		void AddSkyboxPipeline(PipelineRequests& pipelines, bool atmosphere);
		void AddToolPipelines(PipelineRequests& pipelines); // The grid, the selection's outline, the tints and the debug shapes
		// Grows a structured (or vertex) buffer to hold elementCount elements (the replaced buffer is released once the GPU
		// is done with it); false when the allocation failed.
		enum class BufferKind : uint8_t
		{
			Structured = 0,
			Vertex,
			IndirectArguments,
			StructuredUAV,       // Written by compute shaders too
			IndirectArgumentsUAV // Indirect arguments compute shaders write (a structured buffer of words)
		};
		bool EnsureBufferCapacity(nvrhi::BufferHandle& buffer, size_t elementCount, size_t elementSize, const char* name, bool& outRecreated,
			BufferKind kind = BufferKind::Structured);

		// The directional light (the preview sun with `preview`), ambient light and the visible point and spot lights.
		// The directional light, the sky's ambient and, on the CPU path (or without GPU light culling), the point and spot
		// lights of the render scene's records in view, ranked and capped at MaxLights.
		void CollectLights(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, bool preview, RenderData::FrameConstants& frame);

		// The GPU timer record of this frame (see m_GPURecords).
		GPUTimerRecord& BeginGPURecord();
		// Render without letting go of the frame's assets (Render does that, whatever way the frame ends).
		bool RenderFrame(Scene& scene, const SceneCamera& camera, nvrhi::IFramebuffer* target, const SceneRenderOptions& options);

		// Extraction (SceneRendererExtraction.cpp): what the frame draws, from the scene's RenderScene.
		// Sizes the per-slot state for the render scene; a render scene other than the last frame's starts it afresh.
		void PrepareExtraction(RenderScene& renderScene);
		// Lets go of the meshes, materials and textures the frame resolved.
		void ReleaseFrameAssets();
		// The proxies in the view frustum and in the prefetch distance, and the assets they need; meshes whose bounds are
		// unknown are needed as if in view.
		void CullView(RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum);
		// The marks of m_VisibleProxies (in the view): screen fractions, request priorities, animators and receivers.
		void MarkVisibleProxies(RenderScene& renderScene, const SceneCamera& camera);
		// Meshes whose bounds are unknown, requested as if in view while any of their proxies is active.
		void MarkMeshesWithoutBounds(RenderScene& renderScene);
		// The direction a camera looks in, and whether it jumped since the previous frame (no previous frame counts as a cut).
		static glm::vec3 GetViewDirection(const SceneCamera& camera);
		bool IsCameraCut(const SceneCamera& camera) const;
		// Whether the frame takes its requests from the GPU's visibility feedback (SceneRendererSpecification::
		// VisibilityFeedback): a GPU-driven frame with recent feedback of the render scene, culled after the latest camera cut
		// with the mesh and material tables its GPU copy holds now (assets loaded or dropped since then were not seen), and
		// no overflow since the CPU's marks last ran.
		bool UsesFeedback(const RenderScene& renderScene) const;
		// CullView's work on a feedback frame: the feedback's marks and screen sizes, and the proxies the CPU still looks at in
		// the view (users of transparent materials, skinned proxies).
		void ApplyFeedback(RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum);
		// The sun's cascade layout of the frame (stable cascades, ShadowCascades::GetLayout): the light's view and the slices and
		// spheres of the frame's camera, which FindShadowCasters places in light space; none without a shadowed sun.
		void LayOutShadowCascades(const SceneCamera& camera);
		// Computes the cascades and, with `findCasters`, finds the shadow casters of each (feedback frames leave that to the
		// GPU); leaves ShadowParams.w at 0 without shadows. Reports the animators of skinned casters out of view whose shadows
		// can fall on what the view shows (CanShadowView).
		void FindShadowCasters(RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum, RenderData::FrameConstants& frame, bool findCasters);
		// The cascades a caster's light view bounds fall into (bits; casters below a texel of a cascade left out of it, and
		// counted in `subTexel`).
		uint32_t GetCascadeMask(const AABB& lightBounds, uint32_t& subTexel) const;
		// Whether a caster's shadow can fall on what the view shows within the shadow distance: the caster's box swept along
		// the light, as far as the visible receivers' bounds reach (m_VisibleReceivers, clipped to the shadowed part of the
		// view), is not separated from the view by any of `planes`. Conservative: it never rejects a shadow that shows.
		bool CanShadowView(const AABB& caster, const glm::vec3& lightDirection, const AABB& receivers, std::span<const glm::vec4> planes) const;
		// Resolves every mesh and material the frame uses, once each, at the priority its use asks for.
		void ResolveAssets(RenderScene& renderScene);
		// The materials of m_UsedMaterialSlots, one by one, recorded in m_MaterialResolution for later frames.
		void ResolveMaterials(RenderScene& renderScene);
		// Takes the materials' flags and texture maps over from m_MaterialResolution when the frame uses the same material
		// slots the same ways and nothing it depends on changed (see MaterialResolution). Returns false, having resolved
		// nothing, otherwise.
		bool ReuseResolvedMaterials(const RenderScene& renderScene);
		// The view's draws in batches: opaque ones sorted by pipeline state and mesh (only with `opaqueDraws`: the GPU-driven
		// path draws them itself), transparent ones back to front; and what the drawn materials need of their textures.
		void GatherDraws(RenderScene& renderScene, const SceneCamera& camera, bool opaqueDraws);
		// The cascades' fit (m_CascadeFit: to the drawn casters the CPU found, or with `casterDraws` false to those the GPU's
		// culling finds) and with `casterDraws` the casters' draws per cascade.
		void GatherShadowDraws(RenderScene& renderScene, const SceneCamera& camera, RenderData::FrameConstants& frame, bool casterDraws);
		// The selection mask's draws (m_SelectionBatches): the selected entities' opaque and alpha-masked submeshes the frame
		// resolved, at the level of detail the view chooses, built on the CPU on both paths as transparent surfaces are.
		void GatherSelectionDraws(RenderScene& renderScene, const SceneCamera& camera, Scene& scene, std::span<const Entity> selection);
		// Records Scene/CascadeFit.comp: the cascades' projections into m_CascadeBuffer, before anything draws or samples them.
		void FitCascades(nvrhi::ICommandList* commandList);
		void MarkMesh(uint32_t slot, uint32_t usage);
		void MarkMaterial(uint32_t slot, uint32_t usage);
		// Sizes the per-material-slot state for `count` slots.
		void EnsureMaterialSlots(uint32_t count);
		// Resolves a material's texture maps for the frame (requested, or with residentOnly only looked up), appending the
		// loaded ones to `resolved` when it is given (the materials the frame draws, for streaming their levels); returns how
		// many it appended. The material's GPU data is the render scene's GPU copy's.
		uint32_t ResolveMaterialTextures(const Material& material, bool residentOnly, std::vector<ResolvedTexture>* resolved);
		// Sorted draws into batches and the draw list (instance indices in batch order).
		void BuildBatches(std::vector<SortItem>& draws, std::vector<SceneDrawBatch>& outBatches, std::vector<uint32_t>& outDrawList);
		// Uploads what changed of the draw lists (the render scene's GPU copy uploads the instances, palettes and material data).
		void UploadSceneData(nvrhi::ICommandList* commandList, bool drawListsRecreated);
		// What the render scene's materials need of this view (m_MaterialViewBuffer), where it changed: the box-world materials' camera
		// offsets and the rippling ones' waves at a scene time in seconds, `sincePrevious` after the frame motion is measured from. And
		// how many rows that is.
		void UploadMaterialViews(nvrhi::ICommandList* commandList, const glm::vec3& cameraPosition, double time, double sincePrevious, bool bufferRecreated);
		size_t GetMaterialViewRows() const;
		// Tells the scene's ISkinningPoses which animators' meshes the frame drew (or would have, unposed).
		void ReportVisibleAnimators(Scene& scene);
		// The same of the characters only rays meet: what stands behind the camera shows in a mirror.
		void ReportTracedAnimators(Scene& scene);
		// Uploads the range of a draw list that differs from the list the buffer holds (`uploaded`), which then holds the new one.
		uint64_t UploadDrawList(nvrhi::ICommandList* commandList, nvrhi::IBuffer* buffer, std::vector<uint32_t>& list, std::vector<uint32_t>& uploaded, bool full);
		// The same for any list of plain records (compared bytewise).
		template<typename T>
		uint64_t UploadChangedRange(nvrhi::ICommandList* commandList, nvrhi::IBuffer* buffer, std::vector<T>& list, std::vector<T>& uploaded, bool full);

		// The cascades' depth textures: the first holds the first cascades, the second the others (null while one holds all).
		using ShadowMapTextures = std::array<nvrhi::TextureHandle, ShadowCascades::c_MapTextures>;
		// The cascades' depth textures of `size` texels for `layers` cascades, the first of `nearLayers` layers; false when the
		// device refuses either (neither is kept then).
		bool CreateShadowMapTextures(uint32_t size, uint32_t layers, uint32_t nearLayers, ShadowMapTextures& outMaps);
		// What the scene's binding sets name as the cascades' two textures: the maps (the first in both slots while it holds every
		// cascade), or the dummy without shadows.
		std::array<nvrhi::ITexture*, ShadowCascades::c_MapTextures> GetBoundShadowMaps() const;
		// The first cascade of a depth texture and how many of the frame's cascades (m_CascadeCount) it holds.
		std::pair<uint32_t, uint32_t> GetShadowMapCascades(uint32_t texture) const;
		// Clears the layers of the cascades in `cascadeMask` to the far plane.
		void ClearShadowMapLayers(nvrhi::ICommandList* commandList, uint32_t cascadeMask);
		// The cascades' depth ranges for new shadow maps of `size` texels and `layers` layers (m_ShadowRanges, its binding
		// sets); false when they cannot be made (nothing is kept then).
		bool CreateShadowRanges(const ShadowMapTextures& shadowMaps, uint32_t size, uint32_t layers, uint32_t nearLayers);
		// Builds the depth ranges of the cascade layers in `layerMask` from the shadow map (Scene/ShadowRanges.comp), right
		// after they were drawn.
		void BuildShadowRanges(nvrhi::ICommandList* commandList, uint32_t layerMask);
		// Makes the cascades' depth arrays (Quality.ShadowCascades layers of m_ShadowMapSize) and their framebuffers once.
		bool EnsureShadowMap();
		// Releases the cascades' depth arrays with what references it (framebuffers, depth pyramids and their sets, the cached
		// cascades), through Renderer::ReleaseDeferred; the next frame that draws a shadowed sun makes them again.
		void ReleaseShadowMap();
		// Drops the atmosphere's environment maps and its spare and refreshing ones through Renderer::ReleaseDeferred, so its
		// next frame computes its environment at once at the quality's EnvironmentResolution. (An environment map's or a
		// procedural sky's environment is kept: UpdateEnvironment resizes only its prefiltered cube.)
		void ReleaseAtmosphereEnvironment();
		// The cascade cache holds nothing: every cascade is drawn again.
		void InvalidateShadowCache();
		// The cascades' size for a quality at the current viewport: its resolution resolved for the rows, limited by the
		// specification's MaxShadowMapSize and the device.
		uint32_t ResolveShadowMapSize(const RendererQualitySettings& quality) const;
		// After a resize: the cascades are released when the size they resolve to changed (Auto across
		// RendererQuality::c_HighResolutionRows rows) or when an allocation made them smaller than asked.
		void UpdateShadowMapSize();
		// Local light shadows (SceneRendererLocalShadows.cpp). Chooses the shadowed point and spot lights of the frame and their
		// tiles, follows what changed what their views hold, chooses the views the frame draws (m_LocalShadowViews) and finds
		// their casters: with `exactCasters` each view's (the CPU path; their meshes and materials marked with `markCasters`),
		// else only what bounds the GPU's culling of them. Shadows fade by `fadeStep` (GetLocalShadowFadeStep) where lighting
		// updates are spread.
		void FindLocalShadowCasters(RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum, float fadeStep, bool exactCasters,
			bool markCasters);
		// FindLocalShadowCasters' steps. Ranks the shadowed lights in view and keeps the lights given a shadow and those fading
		// theirs out (m_LocalShadowLights, those whose fade outlasts this frame's step); returns how many asked for one.
		uint32_t RankLocalShadowLights(const RenderLights& lights, const SceneCamera& camera, const Frustum& frustum, bool spread, float fadeStep);
		// Sizes the ranked lights' tiles and changes them within the frame's limits (a light keeps its old tiles' shadows until
		// the new ones are drawn).
		void PlaceLocalShadowTiles(const RenderLights& lights, const SceneCamera& camera, bool spread);
		// Allocates `size` texel tiles for every view of a light, keeping the tiles that hold its views' content; false (nothing
		// changed) when the atlas has no room.
		bool ResizeLocalShadowTiles(LocalShadowLight& light, uint32_t size);
		// Marks the views a proxy's change reached (its bounds before, as followed, or after), and follows the proxies within
		// the lights' ranges.
		void TrackLocalShadowChanges(RenderScene& renderScene);
		// How many proxies within the shadowed lights' ranges TrackLocalShadowChanges follows at most (more than that draws
		// every view again and starts over): a number per light the quality shadows.
		size_t GetMaxLocalShadowBounds() const;
		// Chooses the views the frame draws (m_LocalShadowViews); returns how many of the ranked lights' views wait.
		uint32_t ScheduleLocalShadowViews(bool spread);
		// How much a shadowed light matters to the view: the projected size of its range (more within it, the nearer its center)
		// times the square root of its luminous intensity.
		static float GetLocalShadowImportance(const SceneCamera& camera, const RenderData::LightRecord& record, float luminance);
		// The CPU path's draws of the views (m_LocalShadowBatches), after the frame's assets are resolved (none with
		// `casterDraws` false: the GPU's culling draws them).
		void GatherLocalShadowDraws(RenderScene& renderScene, bool casterDraws);
		// The shaders' data of the shadowed lights (m_LocalShadowData), relative to the frame's camera.
		void BuildLocalShadowData(const SceneCamera& camera);
		// Creates the atlas with its framebuffer once a frame has shadowed lights; false (reported) when that fails.
		bool EnsureLocalShadowAtlas();
		// Clears the views' tiles and draws their casters (the CPU's draws).
		void DrawLocalShadows(nvrhi::ICommandList* commandList);
		// The GPU-driven path's: the views in batches of RenderData::c_CullMaxLocalShadowViews, the first culled with the
		// cascades (RunGPUCulling), each later one culled after the previous one's draws (RunLocalShadowCulling).
		void DrawGPULocalShadows(nvrhi::ICommandList* commandList);
		void RunLocalShadowCulling(nvrhi::ICommandList* commandList, uint32_t firstView, uint32_t viewCount, bool lastBatch);
		// The culling's mode bits of a batch of local shadow views (Scene/Cull.comp).
		static uint32_t GetLocalShadowCullMode(uint32_t firstView, uint32_t viewCount);
		// The shadow culling's pipeline of the frame: the area views' form when it has an area light's view.
		nvrhi::IComputePipeline* GetCullShadowPipeline() const;
		// Clears a view's tile (a quad at depth 0: the atlas's other tiles keep their shadows), with `backFaces` (a rect light's
		// view) also its tile of m_LocalShadowBackAtlas where that exists.
		void ClearLocalShadowTile(nvrhi::ICommandList* commandList, const ShadowAtlasTile& tile, bool backFaces);
		// Whether a frame's view draws its back faces too: a rect light's, while m_LocalShadowBackAtlas exists.
		bool DrawsLocalShadowBackFaces(const LocalShadowDrawView& drawView) const;
		// Clears the tiles of the views no receiver needs (m_LocalShadowClears), on either path before the views are drawn.
		void ClearUnneededLocalShadowTiles(nvrhi::ICommandList* commandList);
		// The depth ranges of the rect lights' views drawn this frame (Scene/LocalShadowRanges.comp; u_LocalShadowRanges), after
		// either path drew them. Made with the first frame that draws a shadowed rect light's view (EnsureLocalShadowRanges, false
		// when that fails: the frame's rect lights then cast no shadow), released with the atlas.
		bool EnsureLocalShadowRanges();
		void BuildLocalShadowRanges(nvrhi::ICommandList* commandList);
		void ReleaseLocalShadowRanges(std::vector<nvrhi::ResourceHandle>& released);
		// The rect lights' back faces (Include/AreaShadows.slang, scene SRV 60): every rect light view is drawn a second time
		// into m_LocalShadowBackAtlas with the winding reversed (Pass::LocalShadowBack), so each texel holds the nearest back
		// face, where the solid the view first sees ends. Made with the ranges (false when that fails: reported, the rect
		// lights unshadowed); a new one is cleared and the rect light views holding content are drawn again.
		bool EnsureLocalShadowBackAtlas();
		// Whether a rect light holds tiles (its views are drawn, or hold content): its views need the ranges and back faces from
		// the frame they are first drawn in, before its shadow fades in.
		bool HoldsAreaShadowViews() const;
		// Whether a point or spot light's views are (or are to be) drawn for the soft filter, which reads the depth ranges.
		bool HoldsSoftLocalShadowViews() const;
		// Whether a light's shadow takes the soft filter this frame: it has a radius the quality softens by, the ranges exist and
		// every view it samples holds content drawn for the filter (its guard band, its ranges).
		bool IsSoftLocalShadowDrawn(const LocalShadowLight& light) const;
		// Draws the views of rect lights holding content again (new back faces).
		void RedrawAreaShadowViews();
		// The layers of the area shadow masks the frame's shadowed rect lights take (LocalShadowLight::MaskLayer), the light
		// buffer's SpotAngles.w of each, and the masks' targets (EnsureAreaShadowMasks: false, reported, when they cannot be
		// made); RenderAreaShadowMasks draws them after the prepass, in GPU.ScreenShadows.
		void AssignAreaShadowMasks(const RenderLights& lights, const SceneCamera& camera);
		// The masks of soft point and spot lights (LocalShadowLight::SoftMaskLayer, after the rect lights' layers): at most
		// RenderData::c_MaxSoftLocalShadowMasks of the lights drawn with the soft filter, by importance; one holding a mask keeps
		// it while it ranks among them (a quarter's margin), else its soft share fades out and it keeps the fixed filter; a new
		// one fades in only into a free place. `fadeStep` is the local shadows' (spread: else the share is set at once).
		void AssignSoftShadowMasks(const RenderLights& lights, const SceneCamera& camera, bool spread, float fadeStep);
		// The masks' array with at least `layers` layers (grown, never shrunk, until the render targets are released), the
		// rect lights' full-resolution targets their evaluation and blurs write (with `areaTargets`) and the pipelines; false
		// when they cannot be made.
		bool EnsureShadowMasks(uint32_t layers, bool areaTargets);
		// The soft lights' evaluation and upsample pipelines, their half-resolution targets and the binding sets; false when they
		// cannot be made.
		bool EnsureSoftShadowMaskPipeline();
		void RenderAreaShadowMasks(nvrhi::ICommandList* commandList);
		void RenderSoftShadowMasks(nvrhi::ICommandList* commandList);
		// The two blur passes of a mask whose evaluation is in the first scratch target, over `scissor` (grown by the blur's
		// reach), into `layer` of the masks.
		void BlurShadowMask(nvrhi::ICommandList* commandList, const glm::ivec4& scissor, uint32_t layer);
		void ReleaseAreaShadowMasks(std::vector<nvrhi::ResourceHandle>& released);
		// After the frame's command list was executed: its views hold what their keys describe.
		void CommitLocalShadows();
		// Forgets every shadowed light and what the atlas holds (another render scene, released targets).
		void ResetLocalShadows();
		// Releases the local shadows' atlas (through Renderer::ReleaseDeferred) and forgets its lights; the next frame with a
		// shadowed point or spot light makes one of `atlasSize` texels each way.
		void ReleaseLocalShadowAtlas(uint32_t atlasSize);
		void FreeLocalShadowTiles(LocalShadowLight& light);
		// A view's matrix from camera-relative world space to its clip space (reversed-Z), relative to `origin` (in double).
		static glm::mat4 GetLocalShadowViewProjection(const LocalShadowViewKey& key, const glm::dvec3& origin);
		// The level drawn of a submesh of a mesh at a screen fraction, by the frame's m_LODCriteria (LODSelection::SelectLOD).
		uint32_t SelectLOD(const Mesh& mesh, const Submesh& submesh, float screenFraction) const;
		static float GetScreenFraction(const SceneCamera& camera, const glm::vec3& center, float radius);
		// Whether the frame leaves the proxy out by its visibility bits (`visibility`: RenderScene::GetProxyVisibilities;
		// SceneRenderOptions::ExcludeProxyBits; Scene/Cull.comp's IsProxyExcluded on the GPU path). Frames that filter nothing
		// read no bits.
		bool IsProxyExcluded(std::span<const uint32_t> visibility, uint32_t proxy) const
		{
			return m_ProxyFilter.IsActive() && m_ProxyFilter.Excludes(visibility[proxy]);
		}
		// Drops the proxies the frame leaves out from a list (nothing when it leaves none out).
		void RemoveExcludedProxies(const RenderScene& renderScene, std::vector<uint32_t>& proxies) const;
		void DrawBatches(nvrhi::ICommandList* commandList, Pass pass, bool transparent);
		void DrawShadows(nvrhi::ICommandList* commandList, uint32_t cascadeCount);
		// Whether batches are drawn by one indirect call per bucket (SceneRendererSpecification::IndirectMode and the device).
		bool UsesIndirectDraws() const;
		// The indirect arguments of the frame's batches (m_DrawArgumentsBuild): opaque, transparent, then shadow batches.
		void BuildDrawArguments();
		// Draws batches in buckets: runs of batches with one pipeline state, vertex arena and cascade share one state (the
		// geometry pool's buffers) and one indirect call (or a direct draw per batch). `firstArgument` is the first batch's
		// entry in the argument buffer. `prepareState` completes a bucket's state (its framebuffer), `afterState` follows it
		// (push constants).
		void DrawBuckets(nvrhi::ICommandList* commandList, nvrhi::GraphicsState& state, std::span<const SceneDrawBatch> batches, uint32_t firstArgument,
			const std::function<PipelineKey(const SceneDrawBatch&)>& getKey, const std::function<void(const SceneDrawBatch&, nvrhi::GraphicsState&)>& prepareState,
			const std::function<void(const SceneDrawBatch&)>& afterState);
		void BuildLightClusters(nvrhi::ICommandList* commandList);

		// Decals (SceneRendererDecals.cpp), both draw paths alike. CollectDecals takes the render scene's decal records in the
		// view frustum and within their fade distance and requests their materials (after the view's culling marked its own, before
		// ResolveAssets); FinishDecals keeps those whose materials the scene's GPU copy holds complete (IsMaterialComplete), in
		// drawing order, camera-relative, with their view-space bounds, and decides m_DecalsFrame (FrameConstants::LightCounts.z).
		void CollectDecals(const RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum);
		void FinishDecals(const RenderScene& renderScene, const SceneCamera& camera, RenderData::FrameConstants& frame);
		// Lists the decals of each light cluster (Scene/DecalClusters.comp); frames with decals only.
		void BuildDecalClusters(nvrhi::ICommandList* commandList);

		// The GPU-driven path (SceneRendererGPUDriven.cpp; SceneRendererSpecification::GPUDriven).
		enum class GPUIndirectPath : uint8_t
		{
			Count = 0, // drawIndexedIndirectCount per bucket
			NoCount,   // drawIndexedIndirect over a bucket's draw slots
			PerDraw    // drawIndexedIndirect per draw slot
		};
		// How the frame's GPU draws are issued, for buckets of `argumentsPerBucket` draw slots: a count the GPU writes only while
		// no bucket can hold more draws than one call may issue.
		GPUIndirectPath GetGPUIndirectPath(uint32_t argumentsPerBucket) const;
		GPUIndirectPath GetGPUIndirectPath() const { return GetGPUIndirectPath(m_CullConstants.ArgumentsPerBucket); }
		// The most draws one indirect call issues (SceneRendererSpecification::MaxDrawsPerIndirectCall and the device).
		uint32_t GetMaxDrawsPerIndirectCall() const;
		// The culling pipelines and the buffers of fixed size; leaves the path unavailable (logged) when they fail.
		void CreateCullResources(PipelineRequests& pipelines);
		// Once the pipelines are there: gives the path up where the device failed to create something of it.
		void FinishCullResources();
		// Lets go of everything CreateCullResources made (the path is unavailable then).
		void ReleaseCullResources();
		// The frame's culling inputs: the mesh and material tables, the buckets the frame can have and their draw slots, and
		// the constants (after the extraction resolved the frame's assets and the cascades).
		void PrepareGPUCulling(const RenderScene& renderScene, const SceneCamera& camera);
		// The camera's view without its translation: what scene shaders transform camera-relative positions with.
		static glm::mat4 GetRelativeView(const SceneCamera& camera);
		// A jitter in pixels (+y down) as the offset in clip space (+y up) at the viewport's size.
		glm::vec2 GetJitterClip(const glm::vec2& jitter) const;
		// Planar reflections (SceneRendererPlanarReflections.cpp). A mirrored view: a renderer that keeps the plane it drew latest.
		struct PlanarView
		{
			Scope<SceneRenderer> Renderer;
			entt::entity Entity = entt::null;
			uint64_t DrawnRender = 0; // This renderer's GetRenderCount after the latest frame it was drawn for
			uint64_t MadeRender = 0;  // And after the frame that made its targets for its first picture, which the next frame draws
			float Weight = 1.0f;      // The part of the plane's Fade that goes by time
			PlanarReflectionOrder::Plane Plane; // Where the plane was in that frame
			// PlanarReflection::Blurred and Nearness, and the binding set that writes each of their levels, with what the first reads.
			nvrhi::TextureHandle Blurred;
			nvrhi::TextureHandle Nearness;
			std::vector<nvrhi::BindingSetHandle> LevelSets;
			std::array<nvrhi::ITexture*, 4> LevelsBound = {};
		};
		// One whose planes have gone, until the GPU has finished with it: destroying a renderer waits for the device otherwise.
		struct RetiredPlanarView
		{
			Scope<SceneRenderer> Renderer;
			nvrhi::EventQueryHandle Done;
		};
		// The global illumination field of the view a mirrored view belongs to: what the previous frame of that view shaded with.
		struct LentField
		{
			RenderData::GIFieldConstants Constants; // Relative to Camera
			glm::dvec3 Camera = glm::dvec3(0.0);
			std::array<nvrhi::ITexture*, 12> Textures = {}; // GetBoundGITextures
			float Intensity = 1.0f;
		};
		// What the view a mirrored view belongs to lends it for a frame.
		struct LentView
		{
			// The frame is a mirrored view's: its GPU time is the planar reflections'.
			bool Mirrored = false;
			std::optional<LentField> Field;
			// The computed sky of its previous frame (EnvironmentMaps): never written by the borrower (BorrowEnvironment).
			Ref<const EnvironmentMaps> Environment;
			// Where temporal anti-aliasing resolves the view's frame: its offset of the sequence, in the borrower's own texels.
			bool Temporal = false;
			glm::vec2 Jitter = glm::vec2(0.0f);
			uint32_t MaterialForms = 0; // The view's (SceneRenderer::ChooseMaterialForms), whose pipelines it had prepared for its mirrors
			// Its frame has motion vectors, and so has the borrower's: against the view's previous frame, whose instances and joints the
			// view still holds, and the borrower's own previous camera. MotionHistory: both are of the frame before this one.
			bool Motion = false;
			bool MotionHistory = false;
			nvrhi::IBuffer* PreviousInstances = nullptr;
			nvrhi::IBuffer* PreviousPalette = nullptr;
		};
		// What RenderPlanarReflections works with, kept so that frames allocate nothing.
		struct PlanarCandidate
		{
			const PlanarReflectionComponent* Component = nullptr;
			bool Whole = false; // The screen's edges cut nothing off it (PlanarReflectionOrder::Visibility::Whole)
		};
		struct PlanarScratch
		{
			std::vector<PlanarCandidate> Candidates; // Beside m_PlanarReflections
			std::vector<PlanarReflectionOrder::Rank> Ranks;
			std::vector<uint32_t> Ranked; // The entries of m_PlanarReflections the ranks belong to
			std::vector<uint32_t> Selected;
			std::vector<entt::entity> Shown;
		};
		// Draws the scene's planes that show into pictures of their own, in command lists that execute before this frame's.
		void RenderPlanarReflections(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options, bool cameraCut);
		void DrawPlanarReflections(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options, bool cameraCut);
		// Fills m_PlanarReflections and the scratch's candidates and ranks with the scene's active planes as this frame's camera sees
		// them; false when the scene has none, active or not.
		bool GatherPlanarReflections(Scene& scene, const SceneCamera& camera, bool supported);
		// One plane's view at the frame's camera; fills the reflection's camera, size and textures. False when its renderer drew nothing.
		bool RenderPlanarView(PlanarView& planarView, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options,
			const PlanarReflectionComponent& component, const LentView& lent, PlanarReflection& reflection);
		// Makes the buffer of the frame's planes, which the screen-space traces name too, planes or not: it stays with the renderer.
		bool EnsurePlanarSurfaceBuffer();
		// Has the targets made that hold a drawn picture's blurred levels, and what writes them. False, reported, without them.
		bool EnsurePictureLevels(PlanarView& planarView, const PlanarReflection& reflection);
		// Has renderers for `count` planes made (one a frame) and their pipelines compiled; true once planes can be drawn.
		// `decals`: the scene has some.
		bool EnsurePlanarViews(uint32_t count, bool decals);
		// Whether a view can draw in this frame: it has targets, and not only just for its first picture.
		bool CanDrawPlanarView(const PlanarView& view) const;
		// Has what a mirrored view draws with where this renderer draws with `key` compiled; true once it is there.
		bool PrepareMirroredPipeline(const PipelineKey& key);
		// The view of a plane, or one no plane of `shown` holds, of `size` texels if one is; null while every view is taken.
		PlanarView* AssignPlanarView(entt::entity entity, const glm::uvec2& size, std::span<const entt::entity> shown);
		void RetirePlanarViews(size_t kept = 0);
		void ReleaseRetiredPlanarViews();
		static bool IsMirroredPass(Pass pass);
		// The key a mirrored view draws with where this renderer draws with `key`.
		static PipelineKey GetMirroredKey(const PipelineKey& key);
		// The field to lend (none without global illumination, and until a frame of it is complete), and the constants of a lent one
		// relative to a camera of this renderer's own.
		std::optional<LentField> GetLentField() const;
		static RenderData::GIFieldConstants MoveField(const LentField& field, const glm::dvec3& camera);
		LentView GetLentView() const;
		// Takes the lent environment when it is of the sky's kind. Without one a renderer that had borrowed lets go of it, so that
		// what it computes next goes into maps of its own.
		bool BorrowEnvironment(bool atmosphere);
		// The frame's clip plane from the options, relative to the camera (m_ClipPlane). False, reported, for one without a
		// direction and on a device without clip distances.
		bool SetClipPlane(const SceneCamera& camera, const std::optional<SceneClipPlane>& plane);
		// What the view culls with: the camera's frustum, starting at the frame's clip plane where it has one (a little before it:
		// c_ClipCullMargin), in the world and relative to the camera.
		Frustum GetCullFrustum(const SceneCamera& camera) const;
		Frustum GetRelativeCullFrustum(const SceneCamera& camera) const;
		nvrhi::IShader* GetClippedVertexShader(bool skinned, bool velocity);
		// Sizes the culling buffers for the frame; `outRecreated` when one was replaced (the binding sets follow).
		bool EnsureCullBuffers(bool& outRecreated);
		bool CreateCullBindingSet();
		// Uploads the tables and constants that changed, and the geometry pool's tables (none on a frame without proxies).
		bool UploadCullTables(nvrhi::ICommandList* commandList);
		// Counts, builds the draws and writes the draw list (Scene/Cull.comp, CullBuild.comp) of the cascades and of the view's
		// first phase (all of the view without occlusion culling). A frame without proxies (m_GPUCullFrame) records no pass: it
		// clears the results the frame still reads.
		void RunGPUCulling(nvrhi::ICommandList* commandList, bool shadows);
		// The GPU-driven path's point and spot lights: culls the scene's light records into the light buffer (every light in
		// view, in record order) and its count (Scene/LightCull.comp, LightCompact.comp), before the light clusters.
		void CreateLightCullResources(PipelineRequests& pipelines);
		bool EnsureLightCullBindingSets();
		void RunGPULightCulling(nvrhi::ICommandList* commandList, const SceneCamera& camera);
		// Writes what changed of the light records' shadow slots (the frame's shadowed lights) into their table.
		void UploadLightShadowSlots(nvrhi::ICommandList* commandList);
		// After the first phase's prepass: the depth pyramid, the view's second phase (what the first did not draw that is
		// visible against it) and its prepass draws; then copies the counters for the statistics.
		void RunOcclusionPhase(nvrhi::ICommandList* commandList);
		// The counters' (and the feedback's) copy into the frame's readback.
		void RecordCullReadback(nvrhi::ICommandList* commandList);
		// Makes each culling pass see the previous one's writes.
		void CullBarrier(nvrhi::ICommandList* commandList);
		// Sizes the visibility buffer for the proxies; a new one starts without history.
		bool EnsureVisibilityBuffer(bool& outRecreated);
		bool EnsureLODFadeBuffer(bool& outRecreated);
		// After the command list with the culling was executed: the counters' copy is under way.
		void SubmitCullReadback();
		// The view's dense buckets [first, end) in the pass.
		void DrawGPUView(nvrhi::ICommandList* commandList, Pass pass, uint32_t firstDense, uint32_t endDense);
		// Whether the frame's view is occlusion culled (SceneRendererSpecification::OcclusionCulling, with a depth pyramid).
		bool IsOcclusionCulled() const;
		bool CreateDepthPyramid();
		// The cascades' draws: the first phase, and with occlusion culling the cascades' pyramids, second phase and its draws.
		void DrawGPUShadows(nvrhi::ICommandList* commandList);
		// The cascades' dense buckets [first, end).
		void DrawGPUShadowBuckets(nvrhi::ICommandList* commandList, uint32_t firstDense, uint32_t endDense);
		// Creates the cascades' depth pyramids once the shadow map exists (GPU-driven renderers); false when that failed.
		bool EnsureShadowPyramid();
		void RunShadowOcclusionPhase(nvrhi::ICommandList* commandList);
		// Whether the frame culls its cascades by occlusion, once the ones it keeps are known (m_CachedCascadeMask) and before its
		// culling's constants are uploaded: a frame that keeps them all does not, and is no look.
		void SettleShadowOcclusion();
		// The cascades the frame keeps from the previous one (SceneRendererSpecification::CacheShadowCascades), after the frame's
		// uploads; the cache holds nothing until CommitShadowCache, once the frame's command list was executed.
		uint32_t PrepareShadowCache(const RenderScene& renderScene, const SceneCamera& camera);
		void CommitShadowCache();
		// The cascades (a bit each) a world-space box reaches, as GPU culling places casters in them, with a margin.
		uint32_t GetCascadesReached(const AABB& worldBounds, const glm::vec3& cameraPosition) const;
		// The indirect draws of a dense bucket, as GetGPUIndirectPath says: its `slots` (without a GPU-written count), or as many
		// as the GPU counted.
		void DrawGPUBucket(nvrhi::ICommandList* commandList, uint32_t dense, uint32_t slots);
		// The draw slots of a bucket (m_CullViewSlots, m_CullShadowSlots).
		uint32_t GetBucketSlots(uint32_t bucket) const;
		// Whether the frame draws the mesh slot in its view (requested at Normal or High priority), or casts shadows with it.
		bool IsMeshInView(uint32_t slot) const;
		bool IsMeshCaster(uint32_t slot) const;
		// Reads the culling counters of completed frames into m_GPUStats (with `wait`, the latest frame's), and their visibility
		// feedback into m_Feedback.
		void ResolveCullCounters(bool wait);
		void CreateOverlayResources();
		static bool HasOverlays(const SceneRenderOptions& options);
		// Draws the selection mask (m_SelectionBatches) of a frame with temporal anti-aliasing; false (reported) when its target
		// cannot be created.
		bool DrawSelectionMask(nvrhi::ICommandList* commandList);
		// Draws the overlays into the output texture (which must hold the finished image); false when GPU resources failed.
		bool RenderOverlays(nvrhi::ICommandList* commandList, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, bool drawText,
			bool drawOverlayPasses);
		// Ray tracing (SceneRendererRayTracing.cpp). Whether anything in the frame traces, and how far and how finely: what traces adds
		// what it needs here.
		std::optional<RaySceneSettings> GetRayTracingSettings(const SceneRenderOptions& options) const;
		// Every mesh in reach was met, as of the latest frame that traced (RayTracingScene::IsReady).
		bool IsRaySceneReady() const;
		// Records the scene as rays meet it, after the frame's uploads and before its passes, when something asked for it
		// (m_RayTracingFrame), and the caller's queries; lets go of all of it otherwise.
		void PrepareRayTracing(const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options, nvrhi::ICommandList* commandList,
			GPUPassTimer& gpuTimer);
		bool TraceRayQueries(nvrhi::ICommandList* commandList, std::span<const RenderData::RayQueryInput> queries, GPUPassTimer& gpuTimer);
		void ReleaseRayTracing();
		// The path-traced view (SceneRendererPathTracing.cpp). What it needs of the ray tracing scene; empty when the frame does not
		// ask for it.
		static std::optional<RaySceneSettings> GetPathTracingScene(const SceneRenderOptions& options);
		// Traces the frame's samples and writes the picture over the HDR image, after everything that draws into it; false when the
		// frame shows the normal picture (not asked, not ready yet, or failed, which is reported). Lets go of everything when the
		// frame does not ask.
		bool RenderPathTracing(nvrhi::ICommandList* commandList, const RenderScene& renderScene, const SceneCamera& camera, const SceneRenderOptions& options,
			const RenderData::FrameConstants& frame, const PostProcessComponent& postProcess, GPUPassTimer& gpuTimer);
		bool EnsurePathTracingResources(std::string& outError);
		// Lists the lights paths meet for the shader when the scene's lights changed, and what else the pipeline that traces is bound to.
		bool UpdatePathLamps(nvrhi::ICommandList* commandList, const RenderScene& renderScene, std::string& outError);
		bool EnsurePathTraceSet(std::string& outError);
		void CountPathTracingGaps(const RenderScene& renderScene);
		void ReleasePathTracing(std::vector<nvrhi::ResourceHandle>& released);
		// Prepares the effect passes of the frame (SceneEffect.h); true when one of them records work.
		bool PrepareEffectPasses(Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, const RenderData::FrameConstants& frame,
			nvrhi::ICommandList* commandList, GPUPassTimer& gpuTimer);
		// Prepare of every overlay pass (SceneOverlayRegistry); whether any draws.
		bool PrepareOverlayPasses(Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, nvrhi::ICommandList* commandList,
			GPUPassTimer& gpuTimer);
		void DrawDebugLines(nvrhi::ICommandList* commandList, DebugDrawDepth depth, uint32_t firstVertex, uint32_t vertexCount);
		// The same for DebugDraw's triangles (the same buffer and shaders, filled).
		void DrawDebugTriangles(nvrhi::ICommandList* commandList, DebugDrawDepth depth, uint32_t firstVertex, uint32_t vertexCount);
		// The motion debug view (SceneRenderOptions::ShowMotionVectors) into the output texture; false when GPU resources failed.
		bool DrawMotionView(nvrhi::ICommandList* commandList, const nvrhi::Viewport& viewport);
		// The shadows debug view (SceneRenderOptions::ShowShadowView, SceneRendererShadowView.cpp): counts the frame's pixels
		// (Debug/ShadowViewStats.comp, read back through m_ShadowViewReadbacks) and draws the view into the output texture;
		// false when GPU resources failed (reported).
		bool DrawShadowView(nvrhi::ICommandList* commandList, const SceneRenderOptions& options, const nvrhi::Viewport& viewport);
		// The wireframe and culled debug views (SceneRenderOptions::ShowWireframe and ShowCulled, SceneRendererGeometryViews.cpp)
		// into the output texture, with the overlays' frame constants; false when the view could not be drawn (reported). The
		// wireframe replays the frame's draws (the GPU-driven path's buckets or the CPU's batches, then the transparent ones)
		// with Pass::Wireframe; the culled view draws a box per entry of the frame's culled list (Overlay/CulledView.vert).
		bool DrawWireframeView(nvrhi::ICommandList* commandList, const SceneRenderOptions& options);
		bool DrawCulledView(nvrhi::ICommandList* commandList, const SceneRenderOptions& options);
		// The buffers the GPU's culling records the culled view's proxies into (m_CulledViewArguments, m_CulledViewList), sized
		// for the frame's proxies while the view shows and to one entry otherwise (the cull layout binds them every frame).
		bool EnsureCulledViewBuffers(bool& outRecreated);
		// After the executed command list of a frame that recorded the view's counts: the copy is pending.
		void SubmitShadowViewReadback();
		// The sun's screen-space shadow mask (SceneRendererScreenShadows.cpp): its targets (RG8, the viewport's size, made by the
		// first frame with a shadowed sun, released with the render targets), pipelines and binding sets; false when they cannot
		// be made (the frame renders without the sun's shadows, reported). RenderScreenShadows records the evaluation and the
		// two blur passes after the depth prepass.
		bool EnsureScreenShadowResources();
		void RenderScreenShadows(nvrhi::ICommandList* commandList, const RenderData::FrameConstants& frame);
		void ReleaseScreenShadowTargets(std::vector<nvrhi::ResourceHandle>& released);
		// What the scene binding sets name at SRV 28: the mask, or white (visibility 1) without one.
		nvrhi::ITexture* GetBoundScreenShadows() const;
		// The tints of SceneRenderOptions::EntityTints (StatusTint.frag); false when GPU resources failed.
		bool DrawEntityTints(nvrhi::ICommandList* commandList, Scene& scene, std::span<const SceneEntityTint> tints, const nvrhi::Viewport& viewport);

		// Lighting debug views (SceneRenderOptions::LightingView; SceneRendererLightingView.cpp).
		// Whether a view's values are not light (AmbientOcclusion, Albedo): written unexposed, the pre-exposure held.
		static bool IsLightingValueView(SceneLightingView view);
		// Follows a change of the view between frames, before the frame's pre-exposure is chosen: the temporal history starts
		// again and the statistics of the earlier view are dropped; entering or leaving a value view starts a new epoch of the
		// exposure's readbacks (none recorded around the switch is followed), and leaving one jumps the exposure's adaptation.
		void BeginLightingViewFrame(SceneLightingView view);
		// The view's statistics pass (Effects/LightingViewStats.comp) into the next readback, and for the views of values and
		// luminance the overlay over the output (Overlay/LightingView.frag); false when GPU resources failed (reported).
		bool RecordLightingView(nvrhi::ICommandList* commandList, const SceneRenderOptions& options, const RenderData::FrameConstants& frame,
			const nvrhi::Viewport& viewport);
		// After the executed command list of a frame that recorded the statistics' copy: the copy is pending.
		void SubmitLightingViewReadback();
		// Turns the newest completed readback of the current view into m_LightingViewStats (with `wait`, waits for the pending
		// ones first).
		void ResolveLightingViewStats(bool wait);
		// The statistics buffer, its readbacks and the binding sets naming the targets (the pipelines stay), released with the
		// targets.
		void ReleaseLightingViewResources(std::vector<nvrhi::ResourceHandle>& released);

		// Global illumination (SceneRendererGlobalIllumination.cpp). Its resources for a layout: the voxel clipmap, every level's
		// textures, the voxelizer's buffers, pipelines and binding sets; false (reported) when they cannot be made: the frame runs
		// without GI.
		struct GlobalIlluminationResources;
		bool EnsureGlobalIlluminationResources(const GlobalIlluminationLayout& layout);
		bool HasGlobalIlluminationResources(const GlobalIlluminationLayout& layout) const;
		// The layout of the quality's level (High's where that is Off: the views), marched where the graphics card traces no rays.
		std::optional<GlobalIlluminationLayout> MakeGlobalIlluminationLayout() const;
		// Of PreparePipelines: every pass's, the rays' too where the layout has them.
		void AddGlobalIlluminationPipelines(PipelineRequests& pipelines) const;
		// Hands every GI resource to `released` (the scene binding sets then bind the dummies again): a frame that does not want
		// GI, a new quality, the render targets.
		void ReleaseGlobalIllumination(std::vector<nvrhi::ResourceHandle>& released);
		// The frame's voxelization on the CPU (VoxelClipmap::BuildFrame, in Render.Extract) and the GI's constants.
		void PrepareGlobalIllumination(const RenderScene& renderScene, const Ref<AssetManagerBase>& assets, const SceneCamera& camera, const SceneRenderOptions& options);
		// GlobalIlluminationSettled under re-injection, once the frame's sun and sky are known: not until GISettleFrames frames
		// after the light's inputs or the bounce's source last changed.
		void SettleGlobalIllumination(const RenderData::FrameConstants& frame);
		// What changes the light rays meet and the voxels do not hold: lights, and the poses of skinned meshes, those that reach
		// the probe field from `fieldMinimum` on.
		void FollowGlobalIlluminationRayLight(const RenderScene& renderScene, const glm::dvec3& fieldMinimum);
		// The GI's passes (GPU.RadianceCascades): the frame's voxelization batches, then the counters' copy. False (reported) when
		// its resources could not be made or brought up to date: the frame's voxels were not written.
		bool RecordGlobalIllumination(nvrhi::ICommandList* commandList);
		// The voxels view over the output (GI/VoxelView.frag, in GPU.Overlays); false when GPU resources failed (reported).
		bool DrawVoxelView(nvrhi::ICommandList* commandList, const SceneRenderOptions& options, const nvrhi::Viewport& viewport);
		// The probes view over the output (GI/ProbeView.frag, in GPU.Overlays); false when GPU resources failed (reported).
		bool DrawProbeView(nvrhi::ICommandList* commandList, const nvrhi::Viewport& viewport);
		// The GI's light (GPU.RadianceCascades after the voxelization): injection, probes, cascades, the field. False (reported) when
		// its pipelines or bindings could not be made.
		bool RecordGlobalIlluminationLight(nvrhi::ICommandList* commandList);
		// The binding sets and pipelines of the rays against the scene's triangles (a layout with GlobalIlluminationLayout::Rays): made
		// when they are not there, and again c_RayTracingPauseFrames frames after they could not be.
		void BindGlobalIlluminationRays();
		bool MakeGlobalIlluminationRaySets();
		void SubmitGlobalIlluminationReadback();
		void ResolveGlobalIlluminationCounters(bool wait);
		// What the scene binding sets bind at SRV 35, 37, 38-40, 54, 55 and 61-65: the field's harmonics, cascade 0's validity, voxel
		// levels 0-2's material, the probes' depth moments, the field's ambient cubes, the near probes' harmonics, ambient cubes,
		// validity and depth moments and cascade 0's bounds for the never-black floor once made, else the black (or zero) 3D
		// textures.
		std::array<nvrhi::ITexture*, 12> GetBoundGITextures() const;
	private:
		SceneRendererSpecification m_Specification;
		nvrhi::IDevice* m_Device = nullptr;
		nvrhi::CommandListHandle m_CommandList;
		glm::uvec2 m_ViewportSize = { 0, 0 };
		LODCriteria m_LODCriteria; // The frame's (GetLODCriteria, set as it starts)
		// Level-of-detail cross-fades: the frame's number (LODSelection::UpdateLODFade), which skips one at camera cuts and
		// scene changes so that they start without history, and the CPU path's state per instance (the GPU-driven path's are
		// m_LODFadeBuffer).
		uint32_t m_LODFadeFrame = 0;
		std::vector<RenderData::LODFadeState> m_LODFades;
		bool m_TargetsValid = false;
		bool m_HasRenderedFrame = false; // Since the render targets were (re)created
		// The camera of the previous frame, to tell the texture streamer when the view jumped (a camera cut).
		bool m_HasPreviousCamera = false;
		glm::vec3 m_PreviousCameraPosition = glm::vec3(0.0f);
		glm::vec3 m_PreviousCameraForward = glm::vec3(0.0f, 0.0f, -1.0f);
		ErrorThrottle m_Errors; // Rendering failures, logged once until a frame renders successfully again
		bool m_WarnedLightOverflow = false;
		SceneRendererStats m_Stats;
		SceneRendererGPUStats m_GPUStats;
		// The GPU passes this renderer timed in its latest frames (one record per GPUProfiler frame slot), newest at
		// m_GPURecordIndex, read once their timestamps are written (ResolveGPUStats).
		static constexpr uint32_t c_GPURecordCount = 6;
		std::array<GPUTimerRecord, c_GPURecordCount> m_GPURecords;
		uint32_t m_GPURecordIndex = 0;
		uint64_t m_ResolvedGPURecord = 0; // The slot of the record m_GPUStats came from
		std::vector<GPUStageTime> m_GPUStageScratch;

		nvrhi::ShaderHandle m_MeshVertexShader;
		nvrhi::ShaderHandle m_SkinnedMeshVertexShader;
		nvrhi::ShaderHandle m_SkinnedShadowVertexShader;
		nvrhi::ShaderHandle m_PrepassPixelShader;
		nvrhi::ShaderHandle m_ForwardPixelShader;
		nvrhi::ShaderHandle m_ForwardTransparentPixelShader;
		nvrhi::ShaderHandle m_GlassPixelShader; // With or without entity ids, as the renderer writes them
		// The same three with global illumination's field (PipelineKey::Field).
		nvrhi::ShaderHandle m_ForwardFieldPixelShader;
		nvrhi::ShaderHandle m_ForwardTransparentFieldPixelShader;
		nvrhi::ShaderHandle m_GlassFieldPixelShader;
		// The forward shaders' forms that shade rect lights (ST_AREA_LIGHTS: Include/AreaLights.slang), for frames whose scene has
		// a rect light (m_AreaLightsFrame); the others leave them out, so that frames without them pay nothing. The Field forms
		// also read global illumination's field (PipelineKey::AreaLights and PipelineKey::Field).
		nvrhi::ShaderHandle m_ForwardAreaPixelShader;
		nvrhi::ShaderHandle m_ForwardTransparentAreaPixelShader;
		nvrhi::ShaderHandle m_GlassAreaPixelShader;
		nvrhi::ShaderHandle m_GlassVelocityAreaPixelShader;
		nvrhi::ShaderHandle m_ForwardAreaFieldPixelShader;
		nvrhi::ShaderHandle m_ForwardTransparentAreaFieldPixelShader;
		nvrhi::ShaderHandle m_GlassAreaFieldPixelShader;
		nvrhi::ShaderHandle m_GlassVelocityAreaFieldPixelShader;
		// The Field forms' near twins (PipelineKey::NearProbes): the same eight with the near probes' gather. The velocity glass
		// forms are made with the other velocity shaders.
		nvrhi::ShaderHandle m_ForwardFieldNearPixelShader;
		nvrhi::ShaderHandle m_ForwardTransparentFieldNearPixelShader;
		nvrhi::ShaderHandle m_GlassFieldNearPixelShader;
		nvrhi::ShaderHandle m_ForwardAreaFieldNearPixelShader;
		nvrhi::ShaderHandle m_ForwardTransparentAreaFieldNearPixelShader;
		nvrhi::ShaderHandle m_GlassAreaFieldNearPixelShader;
		nvrhi::ShaderHandle m_GlassVelocityFieldNearPixelShader;
		nvrhi::ShaderHandle m_GlassVelocityAreaFieldNearPixelShader;
		bool m_AreaLightsFrame = false;
		// The six opaque forms' decal twins (ST_DECALS; PipelineKey::Decals), by the forward forms' order: plain, field, field
		// with the near probes, then the same three with rect lights.
		nvrhi::ShaderHandle m_ForwardDecalsPixelShader;
		nvrhi::ShaderHandle m_ForwardFieldDecalsPixelShader;
		nvrhi::ShaderHandle m_ForwardFieldNearDecalsPixelShader;
		nvrhi::ShaderHandle m_ForwardAreaDecalsPixelShader;
		nvrhi::ShaderHandle m_ForwardAreaFieldDecalsPixelShader;
		nvrhi::ShaderHandle m_ForwardAreaFieldNearDecalsPixelShader;
		nvrhi::ShaderHandle m_FullscreenVertexShader;
		nvrhi::ShaderHandle m_TonemapPixelShader;
		nvrhi::ShaderHandle m_SkyboxPixelShader;
		nvrhi::ShaderHandle m_AtmosphereSkyboxPixelShader;
		// By SceneVertexLayout: each scene vertex shader's attributes (SceneVertexLayouts.h), chosen by GetScenePipeline
		// from the pipeline's vertex shader.
		std::array<nvrhi::InputLayoutHandle, c_SceneVertexLayoutCount> m_SceneInputLayouts;
		nvrhi::GraphicsPipelineHandle m_SkyboxPipeline;
		nvrhi::GraphicsPipelineHandle m_AtmosphereSkyboxPipeline;

		// Image-based lighting
		Ref<const EnvironmentMaps> m_Environment; // Null without an environment; a map's is shared (FindSharedEnvironment)
		Ref<TextureHold> m_EnvironmentHold; // While the environment map's environment is still to be computed (HoldEnvironmentMap)
		// The environment's maps referenced by m_SceneBindingSet: the scene sets are made again when any of them changes.
		nvrhi::ITexture* m_BoundEnvironmentCube = nullptr;
		nvrhi::ITexture* m_BoundIrradiance = nullptr;
		nvrhi::ITexture* m_BoundPrefiltered = nullptr;
		Scope<AtmosphereState> m_Atmosphere; // While the sky is the atmosphere
		bool m_AtmosphereFrame = false;      // The frame's sky is the atmosphere
		float m_AtmosphereSunIlluminance = 0.0f; // Its sun's illuminance above it: the largest component of the light's color times intensity
		nvrhi::ITexture* m_BoundSkyView = nullptr; // The sky-view table (or a black texture) referenced by m_SceneBindingSet
		float m_AerialScale = 0.0f;    // The sky's AerialPerspectiveScale in atmosphere frames (UpdateEnvironment), 0 when off
		bool m_AerialFrame = false;    // The frame draws aerial perspective (SetAerialPerspective)
		float m_AerialDistance = 0.0f; // Its volume's far distance in meters
		nvrhi::BufferHandle m_NoAtmosphereConstants; // GetAirBindings' in frames without the haze
		nvrhi::ITexture* m_BoundAerialVolume = nullptr; // Aerial perspective's volume (or the black one) referenced by m_SceneBindingSet
		nvrhi::ITexture* m_BoundReflectionProbes = nullptr; // The probes' cube array (or the black one) referenced by m_SceneBindingSet
		nvrhi::BindingLayoutHandle m_IBLBindingLayout;
		nvrhi::ComputePipelineHandle m_EquirectToCubePipeline;
		nvrhi::BindingLayoutHandle m_ProceduralSkyBindingLayout;
		nvrhi::ComputePipelineHandle m_ProceduralSkyPipeline;
		nvrhi::ComputePipelineHandle m_CubeDownsamplePipeline;
		nvrhi::ComputePipelineHandle m_IrradiancePipeline;
		nvrhi::ComputePipelineHandle m_PrefilterPipeline;
		nvrhi::ComputePipelineHandle m_BRDFLutPipeline; // Until FillIBLResources ran it
		nvrhi::TextureHandle m_BRDFLut;
		nvrhi::SamplerHandle m_LinearClampSampler;
		nvrhi::SamplerHandle m_EquirectSampler;

		// Directional light and shadows
		ShadowLight m_ShadowLight;
		// Color of the directional light the scene is lit by (the procedural sun's tint; the atmosphere's sun color)
		glm::vec3 m_SunColor = glm::vec3(1.0f);
		// The frame's procedural sky's horizon radiance (its HorizonColor times its intensity), which lights height fog; unset
		// when no procedural sky lights the scene (UpdateEnvironment).
		std::optional<glm::vec3> m_SkyHorizon;
		ShadowMapTextures m_ShadowMaps;        // Depth arrays, one layer per cascade (created on first use, together)
		uint32_t m_ShadowMapLayers = 0;        // Their layers (the cascades they were made for)
		uint32_t m_ShadowMapNearLayers = 0;    // Of those, the first texture's (ShadowCascades::GetNearMapLayers)
		nvrhi::TextureHandle m_DummyShadowMap; // Bound while no shadows are rendered
		std::array<nvrhi::ITexture*, ShadowCascades::c_MapTextures> m_BoundShadowMaps = {};
		// The cascades' depth ranges (R32_UINT, a layer per cascade, RenderData::c_ShadowRangeLevels levels; made and released
		// with the shadow maps, built for the layers a frame draws: they belong to the cascade cache), a binding set of the first
		// level per depth texture (its layers, into their cascades' ranges) and one per level after it (every layer), the pipelines
		// that build them, and what the scene binding sets name (a dummy without shadows).
		nvrhi::TextureHandle m_ShadowRanges;
		std::array<nvrhi::BindingSetHandle, ShadowCascades::c_MapTextures> m_ShadowRangeMapSets;
		std::vector<nvrhi::BindingSetHandle> m_ShadowRangeSets;
		nvrhi::BindingLayoutHandle m_ShadowRangeLayout;
		nvrhi::ComputePipelineHandle m_ShadowRangePipeline;
		nvrhi::ComputePipelineHandle m_ShadowRangeDownsamplePipeline;
		nvrhi::TextureHandle m_DummyShadowRanges;
		nvrhi::ITexture* m_BoundShadowRanges = nullptr;
		// The sun's screen-space shadow mask (EnsureScreenShadowResources): targets A (the result) and B, their framebuffers, the
		// evaluation's, the contact shadows' and the blur's pipelines and binding sets (the evaluation's names the shadow map and
		// ranges it was made with; the contact shadows' read B; the blur's read A, then B), and the texture the scene binding
		// sets name at SRV 28.
		std::array<nvrhi::TextureHandle, 2> m_ScreenShadowTextures;
		std::array<nvrhi::FramebufferHandle, 2> m_ScreenShadowFramebuffers;
		nvrhi::BindingLayoutHandle m_ScreenShadowLayout;
		nvrhi::BindingLayoutHandle m_ScreenShadowBlurLayout;
		nvrhi::BindingLayoutHandle m_ContactShadowLayout;
		nvrhi::GraphicsPipelineHandle m_ScreenShadowPipeline;
		nvrhi::GraphicsPipelineHandle m_ScreenShadowBlurPipeline;
		nvrhi::GraphicsPipelineHandle m_ContactShadowPipeline;
		nvrhi::BindingSetHandle m_ScreenShadowSet;
		nvrhi::BindingSetHandle m_ContactShadowSet;
		std::array<nvrhi::BindingSetHandle, 2> m_ScreenShadowBlurSets;
		std::array<nvrhi::ITexture*, ShadowCascades::c_MapTextures> m_ScreenShadowBoundMaps = {};
		const nvrhi::ITexture* m_ScreenShadowBoundRanges = nullptr;
		nvrhi::ITexture* m_BoundScreenShadows = nullptr;
		std::vector<nvrhi::FramebufferHandle> m_ShadowFramebuffers;
		nvrhi::BufferHandle m_ShadowDrawListBuffer; // Instance indices of the shadow draws
		nvrhi::BindingSetHandle m_ShadowBindingSet; // Scene bindings with the shadow draw list
		nvrhi::BindingLayoutHandle m_ShadowPushLayout;
		nvrhi::BindingSetHandle m_ShadowPushBindingSet;
		nvrhi::SamplerHandle m_ShadowCompareSampler;
		nvrhi::ShaderHandle m_ShadowVertexShader;
		nvrhi::ShaderHandle m_ShadowMaskPixelShader;
		std::vector<SceneDrawBatch> m_ShadowBatches;
		// Texels each way of the sun's shadow cascades: what the quality's resolution resolves to at the viewport's rows and
		// within the limits (ResolveShadowMapSize; what SetQuality and resizes compare, so a failed allocation is not tried
		// again by every change), and what EnsureShadowMap made (the requested size, or less after a failed allocation),
		// which every reader of the size uses.
		uint32_t m_RequestedShadowMapSize = 2048;
		uint32_t m_ShadowMapSize = 2048;
		bool m_ShadowMapFallbackReported = false;
		bool m_LocalShadowAtlasFallbackReported = false;
		// Local light shadows (RendererQualitySettings::LocalShadowAtlasSize): the atlas and what hands out its tiles, the
		// shadowed lights of the frame (their shadow slots: the ranked ones, then those fading out), the views it draws with their casters and
		// batches, the shaders' data per slot, and how the views' content is followed (the render scene, the content they were
		// drawn with, the proxy log's version read, and the bounds of the proxies within their lights' ranges when they were
		// drawn, whose changes redraw what they reach; complete for views drawn in m_LocalShadowEpoch).
		ShadowAtlasAllocator m_LocalShadowAllocator;
		nvrhi::TextureHandle m_LocalShadowAtlas;
		nvrhi::FramebufferHandle m_LocalShadowFramebuffer;
		nvrhi::TextureHandle m_DummyLocalShadowAtlas; // Bound while there is no atlas
		nvrhi::ITexture* m_BoundLocalShadowAtlas = nullptr;
		bool m_LocalShadowAtlasCleared = false;
		nvrhi::BufferHandle m_LocalShadowBuffer;      // RenderData::LocalShadowData per slot
		// Per box-world material of the render scene's mirror (RenderSceneGPU::GetBoxWorldSlots) the camera's offset in its tiles
		// (RenderData::BoxWorldOffset), then per rippling one (GetRipples) MaterialRipples::c_RowCount rows, in rows of the scene
		// set's SRV 66: the renderer's own, as mirrors are shared by renderers with other cameras. What the frame worked out, and what
		// the buffer holds.
		nvrhi::BufferHandle m_MaterialViewBuffer;
		std::vector<glm::vec4> m_MaterialViewBuild;
		std::vector<glm::vec4> m_MaterialViewUploaded;
		nvrhi::BufferHandle m_ReflectionProbeBuffer;  // RenderData::ReflectionProbeBuffer
		nvrhi::BufferHandle m_RoomBuffer;             // RenderData::RoomBuffer
		RoomList m_Rooms;                             // The frame's
		// Reflection probes: the cube array and its slots (null without probes), the conversion's layout and pipeline (made with
		// the first probe), the holds that keep captures whole until converted (by capture), the frame's list and conversions,
		// and how many probes the latest upload listed. Gathers are counted on their own: a frame that fails after its gather
		// does not advance m_RenderCount, and the next gather must not see the slots that one marked as its own.
		std::optional<ReflectionProbeState> m_ReflectionProbes;
		uint64_t m_ReflectionProbeGathers = 0;
		nvrhi::BindingLayoutHandle m_ProbeIrradianceLayout;
		nvrhi::ComputePipelineHandle m_ProbeIrradiancePipeline;
		nvrhi::BindingLayoutHandle m_RoomLightLayout;
		nvrhi::ComputePipelineHandle m_RoomLightPipeline;
		// A hold lasts until the frame after the last one whose gathers waited for its capture (Renderer::GetFrameNumber): a
		// renderer drawing several views per frame (a probe bake's six) keeps what any of them waits for until the streamer's
		// next update, which runs between frames.
		struct ReflectionProbeHold
		{
			Ref<TextureHold> Hold;
			uint64_t Frame = 0;
		};
		std::unordered_map<AssetHandle, ReflectionProbeHold> m_ReflectionProbeHolds;
		std::unordered_set<AssetHandle> m_WarnedRoomLights; // The RoomLight assets that are none, each logged once
		std::vector<RenderData::ReflectionProbeData> m_ReflectionProbeList;
		std::vector<ReflectionProbeConversion> m_ReflectionProbeConversions;
		// The cubes at a new ReflectionProbeResolution while they are filled (null otherwise): made by the first gather with a
		// probe in view after the change, with m_ReflectionProbes' slots (a capture keeps its slot, so a conversion writes the
		// irradiance coefficients of the capture the old cubes show there), and taking over from m_ReflectionProbes, which shades
		// meanwhile, once every capture those show in the view is converted into them (GatherReflectionProbes). Captures dropped
		// to their tail must stream in whole again first, so releasing the old cubes at once would light the boxes with the sky.
		std::optional<ReflectionProbeState> m_ReflectionProbesNext;
		uint32_t m_UploadedReflectionProbes = 0;
		nvrhi::GraphicsPipelineHandle m_LocalShadowClearPipeline;
		nvrhi::ShaderHandle m_LocalShadowVertexShader;
		nvrhi::ShaderHandle m_SkinnedLocalShadowVertexShader;
		std::vector<LocalShadowLight> m_LocalShadowLights;
		std::vector<LocalShadowLight> m_LocalShadowScratch;
		std::vector<LocalShadowDrawView> m_LocalShadowViews;
		std::vector<LocalShadowCaster> m_LocalShadowCasters;
		std::vector<uint32_t> m_LocalShadowCandidates;
		std::vector<SceneDrawBatch> m_LocalShadowBatches;
		std::vector<RenderData::LocalShadowData> m_LocalShadowData;
		uint64_t m_LocalShadowSceneId = 0;
		std::optional<std::chrono::steady_clock::time_point> m_LastLocalShadowFadeTime; // The fades' clock (StepSeconds)
		LocalShadowContent m_LocalShadowContent;
		uint64_t m_LocalShadowProxyVersion = 0;
		uint64_t m_LocalShadowEpoch = 1;
		uint64_t m_LocalShadowDrawEpoch = 0; // The epoch of the frame's drawn views: 0 when their proxies could not all be followed
		std::unordered_map<uint32_t, AABB> m_LocalShadowBounds;
		std::vector<uint32_t> m_LocalShadowChanges;
		// Lights by (entity, type) key, sorted: what a ranking finds a light's state by. The change tracking's grid of lights:
		// (cell key, light) sorted by cell, the lights too large for it, and a stamp per light that keeps a query's lights unique.
		// The grid holds m_LocalShadowReach's boxes in cells of m_LocalShadowCellSize (TrackLocalShadowChanges alone writes
		// the three, together).
		std::vector<std::pair<uint64_t, uint32_t>> m_LocalShadowLightIndex;
		std::vector<LocalShadowReach> m_LocalShadowReach;
		std::vector<std::pair<uint64_t, uint32_t>> m_LocalShadowGrid;
		std::vector<uint32_t> m_LocalShadowLargeLights;
		std::vector<uint32_t> m_LocalShadowStamps;
		std::vector<uint32_t> m_LocalShadowQueried;
		uint32_t m_LocalShadowStamp = 0;
		float m_LocalShadowCellSize = 1.0f;
		// The CPU path's shadow slot plus one per light record (0: none), filled for the frame's lights and cleared after.
		std::vector<uint32_t> m_LocalShadowRecordSlots;
		// The tiles of views no receiver needs that the frame's shadow pass clears (ClearUnneededLocalShadowTiles).
		std::vector<ShadowAtlasTile> m_LocalShadowClears;
		// Rect lights' shadows. The atlas's depth ranges (u_LocalShadowRanges, scene SRV 58; the dummy, 1 x 1, while there are
		// none), their levels with a binding set each (the level below, or the atlas, as SRV and the level as UAV), the frame's
		// drawn rect light tiles (x, y, size, 0) and the buffer they are uploaded to, and the pipelines.
		nvrhi::TextureHandle m_LocalShadowRanges;
		nvrhi::TextureHandle m_DummyLocalShadowRanges;
		nvrhi::ITexture* m_BoundLocalShadowRanges = nullptr;
		uint32_t m_LocalShadowRangeLevels = 0;
		std::vector<nvrhi::BindingSetHandle> m_LocalShadowRangeSets;
		nvrhi::BindingLayoutHandle m_LocalShadowRangeLayout;
		nvrhi::ComputePipelineHandle m_LocalShadowRangePipeline;
		nvrhi::ComputePipelineHandle m_LocalShadowRangeDownsamplePipeline;
		nvrhi::BufferHandle m_LocalShadowRangeTileBuffer;
		uint32_t m_LocalShadowRangeTileCapacity = 0; // Its entries: as many tiles as the atlas holds at the least tile size
		std::vector<glm::uvec4> m_LocalShadowRangeTiles;
		bool m_LocalShadowRangesFresh = false; // Made since the last build: the views holding content need theirs too
		// The rect lights' back faces (EnsureLocalShadowBackAtlas; scene SRV 60, the dummy atlas while there is none) and the
		// framebuffer their views are drawn into.
		nvrhi::TextureHandle m_LocalShadowBackAtlas;
		nvrhi::FramebufferHandle m_LocalShadowBackFramebuffer;
		nvrhi::ITexture* m_BoundLocalShadowBackAtlas = nullptr;
		bool m_LocalShadowBackAtlasCleared = false;
		// The area shadow masks of the frame (AssignAreaShadowMasks): per masked light its parameters and its scissor on screen
		// (x, y, width, height in pixels).
		struct AreaShadowMask
		{
			RenderData::AreaShadowMaskParameters Parameters;
			glm::ivec4 Scissor = glm::ivec4(0);
		};
		std::vector<AreaShadowMask> m_AreaShadowMasks;
		// The soft point and spot lights' masks of the frame (AssignSoftShadowMasks), in layers after the rect lights', and the
		// candidates' slots it ranks (kept between frames: no allocation per frame).
		struct SoftShadowMask
		{
			RenderData::LocalShadowMaskParameters Parameters;
			glm::ivec4 Scissor = glm::ivec4(0);
		};
		std::vector<SoftShadowMask> m_SoftShadowMasks;
		std::vector<uint32_t> m_SoftShadowCandidates;
		// The masks (R8, a layer per masked light; scene SRV 59, the 1 x 1 dummy without them), a framebuffer per layer, two RG8
		// targets the evaluation and the horizontal blur write (the blur's taps read the first, the vertical pass the second into
		// a layer), the evaluation's layout, binding set and pipeline (the set names the atlas, the ranges and the local shadows'
		// buffer it was made with), the blur's sets and its two pipelines (into the RG8 target, into a layer).
		nvrhi::TextureHandle m_AreaShadowMaskArray;
		nvrhi::TextureHandle m_DummyAreaShadowMasks;
		nvrhi::ITexture* m_BoundAreaShadowMasks = nullptr;
		std::vector<nvrhi::FramebufferHandle> m_AreaShadowMaskFramebuffers;
		std::array<nvrhi::TextureHandle, 2> m_AreaShadowScratch;
		std::array<nvrhi::FramebufferHandle, 2> m_AreaShadowScratchFramebuffers;
		nvrhi::BindingLayoutHandle m_AreaShadowMaskLayout;
		nvrhi::BindingLayoutHandle m_AreaShadowBlurLayout;
		nvrhi::GraphicsPipelineHandle m_AreaShadowMaskPipeline;
		nvrhi::GraphicsPipelineHandle m_AreaShadowBlurPipeline;
		nvrhi::GraphicsPipelineHandle m_AreaShadowBlurLayerPipeline;
		nvrhi::BindingSetHandle m_AreaShadowMaskSet;
		std::array<nvrhi::BindingSetHandle, 2> m_AreaShadowBlurSets;
		nvrhi::ITexture* m_AreaShadowBoundAtlas = nullptr;
		nvrhi::ITexture* m_AreaShadowBoundRanges = nullptr;
		nvrhi::ITexture* m_AreaShadowBoundBackAtlas = nullptr;
		nvrhi::IBuffer* m_AreaShadowBoundBuffer = nullptr;
		// The soft lights' evaluation (Effects/LocalScreenShadows.frag): its layout, pipeline and binding set, and what the set
		// names (the atlas, the ranges, the local shadows' buffer); its two half-resolution RG8 targets (the evaluation and the
		// vertical blur write the first, the horizontal blur the second) and the blur's sets reading each; the upsample into a
		// layer (Effects/LocalScreenShadowsUpsample.frag: the evaluation's bindings and the first target), its layout, pipeline
		// and set, made with the evaluation's.
		nvrhi::BindingLayoutHandle m_SoftShadowMaskLayout;
		nvrhi::GraphicsPipelineHandle m_SoftShadowMaskPipeline;
		nvrhi::BindingSetHandle m_SoftShadowMaskSet;
		std::array<nvrhi::TextureHandle, 2> m_SoftShadowHalf;
		std::array<nvrhi::FramebufferHandle, 2> m_SoftShadowHalfFramebuffers;
		std::array<nvrhi::BindingSetHandle, 2> m_SoftShadowHalfBlurSets;
		nvrhi::BindingLayoutHandle m_SoftShadowUpsampleLayout;
		nvrhi::GraphicsPipelineHandle m_SoftShadowUpsamplePipeline;
		nvrhi::BindingSetHandle m_SoftShadowUpsampleSet;
		nvrhi::ITexture* m_SoftShadowBoundAtlas = nullptr;
		nvrhi::ITexture* m_SoftShadowBoundRanges = nullptr;
		nvrhi::IBuffer* m_SoftShadowBoundBuffer = nullptr;
		std::array<CascadeBox, RenderData::c_MaxCascades> m_Cascades = {};
		glm::mat4 m_LightView = glm::mat4(1.0f);
		uint32_t m_CascadeCount = 0;
		ShadowCascadeLayout m_ShadowCascadeLayout; // The frame's (LayOutShadowCascades)

		// Clustered lighting
		nvrhi::BindingLayoutHandle m_ClusterBindingLayout;
		nvrhi::BindingSetHandle m_ClusterBindingSet;
		nvrhi::ComputePipelineHandle m_ClusterPipeline;
		nvrhi::BufferHandle m_LightBoundsBuffer; // View-space bounding spheres, parallel to m_LightBuffer
		nvrhi::BufferHandle m_ClusterBuffer;     // Per cluster: light count, then light indices (Include/Clusters.slang)

		// Decals (SceneRendererDecals.cpp): the frame's (RenderData::DecalData, camera-relative, in drawing order) and their
		// view-space bounds, the record of each, and per light cluster their count and indices (Include/Decals.slang), sized for
		// every cluster in the first frame with decals. Frames without decals leave them as they are.
		nvrhi::BindingLayoutHandle m_DecalClusterBindingLayout;
		nvrhi::BindingSetHandle m_DecalClusterBindingSet;
		nvrhi::ComputePipelineHandle m_DecalClusterPipeline;
		nvrhi::BufferHandle m_DecalBuffer;
		nvrhi::BufferHandle m_DecalBoundsBuffer;
		nvrhi::BufferHandle m_DecalClusterBuffer;
		nvrhi::BufferHandle m_ShadowDecalClusterBuffer; // What the shadow sets bind at t68: their shaders read no decals
		std::vector<uint32_t> m_DecalCandidates; // Records in view, in drawing order (CollectDecals)
		std::vector<RenderData::DecalData> m_FrameDecals;
		std::vector<RenderData::DecalBounds> m_FrameDecalBounds;
		bool m_DecalsFrame = false;
		uint32_t m_MaterialForms = 0;        // RenderData::c_MaterialForm* bits the frame's pipelines hold (ChooseMaterialForms)
		uint64_t m_MaterialFormsSceneId = 0; // RenderScene::GetId of the scene they are of (0: none yet), and its GetCloneSource
		uint64_t m_MaterialFormsCloneSource = 0;

		nvrhi::BindingLayoutHandle m_SceneBindingLayout;
		nvrhi::BindingSetHandle m_SceneBindingSet;
		std::vector<nvrhi::SamplerHandle> m_MaterialSamplers;
		nvrhi::SamplerHandle m_PointClampSampler;

		nvrhi::BufferHandle m_FrameConstantBuffer;
		nvrhi::BufferHandle m_GIFieldConstantBuffer; // RenderData::GIFieldConstants (b3 of the scene layout), written every frame
		RenderData::GIFieldConstants m_GIFieldConstants = {};
		// Submitted frames that wrote FrameConstants, oldest first, with how many versions each holds until the GPU finishes it.
		struct SubmittedFrameConstants
		{
			nvrhi::EventQueryHandle Done;
			uint32_t Writes = 0;
		};
		std::deque<SubmittedFrameConstants> m_SubmittedFrameConstants;
		std::vector<nvrhi::EventQueryHandle> m_FreeFrameConstantQueries;
		uint32_t m_SubmittedFrameConstantWrites = 0; // Of m_SubmittedFrameConstants
		uint32_t m_FrameConstantWrites = 0; // Of the frame being recorded
		nvrhi::BufferHandle m_DrawListBuffer; // Instance indices of the view's draws
		// The render scene's GPU copy (instances, palettes, culling records, mesh and material tables) during a frame, and the
		// buffer version
		// (RenderSceneGPU::GetBufferVersion) the binding sets were made for.
		RenderSceneGPU* m_SceneGPU = nullptr;
		uint64_t m_BoundSceneGPUVersion = 0;
		uint64_t m_BoundTextureTableVersion = 0; // TextureTable::GetBufferVersion the binding sets were made for
		nvrhi::BufferHandle m_LightBuffer;
		nvrhi::BufferHandle m_LightShapeBuffer; // The lights' faces (RenderData::LightShape, scene set SRV 57), parallel to m_LightBuffer
		nvrhi::BufferHandle m_LightCountBuffer; // The lights in m_LightBuffer where the GPU culled them (LightCounts.y)
		// The shadow cascades' projections (RenderData::CascadeData), fitted on the GPU every frame with shadows
		// (Scene/CascadeFit.comp) from m_CascadeFit and, on the GPU-driven path, the nearest casters its culling found.
		nvrhi::BufferHandle m_CascadeBuffer;
		nvrhi::BufferHandle m_CasterDepthBuffer; // Per cascade: the nearest caster's light view z (Cull.comp, encoded)
		nvrhi::BufferHandle m_CascadeFitConstantBuffer;
		nvrhi::BindingLayoutHandle m_CascadeFitBindingLayout;
		nvrhi::BindingSetHandle m_CascadeFitBindingSet;
		nvrhi::ComputePipelineHandle m_CascadeFitPipeline;
		RenderData::CascadeFitConstants m_CascadeFit;
		glm::dvec3 m_CameraLightPosition = glm::dvec3(0.0); // The camera's position in light view space (FindShadowCasters)
		std::vector<DebugLineVertex> m_DebugLineScratch; // The frame's debug lines and triangles, camera-relative

		nvrhi::TextureHandle m_DepthTexture;
		nvrhi::TextureHandle m_NormalTexture;
		nvrhi::TextureHandle m_EntityIDTexture;
		nvrhi::TextureHandle m_HDRTexture;
		nvrhi::TextureHandle m_OutputTexture;
		nvrhi::FramebufferHandle m_PrepassFramebuffer;
		nvrhi::FramebufferHandle m_ForwardFramebuffer;
		nvrhi::FramebufferHandle m_GlassFramebuffer; // The HDR target, the entity ids (when the renderer has them) and the depth
		nvrhi::FramebufferHandle m_OutputFramebuffer;

		// Ambient occlusion (SceneRendererAmbientOcclusion.cpp)
		nvrhi::TextureHandle m_AORawTexture; // GTAO's output: a 4x4 pattern of slice rotations
		nvrhi::TextureHandle m_AOTexture;    // Denoised (the pattern resolved, then blurred within edges)
		nvrhi::Format m_AOFormat = nvrhi::Format::R32_FLOAT; // Of both: R16_FLOAT where the device stores it (CreateAmbientOcclusionResources)
		nvrhi::BindingLayoutHandle m_AOBindingLayout;
		nvrhi::BindingSetHandle m_GTAOBindingSet;
		nvrhi::BindingSetHandle m_AODenoiseBindingSet;
		nvrhi::ComputePipelineHandle m_GTAOPipeline;
		nvrhi::TextureHandle m_AODepthTexture; // The depth's levels (GetAmbientOcclusionDepthTexture)
		nvrhi::BindingLayoutHandle m_AODepthLayout;
		nvrhi::BindingSetHandle m_AODepthBindingSet;    // Writes the levels
		nvrhi::BindingSetHandle m_GTAOLevelsBindingSet; // GTAO's with the levels
		nvrhi::ComputePipelineHandle m_AODepthPipeline;
		nvrhi::ComputePipelineHandle m_GTAOLevelsPipeline;
		nvrhi::ComputePipelineHandle m_AODenoisePipeline;
		nvrhi::ComputePipelineHandle m_AODenoiseClippedPipeline; // GetClippedDenoiseDesc, made by the first such frame

		// Post-processing (SceneRendererPost.cpp; the temporal history's own post sets below belong to the TAA's resources)
		nvrhi::BindingLayoutHandle m_TonemapBindingLayout;
		nvrhi::BindingSetHandle m_TonemapBindingSet;
		nvrhi::BufferHandle m_TonemapConstantBuffer; // RenderData::TonemapConstants, written once per frame (volatile)
		bool m_TonemapConstantsWritten = false;      // By the frame being recorded (ReserveFrameConstantVersions starts a frame)
		std::optional<PostProcessMath::ColorGrading> m_Grading; // The white balance of m_GradingKey (temperature, tint)
		glm::vec2 m_GradingKey = glm::vec2(0.0f);
		std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>> m_TonemapPipelines;
		// The tone mapping's second set (set 1): its layout, the dummies of frames without a color lookup (1x1x1) and without a
		// lens flare (1x1), and the latest set with the two textures it binds (it holds them, so neither address is reused while
		// it is kept).
		nvrhi::BindingLayoutHandle m_TonemapInputLayout;
		nvrhi::TextureHandle m_ColorLookupDummy;
		nvrhi::TextureHandle m_LensFlareDummy;
		nvrhi::BindingSetHandle m_TonemapInputSet;
		nvrhi::ITexture* m_TonemapInputLookup = nullptr;
		nvrhi::ITexture* m_TonemapInputFlare = nullptr;
		// The lens flare (SceneRendererPost.cpp): its layout and pipeline, and its quarter-resolution target and set (made by the
		// first frame that flares, released with the render targets).
		nvrhi::BindingLayoutHandle m_LensFlareLayout;
		nvrhi::ComputePipelineHandle m_LensFlarePipeline;
		nvrhi::TextureHandle m_LensFlareTexture;
		nvrhi::BindingSetHandle m_LensFlareSet;
		// The frame's starburst for the tone mapping (RenderLensFlare): the disk in UV and the rays' brightness, 0 without one.
		glm::vec2 m_StarburstSun = glm::vec2(0.0f);
		float m_Starburst = 0.0f;
		std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>> m_FXAAPipelines;
		nvrhi::BindingLayoutHandle m_ExposureBindingLayout;
		nvrhi::BindingSetHandle m_ExposureBindingSet;
		nvrhi::ComputePipelineHandle m_HistogramPipeline;
		nvrhi::ComputePipelineHandle m_ExposurePipeline;
		nvrhi::BufferHandle m_HistogramBuffer;
		nvrhi::BufferHandle m_ExposureBuffer; // See Include/Exposure.slang
		nvrhi::BindingLayoutHandle m_BloomBindingLayout;
		nvrhi::ComputePipelineHandle m_BloomPipeline;
		nvrhi::TextureHandle m_BloomTexture;
		uint32_t m_BloomLevels = 0; // Allocated (every level down to 4 pixels, at most RenderData::c_MaxBloomLevels)
		float m_BloomSpan = 1.0f;   // The latest frame's (GetBloomSpan): the tone mapping normalizes the levels by it
		std::vector<nvrhi::BindingSetHandle> m_BloomDownsampleSets; // [0]: scene color -> level 0, [n]: level n-1 -> n
		std::vector<nvrhi::BindingSetHandle> m_BloomUpsampleSets;   // [n]: level n+1 -> n
		nvrhi::ShaderHandle m_FXAAPixelShader;
		nvrhi::BindingLayoutHandle m_FXAABindingLayout;
		nvrhi::BindingLayoutHandle m_CopyBindingLayout; // The overlays' copy of the output texture into a target
		nvrhi::BindingSetHandle m_FXAABindingSet;
		nvrhi::TextureHandle m_LDRTexture; // Tone-mapped image before anti-aliasing (c_LDRFormat)
		// Morphological anti-aliasing (SceneRendererPost.cpp): its three passes' shaders, layouts and pipelines, its targets (the
		// edges, RG8, and the blend weights, RGBA8: made by the first frame that uses it, released with the render targets) with
		// their framebuffers and sets, and the area table (made with them the first time, kept).
		nvrhi::ShaderHandle m_MorphologicalEdgesShader;
		nvrhi::ShaderHandle m_MorphologicalWeightsShader;
		nvrhi::ShaderHandle m_MorphologicalBlendShader;
		nvrhi::BindingLayoutHandle m_MorphologicalEdgesLayout;
		nvrhi::BindingLayoutHandle m_MorphologicalWeightsLayout;
		nvrhi::BindingLayoutHandle m_MorphologicalBlendLayout;
		std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>> m_MorphologicalEdgesPipelines;
		std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>> m_MorphologicalWeightsPipelines;
		std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>> m_MorphologicalBlendPipelines;
		nvrhi::TextureHandle m_MorphologicalAreaTable;
		nvrhi::TextureHandle m_MorphologicalEdges;
		nvrhi::TextureHandle m_MorphologicalWeights;
		nvrhi::FramebufferHandle m_MorphologicalEdgesFramebuffer;
		nvrhi::FramebufferHandle m_MorphologicalWeightsFramebuffer;
		nvrhi::BindingSetHandle m_MorphologicalEdgesSet;
		nvrhi::BindingSetHandle m_MorphologicalWeightsSet;
		nvrhi::BindingSetHandle m_MorphologicalBlendSet;
		// Motion blur (SceneRendererPost.cpp): one layout for its three passes, their targets (made by the first frame that blurs,
		// released with the render targets), their sets (the gather's per source: HDR, History 0 and 1) and the post sets of its
		// output (exposure, bloom's prefilter, tone mapping).
		nvrhi::BindingLayoutHandle m_MotionBlurLayout;
		nvrhi::ComputePipelineHandle m_MotionBlurTilesPipeline;
		nvrhi::ComputePipelineHandle m_MotionBlurNeighborsPipeline;
		nvrhi::ComputePipelineHandle m_MotionBlurPipeline;
		nvrhi::TextureHandle m_MotionBlurTexture;     // RGBA16F, viewport-sized: the blurred image, alpha 1 where it blurred
		nvrhi::TextureHandle m_MotionBlurTileMax;     // RGBA16F, ceil(size / 8): each tile's largest blur (xy, pixels), its spread (z)
		nvrhi::TextureHandle m_MotionBlurNeighborMax; // The largest of each tile's neighborhood (xy), its spread about it (z)
		nvrhi::TextureHandle m_MotionBlurPixels;      // R32_UINT, viewport-sized: each pixel's blur radius and view distance
		nvrhi::BindingSetHandle m_MotionBlurTilesSet;
		nvrhi::BindingSetHandle m_MotionBlurNeighborsSet;
		std::array<nvrhi::BindingSetHandle, 4> m_MotionBlurGatherSets; // HDR, History 0, History 1, the depth of field's output
		nvrhi::BindingSetHandle m_MotionBlurExposureSet;
		nvrhi::BindingSetHandle m_MotionBlurBloomSet;
		nvrhi::BindingSetHandle m_MotionBlurTonemapSet;
		// Depth of field (SceneRendererPost.cpp): one layout for its five passes, their targets (made by the first frame with a lens,
		// released with the render targets), their sets (the half-resolution image's and the composite's per source: HDR, History
		// 0 and 1) and the post sets of its output (exposure, bloom's prefilter, tone mapping).
		nvrhi::BindingLayoutHandle m_DepthOfFieldLayout;
		nvrhi::ComputePipelineHandle m_DepthOfFieldPreparePipeline;
		nvrhi::ComputePipelineHandle m_DepthOfFieldTilesPipeline;
		nvrhi::ComputePipelineHandle m_DepthOfFieldDilatePipeline;
		nvrhi::ComputePipelineHandle m_DepthOfFieldGatherPipeline;
		nvrhi::ComputePipelineHandle m_DepthOfFieldCompositePipeline;
		nvrhi::TextureHandle m_DepthOfFieldTexture; // RGBA16F, viewport-sized: the composite, alpha 1 where it changed the image
		nvrhi::TextureHandle m_DepthOfFieldHalf;    // RGBA16F, half size: the 2x2 means and signed circles of confusion
		nvrhi::TextureHandle m_DepthOfFieldNear;    // RGBA16F, half size: the near field, premultiplied by its coverage
		nvrhi::TextureHandle m_DepthOfFieldOwn;     // RGBA16F, half size: each texel's own blur (or what lies behind a near one)
		nvrhi::TextureHandle m_DepthOfFieldTileMax; // RGBA16F, ceil(half size / 8): the largest near (x) and far (y) radius per tile
		nvrhi::TextureHandle m_DepthOfFieldDilated; // Their 3x3 neighborhoods' largest
		std::array<nvrhi::BindingSetHandle, 3> m_DepthOfFieldPrepareSets;   // HDR, History 0, History 1
		std::array<nvrhi::BindingSetHandle, 3> m_DepthOfFieldCompositeSets; // HDR, History 0, History 1
		nvrhi::BindingSetHandle m_DepthOfFieldTilesSet;
		nvrhi::BindingSetHandle m_DepthOfFieldDilateSet;
		nvrhi::BindingSetHandle m_DepthOfFieldGatherSet;
		nvrhi::BindingSetHandle m_DepthOfFieldExposureSet;
		nvrhi::BindingSetHandle m_DepthOfFieldBloomSet;
		nvrhi::BindingSetHandle m_DepthOfFieldTonemapSet;
		nvrhi::FramebufferHandle m_LDRFramebuffer;
		bool m_ResetExposure = true;
		float m_ExposureResetWait = 0.0f; // Seconds the jump has waited for reflection probes (c_MaxExposureResetWait)
		// The frame's histogram was counted before its effects drew (glowing particles never move the exposure); UpdateExposure
		// meters it and clears the flag.
		bool m_HistogramRecorded = false;
		bool m_ExposureWritten = false; // UpdateExposure wrote m_ExposureBuffer (SceneEffectFrame::ExposureBuffer, from then on)
		// The pre-exposure (SceneRendererStats::PreExposure): the value frames are drawn with; whether it settled; a reset asked
		// for; the readbacks of the exposure buffer after the automatic exposure of a frame (its RenderCount + 1, the epoch and
		// pre-exposure it was drawn with: readbacks of an earlier epoch, before a reset or a stretch of frames without automatic
		// exposure, are ignored), in turn, and the newest frame whose readback was read.
		float m_PreExposure = 1.0f;
		bool m_PreExposureSettled = false;
		bool m_ResetPreExposure = false;
		bool m_PreExposureAutomatic = false; // The latest frame's came from automatic exposure
		uint64_t m_PreExposureEpoch = 1;
		struct ExposureReadback
		{
			Scope<BufferReadback> Readback;
			uint64_t Render = 0;
			uint64_t Epoch = 0;
			float PreExposure = 1.0f;
		};
		std::array<ExposureReadback, c_GPURecordCount> m_ExposureReadbacks;
		uint32_t m_ExposureReadbackIndex = 0;
		bool m_ExposureReadbackRecorded = false; // The frame being recorded copies the exposure (SubmitExposureReadback)
		uint64_t m_ExposureReadbackSeen = 0;
		// The newest readback's metering (SceneRendererStats::ExposureLog2Luminance, ExposureKeyStops), of the current epoch only.
		std::optional<float> m_MeteredLog2Luminance;
		float m_MeteredKeyStops = 0.0f;
		float m_HistoryPreExposure = 1.0f; // The pre-exposure of the temporal history's newest image
		// Temporal anti-aliasing (SceneRendererSpecification::TemporalAntiAliasing): the frame being rendered uses it; the frames
		// the history holds (0: none); the frame that resolved it last (RenderCount + 1; 0: none, or not since a frame failed),
		// the device frame, render scene and jitter (clip units) of that frame; a reset asked for, and the resets so far.
		bool m_TemporalFrame = false;
		uint32_t m_TemporalFrames = 0;
		uint64_t m_TemporalRender = 0;
		uint64_t m_TemporalDeviceFrame = 0;
		uint64_t m_TemporalSceneId = 0;
		glm::vec2 m_TemporalJitterClip = glm::vec2(0.0f);
		bool m_ResetHistory = false;
		uint32_t m_HistoryResets = 0;
		// The history's two textures, used in turn: the newest image is m_HistoryIndex's, whose binding sets of the exposure, the
		// bloom's first downsample and the tone mapping read it; the resolve's set of an index reads its texture and writes the
		// other one. Whether the latest frame's post-processing read the resolved image.
		std::array<nvrhi::TextureHandle, 2> m_HistoryTextures;
		uint32_t m_HistoryIndex = 0;
		bool m_TemporalResolved = false;
		nvrhi::BindingLayoutHandle m_TemporalBindingLayout;
		nvrhi::ComputePipelineHandle m_TemporalPipeline;
		std::array<nvrhi::BindingSetHandle, 2> m_TemporalResolveSets;
		std::array<nvrhi::BindingSetHandle, 2> m_TemporalExposureSets;
		std::array<nvrhi::BindingSetHandle, 2> m_TemporalBloomSets;
		std::array<nvrhi::BindingSetHandle, 2> m_TemporalTonemapSets;
		std::optional<std::chrono::steady_clock::time_point> m_LastExposureTime;

		std::vector<std::pair<PipelineKey, nvrhi::GraphicsPipelineHandle>> m_ScenePipelines;
		struct MaterialSpecialization
		{
			nvrhi::IShader* Base = nullptr;
			uint32_t Forms = 0;
			nvrhi::ShaderHandle Shader;
		};
		std::vector<MaterialSpecialization> m_MaterialShaders; // GetMaterialSpecialization's

		// Overlays (SceneRenderOptions)
		nvrhi::ShaderHandle m_GridPixelShader;
		nvrhi::ShaderHandle m_OutlinePixelShader;
		nvrhi::ShaderHandle m_DebugLineVertexShader;
		nvrhi::ShaderHandle m_DebugLinePixelShader;
		nvrhi::ShaderHandle m_CopyPixelShader;
		nvrhi::BindingLayoutHandle m_GridBindingLayout;
		nvrhi::BindingSetHandle m_GridBindingSet;
		nvrhi::GraphicsPipelineHandle m_GridPipeline;
		nvrhi::BindingLayoutHandle m_OutlineBindingLayout;
		nvrhi::BindingSetHandle m_OutlineBindingSet; // Entity IDs and selection; recreated with either
		nvrhi::GraphicsPipelineHandle m_OutlinePipeline;
		nvrhi::BufferHandle m_SelectionBuffer;
		// The selection the buffer holds: kept while the same entities of the same scene stay selected and the scene's
		// hierarchy does not change (entities created or destroyed).
		std::vector<uint32_t> m_SelectionIDs;
		std::vector<Entity> m_SelectionEntities;
		uint64_t m_SelectionSceneId = 0;
		uint64_t m_SelectionHierarchyVersion = 0;
		bool m_SelectionUploaded = false;
		// The selection outline of frames with temporal anti-aliasing: the selected instances drawn again with the camera's own
		// matrices into an R8 mask (made with the first such outline, released with the targets), whose outline reads it.
		std::vector<SceneDrawBatch> m_SelectionBatches; // After the shadow batches in the draw arguments
		std::vector<uint32_t> m_SelectionProxies;
		nvrhi::ShaderHandle m_SelectionMaskPixelShader;
		nvrhi::ShaderHandle m_OutlineMaskPixelShader;
		nvrhi::TextureHandle m_SelectionMaskTexture;
		nvrhi::FramebufferHandle m_SelectionMaskFramebuffer; // The mask and the scene depth (read-only)
		nvrhi::BindingSetHandle m_OutlineMaskBindingSet;     // The mask and the selection buffer
		nvrhi::GraphicsPipelineHandle m_OutlineMaskPipeline;
		nvrhi::ShaderHandle m_StatusTintPixelShader;
		nvrhi::BindingLayoutHandle m_StatusTintBindingLayout;
		nvrhi::BindingSetHandle m_StatusTintBindingSet; // Entity IDs and tints; recreated with either
		nvrhi::GraphicsPipelineHandle m_StatusTintPipeline;
		nvrhi::BufferHandle m_TintBuffer;
		std::vector<glm::uvec2> m_TintEntries; // (entity id + 1, packed color), sorted by id
		nvrhi::BindingLayoutHandle m_DebugLineBindingLayout;
		nvrhi::BindingSetHandle m_DebugLineBindingSet;
		nvrhi::InputLayoutHandle m_DebugLineInputLayout;
		std::array<nvrhi::GraphicsPipelineHandle, 2> m_DebugLinePipelines; // Indexed by DebugDrawDepth
		nvrhi::GraphicsPipelineHandle m_JitteredDebugLinePipeline; // Tested against a jittered depth (SetJitteredDepthBias)
		std::array<nvrhi::GraphicsPipelineHandle, 2> m_DebugTrianglePipelines; // Indexed by DebugDrawDepth
		nvrhi::GraphicsPipelineHandle m_JitteredDebugTrianglePipeline;
		nvrhi::BufferHandle m_DebugLineBuffer;
		nvrhi::FramebufferHandle m_OverlayFramebuffer; // Output texture with the scene depth (read-only)
		nvrhi::BindingSetHandle m_CopyBindingSet;      // Output texture, copied into external targets
		std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>> m_CopyPipelines;
		Scope<FontAtlasCache> m_FontAtlases; // Glyph atlases of the text and the overlay passes (one per font)
		Scope<TextRenderer> m_TextRenderer; // TextComponents, drawn with the overlays
		std::vector<Scope<ISceneOverlayPass>> m_OverlayPasses; // One per SceneOverlayRegistry factory, drawn after the text
		// One per SceneEffectRegistry factory, in the HDR frame (SceneEffect.h). m_EffectFramebuffer is the HDR target with the
		// depth attached read-only, made with the render targets only when the renderer has passes.
		std::vector<Scope<ISceneEffectPass>> m_EffectPasses;
		std::vector<uint8_t> m_EffectPassesPrepared; // Per pass: its Prepare returned true this frame
		nvrhi::FramebufferHandle m_EffectFramebuffer;
		// The effects' reactive mask (R8, the effect framebuffer's second attachment, read by the TAA resolve): cleared and
		// handed to the passes in frames with effect work and temporal anti-aliasing (m_ReactiveFrame).
		nvrhi::TextureHandle m_ReactiveTexture;
		bool m_ReactiveFrame = false;

		// Lights gathered per frame (kept between frames to reuse the allocations)
		std::vector<RenderData::LightData> m_Lights;
		std::vector<RenderData::LightShape> m_LightShapes; // Per entry of m_Lights: its face (zero for point and spot lights)
		std::vector<RenderData::LightBounds> m_LightBounds;
		std::vector<uint32_t> m_LightRecordIndices; // Per entry of m_Lights: its RenderLights record
		std::vector<LightCandidate> m_LightCandidates;

		// Extraction (see SceneRendererExtraction.cpp). Slots are those of the render scene the state belongs to.
		AssetResolveCache m_Assets;     // Holds the frame's meshes, materials and textures while the frame is rendered
		uint64_t m_RenderSceneId = 0;   // The render scene the per-slot state and the GPU copies below belong to
		uint64_t m_ProxyUpdatesScene = 0; // The render scene whose RenderSceneStats::TotalUpdates this renderer saw last
		uint64_t m_ProxyUpdatesSeen = 0;
		bool m_FullUpload = true;       // The draw lists hold nothing of that render scene yet
		std::vector<entt::entity> m_VisibleAnimators; // Animators of the frame's visible Skin proxies, reported to ISkinningPoses
		AABB m_VisibleReceivers; // The world bounds of the frame's visible proxies (scenes with Skin proxies only)
		uint32_t m_FrameStamp = 0;
		std::vector<uint32_t> m_ProxyStamps;        // Per proxy: m_FrameStamp when it is in the view this frame
		std::vector<uint32_t> m_CasterStamps;       // Per proxy: m_FrameStamp when it is a shadow caster candidate
		std::vector<uint32_t> m_VisibleProxies;
		std::vector<float> m_VisibleFractions;      // Screen fraction of each visible proxy
		std::vector<uint32_t> m_QueryScratch;
		std::array<std::vector<uint32_t>, RenderData::c_MaxCascades> m_CascadeQueries; // Per cascade: what its query found
		std::vector<uint32_t> m_CasterCandidates;   // The cascades' query results, each proxy once, in cascade order
		std::vector<ShadowCaster> m_ShadowCasters;
		std::vector<uint32_t> m_MeshUsage;          // Per mesh slot: how the frame uses it (usage bits)
		std::vector<uint32_t> m_UsedMeshSlots;
		std::vector<const Mesh*> m_FrameMeshes;     // Per mesh slot: the loaded mesh uploaded to the geometry pool, while the frame holds it
		std::vector<GeometryAllocation> m_FrameGeometry; // Per mesh slot: where m_FrameMeshes' geometry is this frame
		std::vector<uint32_t> m_MaterialUsage;      // Per material slot
		std::vector<uint32_t> m_UsedMaterialSlots;
		std::vector<uint32_t> m_MaterialFlags;      // Per material slot: how the frame draws it (material flags)
		std::vector<float> m_MaterialPixelSizes;    // Per material slot: the frame's VisibleMaterialUse::PixelSize
		std::vector<float> m_MaterialUVPixels;      // Per material slot: the frame's VisibleMaterialUse::UVPixels
		std::vector<float> m_MaterialUVScales;
		std::vector<ResolvedTexture> m_ResolvedTextures;          // The loaded texture maps of the materials the frame draws (kept when it reuses them)
		std::vector<ResolvedTextureRange> m_MaterialTextures;     // Per material slot: its range of m_ResolvedTextures this frame
		MaterialResolution m_MaterialResolution;                 // The latest frame that resolved its materials one by one
		std::vector<VisibleMaterialUse> m_VisibleMaterials;
		std::vector<VisibleTextureUse> m_VisibleTextures;
		std::optional<uint32_t> m_DefaultMaterialFlags; // The default material's flags, resolved once per frame (0: not loaded)
		std::vector<ExtractionChunk> m_Chunks;
		std::vector<SortItem> m_Draws;
		std::vector<SortItem> m_ShadowDraws;
		std::vector<SortItem> m_SortScratch;
		std::vector<SortItem> m_SlotSortItems; // The used slots' sort (ResolveAssets)
		std::vector<TransparentDraw> m_Transparent;
		std::vector<SceneDrawBatch> m_OpaqueBatches;
		// The transparent pass's batches: the transmissive ones (m_GlassBatchCount, drawn first as glass), then the blended
		// ones, each back to front.
		std::vector<SceneDrawBatch> m_TransparentBatches;
		uint32_t m_GlassBatchCount = 0;
		std::vector<uint32_t> m_DrawInstances;          // The view's draw list (what m_DrawListBuffer holds after the upload)
		std::vector<uint32_t> m_DrawInstancesBuild;     // The draw list being built
		std::vector<uint32_t> m_ShadowDrawInstances;
		std::vector<uint32_t> m_ShadowDrawInstancesBuild;
		nvrhi::BufferHandle m_DrawArgumentBuffer;      // The batches' indirect arguments (BuildDrawArguments), uploaded where they changed
		std::vector<nvrhi::DrawIndexedIndirectArguments> m_DrawArguments;      // What the buffer holds
		std::vector<nvrhi::DrawIndexedIndirectArguments> m_DrawArgumentsBuild; // This frame's

		// The GPU-driven path (SceneRendererGPUDriven.cpp).
		uint64_t m_RenderCount = 0;
		bool m_GPUDrivenFrame = false;  // The frame being rendered culls on the GPU
		bool m_GPUCullFrame = false;    // And its render scene has proxies to cull (SceneRendererStats::GPUCulled)
		bool m_CulledViewFrame = false; // The frame shows the culled debug view: its culling records what it leaves out
		// The frame's SceneRenderOptions::ExcludeProxyBits (those some entity has) and RequireProxyBits
		ProxyVisibilityFilter m_ProxyFilter;
		// The frame's clip plane (SceneRenderOptions::ClipPlane), camera-relative: its unit normal and the camera's signed distance
		// from it. Culling keeps what comes within c_ClipCullMargin meters behind it, so that rounded bounds never lose a surface
		// that the plane itself shows.
		std::optional<glm::vec4> m_ClipPlane;
		static constexpr float c_ClipCullMargin = 0.01f;
		// Planar reflections (RenderPlanarReflections)
		std::vector<PlanarReflection> m_PlanarReflections;
		std::vector<PlanarView> m_PlanarViews;
		std::vector<RetiredPlanarView> m_RetiredPlanarViews;
		uint64_t m_PlanarSceneId = 0;     // RenderScene::GetId of the scene whose planes the views are for (0: none)
		// By whether a frame has motion vectors, as its pipelines are others then: m_RenderCount before that scene's first such frame with
		// planes (nothing is known of what it draws with before), and whether the mirrored views have theirs.
		std::array<std::optional<uint64_t>, 2> m_PlanarFormRenders;
		std::array<bool, 2> m_PlanarPipelinesReady = {};
		bool m_PlanarDecals = false; // The mirrored views' pipelines are prepared in the forms with decals too
		bool m_PlanarReflectionsReady = true; // Every view's renderer has drawn a frame
		uint32_t m_PlanarPendingAssets = 0; // What the frame's mirrored views still load
		PlanarScratch m_PlanarScratch;
		std::vector<entt::entity> m_PlanarWaiting; // Planes the latest frame showed without their reflections
		std::optional<std::chrono::steady_clock::time_point> m_LastPlanarFadeTime;
		// Their surfaces (SceneRendererPlanarSurfaces.cpp): the frame shows a plane, what the pass knows of its planes and their
		// pictures in the same order, the target the forward pass reads (rgb the reflected light times the weight, a the weight), and
		// the pipelines and binding sets of the pass and the merge, with the textures these name.
		struct PlanarPicture
		{
			nvrhi::ITexture* Color = nullptr;
			nvrhi::ITexture* Depth = nullptr;
			nvrhi::ITexture* Motion = nullptr; // Null in a frame without motion vectors
			nvrhi::ITexture* Blurred = nullptr; // PlanarReflection::Blurred
			nvrhi::ITexture* Nearness = nullptr;
			size_t View = 0; // Of m_PlanarViews
		};
		// The prepass's pipelines compiled in both forms, with the surface target and without: for frames with motion vectors or for
		// those without.
		enum class SurfaceForms : uint8_t
		{
			None,
			Still,
			Moving
		};
		static constexpr size_t c_PlanarSetTextures = 4 + 5 * RenderData::c_MaxPlanarSurfaces;
		bool m_PlanarFrame = false;
		RenderData::PlanarSurfaceBuffer m_PlanarSurfaces;
		std::array<PlanarPicture, RenderData::c_MaxPlanarSurfaces> m_PlanarPictures;
		SurfaceForms m_PlanarSurfaceForms = SurfaceForms::None;
		nvrhi::TextureHandle m_PlanarSurfaceTexture;
		nvrhi::BufferHandle m_PlanarSurfaceBuffer;
		// In frames temporal anti-aliasing resolves the pass writes where each pixel's reflected image was a frame ago too, and the
		// resolve's form that follows it takes the plain one's place: [1] of the pass's shaders, layouts and pipelines.
		nvrhi::TextureHandle m_PlanarMotionTexture;
		std::array<nvrhi::ShaderHandle, 2> m_PlanarSurfaceShaders;
		std::array<nvrhi::ShaderHandle, 2> m_PlanarMergeShaders; // Under screen-space reflections, under traced ones
		nvrhi::ShaderHandle m_PlanarTemporalShader;
		// The levels of a picture that rough surfaces read: from the picture, and [1] from the level above.
		std::array<nvrhi::ShaderHandle, 2> m_PlanarPictureShaders;
		std::array<nvrhi::BindingLayoutHandle, 2> m_PlanarPictureLayouts;
		std::array<nvrhi::ComputePipelineHandle, 2> m_PlanarPicturePipelines;
		std::array<nvrhi::BindingLayoutHandle, 2> m_PlanarSurfaceLayouts;
		nvrhi::BindingLayoutHandle m_PlanarMergeLayout;
		nvrhi::BindingLayoutHandle m_PlanarTemporalLayout;
		std::array<nvrhi::ComputePipelineHandle, 2> m_PlanarSurfacePipelines;
		nvrhi::ComputePipelineHandle m_PlanarTemporalPipeline;
		std::array<nvrhi::BindingSetHandle, 2> m_PlanarTemporalSets; // By the history texture read, as m_TemporalResolveSets
		std::array<nvrhi::ComputePipelineHandle, 2> m_PlanarMergePipelines;
		nvrhi::BindingSetHandle m_PlanarSurfaceSet;
		std::array<nvrhi::ITexture*, c_PlanarSetTextures> m_PlanarSetBound = {};
		nvrhi::IBuffer* m_PlanarSetMaterialViews = nullptr; // In frames temporal anti-aliasing resolves: the ripples' waves
		nvrhi::BindingSetHandle m_PlanarMergeSet;
		nvrhi::ITexture* m_PlanarMergeBound = nullptr;
		LentView m_Lent;                      // Set around a mirrored view's frame by the renderer it belongs to
		bool m_EnvironmentBorrowed = false;   // m_Environment is a lent one: another renderer writes its maps
		bool m_SceneGoesOn = false;           // The frame before drew this frame's render scene, or the one it is a clone of
		float m_FieldIntensity = 1.0f;        // The latest frame's ReflectionParams.z
		bool m_SubmittedWorkDone = false;     // The GPU has finished all this renderer submitted: its destructor need not wait
		nvrhi::BindingLayoutHandle m_CullBindingLayout;
		bool m_CullBuffersCreated = false; // CreateCullResources made its buffers of fixed size
		nvrhi::ComputePipelineHandle m_CullViewPipeline;
		nvrhi::ComputePipelineHandle m_CullShadowPipeline;
		// Scene/CullShadowAreaViews.comp: CullShadow.comp that leaves light surfaces out of area lights' views, run instead of
		// it in frames with such a view (m_CullLocalAreaViews), so a scene without rect lights runs the shader it always ran.
		nvrhi::ComputePipelineHandle m_CullShadowAreaPipeline;
		nvrhi::ComputePipelineHandle m_CullBuildPipeline;
		nvrhi::BufferHandle m_CullConstantBuffer;
		nvrhi::BufferHandle m_BucketTableBuffer;     // Per bucket: its dense index (RenderData::c_CullNoBucket)
		nvrhi::BufferHandle m_CullCountBuffer;       // Per (dense bucket, LOD record): instances
		nvrhi::BufferHandle m_CullOffsetBuffer;      // Per (dense bucket, LOD record): its range of the draw list
		nvrhi::BufferHandle m_CullArgumentBuffer;    // Per dense bucket: ArgumentsPerBucket indirect draws
		nvrhi::BufferHandle m_CullBucketCountBuffer; // Per dense bucket: its draws (the count of drawIndexedIndirectCount)
		nvrhi::BufferHandle m_CullCounterBuffer;     // RenderData::CullCounters

		// GPU light culling (RunGPULightCulling)
		nvrhi::BindingLayoutHandle m_LightCullLayout;
		nvrhi::BindingLayoutHandle m_LightCompactLayout;
		nvrhi::ComputePipelineHandle m_LightCullPipeline;
		nvrhi::ComputePipelineHandle m_LightCompactPipeline;
		nvrhi::BindingSetHandle m_LightCullBindingSet;
		nvrhi::BindingSetHandle m_LightCompactBindingSet;
		nvrhi::BufferHandle m_LightVisibleBuffer;    // Per light record: whether it is in view
		nvrhi::BufferHandle m_LightGroupCountBuffer; // Per work group of records: its lights in view
		std::array<const nvrhi::IBuffer*, 8> m_LightCullBound = {}; // The buffers the binding sets name
		// Per light record its shadow slot plus one (Scene/LightCompact.comp): what the buffer holds, the records set in it, and
		// how many of its first entries are up to date (the records of the latest frame that culled lights on the GPU).
		nvrhi::BufferHandle m_LightShadowSlotBuffer;
		std::vector<uint32_t> m_LightShadowSlots;
		std::vector<uint32_t> m_LightShadowSlotRecords;
		uint32_t m_LightShadowSlotsWritten = 0;
		bool m_GPULightsFrame = false;               // The frame's point and spot lights are culled on the GPU
		uint32_t m_GPULightRecords = 0;              // The light records the frame's culling reads
		nvrhi::BufferHandle m_GPUDrawListBuffer;     // The draw list culling writes (view and cascades)
		nvrhi::BindingSetHandle m_CullBindingSet;
		nvrhi::BindingSetHandle m_GPUSceneBindingSet;  // The scene bindings with the GPU's draw list
		nvrhi::BindingSetHandle m_GPUShadowBindingSet;
		uint64_t m_CullBoundSceneVersion = 0;        // What m_CullBindingSet was made for
		uint64_t m_CullBoundTableVersion = 0;
		RenderData::CullConstants m_CullConstants;
		// Per bucket its dense index (RenderData::c_CullBuckets entries), then per dense bucket its draw slots.
		std::vector<uint32_t> m_CullBucketTable;
		std::vector<uint32_t> m_CullBucketTableUploaded;
		bool m_CullTablesUploaded = false;               // The table buffers hold their vectors' previous contents
		std::vector<uint32_t> m_CullBuckets;             // Per dense index: its bucket (view buckets first)
		// The draw slots of the buckets (all of which a path without a GPU-written count draws): the LOD records of the meshes
		// the frame can draw there, by arena (0: Static, 1: Skinned): the meshes in view for the view's buckets, each
		// cascade's casters' meshes for its buckets. The argument storage per bucket holds the records of all the loaded meshes
		// of an arena (RenderSceneGPU::GetArenaRecords).
		std::array<uint32_t, 2> m_CullViewSlots = {};
		std::array<std::array<uint32_t, 2>, RenderData::c_CullMaxCascades> m_CullShadowSlots = {};
		std::array<std::vector<uint32_t>, RenderData::c_CullMaxCascades> m_CullCasterStamps; // Per mesh slot: counted for the cascade
		uint32_t m_CullCasterStamp = 0;
		// The local shadow views' draw slots by their place in a batch (the most any batch's view there can draw), the views as
		// the culling reads them, and per mesh slot the view it was counted for last.
		std::array<std::array<uint32_t, 2>, RenderData::c_CullMaxLocalShadowViews> m_CullLocalSlots = {};
		std::vector<RenderData::CullLocalShadowView> m_CullLocalViews;
		bool m_CullLocalAreaViews = false; // Some of m_CullLocalViews are an area light's (their Parameters.w 1)
		nvrhi::BufferHandle m_CullLocalViewBuffer;
		std::vector<uint32_t> m_CullLocalStamps;
		uint32_t m_CullLocalStamp = 0;
		struct CounterReadback
		{
			Scope<BufferReadback> Readback;
			uint64_t Render = 0; // The renderer's frame whose counters it holds (GetRenderCount)
			// The frame's visibility feedback (RenderData::FeedbackRecord) when it wrote any, with the render scene and the
			// version of its GPU copy's tables it was culled with, and the record places of its mesh and material parts.
			Scope<BufferReadback> Feedback;
			bool HasFeedback = false;
			uint64_t RenderSceneId = 0;
			uint64_t TablesVersion = 0;
			uint32_t MeshSlots = 0;
			uint32_t MaterialSlots = 0;
			// The texels of the cascades' maps in a frame that culled them by occlusion with history (its counters say whether that
			// paid); 0 for a frame that did not.
			uint64_t ShadowOcclusionTexels = 0;
		};
		std::array<CounterReadback, c_GPURecordCount> m_CounterReadbacks;
		uint32_t m_CounterReadbackIndex = 0;
		nvrhi::ComputePipelineHandle m_CullFeedbackPipeline;
		nvrhi::BufferHandle m_FeedbackMeshBuffer;     // Per mesh slot: pixels, use
		nvrhi::BufferHandle m_FeedbackMaterialBuffer; // Per material slot: pixels, UV pixels, use, unused
		nvrhi::BufferHandle m_FeedbackListBuffer;     // The touched slots (RenderData::c_FeedbackListHeader, then the lists)
		nvrhi::BufferHandle m_FeedbackRecordBuffer;   // The packed records the readback copies
		// Occlusion culling: per proxy two bits of visibility, alternating frame by frame (VisibilityParity: the previous
		// frame's), cleared when the view has no history; and the depth pyramid with a binding set per level.
		nvrhi::BufferHandle m_VisibilityBuffer;
		uint32_t m_VisibilityParity = 0;
		bool m_ResetVisibility = true;
		// Per render-scene instance its cross-fade state (RenderData::LODFadeState), cleared when created.
		nvrhi::BufferHandle m_LODFadeBuffer;
		bool m_ClearLODFades = true;
		uint32_t m_CullInstanceCount = 0; // The render scene's instances (PrepareGPUCulling)
		nvrhi::TextureHandle m_DepthPyramid;
		glm::uvec2 m_DepthPyramidSize = glm::uvec2(0); // Level 0
		uint32_t m_DepthPyramidLevels = 0;
		std::vector<nvrhi::BindingSetHandle> m_DepthPyramidSets;
		nvrhi::BindingLayoutHandle m_DepthPyramidLayout;
		nvrhi::ComputePipelineHandle m_DepthPyramidPipeline;
		nvrhi::SamplerHandle m_DepthPyramidSampler; // A minimum filter where the device has one (samplerFilterMinmax)
		// The cascades' depth pyramids (a layer each, level 0 a quarter of the shadow map each way) with a binding set of level 0
		// per depth texture and one per level after it (every layer), and what the culling binds while there is none.
		nvrhi::TextureHandle m_ShadowPyramid;
		nvrhi::ComputePipelineHandle m_ShadowPyramidPipeline; // Scene/HZBBuildArray.comp
		nvrhi::TextureHandle m_DummyShadowPyramid;
		nvrhi::ITexture* m_CullBoundShadowPyramid = nullptr;
		uint32_t m_ShadowPyramidSize = 0; // Level 0
		uint32_t m_ShadowPyramidLevels = 0;
		std::array<nvrhi::BindingSetHandle, ShadowCascades::c_MapTextures> m_ShadowPyramidMapSets;
		std::vector<nvrhi::BindingSetHandle> m_ShadowPyramidSets;
		// Whether the latest frame whose counters arrived and that culled the cascades by occlusion found enough triangles hidden
		// (false until one did), the latest frame that culled them (RenderCount + 1 while rendering; 0: none yet), and the frames
		// after it until the next look while it does not pay.
		bool m_ShadowOcclusionPays = false;
		uint64_t m_ShadowOcclusionRender = 0;
		uint32_t m_ShadowOcclusionWait = ShadowCascades::c_MinOcclusionWait;
		bool m_ShadowOcclusionMeasured = false; // The frame culls its cascades by occlusion, with history
		// Shadow cascade caching (SceneRendererSpecification::CacheShadowCascades): what each cascade's layer was drawn for
		// (the camera, the light and the cascade's square), what the casters were drawn with, the proxy log's version read, and
		// the world bounds of the proxies that changed since the cache began following them (their next change's old bounds).
		struct ShadowCacheKey
		{
			SceneCamera Camera;
			glm::uvec2 ViewportSize = glm::uvec2(0);
			glm::mat4 LightView = glm::mat4(1.0f);
			CascadeBox Box;
			uint32_t CascadeCount = 0;
			uint32_t ShadowMapSize = 0;
			LODCriteria LOD;
			bool operator==(const ShadowCacheKey& other) const;
		};
		struct ShadowCacheContent
		{
			uint64_t RenderSceneId = 0;
			uint64_t TablesVersion = 0;
			uint64_t PoolContentVersion = 0;
			uint64_t TextureUploadVersion = 0; // While the scene has alpha-masked materials (0 otherwise)
			bool BoxProjections = false;       // While it has them: whether the casters' pipelines hold them yet (m_MaterialForms)
			ProxyVisibilityFilter Visibility;  // The casters left out (the frame's filter, SceneRenderOptions::ExcludeProxyBits)
			std::array<nvrhi::ITexture*, ShadowCascades::c_MapTextures> ShadowMaps = {};
			bool operator==(const ShadowCacheContent&) const = default;
		};
		std::array<ShadowCacheKey, RenderData::c_MaxCascades> m_ShadowCacheKeys = {};
		std::array<ShadowCacheKey, RenderData::c_MaxCascades> m_ShadowCachePendingKeys = {};
		ShadowCacheContent m_ShadowCacheContent;
		ShadowCacheContent m_ShadowCachePendingContent;
		uint32_t m_ShadowCacheValid = 0;      // The layers that hold what their keys describe (committed)
		bool m_ShadowCachePending = false;    // The frame drew GPU shadows: CommitShadowCache takes the pending state
		uint32_t m_CachedCascadeMask = 0;     // The frame's
		uint64_t m_ShadowCacheProxyVersion = 0;
		std::unordered_map<uint32_t, AABB> m_ShadowCacheBounds;
		std::vector<uint32_t> m_ShadowCacheChanges;
		// The newest visibility feedback read back (ResolveCullCounters), which frames apply until a newer one arrives.
		struct VisibilityFeedback
		{
			bool Valid = false;
			uint64_t Render = 0;
			uint64_t RenderSceneId = 0;
			uint64_t TablesVersion = 0;
			std::vector<RenderData::FeedbackRecord> Meshes;
			std::vector<RenderData::FeedbackRecord> Materials;
		};
		VisibilityFeedback m_Feedback;
		bool m_FeedbackFrame = false;      // The frame being rendered takes its requests from m_Feedback
		uint64_t m_MarksRender = 0;        // The latest frame (RenderCount + 1 while rendering) that ran the CPU's marks
		uint64_t m_CutRender = 0;          // The latest frame that followed a camera cut
		std::vector<uint32_t> m_UserScratch;

		// The motion history (SceneRenderOptions::MotionVectors): the frame being rendered has motion; the buffers, and those they
		// replaced whose contents the frame copies over (RecordMotionGrowth); the render scene and the write version of its GPU
		// copy they hold, and the frame that copied them last (RenderCount + 1; 0: none, or not since a frame failed).
		bool m_MotionFrame = false;
		nvrhi::BufferHandle m_PreviousInstances;
		nvrhi::BufferHandle m_PreviousPalette;
		nvrhi::BufferHandle m_GrownPreviousInstances;
		nvrhi::BufferHandle m_GrownPreviousPalette;
		uint64_t m_MotionSceneId = 0;
		uint64_t m_MotionWriteVersion = 0;
		uint64_t m_MotionRender = 0;
		// The camera of the frame that copied the history last (rotation-only view, projection without jitter).
		struct MotionCamera
		{
			glm::mat4 RelativeView = glm::mat4(1.0f);
			glm::mat4 Projection = glm::mat4(1.0f);
			glm::vec3 Position = glm::vec3(0.0f);
		};
		MotionCamera m_MotionCamera;
		double m_MotionTime = 0.0; // The scene's then
		nvrhi::TextureHandle m_VelocityTexture;
		nvrhi::FramebufferHandle m_MotionPrepassFramebuffer; // The prepass's attachments and the velocity target
		// Scene/Mesh*Clipped.vert by skinned + 2 * velocity, made by the first pipeline that needs each: a device without clip
		// distances must never be given one.
		std::array<nvrhi::ShaderHandle, 4> m_ClippedVertexShaders;
		nvrhi::ShaderHandle m_MeshVelocityVertexShader;
		nvrhi::ShaderHandle m_SkinnedMeshVelocityVertexShader;
		nvrhi::ShaderHandle m_PrepassVelocityPixelShader;
		nvrhi::ShaderHandle m_GlassVelocityPixelShader;
		nvrhi::ShaderHandle m_GlassVelocityFieldPixelShader; // With global illumination's field (PipelineKey::Field)
		nvrhi::FramebufferHandle m_GlassMotionFramebuffer; // The glass framebuffer's attachments and the velocity target
		// Screen-space reflections (PostProcessComponent::ScreenSpaceReflections): the frame traces them (with TAA, its history
		// holding the previous frame), their targets and the prepass framebuffer writing the surface target, the trace's
		// pipeline and its binding sets by the history texture it reads, and the texture the scene binding sets name at SRV 18.
		bool m_ReflectionFrame = false;
		nvrhi::TextureHandle m_SurfaceTexture;
		nvrhi::TextureHandle m_ScreenReflectionTexture;
		nvrhi::FramebufferHandle m_SurfacePrepassFramebuffer;
		nvrhi::FramebufferHandle m_SurfaceStillFramebuffer; // Without the velocity target: planar reflections in frames without motion vectors
		nvrhi::ShaderHandle m_PrepassSurfacePixelShader;
		// Its form that marks light surfaces (ST_PREPASS_LIGHT_SURFACES), drawn in frames with a rect light (m_AreaLightsFrame)
		nvrhi::ShaderHandle m_PrepassSurfaceAreaPixelShader;
		nvrhi::ShaderHandle m_PrepassSurfaceStillPixelShader;
		nvrhi::BindingLayoutHandle m_ScreenReflectionLayout;
		nvrhi::ComputePipelineHandle m_ScreenReflectionPipeline;
		// The traces' forms that leave light surfaces out (ST_SSR_LIGHT_SURFACES), run in frames with a rect light
		// (m_AreaLightsFrame): frames without one run the plain forms, unchanged.
		nvrhi::ComputePipelineHandle m_ScreenReflectionLightSurfacePipeline;
		std::array<nvrhi::BindingSetHandle, 2> m_ScreenReflectionSets;
		nvrhi::ITexture* m_BoundScreenReflections = nullptr;
		// Spatial reflections (Reflections Spatial and SpatialHigh): whether the reflection resources made are theirs (the target
		// at SRV 18 is then full resolution, written by the resolve), the frame keeps its picture for the next frame's trace, the
		// trace's raw target, the full-resolution color copy of frames without TAA and its copy set, the pipelines and binding sets of the
		// trace and the resolve, and the picture the next frame reads: the frame that made it (RenderCount + 1), its scene and its pre-exposure.
		bool m_SpatialReflectionResources = false;
		bool m_ReflectionCopyFrame = false;
		nvrhi::TextureHandle m_TracedReflectionTexture;
		nvrhi::TextureHandle m_ReflectionColorTexture;
		nvrhi::TextureHandle m_ReflectionDepthTexture;   // The depth with its narrow gaps closed: what rays meet in frames with TAA
		nvrhi::TextureHandle m_ReflectionNearestTexture; // From which depth on a ray is in front of 8x8 pixels of it: what the march asks first
		nvrhi::BindingSetHandle m_ReflectionColorCopySet;
		nvrhi::BindingLayoutHandle m_SpatialReflectionLayout;
		// Of the frames without temporal anti-aliasing's offset and of those with it.
		std::array<nvrhi::ComputePipelineHandle, 2> m_SpatialReflectionPipelines;
		std::array<nvrhi::ComputePipelineHandle, 2> m_SpatialReflectionLightSurfacePipelines;
		// The pictures a spatial trace reads: the color copy, or one of the TAA history's two textures. The trace's set for each, the sets that
		// make the scene-color copy's first level of the history's, and the one the latest frame left for the next.
		static constexpr uint32_t c_ReflectionColorCopy = 0;
		static constexpr uint32_t c_ReflectionHistory = 1; // And 2, for m_HistoryTextures[1]
		std::array<nvrhi::BindingSetHandle, 3> m_SpatialReflectionSets;
		std::array<nvrhi::BindingSetHandle, 2> m_ReflectionLevelSets;
		uint32_t m_ReflectionSource = c_ReflectionColorCopy;
		nvrhi::BindingLayoutHandle m_ReflectionNearestLayout;
		nvrhi::ComputePipelineHandle m_ReflectionNearestPipeline;
		nvrhi::BindingSetHandle m_ReflectionNearestSet;
		nvrhi::BindingLayoutHandle m_ReflectionDepthLayout;
		nvrhi::ComputePipelineHandle m_ReflectionDepthPipeline;
		nvrhi::BindingSetHandle m_ReflectionDepthSet;
		nvrhi::BindingLayoutHandle m_ReflectionResolveLayout;
		nvrhi::ComputePipelineHandle m_ReflectionResolvePipeline;
		nvrhi::ComputePipelineHandle m_ReflectionResolveHalfPipeline; // Checkerboard's, whose trace has half the size
		nvrhi::BindingSetHandle m_ReflectionResolveSet;
		// Traced reflections: whether the scene and the quality ask for them on this device (then the ray tracing scene is kept, also
		// while it is not ready and the spatial ones show), whether the frame draws them, and whether the resources made are theirs.
		bool m_TracedReflectionsWanted = false;
		bool m_TracedReflectionFrame = false;
		bool m_TracedReflectionResources = false;
		nvrhi::TextureHandle m_ReflectionRayTexture;
		nvrhi::TextureHandle m_GatheredReflectionTexture;
		nvrhi::BindingLayoutHandle m_TraceReflectionLayout;
		std::array<nvrhi::ComputePipelineHandle, 3> m_TraceReflectionPipelines; // Hits without the field, with it, with its near probes too
		nvrhi::BindingSetHandle m_TraceReflectionSet;
		// The outdoor air along the rays (Effects/ReflectionAir.comp), in frames with haze or height fog.
		nvrhi::BindingLayoutHandle m_ReflectionAirLayout;
		nvrhi::ComputePipelineHandle m_ReflectionAirPipeline;
		nvrhi::BindingSetHandle m_ReflectionAirSet;
		// The passes that make a surface's lobe of its rays: the gather, the resolve and the spread.
		nvrhi::BindingLayoutHandle m_ReflectionGatherLayout;
		nvrhi::BindingLayoutHandle m_ReflectionFilterLayout; // The latter two's
		std::array<nvrhi::ComputePipelineHandle, 3> m_ReflectionFilterPipelines;
		std::array<nvrhi::BindingSetHandle, 3> m_ReflectionFilterSets;
		// Which rays go where (Effects/ReflectionRays.comp).
		nvrhi::BindingLayoutHandle m_ReflectionRaysLayout;
		nvrhi::ComputePipelineHandle m_ReflectionRaysPipeline;
		nvrhi::BindingSetHandle m_ReflectionRaysSet;
		// What the gather looks up on flat surfaces: the levels of the picture that their mirror rays make, and the light that it does not
		// hold (Effects/ReflectionPicture.comp, ReflectionFill.comp: a list of rays per tile of pixels, how long each is, and its light).
		nvrhi::TextureHandle m_ReflectionPictureTexture;
		nvrhi::TextureHandle m_ReflectionMissingTexture;
		nvrhi::TextureHandle m_ReflectionFillTilesTexture;
		nvrhi::TextureHandle m_ReflectionFillTexture;
		std::array<nvrhi::BindingLayoutHandle, 4> m_ReflectionPictureLayouts; // The first level's, made of the rays, the others' and the fill's two
		std::array<nvrhi::ComputePipelineHandle, 4> m_ReflectionPicturePipelines;
		std::vector<nvrhi::BindingSetHandle> m_ReflectionPictureSets; // A level each
		std::array<nvrhi::BindingSetHandle, 2> m_ReflectionFillSets;
		uint64_t m_ReflectionColorRender = 0;
		uint64_t m_ReflectionColorSceneId = 0;
		float m_ReflectionColorPreExposure = 1.0f;
		// The scene-color copy transmissive surfaces read (SRV 19): its format (B10G11R11, or RGBA16F without the extended
		// storage formats), the copy's pipeline and its binding sets, one per level, and the texture the scene binding sets name.
		nvrhi::TextureHandle m_SceneColorTexture;
		nvrhi::Format m_SceneColorFormat = nvrhi::Format::RGBA16_FLOAT;
		nvrhi::ShaderHandle m_SceneColorShader;
		nvrhi::BindingLayoutHandle m_SceneColorLayout;
		nvrhi::ComputePipelineHandle m_SceneColorPipeline;
		std::vector<nvrhi::BindingSetHandle> m_SceneColorSets;
		nvrhi::ITexture* m_BoundSceneColor = nullptr;
		// The motion debug view (DrawMotionView): its binding set names the velocity target and the depth.
		nvrhi::BindingLayoutHandle m_MotionViewLayout;
		nvrhi::BindingSetHandle m_MotionViewBindingSet;
		nvrhi::GraphicsPipelineHandle m_MotionViewPipeline;
		// The wireframe debug view (DrawWireframeView): its pixel shader and push constant layout (the line color), made by the
		// first frame that shows it; its pipelines are scene pipelines (Pass::Wireframe).
		nvrhi::ShaderHandle m_WireframePixelShader;
		nvrhi::BindingLayoutHandle m_WireframePushLayout;
		nvrhi::BindingSetHandle m_WireframePushBindingSet;
		uint32_t m_WireframeColor = 0; // The frame's SceneRenderOptions::WireframeColor, RGBA8 (red in the low byte)
		// The culled debug view (DrawCulledView): the GPU's culling's indirect arguments (24 vertices, an instance per entry) and
		// its list of entries (a proxy index and why it was culled, RenderData::c_CulledReasonShift), which the CPU path writes
		// itself from m_CulledProxies; the boxes' pipeline and its binding set (naming the scene copy's proxy records).
		nvrhi::BufferHandle m_CulledViewArguments;
		nvrhi::BufferHandle m_CulledViewList;
		std::vector<uint32_t> m_CulledProxies; // The CPU path's entries of the frame
		nvrhi::BindingLayoutHandle m_CulledViewLayout;
		nvrhi::GraphicsPipelineHandle m_CulledViewPipeline;
		nvrhi::BindingSetHandle m_CulledViewBindingSet;
		nvrhi::IBuffer* m_CulledViewBoundProxies = nullptr; // The proxy records and list m_CulledViewBindingSet names
		nvrhi::IBuffer* m_CulledViewBoundList = nullptr;
		// The shadows debug view (DrawShadowView): the overlay's and the count's pipelines, their binding sets (which name the
		// depth: released with the targets), the counts' buffer and the ring of their readbacks, each with the layout of the
		// frame it copied (made by the first frame that shows the view, kept with the renderer so a capture's counts survive
		// the release of its targets), and the newest statistics read.
		nvrhi::BindingLayoutHandle m_ShadowViewLayout;
		nvrhi::GraphicsPipelineHandle m_ShadowViewPipeline;
		nvrhi::BindingSetHandle m_ShadowViewBindingSet;
		nvrhi::ITexture* m_ShadowViewBoundMask = nullptr; // The sun's shadow mask (or white) m_ShadowViewBindingSet names
		nvrhi::BindingLayoutHandle m_ShadowViewCountLayout;
		nvrhi::ComputePipelineHandle m_ShadowViewCountPipeline;
		nvrhi::BindingSetHandle m_ShadowViewCountBindingSet;
		nvrhi::BufferHandle m_ShadowViewCountBuffer;
		struct ShadowViewReadback
		{
			Scope<BufferReadback> Readback;
			uint64_t Render = 0;
			glm::uvec2 ViewportSize = glm::uvec2(0);
			uint32_t ShadowMapSize = 0;
			uint32_t CascadeCount = 0;
			std::array<ShadowCascadeStats, RenderData::c_MaxCascades> Cascades = {};
		};
		std::array<ShadowViewReadback, c_GPURecordCount> m_ShadowViewReadbacks;
		uint32_t m_ShadowViewReadbackIndex = 0;
		bool m_ShadowViewReadbackRecorded = false; // The frame being recorded copies the counts (SubmitShadowViewReadback)
		ShadowViewStats m_ShadowViewStats;
		// Lighting debug views (RecordLightingView): the latest frame's view and the frame it was chosen in (RenderCount + 1); the
		// overlay's and the statistics' layouts and pipelines (made by the first frame of a view, kept for the renderer's life:
		// the capture renderer releases its targets after every picture); their binding sets (with the targets; the statistics'
		// names the irradiance map it was made with); the statistics buffer and a ring of readbacks, each with the frame, view and
		// sun illuminance it measured; the newest statistics.
		SceneLightingView m_LightingView = SceneLightingView::None;
		uint64_t m_LightingViewChosen = 0;
		nvrhi::BindingLayoutHandle m_LightingOverlayLayout;
		nvrhi::GraphicsPipelineHandle m_LightingOverlayPipeline;
		nvrhi::BindingSetHandle m_LightingOverlayBindingSet;
		nvrhi::BindingLayoutHandle m_LightingStatsLayout;
		nvrhi::ComputePipelineHandle m_LightingStatsPipeline;
		nvrhi::BindingSetHandle m_LightingStatsBindingSet;
		nvrhi::ITexture* m_LightingStatsIrradiance = nullptr;
		nvrhi::BufferHandle m_LightingStatsBuffer;
		struct LightingViewReadback
		{
			Scope<BufferReadback> Readback;
			uint64_t Render = 0;
			SceneLightingView View = SceneLightingView::None;
			float SunIlluminance = 0.0f;
		};
		static constexpr uint32_t c_LightingViewReadbacks = 3;
		std::array<LightingViewReadback, c_LightingViewReadbacks> m_LightingViewReadbacks;
		uint32_t m_LightingViewReadbackIndex = 0;
		bool m_LightingViewReadbackRecorded = false; // The frame being recorded copies the statistics (SubmitLightingViewReadback)
		std::optional<LightingViewStats> m_LightingViewStats;
		nvrhi::BindingLayoutHandle m_MotionCopyLayout;
		nvrhi::ComputePipelineHandle m_MotionCopyPipeline;
		nvrhi::BufferHandle m_MotionCopyListBuffer; // The elements a frame copies: the instances', then the joints'
		std::vector<uint32_t> m_MotionCopyList;
		std::vector<std::pair<uint32_t, uint32_t>> m_MotionRanges;
		// Per buffer (instances, palette) the copy's binding set and the buffers it names (source, list, destination).
		std::array<nvrhi::BindingSetHandle, 2> m_MotionCopySets;
		std::array<std::array<const nvrhi::IBuffer*, 3>, 2> m_MotionCopyBound = {};
		// The buffers the scene binding sets name at SRV 20 and 21: the history, or the scene's own without one.
		const nvrhi::IBuffer* m_BoundPreviousInstances = nullptr;
		const nvrhi::IBuffer* m_BoundPreviousPalette = nullptr;
		// Global illumination: its resources (made by the first frame that wants it, released by the first that does not),
		// whether the frame runs it, and the voxel levels the scene binding sets name at SRV 38-40.
		Scope<GlobalIlluminationResources> m_GI;
		bool m_GIFrame = false;
		// The frame's forward passes read the field: it is joined into the image (ReflectionParams.y) or a GI view shows it,
		// which samples it also where no field ran (weight 0: today's light). They draw with PipelineKey::Field.
		bool m_FieldFrame = false;
		// ...and the near probes, used this frame (GIFieldConstants::NearSize.w): the field forms' near twins (PipelineKey::NearProbes).
		bool m_NearFieldFrame = false;
		std::array<nvrhi::ITexture*, 12> m_BoundGITextures = {};
		// Ray tracing (SceneRendererRayTracing.cpp): made by the first frame that traces, let go by the first that does not.
		Scope<RayTracingScene> m_RayTracingScene;
		// Kept until the renderer goes: every pipeline that traces is made with its layout.
		Ref<const RayTracingPrograms> m_RayTracingPrograms;
		nvrhi::BindingLayoutHandle m_RayQueryLayout;
		nvrhi::ComputePipelineHandle m_RayQueryPipeline;
		nvrhi::ComputePipelineHandle m_RayQueryFieldPipeline; // Of frames that join global illumination's field
		nvrhi::ComputePipelineHandle m_RayQueryNearFieldPipeline; // ...and read its near probes
		nvrhi::BufferHandle m_RayQueryInputs;
		nvrhi::BufferHandle m_RayQueryResults;
		bool m_RayTracingFrame = false; // The frame has the scene ready to trace
		uint32_t m_RayTracingPause = 0; // Frames without rays before a scene that could not be made is tried again
		bool m_RayTracingFailed = false; // It could not be made the last time, which the log says once
		// After a failure (memory, most likely) the frames go on without rays for a while: making the whole scene again every frame
		// would cost the most exactly when there is the least.
		static constexpr uint32_t c_RayTracingPauseFrames = 120;
		RayTracingRefusal m_RayTracingRefusal = RayTracingRefusal::None;
		// The path-traced view (SceneRendererPathTracing.cpp): its image and samples, made by the first frame that traces paths and
		// let go by the first that does not; the pipelines are kept.
		struct PathTracingState
		{
			nvrhi::TextureHandle Accumulation;
			nvrhi::BindingSetHandle TraceSet; // Set 3 of the pipeline that traces
			// The lights paths meet (Include/PathLights.slang's u_PathLamps): the drawn ones but for effects' own, then the light
			// surfaces that show one.
			nvrhi::BufferHandle Lamps;
			std::vector<uint32_t> LampWords;
			std::vector<RenderData::LightRecord> LampRecords; // As the list was made of them
			uint32_t LampCount = 0;
			uint32_t LightSurfaces = 0;      // Where the words of the light surfaces start; 0: none shows a light
			uint64_t LampsVersion = 0;       // Changes when one of the lights does
			uint64_t LightsSceneId = 0;      // The scene's lights that were looked at last (RenderLights::GetVersion)
			uint64_t LightsVersion = 0;
			uint64_t LightsProxyVersion = 0; // RenderScene::GetProxyVersion, which the light surfaces follow
			nvrhi::BindingSetHandle ShowSet;
			nvrhi::FramebufferHandle Target;  // The HDR image alone
			glm::uvec2 Size = glm::uvec2(0);
			PathTracing::Progress Samples;
			PathTracing::Budget FrameBudget;
			uint64_t MeasuredRecord = 0; // The latest m_ResolvedGPURecord handed to FrameBudget
			bool Arriving = false;       // The latest frame's scene had new objects still on their way to the GPU
		};
		Scope<PathTracingState> m_PathTracing;
		nvrhi::BindingLayoutHandle m_PathTraceLayout;
		nvrhi::BindingLayoutHandle m_PathShowLayout;
		nvrhi::ComputePipelineHandle m_PathTracePipeline;
		nvrhi::ShaderHandle m_PathShowPixelShader;
		std::vector<std::pair<nvrhi::FramebufferInfo, nvrhi::GraphicsPipelineHandle>> m_PathShowPipelines;
		uint32_t m_PathTracingPause = 0; // Frames without the view before an image that could not be made is tried again
		bool m_PathTracingFailed = false; // It could not be made the last time, which the log says once
	};

}
