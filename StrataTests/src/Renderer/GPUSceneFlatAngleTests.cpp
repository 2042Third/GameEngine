#include "Renderer/PathTracingTestUtils.h"
#include "Strata/Renderer/RendererComponents.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// A bumpy ground seen at a flat angle: normals its map turns from the viewer still reflect what lies over the ground
// (Include/PBR.slang's GetReflectingNormal), in the frame and in the path-traced picture.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_GroundViewSize = 48;

	void AddGround(Scene& scene, SceneTestAssets& assets, const MaterialProperties& material)
	{
		AddNeutralPostProcess(scene);
		Entity ground = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(material), glm::vec3(0.0f, -0.5f, 0.0f), "Ground");
		ground.GetComponent<TransformComponent>().Scale = glm::vec3(8.0f, 1.0f, 8.0f);
		ground.MarkModified<TransformComponent>();
	}

	// `elevation` degrees over the ground, which fills the picture.
	SceneCamera GetFlatCamera(float elevation)
	{
		const float radians = glm::radians(elevation);
		return LookAt(glm::vec3(0.0f, std::sin(radians), std::cos(radians)) * 2.5f, glm::vec3(0.0f), 1.0f, 3.0f);
	}

}

TEST_SUITE("GPU.SceneRenderer.Lighting")
{
	TEST_CASE("A bumpy ground at a flat angle has no dark pits under an even sky, and is as bright as the path-traced one")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle sky = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Sky");
		struct Surface
		{
			const char* Name;
			MaterialProperties Material;
			bool Traced; // The path tracer has no clear coat
		};
		std::vector<Surface> surfaces;
		MaterialProperties metal;
		metal.BaseColor = glm::vec4(1.0f);
		metal.Metallic = 1.0f;
		metal.Roughness = 0.3f;
		metal.NormalMap = assets.AddBumpyNormalMap(32);
		metal.UVTiling = glm::vec2(16.0f);
		surfaces.push_back({ "metal", metal, true });
		MaterialProperties asphalt = metal;
		asphalt.BaseColor = glm::vec4(0.02f, 0.02f, 0.02f, 1.0f);
		asphalt.Metallic = 0.0f;
		asphalt.Roughness = 0.55f;
		surfaces.push_back({ "asphalt", asphalt, true });
		MaterialProperties coated = asphalt;
		coated.NormalMap = AssetHandle(0);
		coated.Clearcoat = 1.0f;
		coated.ClearcoatRoughness = 0.3f;
		coated.ClearcoatNormalMap = metal.NormalMap;
		surfaces.push_back({ "coated", coated, false });
		for (const Surface& surface : surfaces)
		{
			for (const float elevation : { 4.0f, 12.0f, 30.0f })
			{
				CAPTURE(surface.Name);
				CAPTURE(elevation);
				Scene scene;
				AddGround(scene, assets, surface.Material);
				scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = sky;
				const SceneCamera camera = GetFlatCamera(elevation);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_GroundViewSize * 8, c_GroundViewSize * 8);
				REQUIRE(RunFramesUntil(gpu, [&]()
				{
					REQUIRE(renderer.Render(scene, camera));
					return renderer.GetStats().EnvironmentLighting && renderer.GetStats().EnvironmentUpdates == 0;
				}));
				const std::vector<glm::vec3> picture = DrawPicture(gpu, renderer, scene, camera);
				double mean = 0.0;
				for (const glm::vec3& pixel : picture)
					mean += pixel.g / static_cast<double>(picture.size());
				const auto pits = std::count_if(picture.begin(), picture.end(), [mean](const glm::vec3& pixel) { return pixel.g < 0.3 * mean; });
				const double share = static_cast<double>(pits) / static_cast<double>(picture.size());
				double traced = 0.0;
				if (surface.Traced && HasRayQueries(gpu))
				{
					renderer.SetViewportSize(c_GroundViewSize, c_GroundViewSize);
					for (const glm::vec3& pixel : TracePicture(gpu, renderer, scene, camera, PathOptions(256)))
						traced += pixel.g / static_cast<double>(c_GroundViewSize * c_GroundViewSize);
				}
				MESSAGE(fmt::format("{} at {} degrees: {:.4f}, traced {:.4f}, {:.2f}% dark", surface.Name, elevation, mean, traced, share * 100.0));
				CHECK(share < 0.001);
				if (traced > 0.0)
					CHECK(std::abs(mean / traced - 1.0) < 0.15); // The traced lobe loses what it sends into the ground
				gpu.ReleaseFinished();
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
