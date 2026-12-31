#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>

// GPU data layouts of the GPU-driven path (GPU culling and indirect draws), shared with its shaders. Every struct is std430
// compatible (16-byte aligned vectors, no implicit padding).
namespace Strata::RenderData
{

	// A render proxy as the GPU's culling reads it (RenderSceneGPU's proxy buffer, by RenderScene proxy index). A record of
	// zeros draws nothing: proxies destroyed, and those whose upload is still to come.
	struct GPUProxy
	{
		glm::vec3 LocalMin = glm::vec3(0.0f); // RenderScene::GetLocalBounds (posed bounds for posed skinned proxies)
		uint32_t FirstInstance = 0;
		glm::vec3 LocalMax = glm::vec3(0.0f);
		uint32_t InstanceCount = 0;           // One instance per submesh; 0 until the mesh layout is known
		glm::vec3 WorldMin = glm::vec3(0.0f); // RenderScene::GetWorldBounds
		uint32_t MeshSlot = 0;                // RenderScene's mesh slot (0xFFFFFFFF: none)
		glm::vec3 WorldMax = glm::vec3(0.0f);
		// RenderProxyFlags in the low c_GPUProxyOverrideShift bits; above them the override material slot plus one (0: none,
		// or a slot beyond c_GPUProxyMaxOverrideSlot), which feedback requests before the mesh's layout gives the proxy
		// instances.
		uint32_t Flags = 0;
	};
	static_assert(sizeof(GPUProxy) == 64);
	constexpr uint32_t c_GPUProxyOverrideShift = 8;
	constexpr uint32_t c_GPUProxyMaxOverrideSlot = (1u << (32 - c_GPUProxyOverrideShift)) - 2;

	// A mesh's place in the geometry pool (GeometryPool's entry table, by GeometryHandle).
	struct GeometryEntry
	{
		uint32_t FirstVertex = 0;
		uint32_t FirstIndex = 0;
		uint32_t FirstSubmesh = 0; // In the submesh table
		uint32_t SubmeshCount = 0;
	};
	static_assert(sizeof(GeometryEntry) == 16);

	struct GeometrySubmesh
	{
		uint32_t BaseVertex = 0; // Relative to the mesh's first vertex
		uint32_t FirstLOD = 0;   // In the LOD table: the draw record of each level (GPU culling counts per record)
		uint32_t LODCount = 0;
		uint32_t Flags = 0;                    // c_GeometrySubmesh* bits
		glm::vec4 UVDensity = glm::vec4(0.0f); // xyz: Submesh::UVDensity (texture streaming's UV pixels, from feedback)
	};
	static_assert(sizeof(GeometrySubmesh) == 32);
	// The submesh's levels are chosen by their errors (MeshUtils::HasLODErrors; else by halving the screen fraction).
	constexpr uint32_t c_GeometrySubmeshLODErrors = 1u << 0;

	// A level of detail of a submesh: the draw record GPU culling counts instances per.
	struct GeometryLOD
	{
		uint32_t IndexOffset = 0; // Relative to the mesh's first index
		uint32_t IndexCount = 0;
		uint32_t BaseVertex = 0;  // Its submesh's, relative to the mesh's first vertex
		uint32_t Mesh = 0;        // The GeometryHandle the level belongs to (CullBuild reads the mesh's offsets from it)
		float RelativeError = 0.0f; // MeshUtils::GetRelativeLODError of the level's MeshLOD::Error (LODSelection::SelectLODByError)
		uint32_t Reserved0 = 0;
		uint32_t Reserved1 = 0;
		uint32_t Reserved2 = 0;
	};
	static_assert(sizeof(GeometryLOD) == 32);

	// What a renderer keeps per view instance for level-of-detail cross-fades (LODSelection::UpdateLODFade; the GPU-driven
	// path's u_LODFades holds the same records).
	struct LODFadeState
	{
		// The level (bits 0-3), the level fading out (4-7), the step (8-12, c_LODFadeFrames when no fade is under way) and the
		// fade frame number's low 19 bits (13-31). 0: no history.
		uint32_t Packed = 0;
		uint32_t EntityID = 0; // InstanceData::EntityID it was drawn for (an instance slot may change hands)
	};
	static_assert(sizeof(LODFadeState) == 8);

	// GPU culling (Scene/Cull.comp, CullShadow, CullBuild.comp; Include/Culling.slang mirrors these layouts).
	//
	// The mesh table (RenderSceneGPU) holds per mesh slot the GeometryHandle of the loaded mesh (0: none), with this bit for
	// meshes of the Skinned arena; the material flags per material slot these bits (0: not drawn).
	constexpr uint32_t c_CullMeshSkinnedArena = 1u << 31;
	constexpr uint32_t c_CullMaterialAvailable = 1u << 0;
	constexpr uint32_t c_CullMaterialDoubleSided = 1u << 1;
	constexpr uint32_t c_CullMaterialAlphaMask = 1u << 2;
	constexpr uint32_t c_CullMaterialTransparent = 1u << 3;
	constexpr uint32_t c_CullMaterialTextured = 1u << 4; // Names texture maps: feedback works out its UV pixels
	// Transmissive, always with c_CullMaterialTransparent (which leaves it to the CPU's transparent pass): drawn there as glass.
	constexpr uint32_t c_CullMaterialTransmissive = 1u << 5;
	// A box projection (MaterialUVProjection): its texture coordinates are meters, so feedback's UV pixels are its world pixels,
	// and its draws take the pixel shaders' box specialization (the buckets' box-projected bits, SceneDrawBatch::BoxProjected).
	constexpr uint32_t c_CullMaterialBoxProjected = 1u << 6;
	// Moving ripples (MaterialRipples): the view's draws take the box-projected ones' buckets and pipelines, whose shaders then hold
	// the ripples' code too (PipelineKey::MaterialForms), so that no other draw does.
	constexpr uint32_t c_CullMaterialRipples = 1u << 7;
	// A clear coat (MaterialGPU::HasClearcoat): the same, so that only coated draws' shaders hold the coat's code.
	constexpr uint32_t c_CullMaterialCoated = 1u << 8;
	constexpr uint32_t c_CullMaterialViewSpecialized = c_CullMaterialBoxProjected | c_CullMaterialRipples | c_CullMaterialCoated;

	// Visibility feedback (Scene/Cull.comp's counting passes, packed by CullFeedback.comp, read back frames later): how the
	// frame uses each mesh and material slot it touched. The use bits are SceneRenderer's request marks.
	constexpr uint32_t c_FeedbackView = 1u << 0;     // In the view
	constexpr uint32_t c_FeedbackHigh = 1u << 1;     // In the view above SceneRendererSpecification::HighPriorityScreenFraction
	constexpr uint32_t c_FeedbackPrefetch = 1u << 2; // Within SceneRendererSpecification::PrefetchDistance
	constexpr uint32_t c_FeedbackShadow = 1u << 3;   // Casts into a cascade
	// The touched-slot lists' header (mesh count, material count, two reserved words); the mesh slots follow, then (after
	// MeshSlotCount entries) the material slots.
	constexpr uint32_t c_FeedbackListHeader = 4;
	// A packed record: the header record (MeshRecords, MaterialRecords) first, then MeshSlotCount mesh records and
	// MaterialSlotCount material records, the touched ones first in each part.
	struct FeedbackRecord
	{
		uint32_t Slot = 0;
		uint32_t Use = 0;       // c_Feedback* bits
		float Pixels = 0.0f;    // The largest projected size in pixels of a drawable instance (0: none, e.g. not loaded)
		float UVPixels = 0.0f;  // Materials: the largest TextureStreamingPolicy::GetUVPixels of their textured instances
	};
	static_assert(sizeof(FeedbackRecord) == 16);

	// Draw buckets: one per pipeline state and vertex arena. A view bucket's index: mirrored (bit 0), double-sided (bit 1),
	// geometry (bits 2-3, c_CullGeometry*), the occlusion culling's second phase (bit 4: what the first phase did not draw,
	// found visible against the depth pyramid), box-projected, rippling or coated (bit 5: c_CullMaterialViewSpecialized, the pixel
	// shaders' specialization); shadow buckets follow the view's, c_CullShadowBucketsPerCascade per cascade, alpha-masked in bit 4,
	// the cascade's second phase in bit 5 and box-projected in bit 6 (alpha-masked casters only: the others run no pixel
	// shader); then the local shadow views' (point and spot lights), c_CullLocalShadowBucketsPerView per view of a batch of
	// at most c_CullMaxLocalShadowViews, alpha-masked in bit 4 and box-projected (alpha-masked only) in bit 5. Buckets the
	// frame cannot have get no storage: the bucket table maps the present ones to dense indices (c_CullNoBucket for the
	// others), so frames without box-projected materials have the buckets they had before them.
	constexpr uint32_t c_CullGeometryStatic = 0;       // Static arena, unskinned pipelines
	constexpr uint32_t c_CullGeometrySkinnedArena = 1; // Skinned arena drawn in its bind pose: unskinned pipelines
	constexpr uint32_t c_CullGeometrySkinned = 2;      // Skinned arena, posed: the skinned pipelines
	constexpr uint32_t c_CullViewBuckets = 64;
	constexpr uint32_t c_CullShadowBucketsPerCascade = 128;
	constexpr uint32_t c_CullMaxCascades = 5; // RenderData::c_MaxCascades
	constexpr uint32_t c_CullLocalShadowBucketsPerView = 64;
	constexpr uint32_t c_CullMaxLocalShadowViews = 12; // A batch of views: frames that draw more cull them a batch at a time
	constexpr uint32_t c_CullFirstLocalShadowBucket = c_CullViewBuckets + c_CullMaxCascades * c_CullShadowBucketsPerCascade;
	constexpr uint32_t c_CullBuckets = c_CullFirstLocalShadowBucket + c_CullMaxLocalShadowViews * c_CullLocalShadowBucketsPerView;
	constexpr uint32_t c_CullNoBucket = ~0u;

	constexpr uint32_t c_CullViewBoxProjected = 32; // A view bucket's bit for the specialized draws: box-projected, rippling or coated

	constexpr uint32_t MakeViewBucket(bool mirrored, bool doubleSided, uint32_t geometry, bool secondPhase = false, bool boxProjected = false)
	{
		return (mirrored ? 1u : 0u) | (doubleSided ? 2u : 0u) | (geometry << 2) | (secondPhase ? 16u : 0u) | (boxProjected ? c_CullViewBoxProjected : 0u);
	}

	constexpr uint32_t c_CullShadowAlphaMask = 16;    // A shadow bucket's alpha-masked bit
	constexpr uint32_t c_CullShadowSecondPhase = 32;  // A shadow bucket's second-phase bit
	constexpr uint32_t c_CullShadowBoxProjected = 64; // A shadow bucket's box-projected bit (with c_CullShadowAlphaMask)
	constexpr uint32_t c_CullLocalShadowBoxProjected = 32; // A local shadow bucket's box-projected bit (with c_CullShadowAlphaMask)

	constexpr uint32_t MakeShadowBucket(uint32_t cascade, bool mirrored, bool doubleSided, uint32_t geometry, bool alphaMask, bool secondPhase = false,
		bool boxProjected = false)
	{
		return c_CullViewBuckets + cascade * c_CullShadowBucketsPerCascade + MakeViewBucket(mirrored, doubleSided, geometry)
			+ (alphaMask ? c_CullShadowAlphaMask : 0u) + (secondPhase ? c_CullShadowSecondPhase : 0u) + (boxProjected ? c_CullShadowBoxProjected : 0u);
	}

	// The bucket of a local shadow view's draws: its place in its batch (`view`), then as a view bucket, alpha-masked in bit 4 and
	// box-projected in bit 5.
	constexpr uint32_t MakeLocalShadowBucket(uint32_t view, bool mirrored, bool doubleSided, uint32_t geometry, bool alphaMask, bool boxProjected = false)
	{
		return c_CullFirstLocalShadowBucket + view * c_CullLocalShadowBucketsPerView + MakeViewBucket(mirrored, doubleSided, geometry)
			+ (alphaMask ? c_CullShadowAlphaMask : 0u) + (boxProjected ? c_CullLocalShadowBoxProjected : 0u);
	}

	// A local shadow view as the GPU's culling tests it (u_LocalShadowViews, Include/Culling.slang): the CPU's decisions for a
	// view (SceneRendererLocalShadows.cpp) on the same values.
	struct CullLocalShadowView
	{
		glm::vec4 Planes[6] = {};                    // Its frustum, camera-relative, inward
		glm::vec4 Light = glm::vec4(0.0f);           // xyz: the light's world position (screen fractions), w: its range
		glm::vec4 RelativeLight = glm::vec4(0.0f);   // xyz: the light's camera-relative position (the range test), w: the near plane
		// x: tan(half the view's field of view), y: its tile's texels, z: LODSelection::GetErrorThreshold for a viewport of the
		// tile's height, w: 1 for an area light's view, which leaves light surfaces (RenderProxyFlags::LightSurface) out
		glm::vec4 Parameters = glm::vec4(0.0f);
	};
	static_assert(sizeof(CullLocalShadowView) == 9 * 16);

	// The visibility buffer's bits per proxy (occlusion culling), two sets alternating frame by frame (CullConstants::
	// VisibilityParity: the previous frame's): the view's bit `parity`, and each cascade's bit c_VisibilityCascadeShift +
	// c_CullMaxCascades * parity + cascade.
	constexpr uint32_t c_VisibilityCascadeShift = 2;

	// What a frame's culling tests and sizes (a constant buffer, std140).
	struct CullConstants
	{
		glm::vec4 Planes[6] = {};                    // The view frustum in camera-relative space, inward (Frustum::GetPlanes)
		glm::vec4 CameraPosition = glm::vec4(0.0f);  // xyz; w: 1 for orthographic cameras
		// x: LODThreshold, y: tan(vertical FOV / 2) (perspective) or the vertical extent (orthographic), z: the near plane,
		// w: the smallest projected size drawn in pixels (0: no screen-size culling)
		glm::vec4 LODParameters = glm::vec4(0.0f);
		// x: viewport height in pixels, y: the near distance texture streaming measures from (TextureStreamingPolicy::
		// ViewScale::Near), z: the prefetch distance (0: none), w: SceneRendererSpecification::HighPriorityScreenFraction
		glm::vec4 ViewParameters = glm::vec4(0.0f);
		glm::mat4 LightView = glm::mat4(1.0f);
		glm::mat4 ViewProjection = glm::mat4(1.0f);  // The view's (camera-relative), for the occlusion test's screen rectangles
		// x, y: the depth buffer's size in pixels (the depth pyramid's level 0 is half of it), z: the pyramid's levels,
		// w: 1 when the view is occlusion culled
		glm::vec4 OcclusionParameters = glm::vec4(0.0f);
		// Light view space relative to the camera's position in it (as the culling's positions are): min.xy, max.xy
		glm::vec4 CascadeBoxes[c_CullMaxCascades] = {};
		glm::vec4 CascadeParameters[c_CullMaxCascades] = {}; // x: the far side's z (relative), y: the smallest light-space extent drawn
		uint32_t ProxyCount = 0;
		uint32_t CascadeCount = 0;
		uint32_t LODCapacity = 0;        // LOD records (GeometryPool::GetLODCapacity): records per bucket in the count arrays
		uint32_t MeshSlotCount = 0;
		uint32_t MaterialSlotCount = 0;
		uint32_t DrawListCapacity = 0;
		uint32_t ArgumentsPerBucket = 0; // Draw arguments per dense bucket
		uint32_t BucketCount = 0;        // Dense buckets
		uint32_t ViewBucketCount = 0;    // Of those, the view's (they come first)
		// 1 where the draws read a bucket's first slots only (without a GPU-written count): records beyond them are counted
		// as overflow. Each dense bucket's slots follow the bucket table's c_CullBuckets entries.
		uint32_t DrawsBounded = 0;
		uint32_t Feedback = 0;               // 1: the counting passes write visibility feedback
		uint32_t FirstPhaseViewBuckets = 0;  // Of the view's dense buckets, the first phase's (they come first)
		uint32_t VisibilityParity = 0;       // Which bit of the visibility buffer holds the previous frame's (0 or 1)
		float LODErrorThreshold = 0.0f;      // LODSelection::GetErrorThreshold of the view (LODCriteria::ErrorThreshold)
		uint32_t LODFadeFrame = 0;           // The frame's number for level-of-detail cross-fades (LODSelection::UpdateLODFade)
		uint32_t LODFade = 0;                // 1: levels of detail cross-fade (SceneRendererSpecification::FadeLevelsOfDetail)
		// 1 when the cascades are occlusion culled: the first phase draws into each what it held in the previous frame, a depth
		// pyramid per cascade of that tests the other casters, and the second phase draws those found visible.
		uint32_t ShadowOcclusion = 0;
		uint32_t SecondPhaseShadowBuckets = 0; // The dense index of the cascades' first second-phase bucket (BucketCount without)
		uint32_t ShadowMapSize = 0;            // Each cascade's texels each way (the cascade pyramids' level 0 is a quarter of it)
		uint32_t ShadowPyramidLevels = 0;
		// The cascades (a bit each) that keep their shadow map layer from the previous frame (SceneRendererSpecification::
		// CacheShadowCascades): nothing is drawn into them, though their casters still fit their depth ranges.
		uint32_t CachedCascades = 0;
		// The dense index of the first local shadow view bucket (they come last; BucketCount without)
		uint32_t FirstLocalBucket = 0;
		// 1 while the frame shows the culled debug view: the view's counting passes record each proxy they leave out by its size
		// or behind what the view draws (u_CulledViewList, an entry each: c_CulledReasonShift).
		uint32_t CulledView = 0;
		// The frame's ProxyVisibilityFilter (SceneRenderOptions::ExcludeProxyBits, RequireProxyBits): proxies whose visibility
		// bits (RenderSceneGPU's visibility buffer, by proxy) meet ExcludeProxyBits or lack a bit of RequireProxyBits are left
		// out of the view, the cascades and the local shadow views, and give no feedback (both 0: none, no bits read).
		uint32_t ExcludeProxyBits = 0;
		uint32_t RequireProxyBits = 0;
		uint32_t Reserved[3] = {};
	};
	static_assert(sizeof(CullConstants) == 6 * 16 + 3 * 16 + 64 + 64 + 16 + 2 * c_CullMaxCascades * 16 + 64 + 3 * 16);

	// An entry of the culled debug view's list (SceneRenderOptions::ShowCulled): the proxy's index in its low bits, above
	// c_CulledReasonShift why the frame left it out (Scene/Cull.comp's ST_CULLED_* and Overlay/CulledView.vert agree).
	constexpr uint32_t c_CulledReasonShift = 30;
	constexpr uint32_t c_CulledBySize = 1;      // In the frustum, below RendererQualitySettings::MinProjectedPixels
	constexpr uint32_t c_CulledByOcclusion = 2; // In the frustum, hidden behind what the view drew (not drawn this frame)
	// The culled view draws a box of a proxy culled by its size at least this many pixels across its diagonal (a cube's edges
	// then about 3.5 pixels long, 6 over the square root of 3), so that it can be seen.
	constexpr float c_CulledViewMinPixels = 6.0f;

	// What a frame's culling counted (read back frames later: SceneRendererGPUStats).
	struct CullCounters
	{
		uint32_t ViewInstances = 0;    // Opaque and alpha-masked instances drawn in the view (transparent ones are the CPU's)
		uint32_t ShadowInstances = 0;  // Instances drawn into cascades, summed over cascades
		uint32_t ViewDraws = 0;        // Records drawn (instanced draws) in the view and into the cascades
		uint32_t ShadowDraws = 0;
		uint32_t VisibleProxies = 0;   // Proxies passing the view's frustum and size tests
		uint32_t SubTexelCasters = 0;  // Casters left out of cascades in which they span less than a texel
		uint32_t DrawListUsed = 0;     // Entries of the draw list
		uint32_t Overflow = 0;         // Instances the draw list or the arguments had no room for (not drawn)
		uint32_t TrianglesLow = 0;     // View triangles, the low and the high 32 bits
		uint32_t TrianglesHigh = 0;
		uint32_t SkinnedInstances = 0; // Posed skinned instances drawn in the view
		uint32_t SizeCulled = 0;       // Proxies in the frustum smaller than RendererQualitySettings::MinProjectedPixels
		uint32_t InstancesPerLOD[8] = {}; // View instances per level of detail, the last counting all higher levels
		uint32_t Occluded = 0;         // Proxies in the frustum hidden behind what the view draws (the second phase's test)
		uint32_t VisibleLights = 0;    // Point and spot lights in the view (Scene/LightCompact.comp: the GPU-driven path's lights)
		uint32_t DrawnLights = 0;      // Point and spot lights that are drawn somewhere (in the view or not)
		uint32_t OccludedCasters = 0;  // Casters hidden in a cascade behind what it draws, summed over cascades (its second phase's test)
		uint32_t SecondPhaseShadowDraws = 0; // Of ShadowDraws, the cascades' second phase's
		uint32_t LocalShadowInstances = 0;   // Instances drawn into local shadow views, summed over views
		uint32_t LocalShadowDraws = 0;       // Records drawn into local shadow views
		uint32_t VisibleAreaLights = 0;      // Of VisibleLights, the rect lights
		uint32_t OccludedTrianglesLow = 0;   // Of OccludedCasters in the cascades the frame drew (SceneRendererGPUStats::OccludedCasterTriangles), low and high 32 bits
		uint32_t OccludedTrianglesHigh = 0;
		uint32_t Reserved[2] = {};
	};
	static_assert(sizeof(CullCounters) == 128);
	// Include/Lights.slang's ST_COUNTER_VISIBLE_LIGHTS and ST_COUNTER_DRAWN_LIGHTS.
	static_assert(offsetof(CullCounters, VisibleLights) == 21 * sizeof(uint32_t) && offsetof(CullCounters, DrawnLights) == 22 * sizeof(uint32_t));
	// Include/Culling.slang's ST_COUNTER_OCCLUDED_CASTERS.
	static_assert(offsetof(CullCounters, OccludedCasters) == 23 * sizeof(uint32_t));
	// Include/Culling.slang's ST_COUNTER_SECOND_PHASE_SHADOW_DRAWS, ST_COUNTER_LOCAL_SHADOW_INSTANCES and ST_COUNTER_LOCAL_SHADOW_DRAWS.
	static_assert(offsetof(CullCounters, SecondPhaseShadowDraws) == 24 * sizeof(uint32_t));
	static_assert(offsetof(CullCounters, LocalShadowInstances) == 25 * sizeof(uint32_t) && offsetof(CullCounters, LocalShadowDraws) == 26 * sizeof(uint32_t));
	// Include/Lights.slang's ST_COUNTER_VISIBLE_AREA_LIGHTS.
	static_assert(offsetof(CullCounters, VisibleAreaLights) == 27 * sizeof(uint32_t));
	// Include/Culling.slang's ST_COUNTER_OCCLUDED_TRIANGLES_LOW and ST_COUNTER_OCCLUDED_TRIANGLES_HIGH.
	static_assert(offsetof(CullCounters, OccludedTrianglesLow) == 28 * sizeof(uint32_t) && offsetof(CullCounters, OccludedTrianglesHigh) == 29 * sizeof(uint32_t));

}
