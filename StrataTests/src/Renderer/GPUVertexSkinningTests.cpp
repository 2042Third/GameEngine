#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/VertexSkinning.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

TEST_SUITE("GPU.Renderer.VertexSkinning")
{
	TEST_CASE("The compute shader puts vertices where the vertex shader draws them, and copies the bind pose as it is")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MaterialProperties surface;
		surface.BaseColor = glm::vec4(0.8f, 0.5f, 0.2f, 1.0f);
		surface.Roughness = 0.4f;
		// Weights shared by joints, in a pose of no round numbers.
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 4, .RingsPerJoint = 6, .Sides = 12, .JointLength = 0.5f, .Radius = 0.2f })), assets.AddMaterial(surface));
		AddSun(scene.Contents, glm::normalize(glm::vec3(0.3f, -1.0f, -0.4f)), 3.0f);
		Entity character = scene.Add(glm::vec3(0.0f));
		const std::vector<glm::mat4> pose = SwayingChain(4, 1.3f, 0.5f);
		scene.SetPose(character, pose);
		const SkinSource& source = scene.GetSource();
		const Mesh& mesh = *source.Skinned;
		REQUIRE(mesh.GetGeometry());
		const uint32_t vertices = static_cast<uint32_t>(source.Positions.size());

		// The posed and the bind-pose vertices, each in a range of their own.
		nvrhi::IDevice* device = gpu.GetNvrhiDevice();
		const Ref<GeometryPool> pool = Renderer::GetGeometryPool();
		const GeometryHandle posed = pool->Allocate(GeometryArena::Static, vertices, 1, 0).Handle;
		const GeometryHandle bind = pool->Allocate(GeometryArena::Static, vertices, 1, 0).Handle;
		REQUIRE(posed != c_InvalidGeometry);
		REQUIRE(bind != c_InvalidGeometry);
		const std::vector<glm::mat4> palette = source.GetPalette(pose);
		std::vector<RenderData::AffineTransform> joints(3); // A palette starts anywhere
		for (const glm::mat4& joint : palette)
			joints.push_back(RenderData::AffineTransform::FromMatrix(joint));
		nvrhi::BufferDesc jointsDesc;
		jointsDesc.byteSize = joints.size() * sizeof(RenderData::AffineTransform);
		jointsDesc.structStride = sizeof(RenderData::AffineTransform);
		jointsDesc.initialState = nvrhi::ResourceStates::ShaderResource;
		jointsDesc.keepInitialState = true;
		jointsDesc.debugName = "TestJoints";
		const nvrhi::BufferHandle jointBuffer = device->createBuffer(jointsDesc);
		REQUIRE(jointBuffer);
		const Ref<const VertexSkinning> skinning = VertexSkinning::Create(device);
		REQUIRE(skinning);
		const nvrhi::BindingSetHandle set = device->createBindingSet(VertexSkinning::DescribeBindings(*pool, jointBuffer), skinning->GetLayout());
		REQUIRE(set);
		const nvrhi::CommandListHandle commandList = device->createCommandList();
		commandList->open();
		commandList->writeBuffer(jointBuffer, joints.data(), jointsDesc.byteSize);
		const VertexSkinJob jobs[] = {
			{ mesh.GetGeometry()->FirstVertex, pool->Find(posed)->FirstVertex, vertices, 3 },
			{ mesh.GetGeometry()->FirstVertex, pool->Find(bind)->FirstVertex, vertices, VertexSkinJob::c_BindPose }
		};
		skinning->Record(commandList, *pool, set, jobs);
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));

		const auto readPositions = [&](GeometryHandle handle)
		{
			const std::vector<uint8_t> bytes = ReadBufferRange(gpu, pool->GetPositionBuffer(GeometryArena::Static), uint64_t(pool->Find(handle)->FirstVertex) * GeometryPool::c_PositionStride,
				uint64_t(vertices) * GeometryPool::c_PositionStride);
			std::vector<glm::vec3> positions(vertices);
			REQUIRE(bytes.size() == vertices * sizeof(glm::vec3));
			std::memcpy(positions.data(), bytes.data(), bytes.size());
			return positions;
		};
		const auto readAttributes = [&](GeometryHandle handle)
		{
			const std::vector<uint8_t> bytes = ReadBufferRange(gpu, pool->GetAttributeBuffer(GeometryArena::Static), uint64_t(pool->Find(handle)->FirstVertex) * GeometryPool::c_AttributeStride,
				uint64_t(vertices) * GeometryPool::c_AttributeStride);
			std::vector<MeshVertexAttributes> attributes(vertices);
			REQUIRE(bytes.size() == vertices * sizeof(MeshVertexAttributes));
			std::memcpy(attributes.data(), bytes.data(), bytes.size());
			return attributes;
		};
		CHECK((readPositions(bind) == source.Positions));
		const std::vector<MeshVertexAttributes> bindAttributes = readAttributes(bind);
		CHECK(std::memcmp(bindAttributes.data(), source.Attributes.data(), vertices * sizeof(MeshVertexAttributes)) == 0);

		// The CPU's arithmetic is another order of the same sums.
		std::vector<glm::vec3> positions = readPositions(posed);
		std::vector<MeshVertexAttributes> attributes = readAttributes(posed);
		float farthest = 0.0f;
		float leastTurned = 1.0f;
		size_t otherTexCoords = 0;
		for (uint32_t vertex = 0; vertex < vertices; vertex++)
		{
			farthest = std::max(farthest, glm::distance(positions[vertex], SkinPosition(source.Positions[vertex], source.Skin[vertex], palette)));
			glm::mat4 blended(0.0f);
			for (int influence = 0; influence < 4; influence++)
				blended += palette[source.Skin[vertex].Joints[influence]] * (static_cast<float>(source.Skin[vertex].Weights[influence]) / 65535.0f);
			const glm::vec3 normal = glm::normalize(glm::transpose(glm::inverse(glm::mat3(blended))) * source.Attributes[vertex].Normal);
			const glm::vec3 tangent = glm::normalize(glm::mat3(blended) * glm::vec3(source.Attributes[vertex].Tangent));
			leastTurned = std::min({ leastTurned, glm::dot(normal, attributes[vertex].Normal), glm::dot(tangent, glm::vec3(attributes[vertex].Tangent)) });
			CHECK(attributes[vertex].Tangent.w == source.Attributes[vertex].Tangent.w);
			otherTexCoords += attributes[vertex].TexCoord == source.Attributes[vertex].TexCoord ? 0 : 1;
		}
		MESSAGE("The compute shader's vertices lie at most ", farthest, " m off the CPU's");
		CHECK(farthest < 2e-6f);
		CHECK(leastTurned > 0.99999f);
		CHECK(otherTexCoords == 0);

		// The vertices the compute shader wrote, drawn as a mesh without a skin, against the vertex shader's skinning.
		std::string error;
		const Ref<Mesh> computed = Mesh::Create(std::move(positions), std::move(attributes), mesh.GetIndices(), mesh.GetSubmeshes(), &error);
		REQUIRE_MESSAGE(computed, error);
		Scene plain;
		AddNeutralPostProcess(plain);
		AddSun(plain, glm::normalize(glm::vec3(0.3f, -1.0f, -0.4f)), 3.0f);
		AddMesh(plain, assets.Add(computed, "Computed"), scene.Characters[0].GetComponent<MeshRendererComponent>().Material, glm::vec3(0.0f), "Computed");
		constexpr uint32_t c_Size = 512;
		const SceneCamera camera = LookAt(glm::vec3(1.0f, 1.5f, 3.0f), glm::vec3(0.0f, 0.9f, 0.0f));
		std::vector<ReadbackImage> depths(2);
		std::vector<ReadbackImage> colors(2);
		uint32_t index = 0;
		for (Scene* drawn : { &scene.Contents, &plain })
		{
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			colors[index] = RenderToImage(renderer, *drawn, camera);
			REQUIRE(Renderer::ReadTexture(renderer.GetDepthTexture(), depths[index]));
			CHECK(GetDrawnCounts(renderer).SkinnedInstances == (index == 0 ? 1u : 0u));
			index++;
		}
		// The same surface under every pixel, to the rounding of the two stages' sums (a compiler may fuse those of one of them).
		REQUIRE(depths[0].BytesPerPixel == sizeof(float));
		REQUIRE(depths[0].Pixels.size() == depths[1].Pixels.size());
		size_t covered = 0;
		size_t others = 0;
		size_t edges = 0;
		float largest = 0.0f; // In meters
		for (size_t offset = 0; offset < depths[0].Pixels.size(); offset += sizeof(float))
		{
			glm::vec2 depth(0.0f);
			std::memcpy(&depth.x, depths[0].Pixels.data() + offset, sizeof(float));
			std::memcpy(&depth.y, depths[1].Pixels.data() + offset, sizeof(float));
			if (depth == glm::vec2(0.0f))
				continue;
			covered++;
			others += depth.x != depth.y ? 1 : 0;
			if (depth.x == 0.0f || depth.y == 0.0f)
				edges++; // One of them has its silhouette a rounding farther
			else
				largest = std::max(largest, std::abs(camera.Near / depth.x - camera.Near / depth.y));
		}
		MESSAGE(covered, " pixels, ", others, " of another depth, by at most ", largest, " m, ", edges, " covered by one of them only");
		CHECK(covered > 10'000);
		CHECK(edges <= 2);
		CHECK(largest < 5e-5f);
		CHECK(MaxDifference(colors[0], colors[1]) <= 1);
		pool->Free(posed);
		pool->Free(bind);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
