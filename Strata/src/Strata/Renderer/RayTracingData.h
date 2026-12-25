#pragma once

#include <glm/glm.hpp>

#include <cstdint>

// GPU data layouts of the ray tracing scene (RayTracingScene), shared with its shaders: Include/RaySceneData.slang and
// Include/RayTracing.slang mirror them. Every struct is std430 compatible.
namespace Strata::RenderData
{

	// What a ray meets: bits of an instance's mask, of a record's flags, and the mask a ray is traced with (ST_RAY_*).
	constexpr uint32_t c_RaySolid = 1u << 0;       // Opaque and alpha-masked surfaces the view draws
	constexpr uint32_t c_RayTransparent = 1u << 1; // Blended and transmissive surfaces the view draws; they never cast shadows
	constexpr uint32_t c_RayShadow = 1u << 2;      // Solid surfaces that cast shadows, for the sun, point and spot lights
	constexpr uint32_t c_RayAreaShadow = 1u << 3;  // ...and for rect lights, whose own faces (light surfaces) cast none
	constexpr uint32_t c_RayWorld = 1u << 4;       // Every solid surface, also those the view hides: what the world's light bounces off
	constexpr uint32_t c_RayWorldShadow = 1u << 5; // Those of them that cast shadows
	constexpr uint32_t c_RayWorldAreaShadow = 1u << 6; // ...and for rect lights, whose own faces cast none
	constexpr uint32_t c_RayStandIn = 1u << 7; // No surface: what fills an instance rays meet nothing of (RayInstanceParameters::StandIn). In no ray's mask

	// Where those stand, relative to the camera, and how large.
	constexpr glm::vec3 c_RayStandInPlace = glm::vec3(0.31f, -0.87f, 0.43f);
	constexpr float c_RayStandInScale = 1e-4f;

	// RayRecord::Flags above the mask's eight bits.
	constexpr uint32_t c_RayRecordMask = 0xFFu;
	constexpr uint32_t c_RayRecordAlphaMask = 1u << 8;
	constexpr uint32_t c_RayRecordDoubleSided = 1u << 9;

	// A submesh of an instance of the scene, by its place in RenderScene's instances: the triangles rays meet it with. A top-level
	// instance's own number (nvrhi::rt::InstanceDesc::instanceID) is its proxy's first instance, a hit's geometry index the
	// submesh: their sum is the record's place, and the instance's.
	struct RayRecord
	{
		uint32_t FirstIndex = 0;  // Of its level of detail in the geometry pool's index buffer
		uint32_t FirstVertex = 0; // What its indices count from in the pool's vertex buffers
		uint32_t Flags = 0;       // c_Ray* bits
		uint32_t Reserved = 0;
	};
	static_assert(sizeof(RayRecord) == 16);

	// What rays meet of a mesh of the scene, by its mesh slot (RenderScene::GetMeshSlot): the acceleration structure of the level
	// of detail chosen for it. Address 0: nothing yet.
	struct RayMesh
	{
		uint32_t AddressLow = 0;
		uint32_t AddressHigh = 0;
		uint32_t Geometry = 0; // The GeometryHandle the structure is of: another in the scene's mesh table is a mesh loaded since
		uint32_t Level = 0;

		bool operator==(const RayMesh&) const = default;
	};
	static_assert(sizeof(RayMesh) == 16);

	// What rays meet of a skinned proxy (RayTracingCharacters), by ascending proxy: a structure and posed vertices of its own.
	// Skinned proxies without one are passed through.
	struct RayCharacter
	{
		uint32_t Proxy = 0;
		uint32_t AddressLow = 0;
		uint32_t AddressHigh = 0;
		uint32_t Geometry = 0;    // The GeometryHandle of its mesh in the skinned arena, as RayMesh::Geometry
		uint32_t FirstVertex = 0; // Its posed vertices in the static arena
		uint32_t Level = 0;
		uint32_t Reserved[2] = {};

		bool operator==(const RayCharacter&) const = default;
	};
	static_assert(sizeof(RayCharacter) == 32);

	// RayTracing/BuildInstances.comp's push constants.
	struct RayInstanceParameters
	{
		glm::vec3 CameraPosition = glm::vec3(0.0f);
		float Reach = 0.0f;           // Proxies farther from the camera are left out (0: none are)
		uint32_t ProxyCount = 0;      // Top-level instances written: one per proxy
		uint32_t MeshCount = 0;       // Entries of the ray meshes
		uint32_t ExcludeBits = 0;     // ProxyVisibilityFilter
		uint32_t RequireBits = 0;
		float MinAngle = 0.0f;        // Proxies whose bounding sphere is seen under a smaller radius (radians) are left out (0: none are)
		uint32_t InstanceCapacity = 0; // Of the scene's instances and the records
		uint32_t CharacterCount = 0;   // Entries of the ray characters
		// Whose structure fills the instances rays meet nothing of: a mesh slot, or from MeshCount on a ray character. None (after
		// the last character): they have no structure.
		uint32_t StandIn = ~0u;
	};
	static_assert(sizeof(RayInstanceParameters) == 48);

	// The lights near the viewer: c_RayLightLevels grids of c_RayLightGridSize cells around the camera, the first of
	// c_RayLightCellMeters and each four times as coarse as the one before. A cell lists its strongest lights' records, the
	// strongest first, ended by c_RayNoLight when it has room left.
	constexpr uint32_t c_RayLightLevels = 3;
	constexpr uint32_t c_RayLightCellLights = 16;
	constexpr glm::uvec3 c_RayLightGridSize = glm::uvec3(16, 8, 16);
	constexpr uint32_t c_RayLightGridCells = 16 * 8 * 16;
	constexpr float c_RayLightCellMeters = 4.0f;
	constexpr uint32_t c_RayNoLight = 0xFFFFFFFFu;

	// RayTracing/BuildLightGrid.comp's push constants. Places are relative to the grid's anchor, a world position whose
	// coordinates are whole cells of the coarsest level: the lists depend on the lights and the camera's cell alone.
	struct RayLightGridParameters
	{
		glm::vec4 Anchor = glm::vec4(0.0f);                   // xyz: world position
		glm::vec4 Levels[c_RayLightLevels] = {};              // xyz: a level's minimum corner from the anchor, w: its cells' size
		glm::uvec4 Counts = glm::uvec4(0u);                   // x: light records
	};
	static_assert(sizeof(RayLightGridParameters) == 80);

	// What shaders that trace read beside the structures (Include/RayTracing.slang's u_RayScene).
	struct RaySceneConstants
	{
		// x: how far from the camera rays still meet anything (0: no limit), y: how far the level of detail rays meet may lie off a
		// surface's full detail (meters; 0 when every structure is of full detail), z: 1 when the light grid is there
		glm::vec4 Reach = glm::vec4(0.0f);
		glm::vec4 LightAnchor = glm::vec4(0.0f);              // xyz: the camera's position from the light grid's anchor
		glm::vec4 LightLevels[c_RayLightLevels] = {};         // As RayLightGridParameters::Levels
	};
	static_assert(sizeof(RaySceneConstants) == 80);

	// A ray of SceneRenderOptions::RayTracing's Queries (Debug/ShadeRays.comp), from a camera-relative origin.
	struct RayQueryInput
	{
		glm::vec3 Origin = glm::vec3(0.0f);
		float MinDistance = 0.0f;
		glm::vec3 Direction = glm::vec3(0.0f, 0.0f, -1.0f); // Unit
		float MaxDistance = 1000.0f;
		uint32_t Mask = c_RaySolid;
		uint32_t Flags = 0;         // c_RayQuery*
		uint32_t MaxCandidates = 4; // Alpha tests before a masked surface counts as solid
		float ConeSpread = 0.0f;    // How much a ray's footprint widens per meter
		uint32_t LightFlags = 0;    // c_HitLight*, and what else Include/RayHit.slang's HitLighting holds
		uint32_t MaxLamps = 0;
		uint32_t ShadowedLamps = 0;
		uint32_t ShadowMask = c_RayShadow;
		glm::vec2 SunSample = glm::vec2(0.0f);
		glm::vec2 LampSample = glm::vec2(0.0f);
		uint32_t ShadowFlags = 0;       // c_RayQueryForceOpaque or 0
		uint32_t ShadowCandidates = 4;
		float ShadowSpread = 0.0f;
		uint32_t Padding = 0;
	};
	static_assert(sizeof(RayQueryInput) == 96);

	constexpr uint32_t c_RayQueryCullBackFaces = 1u << 0;  // Meet single-sided surfaces from their front only, as the view does (ST_RAY_CULL_BACK_FACES)
	constexpr uint32_t c_RayQueryForceOpaque = 1u << 1;    // Alpha-masked surfaces stop rays whole (ST_RAY_FORCE_OPAQUE)
	constexpr uint32_t c_RayQueryAnyHit = 1u << 2;         // Only whether anything is on the way: Distance 0 or below 0

	// What a hit is lit by (Include/RayHit.slang's ShadeHit, ST_HIT_LIGHT_*).
	constexpr uint32_t c_HitLightSun = 1u << 0;
	constexpr uint32_t c_HitLightSunShadow = 1u << 1;
	constexpr uint32_t c_HitLightEmission = 1u << 2;
	constexpr uint32_t c_HitLightIndirect = 1u << 3; // Global illumination's field where it is joined, else reflection probes and the sky
	constexpr uint32_t c_HitLightSpecular = 1u << 4; // Highlights and reflections at the hit, from the probes and the sky

	struct RayQueryResult
	{
		glm::vec3 Position = glm::vec3(0.0f); // Camera-relative
		float Distance = -1.0f;               // Below 0: nothing was hit
		glm::vec3 GeometricNormal = glm::vec3(0.0f); // Toward the ray's side
		uint32_t EntityID = 0;                // As the ID buffer holds it (entity handle + 1)
		glm::vec3 Normal = glm::vec3(0.0f);   // The shading normal
		uint32_t Instance = 0;                // The hit's record
		glm::vec3 Albedo = glm::vec3(0.0f);
		uint32_t Primitive = 0;
		glm::vec3 Emission = glm::vec3(0.0f);
		float Roughness = 0.0f;
		glm::vec3 Radiance = glm::vec3(0.0f); // What the surface sends back along the ray (absolute luminance); the sky's for a miss
		float Metallic = 0.0f;
		float OriginOffset = 0.0f;            // How far off the surface a ray leaving it starts (meters)
		uint32_t FrontFace = 0;
		glm::vec2 Barycentrics = glm::vec2(0.0f); // Of the triangle's second and third vertex

		bool IsHit() const { return Distance >= 0.0f; }
	};
	static_assert(sizeof(RayQueryResult) == 112);

}
