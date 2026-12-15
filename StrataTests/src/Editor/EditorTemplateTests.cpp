#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ProjectTemplates.h"
#include "Scene/SceneTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Audio/AudioComponents.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Renderer/SkyPresets.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <cmath>
#include <set>

using namespace Strata;

namespace
{

	struct TemplateHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			// Deferred commands complete over editor frames (the project file's write delays project.close, for one).
			const EditorCommandResult result = Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			return result.Value;
		}

		EditorCommandResult Execute(std::string_view name, const nlohmann::json& parameters)
		{
			return Commands.Execute(Context, name, parameters);
		}
	};

	std::set<std::string> GetEntityNames(const Scene& scene)
	{
		std::set<std::string> names;
		for (UUID id : scene.GetRootEntities())
		{
			if (Entity entity = scene.GetEntityByUUID(id))
				names.insert(entity.GetName());
		}
		return names;
	}

	// The project's ground material that basic3d made (null when there is none).
	AssetHandle FindGroundMaterial(EditorContext& context)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		REQUIRE(assets);
		return assets->FindAssetByAbsolutePath(assets->GetAssetDirectory() / FileSystem::FromUTF8(std::string(ProjectTemplates::c_GroundMaterialPath)));
	}

	// The basic3d template's scene: exactly the six entities with their components and values.
	void CheckBasic3DScene(Scene& scene, AssetHandle groundMaterial)
	{
		CHECK(scene.GetEntityCount() == 6);
		CHECK(GetEntityNames(scene) == std::set<std::string> { "Main Camera", "Sun", "Sky", "Height Fog", "Ground", "Post Process" });

		Entity camera = scene.FindEntityByName("Main Camera");
		REQUIRE(camera);
		REQUIRE(camera.HasComponent<CameraComponent>());
		CHECK(camera.GetComponent<CameraComponent>().Primary);
		CHECK(camera.HasComponent<AudioListenerComponent>());
		const TransformComponent& cameraTransform = camera.GetComponent<TransformComponent>();
		CHECK(Math::IsNearlyEqual(cameraTransform.Translation, glm::vec3(0.0f, 2.0f, 6.0f), 1e-5f));
		// It looks at the origin.
		const glm::vec3 forward = cameraTransform.Rotation * glm::vec3(0.0f, 0.0f, -1.0f);
		CHECK(Math::IsNearlyEqual(forward, glm::normalize(-cameraTransform.Translation), 1e-4f));
		CHECK(scene.GetPrimaryCameraEntity() == camera);

		Entity sun = scene.FindEntityByName("Sun");
		REQUIRE(sun);
		REQUIRE(sun.HasComponent<DirectionalLightComponent>());
		// The Clear sky preset's sun: 120,000 lux above the air, the sun's 0.53 degrees for its shadows.
		CHECK(sun.GetComponent<DirectionalLightComponent>().Intensity == doctest::Approx(120000.0f));
		CHECK(sun.GetComponent<DirectionalLightComponent>().ShadowSoftness == doctest::Approx(0.53f));
		CHECK(sun.GetComponent<DirectionalLightComponent>().Color == glm::vec3(1.0f));
		CHECK(sun.GetComponent<DirectionalLightComponent>().CastShadows);
		// It shines from 40 degrees up at the azimuth 20 degrees (from +X toward +Z), no longer the preview sun's direction.
		const glm::vec3 shining = sun.GetComponent<TransformComponent>().Rotation * glm::vec3(0.0f, 0.0f, -1.0f);
		CHECK(Math::IsNearlyEqual(shining, -ProjectTemplates::GetBasic3DSunDirection(), 1e-4f));
		CHECK(Math::IsNearlyEqual(ProjectTemplates::GetBasic3DSunDirection(), GetSkyPresetSunDirection(40.0f, 20.0f), 1e-6f));
		CHECK_FALSE(Math::IsNearlyEqual(ProjectTemplates::GetBasic3DSunDirection(), SceneRenderer::GetPreviewSunDirection(), 1e-3f));
		CHECK(std::asin(ProjectTemplates::GetBasic3DSunDirection().y) == doctest::Approx(glm::radians(40.0f)));

		// The physical atmosphere with the Clear preset's (the component's default) air, its planet's ground as dark as the template's,
		// so no band of a lighter ground shows between the plane's far edge and the sky.
		Entity sky = scene.FindEntityByName("Sky");
		REQUIRE(sky);
		REQUIRE(sky.HasComponent<SkyLightComponent>());
		const SkyLightComponent& skyLight = sky.GetComponent<SkyLightComponent>();
		CHECK(skyLight.Source == SkyLightSource::Atmosphere);
		CHECK(skyLight.AtmosphereDensity == 1.0f);
		CHECK(skyLight.AtmosphereHaze == 1.0f);
		CHECK(skyLight.GroundAlbedo == doctest::Approx(0.15f));

		// A faint height fog: haze over the ground's far reaches, nothing near the camera.
		Entity fog = scene.FindEntityByName("Height Fog");
		REQUIRE(fog);
		REQUIRE(fog.HasComponent<HeightFogComponent>());
		const HeightFogComponent& haze = fog.GetComponent<HeightFogComponent>();
		CHECK(haze.Density == doctest::Approx(0.002f));
		CHECK(haze.HeightFalloff == doctest::Approx(0.1f));
		CHECK(haze.ColorFromSky);
		CHECK(SceneRenderer::FindHeightFog(scene) == &haze);

		Entity ground = scene.FindEntityByName("Ground");
		REQUIRE(ground);
		REQUIRE(ground.HasComponent<MeshRendererComponent>());
		CHECK(ground.GetComponent<MeshRendererComponent>().Mesh == BuiltinAssets::PlaneMesh);
		CHECK(ground.GetComponent<MeshRendererComponent>().Material == groundMaterial);
		// A kilometer across: the ground reaches the horizon.
		CHECK(Math::IsNearlyEqual(ground.GetComponent<TransformComponent>().Scale, glm::vec3(1000.0f, 1.0f, 1000.0f), 1e-6f));
		// A static box collider (no rigid body) under the plane, scaled with it: 1000 x 1000 with its top at y = 0.
		REQUIRE(ground.HasComponent<BoxColliderComponent>());
		CHECK_FALSE(ground.HasComponent<RigidBodyComponent>());
		const BoxColliderComponent& collider = ground.GetComponent<BoxColliderComponent>();
		CHECK(collider.HalfExtents.x * 1000.0f == doctest::Approx(500.0f));
		CHECK(collider.HalfExtents.z * 1000.0f == doctest::Approx(500.0f));
		CHECK(collider.Offset.y + collider.HalfExtents.y == doctest::Approx(0.0f));
		CHECK(collider.HalfExtents.y > 0.0f);

		Entity postProcess = scene.FindEntityByName("Post Process");
		REQUIRE(postProcess);
		REQUIRE(postProcess.HasComponent<PostProcessComponent>());
		// Filmic shows a metered middle gray at display middle gray; the start scene's composition (a bright sky over dark stone)
		// takes +0.25 EV by the samples' rule.
		const PostProcessComponent& look = postProcess.GetComponent<PostProcessComponent>();
		CHECK(look.Tonemapper == TonemapOperator::Filmic);
		CHECK(look.AutoExposure);
		CHECK(look.Exposure == 0.25f);
		// The rest of how a metered gray shows is the component's defaults, which GPU.SceneRenderer.Camera's middle-gray test
		// renders (sRGB 112-124): the metering, the key, the curve's shape, neutral color, the lens vignette, no motion blur.
		const PostProcessComponent defaults;
		CHECK(look.AutoExposureMetering == defaults.AutoExposureMetering);
		CHECK(look.AutoExposureKey == defaults.AutoExposureKey);
		// The highlights' protection is the template's (off in the component's defaults, as scenes saved before it meter): a fire
		// at dusk keeps its flames in range.
		CHECK(look.AutoExposureHighlights == PostProcessComponent::c_TemplateAutoExposureHighlights);
		CHECK(defaults.AutoExposureHighlights == 0.0f);
		CHECK(look.AutoExposureLowPercentile == defaults.AutoExposureLowPercentile);
		CHECK(look.AutoExposureHighPercentile == defaults.AutoExposureHighPercentile);
		CHECK(look.Toe == defaults.Toe);
		CHECK(look.Shoulder == defaults.Shoulder);
		CHECK(look.Contrast == defaults.Contrast);
		CHECK(look.Saturation == defaults.Saturation);
		CHECK(look.WhiteBalanceTemperature == defaults.WhiteBalanceTemperature);
		CHECK(look.WhiteBalanceTint == defaults.WhiteBalanceTint);
		CHECK(look.ColorSlope == defaults.ColorSlope);
		CHECK(look.ColorOffset == defaults.ColorOffset);
		CHECK(look.ColorPower == defaults.ColorPower);
		CHECK(look.Vignette == defaults.Vignette);
		CHECK(look.Bloom == defaults.Bloom);
		CHECK(look.BloomIntensity == defaults.BloomIntensity);
		// Motion blur stays off until the before/after sheet clears it (Docs/Manual/Camera.md, "Motion blur").
		CHECK_FALSE(look.MotionBlur);
		CHECK(postProcess.GetComponent<PostProcessComponent>().AntiAliasing);
		CHECK(postProcess.GetComponent<PostProcessComponent>().AntiAliasingMethod == AntiAliasingMode::TAA);
		CHECK(postProcess.GetComponent<PostProcessComponent>().TAAPreset == TemporalAntiAliasingPreset::Sharp);
	}

	// Drops a dynamic unit box from 2 m above the middle of the scene's ground, in a playing copy of the scene, and returns the
	// height of its center after 120 fixed steps (two seconds).
	float DropUnitBox(const Ref<Scene>& editScene)
	{
		Ref<Scene> scene = Scene::Copy(editScene);
		Entity box = scene->CreateEntity("Crate");
		box.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
		box.AddComponent<RigidBodyComponent>().Type = RigidBodyType::Dynamic;
		box.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.5f);
		scene->OnRuntimeStart(SceneRuntimeMode::Play);
		for (int step = 0; step < 120; step++)
			scene->OnUpdateRuntime(scene->GetSettings().FixedTimestep);
		const float height = scene->GetWorldTransform(box)[3].y;
		scene->OnRuntimeStop();
		return height;
	}

}

TEST_SUITE("Editor.Templates")
{
	TEST_CASE("project.templates lists the templates with a schema")
	{
		TemplateHarness harness;
		const EditorCommand* info = harness.Commands.Find("project.templates");
		REQUIRE(info);
		CHECK(info->Parameters["type"] == "object");
		CHECK(info->Parameters["additionalProperties"] == false);
		CHECK_FALSE(info->Description.empty());

		const nlohmann::json result = harness.Run("project.templates");
		CHECK(result["default"] == "empty");
		REQUIRE(result["templates"].is_array());
		REQUIRE(result["templates"].size() == ProjectTemplates::GetAll().size());
		std::set<std::string> ids;
		for (const nlohmann::json& entry : result["templates"])
		{
			ids.insert(entry["id"].get<std::string>());
			CHECK_FALSE(entry["name"].get<std::string>().empty());
			CHECK_FALSE(entry["description"].get<std::string>().empty());
		}
		CHECK(ids == std::set<std::string> { "empty", "basic3d" });
		CHECK(result["templates"][1]["startScene"] == "Scenes/Main.stscene");
		CHECK(result["templates"][0]["startScene"].is_null());

		// The commands that take a template offer exactly these.
		for (const char* command : { "project.create", "scene.new" })
		{
			CAPTURE(command);
			const EditorCommand* withTemplate = harness.Commands.Find(command);
			REQUIRE(withTemplate);
			const nlohmann::json& options = withTemplate->Parameters["properties"]["template"]["enum"];
			CHECK(std::set<std::string>(options.begin(), options.end()) == ids);
		}
	}

	TEST_CASE("project.create with basic3d saves a lit start scene with exactly six entities")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("Basic3D") / "Lit";
		std::string startScene;
		{
			TemplateHarness harness;
			const nlohmann::json result = harness.Run("project.create",
				{ { "directory", FileSystem::ToUTF8(directory) }, { "name", "Lit" }, { "template", "basic3d" } });
			CHECK(result["template"] == "basic3d");
			REQUIRE(result["startScene"].is_string());
			startScene = result["startScene"].get<std::string>();

			// Saved, set as the project's start scene and open.
			CHECK(FileSystem::IsRegularFile(directory / "Assets" / "Scenes" / "Main.stscene"));
			CHECK(FileSystem::IsRegularFile(directory / "Assets" / "Scenes" / "Main.stscene.meta"));
			CHECK(harness.Context.GetProject()->GetConfig().StartScene == *UUIDFromJson(startScene));
			CHECK(harness.Context.GetSceneHandle() == *UUIDFromJson(startScene));
			CHECK_FALSE(harness.Context.IsSceneModified());
			CHECK(harness.Context.GetEditScene()->GetName() == "Main");
			// The ground has a material of its own in the project: darker and rougher than the default material, so the
			// tops of white boxes stand out against it.
			const AssetHandle ground = FindGroundMaterial(harness.Context);
			REQUIRE(ground.IsValid());
			CHECK(FileSystem::IsRegularFile(directory / "Assets" / "Materials" / "Ground.stmat.meta"));
			const Ref<Material> material = AssetManager::LoadAssetSync<Material>(ground);
			REQUIRE(material);
			CHECK(material->GetProperties().BaseColor.r < 0.3f);
			CHECK(material->GetProperties().Roughness > 0.8f);
			CheckBasic3DScene(*harness.Context.GetEditScene(), ground);
			// The saved document names only registered components and reads back without warnings.
			Tests::CheckSceneFileLoadsCleanly(directory / "Assets" / "Scenes" / "Main.stscene");
			// Nothing to undo: the project starts like this.
			CHECK(harness.Context.GetUndoStack().GetHistory().empty());

			// The editor camera starts with the game's view.
			const EditorCamera& camera = harness.Context.GetViewport().GetCamera();
			CHECK(Math::IsNearlyEqual(camera.GetPosition(), glm::vec3(0.0f, 2.0f, 6.0f), 1e-4f));
			CHECK(Math::IsNearlyEqual(camera.GetTarget(), glm::vec3(0.0f), 1e-4f));

			// Playing looks through the scene's camera: no missing-camera message.
			harness.Run("play.start");
			const std::optional<ViewportView> view = ResolveViewportView(harness.Context, ViewportCameraSource::Automatic, 16.0f / 9.0f);
			REQUIRE(view);
			CHECK(view->FromScene);
			CHECK(view->Notice.empty());
			harness.Run("play.stop");
		}

		// Reopened, the start scene is the same six entities and keeps its camera.
		TemplateHarness harness;
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory) } });
		CHECK(harness.Context.GetSceneHandle() == *UUIDFromJson(startScene));
		CheckBasic3DScene(*harness.Context.GetEditScene(), FindGroundMaterial(harness.Context));
		CHECK(FindGroundMaterial(harness.Context).IsValid());
		CHECK(Math::IsNearlyEqual(harness.Context.GetViewport().GetCamera().GetPosition(), glm::vec3(0.0f, 2.0f, 6.0f), 1e-4f));
	}

	TEST_CASE("project.create and scene.new without a template start empty, as before")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("EmptyTemplate") / "Empty";
		TemplateHarness harness;
		const nlohmann::json result = harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Empty" } });
		CHECK(result["template"] == "empty");
		CHECK(result["startScene"].is_null());
		CHECK_FALSE(harness.Context.GetProject()->GetConfig().StartScene.IsValid());
		CHECK_FALSE(harness.Context.GetSceneHandle().IsValid());
		CHECK(harness.Context.GetEditScene()->GetEntityCount() == 0);
		CHECK_FALSE(FileSystem::Exists(directory / "Assets" / "Scenes"));
		const nlohmann::json camera = harness.Run("camera.get");
		CHECK(camera["yaw"] == 45.0); // The default view

		harness.Run("entity.create", { { "name", "Old" } });
		harness.Run("scene.new", { { "name", "Fresh" }, { "force", true } });
		CHECK(harness.Context.GetEditScene()->GetName() == "Fresh");
		CHECK(harness.Context.GetEditScene()->GetEntityCount() == 0);
		CHECK(harness.Run("camera.get") == camera); // An empty scene keeps the view

		// scene.new with a template fills the new, unsaved scene, and gives the project the ground material it lacks.
		CHECK_FALSE(FindGroundMaterial(harness.Context).IsValid());
		harness.Run("scene.new", { { "name", "Level" }, { "template", "basic3d" } });
		CHECK(harness.Context.GetEditScene()->GetName() == "Level");
		CHECK_FALSE(harness.Context.GetSceneHandle().IsValid());
		const AssetHandle ground = FindGroundMaterial(harness.Context);
		REQUIRE(ground.IsValid());
		CheckBasic3DScene(*harness.Context.GetEditScene(), ground);
		CHECK(Math::IsNearlyEqual(harness.Context.GetViewport().GetCamera().GetPosition(), glm::vec3(0.0f, 2.0f, 6.0f), 1e-4f));
		// The next one uses the same material (the project's, whatever it was changed to), and makes no other.
		harness.Run("scene.new", { { "name", "Level 2" }, { "template", "basic3d" } });
		CheckBasic3DScene(*harness.Context.GetEditScene(), ground);
		CHECK_FALSE(FileSystem::Exists(directory / "Assets" / "Materials" / "Ground (1).stmat"));
		// It also works without a project: the template uses only built-in assets.
		harness.Context.CloseProject();
		harness.Run("scene.new", { { "template", "basic3d" } });
		CheckBasic3DScene(*harness.Context.GetEditScene(), BuiltinAssets::DefaultMaterial);
	}

	TEST_CASE("A dynamic box dropped on the basic3d ground rests on it")
	{
		// The first thing people try with physics: a crate on the ground of a new project. It lands and stays at y = 0.5
		// (its half height) instead of falling through the plane forever.
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("Basic3DPhysics") / "Crates";
		TemplateHarness harness;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Crates" }, { "template", "basic3d" } });
		CHECK(std::abs(DropUnitBox(harness.Context.GetEditScene()) - 0.5f) <= 0.02f);

		// A scene made by scene.new from the template has the same ground.
		harness.Run("scene.new", { { "name", "Level" }, { "template", "basic3d" } });
		CHECK(std::abs(DropUnitBox(harness.Context.GetEditScene()) - 0.5f) <= 0.02f);
	}

	TEST_CASE("Unknown templates are rejected before anything is created")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("UnknownTemplate") / "Nothing";
		TemplateHarness harness;
		EditorCommandResult result = harness.Execute("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Nothing" }, { "template", "racing" } });
		CHECK_FALSE(result.Success);
		CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(result.Error.find("racing") != std::string::npos);
		CHECK(result.Error.find("basic3d") != std::string::npos);
		CHECK_FALSE(FileSystem::Exists(directory));
		CHECK_FALSE(harness.Context.HasProject());

		harness.Run("entity.create", { { "name", "Kept" } });
		result = harness.Execute("scene.new", { { "template", "racing" } });
		CHECK_FALSE(result.Success);
		CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Context.GetEditScene()->FindEntityByName("Kept"));
		result = harness.Execute("scene.new", { { "template", 3 } });
		CHECK_FALSE(result.Success);

		// The context refuses them too.
		std::string error;
		CHECK_FALSE(harness.Context.CreateProject(directory, "Nothing", "racing", &error));
		CHECK_FALSE(error.empty());
		CHECK_FALSE(FileSystem::Exists(directory));
		CHECK_FALSE(harness.Context.NewScene("Other", "racing"));
		CHECK(harness.Context.GetEditScene()->FindEntityByName("Kept"));
	}
}
