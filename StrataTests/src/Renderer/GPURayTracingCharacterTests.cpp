#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RaySceneTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Scene/InterpolationTestUtils.h"
#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RayTracingCharacters.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	Ref<Mesh> CreateLimb()
	{
		return CreateSkinnedTube({ .Joints = 4, .RingsPerJoint = 6, .Sides = 12, .JointLength = 0.5f, .Radius = 0.2f });
	}

	constexpr uint32_t c_LimbJoints = 4;
	constexpr float c_LimbJointLength = 0.5f;

	std::vector<glm::mat4> SwayingLimb(float time)
	{
		return SwayingChain(c_LimbJoints, time, c_LimbJointLength);
	}

	const RayCharacterStats& GetCharacters(const SceneRenderer& renderer)
	{
		return renderer.GetStats().RayScene.Characters;
	}

	// Traces the frame as it is and compares every hit with the CPU's poses of the same moment.
	HitComparison CompareFrame(GPUContext& gpu, SceneRenderer& renderer, CharacterScene& scene, const SceneCamera& camera, const std::vector<RenderData::RayQueryInput>& rays)
	{
		const std::vector<RenderData::RayQueryResult> hits = TraceNow(gpu, renderer, scene.Contents, camera, rays);
		const Ref<Scene> reference = scene.BuildReference();
		return Compare(BuildTracer(*reference), camera.Position, rays, hits, 2e-5f, 1e-4f);
	}

	void CheckSame(const HitComparison& comparison, size_t hits)
	{
		CAPTURE(comparison.Hits);
		CAPTURE(comparison.LargestOffset);
		CHECK(comparison.Hits > hits);
		CHECK(comparison.Differences == 0);
		CHECK(comparison.Holes == 0);
		CHECK(comparison.Phantoms == 0);
		CHECK(comparison.EdgeDifferences <= comparison.Hits / 250);
	}

	bool IsReported(const TestSkinningPoses& poses, Entity entity)
	{
		return std::find(poses.Reported.begin(), poses.Reported.end(), entity.GetHandle()) != poses.Reported.end();
	}

}

TEST_SUITE("GPU.SceneRenderer.RayTracingCharacters")
{
	TEST_CASE("Rays meet every character in the pose of the frame that traces, also mirrored, scaled and in the bind pose")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateLimb()));
		scene.Add(glm::vec3(0.0f, 0.0f, -3.0f));
		scene.Add(glm::vec3(2.0f, 0.5f, -1.0f), glm::vec3(0.4f, 1.0f, -0.3f), glm::vec3(1.5f));
		scene.Add(glm::vec3(-2.0f, 0.0f, 1.0f), glm::vec3(0.0f, 2.0f, 0.5f), glm::vec3(-1.0f, 1.25f, 0.75f));
		scene.Add(glm::vec3(0.5f, -1.0f, 2.5f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(1.0f, -2.0f, 1.0f));
		scene.Add(glm::vec3(2.5f, 0.0f, 2.0f)); // Never posed: it stands in its bind pose
		const auto pose = [&](float time)
		{
			for (size_t index = 0; index < 4; index++)
				scene.SetPose(scene.Characters[index], SwayingLimb(time + static_cast<float>(index)));
		};
		pose(0.0f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 position(0.0f, 1.0f, 0.0f);
		const SceneCamera camera = LookAt(position, position + glm::vec3(0.0f, 0.0f, 1.0f)); // The first stands behind it
		const std::vector<RenderData::RayQueryInput> rays = MakeRays(16384, glm::vec3(-3.5f, -2.0f, -4.0f), glm::vec3(3.5f, 2.0f, 4.0f), 11);
		(void)Trace(gpu, renderer, scene.Contents, camera, rays);
		CHECK(GetCharacters(renderer).Characters == 5);
		CHECK(GetCharacters(renderer).Waiting == 0);
		CHECK(GetCharacters(renderer).LeftOut == 0);
		CHECK(Renderer::GetAccelerationStructures()->GetStats().Dynamic == 5);

		// Every frame another pose, whose hits are of that pose in the same frame.
		for (uint32_t frame = 1; frame <= 6; frame++)
		{
			CAPTURE(frame);
			pose(static_cast<float>(frame) * 0.7f);
			CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 800);
			CHECK(GetCharacters(renderer).Skinned == 4); // The one in its bind pose has nothing to follow
			CHECK(GetCharacters(renderer).Refits + GetCharacters(renderer).Builds == 4);
		}

		// Nothing moves: nothing is done, and the hits stay the same to the last bit.
		const std::vector<RenderData::RayQueryResult> before = TraceNow(gpu, renderer, scene.Contents, camera, rays);
		CHECK(GetCharacters(renderer).Skinned == 0);
		CHECK(GetCharacters(renderer).Refits == 0);
		const std::vector<RenderData::RayQueryResult> after = TraceNow(gpu, renderer, scene.Contents, camera, rays);
		CHECK(std::memcmp(before.data(), after.data(), before.size() * sizeof(RenderData::RayQueryResult)) == 0);

		// One moves on: it alone is posed anew.
		scene.SetPose(scene.Characters[1], SwayingLimb(9.0f));
		CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 800);
		CHECK(GetCharacters(renderer).Skinned == 4); // The test's poses share a version, so all are computed again

		// Another place alone moves the instance, not its vertices; without a pose it stands in the bind pose again.
		scene.Characters[4].GetComponent<TransformComponent>().Translation += glm::vec3(-1.0f, 0.25f, 0.5f);
		scene.Characters[4].MarkModified<TransformComponent>();
		CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 800);
		CHECK(GetCharacters(renderer).Skinned == 0);
		scene.Poses.Poses.erase(scene.Characters[2].GetHandle());
		scene.Poses.Version++;
		CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 800);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Characters are met true through the refits and rebuilds of a long walk")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateLimb()));
		for (uint32_t index = 0; index < 6; index++)
			scene.Add(glm::vec3(static_cast<float>(index % 3) * 2.5f - 2.5f, 0.0f, index < 3 ? -2.0f : 2.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 position(0.0f, 1.0f, 0.0f);
		const SceneCamera camera = LookAt(position, position + glm::vec3(0.0f, 0.0f, 1.0f));
		const std::vector<RenderData::RayQueryInput> rays = MakeRays(4096, glm::vec3(-3.5f, -1.0f, -3.0f), glm::vec3(3.5f, 2.0f, 3.0f), 12);
		(void)Trace(gpu, renderer, scene.Contents, camera, rays);
		uint32_t builds = 0;
		uint32_t refits = 0;
		constexpr uint32_t c_Frames = 150;
		for (uint32_t frame = 0; frame < c_Frames; frame++)
		{
			for (size_t index = 0; index < scene.Characters.size(); index++)
				scene.SetPose(scene.Characters[index], SwayingLimb(static_cast<float>(frame) * 0.05f + static_cast<float>(index)));
			if (frame % 10 == 9)
			{
				CAPTURE(frame);
				CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 200);
			}
			else
			{
				RunEmptyFrame(gpu);
				REQUIRE(renderer.Render(scene.Contents, camera, nullptr, RayOptions()));
			}
			CHECK(GetCharacters(renderer).Characters == 6);
			CHECK(GetCharacters(renderer).Builds <= c_MaxCharacterRebuilds);
			builds += GetCharacters(renderer).Builds;
			refits += GetCharacters(renderer).Refits;
		}
		MESSAGE(refits, " refits and ", builds, " builds of ", scene.Characters.size(), " characters in ", c_Frames, " frames");
		CHECK(refits + builds == c_Frames * 6);
		CHECK(builds >= 2 * 6); // Every sixty frames, or when the pose went far
		CHECK(builds <= c_Frames / c_CharacterMinRebuildFrames * 6);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Hits send back the light the image shows of a textured character")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		std::vector<uint8_t> checker;
		for (uint32_t texel = 0; texel < 64; texel++)
		{
			const bool light = (texel / 8 + texel % 8) % 2 == 0;
			checker.insert(checker.end(), { uint8_t(light ? 230 : 60), uint8_t(light ? 120 : 160), uint8_t(light ? 40 : 200), 255 });
		}
		MaterialProperties surface;
		surface.BaseColorMap = assets.AddTexture(8, 8, checker, TextureFormat::RGBA8SRGB);
		surface.Roughness = 0.6f;
		CharacterScene scene(assets, SkinSource(CreateLimb()), assets.AddMaterial(surface));
		AddSun(scene.Contents, glm::normalize(glm::vec3(0.3f, -1.0f, -0.4f)), 3.0f);
		Entity posed = scene.Add(glm::vec3(-0.5f, 0.0f, 0.0f));
		Entity mirrored = scene.Add(glm::vec3(0.7f, 0.0f, 0.0f), glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(-1.0f, 1.0f, 1.0f));
		scene.SetPose(posed, SwayingLimb(1.0f));
		scene.SetPose(mirrored, SwayingLimb(2.4f));
		Entity wall = AddMesh(scene.Contents, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f, 0.0f, -3.0f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 20.0f, 0.5f);
		wall.MarkModified<TransformComponent>();
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.2f, 1.3f, 2.0f), glm::vec3(0.0f, 0.9f, 0.0f));
		const ImageComparison comparison = CompareWithImage(gpu, renderer, scene.Contents, camera, 0.05f);
		REQUIRE(comparison.Objects.size() == 3); // With the wall
		for (const ObjectComparison& object : comparison.Objects)
		{
			CAPTURE(object.EntityID);
			MESSAGE(object.Pixels, " pixels, median difference ", object.Median, ", mean light ", object.Mean, " of the image's");
			CHECK(object.Pixels > 100);
			CHECK(object.Median < 0.02f);
			CHECK(object.Mean == doctest::Approx(1.0f).epsilon(0.03));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Between fixed steps rays meet a character where the frame draws it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		ScopedFixedMover moverScope;
		CharacterScene scene(assets, SkinSource(CreateLimb()));
		Entity character = scene.Add(glm::vec3(0.0f, 0.0f, 0.0f));
		scene.SetPose(character, SwayingLimb(1.0f));
		// The character stands still; its animator, which carries the pose, is another entity that the fixed steps move.
		Entity carrier = scene.Contents.CreateEntity("Carrier");
		character.GetComponent<SkinComponent>().Animator = carrier.GetComponent<IDComponent>().ID;
		character.MarkModified<SkinComponent>();
		scene.SetPose(carrier, SwayingLimb(1.0f));
		AddFixedMover(scene.Contents, carrier, glm::vec3(0.0f, 0.0f, 0.4f * 64.0f)); // 0.4 m a step, toward the camera
		scene.Contents.GetSettings().FixedTimestep = 1.0f / 64.0f;
		scene.Contents.SetInterpolation(true);
		// The scene's start makes the animation system, which the test's poses stand in for.
		scene.Contents.UnregisterService<ISkinningPoses>(scene.Poses);
		scene.Contents.OnRuntimeStart();
		if (ISkinningPoses* running = scene.Contents.GetService<ISkinningPoses>())
			scene.Contents.UnregisterService<ISkinningPoses>(*running);
		REQUIRE(scene.Contents.RegisterService<ISkinningPoses>(scene.Poses));

		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 12.0f), glm::vec3(0.0f, 1.0f, 0.0f), 1.0f, 15.0f);
		// One ray down the chest of the tube, and one per pixel.
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), glm::vec3(0.0f, 0.25f, 0.0f) - camera.Position);
		(void)Trace(gpu, renderer, scene.Contents, camera, { &ray, 1 });
		while (scene.Contents.GetFixedStepCount() < 2)
			scene.Contents.OnUpdateRuntime(Timestep(1.0f / 256.0f));
		uint32_t between = 0;
		float distance = -1.0f;
		for (uint32_t frame = 0; frame < 9; frame++)
		{
			CAPTURE(frame);
			const uint64_t steps = scene.Contents.GetFixedStepCount();
			scene.Contents.OnUpdateRuntime(Timestep(1.0f / 256.0f));
			const RenderData::RayQueryResult hit = TraceNow(gpu, renderer, scene.Contents, camera, { &ray, 1 })[0];
			REQUIRE(hit.IsHit());
			// A quarter of a step nearer every frame, with or without a step in it.
			if (distance >= 0.0f)
				CHECK(distance - hit.Distance == doctest::Approx(0.1f).epsilon(0.02));
			distance = hit.Distance;
			between += scene.Contents.GetFixedStepCount() == steps ? 1 : 0;
			// Where the view draws it: the ray's surface is the image's.
			const std::vector<RenderData::RayQueryInput> pixels = MakePixelRays(camera, c_RayImageSize);
			const std::vector<RenderData::RayQueryResult> hits = TraceNow(gpu, renderer, scene.Contents, camera, pixels);
			ReadbackImage ids;
			REQUIRE(Renderer::ReadTexture(renderer.GetEntityIDTexture(), ids));
			size_t same = 0;
			size_t other = 0;
			for (size_t pixel = 0; pixel < pixels.size(); pixel++)
			{
				uint32_t id = 0;
				std::memcpy(&id, ids.Pixels.data() + pixel * sizeof(id), sizeof(id));
				if (id != 0 || hits[pixel].IsHit())
					(id == hits[pixel].EntityID ? same : other)++;
			}
			CHECK(same > 100);
			CHECK(other == 0);
		}
		CHECK(between >= 5);
		scene.Contents.OnRuntimeStop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The nearest sixty-four characters are met, and the choice follows the camera without taking turns")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 2, .RingsPerJoint = 1, .Sides = 4, .JointLength = 0.5f, .Radius = 0.2f })));
		constexpr uint32_t c_Count = RayTracingCharacters::c_MaxCharacters + 12;
		for (uint32_t index = 0; index < c_Count; index++)
		{
			Entity entity = scene.Add(glm::vec3(static_cast<float>(index) * 1.5f, 0.0f, 0.0f));
			scene.SetPose(entity, SwayingChain(2, static_cast<float>(index), 0.5f, 0.1f));
		}
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const auto lookAlong = [](float x) { return LookAt(glm::vec3(x, 0.25f, 3.0f), glm::vec3(x, 0.25f, 0.0f)); };
		// Straight at each character from the front.
		const auto meets = [&](const SceneCamera& camera)
		{
			std::vector<RenderData::RayQueryInput> rays;
			for (uint32_t index = 0; index < c_Count; index++)
				rays.push_back(MakeQuery(glm::vec3(static_cast<float>(index) * 1.5f, 0.25f, 3.0f) - camera.Position, glm::vec3(0.001f, 0.0012f, -1.0f)));
			std::vector<bool> met;
			for (const RenderData::RayQueryResult& hit : Trace(gpu, renderer, scene.Contents, camera, rays))
				met.push_back(hit.IsHit());
			return met;
		};
		std::vector<bool> met = meets(lookAlong(0.0f));
		CHECK(std::count(met.begin(), met.end(), true) == RayTracingCharacters::c_MaxCharacters);
		CHECK(std::find(met.begin(), met.end(), false) - met.begin() == RayTracingCharacters::c_MaxCharacters); // The farthest are left out
		CHECK(GetCharacters(renderer).Characters == RayTracingCharacters::c_MaxCharacters);
		CHECK(GetCharacters(renderer).LeftOut == c_Count - RayTracingCharacters::c_MaxCharacters);
		CHECK(Renderer::GetAccelerationStructures()->GetStats().Dynamic == RayTracingCharacters::c_MaxCharacters);

		// A step to the side is no reason to change any.
		const std::vector<bool> stepped = meets(lookAlong(1.0f));
		CHECK((stepped == met));
		CHECK(GetCharacters(renderer).Builds == 0);

		// From the other end the first are the farthest.
		met = meets(lookAlong(static_cast<float>(c_Count) * 1.5f));
		CHECK(std::count(met.begin(), met.end(), true) == RayTracingCharacters::c_MaxCharacters);
		CHECK(std::find(met.begin(), met.end(), true) - met.begin() == c_Count - RayTracingCharacters::c_MaxCharacters);

		// Those out of reach are not even counted, as other meshes are not.
		RaySceneSettings settings = ExactScene();
		settings.Reach = 10.0f;
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene.Contents, lookAlong(0.0f), nullptr, RayOptions({}, settings)));
		CHECK(GetCharacters(renderer).LeftOut == 0);
		CHECK(GetCharacters(renderer).Characters + GetCharacters(renderer).Waiting == 7);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The meshes of one animator are met together or not at all")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 2, .RingsPerJoint = 1, .Sides = 4, .JointLength = 0.5f, .Radius = 0.2f })));
		// Characters of three meshes, which stand where their animator does: the farthest would have one mesh too many.
		constexpr uint32_t c_Parts = 3;
		constexpr uint32_t c_Count = RayTracingCharacters::c_MaxCharacters / c_Parts + 1;
		for (uint32_t index = 0; index < c_Count; index++)
		{
			Entity first = scene.Add(glm::vec3(static_cast<float>(index) * 1.5f, 0.0f, 0.0f));
			scene.SetPose(first, SwayingChain(2, static_cast<float>(index), 0.5f, 0.1f));
			for (uint32_t part = 1; part < c_Parts; part++)
			{
				Entity other = scene.Add(glm::vec3(0.0f));
				other.GetComponent<SkinComponent>().Animator = first.GetComponent<IDComponent>().ID;
				other.MarkModified<SkinComponent>();
			}
		}
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.25f, 3.0f), glm::vec3(0.0f, 0.25f, 0.0f));
		std::vector<RenderData::RayQueryInput> rays;
		for (uint32_t index = 0; index < c_Count; index++)
			rays.push_back(MakeQuery(glm::vec3(static_cast<float>(index) * 1.5f, 0.0f, 0.0f), glm::vec3(0.001f, 0.0012f, -1.0f)));
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene.Contents, camera, rays);
		for (uint32_t index = 0; index < c_Count; index++)
		{
			CAPTURE(index);
			CHECK(hits[index].IsHit() == (index + 1 < c_Count));
		}
		CHECK(GetCharacters(renderer).Characters == (c_Count - 1) * c_Parts);
		CHECK(GetCharacters(renderer).LeftOut == c_Parts);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Characters come and go with their entities, meshes and scenes, and leave nothing behind")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		AccelerationStructures& structures = *Renderer::GetAccelerationStructures();
		REQUIRE(RunFramesUntil(gpu, [&]() { return structures.GetStats().Structures == 0 && Renderer::GetGeometryPool()->GetStats().PendingFrees == 0; }));
		{
			CharacterScene scene(assets, SkinSource(CreateLimb()));
			const auto pose = [&](float time)
			{
				for (size_t index = 0; index < scene.Characters.size(); index++)
				{
					if (scene.Characters[index].IsValid())
						scene.SetPose(scene.Characters[index], SwayingLimb(time + static_cast<float>(index)));
				}
			};
			for (uint32_t index = 0; index < 4; index++)
				scene.Add(glm::vec3(static_cast<float>(index) * 2.0f - 3.0f, 0.0f, 0.0f));
			pose(0.0f);
			const glm::vec3 position(0.0f, 1.0f, 4.0f);
			const SceneCamera camera = LookAt(position, glm::vec3(0.0f, 1.0f, 0.0f));
			const std::vector<RenderData::RayQueryInput> rays = MakeRays(8192, glm::vec3(-4.5f, -1.5f, -5.5f), glm::vec3(4.5f, 1.5f, -2.5f), 13);
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(ExactSpecification());
			renderer->SetViewportSize(c_RayImageSize, c_RayImageSize);
			(void)Trace(gpu, *renderer, scene.Contents, camera, rays);
			CHECK(structures.GetStats().Dynamic == 4);

			// One goes, and another takes its proxy in the same frame.
			scene.Contents.DestroyEntity(scene.Characters[1]);
			scene.Characters.erase(scene.Characters.begin() + 1);
			scene.Add(glm::vec3(-1.0f, 0.5f, 1.0f), glm::vec3(0.0f, 0.0f, 0.8f));
			pose(3.0f);
			CheckSame(CompareFrame(gpu, *renderer, scene, camera, rays), 300);
			RunEmptyFrame(gpu);
			CHECK(structures.GetStats().Dynamic == 4);

			// The pool closes the hole a mesh left, and characters' vertices move with everything else.
			scene.Characters[0].SetActive(false);
			REQUIRE(renderer->Render(scene.Contents, camera, nullptr, RayOptions()));
			scene.Characters[0].SetActive(true);
			REQUIRE(RunFramesUntil(gpu, []() { return Renderer::GetGeometryPool()->GetStats().PendingFrees == 0; }));
			gpu.GetDevice().WaitForIdle();
			while (Renderer::GetGeometryPool()->Compact(GeometryPool::c_MaxDefragBytesPerFrame))
			{
			}
			CheckSame(CompareFrame(gpu, *renderer, scene, camera, rays), 300);

			// Another scene has none of them.
			RunEmptyFrame(gpu);
			Scene other("Other");
			AddNeutralPostProcess(other);
			REQUIRE(renderer->Render(other, camera, nullptr, RayOptions()));
			CHECK(GetCharacters(*renderer).Characters == 0);
			RunEmptyFrame(gpu);
			CHECK(structures.GetStats().Dynamic == 0);
			(void)Trace(gpu, *renderer, scene.Contents, camera, rays);
			CheckSame(CompareFrame(gpu, *renderer, scene, camera, rays), 300);

			// A frame that asks for no rays lets go of them.
			REQUIRE(renderer->Render(scene.Contents, camera));
			RunEmptyFrame(gpu);
			CHECK(structures.GetStats().Dynamic == 0);
			(void)Trace(gpu, *renderer, scene.Contents, camera, rays);
			CHECK(structures.GetStats().Dynamic == 4);
			REQUIRE(RunFramesUntil(gpu, []() { return Renderer::GetGeometryPool()->GetStats().PendingFrees == 0; }));
			const uint32_t allocations = Renderer::GetGeometryPool()->GetStats().Allocations;
			renderer.reset();
			RunEmptyFrame(gpu); // Takes what was given back since the frame before
			REQUIRE(RunFramesUntil(gpu, [&]() { return structures.GetStats().Dynamic == 0 && Renderer::GetGeometryPool()->GetStats().PendingFrees == 0; }));
			CHECK(Renderer::GetGeometryPool()->GetStats().Allocations == allocations - 4);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A copy of the scene goes on with the characters, in its own poses")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const AssetHandle limb = assets.Add(CreateLimb(), "Limb");
		const Ref<Scene> scene = CreateRef<Scene>("Edited");
		AddNeutralPostProcess(*scene);
		Entity entity = AddMesh(*scene, limb, UUID::Null(), glm::vec3(0.0f, 0.0f, -5.0f), "Limb");
		entity.AddComponent<SkinComponent>().Animator = entity.GetComponent<IDComponent>().ID;
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const RenderData::RayQueryInput low = MakeQuery(glm::vec3(0.0f), glm::vec3(0.0f, 0.08f, -5.0f));
		const RenderData::RayQueryInput side = MakeQuery(glm::vec3(0.0f), glm::vec3(-0.75f, 0.5f, -5.0f));
		const RenderData::RayQueryInput rays[] = { low, side };
		std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, *scene, camera, rays);
		CHECK(hits[0].IsHit());
		CHECK_FALSE(hits[1].IsHit());

		const Ref<Scene> copy = Scene::Copy(scene);
		TestSkinningPoses poses;
		poses.Poses[copy->GetEntityByUUID(entity.GetComponent<IDComponent>().ID).GetHandle()] = BentChain(c_LimbJoints, 1, c_LimbJointLength); // To the left
		REQUIRE(copy->RegisterService<ISkinningPoses>(poses));
		hits = TraceNow(gpu, renderer, *copy, camera, rays);
		CHECK(renderer.GetStats().RayTracingReady);
		CHECK(hits[0].IsHit());
		CHECK(hits[1].IsHit());
		CHECK(GetCharacters(renderer).Characters == 1);
		copy->UnregisterService<ISkinningPoses>(poses);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Animators whose characters only rays meet are reported as seen")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateLimb()));
		Entity seen = scene.Add(glm::vec3(0.0f, 0.0f, -4.0f));
		Entity behind = scene.Add(glm::vec3(0.0f, 0.0f, 4.0f));
		Entity distant = scene.Add(glm::vec3(0.0f, 0.0f, 400.0f));
		for (Entity entity : { seen, behind, distant })
			scene.SetPose(entity, SwayingLimb(1.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, -1.0f));
		REQUIRE(renderer.Render(scene.Contents, camera));
		CHECK(IsReported(scene.Poses, seen));
		CHECK_FALSE(IsReported(scene.Poses, behind));
		RenderUntilMet(gpu, renderer, scene.Contents, camera, RayOptions({}, RaySceneSettings()));
		scene.Poses.Reported.clear();
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene.Contents, camera, nullptr, RayOptions({}, RaySceneSettings())));
		CHECK(IsReported(scene.Poses, behind));
		CHECK_FALSE(IsReported(scene.Poses, distant));
		CHECK(std::count(scene.Poses.Reported.begin(), scene.Poses.Reported.end(), seen.GetHandle()) == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
