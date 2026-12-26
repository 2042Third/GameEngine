#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/PathTracingTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// What rough surfaces in a mirror's plane make of its picture (GPUScenePlanarSurfaceTests.cpp: what smooth ones do).

using namespace Strata;
using namespace Strata::Tests;
using PlanarState = PlanarReflectionOrder::State;

namespace
{

	constexpr uint32_t c_Size = 160;
	const glm::quat c_Flat = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

	// The light a white surface as rough as `roughness` sends from `point` toward `eye`, by its microfacets (GGX with Smith's
	// shadowing): of 4096 directions they turn the view to, the share that `lit` holds, of those `seen` holds.
	float IntegrateRough(const glm::vec3& point, const glm::vec3& eye, float roughness, const std::function<bool(const glm::vec3&)>& seen,
		const std::function<bool(const glm::vec3&)>& lit)
	{
		constexpr int c_Steps = 64;
		const float alpha = roughness * roughness;
		const glm::vec3 toEye = glm::normalize(eye - point);
		double all = 0.0;
		double part = 0.0;
		for (int index = 0; index < c_Steps * c_Steps; index++)
		{
			const float share = (static_cast<float>(index % c_Steps) + 0.5f) / static_cast<float>(c_Steps);
			const float turn = glm::two_pi<float>() * (static_cast<float>(index / c_Steps) + 0.5f) / static_cast<float>(c_Steps);
			const float tilt = alpha * std::sqrt(share / (1.0f - share));
			const glm::vec3 facet = glm::normalize(glm::vec3(tilt * std::cos(turn), 1.0f, tilt * std::sin(turn)));
			const float facing = glm::dot(toEye, facet);
			const glm::vec3 ray = 2.0f * facing * facet - toEye;
			if (facing <= 0.0f || ray.y <= 0.0f || !seen(ray))
				continue;
			const float shown = 2.0f * ray.y / (ray.y + std::sqrt(alpha * alpha + (1.0f - alpha * alpha) * ray.y * ray.y));
			const double weight = static_cast<double>(facing) / facet.y * shown;
			all += weight;
			part += lit(ray) ? weight : 0.0;
		}
		return all > 0.0 ? static_cast<float>(part / all) : 0.0f;
	}

	MaterialProperties RoughMirror(float roughness)
	{
		MaterialProperties properties = PerfectMirror();
		properties.Roughness = roughness;
		return properties;
	}

	void SetMaterial(Entity entity, AssetHandle material)
	{
		entity.GetComponent<MeshRendererComponent>().Material = material;
		entity.MarkModified<MeshRendererComponent>();
	}

}

TEST_SUITE("GPU.SceneRenderer.PlanarReflections.Blur")
{
	TEST_CASE("A rough surface blurs the reflection as its microfacets do: drawn out toward the eye, and sharp where things touch it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		// A white wall 6 m away over a black floor, whole and cut by an edge: the reflection of the one against that of the other is the
		// share of the light that comes from beyond the edge.
		constexpr float c_WallZ = 6.0f;
		constexpr float c_Reach = 60.0f;
		Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(1.0f))), glm::vec3(0.0f), "Wall");
		const auto cut = [&wall](const glm::vec2& least)
		{
			TransformComponent& transform = wall.GetComponent<TransformComponent>();
			transform.Scale = glm::vec3(c_Reach - least.x, c_Reach - least.y, 0.001f);
			transform.Translation = glm::vec3(0.5f * (c_Reach + least.x), 0.5f * (c_Reach + least.y), c_WallZ);
			wall.MarkModified<TransformComponent>();
		};
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(40.0f));
		mirror.GetComponent<PlanarReflectionComponent>().MaxRoughness = 1.0f;
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(40.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, -3.0f), glm::vec3(0.0f, 0.0f, 2.5f));
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		const glm::mat4 toWorld = glm::inverse(camera.Projection * camera.View);
		const AssetHandle polished = assets.AddMaterial(PerfectMirror());
		for (const float scale : { 1.0f, 0.5f })
		{
			SceneRendererSpecification specification = MirrorSpecification();
			specification.PlanarReflectionScale = scale;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			for (const float roughness : { 0.1f, 0.2f, 0.35f })
			{
				MaterialProperties properties = PerfectMirror();
				properties.Roughness = roughness;
				const AssetHandle rough = assets.AddMaterial(properties);
				floor.GetComponent<MeshRendererComponent>().Material = rough;
				floor.MarkModified<MeshRendererComponent>();
				const auto render = [&](const glm::vec2& least)
				{
					cut(least);
					REQUIRE(renderer.Render(scene, camera, nullptr, options));
					REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
					return ReadColor(renderer.GetHDRTexture());
				};
				const ReadbackImage whole = render(glm::vec2(-c_Reach, 0.0f));
				// Across the view and along it, high on the wall and at its foot.
				for (const glm::vec2 least : { glm::vec2(-c_Reach, 2.0f), glm::vec2(-c_Reach, 0.3f), glm::vec2(0.2f, 0.0f) })
				{
					const ReadbackImage image = render(least);
					// The same picture of the same size as a surface without roughness shows it.
					floor.GetComponent<MeshRendererComponent>().Material = polished;
					floor.MarkModified<MeshRendererComponent>();
					const ReadbackImage unblurred = render(least);
					floor.GetComponent<MeshRendererComponent>().Material = rough;
					floor.MarkModified<MeshRendererComponent>();
					double squares = 0.0;
					double sharpSquares = 0.0; // Of a reflection without blur
					float largest = 0.0f;
					uint32_t count = 0;
					uint32_t between = 0;
					for (uint32_t y = 0; y < c_Size; y += 3)
					{
						for (uint32_t x = 1; x < c_Size; x += 8)
						{
							const glm::vec2 ndc((static_cast<float>(x) + 0.5f) / c_Size * 2.0f - 1.0f, 1.0f - (static_cast<float>(y) + 0.5f) / c_Size * 2.0f);
							const glm::vec4 through = toWorld * glm::vec4(ndc, 0.5f, 1.0f);
							const glm::vec3 view = glm::vec3(through) / through.w - camera.Position;
							const glm::vec3 point = camera.Position - view * (camera.Position.y / view.y);
							if (view.y >= 0.0f || point.z > c_WallZ - 0.1f)
								continue; // The wall itself, and what lies past it
							const auto beyond = [&](const glm::vec3& ray, const glm::vec2& edge)
							{
								const glm::vec3 hit = point + ray * ((c_WallZ - point.z) / ray.z);
								return ray.z > 0.0f && hit.x > edge.x && hit.y > edge.y && hit.x < c_Reach && hit.y < c_Reach;
							};
							const float expected = IntegrateRough(point, camera.Position, roughness, [&](const glm::vec3& ray) { return beyond(ray, glm::vec2(-c_Reach, 0.0f)); },
								[&](const glm::vec3& ray) { return beyond(ray, least); });
							const float full = ReadHalfTexel(whole, x, y).x;
							REQUIRE(full > 0.1f);
							const float difference = std::abs(ReadHalfTexel(image, x, y).x / full - expected);
							squares += difference * difference;
							const float sharp = ReadHalfTexel(unblurred, x, y).x - expected;
							sharpSquares += sharp * sharp;
							largest = std::max(largest, difference);
							between += expected > 0.05f && expected < 0.95f ? 1u : 0u;
							count++;
						}
					}
					REQUIRE(count > 300);
					const double error = std::sqrt(squares / count);
					const double sharpError = std::sqrt(sharpSquares / count);
					MESSAGE("roughness ", roughness, " at scale ", scale, ", the wall from (", least.x, ", ", least.y, "): error ", error, ", at most ", largest, ", without blur ",
						sharpError, "; ", between, " of ", count, " points between");
					// Eight reads for the whole lobe: the rougher, the coarser.
					CHECK(error < (roughness > 0.3f ? 0.08 : 0.05));
					CHECK(largest < (roughness > 0.3f ? 0.5f : 0.25f));
					CHECK(error < 1.1 * sharpError + 0.025); // Never worse than no blur, but for a line of pixels at an edge near the floor
					if (between > 100)
						CHECK(error < 0.5 * sharpError);
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Light from beyond the walls of a closed room never lies on its rough floor")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene).AmbientOcclusion = false;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		const AssetHandle dim = assets.AddMaterial(UnlitColor(glm::vec4(0.1f, 0.1f, 0.1f, 1.0f)));
		const auto box = [&](const glm::vec3& at, const glm::vec3& size, AssetHandle material, const char* name)
		{
			Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, material, at, name);
			entity.GetComponent<TransformComponent>().Scale = size;
			return entity;
		};
		// A dim room of 6 x 8 m whose floor lies on the ground, in a world that shines as bright as day or not at all. Seen from under
		// the floor, the mirrored camera looks past the feet of its walls.
		box(glm::vec3(0.0f, 1.5f, 4.1f), glm::vec3(6.4f, 3.0f, 0.2f), dim, "Far wall");
		box(glm::vec3(0.0f, 1.5f, -4.1f), glm::vec3(6.4f, 3.0f, 0.2f), dim, "Near wall");
		box(glm::vec3(3.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 8.4f), dim, "Left wall");
		box(glm::vec3(-3.1f, 1.5f, 0.0f), glm::vec3(0.2f, 3.0f, 8.4f), dim, "Right wall");
		box(glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(6.4f, 0.2f, 8.4f), dim, "Ceiling");
		box(glm::vec3(1.2f, 0.4f, 2.5f), glm::vec3(0.8f), dim, "Crate");
		Entity world = box(glm::vec3(0.0f, 0.0f, 60.0f), glm::vec3(400.0f, 200.0f, 1.0f), dim, "World");
		const AssetHandle day = assets.AddMaterial(UnlitColor(glm::vec4(4.0f, 4.0f, 4.0f, 1.0f)));
		const AssetHandle night = assets.AddMaterial(UnlitColor(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)));
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f, 8.0f));
		PlanarReflectionComponent& plane = mirror.GetComponent<PlanarReflectionComponent>();
		plane.MaxRoughness = 1.0f;
		plane.BlendDistance = 0.0f;
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.2f, 8.2f)); // Its edges under the walls
		const SceneCamera camera = LookAt(glm::vec3(-0.5f, 1.6f, -3.5f), glm::vec3(0.0f, 0.2f, 2.0f));
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		for (const float scale : { 1.0f, 0.5f })
		{
			SceneRendererSpecification specification = MirrorSpecification();
			specification.PlanarReflectionScale = scale;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			// The plane as large as the floor, and one that goes on under the walls.
			for (const glm::vec2 size : { glm::vec2(6.0f, 8.0f), glm::vec2(12.0f, 14.0f) })
			{
				plane.Size = size;
				for (const float roughness : { 0.1f, 0.2f, 0.25f, 0.3f, 0.4f, 0.5f })
				{
					CAPTURE(scale);
					CAPTURE(size.x);
					CAPTURE(roughness);
					SetMaterial(floor, assets.AddMaterial(RoughMirror(roughness)));
					const auto render = [&](AssetHandle outside)
					{
						SetMaterial(world, outside);
						REQUIRE(renderer.Render(scene, camera, nullptr, options));
						REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
						return ReadColor(renderer.GetHDRTexture());
					};
					const ReadbackImage bright = render(day);
					const ReadbackImage dark = render(night);
					float largest = 0.0f;
					float least = 1.0f;
					glm::uvec2 worst(0);
					for (uint32_t y = 0; y < c_Size; y++)
					{
						for (uint32_t x = 0; x < c_Size; x++)
						{
							const float value = ReadHalfTexel(bright, x, y).x;
							const float leaked = std::abs(value - ReadHalfTexel(dark, x, y).x);
							worst = leaked > largest ? glm::uvec2(x, y) : worst;
							largest = std::max(largest, leaked);
							least = std::min(least, value);
						}
					}
					CAPTURE(worst.x);
					CAPTURE(worst.y);
					// A thousandth of the day outside, a hundredth of the room's light.
					CHECK(largest < 0.004f);
					CHECK(least > 0.03f); // And nothing indoors goes dark for it: the metal's share of the even room
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Thin bright things leave one soft streak each on a rough floor, as traced light does, and no copies beside it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene).AmbientOcclusion = false;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		const auto box = [&](const glm::vec3& at, const glm::vec3& size, const glm::vec3& color)
		{
			Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Glowing(color)), at, "Box");
			entity.GetComponent<TransformComponent>().Scale = size;
		};
		// A room of even light, a bar that shines in its middle and a row of slats.
		const glm::vec3 even(0.1f);
		box(glm::vec3(0.0f, 0.0f, -30.0f), glm::vec3(80.0f, 80.0f, 1.0f), even);
		box(glm::vec3(0.0f, 0.0f, 30.0f), glm::vec3(80.0f, 80.0f, 1.0f), even);
		box(glm::vec3(-30.0f, 0.0f, 0.0f), glm::vec3(1.0f, 80.0f, 80.0f), even);
		box(glm::vec3(30.0f, 0.0f, 0.0f), glm::vec3(1.0f, 80.0f, 80.0f), even);
		box(glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(80.0f, 1.0f, 80.0f), even);
		box(glm::vec3(0.0f, 1.0f, -2.0f), glm::vec3(0.12f, 1.2f, 0.12f), glm::vec3(3.0f));
		constexpr int c_Slats = 6;
		constexpr float c_SlatSpace = 0.36f;
		for (int slat = 0; slat < c_Slats; slat++)
			box(glm::vec3(-3.0f + c_SlatSpace * static_cast<float>(slat), 0.75f, -1.0f), glm::vec3(0.16f, 1.5f, 0.05f), glm::vec3(0.9f));
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(24.0f));
		mirror.GetComponent<PlanarReflectionComponent>().MaxRoughness = 1.0f;
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(24.0f));
		constexpr uint32_t c_Large = 320;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 5.0f), glm::vec3(-0.6f, 0.0f, 0.0f));
		const auto pixelOf = [&camera](const glm::vec3& place)
		{
			const std::optional<glm::uvec2> pixel = FindPixel(camera, place, c_Large, c_Large);
			REQUIRE(pixel);
			return *pixel;
		};
		const auto getLight = [](const std::vector<glm::vec3>& image, uint32_t x, uint32_t y) { return image[static_cast<size_t>(y) * c_Large + x].x; };
		for (const float roughness : { 0.15f, 0.2f, 0.3f, 0.4f })
		{
			SetMaterial(floor, assets.AddMaterial(RoughMirror(roughness)));
			SceneRenderer plain(MirrorSpecification(0));
			plain.SetViewportSize(c_Large, c_Large);
			const std::vector<glm::vec3> traced = TracePicture(gpu, plain, scene, camera, PathOptions(256));
			for (const float scale : { 1.0f, 0.5f })
			{
				CAPTURE(roughness);
				CAPTURE(scale);
				SceneRendererSpecification specification = MirrorSpecification();
				specification.PlanarReflectionScale = scale;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(c_Large, c_Large);
				const std::vector<glm::vec3> image = DrawPicture(gpu, renderer, scene, camera);
				REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);

				// Down the bar's streak the light rises once and falls once.
				const uint32_t foot = pixelOf(glm::vec3(0.0f, 0.0f, -1.9f)).y + 1;
				const auto streak = [&](const std::vector<glm::vec3>& of)
				{
					std::vector<float> column;
					for (uint32_t y = foot; y < c_Large; y++)
					{
						const uint32_t middle = pixelOf(glm::vec3(0.0f, 0.0f, 0.0f)).x;
						float sum = 0.0f;
						for (uint32_t x = middle - 4; x <= middle + 4; x++)
							sum += getLight(of, x, y);
						column.push_back(sum / 9.0f);
					}
					return column;
				};
				const std::vector<float> drawn = streak(image);
				const std::vector<float> exact = streak(traced);
				const float peak = *std::ranges::max_element(drawn);
				uint32_t peaks = 0;
				float valley = drawn.front();
				float hill = 0.0f;
				bool rising = true;
				double squares = 0.0;
				for (size_t row = 0; row < drawn.size(); row++)
				{
					squares += (drawn[row] - exact[row]) * (drawn[row] - exact[row]);
					// A rise or a fall counts from a twentieth of the streak's height on.
					const float step = 0.05f * (peak - 0.1f);
					if (rising)
					{
						hill = std::max(hill, drawn[row]);
						if (drawn[row] < hill - step)
						{
							peaks++;
							rising = false;
							valley = drawn[row];
						}
					}
					else
					{
						valley = std::min(valley, drawn[row]);
						if (drawn[row] > valley + step)
						{
							rising = true;
							hill = drawn[row];
						}
					}
				}
				peaks += rising && hill > valley + 0.05f * (peak - 0.1f) ? 1u : 0u;
				const double error = std::sqrt(squares / static_cast<double>(drawn.size()));

				// Across the slats' image: how much light and dark still part.
				const auto contrast = [&](const std::vector<glm::vec3>& of, float z)
				{
					float bright = 0.0f;
					float dark = 0.0f;
					for (int slat = 1; slat < c_Slats - 1; slat++)
					{
						// Where the floor at z shows the row: on the line from the eye's image through it.
						const auto shown = [&](float x)
						{
							const float share = (5.0f - z) / 6.0f;
							const glm::uvec2 pixel = pixelOf(glm::vec3(x * share, 0.0f, z));
							return getLight(of, pixel.x, pixel.y);
						};
						const float x = -3.0f + c_SlatSpace * static_cast<float>(slat);
						bright += shown(x);
						dark += shown(x + 0.5f * c_SlatSpace);
					}
					return (bright - dark) / (bright + dark);
				};
				const float slats = contrast(image, 0.2f);
				const float slatsTraced = contrast(traced, 0.2f);
				MESSAGE("roughness ", roughness, " at scale ", scale, ": ", peaks, " streaks, error along it ", error, " of ", peak, " (traced ", *std::ranges::max_element(exact),
					"); the slats' contrast ", slats, ", traced ", slatsTraced);
				CHECK(peaks == 1);
				CHECK(error < 0.15 * *std::ranges::max_element(exact));
				CHECK(std::abs(slats - slatsTraced) < 0.15f);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
