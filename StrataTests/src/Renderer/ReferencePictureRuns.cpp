#include "Renderer/GIScenes.h"
#include "Renderer/ReferencePicture.h"
#include "Renderer/SceneRendererTestUtils.h"

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	float GetAspectRatio(const glm::uvec2& size)
	{
		return static_cast<float>(size.x) / static_cast<float>(size.y);
	}

}

// The path-traced reference beside the renderer's GI, as sheets to look at (Docs/DeveloperGuide.md, "Global illumination":
// Measures and references). Minutes a scene, so no CTest runs this suite: Tools/ReferencePictures.py does, a case a sheet
// (StrataTests/CoreShards.json, NamedRuns). Each scene's size and paths keep a Debug build's tracing within a quarter of an hour on
// the reference machine. The pictures' own code is tested by Renderer.ReferencePicture and
// GPU.SceneRenderer.GlobalIlluminationReference. The audit rooms' sheets are in Editor/ReferencePictureAuditRuns.cpp.
TEST_SUITE("ReferencePictures")
{
	TEST_CASE("CornellBox")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		ReferenceScene pictures = MakeReferenceScene("CornellBox", { 480, 270 }, 256);
		pictures.Title = "The Cornell box, lit by its glowing panel alone";
		pictures.CameraText = "The look-dev camera: (0, 2.75, 4.6) toward (0, 2.4, 0), 70 degrees.";
		pictures.Notes = "The panel under the ceiling is the only light (besides the engine's faint default ambient, 0.03 nits), found by the paths by "
			"chance.";
		pictures.Camera = CornellCamera(GetAspectRatio(pictures.Size));
		WriteReferencePictures(scene, pictures);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("SunRoom")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
		BuildSunRoom(scene, assets, room);
		ReferenceScene pictures = MakeReferenceScene("SunRoom", { 480, 270 }, 144);
		pictures.Title = "The sun room, lit by the sun through its window";
		pictures.CameraText = "The GI cases' room camera: (-9, 1.5, -4.5) toward (-10, 1.2, 1.1), 70 degrees.";
		pictures.Notes = "There is no sky, only the engine's faint default ambient (0.03 nits, the white specks along the ground's far edge): all other "
			"light here bounced off the sunlit patch, the window's edges and the ground outside.";
		pictures.Camera = MeasureCamera({ -9.0f, 1.5f, -4.5f }, { -10.0f, 1.2f, 1.1f }, 70.0f, pictures.Size);
		WriteReferencePictures(scene, pictures);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Yard")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		ReferenceScene pictures = MakeReferenceScene("Yard", { 960, 540 }, 256);
		pictures.Title = "The yard, under a sun and a clear sky";
		pictures.CameraText = "The fence strafe's first camera: (-3.5, 1.7, -9.5) toward (2.5, 1, -0.5), 55 degrees.";
		pictures.Notes = "The GI's field ends about 9 m from the camera: beyond it the engine shows its light without GI.";
		pictures.Camera = YardStrafe(0, 0.0f, GetAspectRatio(pictures.Size));
		pictures.PreExposure = 1.0f / 64.0f; // A nit or so of light
		WriteReferencePictures(scene, pictures);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
