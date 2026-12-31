#include <doctest/doctest.h>

#include "Animation/SkinnedArmModel.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCamera.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/SceneBounds.h"
#include "Editor/StreamingView.h"
#include "Editor/ViewportRenderer.h"
#include "TestHelpers.h"

#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/PathTracing.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneGizmos.h>
#include <Strata/Renderer/VoxelClipmap.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/SceneSerializer.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	struct ViewportHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			return result.Value;
		}

		std::string Error(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			EditorCommandResult result = Commands.Execute(Context, name, parameters);
			CHECK_FALSE(result.Success);
			CHECK_FALSE(result.IsPending());
			return result.Error;
		}

		nlohmann::json Snapshot() const
		{
			return SceneSerializer::Serialize(*Context.GetEditScene())["Scene"]["Entities"];
		}
	};

	glm::vec3 ToVec3(const nlohmann::json& json)
	{
		return glm::vec3(json[0].get<float>(), json[1].get<float>(), json[2].get<float>());
	}

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-3f)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	Entity CreateEntity(Scene& scene, const std::string& name, const glm::vec3& translation, const glm::vec3& scale = glm::vec3(1.0f), Entity parent = {})
	{
		Entity entity = parent ? scene.CreateChildEntity(parent, name) : scene.CreateEntity(name);
		entity.GetComponent<TransformComponent>().Translation = translation;
		entity.GetComponent<TransformComponent>().Scale = scale;
		return entity;
	}

	// The fields of a renderer's specification that a capture's renderer switches set (CaptureRendererSwitches::Apply).
	struct SwitchedFields
	{
		bool FadeLevelsOfDetail = false;
		GPUDrivenMode GPUDriven = GPUDrivenMode::Off;
		bool BatchAcrossMaterials = false;
		bool TextureStreaming = false;
		bool SpecularAntiAliasing = false;
		bool VisibilityFeedback = false;
		bool OcclusionCulling = false;
		bool DitherOutput = false;
		bool SpecularEnergyCompensation = false;
		bool HorizonFade = false;
		bool HorizonCut = false;
		bool SpatialReflectionResolve = false;
		bool SpatialReflectionSkips = false;
		bool AmbientOcclusionDepthLevels = false;
		float BounceGain = 0.0f;
		float FXAASubpixel = 0.0f;

		bool operator==(const SwitchedFields&) const = default;
	};

	SwitchedFields ReadSwitchedFields(const SceneRendererSpecification& specification)
	{
		SwitchedFields fields;
		fields.FadeLevelsOfDetail = specification.FadeLevelsOfDetail;
		fields.GPUDriven = specification.GPUDriven;
		fields.BatchAcrossMaterials = specification.BatchAcrossMaterials;
		fields.TextureStreaming = specification.TextureStreaming;
		fields.SpecularAntiAliasing = specification.SpecularAntiAliasing;
		fields.VisibilityFeedback = specification.VisibilityFeedback;
		fields.OcclusionCulling = specification.OcclusionCulling;
		fields.DitherOutput = specification.DitherOutput;
		fields.SpecularEnergyCompensation = specification.SpecularEnergyCompensation;
		fields.HorizonFade = specification.HorizonFade;
		fields.HorizonCut = specification.HorizonCut;
		fields.SpatialReflectionResolve = specification.SpatialReflectionResolve;
		fields.SpatialReflectionSkips = specification.SpatialReflectionSkips;
		fields.AmbientOcclusionDepthLevels = specification.AmbientOcclusionDepthLevels;
		fields.BounceGain = specification.GlobalIllumination.BounceGain;
		fields.FXAASubpixel = specification.FXAASubpixel;
		return fields;
	}

}

TEST_SUITE("Editor.Viewport")
{
	TEST_CASE("Bounds use loaded meshes, placeholders and descendants")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity cube = CreateEntity(scene, "Cube", glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(2.0f));
		cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		Entity light = CreateEntity(scene, "Light", glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(1.0f), cube); // At (5, 0, 0), scaled by 2
		light.AddComponent<PointLightComponent>();

		AABB bounds = SceneBounds::GetEntityBounds(scene, cube, false);
		CHECK(Near(bounds.Min, glm::vec3(4.0f, -1.0f, -1.0f)));
		CHECK(Near(bounds.Max, glm::vec3(6.0f, 1.0f, 1.0f)));
		// The light has no extent of its own: a placeholder box scaled like the entity.
		bounds = SceneBounds::GetEntityBounds(scene, light, false);
		const float extent = SceneBounds::c_PlaceholderExtent * 2.0f;
		CHECK(Near(bounds.Min, glm::vec3(5.0f - extent, -extent, -extent)));

		Entity distant = CreateEntity(scene, "Distant", glm::vec3(0.0f, 0.0f, -20.0f));
		Entity distantChild = CreateEntity(scene, "DistantChild", glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(1.0f), distant);
		bounds = SceneBounds::GetEntityBounds(scene, distant, true);
		CHECK(bounds.Max.y == doctest::Approx(10.0f + SceneBounds::c_PlaceholderExtent));
		const std::vector<Entity> both = { cube, distantChild };
		bounds = SceneBounds::GetEntitiesBounds(scene, both);
		CHECK(bounds.Min.z == doctest::Approx(-20.0f - SceneBounds::c_PlaceholderExtent));
		CHECK(bounds.Max.x == doctest::Approx(6.0f));

		// A character made of a controller (no mesh) is framed by its capsule, upright from its feet whatever its rotation and
		// scale, and an invisible wall by its collider; a mesh among them still decides.
		Entity walker = CreateEntity(scene, "Walker", glm::vec3(10.0f, 0.0f, 0.0f), glm::vec3(3.0f));
		walker.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		CharacterControllerComponent& controller = walker.AddComponent<CharacterControllerComponent>();
		controller.Height = 1.6f;
		controller.Radius = 0.4f;
		bounds = SceneBounds::GetEntityBounds(scene, walker, true);
		CHECK(Near(bounds.Min, glm::vec3(9.6f, 0.0f, -0.4f)));
		CHECK(Near(bounds.Max, glm::vec3(10.4f, 1.6f, 0.4f)));
		Entity wall = CreateEntity(scene, "Wall", glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(2.0f));
		BoxColliderComponent& box = wall.AddComponent<BoxColliderComponent>();
		box.HalfExtents = glm::vec3(1.0f, 2.0f, 0.25f);
		box.Offset = glm::vec3(0.0f, 2.0f, 0.0f);
		bounds = SceneBounds::GetEntityBounds(scene, wall, false);
		CHECK(Near(bounds.Min, glm::vec3(-2.0f, 0.0f, 9.5f)));
		CHECK(Near(bounds.Max, glm::vec3(2.0f, 8.0f, 10.5f)));
		Entity body = CreateEntity(scene, "Body", glm::vec3(0.0f), glm::vec3(1.0f), walker);
		body.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		bounds = SceneBounds::GetEntityBounds(scene, walker, true);
		CHECK(bounds.Max.y < 1.6f); // The body's cube (scaled by 3, turned), not the capsule
		walker.SetActive(false);
		wall.SetActive(false);

		// Inactive entities do not count for the whole scene.
		distant.SetActive(false);
		bounds = SceneBounds::GetSceneBounds(scene);
		CHECK(bounds.Min.z == doctest::Approx(-1.0f));
		CHECK_FALSE(SceneBounds::GetEntityBounds(scene, Entity(), true).IsValid());
		Scene empty;
		CHECK_FALSE(SceneBounds::GetSceneBounds(empty).IsValid());
	}

	TEST_CASE("camera.get and camera.set change the view without touching the scene or the history")
	{
		ViewportHarness harness;
		harness.Run("entity.create", { { "name", "Keep" } });
		const nlohmann::json scene = harness.Snapshot();
		const size_t history = harness.Context.GetUndoStack().GetHistory().size();

		nlohmann::json camera = harness.Run("camera.get");
		for (const char* key : { "position", "target", "forward", "yaw", "pitch", "distance", "fov", "near", "far", "flySpeed" })
			CHECK(camera.contains(key));

		camera = harness.Run("camera.set", { { "position", { 0, 5, 10 } }, { "target", { 0, 0, 0 } } });
		CHECK(Near(ToVec3(camera["position"]), glm::vec3(0.0f, 5.0f, 10.0f)));
		CHECK(Near(ToVec3(camera["target"]), glm::vec3(0.0f)));
		CHECK(camera["yaw"].get<float>() == doctest::Approx(0.0f));
		CHECK(camera["distance"].get<float>() == doctest::Approx(std::sqrt(125.0f)));

		// Angles orbit around the target; the distance moves along the view.
		camera = harness.Run("camera.set", { { "yaw", 90 }, { "pitch", 0 }, { "distance", 4 } });
		CHECK(Near(ToVec3(camera["position"]), glm::vec3(4.0f, 0.0f, 0.0f)));
		CHECK(Near(ToVec3(camera["forward"]), glm::vec3(-1.0f, 0.0f, 0.0f)));

		// A position or target alone moves the camera, keeping the orientation.
		camera = harness.Run("camera.set", { { "target", { 1, 2, 3 } } });
		CHECK(Near(ToVec3(camera["position"]), glm::vec3(5.0f, 2.0f, 3.0f)));
		camera = harness.Run("camera.set", { { "position", { 0, 0, 0 } }, { "fov", 45 }, { "near", 0.5 }, { "far", 100 }, { "flySpeed", 3 } });
		CHECK(Near(ToVec3(camera["target"]), glm::vec3(-4.0f, 0.0f, 0.0f)));
		CHECK(camera["fov"] == 45.0);
		CHECK(camera["near"] == 0.5);
		CHECK(camera["far"] == 100.0);
		CHECK(camera["flySpeed"] == 3.0);
		CHECK(harness.Run("camera.get") == camera);

		// Invalid requests change nothing.
		CHECK(harness.Error("camera.set", { { "position", { 1, 1, 1 } }, { "target", { 1, 1, 1 } } }).find("apart") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "position", { 0, 0, 0 } }, { "target", { 3e6, 0, 0 } } }).find("apart") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "position", { 1, 1, 1 } }, { "target", { 0, 0, 0 } }, { "yaw", 3 } }).find("either") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "near", 200 } }).find("below far") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "fov", 0 } }).find("'fov'") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "pitch", 90 } }).find("'pitch'") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "position", { 1, 2 } } }).find("'position'") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "target", { 1, 2, "3" } } }).find("'target'") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "distance", "far" } }).find("'distance'") != std::string::npos);
		CHECK(harness.Run("camera.get") == camera);

		CHECK(harness.Snapshot() == scene);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == history);
		CHECK_FALSE(harness.Context.GetUndoStack().CanRedo());
	}

	TEST_CASE("camera.set takes axis views, the projection and the rotation lock")
	{
		ViewportHarness harness;
		nlohmann::json camera = harness.Run("camera.get");
		CHECK(camera["projection"] == "perspective");
		CHECK(camera["axis"] == "free");
		CHECK(camera["locked"] == false);

		// An axis view looks along its axis around the target and turns the view orthographic (Auto Perspective).
		camera = harness.Run("camera.set", { { "target", { 1, 0, 0 } }, { "axis", "top" } });
		CHECK(camera["axis"] == "top");
		CHECK(camera["projection"] == "orthographic");
		CHECK(Near(ToVec3(camera["forward"]), glm::vec3(0.0f, -1.0f, 0.0f)));
		CHECK(camera["pitch"] == -90.0);
		CHECK(camera["orthographicHeight"].get<float>() == doctest::Approx(2.0f * camera["distance"].get<float>() * std::tan(glm::radians(30.0f))));
		// A projection given decides instead.
		camera = harness.Run("camera.set", { { "axis", "front" }, { "projection", "perspective" }, { "locked", true } });
		CHECK(camera["axis"] == "front");
		CHECK(camera["projection"] == "perspective");
		CHECK(camera["locked"] == true);
		// Yaw and pitch leave the axis view.
		camera = harness.Run("camera.set", { { "yaw", 30 }, { "pitch", -10 } });
		CHECK(camera["axis"] == "free");

		const nlohmann::json before = harness.Run("camera.get");
		CHECK(harness.Error("camera.set", { { "axis", "top" }, { "yaw", 10 } }).find("axis") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "axis", "diagonal" } }).find("'axis'") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "projection", "fisheye" }, { "fov", 30 } }).find("'projection'") != std::string::npos);
		CHECK(harness.Error("camera.set", { { "locked", "yes" } }).find("'locked'") != std::string::npos);
		CHECK(harness.Run("camera.get") == before);
	}

	TEST_CASE("camera.focus frames entities or the whole scene")
	{
		ViewportHarness harness;
		CHECK(harness.Error("camera.focus").find("Nothing to frame") != std::string::npos);

		const std::string first = harness.Run("entity.create", { { "name", "First" },
			{ "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } })["id"].get<std::string>();
		const std::string second = harness.Run("entity.create", { { "name", "Second" },
			{ "components", { { "Transform", { { "Translation", { 30, 0, 0 } } } }, { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } })["id"].get<std::string>();
		const nlohmann::json before = harness.Run("camera.get");

		nlohmann::json camera = harness.Run("camera.focus", { { "entities", { second } } });
		CHECK(Near(ToVec3(camera["target"]), glm::vec3(30.0f, 0.0f, 0.0f)));
		CHECK(camera["yaw"] == before["yaw"]);
		CHECK(camera["pitch"] == before["pitch"]);
		const float single = camera["distance"].get<float>();

		camera = harness.Run("camera.focus");
		CHECK(Near(ToVec3(camera["target"]), glm::vec3(15.0f, 0.0f, 0.0f)));
		CHECK(camera["distance"].get<float>() > single);
		camera = harness.Run("camera.focus", { { "entities", { first, second } } });
		CHECK(Near(ToVec3(camera["target"]), glm::vec3(15.0f, 0.0f, 0.0f)));

		CHECK(harness.Error("camera.focus", { { "entities", nlohmann::json::array() } }).find("'entities'") != std::string::npos);
		CHECK(harness.Error("camera.focus", { { "entities", { "00000000000000AB" } } }).find("no entity") != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == 2); // The two entities only
	}

	TEST_CASE("viewport.capture validates its parameters before needing a GPU")
	{
		ViewportHarness harness;
		CHECK(harness.Error("viewport.capture", { { "camera", "game" } }).find("'camera'") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "width", 8 } }).find("'width'") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "height", 100000 } }).find("'height'") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "path", "Capture.jpg" } }).find(".png") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "path", "" } }).find("empty") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "path", "Capture.png" } }).find("no project is open") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "overwrite", 1 } }).find("'overwrite'") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "overlays", "yes" } }).find("'overlays'") != std::string::npos);
	}

	TEST_CASE("A capture's incomplete list names each wait that ran out, and nothing for a settled picture")
	{
		// The fields of a settled capture's result and its frame's statistics.
		const nlohmann::json settled = { { "pendingAssets", 0 }, { "texturesBelowWanted", 0 }, { "stalePoses", 0 }, { "pendingTextGlyphs", 0 },
			{ "ui", { { "pendingGlyphs", 0 } } }, { "localShadowViewsPending", 0 }, { "reflectionProbesPending", 0 },
			{ "renderStats", { { "deferredInstanceBytes", 0 } } }, { "previewLighting", false }, { "debugView", nlohmann::json::object() } };
		SceneRendererStats settledStats;
		settledStats.PreExposureSettled = true;
		settledStats.GlobalIlluminationSettled = true;
		settledStats.TemporalAntiAliasing = false;
		settledStats.TemporalFrames = 0;
		settledStats.ScreenSpaceReflectionsPending = false;
		CHECK(ListIncompleteCapture(settled, settledStats) == nlohmann::json::array());

		using Change = std::function<void(nlohmann::json& result, SceneRendererStats& stats)>;
		const std::pair<const char*, Change> cases[] = {
			{ "/pendingAssets", [](nlohmann::json& result, SceneRendererStats&) { result["pendingAssets"] = 2; } },
			{ "/texturesBelowWanted", [](nlohmann::json& result, SceneRendererStats&) { result["texturesBelowWanted"] = 1; } },
			{ "/stalePoses", [](nlohmann::json& result, SceneRendererStats&) { result["stalePoses"] = 1; } },
			{ "/pendingTextGlyphs", [](nlohmann::json& result, SceneRendererStats&) { result["pendingTextGlyphs"] = 3; } },
			{ "/ui/pendingGlyphs", [](nlohmann::json& result, SceneRendererStats&) { result["ui"]["pendingGlyphs"] = 1; } },
			{ "/localShadowViewsPending", [](nlohmann::json& result, SceneRendererStats&) { result["localShadowViewsPending"] = 1; } },
			{ "/reflectionProbesPending", [](nlohmann::json& result, SceneRendererStats&) { result["reflectionProbesPending"] = 1; } },
			{ "/renderStats/deferredInstanceBytes", [](nlohmann::json& result, SceneRendererStats&) { result["renderStats"]["deferredInstanceBytes"] = 64; } },
			{ "/preExposureSettled", [](nlohmann::json&, SceneRendererStats& stats) { stats.PreExposureSettled = false; } },
			{ "/globalIlluminationSettled", [](nlohmann::json&, SceneRendererStats& stats) { stats.GlobalIlluminationSettled = false; } },
			{ "/previewLighting", [](nlohmann::json& result, SceneRendererStats&) { result["previewLighting"] = true; } },
			{ "/temporalFrames", [](nlohmann::json&, SceneRendererStats& stats)
				{
					stats.TemporalAntiAliasing = true;
					stats.TemporalFrames = c_TemporalSettleFrames - 1;
				} },
			{ "/screenSpaceReflectionsPending", [](nlohmann::json&, SceneRendererStats& stats) { stats.ScreenSpaceReflectionsPending = true; } },
			{ "/tracedReflectionsPending", [](nlohmann::json&, SceneRendererStats& stats) { stats.TracedReflectionsPending = true; } },
			{ "/debugView/shadows/complete", [](nlohmann::json& result, SceneRendererStats&) { result["debugView"] = { { "shadows", { { "complete", false } } } }; } },
			{ "/debugView/lightingPending", [](nlohmann::json& result, SceneRendererStats&) { result["debugView"] = { { "lightingPending", true } }; } },
			{ "/notice", [](nlohmann::json& result, SceneRendererStats&) { result["notice"] = "The scene has no camera: the editor camera's view"; } } };
		for (const auto& entry : cases)
		{
			const std::string pointer = entry.first;
			CAPTURE(pointer);
			nlohmann::json result = settled;
			SceneRendererStats stats = settledStats;
			entry.second(result, stats);
			CHECK(ListIncompleteCapture(result, stats) == nlohmann::json::array({ pointer }));
		}

		// The temporal history counts only under TAA, until its frames settled; the views' fields only when they say so.
		SceneRendererStats temporal = settledStats;
		temporal.TemporalAntiAliasing = true;
		temporal.TemporalFrames = c_TemporalSettleFrames;
		CHECK(ListIncompleteCapture(settled, temporal) == nlohmann::json::array());
		temporal.TemporalAntiAliasing = false;
		temporal.TemporalFrames = 1;
		CHECK(ListIncompleteCapture(settled, temporal) == nlohmann::json::array());
		nlohmann::json views = settled;
		views["debugView"] = { { "shadows", { { "complete", true } } }, { "lightingPending", false } };
		CHECK(ListIncompleteCapture(views, settledStats) == nlohmann::json::array());
		// A prefab in prefab edit mode is lit by the preview sun and sky by design: that picture is complete.
		nlohmann::json prefab = settled;
		prefab["previewLighting"] = true;
		prefab["prefabEdit"] = true;
		CHECK(ListIncompleteCapture(prefab, settledStats) == nlohmann::json::array());
		prefab["prefabEdit"] = false;
		CHECK(ListIncompleteCapture(prefab, settledStats) == nlohmann::json::array({ "/previewLighting" }));
		// Several at once, each named.
		nlohmann::json several = settled;
		several["pendingAssets"] = 1;
		several["notice"] = "No camera";
		SceneRendererStats unsettled = settledStats;
		unsettled.PreExposureSettled = false;
		CHECK(ListIncompleteCapture(several, unsettled) == nlohmann::json { "/pendingAssets", "/preExposureSettled", "/notice" });
	}

	TEST_CASE("Each renderer switch of a capture sets its own field of the renderer's specification and no other")
	{
		// Applied over a specification of the defaults: what the switch should change there.
		using Fields = SwitchedFields;
		const auto read = ReadSwitchedFields;
		const SceneRendererSpecification defaults;
		const Fields base = read(defaults);
		const std::pair<nlohmann::json, std::function<void(Fields&)>> cases[] = {
			{ { { "FadeLevelsOfDetail", !defaults.FadeLevelsOfDetail } }, [](Fields& fields) { fields.FadeLevelsOfDetail = !fields.FadeLevelsOfDetail; } },
			{ { { "GPUDriven", false } }, [](Fields& fields) { fields.GPUDriven = GPUDrivenMode::Off; } },
			{ { { "BatchAcrossMaterials", !defaults.BatchAcrossMaterials } }, [](Fields& fields) { fields.BatchAcrossMaterials = !fields.BatchAcrossMaterials; } },
			{ { { "TextureStreaming", !defaults.TextureStreaming } }, [](Fields& fields) { fields.TextureStreaming = !fields.TextureStreaming; } },
			{ { { "SpecularAntiAliasing", !defaults.SpecularAntiAliasing } }, [](Fields& fields) { fields.SpecularAntiAliasing = !fields.SpecularAntiAliasing; } },
			{ { { "VisibilityFeedback", !defaults.VisibilityFeedback } }, [](Fields& fields) { fields.VisibilityFeedback = !fields.VisibilityFeedback; } },
			{ { { "OcclusionCulling", !defaults.OcclusionCulling } }, [](Fields& fields) { fields.OcclusionCulling = !fields.OcclusionCulling; } },
			{ { { "DitherOutput", !defaults.DitherOutput } }, [](Fields& fields) { fields.DitherOutput = !fields.DitherOutput; } },
			{ { { "SpecularEnergyCompensation", !defaults.SpecularEnergyCompensation } },
				[](Fields& fields) { fields.SpecularEnergyCompensation = !fields.SpecularEnergyCompensation; } },
			{ { { "HorizonFade", !defaults.HorizonFade } }, [](Fields& fields) { fields.HorizonFade = !fields.HorizonFade; } },
			{ { { "HorizonCut", !defaults.HorizonCut } }, [](Fields& fields) { fields.HorizonCut = !fields.HorizonCut; } },
			{ { { "SpatialReflectionResolve", !defaults.SpatialReflectionResolve } },
				[](Fields& fields) { fields.SpatialReflectionResolve = !fields.SpatialReflectionResolve; } },
			{ { { "SpatialReflectionSkips", !defaults.SpatialReflectionSkips } }, [](Fields& fields) { fields.SpatialReflectionSkips = !fields.SpatialReflectionSkips; } },
			{ { { "AmbientOcclusionDepthLevels", !defaults.AmbientOcclusionDepthLevels } },
				[](Fields& fields) { fields.AmbientOcclusionDepthLevels = !fields.AmbientOcclusionDepthLevels; } },
			{ { { "GlobalIlluminationBounceGain", 0.25 } }, [](Fields& fields) { fields.BounceGain = 0.25f; } },
			{ { { "FXAASubpixel", SceneRendererSpecification::c_WideFXAASubpixel } },
				[](Fields& fields) { fields.FXAASubpixel = SceneRendererSpecification::c_WideFXAASubpixel; } } };
		for (const auto& entry : cases)
		{
			const std::string text = entry.first.dump();
			CAPTURE(text);
			std::string error;
			const std::optional<CaptureRendererSwitches> switches = CaptureRendererSwitches::FromJson(entry.first, &error);
			REQUIRE_MESSAGE(switches.has_value(), error);
			CHECK(switches->IsSet());
			CHECK(switches->ToJson() == entry.first);
			SceneRendererSpecification specification = defaults;
			switches->Apply(specification);
			Fields expected = base;
			entry.second(expected);
			REQUIRE(expected != base);
			CHECK(read(specification) == expected);
		}
		// GPUDriven true is the GPU-driven path where the device has it, also over a specification on the CPU path.
		SceneRendererSpecification cpuPath = defaults;
		cpuPath.GPUDriven = GPUDrivenMode::Off;
		CaptureRendererSwitches gpuDriven;
		gpuDriven.GPUDriven = true;
		gpuDriven.Apply(cpuPath);
		CHECK(cpuPath.GPUDriven == GPUDrivenMode::Auto);
		// No switch changes nothing.
		SceneRendererSpecification untouched = defaults;
		CaptureRendererSwitches {}.Apply(untouched);
		CHECK(read(untouched) == base);
		CHECK_FALSE(CaptureRendererSwitches {}.IsSet());
	}

	TEST_CASE("Output paths resolve against the project and never replace files by accident")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("OutputPaths");
		ViewportHarness harness;
		std::string error;
		auto resolve = [&](std::string_view path, bool overwrite = false)
		{
			error.clear();
			return CommandUtils::ResolveOutputPath(harness.Context, path, ".png", overwrite, &error);
		};

		// Without a project only absolute paths work: the editor's working directory means nothing to a client.
		CHECK_FALSE(resolve("Shot.png"));
		CHECK(error.find("no project") != std::string::npos);
		const std::filesystem::path absolute = directory / "Elsewhere" / "Shot.png";
		CHECK(resolve(FileSystem::ToUTF8(absolute)) == absolute.lexically_normal());

		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
		const std::filesystem::path projectDirectory = harness.Context.GetProject()->GetProjectDirectory();
		CHECK(resolve("Captures/Shot.png") == (projectDirectory / "Captures" / "Shot.png").lexically_normal());
		CHECK(resolve("Captures/../Shot.PNG") == (projectDirectory / "Shot.PNG").lexically_normal());

		// Network and device paths, paths that are neither relative nor fully absolute, reserved device names and other
		// extensions are refused.
		for (const char* refused : { "\\\\server\\share\\Shot.png", "//server/share/Shot.png", "\\\\?\\C:\\Shot.png", "\\\\.\\NUL.png", "NUL.png",
			"Captures/con.png", "com1.png", "Captures/LPT9.dump.png", "Shot.jpg", "Shot" })
		{
			CAPTURE(refused);
			CHECK_FALSE(resolve(refused));
			CHECK_FALSE(error.empty());
		}
#if defined(ST_PLATFORM_WINDOWS)
		CHECK_FALSE(resolve("C:Shot.png"));   // Relative to the drive's current folder
		CHECK_FALSE(resolve("\\Shot.png")); // On the current drive
#endif

		// An existing file is replaced only on request; a folder never.
		REQUIRE(FileSystem::WriteText(projectDirectory / "Existing.png", "old"));
		CHECK_FALSE(resolve("Existing.png"));
		CHECK(error.find("overwrite") != std::string::npos);
		CHECK(resolve("Existing.png", true) == (projectDirectory / "Existing.png").lexically_normal());
		REQUIRE(FileSystem::CreateDirectories(projectDirectory / "Folder.png"));
		CHECK_FALSE(resolve("Folder.png", true));
		CHECK(error.find("not a regular file") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "path", "Existing.png" } }).find("overwrite") != std::string::npos);
	}

	TEST_CASE("The view follows the play state")
	{
		ViewportHarness harness;
		EditorContext& context = harness.Context;
		std::string error;

		std::optional<ViewportView> view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.5f);
		REQUIRE(view);
		CHECK_FALSE(view->FromScene);
		CHECK(view->EditorOverlays);
		CHECK(view->Notice.empty());
		CHECK(view->Camera.View == context.GetViewport().GetCamera().GetViewMatrix());
		CHECK_FALSE(ResolveViewportView(context, ViewportCameraSource::Scene, 1.5f, &error));
		CHECK(error.find("Primary") != std::string::npos);

		// Playing without a camera falls back to the editor camera, with a notice.
		REQUIRE(context.Play());
		view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.5f);
		REQUIRE(view);
		CHECK_FALSE(view->FromScene);
		CHECK_FALSE(view->Notice.empty());
		context.Stop();

		// With a primary camera, playing looks through it; simulating and editing keep the editor camera.
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", nlohmann::json::object() }, { "Transform", { { "Translation", { 0, 1, 7 } } } } } } });
		view = ResolveViewportView(context, ViewportCameraSource::Scene, 1.5f);
		REQUIRE(view);
		CHECK(view->FromScene);
		CHECK_FALSE(view->EditorOverlays);
		CHECK(Near(view->Camera.Position, glm::vec3(0.0f, 1.0f, 7.0f)));
		REQUIRE(context.Play());
		view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.5f);
		REQUIRE(view);
		CHECK(view->FromScene);
		view = ResolveViewportView(context, ViewportCameraSource::Editor, 1.5f);
		REQUIRE(view);
		CHECK_FALSE(view->FromScene);
		context.Stop();
		REQUIRE(context.Simulate());
		view = ResolveViewportView(context, ViewportCameraSource::Automatic, 1.5f);
		REQUIRE(view);
		CHECK_FALSE(view->FromScene);
		context.Stop();
	}

	TEST_CASE("The viewport image maps UI positions to framebuffer pixels")
	{
		ViewportImageArea area;
		area.Min = glm::vec2(100.0f, 40.0f);
		area.Size = glm::vec2(320.5f, 180.0f);
		CHECK(area.GetPixelSize() == glm::uvec2(320, 180));
		CHECK(area.ToPixel(glm::vec2(100.0f, 40.0f)) == glm::uvec2(0, 0));
		CHECK(area.ToPixel(glm::vec2(420.0f, 219.5f)) == glm::uvec2(319, 179)); // The remainder of the last pixel
		CHECK_FALSE(area.ToPixel(glm::vec2(99.9f, 50.0f)));
		CHECK_FALSE(area.ToPixel(glm::vec2(420.5f, 50.0f)));
		CHECK_FALSE(area.ToPixel(glm::vec2(200.0f, 220.0f)));

		// A Retina display has two pixels per unit: the image is rendered at twice the size and positions scale with it.
		area.PixelScale = glm::vec2(2.0f);
		CHECK(area.GetPixelSize() == glm::uvec2(641, 360));
		CHECK(area.ToPixel(glm::vec2(110.25f, 45.75f)) == glm::uvec2(20, 11));
		CHECK(area.ToPixel(glm::vec2(420.4f, 219.9f)) == glm::uvec2(640, 359));

		// Viewports have no scale of their own without multi-viewport support: the display's applies (Retina: 2).
		CHECK(ViewportImageArea::ChoosePixelScale(glm::vec2(0.0f), glm::vec2(2.0f)) == glm::vec2(2.0f));
		CHECK(ViewportImageArea::ChoosePixelScale(glm::vec2(1.5f), glm::vec2(2.0f)) == glm::vec2(1.5f));
		CHECK(ViewportImageArea::ChoosePixelScale(glm::vec2(0.0f), glm::vec2(0.0f)) == glm::vec2(1.0f));
		CHECK(ViewportImageArea::ChoosePixelScale(glm::vec2(-1.0f), glm::vec2(std::nanf(""))) == glm::vec2(1.0f));

		// Empty or degenerate areas have no pixels.
		area.Size = glm::vec2(0.0f, 10.0f);
		CHECK(area.GetPixelSize().x == 0);
		CHECK_FALSE(area.ToPixel(area.Min));
		area.Size = glm::vec2(10.0f);
		area.PixelScale = glm::vec2(std::numeric_limits<float>::infinity());
		CHECK(area.GetPixelSize() == glm::uvec2(0));
	}

	TEST_CASE("Only a playing game takes the input, and edit shortcuts stay off meanwhile")
	{
		EditorContext context(EditorContextSpecification { false });
		CHECK(context.AcceptsEditShortcuts());
		context.SetGameInputActive(true); // Editing: there is no game to receive input
		CHECK_FALSE(context.IsGameInputActive());
		CHECK(context.AcceptsEditShortcuts());

		REQUIRE(context.Simulate());
		context.SetGameInputActive(true); // Simulating runs no game logic
		CHECK_FALSE(context.IsGameInputActive());
		context.Stop();

		REQUIRE(context.Play());
		context.SetGameInputActive(true);
		CHECK(context.IsGameInputActive());
		CHECK_FALSE(context.AcceptsEditShortcuts());
		context.SetGameInputActive(false); // The game view lost focus
		CHECK(context.AcceptsEditShortcuts());
		context.SetGameInputActive(true);
		context.Stop(); // Stopping ends the game's input
		CHECK_FALSE(context.IsGameInputActive());
		CHECK(context.AcceptsEditShortcuts());
	}

	TEST_CASE("Clicks select, toggle, add and clear")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity a = scene.CreateEntity("A");
		Entity b = scene.CreateEntity("B");

		EditorViewport::ApplyPick(context, a, ViewportPickMode::Replace);
		CHECK(context.GetSelection() == std::vector<UUID> { a.GetUUID() });
		EditorViewport::ApplyPick(context, b, ViewportPickMode::Add);
		CHECK(context.GetSelection() == std::vector<UUID> { a.GetUUID(), b.GetUUID() });
		EditorViewport::ApplyPick(context, a, ViewportPickMode::Add); // Becomes the primary selection
		CHECK(context.GetPrimarySelection() == a);
		EditorViewport::ApplyPick(context, a, ViewportPickMode::Toggle);
		CHECK(context.GetSelection() == std::vector<UUID> { b.GetUUID() });
		EditorViewport::ApplyPick(context, a, ViewportPickMode::Toggle);
		CHECK(context.GetSelection().size() == 2);

		// Empty space: only a plain click clears.
		EditorViewport::ApplyPick(context, Entity(), ViewportPickMode::Toggle);
		EditorViewport::ApplyPick(context, Entity(), ViewportPickMode::Add);
		CHECK(context.GetSelection().size() == 2);
		EditorViewport::ApplyPick(context, Entity(), ViewportPickMode::Replace);
		CHECK(context.GetSelection().empty());

		// Entities of another scene are treated as empty space.
		Scene other;
		Entity stranger = other.CreateEntity("Stranger");
		context.Select(a.GetUUID());
		EditorViewport::ApplyPick(context, stranger, ViewportPickMode::Replace);
		CHECK(context.GetSelection().empty());

		// Without a renderer nothing can be picked.
		CHECK_FALSE(context.GetViewport().GetView(1).RequestPick(glm::uvec2(1, 1), glm::uvec2(64, 64), ViewportPickMode::Replace));
		CHECK_FALSE(context.GetViewport().IsPickPending());
	}

	TEST_CASE("Viewport settings round trip and reject invalid values")
	{
		ViewportSettings settings;
		settings.ShowGrid = false;
		settings.ShowStats = true;
		settings.DebugView = ViewportDebugView::LOD;
		settings.Quality = ViewportQuality::Ultra;
		ViewportSettings restored;
		std::string error;
		REQUIRE_MESSAGE(restored.FromJson(settings.ToJson(), &error), error);
		CHECK(restored.ToJson() == settings.ToJson());
		CHECK_FALSE(restored.ShowGrid);
		CHECK(restored.DebugView == ViewportDebugView::LOD);
		CHECK(settings.ToJson()["DebugView"] == "lod");
		CHECK(restored.Quality == ViewportQuality::Ultra);
		CHECK(settings.ToJson()["Quality"] == "ultra");
		CHECK(ViewportSettings().ToJson()["Quality"] == "project");
		settings.DebugView = ViewportDebugView::Mip;
		REQUIRE_MESSAGE(restored.FromJson(settings.ToJson(), &error), error);
		CHECK(restored.DebugView == ViewportDebugView::Mip);
		CHECK(settings.ToJson()["DebugView"] == "mip");
		settings.DebugView = ViewportDebugView::Motion;
		REQUIRE_MESSAGE(restored.FromJson(settings.ToJson(), &error), error);
		CHECK(restored.DebugView == ViewportDebugView::Motion);
		CHECK(settings.ToJson()["DebugView"] == "motion");
		settings.DebugView = ViewportDebugView::Shadows;
		REQUIRE_MESSAGE(restored.FromJson(settings.ToJson(), &error), error);
		CHECK(restored.DebugView == ViewportDebugView::Shadows);
		CHECK(settings.ToJson()["DebugView"] == "shadows");
		// The tools' keys are ViewportToolSettings': not written, and left alone when read.
		CHECK_FALSE(settings.ToJson().contains("Gizmo"));
		CHECK(restored.FromJson({ { "Gizmo", "Move" }, { "ShowStats", false } }, &error));
		CHECK_FALSE(restored.ShowStats);
		restored.ShowStats = true;

		const nlohmann::json before = restored.ToJson();
		for (const nlohmann::json& invalid : { nlohmann::json("x"), nlohmann::json { { "ShowGrid", 1 } }, nlohmann::json { { "DebugView", "LOD" } },
			nlohmann::json { { "DebugView", 1 } }, nlohmann::json { { "ShowStats", false }, { "Quality", "big" } }, nlohmann::json { { "Quality", "extreme" } },
			nlohmann::json { { "Quality", "Ultra" } }, nlohmann::json { { "Quality", 3 } } })
		{
			CAPTURE(invalid.dump());
			CHECK_FALSE(restored.FromJson(invalid, &error));
			CHECK(restored.ToJson() == before);
		}
	}

	TEST_CASE("Viewport tool settings round trip in the flat settings object and reject invalid values")
	{
		ViewportToolSettings settings;
		settings.Gizmo = GizmoOperation::Rotate;
		settings.Space = GizmoSpace::Local;
		settings.Snap = true;
		settings.TranslateSnap = 0.25f;
		settings.RotateSnap = 45.0f;
		settings.ScaleSnap = 0.5f;
		settings.EditPose = AnimationEditPose::ClipStart;
		settings.GameView = { GameViewMode::Custom, 800, 600 };
		nlohmann::json json = ViewportSettings().ToJson();
		settings.WriteJson(json);
		// One flat object with the view settings' keys.
		CHECK(json["ShowGrid"] == true);
		CHECK(json["Gizmo"] == "Rotate");
		CHECK(json["GameView"] == nlohmann::json { { "Mode", "custom" }, { "Width", 800 }, { "Height", 600 } });
		CHECK(json["EditPose"] == "clipStart");
		// The theme's colors are the editor's, never saved with the project.
		CHECK_FALSE(json.contains("SelectionColor"));
		CHECK_FALSE(json.contains("Placement"));
		CHECK_FALSE(json.contains("DebugColors"));

		ViewportToolSettings restored;
		restored.SelectionColor = glm::vec4(0.25f, 0.5f, 0.75f, 1.0f);
		std::string error;
		REQUIRE_MESSAGE(restored.ReadJson(json, &error), error);
		nlohmann::json written = nlohmann::json::object();
		restored.WriteJson(written);
		nlohmann::json expected = nlohmann::json::object();
		settings.WriteJson(expected);
		CHECK(written == expected);
		CHECK(restored.Snap);
		CHECK(restored.GameView.Width == 800);
		CHECK(restored.SelectionColor == glm::vec4(0.25f, 0.5f, 0.75f, 1.0f));

		for (const nlohmann::json& invalid : { nlohmann::json("x"), nlohmann::json { { "Snap", "yes" } }, nlohmann::json { { "Gizmo", "Move" } },
			nlohmann::json { { "Space", "Global" } }, nlohmann::json { { "RotateSnap", 0 } }, nlohmann::json { { "TranslateSnap", 1e9 } },
			nlohmann::json { { "ScaleSnap", -1 } }, nlohmann::json { { "ScaleSnap", 1e300 } }, nlohmann::json { { "Snap", false }, { "ScaleSnap", "big" } },
			nlohmann::json { { "EditPose", "Rest" } }, nlohmann::json { { "GameView", 3 } }, nlohmann::json { { "GameView", { { "Mode", "8:5" } } } },
			nlohmann::json { { "GameView", { { "Width", 2 } } } }, nlohmann::json { { "GameView", { { "Depth", 2 } } } } })
		{
			CAPTURE(invalid.dump());
			CHECK_FALSE(restored.ReadJson(invalid, &error));
			nlohmann::json after = nlohmann::json::object();
			restored.WriteJson(after);
			CHECK(after == expected);
		}
		// The view settings' keys are not its own.
		CHECK(restored.ReadJson({ { "ShowGrid", 3 }, { "Quality", "extreme" } }, &error));
	}

	TEST_CASE("The snap targets, base and alignment round trip; files from 0.9.0 load their step and older editors read it")
	{
		ViewportToolSettings settings;
		settings.SnapTo = { SnapTarget::Vertex, SnapTarget::EdgeCenter, SnapTarget::Cursor };
		settings.SnapWith = SnapBase::Median;
		settings.AlignToSurface = true;
		nlohmann::json json = nlohmann::json::object();
		settings.WriteJson(json);
		CHECK(json["SnapTargets"] == nlohmann::json::array({ "Vertex", "EdgeCenter", "Cursor" }));
		// Without a step older editors read the default one.
		CHECK(json["SnapTo"] == "Increment");
		CHECK(json["SnapBase"] == "Median");
		CHECK(json["AlignToSurface"] == true);
		ViewportToolSettings restored;
		std::string error;
		REQUIRE_MESSAGE(restored.ReadJson(json, &error), error);
		CHECK(restored.SnapTo == settings.SnapTo);
		CHECK_FALSE(restored.SnapTo.GetStep());
		CHECK(restored.SnapWith == SnapBase::Median);
		CHECK(restored.AlignToSurface);

		// A step with elements saves the step for older editors.
		settings.SnapTo = { SnapTarget::Grid, SnapTarget::Surface };
		settings.WriteJson(json);
		CHECK(json["SnapTo"] == "Grid");
		CHECK(json["SnapTargets"] == nlohmann::json::array({ "Grid", "Surface" }));

		// 0.9.0 wrote the step alone.
		ViewportToolSettings old;
		REQUIRE_MESSAGE(old.ReadJson({ { "Snap", true }, { "SnapTo", "Grid" } }, &error), error);
		CHECK(old.SnapTo == SnapTargets { SnapTarget::Grid });
		CHECK(old.SnapWith == SnapBase::Closest);
		CHECK_FALSE(old.AlignToSurface);

		for (const nlohmann::json& invalid : { nlohmann::json { { "SnapTo", "Vertex" } }, nlohmann::json { { "SnapTargets", "Vertex" } },
			nlohmann::json { { "SnapTargets", nlohmann::json::array() } }, nlohmann::json { { "SnapTargets", { "Grid", "Increment" } } },
			nlohmann::json { { "SnapTargets", { "Vertex", 3 } } }, nlohmann::json { { "SnapBase", "Nearest" } }, nlohmann::json { { "AlignToSurface", 1 } } })
		{
			CAPTURE(invalid.dump());
			ViewportToolSettings unchanged = restored;
			CHECK_FALSE(unchanged.ReadJson(invalid, &error));
			CHECK(unchanged.SnapTo == restored.SnapTo);
		}

		// The set keeps one step: turning one on turns the other off.
		SnapTargets targets = { SnapTarget::Increment, SnapTarget::Vertex };
		targets.Set(SnapTarget::Grid, true);
		CHECK(targets == SnapTargets { SnapTarget::Grid, SnapTarget::Vertex });
		CHECK(targets.GetFeatureKinds() == SceneFeatureMask::Vertex);
		CHECK(targets.HasElements());
		CHECK_FALSE(SnapTargets { SnapTarget::Grid }.HasElements());
		CHECK(ViewportToolSettings().GetSnapStepText(GizmoOperation::Translate) == "0.5 m");
		ViewportToolSettings elementsOnly;
		elementsOnly.SnapTo = { SnapTarget::Vertex, SnapTarget::Surface };
		CHECK(elementsOnly.GetSnapStepText(GizmoOperation::Translate) == "Vertex, Surface");
	}

	TEST_CASE("A viewport state file from before the tool settings loads whole and saves the same flat settings")
	{
		// EditorViewport.json as editors wrote it when every key was ViewportSettings'.
		const nlohmann::json settings = {
			{ "ShowGrid", false }, { "ShowSelectionOutline", true }, { "ShowSceneGizmos", false }, { "AllColliders", true }, { "ShowStats", true },
			{ "PreviewLighting", false }, { "ShowGameUI", true }, { "CanvasMode", false }, { "Gizmo", "Scale" }, { "Space", "Local" },
			{ "Snap", true }, { "TranslateSnap", 2.0 }, { "RotateSnap", 30.0 }, { "ScaleSnap", 0.25 }, { "DebugView", "lod" },
			{ "GameView", { { "Mode", "4:3" }, { "Width", 1024 }, { "Height", 768 } } }, { "PilotGameCamera", true }, { "EditPose", "clipStart" },
			{ "CellBounds", true }, { "Quality", "high" } };
		const nlohmann::json file = { { "Strata", { { "Format", "EditorViewport" }, { "Version", 1 } } }, { "Settings", settings } };
		EditorViewport viewport;
		std::string error;
		REQUIRE_MESSAGE(viewport.FromJson(file, &error), error);
		CHECK(viewport.GetSettings().ShowStats);
		CHECK(viewport.GetSettings().Quality == ViewportQuality::High);
		CHECK(viewport.GetToolSettings().Gizmo == GizmoOperation::Scale);
		CHECK(viewport.GetToolSettings().TranslateSnap == 2.0f);
		CHECK(viewport.GetToolSettings().GameView.Mode == GameViewMode::Aspect4x3);
		CHECK(viewport.GetToolSettings().EditPose == AnimationEditPose::ClipStart);
		// Saved again, the same settings and the keys added since with their defaults (the pivot, the joints and navigation
		// overlays).
		nlohmann::json saved = settings;
		saved["Navigation"] = false;
		saved["Pivot"] = "Median";
		saved["ShowJoints"] = true;
		saved["SnapTo"] = "Increment";
		saved["SnapTargets"] = { "Increment" };
		saved["SnapBase"] = "Closest";
		saved["AlignToSurface"] = false;
		saved["EditPoseKept"] = true;
		saved["SelectThrough"] = false;
		saved["ShowRulers"] = true;
		CHECK(viewport.GetToolSettings().Pivot == TransformPivot::Median);
		CHECK(viewport.ToJson()["Settings"] == saved);
		CHECK(viewport.GetSettingsJson() == saved);

		// An invalid tool value fails the whole file, changing nothing.
		nlohmann::json damaged = file;
		damaged["Settings"]["ShowStats"] = false;
		damaged["Settings"]["Gizmo"] = "Twist";
		CHECK_FALSE(viewport.FromJson(damaged, &error));
		CHECK(error.find("Gizmo") != std::string::npos);
		CHECK(viewport.GetSettings().ShowStats);
		CHECK(viewport.GetSettingsJson() == saved);
	}

	TEST_CASE("Characters show the first frame of their animation while editing, also in projects older editors saved with the rest pose")
	{
		// The action audit's knights stood in their rest pose, arms out, while the level was built.
		CHECK(ViewportToolSettings().EditPose == AnimationEditPose::ClipStart);
		CHECK(EditorViewport().GetToolSettings().EditPose == AnimationEditPose::ClipStart);
		// Editors before 0.10 saved their default, the rest pose: such a file reads as the new default.
		const nlohmann::json old = { { "Strata", { { "Format", "EditorViewport" }, { "Version", 1 } } }, { "Settings", { { "EditPose", "rest" } } } };
		EditorViewport viewport;
		std::string error;
		REQUIRE_MESSAGE(viewport.FromJson(old, &error), error);
		CHECK(viewport.GetToolSettings().EditPose == AnimationEditPose::ClipStart);
		// The rest pose chosen since is kept.
		viewport.GetToolSettings().EditPose = AnimationEditPose::Rest;
		const nlohmann::json saved = viewport.ToJson();
		CHECK(saved["Settings"]["EditPoseKept"] == true);
		EditorViewport reopened;
		REQUIRE_MESSAGE(reopened.FromJson(saved, &error), error);
		CHECK(reopened.GetToolSettings().EditPose == AnimationEditPose::Rest);
		// The command sets either, whatever the file said.
		REQUIRE_MESSAGE(reopened.GetToolSettings().ApplyCommandParameters({ { "editPose", "clipStart" } }, &error), error);
		CHECK(reopened.GetToolSettings().EditPose == AnimationEditPose::ClipStart);
		REQUIRE_MESSAGE(reopened.GetToolSettings().ApplyCommandParameters({ { "editPose", "rest" } }, &error), error);
		CHECK(reopened.GetToolSettings().EditPose == AnimationEditPose::Rest);
		nlohmann::json damaged = saved;
		damaged["Settings"]["EditPoseKept"] = "yes";
		CHECK_FALSE(reopened.FromJson(damaged, &error));
		CHECK(error.find("EditPoseKept") != std::string::npos);
	}

	TEST_CASE("Older editors read the state file: the Resize tool saves the tool T returns to, axis views a pitch within 89 degrees")
	{
		EditorViewport viewport;
		viewport.GetToolSettings().Gizmo = GizmoOperation::Rotate;
		std::string error;
		REQUIRE_MESSAGE(viewport.GetToolSettings().ApplyCommandParameters({ { "gizmo", "Resize" } }, &error), error);
		REQUIRE(viewport.GetToolSettings().Gizmo == GizmoOperation::Resize);
		REQUIRE(viewport.GetToolSettings().ResizeReturn == GizmoOperation::Rotate);
		viewport.GetCamera().SetAxisView(SceneViewAxis::Top);
		REQUIRE(viewport.GetCamera().GetPitch() == -EditorCamera::c_AxisPitch);

		// What an editor without Resize and with pitches up to 89 degrees reads: the operations and range it knows.
		const nlohmann::json saved = viewport.ToJson();
		CHECK(saved["Settings"]["Gizmo"] == "Rotate");
		CHECK(saved["Settings"]["ResizeTool"] == true);
		CHECK(saved["Camera"]["Pitch"].get<float>() == -EditorCamera::c_MaxPitch);
		CHECK(saved["Camera"]["Axis"] == "top");

		// This editor gets the Resize tool and the straight-down view back.
		EditorViewport loaded;
		REQUIRE_MESSAGE(loaded.FromJson(saved, &error), error);
		CHECK(loaded.GetToolSettings().Gizmo == GizmoOperation::Resize);
		CHECK(loaded.GetToolSettings().ResizeReturn == GizmoOperation::Rotate);
		CHECK(loaded.GetCamera().GetAxis() == SceneViewAxis::Top);
		CHECK(loaded.GetCamera().GetPitch() == -EditorCamera::c_AxisPitch);

		// Without Resize the key is absent; a key that is no boolean fails the load.
		loaded.GetToolSettings().Gizmo = GizmoOperation::Scale;
		CHECK_FALSE(loaded.ToJson()["Settings"].contains("ResizeTool"));
		nlohmann::json broken = saved;
		broken["Settings"]["ResizeTool"] = "yes";
		EditorViewport kept;
		CHECK_FALSE(kept.FromJson(broken, &error));
		CHECK(error.find("ResizeTool") != std::string::npos);
		CHECK(kept.GetToolSettings().Gizmo == GizmoOperation::Translate);
	}

	TEST_CASE("viewport.getSettings and viewport.setSettings answer as before the tool settings")
	{
		ViewportHarness harness;
		// Every value and its parameter name, as the commands returned them when every setting was ViewportSettings' (and the view
		// they belong to, a parameter too).
		const nlohmann::json defaults = {
			{ "alignToSurface", false }, { "allColliders", false }, { "canvasMode", false }, { "cellBounds", false }, { "debugView", "none" }, { "editPose", "clipStart" },
			{ "gameUI", false }, { "gameView", { { "height", 720 }, { "mode", "free" }, { "width", 1280 } } }, { "gizmo", "Translate" },
			{ "grid", true }, { "joints", true }, { "navigation", false }, { "pilotGameCamera", false }, { "pivot", "Median" }, { "previewLighting", true },
			{ "quality", "project" }, { "rotateSnap", 15.0 }, { "rulers", true }, { "scaleSnap", 0.1f }, { "sceneGizmos", true }, { "selectThrough", false },
			{ "selectionOutline", true }, { "snap", false }, { "snapBase", "Closest" }, { "snapTo", { "Increment" } }, { "space", "World" },
			{ "stats", false }, { "translateSnap", 0.5 }, { "view", 1 } };
		CHECK(harness.Run("viewport.getSettings") == defaults);
		const EditorCommand* setSettings = harness.Commands.Find("viewport.setSettings");
		REQUIRE(setSettings);
		std::vector<std::string> parameters;
		for (const auto& [name, unused] : setSettings->Parameters["properties"].items())
			parameters.push_back(name);
		std::vector<std::string> names;
		for (const auto& [name, unused] : defaults.items())
			names.push_back(name);
		CHECK(parameters == names);
		CHECK(setSettings->Parameters["properties"]["translateSnap"]["maximum"] == ViewportToolSettings::c_MaxTranslateSnap);
		CHECK(setSettings->Parameters["properties"]["gameView"]["properties"]["width"]["minimum"] == GameViewSettings::c_MinSize);

		// The tools' errors name their parameters, and an invalid value of either part changes nothing.
		for (const auto& [invalid, message] : { std::pair<nlohmann::json, const char*> { { { "gizmo", "Bad" } },
			"Parameter 'gizmo' must be \"None\", \"Translate\", \"Rotate\", \"Scale\", \"Resize\" or \"Measure\"" },
			{ { { "gameView", 3 } }, "Parameter 'gameView' must be an object {mode, width, height}" },
			{ { { "gameView", { { "depth", 1 } } } }, "Parameter 'gameView' has no 'depth' (mode, width, height)" },
			{ { { "gameView", { { "width", 2 } } } }, "Parameter 'gameView.width' must be an integer from 16 to 8192" },
			{ { { "grid", false }, { "editPose", "x" } }, "Parameter 'editPose' must be \"rest\" or \"clipStart\"" },
			{ { { "gizmo", "Scale" }, { "quality", "x" } }, "Parameter 'quality' must be \"project\", \"low\", \"medium\", \"high\" or \"ultra\"" } })
		{
			CAPTURE(invalid.dump());
			const EditorCommandResult result = harness.Commands.Execute(harness.Context, "viewport.setSettings", invalid);
			CHECK_FALSE(result.Success);
			CHECK(result.Error == message);
			CHECK(harness.Run("viewport.getSettings") == defaults);
		}
		const nlohmann::json changed = harness.Run("viewport.setSettings", { { "gizmo", "Rotate" }, { "snap", true }, { "grid", false },
			{ "gameView", { { "mode", "custom" }, { "width", 800 }, { "height", 600 } } }, { "editPose", "clipStart" } });
		nlohmann::json expected = defaults;
		expected["gizmo"] = "Rotate";
		expected["snap"] = true;
		expected["grid"] = false;
		expected["gameView"] = { { "mode", "custom" }, { "width", 800 }, { "height", 600 } };
		expected["editPose"] = "clipStart";
		CHECK(changed == expected);
	}

	TEST_CASE("The editor camera and viewport settings persist per project")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewportProject");
		const std::filesystem::path other = Tests::CreateTemporaryDirectory("ViewportOtherProject");
		nlohmann::json savedCamera;
		{
			ViewportHarness harness;
			harness.Run("project.create", { { "directory", FileSystem::ToUTF8(other / "Other") }, { "name", "Other" } });
			harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
			savedCamera = harness.Run("camera.set", { { "position", { 3, 4, 5 } }, { "target", { 0, 1, 0 } }, { "fov", 50 } });
			harness.Context.GetViewport().GetSettings().ShowGrid = false;
			harness.Context.GetViewport().GetToolSettings().RotateSnap = 30.0f;
			harness.Context.GetViewport().GetToolSettings().Snap = true;
			const glm::vec4 themeColor(0.25f, 0.5f, 0.75f, 1.0f);
			harness.Context.GetViewport().GetToolSettings().SelectionColor = themeColor;

			// Opening another project saves this one's view and starts from that project's (default) view; the selection
			// color (the editor's theme) stays.
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(other / "Other") } });
			CHECK_FALSE(harness.Context.GetViewport().GetToolSettings().Snap);
			CHECK(harness.Context.GetViewport().GetToolSettings().SelectionColor == themeColor);
			const nlohmann::json camera = harness.Run("camera.get");
			CHECK(camera["fov"] == 60.0);
			CHECK(camera["yaw"] == 45.0);
			CHECK(camera["pitch"] == -30.0);
			CHECK(camera["distance"] == 10.0);
			CHECK(harness.Context.GetViewport().GetSettings().ShowGrid);
		}
		const std::filesystem::path stateFile = directory / "Game" / ".strata" / "EditorViewport.json";
		REQUIRE(FileSystem::Exists(stateFile));

		{
			ViewportHarness harness;
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory / "Game") } });
			CHECK(harness.Run("camera.get") == savedCamera);
			CHECK_FALSE(harness.Context.GetViewport().GetSettings().ShowGrid);
			CHECK(harness.Context.GetViewport().GetToolSettings().RotateSnap == 30.0f);
			CHECK(harness.Context.GetViewport().GetToolSettings().Snap);
		}

		// A damaged state file is ignored: the project opens with the default view.
		REQUIRE(FileSystem::WriteText(stateFile, "{ \"Strata\": { \"Format\": \"EditorViewport\", \"Version\": 1 }, \"Camera\": { \"FOV\": -5 } }"));
		{
			ViewportHarness harness;
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory / "Game") } });
			CHECK(harness.Run("camera.get")["fov"] == 60.0);
		}
		REQUIRE(FileSystem::WriteText(stateFile, "not json"));
		{
			ViewportHarness harness;
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory / "Game") } });
			CHECK(harness.Run("camera.get")["fov"] == 60.0);
		}
		EditorViewport viewport;
		std::string error;
		CHECK_FALSE(viewport.FromJson({ { "Strata", { { "Format", "Scene" }, { "Version", 1 } } } }, &error));
		CHECK_FALSE(viewport.FromJson({ { "Strata", { { "Format", "EditorViewport" }, { "Version", 99 } } } }, &error));
		CHECK(error.find("version") != std::string::npos);
	}

	TEST_CASE("Scene bounds count what renders and ignore cameras, lights and HUD holders")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity cube = CreateEntity(scene, "Cube", glm::vec3(0.0f, 1.0f, 0.0f));
		cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		CreateEntity(scene, "Camera", glm::vec3(0.0f, 5.0f, 40.0f)).AddComponent<CameraComponent>();
		CreateEntity(scene, "Sun", glm::vec3(-30.0f, 0.0f, 0.0f)).AddComponent<DirectionalLightComponent>();
		CreateEntity(scene, "Lamp", glm::vec3(0.0f, -20.0f, 0.0f)).AddComponent<PointLightComponent>();
		CreateEntity(scene, "Empty", glm::vec3(25.0f, 0.0f, 0.0f));
		TextComponent& hud = CreateEntity(scene, "HUD", glm::vec3(0.0f, 0.0f, -30.0f)).AddComponent<TextComponent>();
		hud.Text = "Score: 0";

		std::vector<AssetHandle> pending;
		AABB bounds = SceneBounds::GetSceneBounds(scene, &pending);
		CHECK(Near(bounds.Min, glm::vec3(-0.5f, 0.5f, -0.5f)));
		CHECK(Near(bounds.Max, glm::vec3(0.5f, 1.5f, 0.5f)));
		CHECK(pending.empty()); // Built-in meshes are always loaded

		// World-space text renders: its extent counts (FontSize world units per em, centered on its entity).
		Entity sign = CreateEntity(scene, "Sign", glm::vec3(10.0f, 0.0f, 0.0f));
		TextComponent& text = sign.AddComponent<TextComponent>();
		text.Text = "AB\nC";
		text.ScreenSpace = false;
		text.FontSize = 1.0f;
		bounds = SceneBounds::GetSceneBounds(scene);
		CHECK(bounds.Max.x > 10.4f);
		CHECK(bounds.Max.x < 11.0f);
		CHECK(bounds.Min.y < -1.0f);
		CHECK(bounds.Min.z == doctest::Approx(-0.5f));
		sign.SetActive(false);

		// A mesh that is still loading (or cannot be found) stands as a placeholder box; loading ones are reported.
		Entity unknown = CreateEntity(scene, "Unknown", glm::vec3(0.0f, 0.0f, 8.0f));
		unknown.AddComponent<MeshRendererComponent>().Mesh = UUID(0x1234567);
		pending.clear();
		bounds = SceneBounds::GetSceneBounds(scene, &pending);
		CHECK(bounds.Max.z == doctest::Approx(8.0f + SceneBounds::c_PlaceholderExtent));
		CHECK(pending.empty()); // Unknown to the asset manager: nothing will arrive
		unknown.SetActive(false);

		// Without anything that renders, every active entity counts as a placeholder box, so there is still a view.
		cube.SetActive(false);
		bounds = SceneBounds::GetSceneBounds(scene);
		REQUIRE(bounds.IsValid());
		CHECK(bounds.Max.z == doctest::Approx(40.0f + SceneBounds::c_PlaceholderExtent));
		CHECK(bounds.Min.y == doctest::Approx(-20.0f - SceneBounds::c_PlaceholderExtent));

		// An entity that renders nothing still frames itself when asked for, also next to one that renders.
		cube.SetActive(true);
		Entity sun = scene.FindEntityByName("Sun");
		REQUIRE(sun);
		const std::vector<Entity> selection = { cube, sun };
		bounds = SceneBounds::GetEntitiesBounds(scene, selection);
		CHECK(bounds.Min.x == doctest::Approx(-30.0f - SceneBounds::c_PlaceholderExtent));
		CHECK(bounds.Max.y == doctest::Approx(1.5f));
	}

	TEST_CASE("Editor views get preview lighting and hide the game UI; the game's views do not")
	{
		ViewportHarness harness;
		EditorContext& context = harness.Context;
		const ViewportSettings& settings = context.GetViewport().GetSettings();
		CHECK(settings.PreviewLighting);
		CHECK_FALSE(settings.ShowGameUI);

		auto optionsFor = [&](ViewportCameraSource source)
		{
			const std::optional<ViewportView> view = ResolveViewportView(context, source, 1.5f);
			REQUIRE(view);
			return std::make_pair(*view, GetViewportRenderOptions(*view, context.GetViewport().GetSettings()));
		};

		auto [edit, editOptions] = optionsFor(ViewportCameraSource::Automatic);
		CHECK(edit.EditorView);
		CHECK(editOptions.PreviewEnvironment);
		CHECK_FALSE(editOptions.DrawScreenSpaceText);

		// The settings turn either off, and are view settings: no undo step.
		harness.Run("viewport.setSettings", { { "previewLighting", false }, { "gameUI", true } });
		auto [changed, changedOptions] = optionsFor(ViewportCameraSource::Automatic);
		CHECK_FALSE(changedOptions.PreviewEnvironment);
		CHECK(changedOptions.DrawScreenSpaceText);
		harness.Run("viewport.setSettings", { { "previewLighting", true }, { "gameUI", false } });

		// Playing without a camera shows the editor camera, but as the game: no preview, the HUD drawn.
		REQUIRE(context.Play());
		auto [fallback, fallbackOptions] = optionsFor(ViewportCameraSource::Automatic);
		CHECK_FALSE(fallback.FromScene);
		CHECK_FALSE(fallback.EditorView);
		CHECK_FALSE(fallbackOptions.PreviewEnvironment);
		CHECK(fallbackOptions.DrawScreenSpaceText);
		// The Scene view asks for the editor camera: an editor view also while the game plays.
		auto [sceneWhilePlaying, sceneWhilePlayingOptions] = optionsFor(ViewportCameraSource::Editor);
		CHECK(sceneWhilePlaying.EditorView);
		CHECK(sceneWhilePlayingOptions.PreviewEnvironment);
		CHECK_FALSE(sceneWhilePlayingOptions.DrawScreenSpaceText);
		context.Stop();

		// Simulating is still working on the scene in the editor camera.
		REQUIRE(context.Simulate());
		CHECK(optionsFor(ViewportCameraSource::Automatic).first.EditorView);
		context.Stop();

		// The scene's camera always shows what the game shows.
		harness.Run("entity.create", { { "name", "Camera" }, { "components", { { "Camera", nlohmann::json::object() } } } });
		auto [sceneView, sceneOptions] = optionsFor(ViewportCameraSource::Scene);
		CHECK(sceneView.FromScene);
		CHECK_FALSE(sceneView.EditorView);
		CHECK_FALSE(sceneOptions.PreviewEnvironment);
		CHECK(sceneOptions.DrawScreenSpaceText);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == 1); // The camera entity only
	}

	TEST_CASE("viewport.getSettings and viewport.setSettings change view settings atomically")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ViewportSettingsProject");
		{
			ViewportHarness harness;
			harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
			nlohmann::json settings = harness.Run("viewport.getSettings");
			for (const char* key : { "grid", "selectionOutline", "sceneGizmos", "allColliders", "joints", "stats", "previewLighting", "gameUI", "canvasMode", "gizmo",
				"space", "pivot", "snap", "snapTo", "translateSnap", "rotateSnap", "scaleSnap", "debugView", "gameView", "pilotGameCamera", "editPose", "cellBounds",
				"quality", "selectThrough", "snapBase", "alignToSurface", "rulers", "navigation",
				"view" })
			{
				CAPTURE(key);
				CHECK(settings.contains(key));
			}
			CHECK(settings.size() == 29);
			CHECK(settings["navigation"] == false);
			CHECK(settings["quality"] == "project");
			CHECK(settings["canvasMode"] == false);
			CHECK(settings["editPose"] == "clipStart");
			CHECK(settings["gameView"] == nlohmann::json { { "mode", "free" }, { "width", 1280 }, { "height", 720 } });
			CHECK(settings["pilotGameCamera"] == false);
			CHECK(settings["cellBounds"] == false);
			CHECK(settings["allColliders"] == false);
			CHECK(settings["previewLighting"] == true);
			CHECK(settings["gameUI"] == false);
			CHECK(settings["snap"] == false);
			CHECK(settings["debugView"] == "none");

			settings = harness.Run("viewport.setSettings", { { "grid", false }, { "gameUI", true }, { "previewLighting", false }, { "gizmo", "Rotate" },
				{ "space", "Local" }, { "snap", true }, { "rotateSnap", 45 }, { "allColliders", true }, { "debugView", "streaming" }, { "canvasMode", true },
				{ "cellBounds", true }, { "pivot", "IndividualOrigins" }, { "snapTo", "Grid" } });
			CHECK(settings["snapTo"] == nlohmann::json::array({ "Grid" }));
			CHECK(harness.Context.GetViewport().GetToolSettings().SnapTo == SnapTargets { SnapTarget::Grid });
			CHECK(harness.Error("viewport.setSettings", { { "snapTo", "Corner" } }).starts_with("Parameter 'snapTo' must be a list of"));
			CHECK(harness.Error("viewport.setSettings", { { "snapTo", { "Grid", "Increment" } } }).find("both \"Increment\" and \"Grid\"") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "snapTo", nlohmann::json::array() } }).find("at least one") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "snapTo", { "Vertex", "vertex" } } }).find("twice") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "snapBase", "Nearest" } }).starts_with("Parameter 'snapBase' must be"));
			// Names match without regard to case, one or a list; the set keeps the menu's order.
			settings = harness.Run("viewport.setSettings", { { "snapTo", { "surface", "VERTEX", "grid" } }, { "snapBase", "active" }, { "alignToSurface", true } });
			CHECK(settings["snapTo"] == nlohmann::json::array({ "Grid", "Vertex", "Surface" }));
			CHECK(settings["snapBase"] == "Active");
			CHECK(settings["alignToSurface"] == true);
			const ViewportToolSettings& tools = harness.Context.GetViewport().GetToolSettings();
			CHECK(tools.SnapTo == SnapTargets { SnapTarget::Grid, SnapTarget::Vertex, SnapTarget::Surface });
			CHECK(tools.SnapWith == SnapBase::Active);
			CHECK(tools.AlignToSurface);
			settings = harness.Run("viewport.setSettings", { { "snapTo", "Grid" }, { "snapBase", "Closest" }, { "alignToSurface", false } });
			CHECK(settings["pivot"] == "IndividualOrigins");
			CHECK(harness.Context.GetViewport().GetToolSettings().Pivot == TransformPivot::IndividualOrigins);
			// The 3D cursor is a pivot; a name that is none is refused.
			CHECK(harness.Run("viewport.setSettings", { { "pivot", "Cursor" } })["pivot"] == "Cursor");
			CHECK(harness.Context.GetViewport().GetToolSettings().Pivot == TransformPivot::Cursor);
			CHECK(harness.Error("viewport.setSettings", { { "pivot", "Elsewhere" } })
				== "Parameter 'pivot' must be \"Median\", \"BoundingBoxCenter\", \"ActiveElement\", \"IndividualOrigins\" or \"Cursor\"");
			CHECK(harness.Run("viewport.setSettings", { { "pivot", "IndividualOrigins" } })["pivot"] == "IndividualOrigins");
			CHECK(settings["cellBounds"] == true);
			CHECK(settings["grid"] == false);
			CHECK(settings["canvasMode"] == true);
			CHECK(settings["allColliders"] == true);
			CHECK(settings["gameUI"] == true);
			CHECK(settings["previewLighting"] == false);
			CHECK(settings["gizmo"] == "Rotate");
			CHECK(settings["space"] == "Local");
			CHECK(settings["snap"] == true);
			CHECK(harness.Context.GetViewport().GetToolSettings().Snap);
			CHECK(settings["rotateSnap"] == 45.0);
			CHECK(settings["debugView"] == "streaming");
			CHECK(harness.Context.GetViewport().GetSettings().DebugView == ViewportDebugView::Streaming);
			CHECK(harness.Run("viewport.getSettings") == settings);
			// The motion view, and no view of another name.
			CHECK(harness.Run("viewport.setSettings", { { "debugView", "motion" } })["debugView"] == "motion");
			CHECK(harness.Context.GetViewport().GetSettings().DebugView == ViewportDebugView::Motion);
			CHECK(harness.Error("viewport.setSettings", { { "debugView", "velocity" } }).find("'debugView'") != std::string::npos);
			// The shadows view; "shadow" is refused with the message naming the views.
			CHECK(harness.Run("viewport.setSettings", { { "debugView", "shadows" } })["debugView"] == "shadows");
			CHECK(harness.Run("viewport.getSettings")["debugView"] == "shadows");
			CHECK(harness.Context.GetViewport().GetSettings().DebugView == ViewportDebugView::Shadows);
			CHECK(harness.Error("viewport.setSettings", { { "debugView", "shadow" } }).find("\"shadows\"") != std::string::npos);
			// The lighting views, saved under their names.
			const std::pair<const char*, ViewportDebugView> lightingViews[] = { { "lighting", ViewportDebugView::Lighting },
				{ "ao", ViewportDebugView::AmbientOcclusion }, { "indirect", ViewportDebugView::Indirect }, { "luminance", ViewportDebugView::Luminance },
				{ "albedo", ViewportDebugView::Albedo }, { "voxels", ViewportDebugView::Voxels }, { "gi", ViewportDebugView::GlobalIllumination },
				{ "open", ViewportDebugView::OpenShare }, { "probes", ViewportDebugView::Probes }, { "specular", ViewportDebugView::Specular },
				{ "diffuse", ViewportDebugView::Diffuse }, { "clusters", ViewportDebugView::Clusters } };
			for (const auto& [name, view] : lightingViews)
			{
				CAPTURE(name);
				CHECK(harness.Run("viewport.setSettings", { { "debugView", name } })["debugView"] == name);
				CHECK(harness.Context.GetViewport().GetSettings().DebugView == view);
				CHECK(GetLightingView(view) != SceneLightingView::None);
				CHECK(harness.Context.GetViewport().GetSettings().ToJson()["DebugView"] == name);
			}
			// The views of what is drawn and left out, which are no lighting views; "wire" is refused.
			const std::pair<const char*, ViewportDebugView> geometryViews[] = { { "culled", ViewportDebugView::Culled },
				{ "wireframe", ViewportDebugView::Wireframe }, { "pathTraced", ViewportDebugView::PathTraced } };
			for (const auto& [name, view] : geometryViews)
			{
				CAPTURE(name);
				CHECK(harness.Run("viewport.setSettings", { { "debugView", name } })["debugView"] == name);
				CHECK(harness.Context.GetViewport().GetSettings().DebugView == view);
				CHECK(GetLightingView(view) == SceneLightingView::None);
				CHECK(ViewportDebugViewFromString(name) == view);
				CHECK(harness.Context.GetViewport().GetSettings().ToJson()["DebugView"] == name);
			}
			CHECK(harness.Error("viewport.setSettings", { { "debugView", "wire" } }).find("'debugView'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "debugView", "lit" } }).find("'debugView'") != std::string::npos);
			settings = harness.Run("viewport.setSettings", { { "debugView", "streaming" } });
			CHECK(harness.Run("viewport.getSettings") == settings);

			// The Game view's size and the Scene view's game camera.
			settings = harness.Run("viewport.setSettings", { { "gameView", { { "mode", "custom" }, { "width", 800 }, { "height", 600 } } },
				{ "pilotGameCamera", true } });
			CHECK(settings["gameView"] == nlohmann::json { { "mode", "custom" }, { "width", 800 }, { "height", 600 } });
			CHECK(settings["pilotGameCamera"] == true);
			CHECK(harness.Context.GetViewport().GetToolSettings().GameView.Mode == GameViewMode::Custom);
			// Only the parts given change.
			settings = harness.Run("viewport.setSettings", { { "gameView", { { "mode", "16:9" } } }, { "pilotGameCamera", false } });
			CHECK(settings["gameView"] == nlohmann::json { { "mode", "16:9" }, { "width", 800 }, { "height", 600 } });
			CHECK(harness.Error("viewport.setSettings", { { "gameView", { { "mode", "16:7" } } } }).find("'gameView.mode'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "gameView", { { "width", 8 } } } }).find("'gameView.width'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "gameView", { { "depth", 8 } } } }).find("'depth'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "gameView", "16:9" } }).find("'gameView'") != std::string::npos);
			CHECK(harness.Run("viewport.getSettings") == settings);

			// Skinned characters of the edited scene show the first frame of what they play on start: the scene's preview
			// follows the setting from the next frame on.
			CHECK(harness.Context.GetAnimationPreview().GetEditPose() == AnimationEditPose::Rest);
			settings = harness.Run("viewport.setSettings", { { "editPose", "clipStart" } });
			CHECK(settings["editPose"] == "clipStart");
			harness.Context.Update(Timestep(1.0f / 60.0f));
			CHECK(harness.Context.GetAnimationPreview().GetEditPose() == AnimationEditPose::ClipStart);
			CHECK(harness.Error("viewport.setSettings", { { "editPose", "firstFrame" } }).find("'editPose'") != std::string::npos);

			// The Scene view's quality: a preset of this editor's, or the project's again; an unknown one changes nothing.
			settings = harness.Run("viewport.setSettings", { { "quality", "low" } });
			CHECK(settings["quality"] == "low");
			CHECK(harness.Context.GetViewport().GetSettings().Quality == ViewportQuality::Low);
			CHECK(harness.Error("viewport.setSettings", { { "quality", "extreme" }, { "grid", true } }).find("'quality'") != std::string::npos);
			CHECK(harness.Run("viewport.getSettings") == settings);

			// An invalid value names the parameter and changes nothing, not even the valid values next to it.
			const std::string error = harness.Error("viewport.setSettings", { { "grid", true }, { "scaleSnap", 0 } });
			CHECK(error.find("'scaleSnap'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "previewLighting", "yes" } }).find("'previewLighting'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "gizmo", "Move" } }).find("'gizmo'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "debugView", "mips" } }).find("'debugView'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "cellBounds", 1 } }).find("'cellBounds'") != std::string::npos);
			CHECK(harness.Error("viewport.setSettings", { { "lighting", true } }).find("Unknown parameter") != std::string::npos);
			CHECK(harness.Run("viewport.getSettings") == settings);
			CHECK(harness.Context.GetUndoStack().GetHistory().empty());
		}

		// Saved with the project's editor state.
		ViewportHarness harness;
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory / "Game") } });
		CHECK_FALSE(harness.Context.GetViewport().GetSettings().PreviewLighting);
		CHECK(harness.Context.GetViewport().GetSettings().ShowGameUI);
		CHECK_FALSE(harness.Context.GetViewport().GetSettings().ShowGrid);
		CHECK(harness.Context.GetViewport().GetSettings().AllColliders);
		CHECK(harness.Context.GetViewport().GetSettings().CellBounds);
		CHECK(harness.Context.GetViewport().GetToolSettings().GameView.Mode == GameViewMode::Aspect16x9);
		CHECK(harness.Context.GetViewport().GetSettings().CanvasMode);
		CHECK(harness.Context.GetViewport().GetToolSettings().GameView.Width == 800);
		CHECK(harness.Context.GetViewport().GetToolSettings().EditPose == AnimationEditPose::ClipStart);
		CHECK(harness.Context.GetViewport().GetSettings().Quality == ViewportQuality::Low);
	}

	TEST_CASE("The lighting views' legend names the luminance bands and what the view measured")
	{
		// Twelve bands one EV wide from EV 5: the first takes what lies below EV 6, the last what lies above EV 16.
		constexpr size_t c_Bands = RenderData::c_LightingViewLuminanceColors;
		CHECK(GetLuminanceLegendName(0, c_Bands, 5.0f) == "EV <6");
		CHECK(GetLuminanceLegendName(1, c_Bands, 5.0f) == "EV 6");
		CHECK(GetLuminanceLegendName(c_Bands - 2, c_Bands, 5.0f) == "EV 15");
		CHECK(GetLuminanceLegendName(c_Bands - 1, c_Bands, 5.0f) == "EV 16+");
		// A first band between whole EVs starts at its floor, as the overlay's bands do; a non-finite one at 0.
		CHECK(GetLuminanceLegendName(1, c_Bands, 7.6f) == "EV 8");
		CHECK(GetLuminanceLegendName(1, c_Bands, std::numeric_limits<float>::quiet_NaN()) == "EV 1");

		CHECK(GetLightingLegendNote(ViewportDebugView::Luminance, std::nullopt) == "Measuring...");
		LightingViewStats stats;
		stats.SunToSkyRatio = 8.04f;
		stats.SurfaceEV100 = glm::vec3(11.0f, 13.26f, 15.0f);
		stats.ValueMedian = 0.734f;
		CHECK(GetLightingLegendNote(ViewportDebugView::Luminance, stats) == "Sun : sky 8.0 on flat ground, EV100 median 13.3");
		CHECK(GetLightingLegendNote(ViewportDebugView::Lighting, stats) == "Sun : sky 8.0 on flat ground, EV100 median 13.3");
		CHECK(GetLightingLegendNote(ViewportDebugView::AmbientOcclusion, stats) == "Sun : sky 8.0 on flat ground, AO median 0.73");
		CHECK(GetLightingLegendNote(ViewportDebugView::Albedo, stats) == "Sun : sky 8.0 on flat ground");
		CHECK(GetLightingLegendNote(ViewportDebugView::GlobalIllumination, stats) == "Sun : sky 8.0 on flat ground, EV100 median 13.3");
		CHECK(GetLightingLegendNote(ViewportDebugView::OpenShare, stats) == "Sun : sky 8.0 on flat ground, open median 0.73");
		// Without a sun or a sky the ratio is unknown; a view that measured no surface names no median.
		stats.SunToSkyRatio = 0.0f;
		stats.SurfaceEV100 = glm::vec3(std::numeric_limits<float>::quiet_NaN());
		CHECK(GetLightingLegendNote(ViewportDebugView::Indirect, stats) == "Sun : sky -");
		// The clusters view's bands: none, then one per power of two, up to the one holding the capacity (the counts stop there).
		CHECK(GetClusterLegendBands(12, 256) == 10);
		CHECK(GetClusterLegendName(0, 12, 256) == "No lights");
		CHECK(GetClusterLegendName(1, 12, 256) == "1 light");
		CHECK(GetClusterLegendName(2, 12, 256) == "2-3 lights");
		CHECK(GetClusterLegendName(3, 12, 256) == "4-7 lights");
		CHECK(GetClusterLegendName(8, 12, 256) == "128-255 lights");
		CHECK(GetClusterLegendName(9, 12, 256) == "256 lights (full)");
		// A capacity between powers of two shares the last band; the largest (1024) fills the last color's band.
		CHECK(GetClusterLegendBands(12, 300) == 10);
		CHECK(GetClusterLegendName(9, 12, 300) == "256-300 lights (full at 300)");
		CHECK(GetClusterLegendBands(12, 1024) == 12);
		CHECK(GetClusterLegendName(10, 12, 1024) == "512-1023 lights");
		CHECK(GetClusterLegendName(11, 12, 1024) == "1024 lights (full)");
		CHECK(GetClusterLegendBands(12, 1) == 2);
		CHECK(GetClusterLegendName(1, 12, 1) == "1 light (full)");
		// Fewer colors than bands: the last color takes what lies beyond.
		CHECK(GetClusterLegendBands(4, 256) == 4);
		CHECK(GetClusterLegendName(3, 4, 256) == "4-256 lights (full at 256)");

		// The voxels view's note: the clipmap's levels, their voxel sizes and how many hold valid voxels.
		CHECK(GetVoxelLegendNote(nullptr) == "No GI");
		const VoxelClipmap clipmap(*GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::High));
		CHECK(GetVoxelLegendNote(&clipmap) == "levels 4, 10-80 cm, valid 0 of 4");

		// The probes view's note: cascade 0's probes (live and dead once the GPU's counters arrived) and the field's size.
		SceneRendererGPUStats counters;
		CHECK(GetProbeLegendNote(counters, nullptr) == "No GI");
		const GlobalIlluminationLayout high = *GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::High);
		CHECK(GetProbeLegendNote(counters, &high) == "probes 92160; field 24 x 20 x 24 m");
		counters.HasGICounters = true;
		counters.GILiveProbes = 87950;
		counters.GIDeadProbes = 4210;
		CHECK(GetProbeLegendNote(counters, &high) == "probes 92160, dead 4210 (red); field 24 x 20 x 24 m");
	}

	TEST_CASE("The path-traced view's note names its samples, what it waits for and what of the scene it leaves out")
	{
		SceneRendererStats stats;
		CHECK(GetPathTracedLegendNote(stats, 0, false, "F9", {}) == "Preparing the scene for rays: this is the normal picture");
		stats.PathTracing.Shown = true;
		stats.PathTracing.Samples = 1;
		stats.PathTracing.MaxSamples = 16'384;
		CHECK(GetPathTracedLegendNote(stats, 0, false, "F9", {}) == "Path traced: 1 of 16,384 samples (F9: normal picture)");
		CHECK(GetPathTracedLegendNote(stats, 0, false, nullptr, {}) == "Path traced: 1 of 16,384 samples");
		// The textures rays wait for, and those that are there but coarser than the view wants.
		stats.PathTracing.Samples = 512;
		stats.RayScene.TexturesWaiting = 1;
		CHECK(GetPathTracedLegendNote(stats, 2, false, nullptr, {}) == "Path traced: 512 of 16,384 samples\nWaiting for 3 textures");
		stats.RayScene.MeshesWaiting = 1;
		CHECK(GetPathTracedLegendNote(stats, 0, false, nullptr, {}) == "Path traced: 512 of 16,384 samples\nWaiting for 1 texture and 1 mesh");
		stats.RayScene = {};
		stats.RayScene.MeshesWaiting = 2;
		CHECK(GetPathTracedLegendNote(stats, 0, false, nullptr, {}) == "Path traced: 512 of 16,384 samples\nWaiting for 2 meshes");
		stats.RayScene = {};
		stats.PathTracing.Finished = true;
		stats.PathTracing.Samples = 16'384;
		stats.PathTracing.Missing[static_cast<size_t>(PathTracingGap::Characters)] = 2;
		stats.PathTracing.Missing[static_cast<size_t>(PathTracingGap::Clearcoat)] = 1;
		CHECK(GetPathTracedLegendNote(stats, 0, false, "F9", {}) == "Path traced: 16,384 samples, finished (F9: normal picture)\n"
			"Not shown: 2 character meshes beyond the nearest 64, clear coat\nMore samples do not bring these");
		// Flipped to the normal picture, with and without a key that flips back.
		stats.PathTracing.Shown = false;
		CHECK(GetPathTracedLegendNote(stats, 0, true, "F9", {}) == "The normal picture: F9 flips back to 16,384 samples\n"
			"The path-traced one lacks: 2 character meshes beyond the nearest 64, clear coat");
		stats.PathTracing.Missing = {};
		stats.PathTracing.Samples = 512;
		CHECK(GetPathTracedLegendNote(stats, 0, true, nullptr, {}) == "The normal picture; 512 samples are kept");
		// Nothing traced to flip back to (another scene was opened): no note at all.
		stats.PathTracing.Samples = 0;
		CHECK(GetPathTracedLegendNote(stats, 0, true, "F9", {}).empty());
		// A picture that could not be made says so, whatever else is known.
		stats.PathTracing.Failed = true;
		CHECK(GetPathTracedLegendNote(stats, 3, false, "F9", {}) == "The path-traced picture could not be made, most likely for want of graphics memory "
			"(the log says more).\nThis is the normal picture.");

		// A device without ray tracing: why, and nothing else.
		GraphicsDeviceInfo device;
		device.RayQueryUnavailable = "No ray tracing: turned off";
		const std::string unavailable = GetPathTracedViewUnavailable(device);
		CHECK(unavailable == "The path-traced view needs ray tracing. No ray tracing: turned off");
		CHECK(GetPathTracedLegendNote(stats, 3, false, "F9", unavailable) == unavailable + "\nThis is the normal picture.");
		device.SupportsRayQuery = true;
		CHECK(GetPathTracedViewUnavailable(device).empty());
	}

	TEST_CASE("The path-traced view opens, flips to the normal picture and back, and starts with its own picture again")
	{
		SceneView view(1);
		CHECK_FALSE(view.ShowsNormalPicture());
		view.FlipPathTraced();
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		CHECK_FALSE(view.ShowsNormalPicture());
		CHECK(view.GetSavedSettings().DebugView == ViewportDebugView::PathTraced);
		view.FlipPathTraced();
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		CHECK(view.ShowsNormalPicture());
		// Kept across sessions is what is seen: the next one does not start with a picture that was put aside.
		CHECK(view.GetSavedSettings().DebugView == ViewportDebugView::None);
		EditorViewport viewport;
		const nlohmann::json untouched = viewport.GetSettingsJson();
		viewport.GetActiveView().FlipPathTraced();
		CHECK(viewport.GetSettingsJson() != untouched);
		viewport.GetActiveView().FlipPathTraced();
		CHECK(viewport.GetSettingsJson() == untouched);
		view.FlipPathTraced();
		CHECK_FALSE(view.ShowsNormalPicture());
		view.FlipPathTraced();
		view.SetDebugView(ViewportDebugView::None);
		CHECK_FALSE(view.ShowsNormalPicture());
		view.FlipPathTraced();
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		CHECK_FALSE(view.ShowsNormalPicture());

		// So does a view whose state another project or a layout brings.
		const nlohmann::json saved = view.ToJson();
		view.FlipPathTraced();
		REQUIRE(view.ShowsNormalPicture());
		REQUIRE(view.FromJson(saved));
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		CHECK_FALSE(view.ShowsNormalPicture());
		view.FlipPathTraced();
		view.SetState(EditorCamera(), ViewportSettings(view.GetSettings()), {}, std::nullopt);
		CHECK(view.GetSettings().DebugView == ViewportDebugView::PathTraced);
		CHECK_FALSE(view.ShowsNormalPicture());
		view.FlipPathTraced();
		view.ResetState();
		CHECK_FALSE(view.ShowsNormalPicture());
	}

	TEST_CASE("viewport.capture takes samples for the path-traced view alone, within their range")
	{
		ViewportHarness harness;
		CHECK(harness.Error("viewport.capture", { { "samples", 16 } }).find("'samples' needs debugView") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "samples", 16 }, { "debugView", "albedo" } }).find("'samples' needs debugView") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "samples", 0 }, { "debugView", "pathTraced" } }).find("'samples'") != std::string::npos);
		CHECK(harness.Error("viewport.capture", { { "samples", 16385 }, { "debugView", "pathTraced" } }).find("'samples'") != std::string::npos);
		// Valid parameters get as far as the missing device; a view that shows the path-traced picture lends it to the capture.
		CHECK(harness.Error("viewport.capture", { { "samples", 16 }, { "debugView", "pathTraced" } }).find("needs a GPU") != std::string::npos);
		harness.Run("viewport.setSettings", { { "debugView", "pathTraced" } });
		CHECK(harness.Error("viewport.capture", { { "samples", 16 } }).find("needs a GPU") != std::string::npos);

		// The comparison refuses what the capture does, and its own.
		CHECK(harness.Error("viewport.comparePathTraced", { { "samples", 0 } }).find("'samples'") != std::string::npos);
		CHECK(harness.Error("viewport.comparePathTraced", { { "rangeStops", 0.0 } }).find("'rangeStops'") != std::string::npos);
		CHECK(harness.Error("viewport.comparePathTraced", { { "quality", "best" } }).find("'quality'") != std::string::npos);
		CHECK(harness.Error("viewport.comparePathTraced", { { "camera", "scene" }, { "position", { 0, 0, 4 } } }).find("cannot be combined") != std::string::npos);
		CHECK(harness.Error("viewport.comparePathTraced", { { "position", { 0, 0, 4 } }, { "target", { 0, 0, 4 } } }).find("apart") != std::string::npos);
		CHECK(harness.Error("viewport.comparePathTraced", { { "path", "Difference.jpg" } }).find("'path'") != std::string::npos);
		CHECK(harness.Error("viewport.comparePathTraced", { { "samples", 16 }, { "rangeStops", 2.0 } }).find("needs a GPU") != std::string::npos);
	}

	TEST_CASE("The Game view's image: the panel, the largest rectangle of an aspect ratio, or a fixed size scaled to fit")
	{
		GameViewSettings settings;
		// Free fills the area at its pixels.
		GameViewFrame frame = ComputeGameViewFrame(settings, glm::vec2(400.0f, 300.0f), glm::vec2(2.0f), std::nullopt);
		CHECK(frame.Offset == glm::vec2(0.0f));
		CHECK(frame.Size == glm::vec2(400.0f, 300.0f));
		CHECK(frame.RenderSize == glm::uvec2(800, 600));

		// 16:9 in a 4:3 area: the full width, bars above and below, an image of 16:9 within a pixel.
		settings.Mode = GameViewMode::Aspect16x9;
		frame = ComputeGameViewFrame(settings, glm::vec2(400.0f, 300.0f), glm::vec2(2.0f), std::nullopt);
		CHECK(frame.Size.x == 400.0f);
		CHECK(std::abs(frame.Size.y - 225.0f) <= 1.0f);
		CHECK(frame.Offset.x == 0.0f);
		CHECK(std::abs(frame.Offset.y - 37.0f) <= 1.0f);
		CHECK(std::abs(static_cast<float>(frame.RenderSize.x) / (16.0f / 9.0f) - static_cast<float>(frame.RenderSize.y)) <= 1.0f);
		CHECK(frame.RenderSize.x == 800);
		// 4:3 in a 16:9 area: the full height, bars left and right.
		settings.Mode = GameViewMode::Aspect4x3;
		frame = ComputeGameViewFrame(settings, glm::vec2(640.0f, 360.0f), glm::vec2(1.0f), std::nullopt);
		CHECK(frame.Size.y == 360.0f);
		CHECK(frame.Size.x == 480.0f);
		CHECK(frame.Offset == glm::vec2(80.0f, 0.0f));
		CHECK(frame.RenderSize == glm::uvec2(480, 360));
		// 4:3 in a 4:3 area fills it.
		frame = ComputeGameViewFrame(settings, glm::vec2(400.0f, 300.0f), glm::vec2(1.0f), std::nullopt);
		CHECK(frame.Size == glm::vec2(400.0f, 300.0f));

		// Fixed sizes render at their pixels, shown scaled to fit (down or up).
		settings.Mode = GameViewMode::Fixed1920x1080;
		frame = ComputeGameViewFrame(settings, glm::vec2(400.0f, 300.0f), glm::vec2(1.0f), std::nullopt);
		CHECK(frame.RenderSize == glm::uvec2(1920, 1080));
		CHECK(frame.Size.x == 400.0f);
		settings.Mode = GameViewMode::Custom;
		settings.Width = 100;
		settings.Height = 100;
		frame = ComputeGameViewFrame(settings, glm::vec2(400.0f, 300.0f), glm::vec2(1.0f), std::nullopt);
		CHECK(frame.RenderSize == glm::uvec2(100, 100));
		CHECK(frame.Size == glm::vec2(300.0f, 300.0f));
		CHECK(frame.Offset == glm::vec2(50.0f, 0.0f));

		// The game's request, or the whole area without one.
		settings.Mode = GameViewMode::GameRequest;
		CHECK(ComputeGameViewFrame(settings, glm::vec2(400.0f, 300.0f), glm::vec2(1.0f), glm::uvec2(1280, 720)).RenderSize == glm::uvec2(1280, 720));
		CHECK(ComputeGameViewFrame(settings, glm::vec2(400.0f, 300.0f), glm::vec2(1.0f), std::nullopt).RenderSize == glm::uvec2(400, 300));
		// An empty area renders nothing.
		CHECK(ComputeGameViewFrame(settings, glm::vec2(0.0f, 300.0f), glm::vec2(1.0f), std::nullopt).RenderSize == glm::uvec2(0));

		for (const char* name : { "free", "16:9", "16:10", "4:3", "21:9", "1920x1080", "1280x720", "custom", "game" })
		{
			CAPTURE(name);
			const std::optional<GameViewMode> mode = GameViewModeFromString(name);
			REQUIRE(mode);
			CHECK(std::string(GameViewModeToString(*mode)) == name);
		}
		CHECK_FALSE(GameViewModeFromString("16:7"));
	}

	TEST_CASE("The first look at a scene leaves out surroundings far larger than its content")
	{
		Scene scene;
		const auto createBox = [&scene](const char* name, const glm::vec3& position, const glm::vec3& size)
		{
			Entity entity = CreateEntity(scene, name, position, size);
			entity.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		};
		const auto measure = [&scene]() { return SceneBounds::GetContentBounds(scene); };
		CHECK_FALSE(measure().IsValid());

		// A castle of 54 m on a ground of 180 m, as the first game made with the editor had: the castle.
		createBox("Ground", glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(180.0f, 1.0f, 180.0f));
		CHECK(Near(measure().GetSize(), glm::vec3(180.0f, 1.0f, 180.0f))); // Nothing else to look at
		createBox("Keep", glm::vec3(0.0f, 3.0f, -10.0f), glm::vec3(12.0f, 6.0f, 24.0f));
		createBox("Yard Wall", glm::vec3(18.0f, 2.0f, 15.0f), glm::vec3(0.5f, 4.0f, 30.0f));
		createBox("Cup", glm::vec3(0.0f, 0.1f, 0.0f), glm::vec3(0.1f));
		AABB bounds = measure();
		CHECK(Near(bounds.Min, glm::vec3(-6.0f, 0.0f, -22.0f)));
		CHECK(Near(bounds.Max, glm::vec3(18.25f, 6.0f, 30.0f)));
		// Frame All still frames everything.
		CHECK(SceneBounds::GetSceneBounds(scene).GetSize().x == doctest::Approx(180.0f));

		// Water of the ground's size over it, and mountains around both, go too.
		createBox("Water", glm::vec3(0.0f, -0.8f, 0.0f), glm::vec3(200.0f, 0.1f, 200.0f));
		createBox("Backdrop", glm::vec3(0.0f), glm::vec3(4000.0f, 600.0f, 4000.0f));
		CHECK(Near(measure().Max, bounds.Max));

		// Content spread over the ground is as large as the ground, which counts then; the backdrop does not.
		createBox("Tower", glm::vec3(-80.0f, 5.0f, 80.0f), glm::vec3(4.0f, 10.0f, 4.0f));
		createBox("Gate", glm::vec3(80.0f, 5.0f, -80.0f), glm::vec3(4.0f, 10.0f, 4.0f));
		CHECK(measure().GetSize().x == doctest::Approx(200.0f));
	}

	TEST_CASE("A room around a small thing is content, not its surroundings")
	{
		Scene scene;
		Entity room = CreateEntity(scene, "Room", glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(20.0f, 10.0f, 20.0f));
		room.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		Entity cup = CreateEntity(scene, "Cup", glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(0.1f));
		cup.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		CHECK(SceneBounds::GetContentBounds(scene).GetSize().x == doctest::Approx(20.0f));
	}

	TEST_CASE("Surroundings made of tiles are measured together, and a level of one mesh with its player inside is content")
	{
		const auto createBox = [](Scene& scene, const std::string& name, const glm::vec3& position, const glm::vec3& size)
		{
			Entity entity = CreateEntity(scene, name, position, size);
			entity.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		};
		// An outpost on a ground of 300 m whose surroundings are 81 terrain tiles as large: 2.7 km of dunes.
		Scene desert("Desert");
		for (int x = -4; x <= 4; x++)
		{
			for (int z = -4; z <= 4; z++)
				createBox(desert, "Tile", glm::vec3(300.0f * static_cast<float>(x), -4.0f, 300.0f * static_cast<float>(z)), glm::vec3(300.0f, 8.0f, 300.0f));
		}
		createBox(desert, "Hangar", glm::vec3(0.0f, 5.0f, -30.0f), glm::vec3(40.0f, 10.0f, 20.0f));
		createBox(desert, "Wall", glm::vec3(0.0f, 1.0f, 75.0f), glm::vec3(120.0f, 2.0f, 1.0f));
		createBox(desert, "Crate", glm::vec3(10.0f, 0.5f, 10.0f), glm::vec3(1.0f));
		const AABB outpost = SceneBounds::GetContentBounds(desert);
		CHECK(outpost.GetSize().x == doctest::Approx(120.0f));
		CHECK(outpost.Min.y == doctest::Approx(0.0f));

		// A level imported as one mesh of 60 m, its player standing inside: smaller than a landscape, and nothing stands on it.
		Scene level("Level");
		createBox(level, "Level Mesh", glm::vec3(0.0f, 6.0f, 0.0f), glm::vec3(60.0f, 12.0f, 40.0f));
		createBox(level, "Player", glm::vec3(5.0f, 1.0f, 3.0f), glm::vec3(0.6f, 1.8f, 0.6f));
		CHECK(SceneBounds::GetContentBounds(level).GetSize().x == doctest::Approx(60.0f));

		// Something too small for surroundings that is at least half as large as the largest belongs to its group, which is
		// then no surroundings, however much wider than the rest its tiles are together.
		Scene plaza("Plaza");
		for (int x = -2; x <= 2; x++)
			createBox(plaza, "Paving", glm::vec3(80.0f * static_cast<float>(x), -0.5f, 0.0f), glm::vec3(80.0f, 1.0f, 80.0f));
		createBox(plaza, "Fountain", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(2.0f));
		bool hasSurroundings = false;
		CHECK(SceneBounds::GetContentBounds(plaza, nullptr, &hasSurroundings).GetSize().x == doctest::Approx(2.0f));
		CHECK(hasSurroundings);
		createBox(plaza, "Carpet", glm::vec3(0.0f, 0.01f, 0.0f), glm::vec3(1.0f, 0.02f, 45.0f));
		CHECK(SceneBounds::GetContentBounds(plaza, nullptr, &hasSurroundings).GetSize().x == doctest::Approx(400.0f));
		CHECK_FALSE(hasSurroundings);
	}

	TEST_CASE("The first look at a place is from above, whatever way its player looks; at something tall it is the camera's, never from below")
	{
		const auto look = [](const glm::vec3& size, const glm::vec3& cameraRotation, bool onGround = false)
		{
			EditorContext context(EditorContextSpecification { false });
			Scene& scene = *context.GetEditScene();
			CreateEntity(scene, "Content", glm::vec3(0.0f), size).AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
			if (onGround)
			{
				CreateEntity(scene, "Ground", glm::vec3(0.0f, size.y * -0.5f - 0.5f, 0.0f), glm::vec3(500.0f, 1.0f, 500.0f))
					.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
			}
			Entity camera = CreateEntity(scene, "Player Camera", glm::vec3(0.0f, 1.7f, 0.0f));
			camera.AddComponent<CameraComponent>();
			camera.GetTransform().Rotation = glm::quat(glm::radians(cameraRotation));
			camera.MarkModified<TransformComponent>();
			SceneView& view = context.GetViewport().GetView(1);
			REQUIRE(view.FrameScene(context));
			return glm::vec2(view.GetCamera().GetPitch(), view.GetCamera().GetYaw());
		};
		// A player's eye, level or looking up: 25 degrees down, the way it faces kept.
		for (const float pitch : { 0.0f, 20.0f })
		{
			const glm::vec2 angles = look(glm::vec3(60.0f, 8.0f, 40.0f), glm::vec3(pitch, 90.0f, 0.0f));
			CHECK(angles.x == doctest::Approx(-25.0f).epsilon(0.001));
			CHECK(angles.y == doctest::Approx(90.0f).epsilon(0.001));
		}
		// A camera that looks further down shows the place as its author chose, and so does one before a wall of blocks.
		CHECK(look(glm::vec3(60.0f, 8.0f, 40.0f), glm::vec3(-60.0f, 0.0f, 0.0f)).x == doctest::Approx(-60.0f).epsilon(0.001));
		CHECK(look(glm::vec3(10.0f, 20.0f, 1.0f), glm::vec3(-5.0f, 0.0f, 0.0f)).x == doctest::Approx(-5.0f).epsilon(0.001));
		CHECK(look(glm::vec3(10.0f, 20.0f, 1.0f), glm::vec3(30.0f, 0.0f, 0.0f)).x == doctest::Approx(0.0f).epsilon(0.001));
		// A tower on a landscape is a place: a level eye would look at it from among the trees around it.
		CHECK(look(glm::vec3(10.0f, 20.0f, 1.0f), glm::vec3(0.0f), true).x == doctest::Approx(-25.0f).epsilon(0.001));
	}

	TEST_CASE("A scene opened for the first time shows its content, not the ground around it")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("SceneGroundProject") / "Game";
		ViewportHarness harness;
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
		const auto create = [&harness](const char* name, const nlohmann::json& position, const nlohmann::json& scale)
		{
			harness.Run("entity.create", { { "name", name }, { "components", { { "Transform", { { "Translation", position }, { "Scale", scale } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		};
		harness.Run("scene.new", { { "name", "Level" } });
		create("Ground", { 0, -0.5, 0 }, { 180, 1, 180 });
		create("House", { 40, 3, 0 }, { 6, 6, 6 });
		const std::string level = harness.Run("scene.saveAs", { { "path", "Scenes/Level.stscene" } })["scene"].get<std::string>();
		harness.Run("scene.new");
		harness.Run("project.close");
		REQUIRE(FileSystem::Remove(directory / ".strata" / "EditorViewport.json"));
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory) } });
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.open", { { "scene", level } });
		CHECK(Near(ToVec3(harness.Run("camera.get")["target"]), glm::vec3(40.0f, 3.0f, 0.0f)));
	}

	TEST_CASE("Every scene keeps its own editor camera, and a scene seen for the first time is framed")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("SceneCameraProject") / "Game";
		const std::filesystem::path stateFile = directory / ".strata" / "EditorViewport.json";
		std::string first;
		std::string second;
		nlohmann::json movedCamera;
		{
			ViewportHarness harness;
			harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Game" } });
			harness.Run("scene.new", { { "name", "First" } });
			harness.Run("entity.create", { { "name", "Cube" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
			first = harness.Run("scene.saveAs", { { "path", "Scenes/First.stscene" } })["scene"].get<std::string>();
			harness.Run("scene.new", { { "name", "Second" } });
			harness.Run("entity.create", { { "name", "Far" }, { "components", { { "Transform", { { "Translation", { 50, 0, 0 } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
			second = harness.Run("scene.saveAs", { { "path", "Scenes/Second.stscene" } })["scene"].get<std::string>();
			harness.Run("project.setStartScene", { { "scene", first } });
			// Scenes saved in the editor keep the camera they were made with: the saved state goes, so both are new.
			harness.Run("scene.new");
		}
		REQUIRE(FileSystem::Remove(stateFile));
		{
			ViewportHarness harness;
			// First views frame each scene's content.
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory) } });
			CHECK(Near(ToVec3(harness.Run("camera.get")["target"]), glm::vec3(0.0f)));
			movedCamera = harness.Run("camera.set", { { "position", { 2, 3, 4 } }, { "target", { 0, 0.5f, 0 } } });
			harness.Run("viewport.setLayout", { { "layout", "quad" } });
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.open", { { "scene", second } });
			CHECK(Near(ToVec3(harness.Run("camera.get")["target"]), glm::vec3(50.0f, 0.0f, 0.0f)));
			// The quad's other views start on a scene they never showed where view 1 looks, along their axes.
			const nlohmann::json front = harness.Run("camera.get", { { "view", 3 } });
			CHECK(Near(ToVec3(front["target"]), glm::vec3(50.0f, 0.0f, 0.0f)));
			CHECK(front["axis"] == "front");
			CHECK(front["locked"] == true);
			harness.Run("viewport.setLayout", { { "layout", "single" } });

			// Back to the first scene: the view it was left with.
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.open", { { "scene", first } });
			CHECK(harness.Run("camera.get") == movedCamera);
		}

		// The cameras are saved per scene handle and come back with the project.
		const std::optional<std::string> text = FileSystem::ReadText(stateFile);
		REQUIRE(text);
		const std::optional<nlohmann::json> saved = JsonUtils::Parse(*text);
		REQUIRE(saved);
		REQUIRE((*saved)["Cameras"].is_object());
		CHECK((*saved)["Cameras"].size() == 2);
		CHECK((*saved)["Cameras"].contains(first));
		CHECK((*saved)["Cameras"].contains(second));
		std::string third;
		{
			ViewportHarness harness;
			// Opens the start scene, the first one.
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory) } });
			CHECK(harness.Run("camera.get") == movedCamera);
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.open", { { "scene", second } });
			CHECK(Near(ToVec3(harness.Run("camera.get")["target"]), glm::vec3(50.0f, 0.0f, 0.0f)));
			// A scene deleted meanwhile loses its camera when the project closes.
			harness.Run("scene.new", { { "name", "Third" } });
			third = harness.Run("scene.saveAs", { { "path", "Scenes/Third.stscene" } })["scene"].get<std::string>();
			Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.open", { { "scene", first } });
			CHECK(harness.Context.GetViewport().HasSceneCamera(*UUIDFromJson(third)));
			harness.Run("asset.delete", { { "asset", third } });
		}
		const std::optional<nlohmann::json> pruned = JsonUtils::Parse(*FileSystem::ReadText(stateFile));
		REQUIRE(pruned);
		CHECK((*pruned)["Cameras"].size() == 2);
		CHECK_FALSE((*pruned)["Cameras"].contains(third));

		// A state file written before per-scene cameras has one camera: the start scene gets it instead of framing.
		REQUIRE(FileSystem::WriteText(stateFile, "{ \"Strata\": { \"Format\": \"EditorViewport\", \"Version\": 1 }, \"Camera\": { \"Target\": [7, 8, 9], "
			"\"Distance\": 3, \"Yaw\": 10, \"Pitch\": -5, \"FOV\": 40 }, \"Settings\": { \"ShowGrid\": false } }"));
		ViewportHarness harness;
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "project.open", { { "path", FileSystem::ToUTF8(directory) } });
		const nlohmann::json camera = harness.Run("camera.get");
		CHECK(Near(ToVec3(camera["target"]), glm::vec3(7.0f, 8.0f, 9.0f)));
		CHECK(camera["fov"] == 40.0);
		CHECK_FALSE(harness.Context.GetViewport().GetSettings().ShowGrid);
		// It belonged to that scene: the other scene gets a first view of its own.
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.open", { { "scene", second } });
		CHECK(Near(ToVec3(harness.Run("camera.get")["target"]), glm::vec3(50.0f, 0.0f, 0.0f)));
	}

	TEST_CASE("Opening a copy of the Tetris sample frames its well")
	{
		std::string error;
		const std::filesystem::path copy = Tests::CopySampleProject("Tetris", &error);
		REQUIRE_MESSAGE(!copy.empty(), error);

		EditorContext context(EditorContextSpecification { false });
		REQUIRE_MESSAGE(context.OpenProject(copy, &error), error);
		REQUIRE(context.GetSceneHandle().IsValid());

		// The renderable content (walls, floor, backdrops, the world-space label; not the camera, light or HUD) projected
		// into the default capture size covers a good part of the image and lies fully inside it.
		Scene& scene = *context.GetEditScene();
		const AABB bounds = SceneBounds::GetSceneBounds(scene);
		REQUIRE(bounds.IsValid());
		CHECK(bounds.Max.z < 2.0f); // The camera at z = 30 does not count
		const glm::vec2 size(static_cast<float>(EditorViewport::c_DefaultWidth), static_cast<float>(EditorViewport::c_DefaultHeight));
		const EditorCamera& camera = context.GetViewport().GetCamera();
		const glm::mat4 viewProjection = camera.GetProjectionMatrix(size.x / size.y) * camera.GetViewMatrix();
		glm::vec2 minimum(std::numeric_limits<float>::max());
		glm::vec2 maximum(std::numeric_limits<float>::lowest());
		for (int corner = 0; corner < 8; corner++)
		{
			const glm::vec3 point((corner & 1) ? bounds.Max.x : bounds.Min.x, (corner & 2) ? bounds.Max.y : bounds.Min.y, (corner & 4) ? bounds.Max.z : bounds.Min.z);
			const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
			REQUIRE(clip.w > 0.0f);
			const glm::vec2 pixel = (glm::vec2(clip.x, -clip.y) / clip.w * 0.5f + 0.5f) * size;
			minimum = glm::min(minimum, pixel);
			maximum = glm::max(maximum, pixel);
		}
		CHECK(minimum.x >= 0.0f);
		CHECK(minimum.y >= 0.0f);
		CHECK(maximum.x <= size.x);
		CHECK(maximum.y <= size.y);
		const float coverage = (maximum.x - minimum.x) * (maximum.y - minimum.y) / (size.x * size.y);
		MESSAGE("Tetris: the renderable bounds cover ", coverage * 100.0f, "% of the first view");
		CHECK(coverage >= 0.30f);
		// Seen from where the game's camera looks: straight along -Z.
		CHECK(camera.GetYaw() == doctest::Approx(0.0f));
		CHECK(camera.GetPitch() == doctest::Approx(0.0f));
	}

	TEST_CASE("Skinned models are measured standing in their rest pose: bounds, dropping to the ground and framing")
	{
		ViewportHarness harness;
		// The Z-up arm: in its bind pose it lies along +Z; its skeleton stands it up along +Y from 0 to 2.
		AssetManagerBase& manager = *AssetManager::GetActive();
		const Tests::ImportedArm arm = Tests::ImportSkinnedArm(manager, Tests::ZUpArmOptions(), 0xB0B0'0001ull);
		AssetMetadata metadata;
		metadata.Handle = arm.Handle;
		metadata.Name = "Arm";
		manager.AddMemoryAsset(arm.ArmModel, metadata);
		const std::string id = harness.Run("prefab.instantiate", { { "prefab", UUIDToJson(arm.Handle) } })["id"].get<std::string>();
		// The edited scene's preview poses the new animator in the next frame.
		harness.Context.Update(Timestep(1.0f / 60.0f));
		Scene& scene = *harness.Context.GetEditScene();
		const Entity root = scene.GetEntityByUUID(*UUIDFromJson(nlohmann::json(id)));
		REQUIRE(root);
		Entity mesh;
		for (Entity child : root.GetChildren())
		{
			if (child.HasComponent<SkinComponent>())
				mesh = child;
		}
		REQUIRE(mesh);

		const AABB bounds = SceneBounds::GetEntityBounds(scene, root);
		REQUIRE(bounds.IsValid());
		CHECK(Near(bounds.Min, glm::vec3(-0.1f, 0.0f, -0.1f), 1e-4f));
		CHECK(Near(bounds.Max, glm::vec3(0.1f, 2.0f, 0.1f), 1e-4f));
		// The renderer bounds the posed proxy the same way.
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(AssetManager::GetActive());
		const uint32_t proxy = renderScene.FindProxy(mesh.GetHandle());
		REQUIRE(proxy != RenderScene::c_InvalidIndex);
		CHECK((renderScene.GetProxyFlags(proxy) & RenderProxyFlags::Skinned) != 0);
		CHECK(Near(renderScene.GetWorldBounds(proxy).Min, bounds.Min, 1e-4f));
		CHECK(Near(renderScene.GetWorldBounds(proxy).Max, bounds.Max, 1e-4f));

		// Lifted above a floor whose top is y = 0, it drops onto its lowest point.
		harness.Run("entity.create", { { "name", "Floor" }, { "components", {
			{ "Transform", { { "Translation", { 0, -0.5, 0 } }, { "Scale", { 20, 1, 20 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
		harness.Run("component.set", { { "entity", id }, { "component", "Transform" }, { "values", { { "Translation", { 0, 3, 0 } } } } });
		harness.Run("entity.dropToGround", { { "entities", { id } } });
		CHECK(root.GetComponent<TransformComponent>().Translation.y == doctest::Approx(0.0f).epsilon(1e-4));
		CHECK(SceneBounds::GetEntityBounds(scene, root).Min.y == doctest::Approx(0.0f).epsilon(1e-4));

		// Framed upright: the view's target is the arm's middle, a unit above the floor.
		const nlohmann::json camera = harness.Run("camera.focus", { { "entities", { id } } });
		CHECK(Near(ToVec3(camera["target"]), glm::vec3(0.0f, 1.0f, 0.0f), 1e-3f));
	}
}

TEST_SUITE("Editor.Viewport")
{
	TEST_CASE("A view's settings choose its scene gizmos: the Joints overlay turns every joint off, the outlined entities get whole gizmos")
	{
		Scene scene("Gizmos");
		std::vector<Entity> outlined = { scene.CreateEntity("Door"), scene.CreateEntity("Hinge Joint") };
		std::sort(outlined.begin(), outlined.end(), [](const Entity& a, const Entity& b) { return a.GetHandle() < b.GetHandle(); });
		ViewportSettings settings;
		REQUIRE(settings.ShowJoints);
		SceneGizmoSettings gizmos = MakeViewGizmoSettings(settings, outlined);
		CHECK(gizmos.Joints);
		CHECK_FALSE(gizmos.AllJoints);
		REQUIRE(gizmos.JointEntities.size() == 2);
		CHECK(gizmos.JointEntities.data() == outlined.data());
		CHECK(gizmos.ColliderEntities.data() == outlined.data());
		CHECK(gizmos.LightRangeEntities.data() == outlined.data());
		CHECK_FALSE(gizmos.AllLightRanges);
		CHECK(gizmos.CameraFrustumEntities.data() == outlined.data());
		CHECK_FALSE(gizmos.AllCameraFrustums);
		CHECK(gizmos.AllColliders == settings.AllColliders);

		settings.ShowJoints = false;
		settings.AllColliders = !settings.AllColliders;
		gizmos = MakeViewGizmoSettings(settings, outlined);
		CHECK_FALSE(gizmos.Joints);
		CHECK(gizmos.AllColliders == settings.AllColliders);
	}
}
