#include <doctest/doctest.h>

#include "Scene/SceneTestUtils.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/ComponentAccess.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/SceneSerializer.h"
#include "Strata/Scene/UnknownComponents.h"
#include "Strata/Scripting/ScriptingComponents.h"
#include "TestHelpers.h"

#if ST_WITH_PHYSICS
	#include "Strata/Physics/PhysicsComponents.h"
#endif
#if ST_WITH_AUDIO
	#include "Strata/Audio/AudioComponents.h"
#endif

#include <algorithm>

using namespace Strata;

namespace
{
	// Builds a scene that uses every serializable component with non-default values.
	Ref<Scene> CreateFullScene()
	{
		Ref<Scene> scene = CreateRef<Scene>("Full");
		scene->GetSettings().Gravity = { 0.0f, -20.0f, 1.0f };
		scene->GetSettings().FixedTimestep = 1.0f / 120.0f;
		scene->GetSettings().PhysicsCapacity = { 4096, 16384 };

		Entity root = scene->CreateEntity("Root");
		root.GetTransform().Translation = { 1.5f, -2.0f, 3.25f };
		root.GetTransform().Rotation = Math::EulerDegreesToQuat({ 10.0f, 20.0f, 30.0f });
		root.GetTransform().Scale = { 2.0f, 2.0f, 2.0f };
		root.AddComponent<TagComponent>("Player");

		Entity camera = scene->CreateChildEntity(root, "Camera");
		CameraComponent& cameraComponent = camera.AddComponent<CameraComponent>();
		cameraComponent.Projection = ProjectionType::Orthographic;
		cameraComponent.OrthographicSize = 25.0f;
		cameraComponent.ClearColor = { 0.1f, 0.2f, 0.3f, 1.0f };

		Entity mesh = scene->CreateChildEntity(root, "Mesh");
		mesh.AddComponent<MeshRendererComponent>(UUID(11), UUID(12), false, false);
#if ST_WITH_PHYSICS
		mesh.AddComponent<RigidBodyComponent>().Type = RigidBodyType::Kinematic;
		mesh.AddComponent<BoxColliderComponent>().HalfExtents = { 1.0f, 2.0f, 3.0f };
		mesh.AddComponent<SphereColliderComponent>().Radius = 2.0f;
		mesh.AddComponent<CapsuleColliderComponent>().HalfHeight = 1.5f;
		mesh.AddComponent<MeshColliderComponent>().Convex = false;
#endif
		mesh.SetActive(false);

		Entity lights = scene->CreateEntity("Lights");
		DirectionalLightComponent& sun = lights.AddComponent<DirectionalLightComponent>();
		sun.Intensity = 5.0f;
		sun.CascadeBlend = 0.3f;
		sun.ContactShadowLength = 0.75f;
		sun.CascadeDistribution = 0.6f;
		PointLightComponent& lamp = lights.AddComponent<PointLightComponent>();
		lamp.Range = 42.0f;
		lamp.CastShadows = true;
		lamp.ShadowBias = 2.5f;
		lamp.ShadowNormalBias = 0.75f;
		lamp.ShadowFilterRadius = 4.0f;
		SpotLightComponent& spot = lights.AddComponent<SpotLightComponent>();
		spot.OuterConeAngle = 45.0f;
		spot.CastShadows = true;
		spot.ShadowFilterRadius = 0.5f;
		lights.AddComponent<SkyLightComponent>().EnvironmentMap = UUID(99);
		HeightFogComponent& fog = lights.AddComponent<HeightFogComponent>();
		fog.Density = 0.05f;
		fog.HeightFalloff = 0.4f;
		fog.BaseHeight = -3.0f;
		fog.StartDistance = 12.0f;
		fog.MaxOpacity = 0.8f;
		fog.Color = glm::vec3(0.5f, 0.4f, 0.3f);
		fog.ColorFromSky = false;
		fog.SunScattering = 0.25f;
		ReflectionProbeComponent& probe = lights.AddComponent<ReflectionProbeComponent>();
		probe.Capture = UUID(98);
		probe.Extents = glm::vec3(3.0f, 4.0f, 6.0f);
		probe.BlendDistance = 0.5f;
		probe.BoxProjection = false;
		probe.Intensity = 1.5f;
		probe.Priority = -3;
		probe.Room = true;
		DecalComponent& decal = lights.AddComponent<DecalComponent>();
		decal.Material = UUID(97);
		decal.Size = glm::vec3(2.0f, 0.25f, 3.0f);
		decal.Opacity = 0.5f;
		decal.NormalFade = 30.0f;
		decal.EdgeFade = 0.4f;
		decal.AffectsColor = false;
		decal.AffectsNormal = false;
		decal.AffectsSurface = false;
		decal.AffectsEmission = false;
		decal.SortOrder = -7;
		decal.FadeStart = 15.0f;
		decal.FadeEnd = 25.0f;
		PlanarReflectionComponent& mirror = lights.AddComponent<PlanarReflectionComponent>();
		mirror.Size = glm::vec2(3.0f, 1.5f);
		mirror.Thickness = 0.1f;
		mirror.BlendDistance = 0.0f;
		mirror.Resolution = 1.5f;
		mirror.MaxRoughness = 0.25f;
		mirror.Distortion = 2.0f;
		mirror.MaxDistance = 30.0f;
		mirror.DrawEffects = false;
		mirror.Priority = -4;
		PostProcessComponent& postProcess = lights.AddComponent<PostProcessComponent>();
		postProcess.Tonemapper = TonemapOperator::AgX;
		postProcess.Exposure = 1.5f;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;

		Entity ui = scene->CreateEntity("UI");
		TextComponent& text = ui.AddComponent<TextComponent>();
		text.Text = "Score: 0\nLine two \xE2\x9C\x93";
		text.Alignment = TextAlignment::Right;
#if ST_WITH_AUDIO
		ui.AddComponent<AudioSourceComponent>().Loop = true;
		ui.AddComponent<AudioListenerComponent>();
#endif
		ui.AddComponent<PrefabInstanceComponent>(UUID(7), UUID(8));

		ScriptComponent& scripts = ui.AddComponent<ScriptComponent>();
		ScriptEntry& script = scripts.Scripts.emplace_back();
		script.ClassName = "ScoreCounter";
		script.Fields.push_back({ "Points", PropertyType::Int, int32_t(42) });
		script.Fields.push_back({ "Speed", PropertyType::Float, 2.5f });
		script.Fields.push_back({ "Name", PropertyType::String, std::string("hello") });
		script.Fields.push_back({ "Target", PropertyType::Entity, root.GetUUID() });
		script.Fields.push_back({ "Tint", PropertyType::Color4, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f) });
		return scene;
	}

	// Components of a module this build lacks: nested objects, arrays, numbers, strings and null must survive verbatim.
	const nlohmann::json c_Vehicle = { { "Wheels", 4 }, { "Engine", { { "Power", 310.5 }, { "Kind", "V8" } } }, { "Gears", { 1, 2, 3 } }, { "Owner", nullptr } };
	const nlohmann::json c_Trailer = { { "Wheels", 2 }, { "Hitch", { { "Height", 0.45 } } } };
	const nlohmann::json c_Turret = { { "Yaw", -12.5 }, { "Ammo", { "Shell", "Flare" } } };
	const nlohmann::json c_Tire = { { "Pressure", 2.2 } };

	// Truck (Vehicle, Turret) with a child Wheel (Tire), Car (Vehicle) and Plain (only registered components).
	nlohmann::json CreateGarageDocument()
	{
		return {
			{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
			{ "Scene", {
				{ "Name", "Garage" },
				{ "Entities", {
					{ { "ID", "00000000000000AB" }, { "Components", {
						{ "Name", { { "Name", "Truck" } } },
						{ "Transform", { { "Translation", { 1, 2, 3 } } } },
						{ "Vehicle", c_Vehicle },
						{ "Turret", c_Turret }
					} } },
					{ { "ID", "00000000000000AC" }, { "Parent", "00000000000000AB" }, { "Components", {
						{ "Name", { { "Name", "Wheel" } } },
						{ "Tire", c_Tire }
					} } },
					{ { "ID", "00000000000000AD" }, { "Components", { { "Name", { { "Name", "Car" } } }, { "Vehicle", c_Trailer } } } },
					{ { "ID", "00000000000000AE" }, { "Components", { { "Name", { { "Name", "Plain" } } } } } }
				} }
			} }
		};
	}

	// The serialized components of the entity named `name` in a scene or snapshot document's entity list.
	nlohmann::json FindComponents(const nlohmann::json& entities, std::string_view name)
	{
		for (const nlohmann::json& entity : entities)
		{
			if (entity["Components"].contains("Name") && entity["Components"]["Name"]["Name"] == name)
				return entity["Components"];
		}
		return nullptr;
	}

	size_t CountWarnings(const std::vector<std::string>& warnings, std::string_view text)
	{
		return static_cast<size_t>(std::count_if(warnings.begin(), warnings.end(), [&](const std::string& warning) { return warning.find(text) != std::string::npos; }));
	}
}

TEST_SUITE("Scene.Serialization")
{
#if ST_TESTS_HAVE_EVERY_MODULE
	TEST_CASE("Committed scenes load with every component registered and without warnings, and save back the same")
	{
		// Every module's components are registered in this build, wherever they are declared: none of these scenes keeps one
		// as unknown (the components moved into their modules without changing their names or what files hold).
		const std::filesystem::path scenes = FileSystem::FromUTF8(STRATA_FEATURE_TEST_DIR) / "Assets" / "Scenes";
		Tests::CheckSceneFileLoadsCleanly(scenes / "Feature.stscene");
		Tests::CheckSceneFileLoadsCleanly(scenes / "FeatureSub.stscene");
		// Every scene of every sample the index lists (world cells included). The files are only read, never opened as a
		// project, so the samples' directories stay as committed.
		const std::filesystem::path samples = FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Samples";
		const std::optional<std::string> index = FileSystem::ReadText(samples / "Samples.json");
		REQUIRE(index);
		const nlohmann::json samplesIndex = nlohmann::json::parse(*index);
		size_t checked = 0;
		for (const nlohmann::json& sample : samplesIndex["Samples"])
		{
			const std::filesystem::path assets = samples / FileSystem::FromUTF8(sample["Directory"].get<std::string>()) / "Assets";
			std::error_code error;
			for (std::filesystem::recursive_directory_iterator it(assets, error), end; !error && it != end; it.increment(error))
			{
				if (it->is_regular_file(error) && it->path().extension() == ".stscene")
				{
					Tests::CheckSceneFileLoadsCleanly(it->path());
					checked++;
				}
			}
		}
		CHECK(checked >= 2);
	}
#endif

	TEST_CASE("Scenes round trip through JSON without changes")
	{
		Ref<Scene> original = CreateFullScene();
		const nlohmann::json first = SceneSerializer::Serialize(*original);

		Scene loaded;
		std::string error;
		std::vector<std::string> warnings;
		REQUIRE_MESSAGE(SceneSerializer::Deserialize(loaded, first, &error, &warnings), error);
		CHECK(warnings.empty());

		const nlohmann::json second = SceneSerializer::Serialize(loaded);
		CHECK(first == second);

		CHECK(loaded.GetName() == "Full");
		CHECK(loaded.GetSettings().Gravity == glm::vec3(0.0f, -20.0f, 1.0f));
		CHECK(loaded.GetSettings().PhysicsCapacity == PhysicsCapacitySettings { 4096, 16384 });
		CHECK(loaded.GetEntityCount() == original->GetEntityCount());

		Entity root = loaded.FindEntityByName("Root");
		REQUIRE(root.IsValid());
		CHECK(root.GetChildren().size() == 2);
		CHECK(root.GetChildren()[0].GetName() == "Camera");
		CHECK(Math::IsNearlyEqual(root.GetTransform().Rotation, Math::EulerDegreesToQuat({ 10.0f, 20.0f, 30.0f })));

		Entity mesh = loaded.FindEntityByName("Mesh");
		CHECK_FALSE(mesh.IsActive());
		CHECK(mesh.GetComponent<MeshRendererComponent>().Material == UUID(12));
		CHECK_FALSE(mesh.GetComponent<MeshRendererComponent>().ReceiveDecals);
#if ST_WITH_PHYSICS
		CHECK(mesh.GetComponent<RigidBodyComponent>().Type == RigidBodyType::Kinematic);
#endif

		CHECK(loaded.FindEntityByName("Lights").GetComponent<PostProcessComponent>().AntiAliasingMethod == AntiAliasingMode::TAA);
		CHECK(loaded.FindEntityByName("Lights").GetComponent<DirectionalLightComponent>().CascadeBlend == doctest::Approx(0.3f));
		CHECK(loaded.FindEntityByName("Lights").GetComponent<DirectionalLightComponent>().ContactShadowLength == doctest::Approx(0.75f));
		CHECK(loaded.FindEntityByName("Lights").GetComponent<DirectionalLightComponent>().CascadeDistribution == doctest::Approx(0.6f));
		const PointLightComponent& lamp = loaded.FindEntityByName("Lights").GetComponent<PointLightComponent>();
		CHECK(lamp.CastShadows);
		CHECK(lamp.ShadowBias == doctest::Approx(2.5f));
		CHECK(lamp.ShadowNormalBias == doctest::Approx(0.75f));
		CHECK(lamp.ShadowFilterRadius == doctest::Approx(4.0f));
		const SpotLightComponent& spot = loaded.FindEntityByName("Lights").GetComponent<SpotLightComponent>();
		CHECK(spot.CastShadows);
		CHECK(spot.ShadowFilterRadius == doctest::Approx(0.5f));
		const HeightFogComponent& fog = loaded.FindEntityByName("Lights").GetComponent<HeightFogComponent>();
		CHECK(fog.Density == doctest::Approx(0.05f));
		CHECK(fog.HeightFalloff == doctest::Approx(0.4f));
		CHECK(fog.BaseHeight == doctest::Approx(-3.0f));
		CHECK(fog.StartDistance == doctest::Approx(12.0f));
		CHECK(fog.MaxOpacity == doctest::Approx(0.8f));
		CHECK(fog.Color == glm::vec3(0.5f, 0.4f, 0.3f));
		CHECK_FALSE(fog.ColorFromSky);
		CHECK(fog.SunScattering == doctest::Approx(0.25f));
		const ReflectionProbeComponent& probe = loaded.FindEntityByName("Lights").GetComponent<ReflectionProbeComponent>();
		CHECK(probe.Capture == UUID(98));
		CHECK(probe.Extents == glm::vec3(3.0f, 4.0f, 6.0f));
		CHECK(probe.BlendDistance == doctest::Approx(0.5f));
		CHECK_FALSE(probe.BoxProjection);
		CHECK(probe.Intensity == doctest::Approx(1.5f));
		CHECK(probe.Priority == -3);
		CHECK(probe.Room);
		const DecalComponent& decal = loaded.FindEntityByName("Lights").GetComponent<DecalComponent>();
		CHECK(decal.Material == UUID(97));
		CHECK(decal.Size == glm::vec3(2.0f, 0.25f, 3.0f));
		CHECK(decal.Opacity == doctest::Approx(0.5f));
		CHECK(decal.NormalFade == doctest::Approx(30.0f));
		CHECK(decal.EdgeFade == doctest::Approx(0.4f));
		CHECK_FALSE(decal.AffectsColor);
		CHECK_FALSE(decal.AffectsNormal);
		CHECK_FALSE(decal.AffectsSurface);
		CHECK_FALSE(decal.AffectsEmission);
		CHECK(decal.SortOrder == -7);
		CHECK(decal.FadeStart == 15.0f);
		CHECK(decal.FadeEnd == 25.0f);
		const PlanarReflectionComponent& mirror = loaded.FindEntityByName("Lights").GetComponent<PlanarReflectionComponent>();
		CHECK(mirror.Size == glm::vec2(3.0f, 1.5f));
		CHECK(mirror.Thickness == doctest::Approx(0.1f));
		CHECK(mirror.BlendDistance == 0.0f);
		CHECK(mirror.Resolution == 1.5f);
		CHECK(mirror.MaxRoughness == 0.25f);
		CHECK(mirror.Distortion == 2.0f);
		CHECK(mirror.MaxDistance == 30.0f);
		CHECK_FALSE(mirror.DrawEffects);
		CHECK(mirror.Priority == -4);

		Entity ui = loaded.FindEntityByName("UI");
		CHECK(ui.GetComponent<TextComponent>().Text == "Score: 0\nLine two \xE2\x9C\x93");
		const ScriptEntry* script = ui.GetComponent<ScriptComponent>().FindScript("ScoreCounter");
		REQUIRE(script);
		CHECK(std::get<int32_t>(script->FindField("Points")->Value) == 42);
		CHECK(std::get<UUID>(script->FindField("Target")->Value) == root.GetUUID());
		CHECK(ui.GetComponent<PrefabInstanceComponent>().PrefabEntityID == UUID(8));
	}

	TEST_CASE("Scenes saved before physics capacities load with automatic ones, and invalid capacities are reported")
	{
		const auto load = [](const nlohmann::json& settings, std::vector<std::string>& warnings)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
				{ "Scene", { { "Name", "Old" }, { "Settings", settings } } } };
			Scene scene;
			std::string error;
			REQUIRE_MESSAGE(SceneSerializer::Deserialize(scene, document, &error, &warnings), error);
			return scene.GetSettings().PhysicsCapacity;
		};

		std::vector<std::string> warnings;
		CHECK(load({ { "FixedTimestep", 0.02 }, { "MaxFixedStepsPerFrame", 4 } }, warnings) == PhysicsCapacitySettings());
		CHECK(warnings.empty());

		// Fields that are missing stay automatic.
		CHECK(load({ { "PhysicsCapacity", { { "MaxBodies", 300 } } } }, warnings) == PhysicsCapacitySettings { 300, 0 });
		CHECK(warnings.empty());

		// 0.4.0 wrote a MaxBodyPairs (its physics library's buffer of overlapping pairs) into every scene: box3d has no such
		// buffer, so any value of it loads without a warning, and it is not written back.
		for (const nlohmann::json& pairs : { nlohmann::json(16384), nlohmann::json(-5), nlohmann::json("many") })
		{
			INFO(pairs.dump());
			CHECK(load({ { "PhysicsCapacity", { { "MaxBodies", 300 }, { "MaxBodyPairs", pairs } } } }, warnings) == PhysicsCapacitySettings { 300, 0 });
			CHECK(warnings.empty());
		}
		const nlohmann::json written = SceneSerializer::SerializeSettings(SceneSettings())["PhysicsCapacity"];
		CHECK(written == nlohmann::json { { "MaxBodies", 0 }, { "MaxContactConstraints", 0 } });

		// Too large values are limited, others ignored; each with a warning.
		const PhysicsCapacitySettings invalid = load({ { "PhysicsCapacity", {
			{ "MaxBodies", uint64_t(1) << 40 }, { "MaxContactConstraints", "many" } } } }, warnings);
		CHECK(invalid == PhysicsCapacitySettings { PhysicsCapacitySettings::c_MaxBodiesLimit, 0 });
		CHECK(warnings.size() == 2);
		warnings.clear();
		CHECK(load({ { "PhysicsCapacity", { { "MaxBodies", -5 } } } }, warnings) == PhysicsCapacitySettings());
		CHECK(warnings.size() == 1);
		warnings.clear();
		CHECK(load({ { "PhysicsCapacity", 12 } }, warnings) == PhysicsCapacitySettings());
		CHECK(warnings.size() == 1);
	}

	TEST_CASE("Scene files round trip on disk")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("SceneFiles");
		Ref<Scene> original = CreateFullScene();
		std::string error;
		REQUIRE(SceneSerializer::SaveToFile(*original, directory / "Full.stscene", &error));

		Ref<Scene> loaded = SceneSerializer::LoadFromFile(directory / "Full.stscene", &error);
		REQUIRE_MESSAGE(loaded, error);
		CHECK(SceneSerializer::Serialize(*loaded) == SceneSerializer::Serialize(*original));

		// Floats are written in their shortest form, keeping files readable.
		const std::string text = FileSystem::ReadText(directory / "Full.stscene").value();
		CHECK(text.find("1.5") != std::string::npos);

		CHECK_FALSE(SceneSerializer::LoadFromFile(directory / "Missing.stscene", &error));
		REQUIRE(FileSystem::WriteText(directory / "Broken.stscene", "{ not json"));
		CHECK_FALSE(SceneSerializer::LoadFromFile(directory / "Broken.stscene", &error));
		CHECK(error.find("not valid JSON") != std::string::npos);
	}

	TEST_CASE("Invalid documents are rejected with errors")
	{
		std::string error;
		Scene scene;
		CHECK_FALSE(SceneSerializer::Deserialize(scene, nlohmann::json::object(), &error));
		CHECK_FALSE(error.empty());

		nlohmann::json wrongFormat = { { "Strata", { { "Format", "Prefab" }, { "Version", 1 } } }, { "Scene", nlohmann::json::object() } };
		CHECK_FALSE(SceneSerializer::Deserialize(scene, wrongFormat, &error));

		nlohmann::json futureVersion = { { "Strata", { { "Format", "Scene" }, { "Version", 999 } } }, { "Scene", nlohmann::json::object() } };
		CHECK_FALSE(SceneSerializer::Deserialize(scene, futureVersion, &error));
		CHECK(error.find("999") != std::string::npos);

		nlohmann::json duplicateIds = { { "Entities", { { { "ID", "0000000000000001" } }, { { "ID", "0000000000000001" } } } } };
		CHECK(SceneSerializer::DeserializeEntities(scene, duplicateIds, {}, &error).empty());
		CHECK(error.find("Duplicate") != std::string::npos);
		CHECK(scene.GetEntityCount() == 0);
	}

	TEST_CASE("Unknown components and properties produce warnings, not failures")
	{
		nlohmann::json document = {
			{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
			{ "Scene", {
				{ "Name", "Forward" },
				{ "Entities", {
					{ { "ID", "00000000000000AA" }, { "Components", {
						{ "Name", { { "Name", "Thing" } } },
						{ "FutureComponent", { { "X", 1 } } },
						{ "Transform", { { "Translation", { 1, 2, 3 } }, { "Wobble", 4 }, { "Scale", "big" } } }
					} } }
				} }
			} }
		};

		Scene scene;
		std::string error;
		std::vector<std::string> warnings;
		REQUIRE(SceneSerializer::Deserialize(scene, document, &error, &warnings));
		CHECK(warnings.size() == 3);
		Entity thing = scene.GetEntityByUUID(UUID(0xAA));
		REQUIRE(thing.IsValid());
		CHECK(thing.GetName() == "Thing");
		CHECK(thing.GetTransform().Translation == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(thing.GetTransform().Scale == glm::vec3(1.0f)); // Invalid value ignored
	}

	TEST_CASE("Post-processing saved before its anti-aliasing method loads as FXAA; unknown methods warn")
	{
		const auto load = [](const nlohmann::json& postProcess, std::vector<std::string>& warnings)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
				{ "Scene", { { "Name", "Old" }, { "Entities", { { { "ID", "00000000000000AA" }, { "Components", {
					{ "Name", { { "Name", "Post" } } }, { "PostProcess", postProcess } } } } } } } }
			};
			Scene scene;
			std::string error;
			REQUIRE_MESSAGE(SceneSerializer::Deserialize(scene, document, &error, &warnings), error);
			return scene.GetEntityByUUID(UUID(0xAA)).GetComponent<PostProcessComponent>();
		};
		// As 0.5.0 saved it: anti-aliasing on, no method.
		std::vector<std::string> warnings;
		PostProcessComponent loaded = load({ { "AntiAliasing", true }, { "Bloom", false } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AntiAliasing);
		CHECK(loaded.AntiAliasingMethod == AntiAliasingMode::FXAA);
		loaded = load({ { "AntiAliasing", true }, { "AntiAliasingMethod", "TAA" } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AntiAliasingMethod == AntiAliasingMode::TAA);
		loaded = load({ { "AntiAliasing", true }, { "AntiAliasingMethod", "Morphological" } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AntiAliasingMethod == AntiAliasingMode::Morphological);
		loaded = load({ { "AntiAliasingMethod", "MSAA" } }, warnings);
		CHECK(CountWarnings(warnings, "AntiAliasingMethod") == 1);
		CHECK(loaded.AntiAliasingMethod == AntiAliasingMode::FXAA);
		warnings.clear();
		loaded = load({ { "AntiAliasingMethod", 7 } }, warnings);
		CHECK(CountWarnings(warnings, "AntiAliasingMethod") == 1);
		CHECK(loaded.AntiAliasingMethod == AntiAliasingMode::FXAA);

		// The TAA's preset: absent (every file saved before it) loads as the default without a warning; by name or integer;
		// unknown names and integers warn and keep the default; out-of-range tunables are clamped.
		warnings.clear();
		loaded = load({ { "AntiAliasing", true }, { "AntiAliasingMethod", "TAA" } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.TAAPreset == TemporalAntiAliasingPreset::Sharp);
		// A preset other than the default, so the name and the integer are shown to be read.
		for (const nlohmann::json& original : { nlohmann::json("Original"), nlohmann::json(1) })
		{
			loaded = load({ { "TAAPreset", original } }, warnings);
			CHECK(warnings.empty());
			CHECK(loaded.TAAPreset == TemporalAntiAliasingPreset::Original);
		}
		for (const nlohmann::json& sharp : { nlohmann::json("Sharp"), nlohmann::json(0) })
		{
			loaded = load({ { "TAAPreset", sharp } }, warnings);
			CHECK(warnings.empty());
			CHECK(loaded.TAAPreset == TemporalAntiAliasingPreset::Sharp);
		}
		loaded = load({ { "TAAPreset", "Custom" }, { "TAAHistoryClamp", "MinMax" } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.TAAPreset == TemporalAntiAliasingPreset::Custom);
		CHECK(loaded.TAAHistoryClamp == TemporalHistoryClamp::MinMax);
		for (const nlohmann::json& unknown : { nlohmann::json("Blurry"), nlohmann::json(3) })
		{
			warnings.clear();
			loaded = load({ { "TAAPreset", unknown } }, warnings);
			CHECK(CountWarnings(warnings, "TAAPreset") == 1);
			CHECK(loaded.TAAPreset == PostProcessComponent().TAAPreset);
		}
		warnings.clear();
		loaded = load({ { "TAAHistoryFrames", 100 }, { "TAAMotionResponse", -1.0 }, { "TAAClipWidth", 9.0 }, { "TAADisocclusionThreshold", 0.0 },
			{ "TAASharpening", 2.0 } }, warnings);
		CHECK(loaded.TAAHistoryFrames == c_TAAMaxHistoryFrames);
		CHECK(loaded.TAAMotionResponse == 0.0f);
		CHECK(loaded.TAAClipWidth == c_TAAMaxClipWidth);
		CHECK(loaded.TAADisocclusionThreshold == c_TAAMinDisocclusionThreshold);
		CHECK(loaded.TAASharpening == 1.0f);

		// Automatic exposure's brightest average defaults to 16 (sunlit scenes in real units meter around 15); a file that
		// stores another value, as 0.5.0 saved its default of 12, keeps it.
		warnings.clear();
		loaded = load({ { "AutoExposure", true } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AutoExposureMaxEV == 16.0f);
		CHECK(PostProcessComponent().AutoExposureMaxEV == 16.0f);
		loaded = load({ { "AutoExposure", true }, { "AutoExposureMaxEV", 12 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AutoExposureMaxEV == 12.0f);

		// Screen-space reflections: off in every file saved before them (0.5.0's TAA scenes included); their settings round-trip
		// and are clamped.
		warnings.clear();
		loaded = load({ { "AntiAliasing", true }, { "AntiAliasingMethod", "TAA" }, { "TAAPreset", "Sharp" } }, warnings);
		CHECK(warnings.empty());
		CHECK_FALSE(loaded.ScreenSpaceReflections);
		CHECK(loaded.ScreenSpaceReflectionsIntensity == 1.0f);
		CHECK(loaded.ScreenSpaceReflectionsMaxRoughness == 0.5f);
		loaded = load({ { "ScreenSpaceReflections", true }, { "ScreenSpaceReflectionsIntensity", 0.75 }, { "ScreenSpaceReflectionsMaxRoughness", 0.3 } },
			warnings);
		CHECK(warnings.empty());
		CHECK(loaded.ScreenSpaceReflections);
		CHECK(loaded.ScreenSpaceReflectionsIntensity == 0.75f);
		CHECK(loaded.ScreenSpaceReflectionsMaxRoughness == 0.3f);
		loaded = load({ { "ScreenSpaceReflectionsIntensity", 3.0 }, { "ScreenSpaceReflectionsMaxRoughness", -1.0 } }, warnings);
		CHECK(loaded.ScreenSpaceReflectionsIntensity == 1.0f);
		CHECK(loaded.ScreenSpaceReflectionsMaxRoughness == 0.0f);

		// The camera's tone and color (0.7.0): a file saved before them keeps its curve and loads the rest's defaults without a
		// warning (the defaults change nothing); the values round-trip and are clamped to their ranges.
		warnings.clear();
		loaded = load({ { "Tonemapper", "ACES" }, { "Exposure", 1.0 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.Tonemapper == TonemapOperator::ACES);
		CHECK(loaded.Toe == 0.5f);
		CHECK(loaded.Shoulder == 0.5f);
		CHECK(loaded.WhiteBalanceTemperature == 6500.0f);
		CHECK(loaded.WhiteBalanceTint == 0.0f);
		CHECK(loaded.ColorSlope == glm::vec3(1.0f));
		CHECK(loaded.ColorOffset == glm::vec3(0.0f));
		CHECK(loaded.ColorPower == glm::vec3(1.0f));
		loaded = load({ { "Tonemapper", "Filmic" }, { "Toe", 0.25 }, { "Shoulder", 0.75 }, { "WhiteBalanceTemperature", 4500.0 }, { "WhiteBalanceTint", 0.25 },
			{ "ColorSlope", { 1.5, 1.0, 0.5 } }, { "ColorOffset", { 0.01, 0.0, -0.01 } }, { "ColorPower", { 1.0, 2.0, 1.0 } } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.Tonemapper == TonemapOperator::Filmic);
		CHECK(loaded.Toe == 0.25f);
		CHECK(loaded.Shoulder == 0.75f);
		CHECK(loaded.WhiteBalanceTemperature == 4500.0f);
		CHECK(loaded.WhiteBalanceTint == 0.25f);
		CHECK(loaded.ColorSlope == glm::vec3(1.5f, 1.0f, 0.5f));
		CHECK(loaded.ColorOffset == glm::vec3(0.01f, 0.0f, -0.01f));
		CHECK(loaded.ColorPower == glm::vec3(1.0f, 2.0f, 1.0f));
		loaded = load({ { "Toe", 3.0 }, { "Shoulder", -1.0 }, { "WhiteBalanceTemperature", 100.0 }, { "WhiteBalanceTint", 4.0 },
			{ "ColorSlope", { 9.0, 1.0, 1.0 } }, { "ColorOffset", { 1.0, 0.0, 0.0 } }, { "ColorPower", { 0.0, 1.0, 9.0 } } }, warnings);
		CHECK(loaded.Toe == 1.0f);
		CHECK(loaded.Shoulder == 0.0f);
		CHECK(loaded.WhiteBalanceTemperature == 2000.0f);
		CHECK(loaded.WhiteBalanceTint == 1.0f);
		CHECK(loaded.ColorSlope == glm::vec3(4.0f, 1.0f, 1.0f));
		CHECK(loaded.ColorOffset == glm::vec3(0.1f, 0.0f, 0.0f));
		CHECK(loaded.ColorPower == glm::vec3(0.2f, 1.0f, 5.0f));

		// Automatic exposure's metering, window, light adaptation and key: files without them get the new defaults (named in
		// 0.7.0's release notes) without a warning; set, they round-trip and are clamped.
		loaded = load({ { "AutoExposure", true }, { "AutoExposureSpeed", 1.5 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AutoExposureMetering == ExposureMetering::CenterWeighted);
		CHECK(loaded.AutoExposureLowPercentile == 0.1f);
		CHECK(loaded.AutoExposureHighPercentile == 0.9f);
		CHECK(loaded.AutoExposureLightSpeed == 3.0f);
		CHECK(loaded.AutoExposureKey == 0.12f);
		loaded = load({ { "AutoExposureMetering", "Average" }, { "AutoExposureLowPercentile", 0.25 }, { "AutoExposureHighPercentile", 0.75 },
			{ "AutoExposureLightSpeed", 6.0 }, { "AutoExposureKey", 0.3 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AutoExposureMetering == ExposureMetering::Average);
		CHECK(loaded.AutoExposureLowPercentile == 0.25f);
		CHECK(loaded.AutoExposureHighPercentile == 0.75f);
		CHECK(loaded.AutoExposureLightSpeed == 6.0f);
		CHECK(loaded.AutoExposureKey == 0.3f);
		loaded = load({ { "AutoExposureLowPercentile", 0.9 }, { "AutoExposureHighPercentile", 0.1 }, { "AutoExposureLightSpeed", 50.0 }, { "AutoExposureKey", 2.0 } },
			warnings);
		CHECK(loaded.AutoExposureLowPercentile == 0.49f);
		CHECK(loaded.AutoExposureHighPercentile == 0.51f);
		CHECK(loaded.AutoExposureLightSpeed == 20.0f);
		CHECK(loaded.AutoExposureKey == 0.5f);

		// Bloom's radius: 64 / 1080 in older files; clamped. The vignette keeps its stored value under the lens's model.
		loaded = load({ { "Bloom", true }, { "Vignette", 0.2 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.BloomRadius == 64.0f / 1080.0f);
		CHECK(loaded.Vignette == 0.2f);
		CHECK(PostProcessComponent().Vignette == 0.12f);
		loaded = load({ { "BloomRadius", 1.0 } }, warnings);
		CHECK(loaded.BloomRadius == 0.25f);

		// The motion blur: off and at its defaults in older files; clamped.
		loaded = load({ { "Bloom", true } }, warnings);
		CHECK(warnings.empty());
		CHECK_FALSE(loaded.MotionBlur);
		CHECK(loaded.MotionBlurShutterAngle == 180.0f);
		CHECK(loaded.MotionBlurMaxLength == 0.02f);
		loaded = load({ { "MotionBlur", true }, { "MotionBlurShutterAngle", 720.0 }, { "MotionBlurMaxLength", 0.0 } }, warnings);
		CHECK(loaded.MotionBlur);
		CHECK(loaded.MotionBlurShutterAngle == 360.0f);
		CHECK(loaded.MotionBlurMaxLength == 0.005f);

		// Film grain and chromatic aberration: off in older files; set, they round-trip and are clamped.
		loaded = load({ { "Vignette", 0.2 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.FilmGrain == 0.0f);
		CHECK(loaded.ChromaticAberration == 0.0f);
		loaded = load({ { "FilmGrain", 0.3 }, { "ChromaticAberration", 0.6 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.FilmGrain == 0.3f);
		CHECK(loaded.ChromaticAberration == 0.6f);
		loaded = load({ { "FilmGrain", 4.0 }, { "ChromaticAberration", -1.0 } }, warnings);
		CHECK(loaded.FilmGrain == 1.0f);
		CHECK(loaded.ChromaticAberration == 0.0f);

		// The color lookup: none in older files (at full intensity once one is set); set, it round-trips, the intensity clamped.
		loaded = load({ { "Vignette", 0.2 } }, warnings);
		CHECK(warnings.empty());
		CHECK_FALSE(loaded.ColorLookup.IsValid());
		CHECK(loaded.ColorLookupIntensity == 1.0f);
		loaded = load({ { "ColorLookup", "00000000000C0105" }, { "ColorLookupIntensity", 0.4 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.ColorLookup == UUID(0xC0105ull));
		CHECK(loaded.ColorLookupIntensity == 0.4f);
		loaded = load({ { "ColorLookupIntensity", 3.0 } }, warnings);
		CHECK(loaded.ColorLookupIntensity == 1.0f);

		// Lens flares: off in older files; set, they round-trip and are clamped.
		loaded = load({ { "Vignette", 0.2 } }, warnings);
		CHECK(loaded.LensFlare == 0.0f);
		loaded = load({ { "LensFlare", 0.35 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.LensFlare == 0.35f);
		loaded = load({ { "LensFlare", -1.0 } }, warnings);
		CHECK(loaded.LensFlare == 0.0f);

		// Ambient occlusion's multi-bounce: on in every file saved before it (0.6.0's), without a warning; off round-trips.
		warnings.clear();
		loaded = load({ { "AmbientOcclusion", true }, { "AmbientOcclusionRadius", 0.5 }, { "AmbientOcclusionIntensity", 1.0 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AmbientOcclusionMultiBounce);
		CHECK(PostProcessComponent().AmbientOcclusionMultiBounce);
		loaded = load({ { "AmbientOcclusion", true }, { "AmbientOcclusionMultiBounce", false } }, warnings);
		CHECK(warnings.empty());
		CHECK_FALSE(loaded.AmbientOcclusionMultiBounce);
		Scene saved;
		Entity post = saved.CreateEntity("Post");
		post.AddComponent<PostProcessComponent>().AmbientOcclusionMultiBounce = false;
		const nlohmann::json document = SceneSerializer::Serialize(saved);
		Scene reloaded;
		std::string error;
		REQUIRE_MESSAGE(SceneSerializer::Deserialize(reloaded, document, &error), error);
		Entity copy = reloaded.GetEntityByUUID(post.GetUUID());
		REQUIRE(copy);
		CHECK_FALSE(copy.GetComponent<PostProcessComponent>().AmbientOcclusionMultiBounce);
	}

	TEST_CASE("Cameras saved before depth of field load without it; their lens round-trips and is clamped")
	{
		const auto load = [](const nlohmann::json& camera, std::vector<std::string>& warnings)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
				{ "Scene", { { "Name", "Old" }, { "Entities", { { { "ID", "00000000000000AA" }, { "Components", {
					{ "Name", { { "Name", "Camera" } } }, { "Camera", camera } } } }, { { "ID", "00000000000000BB" }, { "Components", {
					{ "Name", { { "Name", "Subject" } } } } } } } } } }
			};
			Scene scene;
			std::string error;
			REQUIRE_MESSAGE(SceneSerializer::Deserialize(scene, document, &error, &warnings), error);
			return scene.GetEntityByUUID(UUID(0xAA)).GetComponent<CameraComponent>();
		};
		// As 0.6.0 saved it: no lens, so no depth of field, and no warning.
		std::vector<std::string> warnings;
		CameraComponent loaded = load({ { "Primary", true }, { "PerspectiveFOV", 50 } }, warnings);
		CHECK(warnings.empty());
		CHECK_FALSE(loaded.DepthOfField);
		CHECK(loaded.FocusDistance == 10.0f);
		CHECK_FALSE(loaded.FocusEntity.IsValid());
		CHECK(loaded.Aperture == 2.8f);
		CHECK(loaded.SensorHeight == 24.0f);
		loaded = load({ { "DepthOfField", true }, { "FocusDistance", 3.5 }, { "FocusEntity", "00000000000000BB" }, { "Aperture", 1.4 }, { "SensorHeight", 36 } },
			warnings);
		CHECK(warnings.empty());
		CHECK(loaded.DepthOfField);
		CHECK(loaded.FocusDistance == 3.5f);
		CHECK(loaded.FocusEntity == UUID(0xBB));
		CHECK(loaded.Aperture == 1.4f);
		CHECK(loaded.SensorHeight == 36.0f);
		loaded = load({ { "FocusDistance", 0.0 }, { "Aperture", 64.0 }, { "SensorHeight", 1.0 } }, warnings);
		CHECK(loaded.FocusDistance == 0.1f);
		CHECK(loaded.Aperture == 32.0f);
		CHECK(loaded.SensorHeight == 4.0f);
	}

	TEST_CASE("Directional lights saved before cascade blending load with the default blend; invalid blends are clamped or warn")
	{
		const auto load = [](const nlohmann::json& light, std::vector<std::string>& warnings)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
				{ "Scene", { { "Name", "Old" }, { "Entities", { { { "ID", "00000000000000AA" }, { "Components", {
					{ "Name", { { "Name", "Sun" } } }, { "DirectionalLight", light } } } } } } } }
			};
			Scene scene;
			std::string error;
			REQUIRE_MESSAGE(SceneSerializer::Deserialize(scene, document, &error, &warnings), error);
			return scene.GetEntityByUUID(UUID(0xAA)).GetComponent<DirectionalLightComponent>();
		};
		// As 0.5.0 saved it: every shadow setting but the blend, which then blends at its default (cascade blending is on
		// for existing scenes).
		std::vector<std::string> warnings;
		DirectionalLightComponent loaded = load({ { "CastShadows", true }, { "Intensity", 3 }, { "ShadowBias", 1 }, { "ShadowDistance", 80 },
			{ "ShadowNormalBias", 1.5 }, { "ShadowSoftness", 1 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.CascadeBlend == doctest::Approx(0.1f));
		// As 0.6.0 saved it (no contact shadows): the default length, so a Custom quality's contact shadows reach existing scenes.
		CHECK(loaded.ContactShadowLength == doctest::Approx(0.3f));
		// Nor a cascade distribution: the fitted layout's 0.9.
		CHECK(loaded.CascadeDistribution == doctest::Approx(0.9f));
		// Stored softness is kept (scenes store every property); a light stored without one has the sun's 0.53 degrees.
		CHECK(loaded.ShadowSoftness == 1.0f);
		CHECK(load(nlohmann::json::object(), warnings).ShadowSoftness == doctest::Approx(0.53f));
		CHECK(warnings.empty());
		loaded = load({ { "CascadeBlend", 0 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.CascadeBlend == 0.0f);
		// Out of range: clamped, as every ranged property is; not a number: a warning, and the default.
		loaded = load({ { "CascadeBlend", 0.9 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.CascadeBlend == doctest::Approx(0.5f));
		loaded = load({ { "CascadeBlend", "wide" } }, warnings);
		CHECK(CountWarnings(warnings, "CascadeBlend") == 1);
		CHECK(loaded.CascadeBlend == doctest::Approx(0.1f));
		warnings.clear();
		loaded = load({ { "ContactShadowLength", 5 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.ContactShadowLength == doctest::Approx(DirectionalLightComponent::c_MaxContactShadowLength));
		loaded = load({ { "ContactShadowLength", 0 } }, warnings);
		CHECK(loaded.ContactShadowLength == 0.0f);
		loaded = load({ { "CascadeDistribution", 2 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.CascadeDistribution == doctest::Approx(1.0f));
	}

	TEST_CASE("Point and spot lights saved before their shadows load without them; invalid shadow settings are clamped or warn")
	{
		const auto load = []<typename Light>(const char* component, const nlohmann::json& light, std::vector<std::string>& warnings, const Light*)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
				{ "Scene", { { "Name", "Old" }, { "Entities", { { { "ID", "00000000000000AB" }, { "Components", {
					{ "Name", { { "Name", "Lamp" } } }, { component, light } } } } } } } }
			};
			Scene scene;
			std::string error;
			REQUIRE_MESSAGE(SceneSerializer::Deserialize(scene, document, &error, &warnings), error);
			return scene.GetEntityByUUID(UUID(0xAB)).GetComponent<Light>();
		};
		const PointLightComponent* point = nullptr;
		const SpotLightComponent* spotLight = nullptr;
		// As 0.5.0 saved them: no shadow settings, and so no shadows.
		std::vector<std::string> warnings;
		PointLightComponent lamp = load("PointLight", { { "Color", { 1, 0.8, 0.6 } }, { "Intensity", 12 }, { "Range", 8 } }, warnings, point);
		CHECK(warnings.empty());
		CHECK_FALSE(lamp.CastShadows);
		CHECK(lamp.ShadowFilterRadius == doctest::Approx(1.5f));
		SpotLightComponent spot = load("SpotLight", { { "Intensity", 20 }, { "Range", 15 }, { "InnerConeAngle", 20 }, { "OuterConeAngle", 30 } }, warnings,
			spotLight);
		CHECK(warnings.empty());
		CHECK_FALSE(spot.CastShadows);
		// Out of range: clamped; not a number: a warning, and the default.
		lamp = load("PointLight", { { "CastShadows", true }, { "ShadowFilterRadius", 20 }, { "ShadowBias", -2 } }, warnings, point);
		CHECK(warnings.empty());
		CHECK(lamp.CastShadows);
		CHECK(lamp.ShadowFilterRadius == doctest::Approx(8.0f));
		CHECK(lamp.ShadowBias == 0.0f);
		spot = load("SpotLight", { { "CastShadows", true }, { "ShadowNormalBias", "large" } }, warnings, spotLight);
		CHECK(CountWarnings(warnings, "ShadowNormalBias") == 1);
		CHECK(spot.ShadowNormalBias == doctest::Approx(1.5f));
	}

	TEST_CASE("Sky lights saved before the atmosphere load unchanged; atmosphere settings round-trip, are clamped or warn")
	{
		const auto load = [](const nlohmann::json& sky, std::vector<std::string>& warnings)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
				{ "Scene", { { "Name", "Old" }, { "Entities", { { { "ID", "00000000000000AC" }, { "Components", {
					{ "Name", { { "Name", "Sky" } } }, { "SkyLight", sky } } } } } } } }
			};
			Scene scene;
			std::string error;
			REQUIRE_MESSAGE(SceneSerializer::Deserialize(scene, document, &error, &warnings), error);
			return scene.GetEntityByUUID(UUID(0xAC)).GetComponent<SkyLightComponent>();
		};
		// As 0.5.0 saved a procedural sky: every key but the atmosphere's.
		std::vector<std::string> warnings;
		SkyLightComponent loaded = load({ { "Source", "Procedural" }, { "Intensity", 2 }, { "SunSize", 0.6 }, { "SunIntensity", 30 },
			{ "ZenithColor", { 0.1, 0.2, 0.5 } } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.Source == SkyLightSource::Procedural);
		CHECK(loaded.Intensity == 2.0f);
		CHECK(loaded.AtmosphereDensity == 1.0f);
		CHECK(loaded.AtmosphereHaze == 1.0f);
		CHECK(loaded.GroundAlbedo == doctest::Approx(0.3f));
		// Without aerial perspective's keys (every 0.6.0 scene): on, at Earth's scale.
		CHECK(loaded.AerialPerspective);
		CHECK(loaded.AerialPerspectiveScale == 1.0f);
		// The atmosphere with its settings; out of range clamped; not a number: a warning, and the default.
		loaded = load({ { "Source", "Atmosphere" }, { "AtmosphereDensity", 1.5 }, { "AtmosphereHaze", 3 }, { "GroundAlbedo", 0.1 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.Source == SkyLightSource::Atmosphere);
		CHECK(loaded.AtmosphereDensity == 1.5f);
		CHECK(loaded.AtmosphereHaze == 3.0f);
		CHECK(loaded.GroundAlbedo == doctest::Approx(0.1f));
		loaded = load({ { "Source", 2 }, { "AtmosphereDensity", -1 }, { "GroundAlbedo", 4 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.Source == SkyLightSource::Atmosphere);
		CHECK(loaded.AtmosphereDensity == 0.0f);
		CHECK(loaded.GroundAlbedo == 1.0f);
		loaded = load({ { "Source", "Atmosphere" }, { "AerialPerspective", false }, { "AerialPerspectiveScale", 6 } }, warnings);
		CHECK(warnings.empty());
		CHECK_FALSE(loaded.AerialPerspective);
		CHECK(loaded.AerialPerspectiveScale == 6.0f);
		loaded = load({ { "AerialPerspectiveScale", 100 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.AerialPerspectiveScale == SkyLightComponent::c_MaxAerialPerspectiveScale);
		loaded = load({ { "AtmosphereHaze", "thick" } }, warnings);
		CHECK(CountWarnings(warnings, "AtmosphereHaze") == 1);
		CHECK(loaded.AtmosphereHaze == 1.0f);
		warnings.clear();
		loaded = load({ { "Source", "Nebula" } }, warnings);
		CHECK(CountWarnings(warnings, "Source") == 1);
		CHECK(loaded.Source == SkyLightSource::EnvironmentMap);

		// A round trip keeps every value.
		Scene scene;
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Atmosphere;
		sky.AtmosphereDensity = 0.7f;
		sky.AtmosphereHaze = 4.5f;
		sky.GroundAlbedo = 0.55f;
		const nlohmann::json saved = SceneSerializer::Serialize(scene);
		Scene reloaded;
		std::string error;
		warnings.clear();
		REQUIRE_MESSAGE(SceneSerializer::Deserialize(reloaded, saved, &error, &warnings), error);
		CHECK(warnings.empty());
		const SkyLightComponent& again = reloaded.FindEntityByName("Sky").GetComponent<SkyLightComponent>();
		CHECK(again.Source == SkyLightSource::Atmosphere);
		CHECK(again.AtmosphereDensity == 0.7f);
		CHECK(again.AtmosphereHaze == 4.5f);
		CHECK(again.GroundAlbedo == 0.55f);
	}

	TEST_CASE("Height fog loads its defaults for keys it lacks; out-of-range values are clamped, values of another type warn")
	{
		const auto load = [](const nlohmann::json& fog, std::vector<std::string>& warnings)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
				{ "Scene", { { "Name", "Foggy" }, { "Entities", { { { "ID", "00000000000000AB" }, { "Components", {
					{ "Name", { { "Name", "Fog" } } }, { "HeightFog", fog } } } } } } } }
			};
			Scene scene;
			std::string error;
			REQUIRE_MESSAGE(SceneSerializer::Deserialize(scene, document, &error, &warnings), error);
			return scene.GetEntityByUUID(UUID(0xAB)).GetComponent<HeightFogComponent>();
		};
		std::vector<std::string> warnings;
		HeightFogComponent loaded = load(nlohmann::json::object(), warnings);
		CHECK(warnings.empty());
		CHECK(loaded.Density == doctest::Approx(0.02f));
		CHECK(loaded.HeightFalloff == doctest::Approx(0.2f));
		CHECK(loaded.MaxOpacity == 1.0f);
		CHECK(loaded.ColorFromSky);
		// Out of range: clamped, as every ranged property is.
		loaded = load({ { "Density", -1 }, { "HeightFalloff", 0 }, { "StartDistance", -5 }, { "MaxOpacity", 2 }, { "SunScattering", -0.5 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.Density == 0.0f);
		CHECK(loaded.HeightFalloff == HeightFogComponent::c_MinHeightFalloff);
		CHECK(loaded.StartDistance == 0.0f);
		CHECK(loaded.MaxOpacity == 1.0f);
		CHECK(loaded.SunScattering == 0.0f);
		// Another type or an unknown name: a warning, and the default.
		loaded = load({ { "Density", "thick" }, { "Colour", { 1, 0, 0 } } }, warnings);
		CHECK(CountWarnings(warnings, "Density") == 1);
		CHECK(CountWarnings(warnings, "Colour") == 1);
		CHECK(loaded.Density == doctest::Approx(0.02f));
	}

	TEST_CASE("Reflection probes load their defaults for keys they lack; out-of-range values are clamped, values of another type warn")
	{
		const auto load = [](const nlohmann::json& probe, std::vector<std::string>& warnings)
		{
			const nlohmann::json document = {
				{ "Strata", { { "Format", "Scene" }, { "Version", 1 } } },
				{ "Scene", { { "Name", "Probed" }, { "Entities", { { { "ID", "00000000000000AC" }, { "Components", {
					{ "Name", { { "Name", "Probe" } } }, { "ReflectionProbe", probe } } } } } } } }
			};
			Scene scene;
			std::string error;
			REQUIRE_MESSAGE(SceneSerializer::Deserialize(scene, document, &error, &warnings), error);
			return scene.GetEntityByUUID(UUID(0xAC)).GetComponent<ReflectionProbeComponent>();
		};
		std::vector<std::string> warnings;
		ReflectionProbeComponent loaded = load(nlohmann::json::object(), warnings);
		CHECK(warnings.empty());
		CHECK_FALSE(loaded.Capture.IsValid());
		CHECK(loaded.Extents == glm::vec3(5.0f));
		CHECK(loaded.BlendDistance == 1.0f);
		CHECK(loaded.BoxProjection);
		CHECK(loaded.Intensity == 1.0f);
		CHECK(loaded.Priority == 0);
		CHECK_FALSE(loaded.Room); // A scene from before rooms keeps its picture
		// Out of range: clamped, as every ranged property is.
		loaded = load({ { "Extents", { 0, -1, 2 } }, { "BlendDistance", -2 }, { "Intensity", -1 }, { "Priority", 5000 } }, warnings);
		CHECK(warnings.empty());
		CHECK(loaded.Extents == glm::vec3(ReflectionProbeComponent::c_MinExtent, ReflectionProbeComponent::c_MinExtent, 2.0f));
		CHECK(loaded.BlendDistance == 0.0f);
		CHECK(loaded.Intensity == 0.0f);
		CHECK(loaded.Priority == 1000);
		// Another type or an unknown name: a warning, and the default.
		loaded = load({ { "Intensity", "bright" }, { "Radius", 3 } }, warnings);
		CHECK(CountWarnings(warnings, "Intensity") == 1);
		CHECK(CountWarnings(warnings, "Radius") == 1);
		CHECK(loaded.Intensity == 1.0f);
	}

	TEST_CASE("Hand-written entity data without ids is accepted")
	{
		nlohmann::json snapshot = { { "Entities", {
			{ { "Components", { { "Name", { { "Name", "Block" } } }, { "Transform", { { "Rotation", { 0, 45, 0 } } } } } } }
		} } };

		Scene scene;
		std::vector<Entity> created = SceneSerializer::DeserializeEntities(scene, snapshot, {});
		REQUIRE(created.size() == 1);
		CHECK(created[0].GetName() == "Block");
		CHECK(Math::IsNearlyEqual(created[0].GetTransform().Rotation, Math::EulerDegreesToQuat({ 0, 45, 0 })));
	}

	TEST_CASE("Entity snapshots instantiate under a parent with new ids and prefab links")
	{
		Ref<Scene> source = CreateFullScene();
		Entity root = source->FindEntityByName("Root");
		const nlohmann::json snapshot = SceneSerializer::SerializeEntities(*source, { root, root.GetChildren()[0] });
		CHECK(snapshot["Entities"].size() == 3); // The nested root is not duplicated

		Scene target;
		Entity anchor = target.CreateEntity("Anchor");
		EntityInstantiationOptions options;
		options.Parent = anchor;
		options.SourcePrefab = UUID(555);
		std::vector<Entity> created = SceneSerializer::DeserializeEntities(target, snapshot, options);
		REQUIRE(created.size() == 1);
		CHECK(created[0].GetParent() == anchor);
		CHECK(created[0].GetUUID() != root.GetUUID());
		CHECK(created[0].GetComponent<PrefabInstanceComponent>().Prefab == UUID(555));
		CHECK(created[0].GetComponent<PrefabInstanceComponent>().PrefabEntityID == root.GetUUID());
		CHECK(created[0].GetChildren().size() == 2);

		// Instantiating twice yields independent copies.
		std::vector<Entity> second = SceneSerializer::DeserializeEntities(target, snapshot, options);
		REQUIRE(second.size() == 1);
		CHECK(second[0].GetUUID() != created[0].GetUUID());
		CHECK(anchor.GetChildren().size() == 2);
	}

#if ST_WITH_PHYSICS
	TEST_CASE("ComponentAccess validates edits")
	{
		Scene scene;
		Entity entity = scene.CreateEntity("Edited");
		const ComponentInfo* transformInfo = ComponentRegistry::Find<TransformComponent>();
		const ComponentInfo* rigidBodyInfo = ComponentRegistry::Find<RigidBodyComponent>();

		std::string error;
		CHECK(ComponentAccess::SetProperty(entity, *transformInfo, *transformInfo->FindProperty("Translation"), glm::vec3(4.0f), &error));
		CHECK(entity.GetTransform().Translation == glm::vec3(4.0f));
		CHECK_FALSE(ComponentAccess::SetProperty(entity, *rigidBodyInfo, *rigidBodyInfo->FindProperty("Mass"), 2.0f, &error));
		CHECK(error.find("no RigidBody") != std::string::npos);

		CHECK(ComponentAccess::AddComponent(entity, *rigidBodyInfo, &error));
		CHECK(entity.HasComponent<RigidBodyComponent>());
		CHECK(ComponentAccess::GetProperty(entity, *rigidBodyInfo, *rigidBodyInfo->FindProperty("Mass")).has_value());
		CHECK(ComponentAccess::RemoveComponent(entity, *rigidBodyInfo, &error));
		CHECK_FALSE(ComponentAccess::RemoveComponent(entity, *transformInfo, &error));
		CHECK_FALSE(ComponentAccess::AddComponent(entity, *ComponentRegistry::Find<IDComponent>(), &error));

		const ComponentInfo* idInfo = ComponentRegistry::Find<IDComponent>();
		CHECK_FALSE(ComponentAccess::SetProperty(entity, *idInfo, *idInfo->FindProperty("ID"), UUID(5), &error));

		// Strict deserialization reports the first problem and stops.
		TransformComponent transform;
		CHECK_FALSE(ComponentAccess::Deserialize(*transformInfo, &transform, { { "Translation", "bad" } }, true, &error));
		CHECK_FALSE(ComponentAccess::Deserialize(*transformInfo, &transform, { { "Unknown", 1 } }, true, &error));
		CHECK(ComponentAccess::Deserialize(*transformInfo, &transform, { { "Translation", { 1, 1, 1 } } }, true, &error));

		const nlohmann::json components = ComponentAccess::SerializeEntityComponents(entity);
		CHECK(components.contains("Transform"));
		CHECK(components.contains("Name"));
		CHECK_FALSE(components.contains("ID"));
		CHECK_FALSE(components.contains("Relationship"));
	}
#endif

	TEST_CASE("Components no module of this build registers load with one warning each and save unchanged")
	{
		REQUIRE(ComponentRegistry::Find("Vehicle") == nullptr);
		const nlohmann::json document = CreateGarageDocument();

		Scene scene;
		std::string error;
		std::vector<std::string> warnings;
		REQUIRE(SceneSerializer::Deserialize(scene, document, &error, &warnings));
		// Once per name and load, however many entities have it.
		CHECK(warnings.size() == 3);
		CHECK(CountWarnings(warnings, "Unknown component 'Vehicle' (2 entities) kept unchanged") == 1);
		CHECK(CountWarnings(warnings, "Unknown component 'Turret' (1 entity) kept unchanged") == 1);
		CHECK(CountWarnings(warnings, "Unknown component 'Tire' (1 entity) kept unchanged") == 1);

		// Registered components load as usual; the others are kept in the runtime-only blob.
		Entity truck = scene.GetEntityByUUID(UUID(0xAB));
		REQUIRE(truck);
		CHECK(truck.GetTransform().Translation == glm::vec3(1.0f, 2.0f, 3.0f));
		REQUIRE(truck.HasComponent<UnknownComponentsComponent>());
		CHECK(truck.GetComponent<UnknownComponentsComponent>().Components == nlohmann::json { { "Vehicle", c_Vehicle }, { "Turret", c_Turret } });
		CHECK_FALSE(scene.GetEntityByUUID(UUID(0xAE)).HasComponent<UnknownComponentsComponent>());
		CHECK(ComponentRegistry::Find<UnknownComponentsComponent>() == nullptr);

		// Saving writes them back unchanged, next to the registered components.
		const nlohmann::json entities = SceneSerializer::Serialize(scene)["Scene"]["Entities"];
		const nlohmann::json truckComponents = FindComponents(entities, "Truck");
		CHECK(truckComponents["Vehicle"] == c_Vehicle);
		CHECK(truckComponents["Turret"] == c_Turret);
		CHECK(truckComponents.contains("Transform"));
		CHECK(FindComponents(entities, "Wheel")["Tire"] == c_Tire);
		CHECK(FindComponents(entities, "Car")["Vehicle"] == c_Trailer);
		CHECK_FALSE(FindComponents(entities, "Plain").contains("Vehicle"));

		// Through a file, and loaded again: the same document, and the same warnings (once per load).
		const std::filesystem::path path = Tests::CreateTemporaryDirectory("UnknownComponents") / "Garage.stscene";
		REQUIRE(SceneSerializer::SaveToFile(scene, path, &error));
		const std::optional<std::string> text = FileSystem::ReadText(path);
		REQUIRE(text);
		const std::optional<nlohmann::json> saved = JsonUtils::Parse(*text);
		REQUIRE(saved);
		CHECK((*saved)["Scene"]["Entities"] == entities);
		Scene reloaded;
		warnings.clear();
		REQUIRE(SceneSerializer::Deserialize(reloaded, *saved, &error, &warnings));
		CHECK(warnings.size() == 3);
		CHECK(SceneSerializer::Serialize(reloaded)["Scene"]["Entities"] == entities);
	}

	TEST_CASE("Kept components travel with scene copies, prefab snapshots and duplicates")
	{
		Scene scene;
		REQUIRE(SceneSerializer::Deserialize(scene, CreateGarageDocument()));
		Entity truck = scene.GetEntityByUUID(UUID(0xAB));
		REQUIRE(truck);

		// Scene::Copy (play mode).
		Ref<Scene> source = CreateRef<Scene>();
		REQUIRE(SceneSerializer::Deserialize(*source, CreateGarageDocument()));
		const Ref<Scene> copy = Scene::Copy(source);
		const nlohmann::json copied = SceneSerializer::Serialize(*copy)["Scene"]["Entities"];
		CHECK(FindComponents(copied, "Truck")["Vehicle"] == c_Vehicle);
		CHECK(FindComponents(copied, "Wheel")["Tire"] == c_Tire);
		CHECK(copied == SceneSerializer::Serialize(*source)["Scene"]["Entities"]);

		// A prefab of the truck, through its document, instantiated into another scene.
		const Ref<Prefab> prefab = Prefab::CreateFromEntities(scene, { truck });
		const nlohmann::json prefabDocument = prefab->Serialize();
		CHECK(FindComponents(prefabDocument["Prefab"]["Entities"], "Truck")["Vehicle"] == c_Vehicle);
		std::string error;
		const Ref<Prefab> reloadedPrefab = Prefab::FromJson(prefabDocument, &error);
		REQUIRE(reloadedPrefab);
		Scene target;
		const std::vector<Entity> instances = reloadedPrefab->Instantiate(target);
		REQUIRE(instances.size() == 1);
		REQUIRE(instances[0].HasComponent<UnknownComponentsComponent>());
		CHECK(instances[0].GetComponent<UnknownComponentsComponent>().Components["Vehicle"] == c_Vehicle);
		REQUIRE(instances[0].GetChildren().size() == 1);
		CHECK(instances[0].GetChildren()[0].GetComponent<UnknownComponentsComponent>().Components["Tire"] == c_Tire);

		// DuplicateEntity.
		const Entity duplicate = scene.DuplicateEntity(truck);
		REQUIRE(duplicate);
		CHECK(duplicate.GetUUID() != truck.GetUUID());
		REQUIRE(duplicate.HasComponent<UnknownComponentsComponent>());
		CHECK(duplicate.GetComponent<UnknownComponentsComponent>().Components == truck.GetComponent<UnknownComponentsComponent>().Components);
		REQUIRE(duplicate.GetChildren().size() == 1);
		CHECK(duplicate.GetChildren()[0].GetComponent<UnknownComponentsComponent>().Components["Tire"] == c_Tire);

		// Data the scene wrote itself can be restored without reporting what it keeps.
		Scene restored;
		EntityInstantiationOptions options;
		options.ReportUnknownComponents = false;
		std::vector<std::string> warnings;
		SceneSerializer::DeserializeEntities(restored, SceneSerializer::SerializeEntities(scene, { truck }), options, &error, &warnings);
		CHECK(warnings.empty());
		CHECK(restored.GetEntityCount() == 2);
	}
}
