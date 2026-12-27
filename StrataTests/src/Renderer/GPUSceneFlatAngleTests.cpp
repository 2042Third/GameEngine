#include "Renderer/PathTracingTestUtils.h"
#include "Strata/Renderer/RendererComponents.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <vector>

// A ground seen at a flat angle reflects what lies over it and nothing from under it: the bumps its normal map turns from the viewer
// (Include/PBR.slang's GetReflectingNormal), and the wide lobe of a rough surface (GetImageLobe), in the frame and in the path-traced picture.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_GroundViewSize = 48;
	constexpr float c_Elevations[] = { 4.0f, 12.0f, 30.0f };

	struct Surface
	{
		const char* Name;
		MaterialProperties Material;
	};

	MaterialProperties MakeMetal(float roughness)
	{
		MaterialProperties metal;
		metal.BaseColor = glm::vec4(1.0f);
		metal.Metallic = 1.0f;
		metal.Roughness = roughness;
		return metal;
	}

	MaterialProperties MakeDark(float brightness, float roughness)
	{
		MaterialProperties dark;
		dark.BaseColor = glm::vec4(glm::vec3(brightness), 1.0f);
		dark.Roughness = roughness;
		return dark;
	}

	MaterialProperties WithBumps(SceneTestAssets& assets, MaterialProperties material)
	{
		material.NormalMap = assets.AddBumpyNormalMap(32);
		material.UVTiling = glm::vec2(16.0f);
		return material;
	}

	MaterialProperties MakeCoated(AssetHandle coatNormals)
	{
		MaterialProperties coated = MakeDark(0.02f, 0.55f);
		coated.Clearcoat = 1.0f;
		coated.ClearcoatRoughness = 0.3f;
		coated.ClearcoatNormalMap = coatNormals;
		coated.UVTiling = glm::vec2(16.0f);
		return coated;
	}

	// The ground alone under a sky, `elevation` degrees under the camera; it fills the picture.
	struct GroundView
	{
		Scene Contents;
		SceneCamera Camera;

		GroundView(SceneTestAssets& assets, const MaterialProperties& material, AssetHandle sky, float elevation)
		{
			AddNeutralPostProcess(Contents);
			Entity ground = AddMesh(Contents, BuiltinAssets::CubeMesh, assets.AddMaterial(material), glm::vec3(0.0f, -0.5f, 0.0f), "Ground");
			ground.GetComponent<TransformComponent>().Scale = glm::vec3(8.0f, 1.0f, 8.0f);
			ground.MarkModified<TransformComponent>();
			Contents.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = sky;
			const float radians = glm::radians(elevation);
			Camera = LookAt(glm::vec3(0.0f, std::sin(radians), std::cos(radians)) * 2.5f, glm::vec3(0.0f), 1.0f, 3.0f);
		}
	};

	std::vector<glm::vec3> DrawGround(GPUContext& gpu, SceneRenderer& renderer, GroundView& view)
	{
		renderer.SetViewportSize(c_GroundViewSize * 8, c_GroundViewSize * 8);
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(view.Contents, view.Camera));
			return renderer.GetStats().EnvironmentLighting && renderer.GetStats().EnvironmentUpdates == 0;
		}));
		return DrawPicture(gpu, renderer, view.Contents, view.Camera);
	}

	double GetMean(const std::vector<glm::vec3>& picture)
	{
		double sum = 0.0;
		for (const glm::vec3& pixel : picture)
			sum += pixel.g;
		return sum / static_cast<double>(picture.size());
	}

	double TraceMean(GPUContext& gpu, SceneRenderer& renderer, GroundView& view)
	{
		renderer.SetViewportSize(c_GroundViewSize, c_GroundViewSize);
		return GetMean(TracePicture(gpu, renderer, view.Contents, view.Camera, PathOptions(256)));
	}

}

TEST_SUITE("GPU.SceneRenderer.Lighting")
{
	TEST_CASE("A bumpy ground at a flat angle has no dark pits under an even sky")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle sky = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Sky");
		const Surface surfaces[] = { { "metal", WithBumps(assets, MakeMetal(0.3f)) }, { "asphalt", WithBumps(assets, MakeDark(0.02f, 0.55f)) },
			{ "coated", MakeCoated(assets.AddBumpyNormalMap(32)) } };
		for (const Surface& surface : surfaces)
		{
			for (const float elevation : c_Elevations)
			{
				CAPTURE(surface.Name);
				CAPTURE(elevation);
				GroundView view(assets, surface.Material, sky, elevation);
				SceneRenderer renderer(ExactSpecification());
				const std::vector<glm::vec3> picture = DrawGround(gpu, renderer, view);
				const double mean = GetMean(picture);
				const auto pits = std::count_if(picture.begin(), picture.end(), [mean](const glm::vec3& pixel) { return pixel.g < 0.3 * mean; });
				const double share = static_cast<double>(pits) / static_cast<double>(picture.size());
				MESSAGE(fmt::format("{} at {} degrees: {:.4f}, {:.2f}% dark", surface.Name, elevation, mean, share * 100.0));
				CHECK(share < 0.001);
				gpu.ReleaseFinished();
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A ground at a flat angle does not reflect what lies under it, however rough")
	{
		// Nothing of the sky's lower half can reach a level ground: black or as bright as the upper half, it changes nothing. The cubes image light is
		// read from are blurred across the horizon: at a roughness of 0.55 and 4 degrees 43% of what the mirror direction holds lies under it.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle even = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Even");
		const AssetHandle upper = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(0.0f)), "Upper");
		const Surface surfaces[] = { { "black, 0.3", MakeDark(0.0f, 0.3f) }, { "black, 0.55", MakeDark(0.0f, 0.55f) }, { "black, 0.8", MakeDark(0.0f, 0.8f) },
			{ "metal, 0.55", MakeMetal(0.55f) }, { "coated", MakeCoated(UUID::Null()) }, { "bumpy metal", WithBumps(assets, MakeMetal(0.3f)) } };
		for (const Surface& surface : surfaces)
		{
			for (const float elevation : c_Elevations)
			{
				CAPTURE(surface.Name);
				CAPTURE(elevation);
				const auto draw = [&](AssetHandle sky, bool cut)
				{
					GroundView view(assets, surface.Material, sky, elevation);
					SceneRendererSpecification specification = ExactSpecification();
					specification.HorizonCut = cut;
					SceneRenderer renderer(specification);
					const double mean = GetMean(DrawGround(gpu, renderer, view));
					gpu.ReleaseFinished();
					return mean;
				};
				const double whole = draw(even, true);
				const double share = draw(upper, true) / whole;
				const double uncut = draw(upper, false) / whole;
				MESSAGE(fmt::format("{} at {} degrees: {:.3f} of an even sky's light, {:.3f} without the cut", surface.Name, elevation, share, uncut));
				CHECK(share > 0.85);
				CHECK(share < 1.01);
				CHECK(uncut < share);
				// Even light reads the same whatever the direction and the level.
				CHECK(draw(even, false) == doctest::Approx(whole).epsilon(0.002));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A ground at a flat angle is as bright as the path-traced one")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const AssetHandle even = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Even");
		const AssetHandle upper = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(0.0f)), "Upper");
		struct Case
		{
			Surface Ground;
			AssetHandle Sky;
			float Apart[std::size(c_Elevations)]; // How far the frame may be from the traced picture at each elevation
		};
		// Bumps: their lobe is held over the face, while the traced one loses what it sends into the ground; at 30 degrees that is more of it, and the
		// frame is that much brighter.
		const Case cases[] = {
			{ { "bumpy metal, even sky", WithBumps(assets, MakeMetal(0.3f)) }, even, { 0.06f, 0.06f, 0.15f } },
			{ { "bumpy asphalt, even sky", WithBumps(assets, MakeDark(0.02f, 0.55f)) }, even, { 0.06f, 0.06f, 0.15f } },
			{ { "black, 0.3, sky over black", MakeDark(0.0f, 0.3f) }, upper, { 0.04f, 0.04f, 0.04f } },
			{ { "black, 0.55, sky over black", MakeDark(0.0f, 0.55f) }, upper, { 0.08f, 0.08f, 0.08f } },
			{ { "black, 0.8, sky over black", MakeDark(0.0f, 0.8f) }, upper, { 0.15f, 0.15f, 0.15f } },
			{ { "metal, 0.55, sky over black", MakeMetal(0.55f) }, upper, { 0.1f, 0.1f, 0.1f } },
			{ { "bumpy asphalt, sky over black", WithBumps(assets, MakeDark(0.02f, 0.55f)) }, upper, { 0.15f, 0.15f, 0.15f } }
		};
		SceneRenderer renderer(ExactSpecification()); // One for all: a software driver compiles the path tracer for each
		for (const Case& tested : cases)
		{
			for (size_t index = 0; index < std::size(c_Elevations); index++)
			{
				CAPTURE(tested.Ground.Name);
				CAPTURE(c_Elevations[index]);
				GroundView view(assets, tested.Ground.Material, tested.Sky, c_Elevations[index]);
				const double drawn = GetMean(DrawGround(gpu, renderer, view));
				const double traced = TraceMean(gpu, renderer, view);
				MESSAGE(fmt::format("{} at {} degrees: {:.4f}, traced {:.4f} ({:+.1f}%)", tested.Ground.Name, c_Elevations[index], drawn, traced, (drawn / traced - 1.0) * 100.0));
				CHECK(std::abs(drawn / traced - 1.0) < tested.Apart[index]);
				gpu.ReleaseFinished();
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
