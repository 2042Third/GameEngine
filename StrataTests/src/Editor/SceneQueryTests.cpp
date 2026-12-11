#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/SceneQuery.h"
#include "Editor/SceneRaycast.h"
#include "TestHelpers.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	struct QueryHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Directory;

		// A basic3d project: its Ground's top is at y = 0.
		explicit QueryHarness(const std::string& name)
			: Directory(CreateTemporaryDirectory(name) / "Game")
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(Directory) }, { "name", "Game" }, { "template", "basic3d" } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			EditorCommandResult result = Commands.Execute(Context, name, parameters);
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			REQUIRE_FALSE(result.IsPending());
			return result.Value;
		}

		Scene& GetScene() { return *Context.GetActiveScene(); }

		// A unit cube (the built-in mesh, loaded with the engine) of this name, placed, turned (degrees) and scaled.
		Entity CreateCube(const std::string& name, const glm::vec3& position, const glm::vec3& rotation = glm::vec3(0.0f), const glm::vec3& scale = glm::vec3(1.0f))
		{
			const nlohmann::json parameters = { { "name", name }, { "components", {
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } },
				{ "Transform", { { "Translation", { position.x, position.y, position.z } }, { "Rotation", { rotation.x, rotation.y, rotation.z } },
					{ "Scale", { scale.x, scale.y, scale.z } } } } } } };
			const std::string id = Run("entity.create", parameters)["id"].get<std::string>();
			return GetScene().GetEntityByUUID(*UUIDFromJson(id));
		}
	};

	std::vector<std::string> GetNames(const std::vector<Entity>& entities)
	{
		std::vector<std::string> names;
		for (const Entity& entity : entities)
			names.push_back(entity.GetName());
		std::sort(names.begin(), names.end());
		return names;
	}

	SceneQueryExclude ExcludeNamed(std::vector<std::string> names)
	{
		return [names = std::move(names)](Entity entity) { return std::find(names.begin(), names.end(), entity.GetName()) != names.end(); };
	}

	// A perspective camera at `position` looking at `target`, for a 1280 by 720 view.
	SceneCamera MakeCamera(const glm::vec3& position, const glm::vec3& target, bool orthographic = false)
	{
		SceneCamera camera;
		camera.Position = position;
		camera.View = glm::lookAt(position, target, glm::vec3(0.0f, 1.0f, 0.0f));
		camera.Projection = orthographic ? Math::OrthographicReverseZ(-8.0f, 8.0f, -4.5f, 4.5f, 0.1f, 1000.0f)
			: Math::PerspectiveReverseZ(glm::radians(60.0f), 1280.0f / 720.0f, 0.1f, 1000.0f);
		camera.Orthographic = orthographic;
		return camera;
	}

	// Where a world point shows in the view, in pixels from its top left.
	glm::vec2 ToPixel(const SceneQueryView& view, const glm::vec3& point)
	{
		const glm::vec4 clip = view.Camera->Projection * view.Camera->View * glm::vec4(point, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		return glm::vec2((ndc.x * 0.5f + 0.5f) * view.ViewportSize.x, (0.5f - ndc.y * 0.5f) * view.ViewportSize.y);
	}

	// The screen rectangle around two world points.
	SceneScreenRect RectAround(const SceneQueryView& view, const glm::vec3& a, const glm::vec3& b)
	{
		const glm::vec2 pa = ToPixel(view, a);
		const glm::vec2 pb = ToPixel(view, b);
		return SceneScreenRect { glm::min(pa, pb), glm::max(pa, pb) };
	}

}

TEST_SUITE("Editor.SceneQuery")
{
	TEST_CASE("CastAll returns every entity along the ray, nearest first, within its reach and without what is left out")
	{
		QueryHarness harness("SceneQueryCastAll");
		Scene& scene = harness.GetScene();
		harness.CreateCube("Near", glm::vec3(0.0f, 0.5f, 0.0f));
		harness.CreateCube("Middle", glm::vec3(3.0f, 0.5f, 0.0f));
		harness.CreateCube("Far", glm::vec3(6.0f, 0.5f, 0.0f));

		const Ray along(glm::vec3(-5.0f, 0.5f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		std::vector<SceneRayHit> hits = SceneQuery::CastAll(scene, along);
		REQUIRE(hits.size() == 3);
		CHECK(hits[0].HitEntity.GetName() == "Near");
		CHECK(hits[0].Distance == doctest::Approx(4.5f));
		CHECK(hits[0].Normal.x == doctest::Approx(-1.0f));
		CHECK(hits[1].HitEntity.GetName() == "Middle");
		CHECK(hits[1].Distance == doctest::Approx(7.5f));
		CHECK(hits[2].HitEntity.GetName() == "Far");
		CHECK(hits[2].Distance == doctest::Approx(10.5f));
		for (const SceneRayHit& hit : hits)
			CHECK(hit.OnTriangle);
		// The nearest is SceneRaycast::Cast's hit.
		const std::optional<SceneRayHit> nearest = SceneRaycast::Cast(scene, along);
		REQUIRE(nearest);
		CHECK(nearest->HitEntity == hits[0].HitEntity);

		// Within 9 m: the two nearer ones; the middle one left out: the other two.
		hits = SceneQuery::CastAll(scene, along, 9.0f);
		REQUIRE(hits.size() == 2);
		CHECK(hits[1].HitEntity.GetName() == "Middle");
		hits = SceneQuery::CastAll(scene, along, std::numeric_limits<float>::max(), ExcludeNamed({ "Middle" }));
		REQUIRE(hits.size() == 2);
		CHECK(hits[0].HitEntity.GetName() == "Near");
		CHECK(hits[1].HitEntity.GetName() == "Far");
		// Nothing that way, nothing within no distance.
		CHECK(SceneQuery::CastAll(scene, Ray(glm::vec3(-5.0f, 0.5f, 0.0f), glm::vec3(-1.0f, 0.0f, 0.0f))).empty());
		CHECK(SceneQuery::CastAll(scene, along, 0.0f).empty());

		// Down through a stack: the top cube, the one under it, then the ground.
		harness.CreateCube("Top", glm::vec3(0.0f, 1.5f, 0.0f));
		hits = SceneQuery::CastAll(scene, Ray(glm::vec3(0.1f, 10.0f, 0.2f), glm::vec3(0.0f, -1.0f, 0.0f)));
		REQUIRE(hits.size() == 3);
		CHECK(hits[0].HitEntity.GetName() == "Top");
		CHECK(hits[0].Point.y == doctest::Approx(2.0f));
		CHECK(hits[1].HitEntity.GetName() == "Near");
		CHECK(hits[1].Point.y == doctest::Approx(1.0f));
		CHECK(hits[2].HitEntity.GetName() == "Ground");
		CHECK(hits[2].Point.y == doctest::Approx(0.0f).epsilon(1e-4));
	}

	TEST_CASE("SceneRaycast::Cast leaves out what its predicate excludes, as placement skips hidden entities")
	{
		QueryHarness harness("SceneQueryCastExclude");
		Scene& scene = harness.GetScene();
		harness.CreateCube("Hidden", glm::vec3(0.0f, 0.5f, 0.0f));
		const Ray down(glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, down);
		REQUIRE(hit);
		CHECK(hit->HitEntity.GetName() == "Hidden");
		hit = SceneRaycast::Cast(scene, down, std::numeric_limits<float>::max(), {}, ExcludeNamed({ "Hidden" }));
		REQUIRE(hit);
		CHECK(hit->HitEntity.GetName() == "Ground");
		CHECK_FALSE(SceneRaycast::Cast(scene, down, std::numeric_limits<float>::max(), {}, ExcludeNamed({ "Hidden", "Ground" })));
	}

	TEST_CASE("QueryFrustum finds what shows inside a rectangle, also behind other things, by triangles and not by bounds")
	{
		QueryHarness harness("SceneQueryFrustum");
		Scene& scene = harness.GetScene();
		for (const int x : { -4, -2, 0, 2, 4 })
			harness.CreateCube("Crate" + std::to_string(x), glm::vec3(static_cast<float>(x), 0.5f, 0.0f));
		// Behind the middle crate: hidden from the camera, still inside the rectangle.
		harness.CreateCube("Behind", glm::vec3(0.0f, 0.5f, -5.0f));
		// Turned 45 degrees about the view's axis: a diamond whose bounds reach the rectangle's corner while it stays out.
		harness.CreateCube("Diamond", glm::vec3(2.55f, 1.25f, 0.0f), glm::vec3(0.0f, 0.0f, 45.0f));
		// A mirrored one whose triangles do reach in.
		harness.CreateCube("Mirrored", glm::vec3(-1.0f, 0.5f, 1.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(-0.5f, 0.5f, 0.5f));

		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 0.5f, 10.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneQueryView view { &camera, glm::vec2(1280.0f, 720.0f) };
		// From the left crate's center to the right one's, a little above and below the centers, at the crates' plane.
		const SceneScreenRect rect = RectAround(view, glm::vec3(-2.0f, 0.3f, 0.0f), glm::vec3(2.0f, 0.7f, 0.0f));
		const SceneQueryExclude noGround = ExcludeNamed({ "Ground" });
		std::vector<std::string> names = GetNames(SceneQuery::QueryFrustum(scene, view, rect, noGround));
		CHECK(names == std::vector<std::string> { "Behind", "Crate-2", "Crate0", "Crate2", "Mirrored" });

		// Below the horizon the ground's two triangles, far larger than the rectangle, cover it with no corner inside: found.
		const SceneScreenRect low = RectAround(view, glm::vec3(-1.0f, 0.05f, 2.0f), glm::vec3(1.0f, 0.25f, 2.0f));
		names = GetNames(SceneQuery::QueryFrustum(scene, view, low));
		CHECK(std::find(names.begin(), names.end(), "Ground") != names.end());
		names = GetNames(SceneQuery::QueryFrustum(scene, view, low, noGround));
		CHECK(std::find(names.begin(), names.end(), "Ground") == names.end());

		// Left out by the predicate (hidden, locked).
		names = GetNames(SceneQuery::QueryFrustum(scene, view, rect, ExcludeNamed({ "Ground", "Behind", "Crate0" })));
		CHECK(names == std::vector<std::string> { "Crate-2", "Crate2", "Mirrored" });

		// Empty and inverted rectangles, views without a size: nothing.
		CHECK(SceneQuery::QueryFrustum(scene, view, SceneScreenRect { rect.Min, rect.Min }, noGround).empty());
		CHECK(SceneQuery::QueryFrustum(scene, view, SceneScreenRect { rect.Max, rect.Min }, noGround).empty());
		CHECK(SceneQuery::QueryFrustum(scene, SceneQueryView { &camera, glm::vec2(0.0f) }, rect, noGround).empty());
		CHECK(SceneQuery::QueryFrustum(scene, SceneQueryView { nullptr, glm::vec2(1280.0f, 720.0f) }, rect, noGround).empty());

		// An orthographic view of the same: the crates behind one another all inside.
		const SceneCamera orthographic = MakeCamera(glm::vec3(0.0f, 0.5f, 10.0f), glm::vec3(0.0f, 0.5f, 0.0f), true);
		const SceneQueryView orthographicView { &orthographic, glm::vec2(1280.0f, 720.0f) };
		names = GetNames(SceneQuery::QueryFrustum(scene, orthographicView, RectAround(orthographicView, glm::vec3(-0.2f, 0.3f, 0.0f), glm::vec3(0.2f, 0.7f, 0.0f)), noGround));
		CHECK(names == std::vector<std::string> { "Behind", "Crate0" });
	}

	TEST_CASE("QueryFrustum takes a mesh that is not loaded by its bounds")
	{
		QueryHarness harness("SceneQueryFrustumLoading");
		Scene& scene = harness.GetScene();
		// A mesh the asset manager does not know (entity.create accepts only known ones, so it is set afterwards, signalled):
		// never loaded, its proxy keeps placeholder bounds around the entity.
		Entity pending = harness.CreateCube("Pending", glm::vec3(0.0f, 0.5f, 0.0f));
		scene.GetRegistry().patch<MeshRendererComponent>(pending.GetHandle(), [](MeshRendererComponent& renderer) { renderer.Mesh = AssetHandle(); });
		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 0.5f, 10.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneQueryView view { &camera, glm::vec2(1280.0f, 720.0f) };
		const SceneQueryExclude noGround = ExcludeNamed({ "Ground" });
		CHECK(GetNames(SceneQuery::QueryFrustum(scene, view, RectAround(view, glm::vec3(-0.2f, 0.3f, 0.0f), glm::vec3(0.2f, 0.7f, 0.0f)), noGround))
			== std::vector<std::string> { "Pending" });
		CHECK(SceneQuery::QueryFrustum(scene, view, RectAround(view, glm::vec3(3.0f, 0.3f, 0.0f), glm::vec3(4.0f, 0.7f, 0.0f)), noGround).empty());
		// CastAll hits its bounds, off the triangles.
		const std::vector<SceneRayHit> hits = SceneQuery::CastAll(scene, Ray(glm::vec3(0.0f, 0.5f, 10.0f), glm::vec3(0.0f, 0.0f, -1.0f)), 100.0f, noGround);
		REQUIRE(hits.size() == 1);
		CHECK(hits[0].HitEntity.GetName() == "Pending");
		CHECK_FALSE(hits[0].OnTriangle);
	}

	TEST_CASE("FindNearestFeature snaps to vertices, edges and edge centers near the pointer, never to a face's diagonal")
	{
		QueryHarness harness("SceneQueryFeatures");
		Scene& scene = harness.GetScene();
		harness.CreateCube("Box", glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneCamera camera = MakeCamera(glm::vec3(3.0f, 3.0f, 6.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneQueryView view { &camera, glm::vec2(1280.0f, 720.0f) };
		const SceneQueryExclude noGround = ExcludeNamed({ "Ground" });

		// A corner, three pixels right and two down of where it shows: the corner, though an edge from it passes nearer.
		const glm::vec3 corner(0.5f, 1.0f, 0.5f);
		std::optional<SceneFeature> feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, corner) + glm::vec2(3.0f, 2.0f), 10.0f,
			SceneFeatureMask::All, noGround);
		REQUIRE(feature);
		CHECK(feature->Kind == SceneFeatureKind::Vertex);
		CHECK(feature->FeatureEntity.GetName() == "Box");
		CHECK(glm::length(feature->Point - corner) < 1e-4f);
		CHECK(feature->PixelDistance == doctest::Approx(std::sqrt(13.0f)).epsilon(0.01));
		CHECK(feature->Depth > 0.0f);
		const std::optional<SceneFeature> edge = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, corner) + glm::vec2(3.0f, 2.0f), 10.0f,
			SceneFeatureMask::Edge, noGround);
		REQUIRE(edge);
		CHECK(edge->PixelDistance < feature->PixelDistance);
		// Out of reach.
		CHECK_FALSE(SceneQuery::FindNearestFeature(scene, view, ToPixel(view, corner) + glm::vec2(30.0f, 0.0f), 10.0f, SceneFeatureMask::Vertex, noGround));

		// Along the top front edge, a third of the way: the edge, at the point nearest the pointer's ray.
		const glm::vec3 edgeStart(-0.5f, 1.0f, 0.5f);
		const glm::vec3 onEdge = glm::mix(edgeStart, corner, 0.3f);
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, onEdge) + glm::vec2(0.0f, 4.0f), 10.0f, SceneFeatureMask::Edge, noGround);
		REQUIRE(feature);
		CHECK(feature->Kind == SceneFeatureKind::Edge);
		CHECK(feature->Point.y == doctest::Approx(1.0f));
		CHECK(feature->Point.z == doctest::Approx(0.5f));
		CHECK(feature->Point.x > -0.5f);
		CHECK(feature->Point.x < 0.5f);
		CHECK(feature->PixelDistance < 4.5f);
		const glm::vec3 ends[] = { feature->EdgeStart, feature->EdgeEnd };
		CHECK(std::any_of(std::begin(ends), std::end(ends), [&](const glm::vec3& end) { return glm::length(end - corner) < 1e-4f; }));
		CHECK(std::any_of(std::begin(ends), std::end(ends), [&](const glm::vec3& end) { return glm::length(end - edgeStart) < 1e-4f; }));

		// Its center.
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, glm::vec3(0.0f, 1.0f, 0.5f)) + glm::vec2(2.0f, 0.0f), 10.0f,
			SceneFeatureMask::EdgeCenter, noGround);
		REQUIRE(feature);
		CHECK(feature->Kind == SceneFeatureKind::EdgeCenter);
		CHECK(glm::length(feature->Point - glm::vec3(0.0f, 1.0f, 0.5f)) < 1e-4f);

		// The front face's middle: the diagonal of its two triangles runs through it, but is no edge.
		const glm::vec2 faceMiddle = ToPixel(view, glm::vec3(0.0f, 0.5f, 0.5f));
		CHECK_FALSE(SceneQuery::FindNearestFeature(scene, view, faceMiddle, 3.0f, SceneFeatureMask::Edge | SceneFeatureMask::EdgeCenter, noGround));

		// The back bottom corner, behind the box from here, is still found (what is drawn in front does not hide features).
		const glm::vec3 hidden(-0.5f, 0.0f, -0.5f);
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, hidden), 2.0f, SceneFeatureMask::Vertex, noGround);
		REQUIRE(feature);
		CHECK(glm::length(feature->Point - hidden) < 1e-4f);

		// Left out, or no kinds asked: nothing.
		CHECK_FALSE(SceneQuery::FindNearestFeature(scene, view, ToPixel(view, corner), 10.0f, SceneFeatureMask::All, ExcludeNamed({ "Ground", "Box" })));
		CHECK_FALSE(SceneQuery::FindNearestFeature(scene, view, ToPixel(view, corner), 10.0f, 0u, noGround));
		CHECK_FALSE(SceneQuery::FindNearestFeature(scene, view, ToPixel(view, corner), 0.0f, SceneFeatureMask::All, noGround));
	}

	TEST_CASE("FindNearestFeature follows a turned, scaled and mirrored mesh, and prefers the feature nearer the camera when two show at one place")
	{
		QueryHarness harness("SceneQueryFeaturesPlaced");
		Scene& scene = harness.GetScene();
		const Entity box = harness.CreateCube("Turned", glm::vec3(1.0f, 1.0f, -1.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(-2.0f, 1.0f, 1.0f));
		const glm::mat4 world = scene.GetWorldTransform(box);
		const glm::vec3 corner(world * glm::vec4(0.5f, 0.5f, 0.5f, 1.0f));
		const SceneCamera camera = MakeCamera(glm::vec3(4.0f, 4.0f, 8.0f), glm::vec3(1.0f, 1.0f, -1.0f));
		const SceneQueryView view { &camera, glm::vec2(1280.0f, 720.0f) };
		const SceneQueryExclude noGround = ExcludeNamed({ "Ground" });
		std::optional<SceneFeature> feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, corner), 6.0f, SceneFeatureMask::Vertex, noGround);
		REQUIRE(feature);
		CHECK(glm::length(feature->Point - corner) < 1e-3f);

		// Straight down an orthographic view, a top corner and the bottom corner under it show at one pixel: the top one wins.
		SceneCamera above;
		above.Position = glm::vec3(0.0f, 20.0f, 0.0f);
		above.View = glm::lookAt(above.Position, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		above.Projection = Math::OrthographicReverseZ(-8.0f, 8.0f, -4.5f, 4.5f, 0.1f, 1000.0f);
		above.Orthographic = true;
		harness.CreateCube("Upright", glm::vec3(-3.0f, 0.5f, 0.0f));
		const SceneQueryView aboveView { &above, glm::vec2(1280.0f, 720.0f) };
		feature = SceneQuery::FindNearestFeature(scene, aboveView, ToPixel(aboveView, glm::vec3(-2.5f, 1.0f, 0.5f)), 4.0f, SceneFeatureMask::Vertex,
			ExcludeNamed({ "Ground", "Turned" }));
		REQUIRE(feature);
		CHECK(feature->Point.y == doctest::Approx(1.0f));
		CHECK(feature->Depth == doctest::Approx(19.0f));
	}
}
