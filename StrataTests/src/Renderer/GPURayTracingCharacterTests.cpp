#include <doctest/doctest.h>
#include <glm/gtc/matrix_transform.hpp>

#include "Animation/AnimationTestUtils.h"
#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RaySceneTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Scene/InterpolationTestUtils.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshAccelerationStructures.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/RayTracingCharacters.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <utility>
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

	// Two limbs side by side in one mesh, each a submesh with its own vertices and material, and each with a level of half the
	// sides and rings, `c_LimbLevelError` off the first.
	constexpr float c_LimbLevelError = 0.008f;
	Ref<Mesh> CreateLeveledLimbs(AssetHandle left, AssetHandle right)
	{
		std::vector<glm::vec3> positions;
		std::vector<MeshVertexAttributes> attributes;
		std::vector<MeshSkinVertex> skin;
		std::vector<uint32_t> indices;
		std::vector<Submesh> submeshes;
		MeshSkinBinding binding;
		for (const AssetHandle material : { left, right })
		{
			Submesh submesh;
			submesh.Name = submeshes.empty() ? "Left" : "Right";
			submesh.BaseVertex = static_cast<uint32_t>(positions.size());
			submesh.Material = material;
			for (const uint32_t detail : { 2u, 1u })
			{
				const SkinSource part(CreateSkinnedTube({ .Joints = c_LimbJoints, .RingsPerJoint = 3 * detail, .Sides = 10 * detail, .JointLength = c_LimbJointLength, .Radius = 0.15f }));
				const uint32_t firstVertex = static_cast<uint32_t>(positions.size()) - submesh.BaseVertex;
				submesh.LODs.push_back({ static_cast<uint32_t>(indices.size()), static_cast<uint32_t>(part.Skinned->GetIndices().size()), detail == 2 ? 0.0f : c_LimbLevelError });
				for (const uint32_t index : part.Skinned->GetIndices())
					indices.push_back(firstVertex + index);
				for (const glm::vec3& position : part.Positions)
					positions.push_back(position + glm::vec3(submeshes.empty() ? -0.25f : 0.25f, 0.0f, 0.0f));
				attributes.insert(attributes.end(), part.Attributes.begin(), part.Attributes.end());
				skin.insert(skin.end(), part.Skin.begin(), part.Skin.end());
				binding = *part.Skinned->GetSkinBinding();
			}
			submesh.VertexCount = static_cast<uint32_t>(positions.size()) - submesh.BaseVertex;
			submeshes.push_back(submesh);
		}
		std::string error;
		const Ref<Mesh> mesh = Mesh::CreateSkinned(std::move(positions), std::move(attributes), std::move(indices), std::move(submeshes), std::move(skin), std::move(binding), &error);
		REQUIRE_MESSAGE(mesh, error);
		return mesh;
	}

	// A mesh whose only level is `level` of the source's.
	Ref<Mesh> CreateFromLevel(const Mesh& source, uint32_t level)
	{
		std::vector<Submesh> submeshes = source.GetSubmeshes();
		for (Submesh& submesh : submeshes)
			submesh.LODs = { { submesh.LODs[level].IndexOffset, submesh.LODs[level].IndexCount } };
		std::string error;
		const Ref<Mesh> mesh = Mesh::Create(source.GetPositions(), source.GetAttributes(), source.GetIndices(), submeshes, &error);
		REQUIRE_MESSAGE(mesh, error);
		return mesh;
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

		// Once those that were refitted are built anew, too, one moves on: it alone is posed anew, wherever its palette lies.
		for (uint32_t frame = 0; frame < c_CharacterRebuildFrames + 4; frame++)
		{
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene.Contents, camera, nullptr, RayOptions()));
			CHECK(GetCharacters(renderer).Skinned + GetCharacters(renderer).Refits == 0);
		}
		CHECK(GetCharacters(renderer).Builds == 0);
		for (const size_t index : { 0, 1, 3 })
		{
			CAPTURE(index);
			scene.SetPose(scene.Characters[index], SwayingLimb(9.0f + static_cast<float>(index)));
			CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 800);
			CHECK(GetCharacters(renderer).Skinned == 1);
			CHECK(GetCharacters(renderer).Refits + GetCharacters(renderer).Builds == 1);
		}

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

	TEST_CASE("Characters of several parts are met at the level their size asks for, and change it in the frame it changes")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		MaterialProperties red;
		red.BaseColor = glm::vec4(0.9f, 0.2f, 0.1f, 1.0f);
		MaterialProperties blue;
		blue.BaseColor = glm::vec4(0.1f, 0.3f, 0.9f, 1.0f);
		const AssetHandle materials[] = { assets.AddMaterial(red), assets.AddMaterial(blue) };
		CharacterScene scene(assets, SkinSource(CreateLeveledLimbs(materials[0], materials[1])));
		const Mesh& mesh = *scene.GetSource().Skinned;
		Entity character = scene.Add(glm::vec3(0.0f, 0.0f, 0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 position(0.0f, 1.0f, 8.0f);
		const SceneCamera camera = LookAt(position, glm::vec3(0.0f, 1.0f, 0.0f));
		RaySceneSettings settings = ExactScene();
		settings.LevelError = 0.01f;
		// The next frame's hits against the level's triangles in the pose of now.
		uint32_t frames = 0;
		const auto check = [&](uint32_t level, float scale)
		{
			CAPTURE(level);
			CAPTURE(frames);
			const std::vector<glm::mat4> pose = SwayingLimb(static_cast<float>(frames++) * 0.3f);
			scene.SetPose(character, pose);
			character.GetComponent<TransformComponent>().Scale = glm::vec3(scale);
			character.MarkModified<TransformComponent>();
			const std::vector<RenderData::RayQueryInput> rays = MakeRays(8192, glm::vec3(-0.6f * scale, -1.0f, -0.6f * scale) - glm::vec3(0.0f, 0.0f, 8.0f),
				glm::vec3(0.6f * scale, 2.0f * scale - 1.0f, 0.6f * scale) - glm::vec3(0.0f, 0.0f, 8.0f), 14 + frames);
			const std::vector<RenderData::RayQueryResult> hits = TraceNow(gpu, renderer, scene.Contents, camera, rays, RayOptions({}, settings));
			Scene reference;
			AddNeutralPostProcess(reference);
			const Ref<Mesh> posed = CreateFromLevel(*scene.GetSource().Pose(scene.GetSource().GetPalette(pose)), level);
			AddMesh(reference, assets.Add(posed, "Reference"), UUID::Null(), glm::vec3(0.0f), "Reference").GetComponent<TransformComponent>().Scale = glm::vec3(scale);
			const HitComparison comparison = Compare(BuildTracer(reference), position, rays, hits, 3e-5f, 1e-4f);
			CheckSame(comparison, 500);
			CHECK(comparison.OtherSurfaces == 0);
			// Each part with its own material, and the level's own triangles.
			size_t parts[2] = {};
			const uint32_t triangles = posed->GetSubmeshes()[0].LODs[0].IndexCount / 3;
			for (const RenderData::RayQueryResult& hit : hits)
			{
				if (hit.IsHit())
				{
					parts[hit.Albedo.r > hit.Albedo.b ? 0 : 1]++;
					CHECK(hit.Primitive < triangles);
				}
			}
			CHECK(parts[0] > 100);
			CHECK(parts[1] > 100);
			CHECK(GetCharacters(renderer).Triangles == MeshAccelerationStructures::CountTriangles(mesh, level));
		};
		scene.SetPose(character, SwayingLimb(0.0f));
		RenderUntilMet(gpu, renderer, scene.Contents, camera, RayOptions({}, settings));
		check(1, 1.0f);
		check(1, 1.0f);
		CHECK(GetCharacters(renderer).Refits == 1);
		// Four times as large the coarse level's error is, too.
		check(0, 4.0f);
		CHECK(GetCharacters(renderer).Builds == 1);
		check(0, 4.0f);
		CHECK(GetCharacters(renderer).Refits == 1);
		check(1, 1.0f);
		CHECK(GetCharacters(renderer).Builds == 1);
		check(1, 1.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A character whose turn for another level has not come is met at the level its structure has")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const AssetHandle material = assets.AddMaterial(MaterialProperties());
		CharacterScene scene(assets, SkinSource(CreateLeveledLimbs(material, material)));
		const Mesh& mesh = *scene.GetSource().Skinned;
		constexpr uint32_t c_Count = c_MaxCharacterRebuilds + 1;
		constexpr float c_Scale = 4.0f;
		REQUIRE(c_MaxCharacterRebuilds * MeshAccelerationStructures::CountTriangles(mesh, 0) < c_MaxCharacterRebuildTriangles);
		const auto getPlace = [](uint32_t index) { return glm::vec3(static_cast<float>(index % 6) * 14.0f - 35.0f, static_cast<float>(index / 6) * 14.0f - 35.0f, 0.0f); };
		const std::vector<glm::mat4> pose = SwayingLimb(1.0f);
		for (uint32_t index = 0; index < c_Count; index++)
			scene.SetPose(scene.Add(getPlace(index)), pose);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 position(0.0f, 0.0f, 10.0f);
		const SceneCamera camera = LookAt(position, glm::vec3(0.0f));
		RaySceneSettings settings = ExactScene();
		settings.LevelError = 0.01f;
		RenderUntilMet(gpu, renderer, scene.Contents, camera, RayOptions({}, settings));
		CHECK(GetCharacters(renderer).Triangles == uint64_t(c_Count) * MeshAccelerationStructures::CountTriangles(mesh, 1));

		std::vector<RenderData::RayQueryInput> rays;
		constexpr uint32_t c_RaysPerSide = 16;
		for (uint32_t index = 0; index < c_Count; index++)
		{
			scene.Characters[index].GetComponent<TransformComponent>().Scale = glm::vec3(c_Scale);
			scene.Characters[index].MarkModified<TransformComponent>();
			for (uint32_t ray = 0; ray < c_RaysPerSide * c_RaysPerSide; ray++)
				rays.push_back(MakeQuery(getPlace(index) - position + glm::vec3((static_cast<float>(ray % c_RaysPerSide) - 7.5f) * 0.25f,
					(static_cast<float>(ray / c_RaysPerSide) + 0.5f) * 0.5f, 8.0f), glm::vec3(0.001f, 0.0012f, -1.0f)));
		}
		const std::vector<RenderData::RayQueryResult> hits = TraceNow(gpu, renderer, scene.Contents, camera, rays, RayOptions({}, settings));
		CHECK(GetCharacters(renderer).Builds == c_MaxCharacterRebuilds);
		uint32_t met[2] = {};
		for (uint32_t index = 0; index < c_Count; index++)
		{
			CAPTURE(index);
			constexpr size_t c_Rays = size_t(c_RaysPerSide) * c_RaysPerSide;
			for (uint32_t level = 0; level < 2; level++)
			{
				Scene reference;
				AddNeutralPostProcess(reference);
				const Ref<Mesh> posed = CreateFromLevel(*scene.GetSource().Pose(scene.GetSource().GetPalette(pose)), level);
				AddMesh(reference, assets.Add(posed, "Reference"), UUID::Null(), getPlace(index), "Reference").GetComponent<TransformComponent>().Scale = glm::vec3(c_Scale);
				const HitComparison comparison = Compare(BuildTracer(reference), position, std::span(rays).subspan(index * c_Rays, c_Rays), std::span(hits).subspan(index * c_Rays, c_Rays), 1e-4f, 4e-4f);
				met[level] += comparison.Hits > 30 && comparison.Differences + comparison.Holes + comparison.Phantoms + comparison.OtherSurfaces == 0 ? 1 : 0;
			}
		}
		CHECK(met[0] == c_MaxCharacterRebuilds);
		CHECK(met[1] == 1);
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene.Contents, camera, nullptr, RayOptions({}, settings)));
		CHECK(GetCharacters(renderer).Triangles == uint64_t(c_Count) * MeshAccelerationStructures::CountTriangles(mesh, 0));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A structure is built anew soon after its pose went far, and refitted while it sways")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateLimb()));
		Entity bending = scene.Add(glm::vec3(-1.5f, 0.0f, 0.0f));
		Entity swaying = scene.Add(glm::vec3(1.5f, 0.0f, 0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		float time = 0.0f;
		// How many structures the frames built anew.
		const auto walk = [&](uint32_t frames, bool bent)
		{
			uint32_t builds = 0;
			for (uint32_t frame = 0; frame < frames; frame++)
			{
				time += 0.01f;
				// Both sway by the same little; one of them around a bend.
				std::vector<glm::mat4> pose = bent ? BentChain(c_LimbJoints, 2, c_LimbJointLength) : BentChain(c_LimbJoints, c_LimbJoints, c_LimbJointLength);
				const glm::mat4 sway = glm::rotate(glm::mat4(1.0f), 0.02f * std::sin(time), glm::vec3(0.0f, 0.0f, 1.0f));
				for (glm::mat4& joint : pose)
					joint = sway * joint;
				scene.SetPose(bending, pose);
				pose = BentChain(c_LimbJoints, c_LimbJoints, c_LimbJointLength);
				for (glm::mat4& joint : pose)
					joint = sway * joint;
				scene.SetPose(swaying, pose);
				RunEmptyFrame(gpu);
				REQUIRE(renderer.Render(scene.Contents, camera, nullptr, RayOptions()));
				CHECK(GetCharacters(renderer).Skinned == 2);
				builds += GetCharacters(renderer).Builds;
			}
			return builds;
		};
		CHECK(walk(1, false) == 2);
		// Fewer frames than it takes to grow old, by whatever place each starts at.
		REQUIRE(c_CharacterRebuildFrames >= 2 * (c_CharacterMinRebuildFrames + 4));
		CHECK(walk(c_CharacterMinRebuildFrames, false) == 0);
		CHECK(walk(4, true) == 1);
		CHECK(walk(c_CharacterMinRebuildFrames + 4, true) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Standing and moving characters are met true when the geometry pool grows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateLimb()));
		Entity standing = scene.Add(glm::vec3(-1.0f, 0.0f, 0.0f));
		Entity moving = scene.Add(glm::vec3(1.0f, 0.0f, 0.0f));
		scene.SetPose(standing, SwayingLimb(1.0f));
		scene.SetPose(moving, SwayingLimb(2.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 position(0.0f, 1.0f, 4.0f);
		const SceneCamera camera = LookAt(position, glm::vec3(0.0f, 1.0f, 0.0f));
		const std::vector<RenderData::RayQueryInput> rays = MakeRays(8192, glm::vec3(-2.0f, -1.5f, -5.0f), glm::vec3(2.0f, 1.5f, -3.0f), 15);
		(void)Trace(gpu, renderer, scene.Contents, camera, rays);
		const Ref<GeometryPool> pool = Renderer::GetGeometryPool();
		for (const bool moves : { true, false })
		{
			CAPTURE(moves);
			if (moves)
				scene.SetPose(moving, SwayingLimb(3.0f));
			CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 300);
			CHECK(GetCharacters(renderer).Skinned == (moves ? 1 : 0));
			const uint64_t version = pool->GetBufferVersion();
			const GeometryHandle filler = pool->Allocate(GeometryArena::Static, pool->GetVertexCapacity(GeometryArena::Static), 1, 0).Handle;
			REQUIRE(filler != c_InvalidGeometry);
			REQUIRE(pool->GetBufferVersion() > version);
			if (moves)
				scene.SetPose(moving, SwayingLimb(4.0f));
			// The copy may have missed what the frame before wrote: both are posed anew.
			CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 300);
			CHECK(GetCharacters(renderer).Skinned == 2);
			if (moves)
				scene.SetPose(moving, SwayingLimb(5.0f));
			CheckSame(CompareFrame(gpu, renderer, scene, camera, rays), 300);
			CHECK(GetCharacters(renderer).Skinned == (moves ? 1 : 0));
			pool->Free(filler);
		}
		REQUIRE(RunFramesUntil(gpu, [&]() { return pool->GetStats().PendingFrees == 0; }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A character whose mesh is replaced is posed into a range of the new mesh's size, whatever handle that has")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		// Loaded objects of a pack can be replaced, as an import of a changed file does.
		constexpr AssetHandle c_Limb(0xD200);
		const auto createLimb = [](uint32_t rings) { return CreateSkinnedTube({ .Joints = 4, .RingsPerJoint = rings, .Sides = 12, .JointLength = 0.5f, .Radius = 0.2f }); };
		const std::filesystem::path pack = WriteStreamingPack({ StreamingPackAsset { c_Limb, AssetType::Mesh, "Models/Limb.stmesh", createLimb(2)->Serialize() } });
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		{
			const Ref<GeometryPool> pool = Renderer::GetGeometryPool();
			const std::vector<glm::mat4> pose = SwayingLimb(1.0f);
			SkinSource source(createLimb(2));
			REQUIRE(manager->ReplaceLoadedAsset(c_Limb, source.Skinned));
			Scene scene;
			AddNeutralPostProcess(scene);
			Entity limb = AddMesh(scene, c_Limb, UUID::Null(), glm::vec3(0.0f, 0.0f, 0.0f), "Limb");
			limb.AddComponent<SkinComponent>().Animator = limb.GetComponent<IDComponent>().ID;
			TestSkinningPoses poses;
			poses.Poses[limb.GetHandle()] = pose;
			REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			const glm::vec3 position(0.0f, 1.0f, 4.0f);
			const SceneCamera camera = LookAt(position, glm::vec3(0.0f, 1.0f, 0.0f));
			const std::vector<RenderData::RayQueryInput> rays = MakeRays(8192, glm::vec3(-1.0f, -1.5f, -5.0f), glm::vec3(3.0f, 1.5f, -3.0f), 16);
			(void)Trace(gpu, renderer, scene, camera, rays);
			CHECK(GetCharacters(renderer).Characters == 1);
			// What lies behind the limb's posed vertices: a static sphere, small enough for the first free place.
			const Ref<Mesh> sphere = MeshFactory::CreateSphere(0.5f, 24, 16);
			AssetMetadata metadata;
			metadata.Name = "Sphere";
			const AssetHandle ball = manager->AddMemoryAsset(sphere, metadata);
			AddMesh(scene, ball, UUID::Null(), glm::vec3(2.0f, 1.0f, 0.0f), "Sphere");
			(void)Trace(gpu, renderer, scene, camera, rays);
			const auto check = [&](const SkinSource& shown, const std::vector<RenderData::RayQueryResult>& hits)
			{
				Scene reference;
				AddNeutralPostProcess(reference);
				AssetMetadata posedMetadata;
				posedMetadata.Name = "Reference";
				AddMesh(reference, manager->AddMemoryAsset(shown.Pose(shown.GetPalette(pose)), posedMetadata), UUID::Null(), glm::vec3(0.0f), "Reference");
				AddMesh(reference, ball, UUID::Null(), glm::vec3(2.0f, 1.0f, 0.0f), "Sphere");
				CheckSame(Compare(BuildTracer(reference), position, rays, hits, 2e-5f, 1e-4f), 500);
				CHECK(GetCharacters(renderer).Characters == 1);
			};
			check(source, TraceNow(gpu, renderer, scene, camera, rays));

			// Replaced twice while nothing is drawn, the third object has the first one's geometry handle.
			const GeometryHandle handle = source.Skinned->GetGeometryHandle();
			REQUIRE(manager->ReplaceLoadedAsset(c_Limb, createLimb(3)));
			source.Skinned = nullptr;
			REQUIRE(RunFramesUntil(gpu, [&]() { return !pool->Find(handle) && pool->GetStats().PendingFrees == 0; }));
			SkinSource large(createLimb(40));
			REQUIRE(manager->ReplaceLoadedAsset(c_Limb, large.Skinned));
			REQUIRE(large.Skinned->GetGeometryHandle() == handle);
			check(large, TraceNow(gpu, renderer, scene, camera, rays));

			// Another mesh in the component.
			SkinSource other(createLimb(60));
			AssetMetadata otherMetadata;
			otherMetadata.Name = "Other";
			limb.GetComponent<MeshRendererComponent>().Mesh = manager->AddMemoryAsset(other.Skinned, otherMetadata);
			limb.MarkModified<MeshRendererComponent>();
			check(other, Trace(gpu, renderer, scene, camera, rays));
			RunEmptyFrame(gpu);
			CHECK(Renderer::GetAccelerationStructures()->GetStats().Dynamic == 1);
			scene.UnregisterService<ISkinningPoses>(poses);
		}
		AssetManager::SetActive(nullptr);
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
		// They come within the limits of a frame, and the scene is not ready before the last.
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene.Contents, lookAlong(0.0f), nullptr, RayOptions()));
		CHECK(GetCharacters(renderer).Builds == c_MaxCharacterFirstBuilds);
		CHECK(GetCharacters(renderer).Waiting == RayTracingCharacters::c_MaxCharacters - c_MaxCharacterFirstBuilds);
		CHECK_FALSE(renderer.GetStats().RayTracingReady);
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene.Contents, lookAlong(0.0f), nullptr, RayOptions()));
			CHECK(renderer.GetStats().RayTracingReady == (GetCharacters(renderer).Waiting == 0));
			return GetCharacters(renderer).Waiting == 0;
		}));
		std::vector<bool> met = meets(lookAlong(0.0f));
		CHECK(std::count(met.begin(), met.end(), true) == RayTracingCharacters::c_MaxCharacters);
		CHECK(std::find(met.begin(), met.end(), false) - met.begin() == RayTracingCharacters::c_MaxCharacters); // The farthest are left out
		CHECK(GetCharacters(renderer).Characters == RayTracingCharacters::c_MaxCharacters);
		CHECK(GetCharacters(renderer).LeftOut == c_Count - RayTracingCharacters::c_MaxCharacters);
		CHECK(Renderer::GetAccelerationStructures()->GetStats().Dynamic == RayTracingCharacters::c_MaxCharacters);

		// Amid them both ends are left out. A step to the side brings a new one nearer than one that is met, which is no reason to change
		// any; walking on is.
		REQUIRE(renderer.Render(scene.Contents, lookAlong(56.25f))); // Chosen without those met before
		met = meets(lookAlong(56.25f));
		CHECK_FALSE(met.front());
		CHECK_FALSE(met.back());
		CHECK((meets(lookAlong(58.0f)) == met));
		CHECK(GetCharacters(renderer).Builds == 0);
		CHECK((meets(lookAlong(66.0f)) != met));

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

	TEST_CASE("The room of small characters' posed vertices is counted as the pool gives it out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		// Few enough vertices for the pool to place them within a larger range, at another place in each (GeometryPool::PlaceVertices).
		const SkinSource source(CreateSkinnedTube({ .Joints = 4, .RingsPerJoint = 1, .Sides = 4, .JointLength = 0.5f, .Radius = 0.2f }));
		const uint32_t vertices = static_cast<uint32_t>(source.Skinned->GetPositions().size());
		REQUIRE(vertices == 20);
		CharacterScene scene(assets, source);
		constexpr uint32_t c_Count = 8;
		for (uint32_t index = 0; index < c_Count; index++)
			scene.Add(glm::vec3(static_cast<float>(index), 0.0f, 0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(3.5f, 1.0f, 6.0f), glm::vec3(3.5f, 1.0f, 0.0f));
		const std::vector<RenderData::RayQueryInput> rays = MakeRays(16, glm::vec3(0.0f), glm::vec3(7.0f, 2.0f, 1.0f), 5);
		(void)Trace(gpu, renderer, scene.Contents, camera, rays);
		CHECK(GetCharacters(renderer).Characters == c_Count);
		CHECK(GetCharacters(renderer).VertexBytes == c_Count * GeometryPool::GetAllocationBytes(GeometryArena::Static, vertices, 1));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("In a crowd too large to look at in a frame, one that comes near is met within two rounds, and a cut at once")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 2, .RingsPerJoint = 1, .Sides = 4, .JointLength = 0.5f, .Radius = 0.2f })));
		constexpr uint32_t c_Count = 600;
		constexpr uint32_t c_Round = c_Count / RayTracingCharacters::c_MinProxiesPerFrame + 1; // Frames
		for (uint32_t index = 0; index < c_Count; index++)
			scene.Add(glm::vec3(static_cast<float>(index) * 1.5f, 0.0f, 0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const auto lookAlong = [](float x) { return LookAt(glm::vec3(x, 0.25f, 3.0f), glm::vec3(x, 0.25f, 0.0f)); };
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), glm::vec3(0.001f, 0.0012f, -1.0f));
		SceneCamera camera = lookAlong(0.75f); // Between the first two
		CHECK_FALSE(Trace(gpu, renderer, scene.Contents, camera, { &ray, 1 })[0].IsHit());
		CHECK(GetCharacters(renderer).Characters == RayTracingCharacters::c_MaxCharacters);
		CHECK(GetCharacters(renderer).LeftOut == c_Count - RayTracingCharacters::c_MaxCharacters);

		scene.Characters[500].GetComponent<TransformComponent>().Translation.x = 0.75f;
		scene.Characters[500].MarkModified<TransformComponent>();
		uint32_t frames = 1;
		while (!TraceNow(gpu, renderer, scene.Contents, camera, { &ray, 1 })[0].IsHit() && frames <= 2 * c_Round)
			frames++;
		CHECK(frames <= 2 * c_Round);
		CHECK(GetCharacters(renderer).LeftOut == c_Count - RayTracingCharacters::c_MaxCharacters);
		// One that leaves is let go in the frame it does.
		scene.Characters[500].SetActive(false);
		CHECK_FALSE(TraceNow(gpu, renderer, scene.Contents, camera, { &ray, 1 })[0].IsHit());
		CHECK(GetCharacters(renderer).Characters == RayTracingCharacters::c_MaxCharacters - 1);

		// Elsewhere all are chosen in the first frame, and built as fast as first builds go.
		camera = lookAlong(300.0f);
		const RenderData::RayQueryInput asides[] = { MakeQuery(glm::vec3(-15.0f, 0.0f, 0.0f), glm::vec3(0.001f, 0.0012f, -1.0f)),
			MakeQuery(glm::vec3(15.0f, 0.0f, 0.0f), glm::vec3(0.001f, 0.0012f, -1.0f)) };
		(void)TraceNow(gpu, renderer, scene.Contents, camera, asides);
		CHECK(GetCharacters(renderer).Characters == c_MaxCharacterFirstBuilds);
		CHECK(GetCharacters(renderer).Waiting == RayTracingCharacters::c_MaxCharacters - c_MaxCharacterFirstBuilds);
		for (const RenderData::RayQueryResult& hit : TraceNow(gpu, renderer, scene.Contents, camera, asides))
			CHECK(hit.IsHit());
		CHECK(GetCharacters(renderer).Characters == RayTracingCharacters::c_MaxCharacters);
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

		// One of more meshes than are met at all has as many as fit.
		for (Entity entity : scene.Characters)
		{
			entity.GetComponent<SkinComponent>().Animator = scene.Characters[0].GetComponent<IDComponent>().ID;
			entity.MarkModified<SkinComponent>();
		}
		RenderUntilMet(gpu, renderer, scene.Contents, camera);
		CHECK(GetCharacters(renderer).Characters == RayTracingCharacters::c_MaxCharacters);
		CHECK(GetCharacters(renderer).LeftOut == c_Count * c_Parts - RayTracingCharacters::c_MaxCharacters);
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

			CHECK(structures.IsInUse()); // By characters alone

			// One goes, and another takes its proxy in the same frame.
			const uint32_t proxy = RenderScene::Get(scene.Contents).FindProxy(scene.Characters[1].GetHandle());
			scene.Contents.DestroyEntity(scene.Characters[1]);
			scene.Characters.erase(scene.Characters.begin() + 1);
			Entity next = scene.Add(glm::vec3(-1.0f, 0.5f, 1.0f), glm::vec3(0.0f, 0.0f, 0.8f));
			pose(3.0f);
			CheckSame(CompareFrame(gpu, *renderer, scene, camera, rays), 300);
			REQUIRE(RenderScene::Get(scene.Contents).FindProxy(next.GetHandle()) == proxy);
			RunEmptyFrame(gpu);
			CHECK(structures.GetStats().Dynamic == 4);

			// The pool closes the hole a mesh left, and characters' vertices move with everything else.
			scene.Characters[0].SetActive(false);
			REQUIRE(renderer->Render(scene.Contents, camera, nullptr, RayOptions()));
			scene.Characters[0].SetActive(true);
			REQUIRE(RunFramesUntil(gpu, []() { return Renderer::GetGeometryPool()->GetStats().PendingFrees == 0; }));
			gpu.GetDevice().WaitForIdle();
			const uint32_t moves = Renderer::GetGeometryPool()->GetStats().Moves;
			while (Renderer::GetGeometryPool()->Compact(GeometryPool::c_MaxDefragBytesPerFrame))
			{
			}
			REQUIRE(Renderer::GetGeometryPool()->GetStats().Moves > moves);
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
			RunEmptyFrame(gpu);
			CHECK(structures.GetStats().Dynamic == 0);
			CHECK_FALSE(structures.IsInUse());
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
		TestSkinningPoses edited;
		edited.Poses[entity.GetHandle()] = BentChain(c_LimbJoints, c_LimbJoints, c_LimbJointLength); // Upright
		REQUIRE(scene->RegisterService<ISkinningPoses>(edited));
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
		// With the structure it had.
		CHECK(GetCharacters(renderer).Builds == 0);
		CHECK(GetCharacters(renderer).Refits == 1);
		copy->UnregisterService<ISkinningPoses>(poses);
		scene->UnregisterService<ISkinningPoses>(edited);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Animators whose characters only rays meet are reported as seen")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		MaterialProperties surface;
		surface.BaseColorMap = assets.AddTexture(64, 64, std::vector<uint8_t>(size_t(64) * 64 * 4, uint8_t(200)), TextureFormat::RGBA8);
		CharacterScene scene(assets, SkinSource(CreateLimb()));
		Entity seen = scene.Add(glm::vec3(0.0f, 0.0f, -4.0f));
		Entity behind = scene.Add(glm::vec3(0.0f, 0.0f, 4.0f));
		Entity distant = scene.Add(glm::vec3(0.0f, 0.0f, 400.0f));
		for (Entity entity : { seen, behind, distant })
			scene.SetPose(entity, SwayingLimb(1.0f));
		behind.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(surface);
		behind.MarkModified<MeshRendererComponent>();
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, -1.0f));
		const auto asksForTexture = [&]()
		{
			const std::span<const VisibleTextureUse> uses = renderer.GetVisibleTextures();
			return std::any_of(uses.begin(), uses.end(), [&](const VisibleTextureUse& use) { return use.Texture == surface.BaseColorMap && use.UVPixels > 0.0f; });
		};
		REQUIRE(renderer.Render(scene.Contents, camera));
		CHECK(IsReported(scene.Poses, seen));
		CHECK_FALSE(IsReported(scene.Poses, behind));
		CHECK_FALSE(asksForTexture());
		RenderUntilMet(gpu, renderer, scene.Contents, camera, RayOptions({}, RaySceneSettings()));
		scene.Poses.Reported.clear();
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(scene.Contents, camera, nullptr, RayOptions({}, RaySceneSettings())));
		CHECK(IsReported(scene.Poses, behind));
		CHECK_FALSE(IsReported(scene.Poses, distant));
		CHECK(std::count(scene.Poses.Reported.begin(), scene.Poses.Reported.end(), seen.GetHandle()) == 1);
		// The textures of one that only rays meet are asked for, too.
		CHECK(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene.Contents, camera, nullptr, RayOptions({}, RaySceneSettings())));
			return asksForTexture();
		}));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("An animator that only moves while it is seen walks on behind the camera while rays meet it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 2, .Sides = 8, .JointLength = 1.0f, .Radius = 0.25f, .BlendWeights = false }), "Arm");
		const AssetHandle skeleton = assets.Add(CreateArmSkeleton(), "Skeleton");
		const AssetHandle walk = assets.Add(CreateWaveClip(4.0f, 8.0f, "Walk"), "Walk"); // 2 m a second along +Z
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity walker = scene.CreateEntity("Walker");
		AnimatorComponent& animator = walker.AddComponent<AnimatorComponent>();
		animator.Skeleton = skeleton;
		animator.Clip = walk;
		animator.CullingMode = AnimatorCullingMode::WhenVisible;
		Entity body = AddMesh(scene, tube, UUID::Null(), glm::vec3(0.0f), "Body");
		scene.SetParent(body, walker, false);
		body.AddComponent<SkinComponent>().Animator = walker.GetUUID();
		scene.OnRuntimeStart(SceneRuntimeMode::Play);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		// It walks toward the camera's back.
		const glm::vec3 position(0.0f, 0.5f, 12.0f);
		const SceneCamera camera = LookAt(position, position + glm::vec3(0.0f, 0.0f, 1.0f));
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const auto update = [&](uint32_t frames, bool rays)
		{
			for (uint32_t frame = 0; frame < frames; frame++)
			{
				scene.OnUpdateRuntime(1.0f / 60.0f);
				RunEmptyFrame(gpu);
				REQUIRE(renderer.Render(scene, camera, nullptr, rays ? RayOptions() : SceneRenderOptions()));
			}
		};
		const auto getPlace = [&]()
		{
			SkeletonPose pose;
			REQUIRE(scene.GetService<ISkinningPoses>()->GetPose(walker.GetHandle(), pose));
			return pose.Joints[0][3].z;
		};
		update(2, false);
		const float unseen = getPlace();
		update(20, false);
		CHECK(getPlace() == unseen);

		// The rays' first frames wake it; from then on every hit is of the clip's moment, as its pose is.
		update(4, true);
		const float distance = TraceNow(gpu, renderer, scene, camera, { &ray, 1 })[0].Distance;
		const float place = getPlace();
		CHECK(distance == doctest::Approx(12.0f - 0.25f - place).epsilon(0.005));
		update(29, true);
		scene.OnUpdateRuntime(1.0f / 60.0f);
		const float later = TraceNow(gpu, renderer, scene, camera, { &ray, 1 })[0].Distance;
		CHECK(getPlace() - place == doctest::Approx(1.0f).epsilon(0.01));
		CHECK(distance - later == doctest::Approx(1.0f).epsilon(0.02));
		scene.OnRuntimeStop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
