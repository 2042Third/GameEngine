#include "Editor/AuditProbeBake.h"
#include "Renderer/GIScenes.h"
#include "Renderer/ReferencePicture.h"
#include "Renderer/SceneRendererTestUtils.h"

using namespace Strata;
using namespace Strata::Tests;

// The audit rooms' sheets of Renderer/ReferencePictureRuns.cpp's suite: here, in the editor's tests, because the bake of their
// probes is the editor's.
TEST_SUITE("ReferencePictures")
{
	TEST_CASE("Ruin")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		const AuditRoom room = BuildRuin(scene, assets);
		REQUIRE(room.Probe);
		BakeProbe(scene, assets, room.Probe, c_AuditBakes);
		ReferenceScene pictures;
		pictures.Name = "Ruin";
		pictures.Title = "The action audit's ruin, lit through its doorway and window";
		pictures.CameraText = "3.5 m from the far wall: (0, 1.85, -22.1) toward (0, 1.85, -25.6), 70 degrees.";
		pictures.Notes = "Its reflection probe is fitted to the room (Fit to Room) and baked three times.";
		pictures.Camera = MeasureCamera(room.NearCamera, room.CameraTarget, 70.0f, GetReferencePictureSettings().Size);
		pictures.Paths = 160;
		WriteReferencePictures(scene, pictures);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("PuzzleRoom")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		const AuditRoom room = BuildPuzzleRoom(scene, assets);
		REQUIRE(room.Probe);
		BakeProbe(scene, assets, room.Probe, c_AuditBakes);
		ReferenceScene pictures;
		pictures.Name = "PuzzleRoom";
		pictures.Title = "The puzzle audit's Room 1, lit by the sky through one window";
		pictures.CameraText = "3.5 m from the far wall: (0, 1.7, -2.5) toward (0, 1.7, -6), 70 degrees.";
		pictures.Notes = "Its reflection probe is fitted to the room (Fit to Room) and baked three times.";
		pictures.Camera = MeasureCamera(room.NearCamera, room.CameraTarget, 70.0f, GetReferencePictureSettings().Size);
		pictures.Paths = 160;
		WriteReferencePictures(scene, pictures);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
