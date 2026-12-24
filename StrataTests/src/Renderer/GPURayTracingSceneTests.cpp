#include <doctest/doctest.h>

#include "Renderer/GIScenes.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshAccelerationStructures.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/ProxyVisibility.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/TextureStreamer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::TAA;

namespace
{

	constexpr uint32_t c_RaySize = 64;

	// Every triangle, however far or small, at full detail: what the CPU's reference traces.
	RaySceneSettings ExactScene()
	{
		RaySceneSettings settings;
		settings.Reach = 0.0f;
		settings.MinAngle = 0.0f;
		settings.LevelError = 0.0f;
		return settings;
	}

	SceneRenderOptions RayOptions(std::span<const RenderData::RayQueryInput> queries = {}, const RaySceneSettings& settings = ExactScene())
	{
		SceneRenderOptions options;
		options.RayTracing.Enabled = true;
		options.RayTracing.Scene = settings;
		options.RayTracing.Queries = queries;
		return options;
	}

	std::vector<uint8_t> ReadResults(GPUContext& gpu, const SceneRenderer& renderer, size_t count)
	{
		REQUIRE(renderer.GetRayQueryResults());
		return ReadBufferRange(gpu, renderer.GetRayQueryResults(), 0, count * sizeof(RenderData::RayQueryResult));
	}

	// Renders until every mesh the rays may meet is there, then the frame that traces `queries`.
	std::vector<RenderData::RayQueryResult> Trace(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera,
		std::span<const RenderData::RayQueryInput> queries, SceneRenderOptions options)
	{
		options.RayTracing.Queries = {};
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			return renderer.GetStats().RayTracingReady && renderer.GetStats().RayScene.MeshesWaiting == 0;
		}));
		options.RayTracing.Queries = queries;
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		const std::vector<uint8_t> bytes = ReadResults(gpu, renderer, queries.size());
		REQUIRE(bytes.size() == queries.size() * sizeof(RenderData::RayQueryResult));
		std::vector<RenderData::RayQueryResult> results(queries.size());
		std::memcpy(results.data(), bytes.data(), bytes.size());
		return results;
	}

	std::vector<RenderData::RayQueryResult> Trace(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera,
		std::span<const RenderData::RayQueryInput> queries, const RaySceneSettings& settings = ExactScene())
	{
		return Trace(gpu, renderer, scene, camera, queries, RayOptions({}, settings));
	}

	RenderData::RayQueryInput MakeQuery(const glm::vec3& origin, const glm::vec3& direction, uint32_t mask = RenderData::c_RaySolid)
	{
		RenderData::RayQueryInput query;
		query.Origin = origin;
		query.Direction = glm::normalize(direction);
		query.Mask = mask;
		return query;
	}

	// `count` rays every way from points in a box (camera-relative places on a grid of 1/256 m, which 10 km keep exactly).
	std::vector<RenderData::RayQueryInput> MakeRays(size_t count, const glm::vec3& minimum, const glm::vec3& maximum, uint32_t seed)
	{
		std::mt19937 generator(seed);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		std::vector<RenderData::RayQueryInput> rays;
		while (rays.size() < count)
		{
			const float along = unit(generator);
			const float across = unit(generator);
			const float up = unit(generator);
			const glm::vec3 origin = glm::floor((minimum + (maximum - minimum) * glm::vec3(along, across, up)) * 256.0f) / 256.0f;
			const float z = unit(generator) * 2.0f - 1.0f;
			const float turn = unit(generator) * glm::two_pi<float>();
			const float ring = std::sqrt(std::max(1.0f - z * z, 0.0f));
			rays.push_back(MakeQuery(origin, glm::vec3(ring * std::cos(turn), ring * std::sin(turn), z)));
		}
		return rays;
	}

	// The rays whose hits differ from the reference's: `rays` start relative to `origin` in the reference's space. Rays along an edge
	// two triangles share meet either, so a few may differ.
	struct HitComparison
	{
		size_t Hits = 0;
		size_t Misses = 0;
		size_t Differences = 0;    // Another distance or normal, or a hit where the other has none
		size_t OtherSurfaces = 0;  // The same place, but another side or color: where two surfaces lie on one another
		float LargestDistance = 0.0f; // Between the distances of hits that agree
	};

	HitComparison Compare(const TriangleTracer& tracer, const glm::vec3& origin, std::span<const RenderData::RayQueryInput> rays,
		std::span<const RenderData::RayQueryResult> results, float tolerance)
	{
		HitComparison comparison;
		for (size_t index = 0; index < rays.size(); index++)
		{
			const RenderData::RayQueryInput& ray = rays[index];
			const RenderData::RayQueryResult& result = results[index];
			const std::optional<TraceHit> expected = tracer.Intersect(origin + ray.Origin, ray.Direction, std::max(ray.MinDistance, 1e-5f), ray.MaxDistance);
			if (expected.has_value() != result.IsHit())
			{
				comparison.Differences++;
				continue;
			}
			if (!expected)
			{
				comparison.Misses++;
				continue;
			}
			comparison.Hits++;
			const float difference = std::abs(expected->Distance - result.Distance);
			if (difference > tolerance * (1.0f + expected->Distance) || glm::dot(expected->Normal, result.GeometricNormal) <= 0.999f)
			{
				comparison.Differences++;
				continue;
			}
			comparison.LargestDistance = std::max(comparison.LargestDistance, difference);
			// The reference takes no light from backs, and gives them no color.
			const bool sameColors = !expected->FrontFace
				|| (glm::all(glm::lessThan(glm::abs(expected->Albedo - result.Albedo * (1.0f - result.Metallic)), glm::vec3(1e-3f)))
					&& glm::all(glm::lessThanEqual(glm::abs(expected->Emission - result.Emission), glm::vec3(1e-3f) * (1.0f + expected->Emission))));
			if (expected->FrontFace != (result.FrontFace != 0) || !sameColors)
				comparison.OtherSurfaces++;
		}
		return comparison;
	}

	TriangleTracer BuildTracer(Scene& scene)
	{
		std::string error;
		std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		REQUIRE_MESSAGE(tracer, error);
		return std::move(*tracer);
	}

	SceneRendererSpecification SmallSpecification()
	{
		return ExactSpecification();
	}

	// FNV-1a.
	uint64_t Hash(std::span<const uint8_t> bytes)
	{
		uint64_t hash = 0xcbf29ce484222325ull;
		for (const uint8_t byte : bytes)
			hash = (hash ^ byte) * 0x100000001b3ull;
		return hash;
	}

	// A sphere of radius 1 with two coarser levels, 2 mm and 8 mm off it.
	Ref<Mesh> CreateSphereWithLevels()
	{
		const Ref<Mesh> levels[] = { MeshFactory::CreateSphere(1.0f, 96, 64), MeshFactory::CreateSphere(1.0f, 72, 48), MeshFactory::CreateSphere(1.0f, 36, 24) };
		std::vector<glm::vec3> positions;
		std::vector<MeshVertexAttributes> attributes;
		std::vector<uint32_t> indices;
		Submesh submesh = levels[0]->GetSubmeshes()[0];
		submesh.LODs.clear();
		const float errors[] = { 0.0f, 0.002f, 0.008f };
		for (size_t level = 0; level < std::size(levels); level++)
		{
			const uint32_t firstVertex = static_cast<uint32_t>(positions.size());
			submesh.LODs.push_back({ static_cast<uint32_t>(indices.size()), static_cast<uint32_t>(levels[level]->GetIndices().size()), errors[level] });
			positions.insert(positions.end(), levels[level]->GetPositions().begin(), levels[level]->GetPositions().end());
			attributes.insert(attributes.end(), levels[level]->GetAttributes().begin(), levels[level]->GetAttributes().end());
			for (const uint32_t index : levels[level]->GetIndices())
				indices.push_back(firstVertex + index);
		}
		submesh.VertexCount = static_cast<uint32_t>(positions.size());
		const Ref<Mesh> mesh = Mesh::Create(std::move(positions), std::move(attributes), std::move(indices), { submesh });
		REQUIRE(mesh);
		return mesh;
	}

	constexpr uint32_t c_HitLightAll = RenderData::c_HitLightSun | RenderData::c_HitLightSunShadow | RenderData::c_HitLightEmission | RenderData::c_HitLightIndirect
		| RenderData::c_HitLightSpecular;

	// A ray through the center of each pixel of a square image, lit by everything.
	std::vector<RenderData::RayQueryInput> MakePixelRays(const SceneCamera& camera, uint32_t size)
	{
		std::vector<RenderData::RayQueryInput> rays;
		const glm::mat3 toWorld(glm::inverse(camera.View));
		const float height = std::tan(camera.VerticalFOV * 0.5f);
		for (uint32_t y = 0; y < size; y++)
		{
			for (uint32_t x = 0; x < size; x++)
			{
				const glm::vec2 ndc((static_cast<float>(x) + 0.5f) * 2.0f / static_cast<float>(size) - 1.0f, 1.0f - (static_cast<float>(y) + 0.5f) * 2.0f / static_cast<float>(size));
				RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), toWorld * glm::vec3(ndc.x * height, ndc.y * height, -1.0f));
				ray.Flags = RenderData::c_RayQueryCullBackFaces;
				ray.ConeSpread = 2.0f * height / static_cast<float>(size);
				ray.LightFlags = c_HitLightAll;
				ray.MaxLamps = RenderData::c_RayLightCellLights;
				ray.ShadowedLamps = RenderData::c_RayLightCellLights;
				rays.push_back(ray);
			}
		}
		return rays;
	}

	// How the light hits send back along a camera's rays compares with the image the renderer draws from there.
	struct ImageComparison
	{
		float Median = 0.0f; // Of the pixels' relative differences
		float Within = 0.0f; // The share of pixels within `tolerance`
		float Mean = 0.0f;   // The hits' light over the image's
	};

	ImageComparison CompareWithImage(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, float tolerance, uint32_t settle = 0)
	{
		const std::vector<RenderData::RayQueryInput> rays = MakePixelRays(camera, c_RaySize);
		SceneRenderOptions options = RayOptions();
		options.HDROutput = true;
		options.PreExposure = 1.0f;
		options.AdaptationSeconds = 1.0f; // Lamps' shadows have faded in
		for (uint32_t frame = 0; frame < settle; frame++)
		{
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		}
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, camera, rays, options);
		const std::vector<glm::vec3> image = ReadHDR(renderer.GetHDRTexture());
		REQUIRE(image.size() == hits.size());
		std::vector<float> differences;
		glm::dvec2 sums(0.0);
		size_t within = 0;
		for (size_t pixel = 0; pixel < image.size(); pixel++)
		{
			if (!hits[pixel].IsHit())
				continue;
			const float drawn = glm::dot(image[pixel], glm::vec3(1.0f / 3.0f));
			const float traced = glm::dot(hits[pixel].Radiance, glm::vec3(1.0f / 3.0f));
			const float difference = std::abs(traced - drawn) / std::max({ drawn, traced, 1e-3f });
			differences.push_back(difference);
			within += difference <= tolerance ? 1 : 0;
			sums += glm::dvec2(traced, drawn);
		}
		REQUIRE(differences.size() > image.size() / 3);
		std::sort(differences.begin(), differences.end());
		ImageComparison comparison;
		comparison.Median = differences[differences.size() / 2];
		comparison.Within = static_cast<float>(within) / static_cast<float>(differences.size());
		comparison.Mean = static_cast<float>(sums.x / sums.y);
		return comparison;
	}

	// Floor, wall, balls and boxes of every kind of material a hit shades, with textures and normal maps.
	void BuildMaterialRow(Scene& scene, SceneTestAssets& assets)
	{
		AddNeutralPostProcess(scene);
		std::vector<uint8_t> checker;
		for (uint32_t texel = 0; texel < 64; texel++)
			AppendPixel(checker, (texel / 8 + texel % 8) % 2 != 0 ? 230 : 90, 160, (texel / 8 + texel % 8) % 2 != 0 ? 60 : 200, 255);
		const AssetHandle map = assets.AddTexture(8, 8, checker, TextureFormat::RGBA8SRGB);
		// Tilted up to 27 degrees, another way in every quarter: a swapped axis or a wrong sign shows.
		std::vector<uint8_t> bumps;
		for (uint32_t texel = 0; texel < 64; texel++)
			AppendPixel(bumps, texel % 8 < 4 ? 185 : 128, texel / 8 < 4 ? 170 : 90, 230, 255);
		const AssetHandle normals = assets.AddTexture(8, 8, bumps, TextureFormat::RGBA8);
		MaterialProperties floor;
		floor.BaseColorMap = map;
		floor.UVProjection = MaterialUVProjection::BoxWorld;
		floor.UVTiling = glm::vec2(0.25f);
		floor.Roughness = 0.8f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(floor), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(40.0f, 1.0f, 40.0f);
		MaterialProperties wall;
		wall.BaseColor = glm::vec4(0.6f, 0.55f, 0.5f, 1.0f);
		wall.Roughness = 0.9f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(wall), glm::vec3(0.0f, 2.0f, -4.0f), "Wall").GetComponent<TransformComponent>().Scale = glm::vec3(12.0f, 4.0f, 0.3f);
		std::vector<MaterialProperties> kinds(5);
		kinds[0].BaseColorMap = map;
		kinds[0].UVTiling = glm::vec2(4.0f, 2.0f);
		kinds[0].NormalMap = normals;
		kinds[1].Metallic = 1.0f;
		kinds[1].Roughness = 0.35f;
		kinds[1].BaseColor = glm::vec4(0.9f, 0.7f, 0.4f, 1.0f);
		kinds[2].BaseColor = glm::vec4(0.5f, 0.05f, 0.05f, 1.0f);
		kinds[2].Clearcoat = 1.0f;
		kinds[2].ClearcoatRoughness = 0.1f;
		kinds[2].Roughness = 0.6f;
		kinds[2].ClearcoatNormalMap = normals;
		kinds[3].EmissiveColor = glm::vec3(1.0f, 0.4f, 0.1f);
		kinds[3].EmissiveIntensity = 800.0f;
		kinds[4].BaseColor = glm::vec4(0.3f, 0.5f, 0.3f, 1.0f);
		kinds[4].UVProjection = MaterialUVProjection::BoxObject;
		kinds[4].BaseColorMap = map;
		kinds[4].NormalMap = normals;
		kinds[4].NormalScale = 0.7f;
		for (size_t kind = 0; kind < kinds.size(); kind++)
		{
			const glm::vec3 position(static_cast<float>(kind) * 1.4f - 2.8f, 0.7f, 0.0f);
			Entity entity = AddMesh(scene, kind == 4 ? BuiltinAssets::CubeMesh : BuiltinAssets::SphereMesh, assets.AddMaterial(kinds[kind]), position, "Kind");
			entity.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.2f, 0.6f, 0.0f));
			// The first and the last are mirrored: their tangent frames are too.
			entity.GetComponent<TransformComponent>().Scale = glm::vec3(kind % 4 == 0 ? -1.1f : 1.1f, 1.1f, 1.1f);
		}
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
		};
		const Room rooms[] = {
			{ "Sun room", [](Scene& scene, SceneTestAssets& assets) { BuildSunRoom(scene, assets, {}); }, glm::vec3(-1.5f, -0.75f, -1.5f), glm::vec3(1.5f, 0.75f, 1.5f),
				glm::vec3(0.0f, 1.5f, 0.0f) },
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
			SceneRenderer renderer(SmallSpecification());
			renderer.SetViewportSize(c_RaySize, c_RaySize);
			const std::vector<RenderData::RayQueryInput> rays = MakeRays(8192, room.Minimum, room.Maximum, 11);
			const SceneCamera camera = LookAt(room.Camera, room.Camera + glm::vec3(0.0f, 0.0f, 1.0f));
			const HitComparison close = Compare(tracer, room.Camera, rays, Trace(gpu, renderer, scene, camera, rays), 2e-5f);
			MESSAGE(std::string(room.Name), ": ", close.Hits, " hits, ", close.Misses, " misses, ", close.Differences, " differ, ", close.OtherSurfaces, " meet the other of two coincident surfaces, distances within ", close.LargestDistance, " m");
			CHECK(close.Hits > rays.size() / 4);
			CHECK(close.Differences <= rays.size() / 1000);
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
			const HitComparison remote = Compare(tracer, room.Camera, rays, Trace(gpu, renderer, scene, farCamera, rays), 2e-3f);
			MESSAGE(std::string(room.Name), " at 10 km: ", remote.Hits, " hits, ", remote.Misses, " misses, ", remote.Differences, " differ, ", remote.OtherSurfaces, " meet the other of two coincident surfaces, distances within ", remote.LargestDistance, " m");
			CHECK(remote.Differences <= rays.size() / 200);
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
		SceneRenderer renderer(SmallSpecification());
		renderer.SetViewportSize(c_RaySize, c_RaySize);
		const glm::vec3 position(0.0f, 1.0f, 0.0f);
		const SceneCamera camera = LookAt(position, position + glm::vec3(0.0f, 0.0f, 1.0f));
		std::vector<RenderData::RayQueryInput> rays = MakeRays(32768, glm::vec3(-10.0f, -3.0f, -10.0f), glm::vec3(10.0f, 3.0f, 10.0f), 5);
		const HitComparison comparison = Compare(tracer, position, rays, Trace(gpu, renderer, scene, camera, rays), 5e-5f);
		MESSAGE(comparison.Hits, " hits, ", comparison.Differences, " differ");
		CHECK(comparison.Hits > 1000);
		CHECK(comparison.Differences <= comparison.Hits / 500);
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
		std::vector<std::vector<uint8_t>> results;
		for (uint32_t index = 0; index < 2; index++)
		{
			SceneRenderer renderer(SmallSpecification());
			renderer.SetViewportSize(c_RaySize, c_RaySize);
			(void)Trace(gpu, renderer, scene, camera, rays);
			results.push_back(ReadResults(gpu, renderer, rays.size()));
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene, camera, nullptr, RayOptions(rays)));
			results.push_back(ReadResults(gpu, renderer, rays.size()));
		}
		// Two runs of the program print the same number.
		MESSAGE("Hash of the hits: ", Hash(results[0]));
		CHECK(results[1] == results[0]);
		CHECK(results[2] == results[0]);
		CHECK(results[3] == results[0]);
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

		SceneRenderer renderer(SmallSpecification());
		renderer.SetViewportSize(c_RaySize, c_RaySize);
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

		// Each hit names its entity.
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(static_cast<float>(TwoSided) * 2.0f, 0.1f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const std::vector<RenderData::RayQueryResult> named = Trace(gpu, renderer, scene, camera, { &ray, 1 }, options);
		CHECK(named[0].EntityID == static_cast<uint32_t>(static_cast<entt::entity>(quads[TwoSided])) + 1);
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
		const Ref<Mesh> sphere = CreateSphereWithLevels();
		const AssetHandle mesh = assets.Add(sphere, "Sphere");
		Entity ball = AddMesh(scene, mesh, UUID::Null(), glm::vec3(0.0f, 0.0f, -10.0f), "Ball");
		SceneRenderer renderer(SmallSpecification());
		renderer.SetViewportSize(c_RaySize, c_RaySize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), glm::vec3(0.001f, 0.0012f, -1.0f));
		const auto trace = [&](const RaySceneSettings& settings) { return Trace(gpu, renderer, scene, camera, { &ray, 1 }, settings)[0]; };
		// The next frame's hit, whatever waits.
		const auto traceNow = [&](const RaySceneSettings& settings)
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, RayOptions({ &ray, 1 }, settings)));
			RenderData::RayQueryResult result;
			const std::vector<uint8_t> bytes = ReadResults(gpu, renderer, 1);
			std::memcpy(&result, bytes.data(), sizeof(result));
			return result;
		};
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
		SceneRenderer renderer(SmallSpecification());
		renderer.SetViewportSize(c_RaySize, c_RaySize);
		// The most pixels a unit of its coordinates is asked to have by a cycle's frames; below 0 without a request.
		const auto findUse = [&](const glm::vec3& direction, const SceneRenderOptions& options)
		{
			float uvPixels = -1.0f;
			for (uint32_t frame = 0; frame < 8; frame++)
			{
				RunEmptyFrame(gpu);
				REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f), direction), nullptr, options));
				for (const VisibleTextureUse& use : renderer.GetVisibleTextures())
				{
					if (use.Texture == properties.BaseColorMap)
						uvPixels = std::max(uvPixels, use.UVPixels);
				}
			}
			return uvPixels;
		};
		const glm::vec3 away(0.0f, 0.0f, -1.0f);
		CHECK(findUse(away, {}) < 0.0f);
		const float seen = findUse(-away, {});
		CHECK(seen > 0.0f);
		const float met = findUse(away, RayOptions());
		CHECK(met > 0.0f);
		CHECK(met < seen);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame that asks for no rays holds nothing of them, and rays change nothing the frame shows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildSunRoom(scene, assets, {});
		SceneRenderer renderer(SmallSpecification());
		renderer.SetViewportSize(c_RaySize, c_RaySize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 0.0f), glm::vec3(0.0f, 1.0f, 2.0f));
		REQUIRE(renderer.Render(scene, camera));
		const std::vector<uint16_t> plain = ReadHDRBits(renderer.GetHDRTexture());
		CHECK_FALSE(renderer.GetRayTracingScene());
		CHECK_FALSE(renderer.GetStats().RayTracing);

		const RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		REQUIRE(renderer.Render(scene, camera, nullptr, RayOptions({ &ray, 1 })));
		CHECK(ReadHDRBits(renderer.GetHDRTexture()) == plain);
		// On a device without ray queries asking changes nothing at all.
		const bool supported = gpu.GetDevice().GetInfo().SupportsRayQuery;
		CHECK(renderer.GetStats().RayTracing == supported);
		CHECK((renderer.GetRayTracingScene() != nullptr) == supported);
		CHECK((renderer.GetRayQueryResults() != nullptr) == supported);

		REQUIRE(renderer.Render(scene, camera));
		CHECK_FALSE(renderer.GetRayTracingScene());
		CHECK_FALSE(renderer.GetRayQueryResults());
		CHECK(ReadHDRBits(renderer.GetHDRTexture()) == plain);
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
			SceneRenderer renderer(SmallSpecification());
			renderer.SetViewportSize(c_RaySize, c_RaySize);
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

	TEST_CASE("Hits are lit as the image is: sun, sky, lamps, textures, metal and clear coat")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		const SceneCamera camera = LookAt(glm::vec3(0.5f, 2.2f, 5.5f), glm::vec3(0.0f, 0.9f, 0.0f), 1.0f, 50.0f);
		enum Lights : uint32_t { Ambient = 1, Sky = 2, Sun = 4, Lamps = 8, Panel = 16 };
		struct Case
		{
			const char* Name;
			uint32_t Lights;
			float Within; // The share of pixels that must be within 3%: shadow edges are filtered in the image, sharp for one ray
		};
		const Case cases[] = { { "Ambient", Ambient, 0.97f }, { "Sky", Sky, 0.95f }, { "Sun", Ambient | Sun, 0.90f }, { "Lamps", Ambient | Lamps, 0.85f },
			{ "Panel", Ambient | Panel, 0.85f }, { "All", Sky | Sun | Lamps, 0.85f } };
		for (const Case& tested : cases)
		{
			INFO(std::string(tested.Name));
			SceneTestAssets assets;
			Scene scene;
			BuildMaterialRow(scene, assets);
			if ((tested.Lights & Sky) != 0)
				AddAuditSky(scene, 300.0f);
			else
			{
				SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
				sky.AmbientColor = glm::vec3(12.0f, 15.0f, 18.0f); // No map: a constant ambient
			}
			if ((tested.Lights & Sun) != 0)
			{
				Entity sun = scene.CreateEntity("Sun");
				sun.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(-50.0f, 35.0f, 0.0f)));
				DirectionalLightComponent& light = sun.AddComponent<DirectionalLightComponent>();
				light.Intensity = 2000.0f;
				light.CastShadows = true;
			}
			if ((tested.Lights & Lamps) != 0)
			{
				Entity lamp = scene.CreateEntity("Lamp");
				lamp.GetComponent<TransformComponent>().Translation = glm::vec3(-2.0f, 3.0f, 2.0f);
				PointLightComponent& point = lamp.AddComponent<PointLightComponent>();
				point.Intensity = 2000.0f;
				point.Range = 15.0f;
				point.CastShadows = true;
				Entity torch = scene.CreateEntity("Torch");
				torch.GetComponent<TransformComponent>().Translation = glm::vec3(2.5f, 4.0f, 1.0f);
				torch.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(-70.0f, 20.0f, 0.0f)));
				SpotLightComponent& spot = torch.AddComponent<SpotLightComponent>();
				spot.Intensity = 3000.0f;
				spot.CastShadows = true;
				// Without a shadow, and one behind the camera, which the view's clusters leave out.
				Entity fill = scene.CreateEntity("Fill");
				fill.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 8.0f);
				fill.AddComponent<PointLightComponent>().Intensity = 1500.0f;
			}
			if ((tested.Lights & Panel) != 0)
			{
				Entity panel = scene.CreateEntity("Panel");
				panel.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 4.0f, 0.5f);
				panel.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(-90.0f, 0.0f, 0.0f)));
				RectLightComponent& rect = panel.AddComponent<RectLightComponent>();
				rect.Intensity = 3000.0f;
				rect.Width = 0.6f;
				rect.CastShadows = true;
			}
			SceneRenderer renderer(SmallSpecification());
			renderer.SetViewportSize(c_RaySize, c_RaySize);
			const ImageComparison comparison = CompareWithImage(gpu, renderer, scene, camera, 0.03f, 4);
			MESSAGE(std::string(tested.Name), ": median ", comparison.Median, ", within 3%: ", comparison.Within, ", light ", comparison.Mean, " of the image's");
			CHECK(comparison.Median < 0.01f);
			CHECK(comparison.Within > tested.Within);
			CHECK(comparison.Mean == doctest::Approx(1.0f).epsilon(0.03));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Hits read global illumination's field where the frame joins it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildRuin(scene, assets, false);
		GetPostProcess(scene).GlobalIllumination = true;
		SceneRendererSpecification specification = SmallSpecification();
		specification.Quality.GlobalIllumination = GlobalIlluminationLevel::High;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_RaySize, c_RaySize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.7f, -14.0f), glm::vec3(0.0f, 1.5f, -8.0f), 1.0f, 60.0f);
		const ImageComparison comparison = CompareWithImage(gpu, renderer, scene, camera, 0.05f, 60);
		REQUIRE(renderer.GetStats().GlobalIlluminationShaded);
		MESSAGE("Median ", comparison.Median, ", within 5%: ", comparison.Within, ", light ", comparison.Mean, " of the image's");
		CHECK(comparison.Median < 0.02f);
		CHECK(comparison.Within > 0.9f);
		CHECK(comparison.Mean == doctest::Approx(1.0f).epsilon(0.03));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The light grid lists the lights that reach a cell, the strongest first, wherever the camera stands in its cell")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		std::mt19937 generator(17);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		for (uint32_t index = 0; index < 200; index++)
		{
			const float x = unit(generator);
			const float y = unit(generator);
			const float z = unit(generator);
			const float strength = unit(generator);
			Entity lamp = scene.CreateEntity("Lamp");
			lamp.GetComponent<TransformComponent>().Translation = glm::vec3(x * 200.0f - 100.0f, y * 10.0f, z * 200.0f - 100.0f);
			PointLightComponent& point = lamp.AddComponent<PointLightComponent>();
			point.Intensity = 10.0f + 1000.0f * strength;
			point.Range = 3.0f + 12.0f * strength;
		}
		SceneRenderer renderer(SmallSpecification());
		renderer.SetViewportSize(c_RaySize, c_RaySize);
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
		const glm::vec3 position(-61.0f, 1.5f, 33.0f);
		const std::vector<uint32_t> grid = readGrid(position);
		CHECK(renderer.GetStats().RayScene.Lights >= 200);
		// The camera stands inside every level, and the levels hold one another.
		const RenderData::RayLightGridParameters place = RayTracingScene::PlaceLightGrid(glm::dvec3(position));
		const RenderLights& lights = RenderScene::Get(scene).GetLights();
		size_t listed = 0;
		for (uint32_t level = 0; level < RenderData::c_RayLightLevels; level++)
		{
			const glm::vec4 corner = place.Levels[level];
			const glm::vec3 inside = (position - glm::vec3(place.Anchor) - glm::vec3(corner)) / corner.w;
			CHECK(glm::all(glm::greaterThanEqual(inside, glm::vec3(RenderData::c_RayLightGridSize) * 0.5f)));
			CHECK(glm::all(glm::lessThan(inside, glm::vec3(RenderData::c_RayLightGridSize) * 0.5f + 1.0f)));
			for (uint32_t cell = 0; cell < RenderData::c_RayLightGridCells; cell++)
			{
				const glm::uvec3 size = RenderData::c_RayLightGridSize;
				const glm::vec3 coordinates(static_cast<float>(cell % size.x), static_cast<float>(cell / size.x % size.y), static_cast<float>(cell / (size.x * size.y)));
				const glm::vec3 minimum = glm::vec3(place.Anchor) + glm::vec3(corner) + coordinates * corner.w;
				std::vector<std::pair<float, uint32_t>> expected;
				for (uint32_t record = 0; record < lights.GetCapacity(); record++)
				{
					const RenderData::LightRecord& light = lights.GetRecords()[record];
					const glm::vec3 center(light.PositionRange);
					const glm::vec3 outside = glm::max(glm::max(minimum - center, center - minimum - corner.w), glm::vec3(0.0f));
					const float squared = glm::dot(outside, outside);
					const float range = light.PositionRange.w;
					if (light.SpotAngles.z < 0.5f || squared >= range * range)
						continue;
					const float ratio = squared / (range * range);
					const float window = std::max(1.0f - ratio * ratio, 0.0f);
					expected.emplace_back(-light.Color.r * window * window / std::max(squared, corner.w * corner.w / 16.0f), record);
				}
				std::sort(expected.begin(), expected.end());
				const uint32_t* list = grid.data() + (static_cast<size_t>(level) * RenderData::c_RayLightGridCells + cell) * RenderData::c_RayLightCellLights;
				size_t count = 0;
				while (count < RenderData::c_RayLightCellLights && list[count] != RenderData::c_RayNoLight)
					count++;
				// Lights that touch the cell by less than rounding may be in either.
				const size_t wanted = std::min<size_t>(expected.size(), RenderData::c_RayLightCellLights);
				CHECK(std::max(count, wanted) - std::min(count, wanted) <= 1);
				for (size_t entry = 0; entry < std::min(count, wanted); entry++)
				{
					const RenderData::LightRecord& light = lights.GetRecords()[list[entry]];
					const glm::vec3 center(light.PositionRange);
					const glm::vec3 outside = glm::max(glm::max(minimum - center, center - minimum - corner.w), glm::vec3(0.0f));
					const float squared = glm::dot(outside, outside);
					const float ratio = squared / (light.PositionRange.w * light.PositionRange.w);
					const float window = std::max(1.0f - ratio * ratio, 0.0f);
					const float strength = light.Color.r * window * window / std::max(squared, corner.w * corner.w / 16.0f);
					CHECK(strength == doctest::Approx(-expected[entry].first).epsilon(0.001));
				}
				listed += count;
			}
		}
		CHECK(listed > 1000);
		// Within the finest cell the grid stands, and so do its lists; in the next one it moves.
		const uint32_t built = renderer.GetStats().RayScene.LightGrids;
		CHECK(readGrid(position + glm::vec3(0.4f, 0.5f, 1.0f)) == grid);
		CHECK(renderer.GetStats().RayScene.LightGrids == built);
		(void)readGrid(position + glm::vec3(4.0f, 0.0f, 0.0f));
		CHECK(renderer.GetStats().RayScene.LightGrids == built + 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
