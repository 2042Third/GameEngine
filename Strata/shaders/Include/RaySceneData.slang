#ifndef STRATA_RAY_SCENE_DATA_SLANG
#define STRATA_RAY_SCENE_DATA_SLANG

// What the passes that build the ray tracing scene (RayTracing/BuildInstances.comp, RayTracing/BuildLightGrid.comp) and the
// shaders that trace it (Include/RayTracing.slang, Include/RayHit.slang) share. Layouts mirror Strata/Renderer/RayTracingData.h;
// keep them in sync.

// What a ray meets: bits of an instance's mask and of a record's flags, and the mask a ray is traced with.
#define ST_RAY_SOLID       1u  // Opaque and alpha-masked surfaces the view draws
#define ST_RAY_TRANSPARENT 2u  // Blended and transmissive surfaces the view draws; they never cast shadows
#define ST_RAY_SHADOW      4u  // Solid surfaces that cast shadows, for the sun, point and spot lights
#define ST_RAY_AREA_SHADOW 8u  // ...and for rect lights, whose own faces (light surfaces) cast none
#define ST_RAY_WORLD       16u // Every solid surface, also those the view hides: what the world's light bounces off
#define ST_RAY_WORLD_SHADOW 32u // Those of them that cast shadows
#define ST_RAY_WORLD_AREA_SHADOW 64u // ...and for rect lights, whose own faces cast none
#define ST_RAY_STAND_IN    128u // No surface: what fills an instance rays meet nothing of (RayInstanceParameters::StandInMesh). In no ray's mask

// Where those stand, relative to the camera, and how large: all at one place, so that a ray passes them with one box.
#define ST_RAY_STAND_IN_PLACE float3(0.31, -0.87, 0.43)
#define ST_RAY_STAND_IN_SCALE 1e-4

// RayRecord::Flags above the mask's eight bits.
#define ST_RAY_RECORD_MASK         0xFFu
#define ST_RAY_RECORD_ALPHA_MASK   0x100u
#define ST_RAY_RECORD_DOUBLE_SIDED 0x200u

// A submesh of an instance of the scene, by its place in u_Instances: the triangles rays meet it with.
struct RayRecord
{
	uint FirstIndex;  // Of its level of detail in the geometry pool's index buffer
	uint FirstVertex; // What its indices count from in the pool's vertex buffers
	uint Flags;
	uint Reserved;
};

// The lights near the viewer: three grids of ST_RAY_LIGHT_GRID_SIZE cells around the camera, each four times as coarse as the
// one before; a cell lists its strongest lights' records, the strongest first, ended by ST_RAY_NO_LIGHT when it has room left.
#define ST_RAY_LIGHT_LEVELS       3u
#define ST_RAY_LIGHT_CELL_LIGHTS  16u
#define ST_RAY_LIGHT_GRID_CELLS   2048u // 16 x 8 x 16
#define ST_RAY_NO_LIGHT           0xFFFFFFFFu
static const uint3 c_RayLightGridSize = uint3(16u, 8u, 16u);

// Where a cell's list starts in the grid's buffer.
uint GetRayLightCell(uint level, uint3 cell)
{
	return ((cell.z * c_RayLightGridSize.y + cell.y) * c_RayLightGridSize.x + cell.x + level * ST_RAY_LIGHT_GRID_CELLS) * ST_RAY_LIGHT_CELL_LIGHTS;
}

#endif
