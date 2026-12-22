#include "Renderer/GIScenes.h"
#include "Renderer/ReferencePicture.h"
#include "Renderer/SceneRendererTestUtils.h"

using namespace Strata;
using namespace Strata::Tests;

// The path-traced reference beside the renderer's GI, as sheets to look at (Docs/DeveloperGuide.md, "Global illumination":
// Measures and references). Minutes a scene, so no CTest runs this suite: Tools/ReferencePictures.py does, a case a sheet
// (StrataTests/CoreShards.json, NamedRuns). Each scene's paths keep a Debug build's tracing within a quarter of an hour on the
// reference machine. The pictures' own code is tested by Renderer.ReferencePicture and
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
		const glm::vec2 size(GetReferencePictureSettings().Size);
		ReferenceScene pictures;
		pictures.Name = "CornellBox";
		pictures.Title = "The Cornell box, lit by its glowing panel alone";
		pictures.CameraText = "The look-dev camera: (0, 2.75, 4.6) toward (0, 2.4, 0), 70 degrees.";
		pictures.Notes = "The panel under the ceiling is the only light, found by the paths by chance.";
		pictures.Camera = CornellCamera(size.x / size.y);
		pictures.Paths = 256;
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
		ReferenceScene pictures;
		pictures.Name = "SunRoom";
		pictures.Title = "The sun room, lit by the sun through its window";
		pictures.CameraText = "The GI cases' room camera: (-9, 1.5, -4.5) toward (-10, 1.2, 1.1), 70 degrees.";
		pictures.Notes = "There is no sky: all light here bounced off the sunlit patch, the window's edges and the ground outside.";
		pictures.Camera = MeasureCamera({ -9.0f, 1.5f, -4.5f }, { -10.0f, 1.2f, 1.1f }, 70.0f, GetReferencePictureSettings().Size);
		pictures.Paths = 144;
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
		const glm::vec2 size(GetReferencePictureSettings().Size);
		ReferenceScene pictures;
		pictures.Name = "Yard";
		pictures.Title = "The yard, under a sun and a clear sky";
		pictures.CameraText = "The fence strafe's first camera: (-3.5, 1.7, -9.5) toward (2.5, 1, -0.5), 55 degrees.";
		pictures.Notes = "The GI's field ends about 9 m from the camera: beyond it the engine shows its light without GI.";
		pictures.Camera = YardStrafe(0, 0.0f, size.x / size.y);
		pictures.Paths = 512;
		pictures.PreExposure = 1.0f / 64.0f; // A nit or so of light
		WriteReferencePictures(scene, pictures);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
