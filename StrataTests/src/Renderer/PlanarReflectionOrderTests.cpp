#include <doctest/doctest.h>

#include "Strata/Math/Math.h"
#include "Strata/Renderer/PlanarReflectionOrder.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderer.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <string_view>
#include <unordered_set>
#include <vector>

using namespace Strata;
using namespace Strata::PlanarReflectionOrder;

namespace
{

	const glm::dvec3 c_Origins[] = { glm::dvec3(0.0), glm::dvec3(10000.0, 50.0, -10000.0) };

	// A view at `position` looking at `target`, 60 degrees high, 16:9.
	View LookAt(const glm::dvec3& position, const glm::dvec3& target)
	{
		View view;
		view.Position = position;
		const glm::vec3 forward = glm::vec3(glm::normalize(target - position));
		const glm::vec3 up = std::abs(forward.y) > 0.999f ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
		view.RelativeView = glm::lookAt(glm::vec3(0.0f), forward, up);
		view.Projection = Math::PerspectiveReverseZ(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
		return view;
	}

	glm::mat4 Place(const glm::dvec3& position, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), const glm::vec3& scale = glm::vec3(1.0f))
	{
		return glm::translate(glm::mat4(1.0f), glm::vec3(position)) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), scale);
	}

	Plane Make(const glm::mat4& world, const glm::vec2& size)
	{
		Plane plane;
		REQUIRE(MakePlane(world, size, plane));
		return plane;
	}

	std::vector<uint32_t> Choose(std::span<const Rank> ranks, uint32_t limit)
	{
		std::vector<uint32_t> selected = { 99 }; // What it held before goes
		Select(ranks, limit, selected);
		return selected;
	}

	// Where a world position shows in a view, as clip-space x, y over w.
	glm::dvec3 Project(const glm::dmat4& view, const glm::dmat4& projection, const glm::dvec3& point)
	{
		const glm::dvec4 clip = projection * view * glm::dvec4(point, 1.0);
		return glm::dvec3(clip) / clip.w;
	}

}

TEST_SUITE("Renderer.PlanarReflectionOrder")
{
	TEST_CASE("A plane is the component's rectangle in the world, facing the entity's +Y whatever its scale")
	{
		const Plane flat = Make(Place(glm::dvec3(1.0, 2.0, 3.0)), glm::vec2(4.0f, 6.0f));
		CHECK(flat.Center == glm::dvec3(1.0, 2.0, 3.0));
		CHECK(flat.HalfX == glm::vec3(2.0f, 0.0f, 0.0f));
		CHECK(flat.HalfZ == glm::vec3(0.0f, 0.0f, 3.0f));
		CHECK(flat.Normal == glm::vec3(0.0f, 1.0f, 0.0f));

		// A quarter turn about X stands it up, facing +Z; the entity's scale sizes it.
		const Plane wall = Make(Place(glm::dvec3(0.0), glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f)), glm::vec3(2.0f, 1.0f, 0.5f)), glm::vec2(1.0f));
		CHECK(glm::distance(wall.Normal, glm::vec3(0.0f, 0.0f, 1.0f)) < 1e-6f);
		CHECK(glm::length(wall.HalfX) == doctest::Approx(1.0f));
		CHECK(glm::length(wall.HalfZ) == doctest::Approx(0.25f));

		// Mirroring an axis keeps the side it faces; mirroring Y turns it over.
		CHECK(Make(Place(glm::dvec3(0.0), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(-1.0f, 1.0f, 1.0f)), glm::vec2(1.0f)).Normal.y == doctest::Approx(1.0f));
		CHECK(Make(Place(glm::dvec3(0.0), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f, -1.0f, 1.0f)), glm::vec2(1.0f)).Normal.y == doctest::Approx(-1.0f));

		Plane plane;
		const float nan = std::numeric_limits<float>::quiet_NaN();
		CHECK_FALSE(MakePlane(glm::mat4(1.0f), glm::vec2(0.0f, 1.0f), plane));
		CHECK_FALSE(MakePlane(glm::mat4(1.0f), glm::vec2(-1.0f, -1.0f), plane));
		CHECK_FALSE(MakePlane(glm::mat4(1.0f), glm::vec2(nan, 1.0f), plane));
		CHECK_FALSE(MakePlane(Place(glm::dvec3(0.0), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 1.0f)), glm::vec2(1.0f), plane));
		CHECK_FALSE(MakePlane(Place(glm::dvec3(nan, 0.0, 0.0)), glm::vec2(1.0f), plane));
		// A flat Y scale (0) still leaves a rectangle.
		CHECK(MakePlane(Place(glm::dvec3(0.0), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 1.0f)), glm::vec2(1.0f), plane));
	}

	TEST_CASE("A plane is drawn when the camera sees enough of its face")
	{
		for (const glm::dvec3& origin : c_Origins)
		{
			CAPTURE(origin.x);
			const Plane floor = Make(Place(origin), glm::vec2(2.0f, 2.0f));
			const Visibility seen = Evaluate(floor, LookAt(origin + glm::dvec3(0.0, 3.0, 5.0), origin), 100.0f, false);
			CHECK(seen.Result == State::Drawn);
			CHECK(seen.Coverage > 0.02f);
			CHECK(seen.Coverage < 0.2f);
			CHECK(seen.Fade == 1.0f);
			CHECK(seen.Distance == doctest::Approx(5.0).epsilon(1e-6)); // To the near edge: (0, 0, 1) from (0, 3, 5)

			// From below, and from within the plane itself.
			CHECK(Evaluate(floor, LookAt(origin + glm::dvec3(0.0, -3.0, 5.0), origin), 100.0f, false).Result == State::BehindMirror);
			CHECK(Evaluate(floor, LookAt(origin + glm::dvec3(0.0, 0.0, 5.0), origin), 100.0f, false).Result == State::BehindMirror);
			// Turned away.
			CHECK(Evaluate(floor, LookAt(origin + glm::dvec3(0.0, 3.0, 5.0), origin + glm::dvec3(0.0, 3.0, 50.0)), 100.0f, false).Result == State::OutsideView);
			// Beside the view: nothing of it is on screen though it is in front of the camera.
			CHECK(Evaluate(floor, LookAt(origin + glm::dvec3(0.0, 3.0, 5.0), origin + glm::dvec3(40.0, 0.0, -20.0)), 100.0f, false).Result == State::OutsideView);
		}
	}

	TEST_CASE("Coverage is the share of the screen of the part in view, also of a floor the camera stands on")
	{
		// Seen from straight above at a distance where its height just fills the view: 9/16 of the width.
		const Plane square = Make(Place(glm::dvec3(0.0)), glm::vec2(2.0f, 2.0f));
		const double fills = 1.0 / std::tan(glm::radians(30.0));
		CHECK(Evaluate(square, LookAt(glm::dvec3(0.0, fills, 0.0), glm::dvec3(0.0)), 100.0f, false).Coverage == doctest::Approx(9.0 / 16.0).epsilon(0.001));
		CHECK(Evaluate(square, LookAt(glm::dvec3(0.0, fills * 2.0, 0.0), glm::dvec3(0.0)), 100.0f, false).Coverage == doctest::Approx(9.0 / 64.0).epsilon(0.001));
		CHECK(Evaluate(square, LookAt(glm::dvec3(0.0, fills * 0.1, 0.0), glm::dvec3(0.0)), 100.0f, false).Coverage == doctest::Approx(1.0).epsilon(0.001));
		// A large floor around the camera, looking level: the half below the horizon, though most corners are behind or beside it.
		const Plane floor = Make(Place(glm::dvec3(0.0)), glm::vec2(10000.0f, 10000.0f));
		const Visibility around = Evaluate(floor, LookAt(glm::dvec3(0.0, 1.7, 0.0), glm::dvec3(3.0, 1.7, -10.0)), 100.0f, false);
		CHECK(around.Result == State::Drawn);
		CHECK(around.Coverage == doctest::Approx(0.5).epsilon(0.01));
		CHECK(around.Distance == doctest::Approx(1.7));
		// Whether the screen's edges cut something off: a small one far off is whole, one at the edge is not, however little shows.
		CHECK_FALSE(around.Whole);
		CHECK(Evaluate(square, LookAt(glm::dvec3(0.0, fills * 2.0, 0.0), glm::dvec3(0.0)), 100.0f, false).Whole);
		CHECK(Evaluate(square, LookAt(glm::dvec3(0.0, 80.0, 0.0), glm::dvec3(0.0)), 100.0f, false).Result == State::TooSmall);
		CHECK(Evaluate(square, LookAt(glm::dvec3(0.0, 80.0, 0.0), glm::dvec3(0.0)), 100.0f, false).Whole);
		CHECK_FALSE(Evaluate(square, LookAt(glm::dvec3(0.0, fills * 0.5, 0.0), glm::dvec3(0.0)), 100.0f, false).Whole);
	}

	TEST_CASE("Far and small planes are left out, smoothly and without coming and going")
	{
		const Plane mirror = Make(Place(glm::dvec3(0.0)), glm::vec2(4.0f, 4.0f));
		const auto at = [&mirror](double height, float maxDistance, bool held)
		{
			return Evaluate(mirror, LookAt(glm::dvec3(0.0, height, 0.0), glm::dvec3(0.0)), maxDistance, held);
		};
		CHECK(at(7.9, 10.0f, false).Fade == 1.0f);
		CHECK(at(9.0, 10.0f, false).Fade == doctest::Approx(0.5f));
		CHECK(at(9.0, 10.0f, false).Result == State::Drawn);
		CHECK(at(10.1, 10.0f, false).Result == State::TooFar);
		CHECK(at(1.0, 0.0f, false).Result == State::TooFar);
		CHECK(at(1.0, std::numeric_limits<float>::quiet_NaN(), false).Result == State::TooFar);
		// Without a limit it never fades.
		CHECK(at(9.0, std::numeric_limits<float>::infinity(), false).Result == State::Drawn);
		CHECK(at(9.0, std::numeric_limits<float>::infinity(), false).Fade == 1.0f);

		// The limits at which it starts to be drawn and at which it stops are apart.
		double height = 1.0;
		while (at(height, 1e6f, false).Result == State::Drawn)
			height *= 1.05;
		CHECK(at(height, 1e6f, false).Result == State::TooSmall);
		CHECK(at(height, 1e6f, false).Coverage == doctest::Approx(c_MinimumCoverage).epsilon(0.15));
		CHECK(at(height, 1e6f, true).Result == State::Drawn);
		CHECK(at(height * 1.5, 1e6f, true).Result == State::TooSmall);
	}

	TEST_CASE("An orthographic view sees the planes that face it")
	{
		View view = LookAt(glm::dvec3(0.0, 5.0, 0.0), glm::dvec3(0.0));
		view.Projection = Math::OrthographicReverseZ(-4.0f, 4.0f, -4.0f, 4.0f, 0.1f, 100.0f);
		view.Orthographic = true;
		const Plane up = Make(Place(glm::dvec3(0.0)), glm::vec2(4.0f, 4.0f));
		CHECK(Evaluate(up, view, 100.0f, false).Result == State::Drawn);
		CHECK(Evaluate(up, view, 100.0f, false).Coverage == doctest::Approx(0.25).epsilon(0.001));
		const Plane down = Make(Place(glm::dvec3(0.0), glm::angleAxis(glm::pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f))), glm::vec2(4.0f, 4.0f));
		CHECK(Evaluate(down, view, 100.0f, false).Result == State::BehindMirror);
		// Edge on it shows nothing.
		const Plane edge = Make(Place(glm::dvec3(0.0), glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f))), glm::vec2(4.0f, 4.0f));
		CHECK(Evaluate(edge, view, 100.0f, false).Result != State::Drawn);
	}

	TEST_CASE("Under the limit the higher priority wins, then the larger, and a drawn plane keeps its place against its equal")
	{
		const std::vector<Rank> ranks = { { .Priority = 0, .Coverage = 0.5f, .Entity = 1 }, { .Priority = 1, .Coverage = 0.01f, .Entity = 2 },
			{ .Priority = 0, .Coverage = 0.6f, .Entity = 3 }, { .Priority = 0, .Coverage = 0.6f, .Entity = 0 } };
		CHECK(Choose(ranks, 4) == std::vector<uint32_t> { 1, 3, 2, 0 });
		CHECK(Choose(ranks, 2) == std::vector<uint32_t> { 1, 3 });
		CHECK(Choose(ranks, 0).empty());
		CHECK(Choose({}, 2).empty());

		std::vector<Rank> pair = { { .Coverage = 0.5f, .Entity = 1, .Held = true }, { .Coverage = 0.6f, .Entity = 2 } };
		CHECK(Choose(pair, 1) == std::vector<uint32_t> { 0 });
		pair[1].Coverage = 0.65f;
		CHECK(Choose(pair, 1) == std::vector<uint32_t> { 1 });
	}

	TEST_CASE("The mirrored camera is rigid and sees each point where the mirror shows it, its picture turned left to right")
	{
		const glm::quat tilts[] = { glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f)),
			glm::angleAxis(glm::radians(37.0f), glm::normalize(glm::vec3(1.0f, 0.4f, -0.7f))) };
		for (const glm::dvec3& origin : c_Origins)
		{
			for (const glm::quat& tilt : tilts)
			{
				CAPTURE(origin.x);
				CAPTURE(tilt.w);
				const Plane plane = Make(Place(origin, tilt), glm::vec2(8.0f, 8.0f));
				const glm::dvec3 normal(plane.Normal);
				// A camera in front of the plane, whose position is a float as a scene camera's is, with an off-center projection.
				const glm::dvec3 position(glm::vec3(origin + normal * 4.0 + glm::dvec3(plane.HalfX) * 0.6 + glm::dvec3(plane.HalfZ) * 0.3));
				const View view = LookAt(position, origin);
				glm::mat4 projection = view.Projection;
				projection[2][0] = 0.15f;
				projection[2][1] = -0.1f;
				const glm::mat4 worldView = glm::mat4(glm::dmat4(view.RelativeView) * glm::translate(glm::dmat4(1.0), -position));
				const MirroredCamera mirrored = MirrorCamera(plane, worldView, projection, position);

				const glm::dmat3 rotation = glm::dmat3(glm::mat3(mirrored.View));
				CHECK(glm::determinant(rotation) == doctest::Approx(1.0).epsilon(1e-5));
				CHECK(GetDistance(plane, glm::dvec3(mirrored.Position)) == doctest::Approx(-GetDistance(plane, position)).epsilon(0.001));

				// Points in front of the mirror, seen in it: where the given camera sees the point's image behind the mirror. Both cameras'
				// matrices are taken relative to their own positions, as the renderer does.
				for (const glm::dvec3 offset : { glm::dvec3(0.5, 1.5, 0.0), glm::dvec3(-1.0, 0.5, 1.0), glm::dvec3(0.2, 3.0, -2.0) })
				{
					const glm::dvec3 point = origin + glm::dvec3(plane.HalfX) * (offset.x / 4.0) + normal * offset.y + glm::dvec3(plane.HalfZ) * (offset.z / 4.0);
					const glm::dvec3 image = point - 2.0 * GetDistance(plane, point) * normal;
					const glm::dvec3 seen = Project(glm::dmat4(view.RelativeView), projection, image - position);
					const glm::dvec3 drawn = Project(glm::dmat4(rotation), mirrored.Projection, point - glm::dvec3(mirrored.Position));
					// The mirrored camera's position is a float, to half a millimeter at 10 km: a sixth of a pixel in 1000 at these distances.
					CHECK(drawn.x == doctest::Approx(-seen.x).epsilon(0.001));
					CHECK(drawn.y == doctest::Approx(seen.y).epsilon(0.001));
					CHECK(drawn.z == doctest::Approx(seen.z).epsilon(0.001));
				}
			}
		}
	}

	TEST_CASE("The mirrored view starts just in front of the plane, farther where positions are coarser")
	{
		const Plane close = Make(Place(glm::dvec3(0.0)), glm::vec2(2.0f, 2.0f));
		const Plane remote = Make(Place(glm::dvec3(10000.0, 0.0, 0.0)), glm::vec2(2.0f, 2.0f));
		CHECK(GetClipOffset(close) == doctest::Approx(0.001).epsilon(0.01));
		CHECK(GetClipOffset(remote) > 0.002);
		CHECK(GetClipOffset(remote) < 0.005);
	}

	TEST_CASE("The mirrored view's size follows the scale, within the viewport")
	{
		CHECK(GetViewSize(glm::uvec2(3840, 2160), 0.5f) == glm::uvec2(1920, 1080));
		CHECK(GetViewSize(glm::uvec2(1919, 1079), 0.5f) == glm::uvec2(960, 540));
		CHECK(GetViewSize(glm::uvec2(1920, 1080), 2.0f) == glm::uvec2(1920, 1080));
		CHECK(GetViewSize(glm::uvec2(1920, 1080), 0.0f) == glm::uvec2(16, 16));
		CHECK(GetViewSize(glm::uvec2(8, 4), 0.25f) == glm::uvec2(8, 4));
		CHECK(GetViewSize(glm::uvec2(64, 64), std::numeric_limits<float>::quiet_NaN()) == glm::uvec2(64, 64));
	}

	TEST_CASE("Every state has a name of its own")
	{
		std::unordered_set<std::string_view> names;
		for (uint32_t state = 0; state < c_StateCount; state++)
			names.insert(StateToString(static_cast<State>(state)));
		CHECK(names.size() == c_StateCount);
		CHECK(names.count("Unknown") == 0);
	}

	TEST_CASE("A mirrored view costs no more than the view it belongs to, and has no mirrors of its own")
	{
		for (const RendererQualityPreset preset : { RendererQualityPreset::Low, RendererQualityPreset::Medium, RendererQualityPreset::High, RendererQualityPreset::Ultra })
		{
			CAPTURE(RendererQuality::PresetToString(preset));
			SceneRendererSpecification view;
			view.DebugName = "View";
			view.Quality = RendererQuality::GetPreset(preset);
			view.MaxPlanarReflections = 2;
			view.TemporalAntiAliasing = true;
			view.EntityIDs = true;
			const SceneRendererSpecification mirror = SceneRendererSpecification::ForReflection(view);
			CHECK(mirror.DebugName == "View.Mirror");
			CHECK(mirror.MaxPlanarReflections == 0);
			CHECK_FALSE(mirror.TemporalAntiAliasing);
			CHECK_FALSE(mirror.EntityIDs);
			CHECK(mirror.PrefetchDistance == 0.0f);
			CHECK(mirror.GPUDriven == view.GPUDriven);
			CHECK(mirror.SpreadLightingUpdates == view.SpreadLightingUpdates);
			CHECK(mirror.Quality.Preset == RendererQualityPreset::Custom);
			CHECK(mirror.Quality.GlobalIllumination == GlobalIlluminationLevel::Off); // It is lent the view's
			CHECK(mirror.Quality.Reflections == ReflectionsQuality::Off);
			CHECK(mirror.Quality.LocalShadowMaxTile <= mirror.Quality.LocalShadowAtlasSize);
			CHECK(mirror.Quality.LocalShadowAtlasSize <= view.Quality.LocalShadowAtlasSize);
			// A lamp without its shadow would shine through walls into the mirror's room.
			CHECK(mirror.Quality.MaxShadowedLocalLights == view.Quality.MaxShadowedLocalLights);
			CHECK(mirror.HDROutputOnly);
			// A half-size picture's pixels are twice the view's as they are: the errors double only as the picture grows to its size.
			const float detail = preset == RendererQualityPreset::Ultra ? 2.0f : 1.0f;
			CHECK(view.GetPlanarReflectionScale() == 0.5f * detail);
			CHECK(mirror.Quality.LODErrorPixels == detail * view.Quality.LODErrorPixels);
			CHECK(mirror.Quality.MinProjectedPixels == std::max(view.Quality.MinProjectedPixels, detail));
			// The quality says how many planes show, up to the renderer's own limit.
			CHECK(view.GetPlanarReflectionLimit() == (preset == RendererQualityPreset::Low || preset == RendererQualityPreset::Medium ? 1u : 2u));
			CHECK(mirror.GetPlanarReflectionLimit() == 0);
			CHECK(SceneRendererSpecification().GetPlanarReflectionLimit() == 0);
			const RendererQualitySettings whole = SceneRendererSpecification::GetReflectionQuality(view.Quality, 1.0f);
			CHECK(whole.LODErrorPixels == 2.0f * view.Quality.LODErrorPixels);
			CHECK(whole.MinProjectedPixels == std::max(view.Quality.MinProjectedPixels, 2.0f));
			CHECK(SceneRendererSpecification::GetReflectionQuality(view.Quality, std::numeric_limits<float>::quiet_NaN()).LODErrorPixels
				== view.Quality.LODErrorPixels);
			CHECK(mirror.Quality.EnvironmentResolution == view.Quality.EnvironmentResolution); // The sky's maps are then shared
		}
	}
}
