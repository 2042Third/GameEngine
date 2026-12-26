#pragma once

#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Scene/Entity.h"

#include <glm/ext/vector_int3_sized.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The scenes indirect light is measured on (DeveloperGuide "Global illumination"): a yard with a hut, a fence and a field of
// grass cards, and the look-dev room, with the camera paths that strafe them. The look-dev project mirrors them
// (Tools/LookDev/LookDevScene.json, scenes Yard and Grass): change both.
namespace Strata::Tests
{

	struct YardOptions
	{
		bool Fence = true;        // 34 posts and two rails 17 m long in the strafe's foreground
		uint32_t GrassCards = 0;  // Alpha-masked cards of blades in front of the fence (the grass scene: 500)
		float LanternPower = 1.0f; // Scales the two lanterns' emission
	};

	// The yard (the audit's CPU model's scene, in meters, y up): 60 x 60 m of ground, a plaster hut 6 x 5 m with a door, a
	// window and a roof, barrels, crates, a covered car, boulders, the fence and two lanterns, under a shadowed sun and a
	// procedural sky; with AddNeutralPostProcess (no ambient occlusion, no multi-bounce: the measured light is the indirect
	// light alone).
	void BuildYard(Scene& scene, SceneTestAssets& assets, const YardOptions& options = {});

	// The look-dev room (LookDevScene.json's Room entities on its ground): plaster walls, floor and ceiling with a window to
	// the south, a box, a ball and a shadowed point lamp, under the look-dev scene's sun and atmosphere; neutral post-processing.
	void BuildRoom(Scene& scene, SceneTestAssets& assets);

	// The look-dev room's shell lit by the sun alone, for bounce light measured against a reference: the Room Floor, Ceiling and
	// Wall entities of LookDevScene.json on its ground (its box, ball and lamp left out; Tools/LookDev/LookDevScene.json's scenes
	// SunRoom and SealedRoom mirror it: change both; they keep the default tone mapping and exposure to be looked at, and turn
	// ambient occlusion off as AddNeutralPostProcess does, so the gi view shows the field alone), under a sun whose light enters
	// through the south window and lights a patch
	// of the floor, and no sky. Every light on the room's surfaces then comes from that patch, the window's sunlit sill and
	// reveals and the sunlit ground the window shows, which SunRoomReference integrates exactly.
	struct SunRoomOptions
	{
		glm::vec3 SunDirection = glm::vec3(0.0f, -1.0f, 0.0f); // The direction the sunlight travels (SunRoomDirection)
		float SunIlluminance = 100000.0f;                      // Lux, as the look-dev sun
		glm::vec3 FloorAlbedo = glm::vec3(0.58f);              // The look-dev plaster
		bool SealWindow = false;                               // A 0.2 m plaster box fills the window
		glm::vec3 Offset = glm::vec3(0.0f);                    // Moves the room (not the ground): probe planes cut its walls elsewhere
		bool PairedRoom = false;                               // A sealed room B east of it, sharing its east wall
		bool Hall = false;                                     // A 16 x 16 m hall with the room's walls and window instead (no room B)
		glm::vec3 AmbientColor = glm::vec3(0.0f);              // A constant sky of this luminance (nits) when not zero
	};

	// A box of the sun room: its corners and diffuse albedo.
	struct RoomBox
	{
		glm::dvec3 Minimum;
		glm::dvec3 Maximum;
		glm::vec3 Albedo;
		bool Ground = false; // The ground plane (its top face at y = 0), not a cube
	};

	// LookDevScene.json's Room Floor, Ceiling and Walls (centers and sizes there) on its 60 x 60 m ground, with the options'
	// seal, offset and paired room: the boxes BuildSunRoom makes.
	std::vector<RoomBox> GetSunRoomBoxes(const SunRoomOptions& options);

	// The direction a sun light rotated by (pitch, yaw, 0) degrees sends its light, as the look-dev scene rotates its sun
	// (-40, 30, 0).
	glm::vec3 SunRoomDirection(float pitch, float yaw);
	// SunIlluminance 0 builds no sun.
	void BuildSunRoom(Scene& scene, SceneTestAssets& assets, const SunRoomOptions& options);
	// The reference for the room's bounce light at a point of a surface with the given normal, independent of the renderer: the
	// irradiance over pi (what a white diffuse surface there reflects) from the sunlit surfaces it sees, by numeric integration
	// over `strata` x `strata` cosine-weighted directions traced against the room's boxes (each hit's radiance its albedo times
	// the sun's irradiance there, if the sun reaches it, over pi). One bounce: surfaces the sun does not reach send nothing.
	glm::vec3 SunRoomReference(const SunRoomOptions& options, const glm::vec3& point, const glm::vec3& normal, uint32_t strata = 128);
	// The reference's radiance of a surface point the sun lights directly (albedo times the sun's irradiance over pi, 0 in its
	// shadow): what the lit image shows of a diffuse surface there.
	glm::vec3 SunRoomRadiance(const SunRoomOptions& options, const glm::vec3& point, const glm::vec3& normal);

	// The rooms of wave 10's game-making audits, made in code for the GI's measures (Docs/DeveloperGuide.md, "Global
	// illumination": Measures and references), each with the box F1's Fit to Room puts around it: its faces in the middle of the
	// walls, the floor and the ceiling, `BlendDistance` 80% of the thinnest one's half thickness, BoxProjection on. Plain diffuse
	// materials of the audits' textures' mean colors (the triangle tracer takes no textures), a sun and a procedural sky without
	// its disk (AddAuditSky), neutral post-processing. The probe starts without a capture (the audit test bakes it one).
	struct AuditRoom
	{
		glm::vec3 Minimum { 0.0f };     // The inside of the room (its walls' inner faces, floor and ceiling)
		glm::vec3 Maximum { 0.0f };
		glm::vec3 BoxMinimum { 0.0f };  // The fitted box: the walls', the floor's and the ceiling's middles
		glm::vec3 BoxMaximum { 0.0f };
		float BlendDistance = 0.0f;
		Entity Probe;                   // The fitted reflection probe (no capture yet); null when the room was built without it
		glm::vec3 NearCamera { 0.0f };  // Looking at the far wall from 3.5 m and from 11.5 m (outside, through the doorway when
		glm::vec3 FarCamera { 0.0f };   // the room is shorter), at 1.7 m above the floor
		glm::vec3 CameraTarget { 0.0f };
	};
	// The ruin of the action audit (KnightsRuin's Main.stscene): inside 11.2 x 9.2 m (12 x 10 m outside) and 3.85 m high, 0.4 m
	// brick walls and a 0.4 m rock roof on a 0.15 m wooden floor slab on the grass, a doorway 2.4 x 2.6 m in the south wall
	// (z -16.2) and a window 3 x 1.4 m in the east wall (x 5.8), under a 100,000 lux sun 28 degrees up in the east-south-east
	// that shines in through the window.
	AuditRoom BuildRuin(Scene& scene, SceneTestAssets& assets, bool fittedProbe = true);
	// Room 1 of the puzzle audit (Threshold's Room1.stscene): inside 12 x 12 x 4 m, 0.3 m concrete walls, floor and ceiling, one
	// window 5 x 1.3 m high in the east wall (its door shut: a wall), a golden-hour sun 12 degrees up in the south that does not
	// shine in, so the sky through the window lights the room.
	AuditRoom BuildPuzzleRoom(Scene& scene, SceneTestAssets& assets, bool fittedProbe = true);
	// A room of 0.2 m plaster walls and roof on the ground (gate line 3's thin walls), inside 6 x 7 x 3 m (x -3 to 3, z -4 to 3),
	// a doorway 2 x 2.2 m in its south wall, under a sun 35 degrees up in the south-west that lights its west wall's outside and
	// reaches in through the doorway. No probe.
	void BuildThinWallRoom(Scene& scene, SceneTestAssets& assets);
	// The audit rooms' sky: the procedural gradient of the yard's colors at a clear day's luminance (about 6,600 nits at the
	// horizon), without the sun's disk.
	void AddAuditSky(Scene& scene, float intensity = 7000.0f);

	// The fence strafe: from (-3.5, 1.7, -9.5) toward (2.5, 1.0, -0.5), both moving +x by 0.02 m times `speed` a frame, a
	// vertical field of view of 55 degrees.
	SceneCamera YardStrafe(uint32_t frame, float speed, float aspectRatio);

	// The owner's Cornell box (Tools/LookDev/LookDevScene.json's scene Cornell mirrors it: change both): a 5.5 m box open to the
	// front (+z), its inside x and z within +-2.75 m and y within 0-5.5 m, of 0.2 m walls: red on the left (-x), green on the right
	// (+x), a white floor, ceiling and back wall; a white box 1.6 x 3.2 x 1.6 m turned 18 degrees at the back left and a white
	// sphere of radius 0.9 m at the right; a 1.3 x 1.05 m panel 0.3 m thick under the middle of the ceiling (thick enough that
	// every quality's voxels hold its faces apart: a thinner one is two-sided at Low and sends nothing), emitting
	// c_CornellPanelLuminance; no sun and no sky. Neutral post-processing. The colors are the measured Cornell box's reflectances.
	// What lights it (CornellLight): the panel's emission alone (Emissive, the GI cases'); the panel made a light as
	// lighting.makeAreaLight makes it (RectLight: the panel "Cornell Panel" tagged LightSurface, and its child "Cornell Panel
	// Light", a shadowed Rect Light 1 mm under its bottom face with its size and luminance); or that light alone, without the
	// panel (RectLightOnly, for the energy cases).
	enum class CornellLight : uint8_t
	{
		Emissive = 0,
		RectLight,
		RectLightOnly
	};
	constexpr float c_CornellPanelLuminance = 5000.0f;
	const glm::vec3 c_CornellWhite(0.73f, 0.71f, 0.68f);
	const glm::vec3 c_CornellRed(0.63f, 0.065f, 0.05f);
	const glm::vec3 c_CornellGreen(0.14f, 0.45f, 0.091f);
	void BuildCornellBox(Scene& scene, SceneTestAssets& assets, CornellLight light = CornellLight::Emissive);
	// The look-dev shot's camera (lookdev.cornell): from (0, 2.75, 4.6), 1.85 m in front of the opening, toward (0, 2.4, 0), 70
	// degrees: the whole inside within the field's full extent at High.
	SceneCamera CornellCamera(float aspectRatio);

	// A closed box of 0.2 m slabs whose inside spans `minimum` to `maximum` (on the 0.1 m voxel grid), every slab of one material:
	// diffuse `albedo` and emitting `luminance` (nits) from every face. Inside, the radiance is uniform: L = Le / (1 - rho)
	// with every bounce, Le with one. Neutral post-processing, no sun, no sky.
	void BuildGlowingBox(Scene& scene, SceneTestAssets& assets, const glm::vec3& minimum, const glm::vec3& maximum, float albedo, float luminance);

	// Inside the room: from (-9, 1.5, -4.5) toward (-10, 1.2, 1.1), moving +x by 0.01 m a frame, 70 degrees.
	SceneCamera RoomStrafe(uint32_t frame, float aspectRatio);

	// The voxels a mesh's full-detail triangles mark in a level of global illumination's clipmap, as the voxelizer finds them
	// (Include/Voxelize.slang: the voxel coordinates relative to the anchor, GlobalIllumination::GetVoxelCoordinate, and
	// Akenine-Moller's triangle-box test, touching included): world voxel indices, sorted, each once. `outFacing`, when given,
	// receives those of them some triangle faces (not wholly behind its plane, IsVoxelBehind): the voxels that get a normal.
	// `outSolid`, when given, receives those some triangle reaches into or touches from behind (not wholly in front of its plane,
	// IsVoxelInFront): the others, only touched by faces in front of them, take c_GITouchOccupancy.
	std::vector<glm::i64vec3> ReferenceVoxels(const Mesh& mesh, const glm::mat4& world, const glm::i64vec3& anchorVoxel, float voxelSize,
		std::vector<glm::i64vec3>* outFacing = nullptr, std::vector<glm::i64vec3>* outSolid = nullptr);
	// Include/Voxelize.slang's triangle-box test (Akenine-Moller's, touching included), on the CPU.
	bool TriangleBoxOverlap(const glm::vec3& center, const glm::vec3& halfSize, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c);

	// Which tracer the GI's cases ask for: the march through the voxels, or (the run's --gi-rays) rays against the scene's triangles.
	// Every case that names a level of the march gets the traced level of the same layout then (GetTracerLevel), so the same cases hold
	// both; where the physics differs a case states a limit for each (PerTracer). On a device without ray queries the run would march
	// again and is skipped (CanRunGIRays: false there, but true where the driver offers ray queries and the device lacks them, so
	// that the cases fail; without a graphics card the cases say so).
	void SetGIRays(bool enabled);
	bool CanRunGIRays();
	bool IsGIRaysRun();
	GlobalIlluminationLevel GetTracerLevel(GlobalIlluminationLevel level);
	template<typename T>
	T PerTracer(T march, T rays)
	{
		return IsGIRaysRun() ? rays : march;
	}

	// The longest the GPU may spend on one frame's global illumination (GPU.RadianceCascades): GPU work that holds the GPU this
	// long starves the desktop and every windowed program beside it, so a frame over it is a defect, whatever the scene. Not where
	// the processor draws (GraphicsDeviceType::Software): no desktop waits for it, and it traces for seconds.
	constexpr float c_MaxGIFrameMilliseconds = 250.0f;

	// Renders a frame of the GI's cases: opens a GPU profiler frame for it (tests call no Renderer::BeginFrame), renders, waits
	// for the GPU and checks that the frame's GPU.RadianceCascades took at most c_MaxGIFrameMilliseconds of the GPU, other
	// programs' work beside it not counted (Renderer/ProcessGPUTime.h). Render's result. A renderer at a traced level first
	// renders the frames until its rays trace (`waitForRays`): the frame asked for is then the first of its rays'.
	bool RenderGIFrame(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, bool waitForRays = true);

	// Camera-relative positions of the pixels of the renderer's last image, from its reversed-Z depth (no jitter: no temporal
	// anti-aliasing); the sky (depth 0) gets no position.
	std::vector<std::optional<glm::vec3>> ReadRelativePositions(SceneRenderer& renderer, const SceneCamera& camera);

	// Renders a still camera's view (RenderGIFrame) until the GI says it settled with nothing left to load (at least three frames,
	// at most `maxFrames`, failing the case when it does not); the frames rendered.
	uint32_t RenderUntilSettled(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, uint32_t maxFrames);

	// A settled image of a lighting view and the world position each of its pixels shows: what the measures against the triangle
	// tracer read (Docs/DeveloperGuide.md, "Global illumination": Measures and references).
	struct MeasuredView
	{
		ReadbackImage Image;
		std::vector<std::optional<glm::vec3>> Positions;
		SceneCamera Camera;
		float PreExposure = 1.0f;

		// The view's RGB (nits) at a surface point facing along `normal`: the pixel it projects to, when that pixel shows the point
		// (its position within 1 cm of the point's plane and 3 cm of the point along it), else none.
		std::optional<glm::vec3> Read(const glm::vec3& point, const glm::vec3& normal) const;
	};
	// Renders until settled (at least three frames: the GI settled when it runs, nothing loading, every probe converted; at most
	// `maxFrames`, failing the case when it does not) and reads the HDR image and the positions. `options` must ask for HDR output
	// at a fixed pre-exposure.
	MeasuredView RenderMeasuredView(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, uint32_t maxFrames);
	// Asks for global illumination in the scene's Post Process (AddNeutralPostProcess's), at an intensity.
	void SetGlobalIllumination(Scene& scene, bool asked, float intensity = 1.0f);
	// A camera from `position` toward `target`, `verticalDegrees` high, for an image of `size`, near 0.05 m.
	SceneCamera MeasureCamera(const glm::vec3& position, const glm::vec3& target, float verticalDegrees, glm::uvec2 size);

	// How a set of ratios to a reference (measured / reference) spreads (Docs/DeveloperGuide.md, "Global illumination": Measures and
	// references): their 10th, 50th and 90th percentiles, the mean of |log2 ratio| (0 is perfect, 0.415 a mean error of 1.33
	// times), the shares within 1.25, 1.5 and 2 times (one stop) either way, and how many lie under a quarter of the reference.
	struct RatioStatistics
	{
		size_t Count = 0;
		float P10 = 0.0f;
		float Median = 0.0f;
		float P90 = 0.0f;
		float MeanAbsLog2 = 0.0f;
		float Within125 = 0.0f;
		float Within15 = 0.0f;
		float WithinStop = 0.0f;
		uint32_t UnderQuarter = 0;
	};
	RatioStatistics GetRatioStatistics(const std::vector<float>& ratios);
	// One line of a case's message: the name, then the statistics.
	std::string FormatRatioStatistics(const std::string& name, const RatioStatistics& statistics);

}
