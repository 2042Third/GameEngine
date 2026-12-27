#include <doctest/doctest.h>

#include "Renderer/GIScenes.h"
#include "Renderer/GPUTestUtils.h"
#include "Renderer/RaySceneTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/ProxyVisibility.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureFormat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// What a hit is and how it is lit (Include/RayHit.slang).
namespace
{

	void Report(const char* name, Scene& scene, const ImageComparison& comparison)
	{
		std::string objects;
		for (const ObjectComparison& object : comparison.Objects)
		{
			Entity entity(static_cast<entt::entity>(object.EntityID - 1), &scene);
			objects += fmt::format("\n  {} at x {:.1f}: {} pixels, median {:.4f}, light {:.4f}", entity.GetName(), entity.GetComponent<TransformComponent>().Translation.x,
				object.Pixels, object.Median, object.Mean);
		}
		MESSAGE(std::string(name), ": median ", comparison.Median, ", within: ", comparison.Within, ", light ", comparison.Mean, " of the image's, ", comparison.EdgePixels,
			" at shadows' edges, ", comparison.SkyPixels, " of the sky, median ", comparison.SkyMedian, objects);
	}

	// A square texture of `size` texels with every level, each of one gray: `level * 32 / 255` for level 0, 1, 2...
	AssetHandle AddLevelTexture(SceneTestAssets& assets, uint32_t size, uint8_t (*getAlpha)(uint32_t level))
	{
		std::vector<TextureMip> mips;
		for (uint32_t level = 0; (size >> level) > 0; level++)
		{
			TextureMip mip;
			mip.Width = size >> level;
			mip.Height = size >> level;
			for (uint32_t texel = 0; texel < mip.Width * mip.Height; texel++)
				AppendPixel(mip.Data, static_cast<uint8_t>(level * 32), static_cast<uint8_t>(level * 32), static_cast<uint8_t>(level * 32), getAlpha(level));
			mips.push_back(std::move(mip));
		}
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA8;
		specification.Filter = TextureFilter::Linear;
		specification.Wrap = TextureWrap::Repeat;
		return assets.Add(Texture::Create(specification, std::move(mips)), "Levels");
	}

	uint8_t Opaque(uint32_t) { return 255; }

	// The value of an equirectangular HDR texture of one radiance.
	AssetHandle AddConstantCapture(SceneTestAssets& assets, const glm::vec3& radiance)
	{
		TextureMip level0;
		level0.Width = 64;
		level0.Height = 32;
		const uint16_t texel[4] = { glm::packHalf1x16(radiance.r), glm::packHalf1x16(radiance.g), glm::packHalf1x16(radiance.b), glm::packHalf1x16(1.0f) };
		level0.Data.resize(size_t(64) * 32 * sizeof(texel));
		for (size_t offset = 0; offset < level0.Data.size(); offset += sizeof(texel))
			std::memcpy(level0.Data.data() + offset, texel, sizeof(texel));
		std::vector<TextureMip> mips = { level0 };
		REQUIRE(TextureUtils::GenerateMips(mips, TextureFormat::RGBA16F, false));
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA16F;
		specification.Wrap = TextureWrap::Clamp;
		return assets.Add(Texture::Create(specification, std::move(mips)), "Capture");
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
		std::vector<MaterialProperties> kinds(9);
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
		// One packed map read by three of its channels, and a clear coat's own maps.
		std::vector<uint8_t> packed;
		for (uint32_t texel = 0; texel < 64; texel++)
			AppendPixel(packed, texel % 8 < 4 ? 255 : 120, texel / 8 < 4 ? 200 : 80, (texel / 8 + texel % 8) % 2 != 0 ? 255 : 0, 255);
		const AssetHandle surface = assets.AddTexture(8, 8, packed, TextureFormat::RGBA8);
		kinds[5].BaseColor = glm::vec4(0.7f, 0.6f, 0.5f, 1.0f);
		kinds[5].Metallic = 1.0f;
		kinds[5].Roughness = 0.9f;
		kinds[5].MetallicMap = surface;
		kinds[5].RoughnessMap = surface;
		kinds[5].OcclusionMap = surface;
		kinds[5].OcclusionStrength = 0.8f;
		kinds[6].EmissiveColor = glm::vec3(0.2f, 0.6f, 1.0f);
		kinds[6].EmissiveIntensity = 500.0f;
		kinds[6].EmissiveMap = map;
		kinds[6].Clearcoat = 1.0f;
		kinds[6].ClearcoatMap = surface;
		kinds[6].ClearcoatRoughnessMap = surface;
		kinds[7].Unlit = true;
		kinds[7].BaseColor = glm::vec4(90.0f, 60.0f, 30.0f, 1.0f);
		kinds[7].BaseColorMap = map;
		// Seen from behind.
		kinds[8].DoubleSided = true;
		kinds[8].BaseColorMap = map;
		kinds[8].NormalMap = normals;
		for (size_t kind = 0; kind < kinds.size(); kind++)
		{
			const glm::vec3 position(static_cast<float>(kind % 5) * 1.4f - 2.8f, kind < 5 ? 0.7f : 2.3f, kind < 5 ? 0.0f : -1.0f);
			const AssetHandle mesh = kind == 4 ? BuiltinAssets::CubeMesh : kind == 8 ? BuiltinAssets::QuadMesh : BuiltinAssets::SphereMesh;
			Entity entity = AddMesh(scene, mesh, assets.AddMaterial(kinds[kind]), position, "Kind");
			entity.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.2f, 0.6f, 0.0f));
			// The first and the last are mirrored: their tangent frames are too.
			entity.GetComponent<TransformComponent>().Scale = glm::vec3(kind == 0 || kind == 4 ? -1.1f : 1.1f, 1.1f, 1.1f);
			if (kind == 8)
				entity.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.2f, glm::pi<float>() + 0.4f, 0.0f));
		}
	}

	bool IsClose(const glm::vec3& a, const glm::vec3& b, float tolerance = 2e-3f)
	{
		return glm::all(glm::lessThanEqual(glm::abs(a - b), glm::vec3(tolerance) * glm::max(glm::max(glm::abs(a), glm::abs(b)), glm::vec3(1e-3f))));
	}

	std::string ToText(const glm::vec3& value) { return fmt::format("({}, {}, {})", value.x, value.y, value.z); }

}

TEST_SUITE("GPU.SceneRenderer.RayTracing")
{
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
			float Within; // The share of pixels that must be within 3%
		};
		const Case cases[] = { { "Ambient", Ambient, 0.99f }, { "Sky", Sky, 0.99f }, { "Sun", Ambient | Sun, 0.99f }, { "Lamps", Ambient | Lamps, 0.9f },
			{ "Panel", Ambient | Panel, 0.97f }, { "All", Sky | Sun | Lamps, 0.98f } };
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
			// Widening highlights by the normal's change over a pixel is the image's own: a ray has no neighbors.
			SceneRendererSpecification specification = ExactSpecification();
			specification.SpecularAntiAliasing = false;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			const ImageComparison comparison = CompareWithImage(gpu, renderer, scene, camera, 0.03f, 4);
			Report(tested.Name, scene, comparison);
			CHECK(comparison.Median < 0.01f);
			CHECK(comparison.Within > tested.Within);
			CHECK(comparison.Mean == doctest::Approx(1.0f).epsilon(0.03));
			// Every kind of material by itself: a wrong one is a few hundred pixels among the floor's and the wall's.
			CHECK(comparison.Objects.size() >= 10);
			for (const ObjectComparison& object : comparison.Objects)
			{
				CAPTURE(object.EntityID);
				CHECK(object.Median < 0.02f);
				CHECK(object.Mean == doctest::Approx(1.0f).epsilon(0.05));
			}
			if ((tested.Lights & Sky) != 0)
			{
				CHECK(comparison.SkyPixels > 50);
				CHECK(comparison.SkyMedian < 0.02f);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Hits read global illumination's field, and its near probes, where the frame joins them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra })
		{
			const bool nearProbes = level == GlobalIlluminationLevel::Ultra;
			CAPTURE(nearProbes);
			SceneTestAssets assets;
			Scene scene;
			BuildRuin(scene, assets, false);
			GetPostProcess(scene).GlobalIllumination = true;
			SceneRendererSpecification specification = ExactSpecification();
			specification.Quality.GlobalIllumination = level;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.7f, -14.0f), glm::vec3(0.0f, 1.5f, -8.0f), 1.0f, 60.0f);
			REQUIRE(RunFramesUntil(gpu, [&]()
			{
				REQUIRE(renderer.Render(scene, camera));
				return renderer.GetStats().GlobalIlluminationShaded && renderer.GetStats().GINearProbesShaded == nearProbes;
			}));
			const ImageComparison comparison = CompareWithImage(gpu, renderer, scene, camera, 0.05f, 60);
			CHECK(renderer.GetStats().GlobalIlluminationShaded);
			CHECK(renderer.GetStats().GINearProbesShaded == nearProbes);
			Report(nearProbes ? "Near probes" : "Field", scene, comparison);
			CHECK(comparison.Median < 0.02f);
			CHECK(comparison.Within > 0.9f);
			CHECK(comparison.Mean == doctest::Approx(1.0f).epsilon(0.03));
			for (const ObjectComparison& object : comparison.Objects)
			{
				CAPTURE(object.EntityID);
				CHECK(object.Median < 0.05f);
			}

			// A frame without rays lets go of the scene, not of the pipeline that reads the field.
			REQUIRE(renderer.Render(scene, camera));
			CHECK_FALSE(renderer.GetRayTracingScene());
			const std::vector<RenderData::RayQueryInput> rays = MakePixelRays(camera, c_RayImageSize);
			const std::vector<RenderData::RayQueryResult> again = Trace(gpu, renderer, scene, camera, rays);
			CHECK(std::any_of(again.begin(), again.end(), [](const RenderData::RayQueryResult& hit) { return hit.IsHit() && hit.Radiance.r > 0.0f; }));
			CHECK(gpu.GetNewErrorCount() == 0);
		}
	}

	TEST_CASE("Hits near a reflection probe take its light, as the image does")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		BuildMaterialRow(scene, assets);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(12.0f, 15.0f, 18.0f);
		Entity entity = scene.CreateEntity("Probe");
		entity.GetComponent<TransformComponent>().Translation = glm::vec3(-1.5f, 2.0f, 0.0f);
		ReflectionProbeComponent& probe = entity.AddComponent<ReflectionProbeComponent>();
		probe.Capture = AddConstantCapture(assets, glm::vec3(80.0f, 40.0f, 10.0f));
		probe.Extents = glm::vec3(2.0f, 3.0f, 5.0f);
		probe.BlendDistance = 0.5f;
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.5f, 2.2f, 5.5f), glm::vec3(0.0f, 0.9f, 0.0f), 1.0f, 50.0f);
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera));
			return renderer.GetStats().ReflectionProbes == 1 && renderer.GetStats().ReflectionProbesPending == 0;
		}));
		const ImageComparison comparison = CompareWithImage(gpu, renderer, scene, camera, 0.03f, 4);
		Report("Probe", scene, comparison);
		CHECK(comparison.Median < 0.01f);
		CHECK(comparison.Within > 0.95f);
		for (const ObjectComparison& object : comparison.Objects)
		{
			CAPTURE(object.EntityID);
			CHECK(object.Median < 0.02f);
			CHECK(object.Mean == doctest::Approx(1.0f).epsilon(0.05));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Textures are read at the level a ray's cone covers")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		const AssetHandle texture = AddLevelTexture(assets, 64, Opaque);
		// Quads 5 m away that show the texture once a meter in one way or another: a scaled mesh, a tiling and both box projections,
		// and one that shows it twice a meter.
		enum Kind : uint32_t { Plain = 0, Scaled, Twice, BoxObject, BoxWorld, Tilted, KindCount };
		for (uint32_t kind = 0; kind < KindCount; kind++)
		{
			MaterialProperties properties;
			properties.BaseColorMap = texture;
			if (kind == Scaled)
				properties.UVTiling = glm::vec2(3.0f);
			else if (kind == Twice)
				properties.UVTiling = glm::vec2(2.0f);
			else if (kind == BoxObject || kind == BoxWorld)
				properties.UVProjection = kind == BoxObject ? MaterialUVProjection::BoxObject : MaterialUVProjection::BoxWorld;
			Entity quad = AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(properties), glm::vec3(static_cast<float>(kind) * 5.0f, 0.0f, -5.0f), "Quad");
			if (kind == Scaled)
				quad.GetComponent<TransformComponent>().Scale = glm::vec3(3.0f);
			if (kind == Tilted)
				quad.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.0f, std::acos(0.25f), 0.0f));
		}
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		std::vector<RenderData::RayQueryInput> rays;
		std::vector<float> levels;
		constexpr uint32_t c_Steps = 21;
		for (uint32_t kind = 0; kind < KindCount; kind++)
		{
			for (uint32_t step = 0; step < c_Steps; step++)
			{
				// As wide where it meets the quad as 2^level texels of the finest level, from a quarter of one to four times all 64.
				const float level = static_cast<float>(step) * 0.5f - 2.0f;
				RenderData::RayQueryInput ray = MakeQuery(glm::vec3(static_cast<float>(kind) * 5.0f, 0.06f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
				ray.ConeSpread = std::exp2(level) / 64.0f / 5.0f;
				rays.push_back(ray);
				// A surface as aslant as this is covered four times as far along one way: a circle of that area reads a level coarser.
				levels.push_back(std::clamp(level + (kind == Twice || kind == Tilted ? 1.0f : 0.0f), 0.0f, 6.0f));
			}
		}
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, camera, rays);
		for (size_t index = 0; index < hits.size(); index++)
		{
			CAPTURE(index / c_Steps);
			CAPTURE(index % c_Steps);
			REQUIRE(hits[index].IsHit());
			// Between two levels a driver may blend them over less than the whole way, down to taking the nearer one (NVIDIA's does
			// for samplers with anisotropy): only at a level itself it is certain what is read.
			const float level = hits[index].Albedo.r * 255.0f / 32.0f;
			CHECK(level > std::floor(levels[index]) - 0.06f);
			CHECK(level < std::ceil(levels[index]) + 0.06f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rays go as far as they are told, and look at as many holes as they are told")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(3.0f, 5.0f, 7.0f);
		MaterialProperties holes;
		holes.BaseColorMap = assets.AddSolidTexture(glm::u8vec4(255, 255, 255, 0), TextureFormat::RGBA8);
		holes.AlphaMode = MaterialAlphaMode::Mask;
		holes.AlphaCutoff = 0.5f;
		const AssetHandle hole = assets.AddMaterial(holes);
		// Six cut out whole, one behind the other, and a wall.
		for (uint32_t index = 0; index < 6; index++)
			AddMesh(scene, BuiltinAssets::QuadMesh, hole, glm::vec3(0.0f, 0.0f, -2.0f - static_cast<float>(index)), "Hole");
		AddMesh(scene, BuiltinAssets::QuadMesh, UUID::Null(), glm::vec3(0.0f, 0.0f, -10.0f), "Wall");
		AddMesh(scene, BuiltinAssets::QuadMesh, UUID::Null(), glm::vec3(5.0f, 0.0f, -10.0f), "Wall");
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const auto makeRay = [](float x, float nearest, float farthest, uint32_t candidates, uint32_t flags)
		{
			RenderData::RayQueryInput ray = MakeQuery(glm::vec3(x, 0.01f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
			ray.MinDistance = nearest;
			ray.MaxDistance = farthest;
			ray.MaxCandidates = candidates;
			ray.Flags = flags;
			return ray;
		};
		constexpr uint32_t c_Any = RenderData::c_RayQueryAnyHit;
		// Beside the diagonal the quads' two triangles share: a ray that meets it may be given both as candidates, for Vulkan says
		// only that a driver should not hit twice there ("Watertightness"), and Mesa's before 25.3 does.
		const RenderData::RayQueryInput rays[] = { makeRay(5.03f, 0.0f, 100.0f, 4, 0), makeRay(5.03f, 0.0f, 9.9f, 4, 0), makeRay(5.03f, 10.1f, 100.0f, 4, 0),
			makeRay(5.03f, 0.0f, 9.9f, 4, c_Any), makeRay(5.03f, 0.0f, 10.1f, 4, c_Any), makeRay(0.03f, 0.0f, 100.0f, 6, 0), makeRay(0.03f, 0.0f, 100.0f, 5, 0),
			makeRay(0.03f, 0.0f, 9.5f, 5, c_Any), makeRay(0.03f, 0.0f, 9.5f, 6, c_Any) };
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, camera, rays);
		CHECK(hits[0].Distance == doctest::Approx(10.0f));
		CHECK_FALSE(hits[1].IsHit());
		CHECK_FALSE(hits[2].IsHit());
		CHECK_FALSE(hits[3].IsHit());
		CHECK(hits[4].IsHit());
		CHECK(hits[5].Distance == doctest::Approx(10.0f));
		// One candidate more than it may look at: whichever comes last, in the structure's order, stands as solid.
		CHECK(hits[6].IsHit());
		CHECK(hits[6].Distance < 9.0f);
		CHECK(hits[7].IsHit());
		CHECK_FALSE(hits[8].IsHit());
		// What meets nothing sees the ambient color.
		CHECK(IsClose(hits[1].Radiance, glm::vec3(3.0f, 5.0f, 7.0f)));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Lamps light hits at every level of the light grid, far from the origin too")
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
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
			const float distances[] = { 12.0f, 80.0f, 300.0f, 800.0f };
			std::vector<RenderData::RayQueryInput> rays;
			SceneCamera camera = LookAt(origin, origin + glm::vec3(0.0f, 0.0f, -1.0f));
			for (size_t index = 0; index < std::size(distances); index++)
			{
				// Side by side, each with a lamp 2 m in front of it.
				const float angle = static_cast<float>(index) * 0.5f;
				const glm::vec3 direction(std::sin(angle), 0.0f, -std::cos(angle));
				Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), origin + direction * (distances[index] + 0.5f), "Wall");
				wall.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f, 4.0f, 1.0f);
				wall.GetComponent<TransformComponent>().Rotation = glm::quat(glm::vec3(0.0f, -angle, 0.0f));
				Entity lamp = scene.CreateEntity("Lamp");
				lamp.GetComponent<TransformComponent>().Translation = origin + direction * (distances[index] - 2.0f);
				PointLightComponent& point = lamp.AddComponent<PointLightComponent>();
				point.Intensity = 1000.0f;
				point.Range = 8.0f;
				RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), direction);
				ray.MaxLamps = 4;
				rays.push_back(ray);
			}
			const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, camera, rays);
			for (size_t index = 0; index < std::size(distances); index++)
			{
				CAPTURE(distances[index]);
				REQUIRE(hits[index].IsHit());
				CHECK(hits[index].Distance == doctest::Approx(distances[index]).epsilon(0.001));
				// The grid ends 512 m out. Within, every wall is lit alike.
				if (index == 3)
					CHECK(hits[index].Radiance == glm::vec3(0.0f));
				else
				{
					CHECK(hits[index].Radiance.r > 10.0f);
					CHECK(IsClose(hits[index].Radiance, hits[0].Radiance, 0.01f));
				}
			}
			CHECK(gpu.GetNewErrorCount() == 0);
		}
	}

	TEST_CASE("A lamp behind the face takes no place among the few a hit is lit by")
	{
		// The normal map leans every normal toward a bright lamp under the floor's plane. It lights nothing (GetBumpShare), and the dimmer
		// one above does, also where a hit is lit by one lamp only.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		std::vector<uint8_t> leaning;
		for (uint32_t texel = 0; texel < 4; texel++)
			AppendPixel(leaning, 218, 128, 218, 255);
		MaterialProperties floor;
		floor.Roughness = 0.8f;
		floor.NormalMap = assets.AddTexture(2, 2, leaning, TextureFormat::RGBA8);
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(floor), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(4.0f);
		AddPointLight(scene, glm::vec3(2.0f, -0.2f, 0.0f), glm::vec3(1.0f), 5000.0f, 10.0f);
		AddPointLight(scene, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f), 500.0f, 10.0f);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 eye(0.1f, 1.5f, 0.2f);
		std::vector<RenderData::RayQueryInput> rays;
		for (const uint32_t lamps : { 1u, 2u })
		{
			RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), -eye);
			ray.MaxLamps = lamps;
			rays.push_back(ray);
		}
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, LookAt(eye, glm::vec3(0.0f)), rays);
		REQUIRE(hits[0].IsHit());
		INFO(ToText(hits[0].Radiance), ToText(hits[1].Radiance));
		CHECK(hits[1].Radiance.g > 1.0f);
		CHECK(hits[0].Radiance == hits[1].Radiance);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A hit is lit by the shares its caller asks for, with the shadows it asks for")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		using namespace RenderData;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(12.0f, 15.0f, 18.0f);
		// The sun stands straight above, the lamps low over the places they light: open ones 40 m apart, each with its own setting.
		Entity sun = scene.CreateEntity("Sun");
		sun.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(-90.0f, 0.0f, 0.0f)));
		sun.AddComponent<DirectionalLightComponent>().Intensity = 1000.0f;
		MaterialProperties floorProperties;
		floorProperties.BaseColor = glm::vec4(0.6f, 0.5f, 0.4f, 1.0f);
		floorProperties.Roughness = 0.4f;
		floorProperties.EmissiveColor = glm::vec3(0.1f, 0.2f, 0.3f);
		floorProperties.EmissiveIntensity = 100.0f;
		const AssetHandle floorMaterial = assets.AddMaterial(floorProperties);
		AddMesh(scene, BuiltinAssets::PlaneMesh, floorMaterial, glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(400.0f, 1.0f, 400.0f);
		const auto addLamp = [&](const glm::vec3& position, float intensity)
		{
			Entity lamp = scene.CreateEntity("Lamp");
			lamp.GetComponent<TransformComponent>().Translation = position;
			PointLightComponent& point = lamp.AddComponent<PointLightComponent>();
			point.Intensity = intensity;
			point.Range = 12.0f;
			point.CastShadows = true;
			return lamp;
		};
		const auto addBlocker = [&](const glm::vec3& position, const glm::vec3& scale, AssetHandle material = UUID::Null())
		{
			Entity blocker = AddMesh(scene, BuiltinAssets::CubeMesh, material, position, "Blocker");
			blocker.GetComponent<TransformComponent>().Scale = scale;
			return blocker;
		};
		const glm::vec3 open(0.0f, 0.0f, 0.0f);
		addLamp(open + glm::vec3(3.0f, 2.0f, 0.0f), 4000.0f);
		addLamp(open + glm::vec3(-3.0f, 2.0f, 0.0f), 1000.0f);
		// The same with both lamps' and the sun's light blocked.
		const glm::vec3 blocked(40.0f, 0.0f, 0.0f);
		addLamp(blocked + glm::vec3(3.0f, 2.0f, 0.0f), 4000.0f);
		addLamp(blocked + glm::vec3(-3.0f, 2.0f, 0.0f), 1000.0f);
		addBlocker(blocked + glm::vec3(1.5f, 1.0f, 0.0f), glm::vec3(0.1f, 1.0f, 1.0f));
		addBlocker(blocked + glm::vec3(-1.5f, 1.0f, 0.0f), glm::vec3(0.1f, 1.0f, 1.0f));
		addBlocker(blocked + glm::vec3(0.0f, 6.0f, 0.0f), glm::vec3(1.0f, 0.1f, 1.0f));
		// A lamp in a bulb, whose shell shows it its back alone, and one in a shell of two sides.
		const glm::vec3 bulb(-120.0f, 0.0f, 0.0f);
		const glm::vec3 closed(-160.0f, 0.0f, 0.0f);
		MaterialProperties twoSided;
		twoSided.DoubleSided = true;
		for (const glm::vec3& place : { bulb, closed })
		{
			addLamp(place + glm::vec3(3.0f, 2.0f, 0.0f), 4000.0f);
			addBlocker(place + glm::vec3(3.0f, 2.0f, 0.0f), glm::vec3(0.2f), place == closed ? assets.AddMaterial(twoSided) : UUID::Null());
		}
		// The sun past the edge of a roof 10 m up, 1 cm beside it: a part of its disk, 9 cm wide there, lies behind.
		const glm::vec3 edge(80.0f, 0.0f, 0.0f);
		addBlocker(edge + glm::vec3(5.01f, 10.0f, 0.0f), glm::vec3(10.0f, 0.01f, 10.0f));
		// The sun through a roof cut out at its finest level, and solid in the coarser ones.
		const glm::vec3 leaves(120.0f, 0.0f, 0.0f);
		MaterialProperties cutOut;
		cutOut.BaseColorMap = AddLevelTexture(assets, 64, [](uint32_t level) { return uint8_t(level == 0 ? 0 : 255); });
		cutOut.AlphaMode = MaterialAlphaMode::Mask;
		cutOut.DoubleSided = true;
		Entity roof = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(cutOut), leaves + glm::vec3(0.0f, 10.0f, 0.0f), "Leaves");
		roof.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f, 1.0f, 4.0f);
		// The sun behind what the view hides.
		const glm::vec3 hidden(160.0f, 0.0f, 0.0f);
		Entity hiddenRoof = addBlocker(hidden + glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(2.0f, 0.1f, 2.0f));
		// A panel that shines down on its light surface, which stands in its light's face, and half of it covered at another place.
		const glm::vec3 panel(-40.0f, 0.0f, 0.0f);
		const glm::vec3 halfPanel(-80.0f, 0.0f, 0.0f);
		for (const glm::vec3& place : { panel, halfPanel })
		{
			Entity rect = scene.CreateEntity("Panel light");
			rect.GetComponent<TransformComponent>().Translation = place + glm::vec3(0.0f, 3.0f, 0.0f);
			rect.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(-90.0f, 0.0f, 0.0f)));
			RectLightComponent& light = rect.AddComponent<RectLightComponent>();
			light.Intensity = 500.0f;
			light.Width = 2.0f;
			light.Height = 2.0f;
			light.CastShadows = true;
			Entity surface = addBlocker(place + glm::vec3(0.0f, 2.99f, 0.0f), glm::vec3(2.0f, 0.01f, 2.0f));
			surface.AddComponent<LightSurfaceComponent>();
		}
		addBlocker(halfPanel + glm::vec3(1.0f, 1.5f, 0.0f), glm::vec3(1.9f, 0.05f, 4.0f));

		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const glm::vec3 eye(0.0f, 1.0f, 5.0f);
		const SceneCamera camera = LookAt(eye, glm::vec3(0.0f, 1.0f, 0.0f));
		REQUIRE(renderer.Render(scene, camera));
		RenderScene::Get(scene).SetVisibilityBits(hiddenRoof, ProxyVisibilityBits::EditorHidden);
		SceneRenderOptions options = RayOptions();
		options.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
		// The light sent back up, a little aslant, from the floor at a place.
		const auto makeRay = [&](const glm::vec3& place, uint32_t flags, uint32_t lamps = 0, uint32_t shadowed = 0)
		{
			const glm::vec3 from = place + glm::vec3(0.05f, 0.4f, 0.1f);
			RayQueryInput ray = MakeQuery(from - eye, place - from);
			ray.LightFlags = flags;
			ray.MaxLamps = lamps;
			ray.ShadowedLamps = shadowed;
			return ray;
		};
		const auto shade = [&](const std::vector<RayQueryInput>& rays)
		{
			std::vector<glm::vec3> light;
			for (const RayQueryResult& hit : Trace(gpu, renderer, scene, camera, rays, options))
			{
				REQUIRE(hit.IsHit());
				CHECK(hit.Distance < 0.5f);
				light.push_back(hit.Radiance);
			}
			return light;
		};
		constexpr uint32_t c_Sun = c_HitLightSun;
		constexpr uint32_t c_SunShadowed = c_HitLightSun | c_HitLightSunShadow;

		// Each share alone, and all of them: they add up.
		const std::vector<glm::vec3> shares = shade({ makeRay(open, 0), makeRay(open, c_SunShadowed | c_HitLightSpecular), makeRay(open, c_HitLightSpecular, 4, 4),
			makeRay(open, c_HitLightEmission), makeRay(open, c_HitLightIndirect | c_HitLightSpecular), makeRay(open, c_HitLightAll, 4, 4), makeRay(open, c_SunShadowed),
			makeRay(open, 0, 4, 4), makeRay(open, c_HitLightIndirect) });
		CHECK(shares[0] == glm::vec3(0.0f));
		for (size_t share = 1; share < shares.size(); share++)
			CHECK(shares[share].r > 0.0f);
		CHECK(IsClose(shares[3], glm::vec3(10.0f, 20.0f, 30.0f)));
		INFO(ToText(shares[1]), ToText(shares[2]), ToText(shares[3]), ToText(shares[4]), ToText(shares[5]));
		CHECK(IsClose(shares[1] + shares[2] + shares[3] + shares[4], shares[5]));
		// Without highlights the diffuse part is left: less (but for a constant ambient, which has none), and in the surface's color.
		for (const auto& [diffuse, whole] : { std::pair { size_t(6), size_t(1) }, std::pair { size_t(7), size_t(2) }, std::pair { size_t(8), size_t(4) } })
		{
			CHECK(shares[diffuse].r <= shares[whole].r);
			CHECK((shares[diffuse].r < shares[whole].r || diffuse == 8));
			const glm::vec3 albedo(floorProperties.BaseColor);
			const glm::vec3 light = diffuse == 8 ? sky.AmbientColor : glm::vec3(1.0f);
			CHECK(shares[diffuse].g / shares[diffuse].r == doctest::Approx(albedo.g * light.g / (albedo.r * light.r)).epsilon(0.01));
		}

		// The strongest lamps first, and their shadows.
		const std::vector<glm::vec3> lamps = shade({ makeRay(open, 0, 1, 0), makeRay(open, 0, 2, 0), makeRay(blocked, 0, 2, 0), makeRay(blocked, 0, 2, 1), makeRay(blocked, 0, 2, 2),
			makeRay(blocked, 0, 1, 0), makeRay(bulb, 0, 1, 1), makeRay(closed, 0, 1, 0), makeRay(closed, 0, 1, 1) });
		CHECK(IsClose(lamps[0] * 1.25f, lamps[1], 0.01f));
		CHECK(IsClose(lamps[2], lamps[1], 0.01f));
		CHECK(IsClose(lamps[5], lamps[0], 0.01f));
		CHECK(IsClose(lamps[3], lamps[1] - lamps[0], 0.01f)); // The strongest is blocked, the other shines through its blocker
		CHECK(lamps[4] == glm::vec3(0.0f));
		CHECK(IsClose(lamps[6], lamps[0], 0.01f));
		CHECK(IsClose(lamps[7], lamps[0], 0.01f));
		CHECK(lamps[8] == glm::vec3(0.0f));

		// The sun: with and without its shadow, by four points of its disk's rim, through what is cut out, and behind what is hidden.
		std::vector<RayQueryInput> rays = { makeRay(blocked, c_Sun), makeRay(blocked, c_SunShadowed), makeRay(edge, c_SunShadowed) };
		for (const glm::vec2& sample : { glm::vec2(1.0f, 0.0f), glm::vec2(-1.0f, 0.0f), glm::vec2(0.0f, 1.0f), glm::vec2(0.0f, -1.0f) })
		{
			rays.push_back(makeRay(edge, c_SunShadowed));
			rays.back().SunSample = sample;
		}
		const size_t throughLeaves = rays.size();
		for (uint32_t variant = 0; variant < 4; variant++)
		{
			rays.push_back(makeRay(leaves, c_SunShadowed));
			rays.back().ShadowFlags = variant == 1 ? c_RayQueryForceOpaque : 0u;
			rays.back().ShadowCandidates = variant == 2 ? 0u : 4u;
			rays.back().ShadowSpread = variant == 3 ? 0.1f : 0.0f; // A meter wide at the roof
		}
		rays.push_back(makeRay(hidden, c_SunShadowed));
		rays.push_back(makeRay(hidden, c_SunShadowed));
		rays.back().ShadowMask = c_RayWorldShadow;
		const std::vector<glm::vec3> suns = shade(rays);
		CHECK(IsClose(suns[0], shares[6], 0.01f));
		CHECK(suns[1] == glm::vec3(0.0f));
		CHECK(suns[2].r > 0.0f);
		size_t covered = 0;
		for (size_t sample = 3; sample < throughLeaves; sample++)
			covered += suns[sample] == glm::vec3(0.0f) ? 1 : 0;
		CHECK(covered == 1);
		CHECK(suns[throughLeaves].r > 0.0f);
		CHECK(suns[throughLeaves + 1] == glm::vec3(0.0f));
		CHECK(suns[throughLeaves + 2] == glm::vec3(0.0f));
		CHECK(suns[throughLeaves + 3] == glm::vec3(0.0f));
		CHECK(suns[throughLeaves + 4].r > 0.0f);
		CHECK(suns[throughLeaves + 5] == glm::vec3(0.0f));

		// A panel's own light surface stops none of its light, whichever rays ask; what covers a half stops the points behind it.
		rays = { makeRay(panel, 0, 1, 0), makeRay(panel, 0, 1, 1), makeRay(panel, 0, 1, 1) };
		rays.back().ShadowMask = c_RayWorldShadow;
		for (const glm::vec2& sample : { glm::vec2(0.9f, 0.0f), glm::vec2(-0.9f, 0.0f), glm::vec2(0.0f, 0.9f), glm::vec2(0.0f, -0.9f) })
		{
			rays.push_back(makeRay(halfPanel, 0, 1, 1));
			rays.back().LampSample = sample;
		}
		const std::vector<glm::vec3> panels = shade(rays);
		CHECK(panels[0].r > 0.0f);
		CHECK(panels[1] == panels[0]);
		CHECK(panels[2] == panels[0]);
		covered = 0;
		for (size_t sample = 3; sample < panels.size(); sample++)
			covered += panels[sample] == glm::vec3(0.0f) ? 1 : 0;
		CHECK(covered == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What a surface lets through it does not scatter back")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(10.0f);
		Entity sun = scene.CreateEntity("Sun");
		sun.AddComponent<DirectionalLightComponent>().Intensity = 1000.0f; // Along -Z, onto the quads
		std::vector<RenderData::RayQueryInput> rays;
		for (uint32_t kind = 0; kind < 3; kind++)
		{
			MaterialProperties glass;
			glass.Transmission = static_cast<float>(kind) * 0.5f;
			AddMesh(scene, BuiltinAssets::QuadMesh, assets.AddMaterial(glass), glm::vec3(static_cast<float>(kind) * 2.0f, 0.0f, -5.0f), "Quad");
			RenderData::RayQueryInput ray = MakeQuery(glm::vec3(static_cast<float>(kind) * 2.0f + 0.1f, 0.1f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f),
				RenderData::c_RaySolid | RenderData::c_RayTransparent);
			ray.LightFlags = RenderData::c_HitLightSun | RenderData::c_HitLightIndirect;
			rays.push_back(ray);
		}
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_RayImageSize, c_RayImageSize);
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f)), rays);
		for (const RenderData::RayQueryResult& hit : hits)
			REQUIRE(hit.IsHit());
		CHECK(hits[0].Radiance.r > 1.0f);
		CHECK(IsClose(hits[1].Radiance, hits[0].Radiance * 0.5f));
		CHECK(hits[2].Radiance.r < 1e-3f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
