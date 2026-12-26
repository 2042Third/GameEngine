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
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <utility>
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

	SceneQueryFilter ExcludeNamed(std::vector<std::string> names)
	{
		return SceneQueryFilter { {}, [names = std::move(names)](Entity entity) { return std::find(names.begin(), names.end(), entity.GetName()) != names.end(); } };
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

	TEST_CASE("FindFronts tells of every point what faces the plane's way near it, as rays along the normal do")
	{
		QueryHarness harness("SceneQueryFronts");
		Scene& scene = harness.GetScene();
		Entity turned = harness.CreateCube("Turned", glm::vec3(1.0f, 0.5f, -2.0f));
		TransformComponent& transform = turned.GetComponent<TransformComponent>();
		transform.Rotation = glm::angleAxis(0.3f, glm::normalize(glm::vec3(0.2f, 1.0f, 0.4f)));
		transform.Scale = glm::vec3(-3.0f, 1.0f, 2.0f); // Mirrored: its triangles wind the other way
		turned.MarkModified<TransformComponent>();
		harness.CreateCube("Straight", glm::vec3(-1.2f, 0.3f, -2.2f));

		// A grid of places over both, along a slanted normal: nearest hits of rays from either side, of what faces them.
		const glm::vec3 normal = glm::normalize(glm::vec3(0.1f, 1.0f, -0.2f));
		constexpr float c_Reach = 2.0f;
		std::vector<glm::vec3> points;
		for (int row = 0; row < 8; row++) // More than the 64 a mesh is walked for at once
		{
			for (int column = 0; column < 9; column++)
				points.push_back(glm::vec3(-2.03f + 0.61f * static_cast<float>(column), 0.8f, -3.51f + 0.53f * static_cast<float>(row)));
		}
		const std::vector<SceneFront> fronts = SceneQuery::FindFronts(scene, points, normal * 3.0f, c_Reach); // Any length
		CHECK(fronts.size() > points.size());
		size_t next = 0;
		for (size_t point = 0; point < points.size(); point++)
		{
			CAPTURE(point);
			// Each entity's front nearest the point, by rays: CastAll gives one hit of an entity, so from further and further in.
			std::vector<std::pair<std::string, float>> expected;
			for (const SceneRayHit& hit : SceneQuery::CastAll(scene, Ray(points[point] + normal * c_Reach, -normal), 2.0f * c_Reach))
			{
				if (glm::dot(hit.Normal, normal) > 0.0f)
					expected.emplace_back(hit.HitEntity.GetName(), c_Reach - hit.Distance);
			}
			std::stable_sort(expected.begin(), expected.end(), [](const auto& a, const auto& b) { return std::abs(a.second) < std::abs(b.second); });
			for (const auto& [name, height] : expected)
			{
				CAPTURE(name);
				REQUIRE(next < fronts.size());
				CHECK(fronts[next].Point == point);
				CHECK(fronts[next].FrontEntity.GetName() == name);
				CHECK(fronts[next].Height == doctest::Approx(height).epsilon(1e-3));
				CHECK(fronts[next].OnTriangle);
				CHECK(glm::length(fronts[next].Normal) == doctest::Approx(1.0f));
				CHECK(glm::dot(fronts[next].Normal, normal) > 0.0f);
				next++;
			}
		}
		CHECK(next == fronts.size());

		// The filter, an inactive one, a mesh that is not there, and arguments without an answer.
		const std::vector<glm::vec3> one = { glm::vec3(-1.2f, 0.8f, -2.2f) };
		const glm::vec3 up(0.0f, 1.0f, 0.0f);
		REQUIRE(SceneQuery::FindFronts(scene, one, up, 0.1f).size() == 1);
		CHECK(SceneQuery::FindFronts(scene, one, up, 0.1f, ExcludeNamed({ "Straight" })).empty());
		CHECK(SceneQuery::FindFronts(scene, one, -up, 0.1f).empty());
		CHECK(SceneQuery::FindFronts(scene, one, glm::vec3(0.0f), 0.1f).empty());
		CHECK(SceneQuery::FindFronts(scene, one, up, 0.0f).empty());
		CHECK(SceneQuery::FindFronts(scene, {}, up, 1.0f).empty());
		Entity lost = scene.CreateEntity("Lost");
		lost.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 40.0f, 0.0f);
		lost.AddComponent<MeshRendererComponent>().Mesh = UUID(0x4242);
		const std::vector<glm::vec3> above = { glm::vec3(0.0f, 40.0f, 0.0f) };
		const std::vector<SceneFront> missing = SceneQuery::FindFronts(scene, above, up, 1.0f);
		for (const SceneFront& front : missing)
		{
			CHECK_FALSE(front.OnTriangle);
			CHECK(front.MeshMissing);
		}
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
		const SceneQueryFilter noGround = ExcludeNamed({ "Ground" });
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
		const SceneQueryFilter noGround = ExcludeNamed({ "Ground" });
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
		const SceneQueryFilter noGround = ExcludeNamed({ "Ground" });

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

		// The back bottom corner, behind the box from here: as seen, the box hides it (and the nearest feature that shows is an
		// edge or corner of the box's front, never it); through, it is found.
		const glm::vec3 hidden(-0.5f, 0.0f, -0.5f);
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, hidden), 2.0f, SceneFeatureMask::Vertex, noGround);
		CHECK_FALSE(feature);
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, hidden), 2.0f, SceneFeatureMask::Vertex, noGround, SceneFeatureOcclusion::Through);
		REQUIRE(feature);
		CHECK(glm::length(feature->Point - hidden) < 1e-4f);
		// The ground does not hide the corners standing on it.
		const glm::vec3 frontBottom(0.5f, 0.0f, 0.5f);
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, frontBottom), 2.0f, SceneFeatureMask::Vertex);
		REQUIRE(feature);
		CHECK(feature->FeatureEntity.GetName() == "Box");
		CHECK(glm::length(feature->Point - frontBottom) < 1e-4f);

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
		const SceneQueryFilter noGround = ExcludeNamed({ "Ground" });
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

	TEST_CASE("FindNearestFeature passes over corners a wall hides for the nearest one that shows, unless it snaps through")
	{
		QueryHarness harness("SceneQueryFeaturesOccluded");
		Scene& scene = harness.GetScene();
		harness.CreateCube("Crate", glm::vec3(0.0f, 0.5f, 0.0f));
		// A wall between the camera and the crate's left half; the crate's right half shows beside it.
		harness.CreateCube("Wall", glm::vec3(-1.0f, 1.0f, 3.0f), glm::vec3(0.0f), glm::vec3(2.0f, 2.0f, 0.2f));
		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 1.0f, 8.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneQueryView view { &camera, glm::vec2(1280.0f, 720.0f) };
		const SceneQueryFilter noGround = ExcludeNamed({ "Ground" });
		const glm::vec3 behindWall(-0.5f, 1.0f, 0.5f);
		const glm::vec3 beside(0.5f, 1.0f, 0.5f);
		const std::optional<SceneRayHit> wallHit = SceneQuery::CastNearest(scene, Ray(camera.Position, glm::normalize(behindWall - camera.Position)), 100.0f, noGround);
		REQUIRE(wallHit);
		REQUIRE(wallHit->HitEntity.GetName() == "Wall");

		// Through: the crate's corner behind the wall.
		std::optional<SceneFeature> feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, behindWall), 3.0f, SceneFeatureMask::Vertex,
			ExcludeNamed({ "Ground", "Wall" }));
		REQUIRE(feature);
		CHECK(feature->FeatureEntity.GetName() == "Crate");
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, behindWall), 3.0f, SceneFeatureMask::Vertex, noGround, SceneFeatureOcclusion::Through);
		REQUIRE(feature);
		CHECK(feature->FeatureEntity.GetName() == "Crate");
		CHECK(glm::length(feature->Point - behindWall) < 1e-4f);
		// As seen, the wall hides it: nothing of the crate there, and no wall corner within three pixels.
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, behindWall), 3.0f, SceneFeatureMask::Vertex, noGround);
		CHECK_FALSE(feature);
		// The corner beside the wall shows.
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, beside), 3.0f, SceneFeatureMask::Vertex, noGround);
		REQUIRE(feature);
		CHECK(glm::length(feature->Point - beside) < 1e-4f);
		// A hidden corner that ranks first is passed over for a farther one that shows: with a radius reaching from the hidden
		// corner to the one beside the wall, a corner that shows (the wall's or the crate's) wins as seen, never the hidden one.
		const float apart = glm::length(ToPixel(view, beside) - ToPixel(view, behindWall));
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, behindWall), apart + 2.0f, SceneFeatureMask::Vertex, ExcludeNamed({ "Ground", "Wall" }));
		REQUIRE(feature);
		CHECK(glm::length(feature->Point - behindWall) < 1e-4f);
		feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, behindWall), apart + 2.0f, SceneFeatureMask::Vertex,
			SceneQueryFilter { {}, [](Entity entity) { return entity.GetName() == "Ground"; } });
		REQUIRE(feature);
		CHECK(feature->FeatureEntity.GetName() != "Ground");
		CHECK(glm::length(feature->Point - behindWall) > 1e-3f);
	}

	TEST_CASE("The queries leave out what a view's visibility filter leaves out, inactive mesh renderers and what lies behind the camera")
	{
		QueryHarness harness("SceneQueryVisibility");
		Scene& scene = harness.GetScene();
		const Entity hidden = harness.CreateCube("Hidden", glm::vec3(0.0f, 0.5f, 0.0f));
		const Entity isolated = harness.CreateCube("Isolated", glm::vec3(3.0f, 0.5f, 0.0f));
		Entity inactive = harness.CreateCube("Inactive", glm::vec3(-3.0f, 0.5f, 0.0f));
		inactive.SetActive(false);
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.SetVisibilityBits(hidden.GetHandle(), ProxyVisibilityBits::EditorHidden);
		renderScene.SetVisibilityBits(isolated.GetHandle(), ProxyVisibilityBits::InLocalView(0));
		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 0.5f, 10.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneQueryView view { &camera, glm::vec2(1280.0f, 720.0f) };
		const SceneScreenRect all = RectAround(view, glm::vec3(-4.0f, 0.1f, 0.0f), glm::vec3(4.0f, 0.9f, 0.0f));
		const SceneQueryExclude noGround = [](Entity entity) { return entity.GetName() == "Ground"; };
		// A Scene view hiding what is hidden for editing; one in local view 0 as well.
		const SceneQueryFilter sceneView { ProxyVisibilityFilter { ProxyVisibilityBits::EditorHidden, 0 }, noGround };
		const SceneQueryFilter localView { ProxyVisibilityFilter { ProxyVisibilityBits::EditorHidden, ProxyVisibilityBits::InLocalView(0) }, noGround };

		CHECK(GetNames(SceneQuery::QueryFrustum(scene, view, all, SceneQueryFilter { {}, noGround })) == std::vector<std::string> { "Hidden", "Isolated" });
		CHECK(GetNames(SceneQuery::QueryFrustum(scene, view, all, sceneView)) == std::vector<std::string> { "Isolated" });
		CHECK(GetNames(SceneQuery::QueryFrustum(scene, view, all, localView)) == std::vector<std::string> { "Isolated" });
		const Ray through(glm::vec3(-10.0f, 0.5f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		std::vector<SceneRayHit> hits = SceneQuery::CastAll(scene, through, 100.0f, SceneQueryFilter { {}, noGround });
		REQUIRE(hits.size() == 2); // The inactive one is not hit
		CHECK(hits[0].HitEntity.GetName() == "Hidden");
		hits = SceneQuery::CastAll(scene, through, 100.0f, sceneView);
		REQUIRE(hits.size() == 1);
		CHECK(hits[0].HitEntity.GetName() == "Isolated");
		const std::optional<SceneRayHit> nearest = SceneQuery::CastNearest(scene, through, 100.0f, sceneView);
		REQUIRE(nearest);
		CHECK(nearest->HitEntity.GetName() == "Isolated");
		// Placement's ray passes through the hidden crate to the ground below it.
		const std::optional<SceneRayHit> placed = SceneRaycast::Cast(scene, Ray(glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f)), 100.0f, {},
			SceneQueryFilter { ProxyVisibilityFilter { ProxyVisibilityBits::EditorHidden, 0 }, {} });
		REQUIRE(placed);
		CHECK(placed->HitEntity.GetName() == "Ground");
		const glm::vec3 hiddenCorner(0.5f, 1.0f, 0.5f);
		CHECK(SceneQuery::FindNearestFeature(scene, view, ToPixel(view, hiddenCorner), 3.0f, SceneFeatureMask::Vertex, SceneQueryFilter { {}, noGround },
			SceneFeatureOcclusion::Through));
		CHECK_FALSE(SceneQuery::FindNearestFeature(scene, view, ToPixel(view, hiddenCorner), 3.0f, SceneFeatureMask::Vertex, sceneView, SceneFeatureOcclusion::Through));
		// The inactive crate is found by nothing.
		CHECK_FALSE(SceneQuery::FindNearestFeature(scene, view, ToPixel(view, glm::vec3(-2.5f, 1.0f, 0.5f)), 3.0f, SceneFeatureMask::Vertex,
			SceneQueryFilter { {}, noGround }, SceneFeatureOcclusion::Through));

		// QueryFrustum's entities are sorted by handle, each once.
		const std::vector<Entity> found = SceneQuery::QueryFrustum(scene, view, all, SceneQueryFilter { {}, noGround });
		REQUIRE(found.size() == 2);
		CHECK(found[0].GetHandle() < found[1].GetHandle());

		// A camera inside the isolated crate, near a corner behind it: the side faces' triangles reach in front of the camera,
		// but the corner, past the near plane, is not found where it would show mirrored through the camera.
		const SceneCamera inside = MakeCamera(glm::vec3(3.4f, 0.9f, -0.3f), glm::vec3(3.4f, 0.9f, 5.0f));
		const SceneQueryView insideView { &inside, glm::vec2(1280.0f, 720.0f) };
		const glm::vec3 behindCorner(3.5f, 1.0f, -0.5f);
		const glm::vec2 mirrored = ToPixel(insideView, 2.0f * inside.Position - behindCorner);
		REQUIRE(mirrored.x > 0.0f);
		REQUIRE(mirrored.x < 1280.0f);
		REQUIRE(mirrored.y > 0.0f);
		REQUIRE(mirrored.y < 720.0f);
		CHECK_FALSE(SceneQuery::FindNearestFeature(scene, insideView, mirrored, 20.0f, SceneFeatureMask::Vertex, SceneQueryFilter { {}, noGround },
			SceneFeatureOcclusion::Through));
	}

	TEST_CASE("Box selection and snapping keep their precision 15 km from the origin")
	{
		QueryHarness harness("SceneQueryFar");
		Scene& scene = harness.GetScene();
		const glm::vec3 offset(15000.0f, 0.0f, 15000.0f);
		harness.CreateCube("Left", offset + glm::vec3(-1.0f, 0.5f, 0.0f));
		harness.CreateCube("Right", offset + glm::vec3(1.0f, 0.5f, 0.0f));
		const SceneCamera camera = MakeCamera(offset + glm::vec3(0.0f, 1.5f, 6.0f), offset + glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneQueryView view { &camera, glm::vec2(1280.0f, 720.0f) };
		const SceneQueryFilter noGround = ExcludeNamed({ "Ground" });
		// A rectangle around the right crate only, its edge a few pixels from the left one.
		CHECK(GetNames(SceneQuery::QueryFrustum(scene, view, RectAround(view, offset + glm::vec3(0.6f, 0.2f, 0.0f), offset + glm::vec3(1.4f, 0.8f, 0.0f)), noGround))
			== std::vector<std::string> { "Right" });
		// The right crate's top front left corner, as seen, to a millimetre.
		const glm::vec3 corner = offset + glm::vec3(0.5f, 1.0f, 0.5f);
		const std::optional<SceneFeature> feature = SceneQuery::FindNearestFeature(scene, view, ToPixel(view, corner) + glm::vec2(1.0f, 1.0f), 4.0f,
			SceneFeatureMask::Vertex, noGround);
		REQUIRE(feature);
		CHECK(feature->FeatureEntity.GetName() == "Right");
		CHECK(glm::length(feature->Point - corner) < 1e-2f);
		CHECK(feature->PixelDistance < 2.0f);
	}
}
