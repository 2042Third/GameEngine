#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Renderer/CharacterSceneTestUtils.h"
#include "Renderer/GIScenes.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RaySceneTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Asset/RuntimeAssetManager.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshAccelerationStructures.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/ProxyVisibility.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/TextureFormat.h"
#include "Strata/Renderer/TextureStreamer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::TAA;

namespace
{

	std::span<const uint8_t> GetBytes(const std::vector<RenderData::RayQueryResult>& results)
	{
		return { reinterpret_cast<const uint8_t*>(results.data()), results.size() * sizeof(RenderData::RayQueryResult) };
	}

	bool IsSame(const std::vector<RenderData::RayQueryResult>& a, const std::vector<RenderData::RayQueryResult>& b)
	{
		return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(RenderData::RayQueryResult)) == 0;
	}

	// A cube in two submeshes, of a third and two thirds of its triangles, each with its own material.
	Ref<Mesh> CreateTwoPartCube(AssetHandle first, AssetHandle second)
	{
		const Ref<Mesh> cube = MeshFactory::CreateCube(1.0f);
		REQUIRE(cube);
		Submesh front = cube->GetSubmeshes()[0];
		REQUIRE(front.LODs[0].IndexCount == 36);
		Submesh rest = front;
		front.LODs[0].IndexCount = 12;
		front.Material = first;
		rest.LODs[0].IndexOffset += 12;
		rest.LODs[0].IndexCount = 24;
		rest.Material = second;
		const Ref<Mesh> mesh = Mesh::Create(cube->GetPositions(), cube->GetAttributes(), cube->GetIndices(), { front, rest });
		REQUIRE(mesh);
		return mesh;
	}

	// Closes the geometry pool's holes. The pool alone begins a frame, to take freed ranges back.
	void CompactPool(GPUContext& gpu)
	{
		gpu.GetDevice().WaitForIdle();
		Renderer::GetGeometryPool()->BeginFrame();
		while (Renderer::GetGeometryPool()->Compact(GeometryPool::c_MaxDefragBytesPerFrame))
		{
		}
	}

	// How strongly a light may light a cell of the light grid (RayTracing/BuildLightGrid.comp's GetStrength, but for a spot's cone):
	// its strength at the cell's nearest point; below 0 beyond its range. `anchor`: what the cell's minimum is relative to.
	float GetCellStrength(const RenderData::LightRecord& light, const glm::vec3& anchor, const glm::vec3& minimum, float size)
	{
		const glm::vec3 position = glm::vec3(light.PositionRange) - anchor;
		const glm::vec3 outside = glm::max(glm::max(minimum - position, position - minimum - size), glm::vec3(0.0f));
		float strength = std::max({ light.Color.r, light.Color.g, light.Color.b });
		float distance = glm::length(outside);
		if (light.AxisX.w > 0.0f)
		{
			strength *= 4.0f * light.AxisX.w * light.AxisY.w;
			distance = std::max(distance - std::sqrt(light.AxisX.w * light.AxisX.w + light.AxisY.w * light.AxisY.w), 0.0f);
		}
		const float ratio = distance * distance / (light.PositionRange.w * light.PositionRange.w);
		if (ratio > 1.0f + 1e-3f)
			return -1.0f;
		const float window = std::max(1.0f - ratio * ratio, 0.0f);
		return strength * window * window / std::max(distance * distance, size * size / 16.0f);
	}

	// Whether the light sends any light to one of 5 x 5 x 5 points of the cell, by its range, its cone and its face.
	bool ReachesCell(const RenderData::LightRecord& light, const glm::vec3& anchor, const glm::vec3& minimum, float size)
	{
		if (light.SpotAngles.z < 0.5f)
			return false;
		const glm::vec3 position = glm::vec3(light.PositionRange) - anchor;
		const float range = light.PositionRange.w * 0.99f;
		const glm::vec3 outside = glm::max(glm::max(minimum - position, position - minimum - size), glm::vec3(0.0f));
		if (glm::dot(outside, outside) > range * range)
			return false;
		const bool spot = light.AxisX.w <= 0.0f && light.DirectionType.w > 0.5f;
		for (uint32_t index = 0; index < 125; index++)
		{
			const glm::vec3 point = minimum + glm::vec3(static_cast<float>(index % 5), static_cast<float>(index / 5 % 5), static_cast<float>(index / 25)) * (size / 4.0f);
			const glm::vec3 toPoint = point - position;
			const float distance = glm::length(toPoint);
			const float along = glm::dot(toPoint, glm::vec3(light.DirectionType));
			if (distance > range || (spot && along < distance * (light.SpotAngles.y + 1e-3f)) || (light.AxisX.w > 0.0f && along <= 0.0f))
				continue;
			return true;
		}
		return false;
	}

	// FNV-1a.
	uint64_t HashBytes(std::span<const uint8_t> bytes)
	{
		uint64_t hash = 0xcbf29ce484222325ull;
		for (const uint8_t byte : bytes)
			hash = (hash ^ byte) * 0x100000001b3ull;
		return hash;
	}

}

TEST_SUITE("GPU.SceneRenderer.RayTracing")
{
	TEST_CASE("Rays meet the test rooms' triangles as the CPU's tracer does, near the origin and 10 km from it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		const glm::vec3 distant(10240.0f, 0.0f, -10240.0f);
		struct Room
		{
			const char* Name;
			std::function<void(Scene&, SceneTestAssets&)> Build;
			glm::vec3 Minimum; // Where rays start, from the camera
			glm::vec3 Maximum;
			glm::vec3 Camera;
			bool Closed = false; // No ray leaves it: one that meets nothing slipped through a wall
		};
		const Room rooms[] = {
			{ "Sun room", [](Scene& scene, SceneTestAssets& assets) { BuildSunRoom(scene, assets, {}); }, glm::vec3(-1.5f, -0.75f, -1.5f), glm::vec3(1.5f, 0.75f, 1.5f),
				glm::vec3(0.0f, 1.5f, 0.0f) },
			{ "Closed box", [](Scene& scene, SceneTestAssets&)
				{
					AddNeutralPostProcess(scene);
					Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Box");
					box.GetComponent<TransformComponent>().Scale = glm::vec3(7.0f, 5.0f, 9.0f);
					box.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.3f, 0.7f, 0.2f));
					AddMesh(scene, BuiltinAssets::SphereMesh, UUID::Null(), glm::vec3(0.5f, -0.5f, 0.7f), "Ball");
				}, glm::vec3(-1.0f), glm::vec3(1.0f), glm::vec3(0.0f), true },
			{ "Cornell box", [](Scene& scene, SceneTestAssets& assets) { BuildCornellBox(scene, assets); }, glm::vec3(-2.5f), glm::vec3(2.5f), glm::vec3(0.0f, 2.75f, 0.0f) },
			{ "Ruin", [](Scene& scene, SceneTestAssets& assets) { BuildRuin(scene, assets, false); }, glm::vec3(-8.0f, -1.0f, -8.0f), glm::vec3(8.0f, 4.0f, 8.0f),
				glm::vec3(0.0f, 1.75f, -12.0f) },
			{ "Yard", [](Scene& scene, SceneTestAssets& assets) { BuildYard(scene, assets); }, glm::vec3(-10.0f, -1.0f, -10.0f), glm::vec3(10.0f, 4.0f, 10.0f),
				glm::vec3(-3.5f, 1.75f, -9.5f) }
		};
		for (const Room& room : rooms)
		{
			INFO(std::string(room.Name));
			SceneTestAssets assets;
			Scene scene;
			room.Build(scene, assets);
			const TriangleTracer tracer = BuildTracer(scene);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			const std::vector<RenderData::RayQueryInput> rays = MakeRays(8192, room.Minimum, room.Maximum, 11);
			const SceneCamera camera = LookAt(room.Camera, room.Camera + glm::vec3(0.0f, 0.0f, 1.0f));
			const auto check = [&](const char* place, const HitComparison& comparison)
			{
				MESSAGE(std::string(room.Name), " ", std::string(place), ": ", comparison.Hits, " hits, ", comparison.Misses, " misses, ", comparison.Holes, " holes, ",
					comparison.Phantoms, " phantoms, ", comparison.EdgeDifferences, " meet the other side of an edge, ", comparison.Differences, " differ, ",
					comparison.OtherSurfaces, " meet the other of two coincident surfaces, at most ", comparison.LargestOffset, " m off the surface");
				CHECK(comparison.Hits > rays.size() / 4);
				CHECK(comparison.Differences == 0);
				CHECK(comparison.Holes == 0);
				CHECK(comparison.Phantoms == 0);
				CHECK((!room.Closed || comparison.Misses == 0));
				return comparison;
			};
			const HitComparison close = check("near the origin", Compare(tracer, room.Camera, rays, Trace(gpu, renderer, scene, camera, rays), 5e-6f, 2e-5f));
			CHECK(close.EdgeDifferences <= 4);
			CHECK(close.OtherSurfaces <= close.Hits / 200);
			// The same scene moved: rays from the same places around the camera meet the same triangles. World places 10 km out are
			// whole multiples of a millimeter: what the surfaces themselves are rounded to.
			Entity root = scene.CreateEntity("Root");
			std::vector<Entity> roots;
			for (const auto [handle, transform] : scene.GetRegistry().view<TransformComponent>().each())
			{
				Entity entity(handle, &scene);
				if (entity != root && !entity.GetParent())
					roots.push_back(entity);
			}
			for (Entity entity : roots)
				scene.SetParent(entity, root, false);
			root.GetComponent<TransformComponent>().Translation = distant;
			root.MarkModified<TransformComponent>();
			const SceneCamera farCamera = LookAt(distant + room.Camera, distant + room.Camera + glm::vec3(0.0f, 0.0f, 1.0f));
			const HitComparison remote = check("at 10 km", Compare(tracer, room.Camera, rays, Trace(gpu, renderer, scene, farCamera, rays), 1e-3f, 2e-3f));
			CHECK(remote.EdgeDifferences <= 12);
			CHECK(remote.OtherSurfaces <= remote.Hits / 200);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Mirrored, scaled and turned meshes are met where they stand, their fronts where they are drawn")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const glm::vec3 scales[] = { glm::vec3(1.0f), glm::vec3(-1.0f, 1.0f, 1.0f), glm::vec3(2.0f, 0.5f, 3.0f), glm::vec3(-0.5f, -2.0f, -1.5f), glm::vec3(1.0f, -3.0f, -0.25f),
			glm::vec3(0.02f), glm::vec3(1.0f, -1.0f, 1.0f) };
		// A wedge has no plane of symmetry across its slope: a wrong mirror shows.
		const AssetHandle meshes[] = { BuiltinAssets::WedgeMesh, BuiltinAssets::TorusMesh, BuiltinAssets::ConeMesh };
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(0.25f, 0.5f, 0.75f, 1.0f);
		const AssetHandle material = assets.AddMaterial(properties);
		uint32_t place = 0;
		for (const glm::vec3& scale : scales)
		{
			for (const AssetHandle mesh : meshes)
			{
				Entity entity = AddMesh(scene, mesh, material, glm::vec3(static_cast<float>(place % 5) * 4.0f - 8.0f, 0.0f, static_cast<float>(place / 5) * 4.0f - 8.0f), "Mesh");
				TransformComponent& transform = entity.GetComponent<TransformComponent>();
				transform.Scale = scale;
				transform.Rotation = glm::quat(glm::vec3(0.3f * static_cast<float>(place), 0.7f, 0.2f * static_cast<float>(place)));
				place++;
			}
		}
		const TriangleTracer tracer = BuildTracer(scene);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 position(0.0f, 1.0f, 0.0f);
		const SceneCamera camera = LookAt(position, position + glm::vec3(0.0f, 0.0f, 1.0f));
		std::vector<RenderData::RayQueryInput> rays = MakeRays(32768, glm::vec3(-10.0f, -3.0f, -10.0f), glm::vec3(10.0f, 3.0f, 10.0f), 5);
		const HitComparison comparison = Compare(tracer, position, rays, Trace(gpu, renderer, scene, camera, rays), 1e-5f, 5e-5f);
		MESSAGE(comparison.Hits, " hits, ", comparison.Differences, " differ, ", comparison.EdgeDifferences, " at an edge, ", comparison.Holes, " holes, ", comparison.Phantoms, " phantoms");
		CHECK(comparison.Hits > 1000);
		CHECK(comparison.Differences == 0);
		CHECK(comparison.Holes + comparison.Phantoms == 0);
		CHECK(comparison.EdgeDifferences <= 4);
		CHECK(comparison.OtherSurfaces == 0);

		// Rays that pass through backs meet only the surfaces' drawn sides, mirrored ones' too.
		for (RenderData::RayQueryInput& ray : rays)
			ray.Flags = RenderData::c_RayQueryCullBackFaces;
		const std::vector<RenderData::RayQueryResult> culled = Trace(gpu, renderer, scene, camera, rays);
		size_t fronts = 0;
		size_t backs = 0;
		for (const RenderData::RayQueryResult& result : culled)
		{
			if (result.IsHit())
				(result.FrontFace != 0 ? fronts : backs)++;
		}
		CHECK(fronts > 1000);
		CHECK(backs == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Hits are the same bits in every frame, from every renderer")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets, CornellLight::RectLight);
		const glm::vec3 position(0.0f, 2.75f, 0.0f);
		const SceneCamera camera = LookAt(position, position + glm::vec3(0.0f, 0.0f, -1.0f));
		std::vector<RenderData::RayQueryInput> rays = MakeRays(4096, glm::vec3(-2.5f), glm::vec3(2.5f), 3);
		for (RenderData::RayQueryInput& ray : rays)
		{
			ray.LightFlags = c_HitLightAll;
			ray.MaxLamps = 4;
			ray.ShadowedLamps = 1;
		}
		std::vector<std::vector<RenderData::RayQueryResult>> results;
		for (uint32_t index = 0; index < 2; index++)
		{
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			results.push_back(Trace(gpu, renderer, scene, camera, rays));
			RunEmptyFrame(gpu);
			results.push_back(TraceNow(gpu, renderer, scene, camera, rays));
		}
		// To compare two runs of the program by hand: they print the same number.
		MESSAGE("Hash of the hits: ", HashBytes(GetBytes(results[0])));
		CHECK(IsSame(results[1], results[0]));
		CHECK(IsSame(results[2], results[0]));
		CHECK(IsSame(results[3], results[0]));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rays meet what their mask names: hidden, unshadowed, transparent, masked and light surfaces")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// Quads facing +Z in a row, a meter apart, each its own kind.
		MaterialProperties plain;
		MaterialProperties glass;
		glass.AlphaMode = MaterialAlphaMode::Blend;
		glass.BaseColor.a = 0.5f;
		MaterialProperties twoSided;
		twoSided.DoubleSided = true;
		// Left half cut out, right half kept.
		MaterialProperties masked;
		std::vector<uint8_t> pixels;
		for (const uint8_t alpha : { uint8_t(0), uint8_t(255), uint8_t(0), uint8_t(255) })
			AppendPixel(pixels, 255, 255, 255, alpha);
		masked.BaseColorMap = assets.AddTexture(2, 2, pixels, TextureFormat::RGBA8);
		masked.AlphaMode = MaterialAlphaMode::Mask;
		masked.AlphaCutoff = 0.5f;
		enum Kind : uint32_t { Plain = 0, Hidden, Unshadowed, Glass, TwoSided, Masked, LightSurface, Inactive, KindCount };
		std::vector<Entity> quads;
		for (uint32_t kind = 0; kind < KindCount; kind++)
		{
			const MaterialProperties& properties = kind == Glass ? glass : kind == TwoSided ? twoSided : kind == Masked ? masked : plain;
			quads.push_back(AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(properties), glm::vec3(static_cast<float>(kind) * 2.0f, 0.0f, -5.0f), "Quad"));
		}
		quads[Unshadowed].GetComponent<MeshRendererComponent>().CastShadows = false;
		quads[LightSurface].AddComponent<LightSurfaceComponent>();
		quads[Inactive].SetActive(false);

		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		REQUIRE(renderer.Render(scene, camera));
		RenderScene::Get(scene).SetVisibilityBits(quads[Hidden], ProxyVisibilityBits::EditorHidden);
		SceneRenderOptions options = RayOptions();
		options.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;

		const auto trace = [&](uint32_t mask, uint32_t flags, float x, float side)
		{
			std::vector<RenderData::RayQueryInput> rays;
			for (uint32_t kind = 0; kind < KindCount; kind++)
			{
				RenderData::RayQueryInput ray = MakeQuery(glm::vec3(static_cast<float>(kind) * 2.0f + x, 0.1f, -5.0f + side), glm::vec3(0.0f, 0.0f, -side), mask);
				ray.Flags = flags;
				rays.push_back(ray);
			}
			std::string met;
			for (const RenderData::RayQueryResult& result : Trace(gpu, renderer, scene, camera, rays, options))
				met += result.IsHit() ? '1' : '0';
			return met;
		};
		// In the order of the kinds. The masked quad's right half, from its front.
		CHECK(trace(RenderData::c_RaySolid, 0, 0.25f, 1.0f) == "10101110");
		CHECK(trace(RenderData::c_RayTransparent, 0, 0.25f, 1.0f) == "00010000");
		CHECK(trace(RenderData::c_RayShadow, 0, 0.25f, 1.0f) == "10001110");
		CHECK(trace(RenderData::c_RayAreaShadow, 0, 0.25f, 1.0f) == "10001100");
		CHECK(trace(RenderData::c_RayWorld, 0, 0.25f, 1.0f) == "11101110");
		CHECK(trace(RenderData::c_RayWorldShadow, 0, 0.25f, 1.0f) == "11001110");
		CHECK(trace(RenderData::c_RayWorldAreaShadow, 0, 0.25f, 1.0f) == "11001100");
		CHECK(trace(RenderData::c_RaySolid | RenderData::c_RayTransparent, 0, 0.25f, 1.0f) == "10111110");
		// Its left half is a hole, but for rays that take it for solid.
		CHECK(trace(RenderData::c_RaySolid, 0, -0.25f, 1.0f) == "10101010");
		CHECK(trace(RenderData::c_RaySolid, RenderData::c_RayQueryForceOpaque, -0.25f, 1.0f) == "10101110");
		// From behind: every surface, or only what the view draws from there.
		CHECK(trace(RenderData::c_RaySolid, 0, 0.25f, -1.0f) == "10101110");
		CHECK(trace(RenderData::c_RaySolid, RenderData::c_RayQueryCullBackFaces, 0.25f, -1.0f) == "00001000");
		// Whether anything is on the way answers the same.
		CHECK(trace(RenderData::c_RayShadow, RenderData::c_RayQueryAnyHit, 0.25f, 1.0f) == "10001110");
		CHECK(trace(RenderData::c_RayShadow, RenderData::c_RayQueryAnyHit, -0.25f, 1.0f) == "10001010");

		// What only the frame's filter requires is met, as in the Scene view's local view; the world's rays go on meeting everything.
		RenderScene::Get(scene).SetVisibilityBits(quads[Glass], ProxyVisibilityBits::InLocalView(0));
		RenderScene::Get(scene).SetVisibilityBits(quads[TwoSided], ProxyVisibilityBits::InLocalView(0));
		options.RequireProxyBits = ProxyVisibilityBits::InLocalView(0);
		CHECK(trace(RenderData::c_RaySolid, 0, 0.25f, 1.0f) == "00001000");
		CHECK(trace(RenderData::c_RayTransparent, 0, 0.25f, 1.0f) == "00010000");
		CHECK(trace(RenderData::c_RayWorld, 0, 0.25f, 1.0f) == "11101110");
		options.RequireProxyBits = 0;

		// Each hit names its entity.
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(static_cast<float>(TwoSided) * 2.0f, 0.1f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const std::vector<RenderData::RayQueryResult> named = Trace(gpu, renderer, scene, camera, { &ray, 1 }, options);
		CHECK(named[0].EntityID == static_cast<uint32_t>(static_cast<entt::entity>(quads[TwoSided])) + 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Proxies rays meet nothing of take nothing from the others, wherever they stand among them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// More than a group of RayTracing/BuildInstances.comp writes.
		constexpr uint32_t c_Quads = 150;
		std::vector<Entity> quads;
		std::vector<RenderData::RayQueryInput> rays;
		for (uint32_t index = 0; index < c_Quads; index++)
		{
			const glm::vec3 position(static_cast<float>(index % 15) * 2.0f - 14.0f, static_cast<float>(index / 15) * 2.0f + 2.0f, -10.0f);
			quads.push_back(AddMesh(scene, BuiltinAssets::QuadMesh, UUID::Null(), position, "Quad"));
			rays.push_back(MakeQuery(position + glm::vec3(0.25f, 0.1f, 5.0f), glm::vec3(0.0f, 0.0f, -1.0f)));
		}
		// At what stands in for the others on a driver that must have a structure in every instance: a quad of a tenth of a
		// millimeter that no ray's mask names.
		const glm::vec3 standIn = RenderData::c_RayStandInPlace + glm::vec3(0.25f, 0.1f, 0.0f) * RenderData::c_RayStandInScale;
		rays.push_back(MakeQuery(standIn + glm::vec3(0.0f, 0.0f, 0.5f), glm::vec3(0.0f, 0.0f, -1.0f), RenderData::c_RayStandIn - 1));
		rays.push_back(MakeQuery(standIn + glm::vec3(0.0f, 0.0f, 0.5f), glm::vec3(0.0f, 0.0f, -1.0f), RenderData::c_RayStandIn));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		(void)Trace(gpu, renderer, scene, camera, rays);
		// All there; the first, the last and most between them gone, then the first half, the last half and all.
		const auto isThere = [](uint32_t choice, uint32_t index)
		{
			switch (choice)
			{
				case 0: return true;
				case 1: return index % 5 == 2;
				case 2: return index >= c_Quads / 2;
				case 3: return index < c_Quads / 2;
				default: return false;
			}
		};
		for (uint32_t choice = 0; choice < 5; choice++)
		{
			CAPTURE(choice);
			for (uint32_t index = 0; index < c_Quads; index++)
				quads[index].SetActive(isThere(choice, index));
			const std::vector<RenderData::RayQueryResult> hits = TraceNow(gpu, renderer, scene, camera, rays);
			uint32_t active = 0;
			uint32_t wrong = 0;
			for (uint32_t index = 0; index < c_Quads; index++)
			{
				const bool isActive = isThere(choice, index);
				active += isActive ? 1 : 0;
				const uint32_t expected = isActive ? static_cast<uint32_t>(static_cast<entt::entity>(quads[index])) + 1 : 0;
				wrong += hits[index].IsHit() != isActive || hits[index].EntityID != expected ? 1 : 0;
			}
			CHECK(wrong == 0);
			CHECK_FALSE(hits[c_Quads].IsHit());
			if (active > 0 && active < c_Quads)
				CHECK(hits[c_Quads + 1].IsHit() == !gpu.GetDevice().GetInfo().SupportsInactiveInstances);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Characters take nothing from each other either, in a scene where rays meet no other mesh")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		CharacterScene scene(assets, SkinSource(CreateSkinnedTube({ .Joints = 2, .RingsPerJoint = 1, .Sides = 4, .JointLength = 0.5f, .Radius = 0.2f })));
		constexpr uint32_t c_Count = 24;
		std::vector<RenderData::RayQueryInput> rays;
		for (uint32_t index = 0; index < c_Count; index++)
		{
			const glm::vec3 position(static_cast<float>(index) - 12.0f, 0.0f, -5.0f);
			scene.Add(position);
			rays.push_back(MakeQuery(position + glm::vec3(0.01f, 0.2f, 3.0f), glm::vec3(0.0f, 0.0f, -1.0f)));
		}
		// At the stand-in, as above: here a character's structure.
		const glm::vec3 standIn = RenderData::c_RayStandInPlace + glm::vec3(0.01f, 0.2f, 0.0f) * RenderData::c_RayStandInScale;
		rays.push_back(MakeQuery(standIn + glm::vec3(0.0f, 0.0f, 0.5f), glm::vec3(0.0f, 0.0f, -1.0f), RenderData::c_RayStandIn));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		(void)Trace(gpu, renderer, scene.Contents, camera, rays);
		// Most of them gone, the first and the last too; then the first half, the last half and all.
		for (const auto& [first, end, step] : std::initializer_list<std::array<uint32_t, 3>> { { 2, c_Count, 5 }, { c_Count / 2, c_Count, 1 }, { 0, c_Count / 2, 1 }, { 0, 0, 1 } })
		{
			CAPTURE(first);
			CAPTURE(end);
			const auto isThere = [first, end, step](uint32_t index) { return index >= first && index < end && (index - first) % step == 0; };
			for (uint32_t index = 0; index < c_Count; index++)
				scene.Characters[index].SetActive(isThere(index));
			const std::vector<RenderData::RayQueryResult> hits = TraceNow(gpu, renderer, scene.Contents, camera, rays);
			for (uint32_t index = 0; index < c_Count; index++)
			{
				CAPTURE(index);
				CHECK(hits[index].EntityID == (isThere(index) ? static_cast<uint32_t>(static_cast<entt::entity>(scene.Characters[index])) + 1 : 0u));
			}
			if (end > 0)
				CHECK(hits[c_Count].IsHit() == !gpu.GetDevice().GetInfo().SupportsInactiveInstances);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rays follow what changes in the frame it changes, and meet the coarsest level within the limit")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const Ref<Mesh> sphere = CreateLeveledSphere();
		const AssetHandle mesh = assets.Add(sphere, "Sphere");
		Entity ball = AddMesh(scene, mesh, UUID::Null(), glm::vec3(0.0f, 0.0f, -10.0f), "Ball");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), glm::vec3(0.001f, 0.0012f, -1.0f));
		const auto trace = [&](const RaySceneSettings& settings) { return Trace(gpu, renderer, scene, camera, { &ray, 1 }, RayOptions({}, settings))[0]; };
		// The next frame's hit, whatever waits.
		const auto traceNow = [&](const RaySceneSettings& settings) { return TraceNow(gpu, renderer, scene, camera, { &ray, 1 }, RayOptions({}, settings))[0]; };
		RaySceneSettings settings = ExactScene();
		CHECK(trace(settings).Distance == doctest::Approx(9.0f).epsilon(0.001));
		const uint32_t slot = RenderScene::Get(scene).FindMeshSlot(mesh);
		CHECK(renderer.GetRayTracingScene()->GetMeshLevel(slot) == 0);

		ball.GetComponent<TransformComponent>().Translation.z = -20.0f;
		ball.MarkModified<TransformComponent>();
		CHECK(traceNow(settings).Distance == doctest::Approx(19.0f).epsilon(0.001));

		// The level's error grows with the scale: a sphere four times as large needs a finer level.
		settings.LevelError = 0.01f;
		(void)trace(settings);
		const int32_t level = renderer.GetRayTracingScene()->GetMeshLevel(slot);
		CHECK(level == static_cast<int32_t>(MeshAccelerationStructures::ChooseLevel(*sphere, 0.01f)));
		CHECK(level == 2);
		ball.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f);
		ball.MarkModified<TransformComponent>();
		// The level met so far stands in until the finer one is built.
		CHECK(traceNow(settings).IsHit());
		CHECK(trace(settings).Distance == doctest::Approx(16.0f).epsilon(0.002));
		CHECK(renderer.GetRayTracingScene()->GetMeshLevel(slot) == 1);

		// Out of reach, too small to matter, and gone.
		settings.Reach = 10.0f;
		CHECK_FALSE(traceNow(settings).IsHit());
		settings.Reach = 17.0f;
		CHECK(traceNow(settings).IsHit());
		settings.MinAngle = 0.5f;
		CHECK_FALSE(traceNow(settings).IsHit());
		settings.MinAngle = 0.0f;
		CHECK(traceNow(settings).IsHit());
		scene.DestroyEntity(ball);
		CHECK_FALSE(traceNow(settings).IsHit());

		// A new one of a mesh whose structure is there.
		Entity second = AddMesh(scene, mesh, UUID::Null(), glm::vec3(0.0f, 0.0f, -10.0f), "Second");
		CHECK(trace(settings).EntityID == static_cast<uint32_t>(static_cast<entt::entity>(second)) + 1);

		// Whether it casts shadows, whether it is active, and its material's kind.
		RenderData::RayQueryInput shadow = ray;
		shadow.Mask = RenderData::c_RayShadow;
		const auto isShadowing = [&]() { return TraceNow(gpu, renderer, scene, camera, { &shadow, 1 }, RayOptions({}, settings))[0].IsHit(); };
		CHECK(isShadowing());
		second.GetComponent<MeshRendererComponent>().CastShadows = false;
		second.MarkModified<MeshRendererComponent>();
		CHECK_FALSE(isShadowing());
		CHECK(traceNow(settings).IsHit());
		MaterialProperties glass;
		glass.AlphaMode = MaterialAlphaMode::Blend;
		second.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(glass);
		second.MarkModified<MeshRendererComponent>();
		CHECK_FALSE(traceNow(settings).IsHit());
		second.GetComponent<MeshRendererComponent>().Material = UUID::Null();
		second.MarkModified<MeshRendererComponent>();
		CHECK(traceNow(settings).IsHit());
		second.SetActive(false);
		CHECK_FALSE(traceNow(settings).IsHit());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The textures of what rays can meet behind the camera are asked for, coarser than the view would")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const std::vector<uint8_t> pixels(size_t(64) * 64 * 4, uint8_t(200));
		MaterialProperties properties;
		properties.BaseColorMap = assets.AddTexture(64, 64, pixels, TextureFormat::RGBA8);
		// 5 m behind the camera, facing it.
		Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(properties), glm::vec3(0.0f, 0.0f, 5.0f), "Quad");
		quad.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(0.0f, 180.0f, 0.0f)));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 away(0.0f, 0.0f, -1.0f);
		// The most pixels a unit of its coordinates is asked to have by the frame's uses of the texture; below 0 without one.
		const auto getUse = [&]()
		{
			float uvPixels = -1.0f;
			for (const VisibleTextureUse& use : renderer.GetVisibleTextures())
			{
				if (use.Texture == properties.BaseColorMap)
					uvPixels = std::max(uvPixels, use.UVPixels);
			}
			return uvPixels;
		};
		const auto settle = [&](const glm::vec3& direction, const SceneRenderOptions& options, auto&& condition)
		{
			return RunFramesUntil(gpu, [&]()
			{
				REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f), direction), nullptr, options));
				return condition();
			});
		};
		REQUIRE(settle(-away, {}, [&]() { return getUse() > 0.0f; }));
		const float seen = getUse();
		REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f), away)));
		CHECK(getUse() < 0.0f);
		// The mesh's texture coordinates are known, and the scene read again since.
		const SceneRenderOptions rays = RayOptions({}, RaySceneSettings());
		REQUIRE(settle(away, rays, [&]() { return renderer.GetStats().RayTracingReady && getUse() > 1.0f; }));
		const float met = getUse();
		CHECK(met == doctest::Approx(seen * RaySceneSettings().TextureDetail).epsilon(0.05));
		// Every frame: the streamer forgets a need no frame reports.
		for (uint32_t frame = 0; frame < 8; frame++)
		{
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f), away), nullptr, rays));
			CHECK(getUse() == met);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame that asks for no rays holds nothing of them, and rays change nothing the frame shows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::vector<std::vector<RenderData::RayQueryResult>> paths;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(PathName(mode));
			SceneTestAssets assets;
			Scene scene;
			BuildSunRoom(scene, assets, {});
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(0.0f, 1.0f, 2.0f));
			REQUIRE(renderer.Render(scene, camera));
			const std::vector<uint16_t> plain = ReadHDRBits(renderer.GetHDRTexture());
			CHECK_FALSE(renderer.GetRayTracingScene());
			CHECK_FALSE(renderer.GetStats().RayTracing);

			const std::vector<RenderData::RayQueryInput> rays = MakePixelRays(camera, c_RayImageSize);
			REQUIRE(renderer.Render(scene, camera, nullptr, RayOptions(rays)));
			CHECK(ReadHDRBits(renderer.GetHDRTexture()) == plain);
			// On a device without ray queries asking changes nothing at all.
			const bool supported = gpu.GetDevice().GetInfo().SupportsRayQuery;
			CHECK(renderer.GetStats().RayTracing == supported);
			CHECK((renderer.GetRayTracingScene() != nullptr) == supported);
			CHECK((renderer.GetRayQueryResults() != nullptr) == supported);
			std::vector<RenderData::RayQueryResult> traced;
			if (supported)
				traced = Trace(gpu, renderer, scene, camera, rays);

			REQUIRE(renderer.Render(scene, camera));
			CHECK_FALSE(renderer.GetRayTracingScene());
			CHECK_FALSE(renderer.GetRayQueryResults());
			CHECK(ReadHDRBits(renderer.GetHDRTexture()) == plain);

			// The scene is made anew, and the pipelines made for the one before still trace it.
			if (supported)
			{
				CHECK(IsSame(Trace(gpu, renderer, scene, camera, rays), traced));
				paths.push_back(traced);
			}
			CHECK(gpu.GetNewErrorCount() == 0);
		}
		if (paths.size() == 2)
			CHECK(IsSame(paths[0], paths[1]));
	}

	TEST_CASE("Records name the triangles of the level met and each part's material, also after the pool moved them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		// Without holes other tests left, the pool places what comes now one after the other. The filler is first: when it goes,
		// compaction moves the others to its place.
		CompactPool(gpu);
		Scope<SceneTestAssets> filler = CreateScope<SceneTestAssets>();
		filler->Add(MeshFactory::CreateSphere(1.0f, 200, 200), "Filler");
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const Ref<Mesh> sphere = CreateLeveledSphere();
		const AssetHandle sphereHandle = assets.Add(sphere, "Sphere");
		MaterialProperties red;
		red.BaseColor = glm::vec4(0.75f, 0.0f, 0.0f, 1.0f);
		MaterialProperties green;
		green.BaseColor = glm::vec4(0.0f, 0.5f, 0.0f, 1.0f);
		const Ref<Mesh> cube = CreateTwoPartCube(assets.AddMaterial(red), assets.AddMaterial(green));
		const AssetHandle cubeHandle = assets.Add(cube, "Cube");
		const glm::vec3 ballPosition(0.0f, 0.0f, -10.0f);
		const glm::vec3 cubePosition(6.0f, 0.0f, -10.0f);
		AddMesh(scene, sphereHandle, UUID::Null(), ballPosition, "Ball");
		AddMesh(scene, cubeHandle, UUID::Null(), cubePosition, "Cube");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		std::vector<TestRay> rays = MakeInwardRays(4096, ballPosition, 2.0f, 21);
		const size_t cubeRays = rays.size();
		for (const TestRay& ray : MakeInwardRays(4096, cubePosition, 1.5f, 22))
			rays.push_back(ray);
		std::vector<RenderData::RayQueryInput> queries;
		for (const TestRay& ray : rays)
		{
			RenderData::RayQueryInput query = MakeQuery(ray.Origin, ray.Direction);
			query.MaxDistance = ray.MaxDistance;
			queries.push_back(query);
		}
		RaySceneSettings settings = ExactScene();
		settings.LevelError = 0.01f;
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, camera, queries, RayOptions({}, settings));
		REQUIRE(renderer.GetRayTracingScene()->GetMeshLevel(RenderScene::Get(scene).FindMeshSlot(sphereHandle)) == 2);
		size_t ballHits = 0;
		size_t wrong = 0;
		glm::uvec2 parts(0);
		for (size_t index = 0; index < rays.size(); index++)
		{
			const bool ball = index < cubeRays;
			const TestHit expected = TraceOnCPU(ball ? *sphere : *cube, ball ? 2 : 0, ball ? ballPosition : cubePosition, rays[index]);
			const RenderData::RayQueryResult& hit = hits[index];
			if (expected.IsHit() != hit.IsHit())
			{
				wrong++;
				continue;
			}
			if (!hit.IsHit())
				continue;
			const float edge = std::min({ hit.Barycentrics.x, hit.Barycentrics.y, 1.0f - hit.Barycentrics.x - hit.Barycentrics.y });
			if (edge < 1e-3f)
				continue; // Either of the triangles that share the edge
			wrong += std::abs(expected.Distance - hit.Distance) > 1e-4f || expected.Primitive != hit.Primitive ? 1 : 0;
			// The normal comes from the attributes of the triangle's vertices, the material from the part's record.
			if (ball)
			{
				ballHits++;
				const float side = hit.FrontFace != 0 ? 1.0f : -1.0f;
				wrong += glm::dot(hit.Normal, glm::normalize(hit.Position - ballPosition)) * side < 0.999f ? 1 : 0;
			}
			else
			{
				const glm::vec3 color = expected.Geometry == 0 ? glm::vec3(red.BaseColor) : glm::vec3(green.BaseColor);
				wrong += glm::all(glm::equal(hit.Albedo, color)) ? 0 : 1;
				parts[expected.Geometry == 0 ? 0 : 1]++;
			}
		}
		MESSAGE(ballHits, " hits of the ball, ", parts.x, " and ", parts.y, " of the cube's parts, ", wrong, " wrong");
		CHECK(ballHits > 1000);
		CHECK(parts.x > 100);
		CHECK(parts.y > 100);
		// A ray past a silhouette may be met by one arithmetic alone.
		CHECK(wrong <= 2);

		REQUIRE(sphere->GetGeometry());
		const uint32_t firstVertex = sphere->GetGeometry()->FirstVertex;
		filler.reset();
		AssetManager::SetActive(assets.Manager);
		CompactPool(gpu);
		REQUIRE(sphere->GetGeometry()->FirstVertex < firstVertex);
		CHECK(IsSame(TraceNow(gpu, renderer, scene, camera, queries, RayOptions({}, settings)), hits));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The scene is ready once every mesh in reach was met, stays so in a copy, and starts anew in another scene")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const auto buildScene = [&](const char* name)
		{
			Ref<Scene> scene = CreateRef<Scene>(name);
			AddNeutralPostProcess(*scene);
			AddMesh(*scene, assets.Add(MeshFactory::CreateSphere(1.0f, 32, 16), name), UUID::Null(), glm::vec3(0.0f, 0.0f, -10.0f), "Ball");
			return scene;
		};
		const Ref<Scene> first = buildScene("First");
		// What never comes holds nothing up: a mesh and a material nobody knows, and one out of reach.
		AddMesh(*first, AssetHandle(0xBAD1), AssetHandle(0xBAD2), glm::vec3(3.0f, 0.0f, -10.0f), "Unknown");
		AddMesh(*first, BuiltinAssets::CubeMesh, AssetHandle(0xBAD3), glm::vec3(-3.0f, 0.0f, -10.0f), "Unknown material");
		AddMesh(*first, AssetHandle(0xBAD4), UUID::Null(), glm::vec3(0.0f, 0.0f, 900.0f), "Far");
		// A skinned mesh is waited for, as others are (GPURayTracingCharacterTests).
		AddMesh(*first, assets.Add(CreateSkinnedTube(), "Tube"), UUID::Null(), glm::vec3(2.0f, 0.0f, -3.0f), "Tube");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), glm::vec3(0.001f, 0.0012f, -1.0f));
		const SceneRenderOptions options = RayOptions({}, RaySceneSettings());
		CHECK_FALSE(TraceNow(gpu, renderer, *first, camera, { &ray, 1 }, options)[0].IsHit());
		CHECK_FALSE(renderer.GetStats().RayTracingReady);
		CHECK(renderer.GetStats().RayScene.MeshesWaiting > 0);
		CHECK(Trace(gpu, renderer, *first, camera, { &ray, 1 }, options)[0].IsHit());
		CHECK(renderer.GetStats().RayTracingReady);
		CHECK(renderer.GetStats().RayScene.Characters.Characters == 1);

		// A mesh that comes later is waited for, and takes nothing back.
		AddMesh(*first, assets.Add(MeshFactory::CreateSphere(1.0f, 24, 12), "Late"), UUID::Null(), glm::vec3(0.0f, 0.0f, -5.0f), "Late");
		CHECK(TraceNow(gpu, renderer, *first, camera, { &ray, 1 }, options)[0].Distance == doctest::Approx(9.0f).epsilon(0.001));
		CHECK(renderer.GetStats().RayTracingReady);
		CHECK(renderer.GetStats().RayScene.MeshesWaiting == 1);
		CHECK(Trace(gpu, renderer, *first, camera, { &ray, 1 }, options)[0].Distance == doctest::Approx(4.0f).epsilon(0.001));

		// A still frame looks at next to nothing: the mesh whose structure's turn it is, and no material.
		RunEmptyFrame(gpu);
		REQUIRE(renderer.Render(*first, camera, nullptr, options));
		CHECK(renderer.GetStats().RayScene.MeshesChecked <= 1);
		CHECK(renderer.GetStats().RayScene.MaterialsChecked == 0);

		// Play starts with a copy: what is met is met on.
		const Ref<Scene> copy = Scene::Copy(first);
		CHECK(TraceNow(gpu, renderer, *copy, camera, { &ray, 1 }, options)[0].Distance == doctest::Approx(4.0f).epsilon(0.001));
		CHECK(renderer.GetStats().RayTracingReady);

		// Another scene is met from its start, and nothing of the one before stands in it.
		const Ref<Scene> second = buildScene("Second");
		CHECK_FALSE(TraceNow(gpu, renderer, *second, camera, { &ray, 1 }, options)[0].IsHit());
		CHECK_FALSE(renderer.GetStats().RayTracingReady);
		CHECK(Trace(gpu, renderer, *second, camera, { &ray, 1 }, options)[0].Distance == doctest::Approx(9.0f).epsilon(0.001));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Buffers follow a scene that grows, and a new mesh's place in them never keeps what they held")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f, 0.0f, -10.0f), "Cube");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), glm::vec3(0.001f, 0.0012f, -1.0f));
		REQUIRE(Trace(gpu, renderer, scene, camera, { &ray, 1 })[0].IsHit());

		// More than the first buffers hold, in one frame: rays meet each at once, its mesh being built.
		std::vector<RenderData::RayQueryInput> rays;
		std::vector<Entity> cubes;
		for (uint32_t index = 0; index < 700; index++)
		{
			const glm::vec3 position(static_cast<float>(index % 35) * 2.0f - 35.0f, static_cast<float>(index / 35) * 2.0f + 2.0f, -20.0f);
			cubes.push_back(AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), position, "Cube"));
			rays.push_back(MakeQuery(position + glm::vec3(0.1f, 0.13f, 5.0f), glm::vec3(0.0f, 0.0f, -1.0f)));
		}
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, camera, rays);
		size_t met = 0;
		for (size_t index = 0; index < hits.size(); index++)
			met += hits[index].EntityID == static_cast<uint32_t>(static_cast<entt::entity>(cubes[index])) + 1 ? 1 : 0;
		CHECK(met == hits.size());

		// Memory holds anything before it is written. A mesh that has nothing to trace yet must read as none.
		nvrhi::IBuffer* meshes = renderer.GetRayTracingScene()->GetMeshBuffer();
		const std::vector<uint32_t> garbage(meshes->getDesc().byteSize / sizeof(uint32_t), 0xABABABABu);
		const uint32_t slots = RenderScene::Get(scene).GetMeshSlotCapacity();
		REQUIRE(garbage.size() > (slots + 1) * sizeof(RenderData::RayMesh) / sizeof(uint32_t));
		const nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
		commandList->open();
		commandList->writeBuffer(meshes, garbage.data() + slots * 4, (garbage.size() - slots * 4) * sizeof(uint32_t), slots * sizeof(RenderData::RayMesh));
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));
		AddMesh(scene, AssetHandle(0xBAD5), UUID::Null(), glm::vec3(0.0f, 0.0f, -5.0f), "Unknown");
		CHECK(TraceNow(gpu, renderer, scene, camera, { &ray, 1 })[0].Distance == doctest::Approx(9.5f).epsilon(0.001));
		REQUIRE(RenderScene::Get(scene).GetMeshSlotCapacity() > slots);
		REQUIRE(renderer.GetRayTracingScene()->GetMeshBuffer() == meshes);
		const std::vector<uint8_t> entry = ReadBufferRange(gpu, meshes, slots * sizeof(RenderData::RayMesh), sizeof(RenderData::RayMesh));
		CHECK(entry == std::vector<uint8_t>(sizeof(RenderData::RayMesh), uint8_t(0)));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What only rays meet stays loaded, at the detail they need, behind what the view shows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		constexpr AssetHandle c_SeenTexture = AssetHandle(0xA1102);
		constexpr AssetHandle c_SeenMaterial = AssetHandle(0xA1103);
		constexpr AssetHandle c_MetMesh = AssetHandle(0xA1104);
		constexpr AssetHandle c_SeenMesh = AssetHandle(0xA1105);
		MaterialProperties met = UnlitColor(glm::vec4(1.0f));
		met.BaseColorMap = c_GradientTextureHandle;
		MaterialProperties seen = UnlitColor(glm::vec4(1.0f));
		seen.BaseColorMap = c_SeenTexture;
		const std::vector<uint8_t> quad = MeshFactory::CreateQuad()->Serialize();
		const std::filesystem::path pack = WriteStreamingPack({
			StreamingPackAsset { c_GradientTextureHandle, AssetType::Texture, "Textures/Met.png", CookGradientTexture() },
			StreamingPackAsset { c_GradientMaterialHandle, AssetType::Material, "Materials/Met.stmat", SerializeMaterial(met) },
			StreamingPackAsset { c_SeenTexture, AssetType::Texture, "Textures/Seen.png", CookGradientTexture() },
			StreamingPackAsset { c_SeenMaterial, AssetType::Material, "Materials/Seen.stmat", SerializeMaterial(seen) },
			StreamingPackAsset { c_MetMesh, AssetType::Mesh, "Meshes/Met.stmesh", quad },
			StreamingPackAsset { c_SeenMesh, AssetType::Mesh, "Meshes/Seen.stmesh", quad } });
		std::string error;
		Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		TextureStreamer* streamer = TextureStreamer::Find(*manager);
		REQUIRE(streamer);
		streamer->SetIdleDropSeconds(0.05); // Detail no frame asks for goes soon
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			Entity behind = AddMesh(scene, c_MetMesh, c_GradientMaterialHandle, glm::vec3(0.0f, 0.0f, 2.0f), "Met");
			behind.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(0.0f, 180.0f, 0.0f)));
			AddMesh(scene, c_SeenMesh, c_SeenMaterial, glm::vec3(0.0f, 0.0f, -0.3f), "Seen");
			SceneRendererSpecification specification = ExactSpecification();
			specification.TextureStreaming = true;
			specification.PrefetchDistance = 0.0f; // Else what is near stays loaded for the view's sake
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(256, 256);
			const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
			const SceneRenderOptions options = RayOptions({}, RaySceneSettings());
			const auto frame = [&]()
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				manager->Update();
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				gpu.GetDevice().EndFrame();
				gpu.GetDevice().WaitForIdle();
			};
			const auto getLevel = [&](AssetHandle handle)
			{
				const Ref<Texture> texture = std::dynamic_pointer_cast<Texture>(manager->PeekLoadedAsset(handle));
				return texture ? texture->GetResidentLevel() : 100u;
			};
			// Until nothing was read or changed for a while.
			const auto settle = [&]()
			{
				const auto start = std::chrono::steady_clock::now();
				auto changed = start;
				while (std::chrono::steady_clock::now() - changed < std::chrono::milliseconds(300))
				{
					REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::seconds(60));
					frame();
					const AssetManagerStats stats = manager->GetStats();
					if (stats.LoadingAssets > 0 || stats.Detail.Reads > 0 || stats.Detail.Changes > 0 || !renderer.GetStats().RayTracingReady
						|| renderer.GetStats().RayScene.MaterialsWaiting > 0)
						changed = std::chrono::steady_clock::now();
				}
			};
			settle();
			// A meter is 256 / (2 tan 30) pixels from a meter, half as many from two, and rays need half the detail of that: 55 of
			// 2048 texels.
			CHECK(getLevel(c_GradientTextureHandle) == 5);
			CHECK(getLevel(c_SeenTexture) == 1);

			// With room for nothing, all goes but what frames use: the residency's budgets, the streamer's idle drops and its budget
			// take nothing of what rays meet, and nothing is read again.
			AssetResidencyBudgets budgets = manager->GetResidencyBudgets();
			const AssetResidencyBudgets unlimited = budgets;
			budgets.GpuBuffers = 1;
			budgets.Cpu = 1;
			manager->SetResidencyBudgets(budgets);
			const AssetManagerStats before = manager->GetStats();
			for (uint32_t index = 0; index < 200; index++)
				frame();
			const AssetManagerStats after = manager->GetStats();
			CHECK(after.Evictions == before.Evictions);
			CHECK(after.TotalLoadsCompleted == before.TotalLoadsCompleted);
			CHECK(after.LoadingAssets == 0);
			CHECK(getLevel(c_GradientTextureHandle) == 5);
			for (const AssetHandle handle : { c_MetMesh, c_GradientMaterialHandle, c_GradientTextureHandle })
				CHECK(manager->GetAssetState(handle) == AssetState::Ready);

			// Room for what the view shows and little else: the view keeps its detail, rays make do with what is left.
			budgets = unlimited;
			budgets.GpuTextures = 0;
			for (uint32_t level = 1; level < c_GradientTextureMips; level++)
			{
				const uint32_t size = c_GradientTextureSize >> level;
				budgets.GpuTextures += GetMipByteSize(TextureFormat::BC7SRGB, size, size) + (level >= 6 ? GetMipByteSize(TextureFormat::BC7SRGB, size, size) : 0);
			}
			budgets.GpuTextures += 1024;
			manager->SetResidencyBudgets(budgets);
			settle();
			CHECK(getLevel(c_SeenTexture) == 1);
			CHECK(getLevel(c_GradientTextureHandle) == 6);
			CHECK(manager->GetAssetState(c_GradientTextureHandle) == AssetState::Ready);

			// Without rays nothing asks for them any more.
			budgets.GpuTextures = 1;
			budgets.GpuBuffers = 1;
			budgets.Cpu = 1;
			manager->SetResidencyBudgets(budgets);
			CHECK(RunFramesUntil(gpu, [&]()
			{
				manager->Update();
				REQUIRE(renderer.Render(scene, camera));
				return manager->GetAssetState(c_MetMesh) == AssetState::Unloaded && manager->GetAssetState(c_GradientTextureHandle) == AssetState::Unloaded;
			}));
			CHECK(manager->GetAssetState(c_SeenMesh) == AssetState::Ready);
		}
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rays that leave a surface by its offset never meet it again, near the origin or 10 km from it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		for (const glm::vec3& origin : { glm::vec3(0.0f), glm::vec3(10240.0f, 0.0f, -10240.0f) })
		{
			SceneTestAssets assets;
			Scene scene;
			AddNeutralPostProcess(scene);
			// Convex, turned and stretched: a ray that leaves the outside meets nothing, unless it starts within the surface.
			const glm::vec3 position = origin + glm::vec3(0.0f, 0.0f, -30.0f);
			Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), position, "Box");
			box.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 7.0f, 3.0f);
			box.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.4f, 0.9f, 0.3f));
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			const SceneCamera camera = LookAt(origin, origin + glm::vec3(0.0f, 0.0f, -1.0f));
			std::vector<RenderData::RayQueryInput> rays;
			for (const TestRay& ray : MakeInwardRays(8192, glm::vec3(0.0f, 0.0f, -30.0f), 15.0f, 9))
				rays.push_back(MakeQuery(ray.Origin, ray.Direction));
			const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, camera, rays);
			std::mt19937 generator(2);
			std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
			std::vector<RenderData::RayQueryInput> leaving;
			float largest = 0.0f;
			for (const RenderData::RayQueryResult& hit : hits)
			{
				if (!hit.IsHit())
					continue;
				const float x = unit(generator);
				const float y = unit(generator);
				const float z = unit(generator);
				glm::vec3 direction = glm::normalize(glm::vec3(x, y, z) + glm::vec3(1e-3f));
				if (glm::dot(direction, hit.GeometricNormal) < 0.0f)
					direction = -direction;
				leaving.push_back(MakeQuery(hit.Position + hit.GeometricNormal * hit.OriginOffset, direction));
				largest = std::max(largest, hit.OriginOffset);
			}
			REQUIRE(leaving.size() > 1000);
			size_t caught = 0;
			for (const RenderData::RayQueryResult& hit : Trace(gpu, renderer, scene, camera, leaving))
				caught += hit.IsHit() ? 1 : 0;
			CHECK(caught == 0);
			// The offset follows the numbers' size from the camera, not from the world's origin.
			CHECK(largest < 0.0005f);
			MESSAGE("Offsets up to ", largest * 1000.0f, " mm, ", leaving.size(), " rays");
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The light grid lists the lights that reach a cell, the strongest first, wherever the camera stands in its cell")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		struct LightField
		{
			const char* Name;
			uint32_t Count;
			glm::vec3 Extent;  // Around the camera's cell
			float Range;       // The longest
			glm::vec3 Position;
		};
		// The second has more lights in a block of cells than the block's own list holds (1024), the third stands far out.
		const LightField fields[] = { { "Mixed", 300, glm::vec3(100.0f, 8.0f, 100.0f), 15.0f, glm::vec3(-61.0f, 1.5f, 33.0f) },
			{ "Dense", 1500, glm::vec3(6.0f, 3.0f, 6.0f), 12.0f, glm::vec3(5.0f, 1.5f, 9.0f) },
			{ "Far", 300, glm::vec3(100.0f, 8.0f, 100.0f), 15.0f, glm::vec3(10240.0f - 61.0f, 1.5f, -10240.0f + 33.0f) } };
		for (const LightField& field : fields)
		{
			INFO(std::string(field.Name));
			SceneTestAssets assets;
			Scene scene;
			AddNeutralPostProcess(scene);
			std::mt19937 generator(17);
			std::uniform_real_distribution<float> unit(0.0f, 1.0f);
			for (uint32_t index = 0; index < field.Count; index++)
			{
				std::array<float, 9> random = {};
				for (float& value : random)
					value = unit(generator);
				const float strength = random[3];
				const float range = 3.0f + (field.Range - 3.0f) * strength;
				const glm::vec3 color(0.2f + 0.8f * random[4], 0.2f + 0.8f * random[5], 0.2f + 0.8f * random[6]);
				Entity lamp = scene.CreateEntity("Lamp");
				TransformComponent& transform = lamp.GetComponent<TransformComponent>();
				transform.Translation = field.Position + (glm::vec3(random[0], random[1], random[2]) * 2.0f - 1.0f) * field.Extent;
				transform.Rotation = glm::quat(glm::vec3(random[7] * 3.0f - 1.5f, random[8] * 6.0f, 0.0f));
				if (index % 3 == 0)
				{
					PointLightComponent& point = lamp.AddComponent<PointLightComponent>();
					point.Color = color;
					point.Intensity = 10.0f + 1000.0f * strength;
					point.Range = range;
				}
				else if (index % 3 == 1)
				{
					SpotLightComponent& spot = lamp.AddComponent<SpotLightComponent>();
					spot.Color = color;
					spot.Intensity = 10.0f + 1000.0f * strength;
					spot.Range = range;
				}
				else
				{
					RectLightComponent& rect = lamp.AddComponent<RectLightComponent>();
					rect.Color = color;
					rect.Intensity = 10.0f + 1000.0f * strength;
					rect.Range = range;
					rect.Width = 0.3f + 2.0f * random[4];
				}
			}
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			const auto readGrid = [&](const glm::vec3& position)
			{
				REQUIRE(renderer.Render(scene, LookAt(position, position + glm::vec3(0.0f, 0.0f, -1.0f)), nullptr, RayOptions()));
				constexpr size_t count = static_cast<size_t>(RenderData::c_RayLightLevels) * RenderData::c_RayLightGridCells * RenderData::c_RayLightCellLights;
				const std::vector<uint8_t> bytes = ReadBufferRange(gpu, renderer.GetRayTracingScene()->GetLightGridBuffer(), 0, count * sizeof(uint32_t));
				std::vector<uint32_t> grid(count);
				REQUIRE(bytes.size() == count * sizeof(uint32_t));
				std::memcpy(grid.data(), bytes.data(), bytes.size());
				return grid;
			};
			const std::vector<uint32_t> grid = readGrid(field.Position);
			CHECK(renderer.GetStats().RayScene.Lights >= field.Count);
			const RenderData::RayLightGridParameters place = RayTracingScene::PlaceLightGrid(glm::dvec3(field.Position));
			const std::span<const RenderData::LightRecord> records = RenderScene::Get(scene).GetLights().GetRecords();
			size_t listed = 0;
			size_t full = 0;
			size_t missing = 0;
			size_t idle = 0;
			size_t disordered = 0;
			for (uint32_t level = 0; level < RenderData::c_RayLightLevels; level++)
			{
				const glm::vec4 corner = place.Levels[level];
				for (uint32_t cell = 0; cell < RenderData::c_RayLightGridCells; cell++)
				{
					const glm::uvec3 size = RenderData::c_RayLightGridSize;
					const glm::vec3 coordinates(static_cast<float>(cell % size.x), static_cast<float>(cell / size.x % size.y), static_cast<float>(cell / (size.x * size.y)));
					const glm::vec3 minimum = glm::vec3(corner) + coordinates * corner.w;
					const uint32_t* list = grid.data() + (static_cast<size_t>(level) * RenderData::c_RayLightGridCells + cell) * RenderData::c_RayLightCellLights;
					const uint32_t* end = std::find(list, list + RenderData::c_RayLightCellLights, RenderData::c_RayNoLight);
					listed += static_cast<size_t>(end - list);
					full += end - list == RenderData::c_RayLightCellLights ? 1 : 0;
					float weakest = std::numeric_limits<float>::max();
					for (const uint32_t* entry = list; entry != end; entry++)
					{
						const float strength = GetCellStrength(records[*entry], glm::vec3(place.Anchor), minimum, corner.w);
						// Lights that touch the cell by less than rounding may be listed.
						idle += strength < 0.0f ? 1 : 0;
						disordered += strength > weakest * 1.001f + 1e-3f ? 1 : 0;
						weakest = std::min(weakest, std::max(strength, 0.0f));
					}
					// Every light that lights the cell is listed, unless as many stronger ones are.
					for (uint32_t record = 0; record < records.size(); record++)
					{
						if (std::find(list, end, record) != end || !ReachesCell(records[record], glm::vec3(place.Anchor), minimum, corner.w))
							continue;
						const bool crowded = end - list == RenderData::c_RayLightCellLights
							&& GetCellStrength(records[record], glm::vec3(place.Anchor), minimum, corner.w) <= weakest * 1.001f + 1e-3f;
						missing += crowded ? 0 : 1;
					}
				}
			}
			MESSAGE(std::string(field.Name), ": ", listed, " entries, ", full, " cells full");
			CHECK(listed > 1000);
			CHECK(missing == 0);
			CHECK(idle == 0);
			CHECK(disordered == 0);
			// Within the finest cell the grid stands, and so do its lists; in the next one it moves.
			const uint32_t built = renderer.GetStats().RayScene.LightGrids;
			CHECK(readGrid(field.Position + glm::vec3(0.4f, 0.5f, 1.0f)) == grid);
			CHECK(renderer.GetStats().RayScene.LightGrids == built);
			(void)readGrid(field.Position + glm::vec3(4.0f, 0.0f, 0.0f));
			CHECK(renderer.GetStats().RayScene.LightGrids == built + 1);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
