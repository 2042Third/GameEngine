#include <doctest/doctest.h>

#include "Strata/Math/Math.h"
#include "Strata/Renderer/DebugDraw.h"
#include "Strata/Renderer/ProxyVisibility.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneGizmos.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"

#if ST_WITH_PHYSICS
	#include "Asset/AssetTestUtils.h"
	#include "Renderer/MeshTestUtils.h"
	#include "Strata/Asset/AssetManager.h"
	#include "Strata/Physics/PhysicsComponents.h"
	#include "Strata/Renderer/Mesh.h"
#endif

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace Strata;

namespace
{

	// Largest distance of any vertex from a point.
	float MaxDistance(std::span<const DebugLineVertex> vertices, const glm::vec3& point)
	{
		float distance = 0.0f;
		for (const DebugLineVertex& vertex : vertices)
			distance = std::max(distance, glm::length(vertex.Position - point));
		return distance;
	}

	float MinDistance(std::span<const DebugLineVertex> vertices, const glm::vec3& point)
	{
		float distance = std::numeric_limits<float>::max();
		for (const DebugLineVertex& vertex : vertices)
			distance = std::min(distance, glm::length(vertex.Position - point));
		return distance;
	}

}

TEST_SUITE("Renderer.DebugDraw")
{
	TEST_CASE("Lines go into the list of their depth mode with packed colors")
	{
		DebugDraw debugDraw;
		CHECK(debugDraw.IsEmpty());
		debugDraw.Line(glm::vec3(0.0f), glm::vec3(1.0f, 2.0f, 3.0f), glm::vec4(1.0f, 0.5f, 0.0f, 1.0f));
		debugDraw.Line(glm::vec3(0.0f), glm::vec3(1.0f), glm::vec4(0.0f, 0.0f, 1.0f, 0.5f), DebugDrawDepth::OnTop);
		REQUIRE(debugDraw.GetLines(DebugDrawDepth::Tested).size() == 2);
		REQUIRE(debugDraw.GetLines(DebugDrawDepth::OnTop).size() == 2);
		CHECK(debugDraw.GetLineCount() == 2);
		CHECK(debugDraw.GetLines(DebugDrawDepth::Tested)[1].Position == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(debugDraw.GetLines(DebugDrawDepth::Tested)[0].Color == 0xFF0080FFu); // RGBA8, red in the lowest byte
		CHECK(debugDraw.GetLines(DebugDrawDepth::OnTop)[0].Color == 0x80FF0000u);
		CHECK(DebugDraw::PackColor(glm::vec4(2.0f, -1.0f, 0.0f, 1.0f)) == 0xFF0000FFu); // Clamped
		// Non-finite components (e.g. a broken TextComponent color) become 0 instead of an undefined conversion.
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float infinity = std::numeric_limits<float>::infinity();
		CHECK(DebugDraw::PackColor(glm::vec4(nan, infinity, -infinity, 1.0f)) == 0xFF000000u);
		CHECK(DebugDraw::PackColor(glm::vec4(1.0f, 1.0f, 1.0f, nan)) == 0x00FFFFFFu);

		// Non-finite input is dropped instead of producing garbage lines.
		debugDraw.Line(glm::vec3(std::numeric_limits<float>::quiet_NaN()), glm::vec3(0.0f), glm::vec4(1.0f));
		debugDraw.Line(glm::vec3(0.0f), glm::vec3(std::numeric_limits<float>::infinity()), glm::vec4(1.0f));
		CHECK(debugDraw.GetLineCount() == 2);

		debugDraw.Clear();
		CHECK(debugDraw.IsEmpty());
		CHECK(debugDraw.GetLineCount() == 0);
	}

	TEST_CASE("Triangles go into the list of their depth mode, apart from the lines, and non-finite ones are dropped")
	{
		DebugDraw debugDraw;
		debugDraw.Triangle(glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec4(0.0f, 0.0f, 1.0f, 0.5f));
		debugDraw.Triangle(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f), DebugDraw::PackColor(glm::vec4(1.0f)), DebugDrawDepth::OnTop);
		CHECK_FALSE(debugDraw.IsEmpty());
		CHECK(debugDraw.GetLineCount() == 0);
		CHECK(debugDraw.GetTriangleCount() == 2);
		REQUIRE(debugDraw.GetTriangles(DebugDrawDepth::Tested).size() == 3);
		REQUIRE(debugDraw.GetTriangles(DebugDrawDepth::OnTop).size() == 3);
		CHECK(debugDraw.GetTriangles(DebugDrawDepth::Tested)[1].Position == glm::vec3(1.0f, 0.0f, 0.0f));
		CHECK(debugDraw.GetTriangles(DebugDrawDepth::Tested)[2].Color == 0x80FF0000u);
		CHECK(debugDraw.GetTriangles(DebugDrawDepth::OnTop)[0].Color == 0xFFFFFFFFu);

		const float nan = std::numeric_limits<float>::quiet_NaN();
		debugDraw.Triangle(glm::vec3(nan), glm::vec3(0.0f), glm::vec3(1.0f), glm::vec4(1.0f));
		debugDraw.Triangle(glm::vec3(0.0f), glm::vec3(1.0f), glm::vec3(std::numeric_limits<float>::infinity()), 0xFFFFFFFFu);
		CHECK(debugDraw.GetTriangleCount() == 2);

		debugDraw.Clear();
		CHECK(debugDraw.IsEmpty());
		CHECK(debugDraw.GetTriangleCount() == 0);
	}

	TEST_CASE("Boxes, spheres, circles and cones have the expected outlines")
	{
		DebugDraw debugDraw;
		const glm::vec4 white(1.0f);

		debugDraw.Box(AABB(glm::vec3(-1.0f, 0.0f, 2.0f), glm::vec3(1.0f, 2.0f, 4.0f)), white);
		CHECK(debugDraw.GetLineCount() == 12);
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
		{
			CHECK(std::abs(vertex.Position.x) == doctest::Approx(1.0f));
			CHECK((vertex.Position.y == doctest::Approx(0.0f) || vertex.Position.y == doctest::Approx(2.0f)));
			CHECK((vertex.Position.z == doctest::Approx(2.0f) || vertex.Position.z == doctest::Approx(4.0f)));
		}
		debugDraw.Clear();
		debugDraw.Box(AABB(), white); // Empty boxes draw nothing
		CHECK(debugDraw.IsEmpty());

		// Oriented boxes follow their transform, scale included.
		const glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 0.0f)) * glm::mat4_cast(glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f)))
			* glm::scale(glm::mat4(1.0f), glm::vec3(2.0f));
		debugDraw.Box(transform, glm::vec3(0.5f), white);
		CHECK(debugDraw.GetLineCount() == 12);
		CHECK(MaxDistance(debugDraw.GetLines(DebugDrawDepth::Tested), glm::vec3(5.0f, 0.0f, 0.0f)) == doctest::Approx(std::sqrt(3.0f)));
		debugDraw.Clear();

		const glm::vec3 center(1.0f, 2.0f, 3.0f);
		debugDraw.Sphere(center, 2.0f, white, DebugDrawDepth::Tested, 16);
		CHECK(debugDraw.GetLineCount() == 3 * 16);
		CHECK(MaxDistance(debugDraw.GetLines(DebugDrawDepth::Tested), center) == doctest::Approx(2.0f));
		CHECK(MinDistance(debugDraw.GetLines(DebugDrawDepth::Tested), center) == doctest::Approx(2.0f));
		debugDraw.Clear();
		debugDraw.Sphere(center, 0.0f, white);
		debugDraw.Circle(center, glm::vec3(0.0f), 1.0f, white);
		CHECK(debugDraw.IsEmpty());

		// A circle lies in the plane perpendicular to its normal.
		debugDraw.Circle(center, glm::vec3(0.0f, 0.0f, 3.0f), 1.5f, white, DebugDrawDepth::Tested, 8);
		CHECK(debugDraw.GetLineCount() == 8);
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
		{
			CHECK(vertex.Position.z == doctest::Approx(3.0f));
			CHECK(glm::length(vertex.Position - center) == doctest::Approx(1.5f));
		}
		debugDraw.Clear();

		// Cone: base circle plus four side lines from the apex.
		debugDraw.Cone(glm::vec3(0.0f), glm::vec3(0.0f, -2.0f, 0.0f), 4.0f, glm::radians(45.0f), white, DebugDrawDepth::Tested, 12);
		CHECK(debugDraw.GetLineCount() == 12 + 4);
		CHECK(MaxDistance(debugDraw.GetLines(DebugDrawDepth::Tested), glm::vec3(0.0f, -4.0f, 0.0f)) == doctest::Approx(4.0f));
		debugDraw.Clear();
		debugDraw.Cone(glm::vec3(0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 4.0f, glm::radians(90.0f), white);
		CHECK(debugDraw.IsEmpty());
	}

	TEST_CASE("Arrows, capsules and frustums")
	{
		DebugDraw debugDraw;
		const glm::vec4 white(1.0f);

		debugDraw.Arrow(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -5.0f), white, DebugDrawDepth::OnTop);
		CHECK(debugDraw.GetLines(DebugDrawDepth::OnTop).size() == 2 * 5);
		// The head (four lines from the tip) is at most a fifth of the length and at most the head size.
		for (size_t index = 2; index < 10; index += 2)
		{
			const DebugLineVertex& tip = debugDraw.GetLines(DebugDrawDepth::OnTop)[index];
			const DebugLineVertex& barb = debugDraw.GetLines(DebugDrawDepth::OnTop)[index + 1];
			CHECK(tip.Position == glm::vec3(0.0f, 0.0f, -5.0f));
			CHECK(barb.Position.z == doctest::Approx(-4.75f));
		}
		debugDraw.Clear();
		debugDraw.Arrow(glm::vec3(1.0f), glm::vec3(1.0f), white);
		CHECK(debugDraw.IsEmpty());

		// Capsule: every point lies on the surface around its axis segment.
		const glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 2.0f, 0.0f));
		debugDraw.Capsule(transform, 0.5f, 1.0f, white, DebugDrawDepth::Tested, 16);
		CHECK(debugDraw.GetLineCount() > 30);
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
		{
			const float axisY = std::clamp(vertex.Position.y, 1.0f, 3.0f);
			CHECK(glm::length(vertex.Position - glm::vec3(0.0f, axisY, 0.0f)) == doctest::Approx(0.5f).epsilon(0.001));
		}
		debugDraw.Clear();

		// Frustum: near corners at depth 1, far corners at depth 0 (reversed-Z).
		const glm::mat4 projection = Math::PerspectiveReverseZ(glm::radians(90.0f), 1.0f, 1.0f, 10.0f);
		REQUIRE(debugDraw.Frustum(projection, white));
		CHECK(debugDraw.GetLineCount() == 12);
		float nearest = std::numeric_limits<float>::max();
		float farthest = 0.0f;
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
		{
			nearest = std::min(nearest, -vertex.Position.z);
			farthest = std::max(farthest, -vertex.Position.z);
		}
		CHECK(nearest == doctest::Approx(1.0f));
		CHECK(farthest == doctest::Approx(10.0f));
		debugDraw.Clear();
		CHECK_FALSE(debugDraw.Frustum(Math::PerspectiveReverseZInfinite(glm::radians(90.0f), 1.0f, 1.0f), white));
		CHECK(debugDraw.IsEmpty());
	}

#if ST_WITH_PHYSICS
	TEST_CASE("Scene gizmos show lights, cameras and colliders")
	{
		Scene scene;
		Entity lamp = scene.CreateEntity("Lamp");
		lamp.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 2.0f, 3.0f);
		PointLightComponent& pointLight = lamp.AddComponent<PointLightComponent>();
		pointLight.Range = 4.0f;
		pointLight.Color = glm::vec3(1.0f, 0.0f, 0.0f);

		Entity sun = scene.CreateEntity("Sun");
		sun.AddComponent<DirectionalLightComponent>();
		Entity spot = scene.CreateEntity("Spot");
		spot.AddComponent<SpotLightComponent>();
		Entity camera = scene.CreateEntity("Camera");
		camera.AddComponent<CameraComponent>();
		Entity crate = scene.CreateEntity("Crate");
		crate.GetComponent<TransformComponent>().Translation = glm::vec3(10.0f, 0.0f, 0.0f);
		crate.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		crate.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(0.5f);
		Entity ball = scene.CreateEntity("Ball");
		ball.GetComponent<TransformComponent>().Scale = glm::vec3(1.0f, 3.0f, 1.0f);
		ball.AddComponent<SphereColliderComponent>().Radius = 0.5f;
		Entity pill = scene.CreateEntity("Pill");
		pill.AddComponent<CapsuleColliderComponent>();
		Entity hidden = scene.CreateEntity("Hidden");
		hidden.AddComponent<PointLightComponent>();
		hidden.SetActive(false);
		scene.UpdateWorldTransforms();

		DebugDraw debugDraw;
		SceneGizmoSettings settings;
		settings.Cameras = false;
		settings.Colliders = false;
		DrawSceneGizmos(debugDraw, scene, settings);
		// Directional arrow (5 lines), point light sphere (3 x 32), spot cone (32 + 4); the inactive light draws nothing.
		CHECK(debugDraw.GetLineCount() == 5 + 96 + 36);
		const std::span<const DebugLineVertex> sphere = debugDraw.GetLines(DebugDrawDepth::Tested).subspan(2 * 5, 2 * 96);
		CHECK(sphere[0].Color == DebugDraw::PackColor(glm::vec4(1.0f, 0.0f, 0.0f, 1.0f)));
		CHECK(MaxDistance(sphere, glm::vec3(1.0f, 2.0f, 3.0f)) == doctest::Approx(4.0f));
		CHECK(MinDistance(sphere, glm::vec3(1.0f, 2.0f, 3.0f)) == doctest::Approx(4.0f));

		debugDraw.Clear();
		settings = SceneGizmoSettings();
		settings.Lights = false;
		settings.Depth = DebugDrawDepth::OnTop;
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLines(DebugDrawDepth::Tested).empty());
		// Camera frustum (12), box (12), sphere (96) and capsule.
		const std::span<const DebugLineVertex> shapes = debugDraw.GetLines(DebugDrawDepth::OnTop);
		CHECK(shapes.size() / 2 > 12 + 12 + 96);
		// The box collider is scaled with its entity: 2 x 1 x 1 around (10, 0, 0).
		const std::span<const DebugLineVertex> box = shapes.subspan(2 * 12, 2 * 12);
		for (const DebugLineVertex& vertex : box)
		{
			CHECK(std::abs(vertex.Position.x - 10.0f) == doctest::Approx(1.0f));
			CHECK(std::abs(vertex.Position.y) == doctest::Approx(0.5f));
		}
		// The sphere collider takes the largest scale: radius 1.5.
		CHECK(MaxDistance(shapes.subspan(2 * 24, 2 * 96), glm::vec3(0.0f)) == doctest::Approx(1.5f));
		// The camera frustum stops at the maximum length.
		float farthest = 0.0f;
		for (const DebugLineVertex& vertex : shapes.subspan(0, 2 * 12))
			farthest = std::max(farthest, -vertex.Position.z);
		CHECK(farthest == doctest::Approx(settings.MaxCameraFrustumLength));
	}
#endif

	TEST_CASE("Only the listed cameras' frustums are long: the others, perspective or orthographic, end at the display size")
	{
		// Three cameras looking down -Z, far enough apart along X that their frustums' lines tell them apart.
		Scene scene;
		const auto addCamera = [&scene](const char* name, float x, ProjectionType projection)
		{
			Entity entity = scene.CreateEntity(name);
			entity.GetComponent<TransformComponent>().Translation = glm::vec3(x, 0.0f, 0.0f);
			entity.AddComponent<CameraComponent>().Projection = projection;
			return entity;
		};
		const Entity left = addCamera("Left", -100.0f, ProjectionType::Perspective);
		const Entity middle = addCamera("Middle", 0.0f, ProjectionType::Perspective);
		const Entity ortho = addCamera("Ortho", 100.0f, ProjectionType::Orthographic);
		scene.UpdateWorldTransforms();

		DebugDraw debugDraw;
		SceneGizmoSettings settings;
		settings.Lights = false;
		settings.Colliders = false;
		settings.Depth = DebugDrawDepth::OnTop;
		// How far each camera's frustum reaches, its lines found by their distance along X.
		const auto lengths = [&](std::vector<Entity> listed)
		{
			std::sort(listed.begin(), listed.end(), [](const Entity& a, const Entity& b) { return a.GetHandle() < b.GetHandle(); });
			debugDraw.Clear();
			settings.AllCameraFrustums = false;
			settings.CameraFrustumEntities = listed;
			DrawSceneGizmos(debugDraw, scene, settings);
			std::array<float, 3> reach {};
			for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::OnTop))
			{
				const size_t camera = vertex.Position.x < -50.0f ? 0 : (vertex.Position.x > 50.0f ? 2 : 1);
				reach[camera] = std::max(reach[camera], -vertex.Position.z);
			}
			return reach;
		};
		std::array<float, 3> reach = lengths({});
		for (float length : reach)
			CHECK(length == doctest::Approx(settings.CameraDisplaySize));
		reach = lengths({ middle });
		CHECK(reach[0] == doctest::Approx(settings.CameraDisplaySize));
		CHECK(reach[1] == doctest::Approx(settings.MaxCameraFrustumLength));
		CHECK(reach[2] == doctest::Approx(settings.CameraDisplaySize));
		reach = lengths({ ortho, left });
		CHECK(reach[0] == doctest::Approx(settings.MaxCameraFrustumLength));
		CHECK(reach[1] == doctest::Approx(settings.CameraDisplaySize));
		CHECK(reach[2] == doctest::Approx(settings.MaxCameraFrustumLength));
		// Every frustum long, as before the setting.
		settings.AllCameraFrustums = true;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		float farthest = 0.0f;
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::OnTop))
			farthest = std::max(farthest, -vertex.Position.z);
		CHECK(farthest == doctest::Approx(settings.MaxCameraFrustumLength));
	}

#if ST_WITH_PHYSICS
	TEST_CASE("Character controllers show an upright capsule standing on their origin")
	{
		Scene scene;
		Entity character = scene.CreateEntity("Character");
		TransformComponent& transform = character.GetComponent<TransformComponent>();
		transform.Translation = glm::vec3(5.0f, 1.0f, 0.0f);
		// Neither rotation nor scale changes a controller's shape.
		transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		transform.Scale = glm::vec3(3.0f);
		CharacterControllerComponent& controller = character.AddComponent<CharacterControllerComponent>();
		controller.Height = 2.0f;
		controller.Radius = 0.5f;
		scene.UpdateWorldTransforms();

		DebugDraw debugDraw;
		SceneGizmoSettings settings;
		settings.Lights = false;
		settings.Cameras = false;
		DrawSceneGizmos(debugDraw, scene, settings);
		const std::span<const DebugLineVertex> lines = debugDraw.GetLines(DebugDrawDepth::Tested);
		REQUIRE_FALSE(lines.empty());
		glm::vec3 low(1.0e9f);
		glm::vec3 high(-1.0e9f);
		for (const DebugLineVertex& vertex : lines)
		{
			low = glm::min(low, vertex.Position);
			high = glm::max(high, vertex.Position);
		}
		CHECK(low.y == doctest::Approx(1.0f));
		CHECK(high.y == doctest::Approx(3.0f));
		CHECK(low.x == doctest::Approx(4.5f));
		CHECK(high.x == doctest::Approx(5.5f));
		CHECK(high.z == doctest::Approx(0.5f));
		const size_t lineCount = debugDraw.GetLineCount();

		// Only the selection's, when the settings list entities.
		debugDraw.Clear();
		settings.AllColliders = false;
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.IsEmpty());
		const std::vector<Entity> selection = { character };
		settings.ColliderEntities = selection;
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == lineCount);
	}
#endif

	TEST_CASE("Scene gizmos leave out what the view's visibility filter excludes, and only that")
	{
		Scene scene;
		Entity sun = scene.CreateEntity("Sun");
		sun.AddComponent<DirectionalLightComponent>();
		Entity lamp = scene.CreateEntity("Lamp");
		lamp.AddComponent<PointLightComponent>();
		Entity spot = scene.CreateEntity("Spot");
		spot.AddComponent<SpotLightComponent>();
		Entity camera = scene.CreateEntity("Camera");
		camera.AddComponent<CameraComponent>();
		scene.UpdateWorldTransforms();
		RenderScene& renderScene = RenderScene::Get(scene);
		const std::vector<Entity> entities = { sun, lamp, spot, camera };

		SceneGizmoSettings settings;
		settings.VisibilityScene = &renderScene;
		settings.Visibility.Exclude = ProxyVisibilityBits::EditorHidden;
		const auto count = [&]()
		{
			DebugDraw debugDraw;
			DrawSceneGizmos(debugDraw, scene, settings);
			return debugDraw.GetLineCount();
		};
		const size_t all = count();
		REQUIRE(all > 0);

		// Each entity alone shown: its lines, which add up to all of them; all hidden: none.
		for (const Entity entity : entities)
			renderScene.SetVisibilityBits(entity.GetHandle(), ProxyVisibilityBits::EditorHidden);
		CHECK(count() == 0);
		size_t sum = 0;
		for (const Entity entity : entities)
		{
			CAPTURE(entity.GetName());
			renderScene.SetVisibilityBits(entity.GetHandle(), 0);
			const size_t own = count();
			CHECK(own > 0);
			sum += own;
			renderScene.SetVisibilityBits(entity.GetHandle(), ProxyVisibilityBits::EditorHidden);
		}
		CHECK(sum == all);

		// A bit the filter does not exclude (another view's local view) leaves everything drawn; without a render scene too.
		for (const Entity entity : entities)
			renderScene.SetVisibilityBits(entity.GetHandle(), ProxyVisibilityBits::InLocalView(1));
		CHECK(count() == all);
		for (const Entity entity : entities)
			renderScene.SetVisibilityBits(entity.GetHandle(), ProxyVisibilityBits::EditorHidden);
		settings.VisibilityScene = nullptr;
		CHECK(count() == all);
	}

	TEST_CASE("Arcs turn right-handed about their normal from their start direction, in a full circle's segments")
	{
		DebugDraw debugDraw;
		const glm::vec3 center(1.0f, 2.0f, 3.0f);
		// A quarter turn about +Y from +X ends at -Z: 8 of a circle's 32 segments.
		debugDraw.Arc(center, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f, 0.5f, 0.0f), 2.0f, 0.0f, glm::half_pi<float>(), glm::vec4(1.0f));
		REQUIRE(debugDraw.GetLineCount() == 8);
		const std::span<const DebugLineVertex> arc = debugDraw.GetLines(DebugDrawDepth::Tested);
		CHECK(glm::length(arc.front().Position - (center + glm::vec3(2.0f, 0.0f, 0.0f))) < 1e-4f);
		CHECK(glm::length(arc.back().Position - (center + glm::vec3(0.0f, 0.0f, -2.0f))) < 1e-4f);
		CHECK(MinDistance(arc, center) == doctest::Approx(2.0f));
		CHECK(MaxDistance(arc, center) == doctest::Approx(2.0f));
		for (size_t index = 1; index + 1 < arc.size(); index += 2)
			CHECK(glm::length(arc[index].Position - arc[index + 1].Position) < 1e-5f); // Connected

		// Spans beyond a turn draw one turn; empty spans, degenerate axes and non-finite values draw nothing.
		debugDraw.Clear();
		debugDraw.Arc(center, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 1.0f, -10.0f, 10.0f, glm::vec4(1.0f));
		CHECK(debugDraw.GetLineCount() == 32);
		debugDraw.Clear();
		debugDraw.Arc(center, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 1.0f, 1.0f, 1.0f, glm::vec4(1.0f));
		debugDraw.Arc(center, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 1.0f, 1.0f, 0.5f, glm::vec4(1.0f));
		debugDraw.Arc(center, glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 1.0f, 0.0f, 1.0f, glm::vec4(1.0f));
		debugDraw.Arc(center, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 3.0f, 0.0f), 1.0f, 0.0f, 1.0f, glm::vec4(1.0f));
		debugDraw.Arc(center, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 0.0f, 0.0f, 1.0f, glm::vec4(1.0f));
		debugDraw.Arc(center, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), 1.0f, 0.0f, std::numeric_limits<float>::infinity(), glm::vec4(1.0f));
		CHECK(debugDraw.IsEmpty());
	}

	TEST_CASE("Circles close exactly on points from the unit circle tables")
	{
		DebugDraw debugDraw;
		for (uint32_t segments : { 3u, 32u, 128u, 200u })
		{
			CAPTURE(segments);
			debugDraw.Clear();
			debugDraw.Circle(glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f, 1.0f, 0.0f), 2.0f, glm::vec4(1.0f), DebugDrawDepth::Tested, segments);
			const std::span<const DebugLineVertex> lines = debugDraw.GetLines(DebugDrawDepth::Tested);
			REQUIRE(lines.size() == 2 * segments);
			CHECK(lines.front().Position == lines.back().Position);
			CHECK(MaxDistance(lines, glm::vec3(1.0f, 2.0f, 3.0f)) == doctest::Approx(2.0f));
			CHECK(MinDistance(lines, glm::vec3(1.0f, 2.0f, 3.0f)) == doctest::Approx(2.0f));
		}
	}

	TEST_CASE("Rect lights show their face's outline, the way they shine and their reach; far away an icon")
	{
		Scene scene;
		Entity panel = scene.CreateEntity("Panel");
		TransformComponent& transform = panel.GetComponent<TransformComponent>();
		transform.Translation = glm::vec3(0.0f, 3.0f, -6.0f);
		transform.Rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f)); // Shines down
		transform.Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		RectLightComponent& light = panel.AddComponent<RectLightComponent>(); // 1 x 0.5 m: 2 x 0.5 m in the world
		light.Color = glm::vec3(0.0f, 1.0f, 0.0f);
		light.Range = 4.0f;
		Entity off = scene.CreateEntity("Off");
		off.AddComponent<RectLightComponent>();
		off.SetActive(false);
		scene.UpdateWorldTransforms();

		DebugDraw debugDraw;
		SceneGizmoSettings settings;
		settings.Cameras = false;
		settings.Colliders = false;
		DrawSceneGizmos(debugDraw, scene, settings);
		// The outline (4), the stroke along the normal (1) and the reach (3 x 32): the inactive light draws nothing.
		const std::span<const DebugLineVertex> lines = debugDraw.GetLines(DebugDrawDepth::Tested);
		REQUIRE(debugDraw.GetLineCount() == 4 + 1 + 96);
		CHECK(lines[0].Color == DebugDraw::PackColor(glm::vec4(0.0f, 1.0f, 0.0f, 1.0f)));
		for (const DebugLineVertex& vertex : lines.subspan(0, 2 * 4))
		{
			CHECK(std::abs(vertex.Position.x) == doctest::Approx(1.0f));
			CHECK(vertex.Position.y == doctest::Approx(3.0f));
			CHECK(std::abs(vertex.Position.z + 6.0f) == doctest::Approx(0.25f));
		}
		// The stroke goes down from the center, a quarter of the shorter side long.
		CHECK(lines[8].Position == glm::vec3(0.0f, 3.0f, -6.0f));
		CHECK(glm::length(lines[9].Position - glm::vec3(0.0f, 2.875f, -6.0f)) < 1e-5f);
		const float reach = 4.0f + std::sqrt(1.0f + 0.25f * 0.25f);
		CHECK(MaxDistance(lines.subspan(2 * 5, 2 * 96), glm::vec3(0.0f, 3.0f, -6.0f)) == doctest::Approx(reach));

		// Two-sided: a stroke each way. Without its range listed, the outline and strokes alone.
		light.TwoSided = true;
		const Entity none[] = { off };
		settings.AllLightRanges = false;
		settings.LightRangeEntities = none;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		REQUIRE(debugDraw.GetLineCount() == 4 + 2);
		CHECK(glm::length(debugDraw.GetLines(DebugDrawDepth::Tested)[11].Position - glm::vec3(0.0f, 3.125f, -6.0f)) < 1e-5f);

		// Seen from far away (its face under MinShapePixels on screen): a diamond with a small rectangle in it.
		SceneGizmoView view;
		view.ViewProjection = Math::PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 5000.0f) * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -300.0f));
		view.Position = glm::vec3(0.0f, 0.0f, 300.0f);
		view.ViewportHeight = 720.0f;
		settings.View = view;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 4 + 4);
		// Near it, the outline again.
		view.ViewProjection = Math::PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 5000.0f) * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -2.0f));
		view.Position = glm::vec3(0.0f, 0.0f, 2.0f);
		settings.View = view;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 4 + 2);
	}

	TEST_CASE("Decals show the box they project in and an arrow the way they project; the unselected ones an icon in a view")
	{
		Scene scene;
		Entity stain = scene.CreateEntity("Stain");
		TransformComponent& transform = stain.GetComponent<TransformComponent>();
		transform.Translation = glm::vec3(0.0f, 0.0f, -6.0f);
		transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f)); // Projects along -Z, onto a wall facing +Z
		transform.Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		DecalComponent& decal = stain.AddComponent<DecalComponent>();
		decal.Size = glm::vec3(1.0f, 0.5f, -3.0f); // Drawn as the renderer draws it: Z at its least size
		Entity off = scene.CreateEntity("Off");
		off.AddComponent<DecalComponent>();
		off.SetActive(false);
		scene.UpdateWorldTransforms();

		DebugDraw debugDraw;
		SceneGizmoSettings settings;
		settings.Cameras = false;
		settings.Lights = false;
		DrawSceneGizmos(debugDraw, scene, settings);
		// The box (12) and the arrow (a shaft and a head of 4): the inactive decal draws nothing.
		const std::span<const DebugLineVertex> lines = debugDraw.GetLines(DebugDrawDepth::Tested);
		REQUIRE(debugDraw.GetLineCount() == 12 + 5);
		CHECK(lines[0].Color == DebugDraw::PackColor(settings.DecalColor));
		// Its X scaled to 2 m, its depth (Y, turned to +Z) 0.5 m, its Z (turned to -Y) the least size.
		const glm::vec3 halfExtents(1.0f, 0.25f, DecalComponent::c_MinSize * 0.5f);
		for (const DebugLineVertex& vertex : lines.subspan(0, 2 * 12))
		{
			CHECK(std::abs(vertex.Position.x) == doctest::Approx(halfExtents.x));
			CHECK(std::abs(vertex.Position.y) == doctest::Approx(halfExtents.z));
			CHECK(std::abs(vertex.Position.z + 6.0f) == doctest::Approx(halfExtents.y));
		}
		// The arrow runs from the box's top face (+Y, turned to +Z) through its depth to the bottom face, toward the wall.
		CHECK(glm::length(lines[24].Position - glm::vec3(0.0f, 0.0f, -5.75f)) < 1e-5f);
		CHECK(glm::length(lines[25].Position - glm::vec3(0.0f, 0.0f, -6.25f)) < 1e-5f);

		// Not listed and no view: nothing. Listed: the box and arrow.
		const Entity listed[] = { stain };
		settings.AllDecals = false;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 0);
		settings.DecalEntities = listed;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 12 + 5);

		// In a view, the unlisted decal is a diamond with a stroke the way it projects; listed, its box near and an icon far.
		SceneGizmoView view;
		view.ViewProjection = Math::PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 5000.0f) * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -2.0f));
		view.Position = glm::vec3(0.0f, 0.0f, 2.0f);
		view.ViewportHeight = 720.0f;
		settings.View = view;
		settings.DecalEntities = {};
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		REQUIRE(debugDraw.GetLineCount() == 4 + 1);
		const std::span<const DebugLineVertex> icon = debugDraw.GetLines(DebugDrawDepth::Tested);
		CHECK(icon[8].Position == glm::vec3(0.0f, 0.0f, -6.0f));
		CHECK(icon[9].Position.z < -6.0f);
		settings.DecalEntities = listed;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 12 + 5);
		view.ViewProjection = Math::PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 5000.0f) * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -300.0f));
		view.Position = glm::vec3(0.0f, 0.0f, 300.0f);
		settings.View = view;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 4 + 1);
		// Decals off: nothing.
		settings.Decals = false;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 0);
	}

	TEST_CASE("Planar reflections show the rectangle they mirror at and an arrow the way they do; the unselected ones the outline")
	{
		Scene scene;
		Entity mirror = scene.CreateEntity("Mirror");
		TransformComponent& transform = mirror.GetComponent<TransformComponent>();
		transform.Translation = glm::vec3(0.0f, 1.0f, -6.0f);
		transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f)); // A wall that mirrors toward +Z
		transform.Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		mirror.AddComponent<PlanarReflectionComponent>().Size = glm::vec2(1.0f, 3.0f);
		scene.CreateEntity("Flat").AddComponent<PlanarReflectionComponent>().Size = glm::vec2(0.0f); // Nothing to draw
		Entity off = scene.CreateEntity("Off");
		off.AddComponent<PlanarReflectionComponent>();
		off.SetActive(false);
		scene.UpdateWorldTransforms();

		DebugDraw debugDraw;
		SceneGizmoSettings settings;
		settings.Cameras = false;
		settings.Lights = false;
		DrawSceneGizmos(debugDraw, scene, settings);
		// The outline (4) and the arrow (a shaft and a head of 4).
		REQUIRE(debugDraw.GetLineCount() == 4 + 5);
		const std::span<const DebugLineVertex> lines = debugDraw.GetLines(DebugDrawDepth::Tested);
		CHECK(lines[0].Color == DebugDraw::PackColor(settings.PlaneColor));
		// Its X scaled to 2 m, its Z (turned to -Y) 3 m.
		for (const DebugLineVertex& vertex : lines.subspan(0, 2 * 4))
		{
			CHECK(std::abs(vertex.Position.x) == doctest::Approx(1.0f));
			CHECK(std::abs(vertex.Position.y - 1.0f) == doctest::Approx(1.5f));
			CHECK(vertex.Position.z == doctest::Approx(-6.0f));
		}
		// The arrow stands on its middle, half the shorter side's half long, toward where it mirrors.
		CHECK(glm::length(lines[8].Position - glm::vec3(0.0f, 1.0f, -6.0f)) < 1e-5f);
		CHECK(glm::length(lines[9].Position - glm::vec3(0.0f, 1.0f, -5.5f)) < 1e-5f);

		// Not listed, the outline alone; listed, the arrow too.
		const Entity listed[] = { mirror };
		settings.AllPlaneArrows = false;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 4);
		settings.PlaneEntities = listed;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 4 + 5);
		// One the view does not draw is faint, its arrow too.
		settings.FaintPlanes = listed;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		const uint32_t faint = DebugDraw::PackColor(glm::vec4(glm::vec3(settings.PlaneColor), SceneGizmoSettings::c_FaintPlaneAlpha));
		REQUIRE(debugDraw.GetLineCount() == 4 + 5);
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
			CHECK(vertex.Color == faint);
		settings.FaintPlanes = {};
		// So are all where the view draws none.
		settings.AllPlanesFaint = true;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
			CHECK(vertex.Color == faint);
		settings.AllPlanesFaint = false;
		// In a view the lines lie a little before the plane, whose surface would break them up: under a hundredth of the distance.
		SceneGizmoView before;
		before.ViewProjection = Math::PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 5000.0f);
		settings.View = before;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		REQUIRE(debugDraw.GetLineCount() == 4 + 5);
		for (size_t index = 0; index < 8; index++)
		{
			const float height = debugDraw.GetLines(DebugDrawDepth::Tested)[index].Position.z + 6.0f;
			CHECK(height > 0.005f);
			CHECK(height < 0.06f);
		}
		// Out of a view: nothing. Planes off: nothing.
		SceneGizmoView view;
		view.ViewProjection = Math::PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 5000.0f) * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 20.0f));
		view.Position = glm::vec3(0.0f, 0.0f, -20.0f);
		settings.View = view;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 0);
		settings.View.reset();
		settings.Planes = false;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 0);
	}

#if ST_WITH_PHYSICS
	TEST_CASE("Gizmos for a view leave out what is out of view or too far, draw small lights and cameras as icons, and colliders of the selection")
	{
		Scene scene;
		auto addLight = [&](const glm::vec3& position, float range)
		{
			Entity light = scene.CreateEntity("Light");
			light.GetComponent<TransformComponent>().Translation = position;
			light.AddComponent<PointLightComponent>().Range = range;
			return light;
		};
		const Entity nearLight = addLight(glm::vec3(0.0f, 0.0f, -10.0f), 4.0f); // Near and large: its range sphere
		addLight(glm::vec3(0.0f, 0.0f, -400.0f), 1.0f);  // Far and small: an icon
		addLight(glm::vec3(0.0f, 0.0f, 30.0f), 4.0f);    // Behind the view
		addLight(glm::vec3(0.0f, 0.0f, -1000.0f), 50.0f); // Beyond the distance limit
		Entity crate = scene.CreateEntity("Crate");
		crate.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, -5.0f);
		crate.AddComponent<BoxColliderComponent>();
		Entity ball = scene.CreateEntity("Ball");
		ball.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 0.0f, -5.0f);
		ball.AddComponent<SphereColliderComponent>();
		scene.UpdateWorldTransforms();

		SceneGizmoSettings settings;
		settings.Cameras = false;
		SceneGizmoView view;
		view.ViewProjection = Math::PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 5000.0f);
		view.ViewportHeight = 720.0f;
		settings.View = view;
		DebugDraw debugDraw;
		DrawSceneGizmos(debugDraw, scene, settings);
		// The near light's sphere (3 x 32), the far light's icon (a diamond and a cross: 6), the box (12) and sphere (96).
		CHECK(debugDraw.GetLineCount() == 96 + 6 + 12 + 96);

		// The icon is the configured size on screen: 24 of 720 pixels at 400 units.
		std::vector<DebugLineVertex> icon;
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::Tested))
		{
			if (glm::length(vertex.Position - glm::vec3(0.0f, 0.0f, -400.0f)) < 100.0f)
				icon.push_back(vertex);
		}
		CHECK(icon.size() == 2 * 6);
		const float expectedSize = 24.0f / 720.0f * 2.0f * 400.0f * std::tan(glm::radians(30.0f));
		CHECK(MaxDistance(icon, glm::vec3(0.0f, 0.0f, -400.0f)) == doctest::Approx(expectedSize * 0.5f));

		// Colliders of the selection only.
		const Entity selection[] = { crate };
		settings.AllColliders = false;
		settings.ColliderEntities = selection;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 96 + 6 + 12);

		// Light ranges of the listed lights only: the near light, unlisted, becomes its icon.
		settings.AllColliders = true;
		settings.ColliderEntities = {};
		settings.AllLightRanges = false;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 6 + 6 + 12 + 96);
		const Entity litSelection[] = { nearLight };
		settings.LightRangeEntities = litSelection;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 96 + 6 + 12 + 96);

		// Without a view everything is drawn in full, as before.
		settings = SceneGizmoSettings();
		settings.Cameras = false;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 4 * 96 + 12 + 96);
	}
#endif

#if ST_WITH_PHYSICS
	TEST_CASE("Mesh colliders show the bounds of their mesh, or of the Mesh Renderer's, only while it is loaded")
	{
		// Loads run on the job system's threads, so that a read held at the gate holds no one else.
		Tests::ScopedJobSystem jobs(1, 1);
		// The active manager is the scene's (Scene::GetAssetManager). The mesh is a cube of 2 units: bounds -1 to 1.
		const Ref<Tests::FakeAssetManager> manager = CreateRef<Tests::FakeAssetManager>();
		AssetManager::SetActive(manager);
		struct ClearActive
		{
			~ClearActive() { AssetManager::SetActive(nullptr); }
		} clearActive;
		const AssetHandle mesh = manager->AddStored(0x6A01, AssetType::Mesh, Tests::CreatePartedCube(2.0f, 1)->Serialize());

		Scene scene;
		// No mesh of its own: the Mesh Renderer's, at (10, 0, 0) scaled 2 x 1 x 1.
		Entity rendered = scene.CreateEntity("Rendered");
		rendered.GetComponent<TransformComponent>().Translation = glm::vec3(10.0f, 0.0f, 0.0f);
		rendered.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 1.0f, 1.0f);
		rendered.AddComponent<MeshRendererComponent>().Mesh = mesh;
		rendered.AddComponent<MeshColliderComponent>();
		// Its own mesh and no Mesh Renderer, at (0, 0, -20).
		Entity own = scene.CreateEntity("Own");
		own.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, -20.0f);
		own.AddComponent<MeshColliderComponent>().Mesh = mesh;
		// Neither: nothing to show.
		Entity neither = scene.CreateEntity("Neither");
		neither.AddComponent<MeshColliderComponent>();
		scene.UpdateWorldTransforms();

		SceneGizmoSettings settings;
		settings.Lights = false;
		settings.Cameras = false;
		settings.Depth = DebugDrawDepth::OnTop;
		DebugDraw debugDraw;
		auto drawCollidersOf = [&](const Entity& entity)
		{
			const Entity selection[] = { entity };
			settings.AllColliders = false;
			settings.ColliderEntities = selection;
			debugDraw.Clear();
			DrawSceneGizmos(debugDraw, scene, settings);
			settings.ColliderEntities = {};
		};

		// Not loaded: nothing, and gizmos never request assets.
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.IsEmpty());
		CHECK(manager->GetAssetState(mesh) == AssetState::Unloaded);

		REQUIRE(manager->LoadAssetSync<Mesh>(mesh));
		drawCollidersOf(rendered);
		REQUIRE(debugDraw.GetLineCount() == 12);
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::OnTop))
		{
			CHECK(std::abs(vertex.Position.x - 10.0f) == doctest::Approx(2.0f));
			CHECK(std::abs(vertex.Position.y) == doctest::Approx(1.0f));
			CHECK(std::abs(vertex.Position.z) == doctest::Approx(1.0f));
		}
		drawCollidersOf(own);
		REQUIRE(debugDraw.GetLineCount() == 12);
		for (const DebugLineVertex& vertex : debugDraw.GetLines(DebugDrawDepth::OnTop))
		{
			CHECK(std::abs(vertex.Position.x) == doctest::Approx(1.0f));
			CHECK(std::abs(vertex.Position.y) == doctest::Approx(1.0f));
			CHECK(std::abs(vertex.Position.z + 20.0f) == doctest::Approx(1.0f));
		}
		drawCollidersOf(neither);
		CHECK(debugDraw.IsEmpty());
		// Every collider at once: the two boxes.
		settings.AllColliders = true;
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.GetLineCount() == 2 * 12);

		// While the mesh loads again (its read held at the gate), the previous version is no longer shown.
		manager->CloseGate();
		manager->ReloadAsset(mesh);
		REQUIRE(manager->WaitForWaitingReads(1));
		REQUIRE(manager->GetAssetState(mesh) == AssetState::Loading);
		debugDraw.Clear();
		DrawSceneGizmos(debugDraw, scene, settings);
		CHECK(debugDraw.IsEmpty());
		manager->OpenGate();
	}
#endif
}
