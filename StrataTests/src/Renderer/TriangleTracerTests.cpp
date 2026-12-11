#include <doctest/doctest.h>

#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Core/UUID.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"

#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// Builds the tracer, which must fail with a reason that holds `expected`.
	void CheckRefuses(Scene& scene, const std::string& expected)
	{
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		INFO(error);
		CHECK_FALSE(tracer.has_value());
		CHECK(error.find(expected) != std::string::npos);
	}

	Entity AddCube(Scene& scene, const std::string& name)
	{
		Entity entity = scene.CreateEntity(name);
		entity.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		return entity;
	}

}

// The triangle tracer (Renderer/TriangleTracer.h) refuses what it does not model before it loads a mesh, so these need no device;
// its material refusals load meshes and are GPU.SceneRenderer.GlobalIlluminationReference's.
TEST_SUITE("Renderer.TriangleTracer")
{
	TEST_CASE("The triangle tracer refuses lights, skins and skies it does not model, naming them")
	{
		SceneTestAssets assets;
		{
			Scene scene;
			scene.CreateEntity("Lamp").AddComponent<PointLightComponent>();
			CheckRefuses(scene, "'Lamp' is a point light");
		}
		{
			Scene scene;
			scene.CreateEntity("Torch").AddComponent<SpotLightComponent>();
			CheckRefuses(scene, "'Torch' is a spot light");
		}
		{
			Scene scene;
			scene.CreateEntity("Panel").AddComponent<RectLightComponent>();
			CheckRefuses(scene, "'Panel' is a rect light");
		}
		{
			Scene scene;
			AddCube(scene, "Knight").AddComponent<SkinComponent>();
			CheckRefuses(scene, "'Knight' is skinned");
		}
		{
			Scene scene;
			AddCube(scene, "Ghost").GetComponent<MeshRendererComponent>().CastShadows = false;
			CheckRefuses(scene, "'Ghost' casts no shadow");
		}
		{
			Scene scene;
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Atmosphere;
			CheckRefuses(scene, "the atmosphere");
		}
		{
			Scene scene;
			SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.Source = SkyLightSource::Procedural;
			sky.SunIntensity = 1.0f;
			CheckRefuses(scene, "sun disk");
		}
		{
			Scene scene;
			SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.Source = SkyLightSource::EnvironmentMap;
			sky.EnvironmentMap = AssetHandle();
			CheckRefuses(scene, "environment map");
		}
	}

	TEST_CASE("The triangle tracer passes over inactive lights")
	{
		// An inactive local light lights nothing, so the tracer does not refuse it: with nothing else it fails for the scene's
		// lack of triangles.
		SceneTestAssets assets;
		Scene scene;
		Entity lamp = scene.CreateEntity("Lamp");
		lamp.AddComponent<PointLightComponent>();
		lamp.AddComponent<InactiveComponent>();
		CheckRefuses(scene, "no triangles");
	}
}
