#include "Renderer/SceneRendererTestUtils.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/AssetPackWriter.h"
#include "Strata/Renderer/BindlessTextureTable.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/RendererComponents.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <limits>
#include <map>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = c_SceneTestSize;

	// A sphere with three levels of detail (each simplified level has fewer triangles).
	Ref<Mesh> CreateLODSphere(std::vector<uint32_t>& outTriangleCounts)
	{
		Ref<Mesh> source = MeshFactory::CreateSphere(0.5f, 48, 24);
		REQUIRE(source);
		std::vector<uint32_t> indices = source->GetIndices();
		const std::vector<MeshUtils::GeneratedLOD> levels = MeshUtils::GenerateLODs(source->GetPositions(), source->GetAttributes(), indices, 2);
		REQUIRE(levels.size() == 2);

		Submesh submesh = source->GetSubmeshes()[0];
		submesh.LODs = { MeshLOD { 0, static_cast<uint32_t>(indices.size()) } };
		outTriangleCounts = { static_cast<uint32_t>(indices.size() / 3) };
		for (const MeshUtils::GeneratedLOD& generated : levels)
		{
			// Without the errors: these levels are chosen by halving the screen fraction.
			const std::vector<uint32_t>& level = generated.Indices;
			submesh.LODs.push_back(MeshLOD { static_cast<uint32_t>(indices.size()), static_cast<uint32_t>(level.size()) });
			outTriangleCounts.push_back(static_cast<uint32_t>(level.size() / 3));
			indices.insert(indices.end(), level.begin(), level.end());
		}
		REQUIRE(outTriangleCounts[1] < outTriangleCounts[0]);
		REQUIRE(outTriangleCounts[2] < outTriangleCounts[1]);
		std::string error;
		Ref<Mesh> mesh = Mesh::Create(source->GetPositions(), source->GetAttributes(), std::move(indices), { submesh }, &error);
		REQUIRE_MESSAGE(mesh, error);
		return mesh;
	}

	glm::vec3 SRGBToLinear(const glm::u8vec4& pixel)
	{
		auto decode = [](uint8_t value)
		{
			const float encoded = static_cast<float>(value) / 255.0f;
			return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
		};
		return glm::vec3(decode(pixel.r), decode(pixel.g), decode(pixel.b));
	}

}

TEST_SUITE("GPU.SceneRenderer")
{
	TEST_CASE("Lit meshes render, empty pixels show the clear color, and entities can be picked")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		Scene scene;
		AddNeutralPostProcess(scene);
		Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		Entity sun = scene.CreateEntity("Sun");
		sun.AddComponent<DirectionalLightComponent>().Intensity = 2.0f; // Shines along -Z, toward the cube's +Z face

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		camera.ClearColor = { 0.2f, 0.4f, 0.6f, 1.0f };
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().Rendered);

		const glm::u8vec4 center = GetPixelRGBA8(image, c_Size / 2, c_Size / 2);
		CHECK(center.r > 150); // White default material facing the light (the default ambient is slightly blue)
		CHECK(std::abs(center.r - center.g) <= 2);
		CHECK(std::abs(center.g - center.b) <= 2);
		const glm::u8vec4 corner = GetPixelRGBA8(image, 1, 1);
		CHECK(std::abs(corner.r - 51) <= 1); // Clear color passes through unchanged (sRGB) with neutral post-processing
		CHECK(std::abs(corner.g - 102) <= 1);
		CHECK(std::abs(corner.b - 153) <= 1);

		CHECK(renderer.GetEntityAt(scene, c_Size / 2, c_Size / 2) == cube);
		CHECK_FALSE(renderer.GetEntityAt(scene, 1, 1));
		CHECK_FALSE(renderer.GetEntityAt(scene, c_Size, 0)); // Outside the viewport

		CHECK(renderer.GetStats().Lights == 1);
		const DrawnCounts drawn = GetDrawnCounts(renderer);
		CHECK(drawn.Instances == 1);
		CHECK(drawn.Draws == 1);
		CHECK(drawn.Triangles == 12);
		CHECK(drawn.InstancesPerLOD[0] == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Front faces are counter-clockwise and back faces are culled unless double-sided")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle red = assets.AddMaterial(UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
		MaterialProperties doubleSidedProperties = UnlitColor({ 0.0f, 1.0f, 0.0f, 1.0f });
		doubleSidedProperties.DoubleSided = true;
		const AssetHandle doubleSided = assets.AddMaterial(doubleSidedProperties);

		Scene scene;
		AddNeutralPostProcess(scene);
		Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, red, glm::vec3(0.0f), "Quad"); // Faces +Z

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);

		const ReadbackImage front = RenderToImage(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f)));
		CHECK(GetPixelRGBA8(front, c_Size / 2, c_Size / 2) == glm::u8vec4(255, 0, 0, 255));

		const ReadbackImage back = RenderToImage(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, -2.0f), glm::vec3(0.0f)));
		CHECK(GetPixelRGBA8(back, c_Size / 2, c_Size / 2) == glm::u8vec4(0, 0, 0, 255));

		quad.GetComponent<MeshRendererComponent>().Material = doubleSided;
		quad.MarkModified<MeshRendererComponent>();
		const ReadbackImage backDoubleSided = RenderToImage(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, -2.0f), glm::vec3(0.0f)));
		CHECK(GetPixelRGBA8(backDoubleSided, c_Size / 2, c_Size / 2) == glm::u8vec4(0, 255, 0, 255));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Mirrored transforms keep their outside facing out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle red = assets.AddMaterial(UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }));

		Scene scene;
		AddNeutralPostProcess(scene);
		Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		AddSun(scene, glm::vec3(0.3f, -0.2f, -1.0f), 3.0f, false);

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(1.5f, 1.2f, 3.0f), glm::vec3(0.0f));
		const ReadbackImage reference = RenderToImage(renderer, scene, camera);

		// A cube is symmetric: mirrored along any axis it must look exactly the same. Rendered inside out, the far
		// (unlit) faces would show instead.
		for (const glm::vec3& scale : { glm::vec3(-1.0f, 1.0f, 1.0f), glm::vec3(1.0f, -1.0f, 1.0f), glm::vec3(-1.0f, -1.0f, -1.0f) })
		{
			CAPTURE(scale);
			cube.GetComponent<TransformComponent>().Scale = scale;
			cube.MarkModified<TransformComponent>();
			const ReadbackImage mirrored = RenderToImage(renderer, scene, camera);
			CHECK(MaxDifference(mirrored, reference) <= 2);
			CHECK(renderer.GetEntityAt(scene, c_Size / 2, c_Size / 2) == cube);
		}

		// Mirrored and regular instances of one mesh are drawn in separate batches with opposite winding.
		cube.GetComponent<TransformComponent>().Scale = glm::vec3(-1.0f, 1.0f, 1.0f);
		cube.MarkModified<TransformComponent>();
		AddMesh(scene, BuiltinAssets::CubeMesh, red, glm::vec3(0.0f, 0.0f, -3.0f), "Regular");
		Entity mirroredQuad = AddMesh(scene, BuiltinAssets::QuadMesh, red, glm::vec3(0.0f, 0.0f, 1.5f), "MirroredQuad");
		mirroredQuad.GetComponent<TransformComponent>().Scale = glm::vec3(0.2f, -0.2f, 0.2f); // Still faces +Z
		CHECK(renderer.Render(scene, camera));
		CHECK(GetDrawnCounts(renderer).Draws == 3);
		const glm::uvec2 quadPixel = ProjectToPixel(camera, glm::vec3(0.0f, 0.0f, 1.5f), c_Size);
		CHECK(renderer.GetEntityAt(scene, quadPixel.x, quadPixel.y) == mirroredQuad);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Transparent surfaces blend over opaque ones and the nearest surface wins depth")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle red = assets.AddMaterial(UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
		const AssetHandle blue = assets.AddMaterial(UnlitColor({ 0.0f, 0.0f, 1.0f, 1.0f }));
		MaterialProperties glassProperties = UnlitColor({ 0.0f, 1.0f, 0.0f, 0.5f });
		glassProperties.AlphaMode = MaterialAlphaMode::Blend;
		const AssetHandle glass = assets.AddMaterial(glassProperties);

		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::QuadMesh, red, glm::vec3(0.0f, 0.0f, 0.0f), "Back");
		Entity front = AddMesh(scene, BuiltinAssets::QuadMesh, blue, glm::vec3(0.0f, 0.0f, 0.5f), "Front");
		front.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f); // Covers only the center

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(GetPixelRGBA8(image, c_Size / 2, c_Size / 2) == glm::u8vec4(0, 0, 255, 255)); // Nearer quad
		CHECK(GetPixelRGBA8(image, c_Size / 2 + 12, c_Size / 2) == glm::u8vec4(255, 0, 0, 255));

		AddMesh(scene, BuiltinAssets::QuadMesh, glass, glm::vec3(0.0f, 0.0f, 1.0f), "Glass");
		image = RenderToImage(renderer, scene, camera);
		// 50% green over red in linear space, then sRGB-encoded: about 188 for both channels.
		const glm::u8vec4 blended = GetPixelRGBA8(image, c_Size / 2 + 12, c_Size / 2);
		CHECK(std::abs(blended.r - 188) <= 2);
		CHECK(std::abs(blended.g - 188) <= 2);
		CHECK(blended.b == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Overlapping transparent surfaces are drawn back to front")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		auto glass = [&](const glm::vec3& color)
		{
			MaterialProperties properties = UnlitColor(glm::vec4(color, 0.5f));
			properties.AlphaMode = MaterialAlphaMode::Blend;
			properties.DoubleSided = true;
			return assets.AddMaterial(properties);
		};

		Scene scene;
		AddNeutralPostProcess(scene);
		// Registered nearest first, so drawing in registry order would be wrong from +Z.
		AddMesh(scene, BuiltinAssets::QuadMesh, glass({ 1.0f, 0.0f, 0.0f }), glm::vec3(0.0f, 0.0f, 0.5f), "Red");
		AddMesh(scene, BuiltinAssets::QuadMesh, glass({ 0.0f, 1.0f, 0.0f }), glm::vec3(0.0f, 0.0f, 0.0f), "Green");

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		// Front surface at 50% over (back surface at 50% over black): front 0.5, back 0.25 (linear) = 188 and 137 (sRGB).
		const glm::u8vec4 fromFront = GetPixelRGBA8(RenderToImage(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f))), c_Size / 2, c_Size / 2);
		CHECK(std::abs(fromFront.r - 188) <= 2);
		CHECK(std::abs(fromFront.g - 137) <= 2);
		const glm::u8vec4 fromBehind = GetPixelRGBA8(RenderToImage(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, -3.0f), glm::vec3(0.0f))), c_Size / 2, c_Size / 2);
		CHECK(std::abs(fromBehind.r - 137) <= 2);
		CHECK(std::abs(fromBehind.g - 188) <= 2);
		CHECK(renderer.GetStats().DrawCalls == 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Instances of a mesh are drawn with one instanced draw call, whatever their materials")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle red = assets.AddMaterial(UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
		const AssetHandle green = assets.AddMaterial(UnlitColor({ 0.0f, 1.0f, 0.0f, 1.0f }));

		Scene scene;
		AddNeutralPostProcess(scene);
		std::vector<Entity> cubes;
		for (int index = 0; index < 5; index++)
		{
			Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, red, glm::vec3(static_cast<float>(index - 2) * 1.5f, 0.0f, 0.0f), "Cube");
			cube.GetComponent<TransformComponent>().Scale = glm::vec3(0.8f);
			cubes.push_back(cube);
		}

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 7.0f), glm::vec3(0.0f));
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		const DrawnCounts drawn = GetDrawnCounts(renderer);
		CHECK(drawn.Draws == 1);
		CHECK(drawn.Instances == 5);
		CHECK(drawn.Triangles == 60);
		for (size_t index = 0; index < cubes.size(); index++)
		{
			const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(static_cast<float>(index) * 1.5f - 3.0f, 0.0f, 0.4f), c_Size);
			CHECK(GetPixelRGBA8(image, pixel.x, pixel.y) == glm::u8vec4(255, 0, 0, 255));
			CHECK(renderer.GetEntityAt(scene, pixel.x, pixel.y) == cubes[index]);
		}

		// A different material joins the batch: shaders read the material of each instance.
		cubes[4].GetComponent<MeshRendererComponent>().Material = green;
		cubes[4].MarkModified<MeshRendererComponent>();
		const ReadbackImage mixed = RenderToImage(renderer, scene, camera);
		const DrawnCounts mixedDrawn = GetDrawnCounts(renderer);
		CHECK(mixedDrawn.Draws == 1);
		CHECK(mixedDrawn.Instances == 5);
		for (size_t index = 0; index < cubes.size(); index++)
		{
			const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(static_cast<float>(index) * 1.5f - 3.0f, 0.0f, 0.4f), c_Size);
			CHECK(GetPixelRGBA8(mixed, pixel.x, pixel.y) == (index == 4 ? glm::u8vec4(0, 255, 0, 255) : glm::u8vec4(255, 0, 0, 255)));
		}

		// Split by material on request (a CPU path option), with the same image.
		SceneRendererSpecification specification;
		specification.GPUDriven = GPUDrivenMode::Off;
		specification.BatchAcrossMaterials = false;
		SceneRenderer split(specification);
		split.SetViewportSize(c_Size, c_Size);
		CHECK(MaxDifference(RenderToImage(split, scene, camera), mixed) == 0);
		CHECK(split.GetStats().DrawCalls == 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Batches of different meshes share a draw call per pipeline state, drawing what a draw per batch draws")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle orange = assets.AddMaterial(UnlitColor({ 1.0f, 0.5f, 0.0f, 1.0f }));
		MaterialProperties doubleSidedProperties = UnlitColor({ 0.0f, 0.6f, 1.0f, 1.0f });
		doubleSidedProperties.DoubleSided = true;
		const AssetHandle doubleSided = assets.AddMaterial(doubleSidedProperties);
		// Six distinct meshes in the geometry pool, some mirrored, one double-sided, under a sun's shadows.
		const std::vector<AssetHandle> meshes = { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::CylinderMesh, BuiltinAssets::ConeMesh,
			BuiltinAssets::TorusMesh, BuiltinAssets::CapsuleMesh };
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::PlaneMesh, orange, glm::vec3(0.0f, -0.6f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(12.0f);
		AddSun(scene, glm::normalize(glm::vec3(-0.4f, -1.0f, -0.3f)), 3.0f);
		for (size_t index = 0; index < 18; index++)
		{
			const glm::vec3 position(static_cast<float>(index % 6) * 1.4f - 3.5f, 0.0f, static_cast<float>(index / 6) * 1.4f - 1.4f);
			Entity entity = AddMesh(scene, meshes[index % meshes.size()], index == 7 ? doubleSided : orange, position, "Shape");
			if (index % 5 == 0)
				entity.GetComponent<TransformComponent>().Scale = glm::vec3(-0.8f, 0.8f, 0.8f);
			else
				entity.GetComponent<TransformComponent>().Scale = glm::vec3(0.8f);
		}
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 5.0f, 7.0f), glm::vec3(0.0f));

		// The CPU path's batches (GPU.SceneRenderer.GPUDriven compares the GPU path's draws with them).
		SceneRendererSpecification bucketSpecification;
		bucketSpecification.GPUDriven = GPUDrivenMode::Off;
		SceneRenderer buckets(bucketSpecification);
		buckets.SetViewportSize(c_Size, c_Size);
		const ReadbackImage bucketImage = RenderToImage(buckets, scene, camera);
		const SceneRendererStats bucketStats = buckets.GetStats();
		SceneRendererSpecification perDrawSpecification = bucketSpecification;
		perDrawSpecification.IndirectMode = IndirectDrawMode::PerDraw;
		SceneRenderer perDraw(perDrawSpecification);
		perDraw.SetViewportSize(c_Size, c_Size);
		const ReadbackImage perDrawImage = RenderToImage(perDraw, scene, camera);
		const SceneRendererStats perDrawStats = perDraw.GetStats();

		CHECK(MaxDifference(bucketImage, perDrawImage) == 0);
		for (uint32_t y = 0; y < c_Size; y += 3)
		{
			for (uint32_t x = 0; x < c_Size; x += 3)
				REQUIRE(buckets.GetEntityAt(scene, x, y) == perDraw.GetEntityAt(scene, x, y));
		}
		// The same batches; a draw per batch, or (where the device draws indirect) one call per bucket of the passes' states.
		CHECK(bucketStats.OpaqueDrawCalls == perDrawStats.OpaqueDrawCalls);
		CHECK(bucketStats.ShadowDrawCalls == perDrawStats.ShadowDrawCalls);
		CHECK(perDrawStats.DrawCommands == 2 * perDrawStats.OpaqueDrawCalls + perDrawStats.ShadowDrawCalls);
		const GraphicsDeviceInfo& info = gpu.GetDevice().GetInfo();
		if (info.SupportsMultiDrawIndirect && info.SupportsDrawIndirectFirstInstance)
		{
			// Front-facing, mirrored and double-sided buckets in the prepass and the opaque pass, and the cascades' buckets.
			CHECK(bucketStats.DrawCommands < perDrawStats.DrawCommands);
			CHECK(bucketStats.DrawCommands <= 2 * 3 + 4 * 3);
		}
		else
		{
			CHECK(bucketStats.DrawCommands == perDrawStats.DrawCommands);
		}

		// Buckets with more draws than one indirect call may issue are split into several calls (the device's
		// maxDrawIndirectCount, or a lower MaxDrawsPerIndirectCall): one draw per call issues what a draw per batch issues,
		// two per call fewer calls, and both draw the same.
		for (const uint32_t maxDraws : { 1u, 2u })
		{
			CAPTURE(maxDraws);
			SceneRendererSpecification splitSpecification = bucketSpecification;
			splitSpecification.MaxDrawsPerIndirectCall = maxDraws;
			SceneRenderer split(splitSpecification);
			split.SetViewportSize(c_Size, c_Size);
			const ReadbackImage splitImage = RenderToImage(split, scene, camera);
			const SceneRendererStats splitStats = split.GetStats();
			CHECK(MaxDifference(bucketImage, splitImage) == 0);
			CHECK(splitStats.OpaqueDrawCalls == bucketStats.OpaqueDrawCalls);
			if (maxDraws == 1)
				CHECK(splitStats.DrawCommands == perDrawStats.DrawCommands);
			else if (info.SupportsMultiDrawIndirect && info.SupportsDrawIndirectFirstInstance)
				CHECK(splitStats.DrawCommands > bucketStats.DrawCommands);
			CHECK(splitStats.DrawCommands <= perDrawStats.DrawCommands);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The level of detail follows the projected size")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		std::vector<uint32_t> triangles;
		const AssetHandle sphere = assets.Add(CreateLODSphere(triangles), "LODSphere");

		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, sphere, assets.AddMaterial(UnlitColor({ 1.0f, 1.0f, 1.0f, 1.0f })), glm::vec3(0.0f), "Sphere");

		// The levels switch at once here (the cross-fades between them have tests of their own).
		SceneRendererSpecification immediate;
		immediate.FadeLevelsOfDetail = false;
		SceneRenderer renderer(immediate);
		renderer.SetViewportSize(c_Size, c_Size);
		// Bounding sphere radius 0.87: the screen fraction is 0.75 at 2 m (LOD 0), 0.3 at 5 m (LOD 1) and 0.125 at
		// 12 m (LOD 3, clamped to the last level, 2).
		const std::map<float, uint32_t> expected = { { 2.0f, 0u }, { 5.0f, 1u }, { 12.0f, 2u } };
		for (const auto& [distance, lod] : expected)
		{
			CAPTURE(distance);
			const ReadbackImage image = RenderToImage(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, distance), glm::vec3(0.0f)));
			const DrawnCounts drawn = GetDrawnCounts(renderer);
			CHECK(drawn.InstancesPerLOD[lod] == 1);
			CHECK(drawn.Instances == 1);
			CHECK(drawn.Triangles == triangles[lod]);
			CHECK(GetPixelRGBA8(image, c_Size / 2, c_Size / 2) == glm::u8vec4(255, 255, 255, 255));
		}

		// A higher threshold switches earlier.
		SceneRendererSpecification specification;
		specification.LODThreshold = 2.0f;
		SceneRenderer eager(specification);
		eager.SetViewportSize(c_Size, c_Size);
		eager.Render(scene, LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f)));
		CHECK(GetDrawnCounts(eager).InstancesPerLOD[2] == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Invisible, culled and inactive entities are not drawn")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		Scene scene;
		AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(0.0f), "Visible");
		AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(0.0f, 0.0f, 10.0f), "Behind");
		Entity inactive = AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(0.5f, 0.0f, 0.0f), "Inactive");
		inactive.SetActive(false);
		Entity zeroScale = AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(-0.5f, 0.0f, 0.0f), "ZeroScale");
		zeroScale.GetComponent<TransformComponent>().Scale = glm::vec3(0.0f);
		Entity infinite = AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(0.0f), "Infinite");
		infinite.GetComponent<TransformComponent>().Translation = glm::vec3(std::numeric_limits<float>::infinity(), 0.0f, 0.0f);
		AddMesh(scene, UUID(0x7777), UUID::Null(), glm::vec3(0.0f), "UnknownMesh");

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		CHECK(renderer.Render(scene, LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f))));
		const SceneRendererStats& stats = renderer.GetStats();
		CHECK(GetDrawnCounts(renderer).Instances == 1);
		CHECK(stats.CulledInstances == 1);
		CHECK(stats.PendingAssets == 0); // Unknown handles are not "loading"
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Assets still loading are counted and drawn with fallbacks")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());

		// A pack with a mesh, a material and a texture. Loads finish on worker threads but are only published by the
		// asset manager's main-thread update, so the first frame sees all three still loading.
		TextureMip level0;
		level0.Width = 2;
		level0.Height = 2;
		for (int texel = 0; texel < 4; texel++)
			AppendPixel(level0.Data, 0, 255, 0, 255);
		TextureSpecification textureSpecification;
		textureSpecification.Format = TextureFormat::RGBA8SRGB;
		Ref<Texture> texture = Texture::Create(textureSpecification, { level0 });
		REQUIRE(texture);

		std::map<uint64_t, std::vector<uint8_t>> data;
		data[0xA000] = MeshFactory::CreateCube()->Serialize();
		const std::string materialJson = Material::Create(UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }))->Serialize().dump();
		data[0xA001] = std::vector<uint8_t>(materialJson.begin(), materialJson.end());
		data[0xA002] = texture->Serialize();
		std::vector<AssetMetadata> metadata(3);
		const std::pair<AssetType, const char*> entries[] = { { AssetType::Mesh, "Cube.mesh" }, { AssetType::Material, "Red.stmat" }, { AssetType::Texture, "Green.png" } };
		for (size_t index = 0; index < metadata.size(); index++)
		{
			metadata[index].Handle = UUID(0xA000 + index);
			metadata[index].Type = entries[index].first;
			metadata[index].Path = entries[index].second;
		}
		const std::filesystem::path path = CreateTemporaryDirectory("StreamingScene") / "Game.stpak";
		REQUIRE(AssetPackWriter::Write(path, metadata, [&data](const AssetMetadata& asset, std::vector<uint8_t>& outData, std::string*)
		{
			outData = data.at(static_cast<uint64_t>(asset.Handle));
			return true;
		}));
		Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(path);
		REQUIRE(manager);
		AssetManager::SetActive(manager);
		AssetMetadata whiteMetadata;
		whiteMetadata.Name = "White";
		const AssetHandle white = manager->AddMemoryAsset(Material::Create(UnlitColor({ 1.0f, 1.0f, 1.0f, 1.0f })), whiteMetadata);
		MaterialProperties texturedProperties = UnlitColor({ 1.0f, 1.0f, 1.0f, 1.0f });
		texturedProperties.BaseColorMap = UUID(0xA002);
		AssetMetadata texturedMetadata;
		texturedMetadata.Name = "Textured";
		const AssetHandle textured = manager->AddMemoryAsset(Material::Create(texturedProperties), texturedMetadata);

		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, UUID(0xA000), white, glm::vec3(-1.5f, 0.0f, 0.0f), "StreamedMesh");
		AddMesh(scene, BuiltinAssets::CubeMesh, UUID(0xA001), glm::vec3(0.0f), "StreamedMaterial");
		AddMesh(scene, BuiltinAssets::CubeMesh, textured, glm::vec3(1.5f, 0.0f, 0.0f), "StreamedTexture");
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		auto pixelAt = [&](const ReadbackImage& image, float x)
		{
			const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(x, 0.0f, 0.5f), c_Size);
			return GetPixelRGBA8(image, pixel.x, pixel.y);
		};

		// A missing mesh skips its entity, a missing material falls back to the (lit) default material and a missing
		// texture to a neutral one.
		ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().PendingAssets == 3);
		CHECK(GetDrawnCounts(renderer).Instances == 2);
		CHECK(pixelAt(image, -1.5f) == glm::u8vec4(0, 0, 0, 255));
		const glm::u8vec4 defaultMaterial = pixelAt(image, 0.0f);
		CHECK(defaultMaterial.r > 0);
		CHECK(defaultMaterial.r < 128);
		CHECK(pixelAt(image, 1.5f) == glm::u8vec4(255, 255, 255, 255));

		REQUIRE(manager->WaitForPendingLoads());
		image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().PendingAssets == 0);
		CHECK(GetDrawnCounts(renderer).Instances == 3);
		CHECK(pixelAt(image, -1.5f) == glm::u8vec4(255, 255, 255, 255));
		CHECK(pixelAt(image, 0.0f) == glm::u8vec4(255, 0, 0, 255));
		CHECK(pixelAt(image, 1.5f) == glm::u8vec4(0, 255, 0, 255));
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Overbright and invalid colors stay finite through the HDR pipeline")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle blinding = assets.AddMaterial(Emitting(1.0e6f)); // Beyond the half-float range
		MaterialProperties brokenProperties = Emitting(1.0f);
		brokenProperties.EmissiveIntensity = std::numeric_limits<float>::quiet_NaN();
		const AssetHandle broken = assets.AddMaterial(brokenProperties);

		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		Entity wall = AddMesh(scene, BuiltinAssets::QuadMesh, blinding, glm::vec3(0.0f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		for (TonemapOperator tonemapper : { TonemapOperator::None, TonemapOperator::Reinhard, TonemapOperator::ACES, TonemapOperator::AgX, TonemapOperator::KhronosNeutral })
		{
			CAPTURE(static_cast<int>(tonemapper));
			postProcess.Tonemapper = tonemapper;
			postProcess.Bloom = tonemapper == TonemapOperator::ACES; // The bloom chain must stay finite too
			const glm::u8vec4 center = GetPixelRGBA8(RenderToImage(renderer, scene, camera), c_Size / 2, c_Size / 2);
			CHECK(center.r >= 250);
			CHECK(center.g >= 250);
			CHECK(center.b >= 250);
		}
		ReadbackImage hdr;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), hdr));
		const glm::vec4 stored = ReadHalfTexel(hdr, c_Size / 2, c_Size / 2);
		CHECK(std::isfinite(stored.r));
		CHECK(stored.r == doctest::Approx(65000.0f).epsilon(0.01));

		// A NaN material renders black instead of poisoning its surroundings (bloom spreads light over the image).
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f);
		wall.MarkModified<TransformComponent>();
		wall.GetComponent<MeshRendererComponent>().Material = broken;
		wall.MarkModified<MeshRendererComponent>();
		AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(Emitting(0.5f)), glm::vec3(0.0f, 0.0f, -0.5f), "Background")
			.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);
		postProcess.Tonemapper = TonemapOperator::ACES;
		postProcess.Bloom = true;
		postProcess.AutoExposure = true;
		renderer.ResetExposureAdaptation();
		const ReadbackImage image = RenderToImage(renderer, scene, camera);
		CHECK(GetPixelRGBA8(image, c_Size / 2, c_Size / 2) == glm::u8vec4(0, 0, 0, 255));
		const glm::u8vec4 surroundings = GetPixelRGBA8(image, 4, 4);
		CHECK(surroundings.r > 60);
		CHECK(surroundings.r == surroundings.g);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The renderer draws into matching framebuffers and rejects invalid ones")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle red = assets.AddMaterial(UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::QuadMesh, red, glm::vec3(0.0f), "Quad");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));

		SceneRenderer renderer;
		CHECK_FALSE(renderer.Render(scene, camera)); // Zero viewport: nothing happens
		CHECK_FALSE(renderer.GetStats().Rendered);
		CHECK(renderer.GetOutputTexture() == nullptr);

		auto createTarget = [&](uint32_t size, nvrhi::Format format)
		{
			nvrhi::TextureDesc desc;
			desc.width = size;
			desc.height = size;
			desc.format = format;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;
			nvrhi::TextureHandle texture = gpu.GetNvrhiDevice()->createTexture(desc);
			REQUIRE(texture);
			nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
			commandList->open();
			commandList->clearTextureFloat(texture, nvrhi::AllSubresources, nvrhi::Color(0.0f, 0.0f, 1.0f, 1.0f));
			commandList->close();
			gpu.GetNvrhiDevice()->executeCommandList(commandList);
			return std::pair { texture, gpu.GetNvrhiDevice()->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(texture)) };
		};

		// Matching targets work after every resize; BGRA targets get the channels swapped.
		for (uint32_t size : { 16u, 48u, 32u })
		{
			CAPTURE(size);
			renderer.SetViewportSize(size, size);
			auto [texture, framebuffer] = createTarget(size, nvrhi::Format::BGRA8_UNORM);
			CHECK(renderer.Render(scene, camera, framebuffer));
			CHECK(renderer.GetStats().Rendered);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(texture, image));
			CHECK(GetPixelRGBA8(image, size / 2, size / 2) == glm::u8vec4(0, 0, 255, 255)); // BGRA: red in the third byte
		}

		// Another size, an sRGB or a float format is rejected and the target is left untouched (cleared to blue).
		for (auto [size, format] : { std::pair { 64u, nvrhi::Format::RGBA8_UNORM }, std::pair { 32u, nvrhi::Format::SRGBA8_UNORM }, std::pair { 32u, nvrhi::Format::RGBA16_FLOAT } })
		{
			CAPTURE(size);
			CAPTURE(static_cast<int>(format));
			auto [texture, framebuffer] = createTarget(size, format);
			CHECK_FALSE(renderer.Render(scene, camera, framebuffer));
			CHECK_FALSE(renderer.GetStats().Rendered);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(texture, image));
			if (format == nvrhi::Format::RGBA16_FLOAT)
				CHECK(ReadHalfTexel(image, size / 2, size / 2) == glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
			else
				CHECK(GetPixelRGBA8(image, size / 2, size / 2) == glm::u8vec4(0, 0, 255, 255));
		}

		// A second color attachment would be left undefined: such framebuffers are rejected too.
		{
			auto [first, firstFramebuffer] = createTarget(32, nvrhi::Format::RGBA8_UNORM);
			auto [second, secondFramebuffer] = createTarget(32, nvrhi::Format::RGBA8_UNORM);
			nvrhi::FramebufferHandle both = gpu.GetNvrhiDevice()->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(first).addColorAttachment(second));
			REQUIRE(both);
			CHECK_FALSE(renderer.Render(scene, camera, both));
			CHECK_FALSE(renderer.GetStats().Rendered);
			for (nvrhi::ITexture* texture : { first.Get(), second.Get() })
			{
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(texture, image));
				CHECK(GetPixelRGBA8(image, 16, 16) == glm::u8vec4(0, 0, 255, 255));
			}
		}
		CHECK(renderer.Render(scene, camera)); // Recovers without a target
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rendering into a target allocates the output texture only to compose overlays or text")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle red = assets.AddMaterial(UnlitColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::QuadMesh, red, glm::vec3(0.0f), "Quad");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		auto createTarget = [&](uint32_t size)
		{
			nvrhi::TextureDesc desc;
			desc.width = size;
			desc.height = size;
			desc.format = nvrhi::Format::BGRA8_UNORM;
			desc.isRenderTarget = true;
			desc.initialState = nvrhi::ResourceStates::RenderTarget;
			desc.keepInitialState = true;
			nvrhi::TextureHandle texture = gpu.GetNvrhiDevice()->createTexture(desc);
			REQUIRE(texture);
			return std::pair { texture, gpu.GetNvrhiDevice()->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(texture)) };
		};

		// A game's frames: the image goes straight into the target, and the renderer holds no output texture.
		SceneRenderer renderer;
		renderer.SetViewportSize(32, 32);
		auto [texture, framebuffer] = createTarget(32);
		for (int frame = 0; frame < 3; frame++)
			CHECK(renderer.Render(scene, camera, framebuffer));
		CHECK(renderer.GetOutputTexture() == nullptr);
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(texture, image));
		CHECK(GetPixelRGBA8(image, 16, 16) == glm::u8vec4(0, 0, 255, 255)); // BGRA: red in the third byte

		// Text is composed in the output texture, which the renderer then keeps at the viewport's size.
		Entity hud = scene.CreateEntity("HUD");
		TextComponent& text = hud.AddComponent<TextComponent>();
		text.Text = "HUD";
		text.ScreenSpace = true;
		text.FontSize = 12.0f;
		CHECK(renderer.Render(scene, camera, framebuffer));
		REQUIRE(renderer.GetOutputTexture() != nullptr);
		CHECK(renderer.GetOutputTexture()->getDesc().width == 32);
		CHECK(renderer.GetStats().ScreenSpaceTexts == 1);

		// A resize releases it with the other targets; frames into a target without text do not create it again, a frame
		// without a target does.
		renderer.SetViewportSize(48, 48);
		CHECK(renderer.GetOutputTexture() == nullptr);
		hud.RemoveComponent<TextComponent>();
		auto [largerTexture, largerFramebuffer] = createTarget(48);
		CHECK(renderer.Render(scene, camera, largerFramebuffer));
		CHECK(renderer.GetOutputTexture() == nullptr);
		CHECK(renderer.Render(scene, camera));
		REQUIRE(renderer.GetOutputTexture() != nullptr);
		CHECK(renderer.GetOutputTexture()->getDesc().width == 48);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Viewports beyond the device limit fail gracefully and picking needs a rendered frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));

		SceneRenderer renderer;
		const uint32_t limit = gpu.GetDevice().GetInfo().MaxTextureDimension2D;
		renderer.SetViewportSize(limit + 1, 16);
		CHECK(renderer.GetOutputTexture() == nullptr);
		CHECK_FALSE(renderer.Render(scene, camera));
		CHECK_FALSE(renderer.GetStats().Rendered);
		CHECK_FALSE(renderer.GetEntityAt(scene, 0, 0));

		renderer.SetViewportSize(c_Size, c_Size);
		CHECK_FALSE(renderer.GetEntityAt(scene, c_Size / 2, c_Size / 2)); // Nothing rendered at this size yet
		CHECK(renderer.Render(scene, camera));
		CHECK(renderer.GetEntityAt(scene, c_Size / 2, c_Size / 2) == cube);
		renderer.SetViewportSize(c_Size * 2, c_Size);
		CHECK_FALSE(renderer.GetEntityAt(scene, c_Size / 2, c_Size / 2));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Resizing right after a frame keeps its render targets until the GPU is done with them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// Nothing is drawn, so frames only clear the entity IDs and normals: NVRHI's Vulkan backend does not keep cleared
		// textures alive for the GPU, and resizing must not destroy them while the frame is in flight.
		Scene scene;
		AddNeutralPostProcess(scene);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f));
		DeferredReleaseQueue& releases = Renderer::GetDeferredReleases();

		SceneRenderer renderer;
		const glm::uvec2 sizes[] = { { 64, 48 }, { 80, 64 }, { 48, 96 } };
		for (int frame = 0; frame < 24; frame++)
		{
			const glm::uvec2 size = sizes[frame % 3];
			renderer.SetViewportSize(size.x, size.y);
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().Instances == 0);
		}
		renderer.SetViewportSize(0, 0);
		CHECK(releases.GetPendingCount() > 0); // The last frame's targets, until the GPU finished it
		gpu.GetDevice().WaitForIdle();
		releases.Collect();
		CHECK(releases.GetPendingCount() == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Frames rendered back to back wait for the GPU before their constants run out of versions")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// No frame loop paces these frames (GraphicsDevice::BeginFrame), and each costs the GPU far more than recording it
		// costs the CPU: large, with ambient occlusion, bloom and screen-space reflections, under TAA with overlays (two
		// FrameConstants writes per frame). Without the renderer's own pacing the CPU runs ahead until NVRHI has no version
		// of the volatile buffer left and reports an error for each write.
		Scene scene;
		PostProcessComponent& postProcess = AddTemporalPostProcess(scene, TemporalAntiAliasingPreset::Sharp);
		postProcess.AmbientOcclusion = true;
		postProcess.Bloom = true;
		postProcess.ScreenSpaceReflections = true;
		Entity floor = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(0.5f, 0.5f, 0.5f, 1.0f))), glm::vec3(0.0f), "Floor");
		floor.GetComponent<TransformComponent>().Scale = glm::vec3(8.0f, 0.1f, 8.0f);
		AddSun(scene, glm::vec3(0.3f, -1.0f, 0.2f), 3.0f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 4.0f), glm::vec3(0.0f));

		SceneRenderer renderer;
		renderer.SetViewportSize(2048, 2048);
		SceneRenderOptions options;
		options.ShowGrid = true;
		for (int frame = 0; frame < 48; frame++)
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Metallic, roughness, emissive, occlusion and base color maps modulate their factors")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		Scene scene;
		AddNeutralPostProcess(scene);
		Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, UUID::Null(), glm::vec3(0.0f), "Quad");
		quad.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(0.5f);

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		auto renderCenter = [&](const MaterialProperties& properties)
		{
			quad.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
			quad.MarkModified<MeshRendererComponent>();
			return GetPixelRGBA8(RenderToImage(renderer, scene, camera), c_Size / 2, c_Size / 2);
		};

		// Ambient light only reaches the diffuse part: the metallic map (blue channel) turns it off.
		MaterialProperties metal;
		metal.Metallic = 1.0f;
		metal.MetallicMap = assets.AddSolidTexture({ 0, 255, 0, 255 }, TextureFormat::RGBA8);
		const glm::u8vec4 dielectric = renderCenter(metal);
		metal.MetallicMap = assets.AddSolidTexture({ 0, 255, 255, 255 }, TextureFormat::RGBA8);
		CHECK(dielectric.r > 100);
		CHECK(renderCenter(metal) == glm::u8vec4(0, 0, 0, 255));

		// The occlusion map (red channel) scales the ambient light: 0.25 (linear) of it remains.
		MaterialProperties occluded;
		occluded.OcclusionMap = assets.AddSolidTexture({ 64, 0, 0, 255 }, TextureFormat::RGBA8);
		const float occludedRatio = SRGBToLinear(renderCenter(occluded)).r / SRGBToLinear(dielectric).r;
		CHECK(occludedRatio == doctest::Approx(64.0f / 255.0f).epsilon(0.05));
		occluded.OcclusionStrength = 0.0f;
		CHECK(std::abs(renderCenter(occluded).r - dielectric.r) <= 1);

		// The emissive map tints the emission; the base color map tints the surface (both sRGB).
		MaterialProperties emissive = UnlitColor({ 0.0f, 0.0f, 0.0f, 1.0f });
		emissive.EmissiveColor = glm::vec3(1.0f);
		emissive.EmissiveMap = assets.AddSolidTexture({ 255, 128, 0, 255 }, TextureFormat::RGBA8SRGB);
		const glm::ivec4 emitted = glm::ivec4(renderCenter(emissive));
		CHECK(glm::all(glm::lessThanEqual(glm::abs(emitted - glm::ivec4(255, 128, 0, 255)), glm::ivec4(1))));
		MaterialProperties textured = UnlitColor({ 1.0f, 1.0f, 1.0f, 1.0f });
		textured.BaseColorMap = assets.AddSolidTexture({ 30, 200, 90, 255 }, TextureFormat::RGBA8SRGB);
		const glm::ivec4 tinted = glm::ivec4(renderCenter(textured));
		CHECK(glm::all(glm::lessThanEqual(glm::abs(tinted - glm::ivec4(30, 200, 90, 255)), glm::ivec4(1))));

		// The roughness map (green channel) sharpens the highlight of a light reflected straight at the camera.
		AddSun(scene, glm::vec3(0.0f, 0.0f, -1.0f), 2.0f, false);
		MaterialProperties shiny;
		shiny.BaseColor = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
		shiny.Roughness = 1.0f;
		shiny.RoughnessMap = assets.AddSolidTexture({ 0, 255, 0, 255 }, TextureFormat::RGBA8);
		const int rough = renderCenter(shiny).r;
		shiny.RoughnessMap = assets.AddSolidTexture({ 0, 40, 0, 255 }, TextureFormat::RGBA8);
		const int smooth = renderCenter(shiny).r;
		CHECK(smooth > rough + 50);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Separate roughness, metallic and occlusion maps shade as the packed map of the same data, on both draw paths")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;

		// 4 x 4 texels of occlusion, roughness and metallic that all differ: a texture library's three grayscale maps, and
		// the same data packed as glTF and ARM maps pack it (occlusion in red, roughness in green, metallic in blue), or with
		// roughness in alpha as some engines' mask maps hold it.
		constexpr uint32_t c_Texels = 4;
		std::vector<uint8_t> occlusion;
		std::vector<uint8_t> roughness;
		std::vector<uint8_t> metallic;
		std::vector<uint8_t> packed;
		std::vector<uint8_t> alphaPacked;
		std::vector<uint8_t> swappedPacked; // Metallic in red, occlusion in blue
		for (uint32_t texel = 0; texel < c_Texels * c_Texels; texel++)
		{
			occlusion.push_back(static_cast<uint8_t>(96 + texel * 9));
			roughness.push_back(static_cast<uint8_t>(30 + (texel * 37) % 200));
			metallic.push_back(static_cast<uint8_t>((texel * 71) % 256));
			AppendPixel(packed, occlusion.back(), roughness.back(), metallic.back(), 255);
			AppendPixel(alphaPacked, occlusion.back(), 0, metallic.back(), roughness.back());
			AppendPixel(swappedPacked, metallic.back(), roughness.back(), occlusion.back(), 255);
		}
		const AssetHandle packedMap = assets.AddTexture(c_Texels, c_Texels, packed, TextureFormat::RGBA8);
		const AssetHandle alphaMap = assets.AddTexture(c_Texels, c_Texels, alphaPacked, TextureFormat::RGBA8);
		const AssetHandle swappedMap = assets.AddTexture(c_Texels, c_Texels, swappedPacked, TextureFormat::RGBA8);
		const AssetHandle occlusionMap = assets.AddGrayscaleTexture(c_Texels, c_Texels, occlusion);
		const AssetHandle roughnessMap = assets.AddGrayscaleTexture(c_Texels, c_Texels, roughness);
		const AssetHandle metallicMap = assets.AddGrayscaleTexture(c_Texels, c_Texels, metallic);

		MaterialProperties packedMaterial;
		packedMaterial.BaseColor = glm::vec4(0.8f, 0.5f, 0.3f, 1.0f);
		packedMaterial.Metallic = 1.0f;
		packedMaterial.Roughness = 1.0f;
		packedMaterial.RoughnessMap = packedMap;
		packedMaterial.MetallicMap = packedMap;
		packedMaterial.OcclusionMap = packedMap;
		MaterialProperties separate = packedMaterial;
		separate.RoughnessMap = roughnessMap;
		separate.MetallicMap = metallicMap;
		separate.OcclusionMap = occlusionMap;
		// Grayscale maps read the same in any channel: the defaults (G, B, R) and R alike.
		MaterialProperties separateRed = separate;
		separateRed.RoughnessChannel = MaterialChannel::R;
		separateRed.MetallicChannel = MaterialChannel::R;
		MaterialProperties alphaRoughness = packedMaterial;
		alphaRoughness.RoughnessMap = alphaMap;
		alphaRoughness.MetallicMap = alphaMap;
		alphaRoughness.OcclusionMap = alphaMap;
		alphaRoughness.RoughnessChannel = MaterialChannel::A;
		// Partly packed, as texture libraries and glTF files mix them: glTF's metallic-roughness map with a separate occlusion
		// map; an ARM map for metallic and occlusion with a separate roughness map; one for roughness and occlusion with a
		// separate metallic map.
		MaterialProperties separateOcclusion = packedMaterial;
		separateOcclusion.OcclusionMap = occlusionMap;
		MaterialProperties separateRoughness = packedMaterial;
		separateRoughness.RoughnessMap = roughnessMap;
		MaterialProperties separateMetallic = packedMaterial;
		separateMetallic.MetallicMap = metallicMap;
		// Channels other than glTF's: metallic read from red, occlusion from blue.
		MaterialProperties swapped = packedMaterial;
		swapped.RoughnessMap = swappedMap;
		swapped.MetallicMap = swappedMap;
		swapped.OcclusionMap = swappedMap;
		swapped.MetallicChannel = MaterialChannel::R;
		swapped.OcclusionChannel = MaterialChannel::B;
		const MaterialProperties variants[] = { packedMaterial, separate, separateRed, alphaRoughness, separateOcclusion, separateRoughness, separateMetallic,
			swapped };

		Scene scene;
		AddNeutralPostProcess(scene);
		Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, UUID::Null(), glm::vec3(0.0f), "Quad");
		quad.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(0.5f);
		AddSun(scene, glm::normalize(glm::vec3(0.3f, -0.2f, -1.0f)), 3.0f, false);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));

		auto render = [&](const MaterialProperties& properties, GPUDrivenMode mode)
		{
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			quad.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
			quad.MarkModified<MeshRendererComponent>();
			REQUIRE(renderer.Render(scene, camera));
			if (mode == GPUDrivenMode::Auto)
				REQUIRE(renderer.IsGPUDriven());
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			return image;
		};
		// The largest difference of two renders, relative to the brightest value of the first.
		auto difference = [](const ReadbackImage& expected, const ReadbackImage& actual)
		{
			float peak = 0.0f;
			float worst = 0.0f;
			for (uint32_t y = 0; y < expected.Height; y++)
			{
				for (uint32_t x = 0; x < expected.Width; x++)
				{
					const glm::vec4 a = ReadHalfTexel(expected, x, y);
					const glm::vec4 b = ReadHalfTexel(actual, x, y);
					peak = std::max(peak, std::max(a.r, std::max(a.g, a.b)));
					const glm::vec3 delta = glm::abs(glm::vec3(a) - glm::vec3(b));
					worst = std::max(worst, std::max(delta.r, std::max(delta.g, delta.b)));
				}
			}
			REQUIRE(peak > 0.0f);
			return worst / peak;
		};

		const ReadbackImage reference = render(packedMaterial, GPUDrivenMode::Off);
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			for (size_t variant = 0; variant < std::size(variants); variant++)
			{
				CAPTURE(variant);
				CHECK(difference(reference, render(variants[variant], mode)) <= 1.0e-3f);
			}
		}

		// The depth prepass reads them too: the roughness and metallic it writes for screen-space reflections (its surface
		// target, which temporal anti-aliasing with the reflections on makes) are the packed map's.
		PostProcessComponent& postProcess = GetPostProcess(scene);
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		postProcess.ScreenSpaceReflections = true;
		auto renderSurface = [&](const MaterialProperties& properties, GPUDrivenMode mode)
		{
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			specification.Quality.AntiAliasing = AntiAliasingChoice::TAA;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			quad.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
			quad.MarkModified<MeshRendererComponent>();
			for (int frame = 0; frame < 2; frame++)
				REQUIRE(renderer.Render(scene, camera));
			REQUIRE(renderer.GetSurfaceTexture());
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetSurfaceTexture(), image));
			return image;
		};
		const ReadbackImage surfaceReference = renderSurface(packedMaterial, GPUDrivenMode::Off);
		for (const GPUDrivenMode mode : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
		{
			CAPTURE(static_cast<int>(mode));
			for (size_t variant = 0; variant < std::size(variants); variant++)
			{
				CAPTURE(variant);
				const ReadbackImage surface = renderSurface(variants[variant], mode);
				float worst = 0.0f;
				float metallicPeak = 0.0f;
				for (uint32_t y = 0; y < surface.Height; y++)
				{
					for (uint32_t x = 0; x < surface.Width; x++)
					{
						const glm::vec4 a = ReadHalfTexel(surfaceReference, x, y);
						const glm::vec4 b = ReadHalfTexel(surface, x, y);
						worst = std::max(worst, std::max(std::abs(a.z - b.z), std::abs(a.w - b.w)));
						metallicPeak = std::max(metallicPeak, a.w);
					}
				}
				CHECK(metallicPeak > 0.5f); // The quad fills the view with the map's metallic values
				CHECK(worst <= 1.0e-3f);
			}
		}
		postProcess.AntiAliasing = false;
		postProcess.ScreenSpaceReflections = false;

		// The maps are read: the same material without them looks different.
		MaterialProperties unmapped = packedMaterial;
		unmapped.RoughnessMap = UUID::Null();
		unmapped.MetallicMap = UUID::Null();
		unmapped.OcclusionMap = UUID::Null();
		CHECK(difference(reference, render(unmapped, GPUDrivenMode::Off)) > 0.05f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A material texture in the last slot of the bindless table samples its own texels")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// The table has the slots the device's update-after-bind limits allow, also where the driver's support query allows
		// fewer (MoltenVK's: about 1,200 descriptors per set), so its last slot must sample like any other.
		BindlessTextureTable& table = Renderer::GetBindlessTextures();
		CHECK(table.GetMaxCapacity() == gpu.GetDevice().GetInfo().MaxBindlessTextures);
		const uint32_t lastSlot = table.GetMaxCapacity() - 1;
		REQUIRE(lastSlot > BindlessTextureTable::c_ReservedSlots);

		nvrhi::TextureDesc fillerDescription;
		fillerDescription.width = 1;
		fillerDescription.height = 1;
		fillerDescription.format = nvrhi::Format::RGBA8_UNORM;
		fillerDescription.debugName = "BindlessFiller";
		fillerDescription.initialState = nvrhi::ResourceStates::ShaderResource;
		fillerDescription.keepInitialState = true;
		nvrhi::TextureHandle filler = gpu.GetNvrhiDevice()->createTexture(fillerDescription);
		REQUIRE(filler);
		// Releases the fillers and lets frames recycle their slots however the test ends: every GPU test of the run shares the
		// table, and a full one would fail their textures.
		struct ReleaseFillers
		{
			BindlessTextureTable& Table;
			GraphicsDevice& Device;
			std::vector<uint32_t> Slots;

			~ReleaseFillers()
			{
				for (const uint32_t slot : Slots)
					Table.Release(slot);
				for (uint32_t frame = 0; frame <= Device.GetMaxFramesInFlight() + 1; frame++)
				{
					if (!Device.BeginFrame())
						break;
					Renderer::BeginFrame();
					Device.EndFrame();
				}
			}
		};

		{
			// Only frames recycle released slots (Renderer::BeginFrame), and none runs until the texture has its slot: the
			// table hands out its free slots and then its fresh ones in order, so once a filler took the slot before the last,
			// the texture takes the last. The asset manager comes first: its built-in textures (the blockout grid) take their
			// slots when it is made.
			SceneTestAssets assets;
			ReleaseFillers fillers { table, gpu.GetDevice(), {} };
			while (fillers.Slots.empty() || fillers.Slots.back() != lastSlot - 1)
			{
				const uint32_t slot = table.Allocate(filler);
				REQUIRE(slot != BindlessTextureTable::c_InvalidSlot);
				fillers.Slots.push_back(slot);
				REQUIRE(slot < lastSlot);
			}

			Scene scene;
			AddNeutralPostProcess(scene);
			Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, UUID::Null(), glm::vec3(0.0f), "Quad");
			quad.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f);
			MaterialProperties textured = UnlitColor({ 1.0f, 1.0f, 1.0f, 1.0f });
			const AssetHandle texture = assets.AddSolidTexture({ 30, 200, 90, 255 }, TextureFormat::RGBA8SRGB);
			textured.BaseColorMap = texture;
			quad.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(textured);

			SceneRenderer renderer;
			renderer.SetViewportSize(c_Size, c_Size);
			const glm::ivec4 sampled = glm::ivec4(GetPixelRGBA8(RenderToImage(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f))),
				c_Size / 2, c_Size / 2));
			const Ref<Texture> loaded = AssetManager::GetAsset<Texture>(texture);
			REQUIRE(loaded);
			CHECK(loaded->GetBindlessSlot() == lastSlot);
			CHECK(glm::all(glm::lessThanEqual(glm::abs(sampled - glm::ivec4(30, 200, 90, 255)), glm::ivec4(1))));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Normal maps follow mirrored transforms and the back faces of double-sided surfaces")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// Tangent-space normal tilted toward +tangent and +bitangent: (0.5, 0.5, 0.71).
		MaterialProperties properties;
		properties.Roughness = 1.0f;
		properties.DoubleSided = true;
		properties.NormalMap = assets.AddSolidTexture({ 191, 191, 218, 255 }, TextureFormat::RGBA8);
		const AssetHandle bumpy = assets.AddMaterial(properties);

		Scene scene;
		AddNeutralPostProcess(scene);
		Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, bumpy, glm::vec3(0.0f), "Quad"); // Faces +Z
		Entity sun = AddSun(scene, glm::vec3(0.0f, 0.0f, -1.0f), 3.0f, false);

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);

		// The shading normal is found by lighting the surface from four directions around the side facing the camera:
		// the brightest is the one closest to the normal. Returns the signs of its x and y components.
		auto shadingNormalSigns = [&](bool mirrored, bool fromBehind)
		{
			quad.GetComponent<TransformComponent>().Scale = mirrored ? glm::vec3(-1.0f, 1.0f, 1.0f) : glm::vec3(1.0f);
			quad.MarkModified<TransformComponent>();
			const float side = fromBehind ? -1.0f : 1.0f;
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f * side), glm::vec3(0.0f));
			glm::ivec2 brightestSigns(0);
			int brightest = -1;
			int second = -1;
			for (int x : { -1, 1 })
			{
				for (int y : { -1, 1 })
				{
					const glm::vec3 towardLight = glm::normalize(glm::vec3(0.5f * static_cast<float>(x), 0.5f * static_cast<float>(y), 0.7071f * side));
					sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(-towardLight);
					sun.MarkModified<TransformComponent>();
					const int value = Red(RenderToImage(renderer, scene, camera), c_Size / 2, c_Size / 2);
					if (value > brightest)
					{
						second = brightest;
						brightest = value;
						brightestSigns = glm::ivec2(x, y);
					}
					else
					{
						second = std::max(second, value);
					}
				}
			}
			CHECK(brightest > second + 20); // One direction stands out
			return brightestSigns;
		};

		// The quad's tangent is +X and its bitangent (increasing v) -Y, so the front normal leans toward +X and -Y.
		const glm::ivec2 front = shadingNormalSigns(false, false);
		CHECK(front == glm::ivec2(1, -1));
		// Mirrored in X, the surface and its relief are mirrored: the normal leans toward -X, still toward -Y.
		CHECK(shadingNormalSigns(true, false) == glm::ivec2(-front.x, front.y));
		// The back face of a double-sided surface is shaded with the negated normal.
		CHECK(shadingNormalSigns(false, true) == glm::ivec2(-front.x, -front.y));
		CHECK(shadingNormalSigns(true, true) == glm::ivec2(front.x, -front.y));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
