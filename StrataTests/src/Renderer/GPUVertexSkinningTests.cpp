#include <doctest/doctest.h>
#include <glm/gtc/matrix_transform.hpp>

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
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	struct PosedVertices
	{
		std::vector<glm::vec3> Positions;
		std::vector<MeshVertexAttributes> Attributes;
	};

	// The mesh's vertices as the compute shader writes them, once per palette (an empty one: the bind pose).
	std::vector<PosedVertices> PoseOnGPU(GPUContext& gpu, const SkinSource& source, const std::vector<std::vector<glm::mat4>>& palettes)
	{
		const Mesh& mesh = *source.Skinned;
		REQUIRE(mesh.GetGeometry());
		const uint32_t vertices = static_cast<uint32_t>(source.Positions.size());
		nvrhi::IDevice* device = gpu.GetNvrhiDevice();
		const Ref<GeometryPool> pool = Renderer::GetGeometryPool();
		std::vector<GeometryHandle> ranges;
		std::vector<uint32_t> firstJoints;
		std::vector<RenderData::AffineTransform> joints(3); // A palette starts anywhere
		for (const std::vector<glm::mat4>& palette : palettes)
		{
			ranges.push_back(pool->Allocate(GeometryArena::Static, vertices, 1, 0).Handle);
			REQUIRE(ranges.back() != c_InvalidGeometry);
			firstJoints.push_back(palette.empty() ? VertexSkinJob::c_BindPose : static_cast<uint32_t>(joints.size()));
			for (const glm::mat4& joint : palette)
				joints.push_back(RenderData::AffineTransform::FromMatrix(joint));
		}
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
		std::vector<VertexSkinJob> jobs;
		for (size_t index = 0; index < palettes.size(); index++)
			jobs.push_back({ mesh.GetGeometry()->FirstVertex, pool->Find(ranges[index])->FirstVertex, vertices, firstJoints[index] });
		const nvrhi::CommandListHandle commandList = device->createCommandList();
		commandList->open();
		commandList->writeBuffer(jointBuffer, joints.data(), jointsDesc.byteSize);
		skinning->Record(commandList, *pool, set, jobs);
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));

		std::vector<PosedVertices> posed(palettes.size());
		for (size_t index = 0; index < palettes.size(); index++)
		{
			const uint64_t first = pool->Find(ranges[index])->FirstVertex;
			std::vector<uint8_t> bytes = ReadBufferRange(gpu, pool->GetPositionBuffer(GeometryArena::Static), first * GeometryPool::c_PositionStride, uint64_t(vertices) * GeometryPool::c_PositionStride);
			REQUIRE(bytes.size() == vertices * sizeof(glm::vec3));
			posed[index].Positions.resize(vertices);
			std::memcpy(posed[index].Positions.data(), bytes.data(), bytes.size());
			bytes = ReadBufferRange(gpu, pool->GetAttributeBuffer(GeometryArena::Static), first * GeometryPool::c_AttributeStride, uint64_t(vertices) * GeometryPool::c_AttributeStride);
			REQUIRE(bytes.size() == vertices * sizeof(MeshVertexAttributes));
			posed[index].Attributes.resize(vertices);
			std::memcpy(posed[index].Attributes.data(), bytes.data(), bytes.size());
			pool->Free(ranges[index]);
		}
		return posed;
	}

	glm::mat4 BlendJoints(const MeshSkinVertex& vertex, const std::vector<glm::mat4>& palette)
	{
		glm::mat4 blended(0.0f);
		for (int influence = 0; influence < 4; influence++)
			blended += palette[vertex.Joints[influence]] * (static_cast<float>(vertex.Weights[influence]) / 65535.0f);
		return blended;
	}

	bool IsFinite(const glm::vec3& vector)
	{
		return std::isfinite(vector.x) && std::isfinite(vector.y) && std::isfinite(vector.z);
	}

}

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
		const uint32_t vertices = static_cast<uint32_t>(source.Positions.size());
		const std::vector<glm::mat4> palette = source.GetPalette(pose);
		std::vector<PosedVertices> computedVertices = PoseOnGPU(gpu, source, { palette, {} });
		CHECK((computedVertices[1].Positions == source.Positions));
		CHECK(std::memcmp(computedVertices[1].Attributes.data(), source.Attributes.data(), vertices * sizeof(MeshVertexAttributes)) == 0);

		// The CPU's arithmetic is another order of the same sums.
		std::vector<glm::vec3>& positions = computedVertices[0].Positions;
		std::vector<MeshVertexAttributes>& attributes = computedVertices[0].Attributes;
		float farthest = 0.0f;
		float leastTurned = 1.0f;
		size_t otherTexCoords = 0;
		for (uint32_t vertex = 0; vertex < vertices; vertex++)
		{
			farthest = std::max(farthest, glm::distance(positions[vertex], SkinPosition(source.Positions[vertex], source.Skin[vertex], palette)));
			const glm::mat4 blended = BlendJoints(source.Skin[vertex], palette);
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
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Joints that mirror, flatten or are no numbers leave vertices rays can meet")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// Every ring follows one joint alone.
		const SkinSource source(CreateSkinnedTube({ .Joints = 4, .RingsPerJoint = 2, .Sides = 8, .JointLength = 0.5f, .Radius = 0.2f, .BlendWeights = false }));
		(void)assets.Add(source.Skinned, "Tube");
		std::vector<glm::mat4> palette(4, glm::mat4(1.0f));
		palette[1] = glm::scale(glm::rotate(glm::mat4(1.0f), 0.4f, glm::vec3(0.0f, 0.0f, 1.0f)), glm::vec3(-1.0f, 1.0f, 1.5f));
		palette[2] = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(0.0f));
		palette[3][3].y = std::numeric_limits<float>::infinity();
		const PosedVertices posed = PoseOnGPU(gpu, source, { palette })[0];
		uint32_t counts[4] = {};
		for (size_t vertex = 0; vertex < source.Positions.size(); vertex++)
		{
			CAPTURE(vertex);
			const uint32_t joint = source.Skin[vertex].Joints[0];
			CAPTURE(joint);
			counts[joint]++;
			const glm::vec3& position = posed.Positions[vertex];
			const glm::vec3& normal = posed.Attributes[vertex].Normal;
			const glm::vec3 tangent(posed.Attributes[vertex].Tangent);
			REQUIRE(IsFinite(position));
			CHECK(glm::length(normal) == doctest::Approx(1.0f).epsilon(1e-4));
			CHECK(glm::length(tangent) == doctest::Approx(1.0f).epsilon(1e-4));
			if (joint < 2)
			{
				// The mirrored normal is on the side the mirrored surface shows, as the inverse transpose puts it.
				const glm::mat4 blended = BlendJoints(source.Skin[vertex], palette);
				CHECK(glm::distance(position, SkinPosition(source.Positions[vertex], source.Skin[vertex], palette)) < 2e-6f);
				CHECK(glm::dot(normal, glm::normalize(glm::transpose(glm::inverse(glm::mat3(blended))) * source.Attributes[vertex].Normal)) > 0.9999f);
			}
			else if (joint == 2)
			{
				CHECK(glm::distance(position, glm::vec3(0.0f, 1.0f, 0.0f)) < 1e-6f);
				CHECK(normal == source.Attributes[vertex].Normal);
			}
			else
			{
				CHECK(position == glm::vec3(0.0f));
			}
		}
		for (const uint32_t count : counts)
			CHECK(count > 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
