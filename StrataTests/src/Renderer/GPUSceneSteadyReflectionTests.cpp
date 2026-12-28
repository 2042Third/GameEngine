#include <doctest/doctest.h>

#include "Renderer/FlickerMetrics.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"

#include "Strata/Renderer/MeshFactory.h"

#include <spdlog/fmt/fmt.h>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Traced reflections in motion, as they are presented: frames in a row with temporal anti-aliasing running, never a settled picture, which
// is the mean of a cycle of its offsets and so shows nothing of what jumps between them.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// A height field that repeats: the sum of waves of whole periods, in all directions.
	struct Relief
	{
		struct Wave
		{
			glm::vec2 Periods;
			float Phase;
			float Height;
		};
		std::vector<Wave> Waves;

		Relief(float lowest, float highest, uint32_t count)
		{
			// Golden angle and golden ratio: no two waves alike, the same at every run.
			for (uint32_t index = 0; index < count; index++)
			{
				const float octave = static_cast<float>(index) / static_cast<float>(count - 1);
				const float periods = lowest * std::pow(highest / lowest, octave);
				const float angle = 2.39996323f * static_cast<float>(index);
				const glm::vec2 whole = glm::round(periods * glm::vec2(std::cos(angle), std::sin(angle)));
				Waves.push_back({ whole, glm::two_pi<float>() * glm::fract(0.61803399f * static_cast<float>(index)), 1.0f / periods });
			}
		}

		// The height (-1 to 1, about) and its slope at a place of 0 to 1.
		glm::vec3 At(const glm::vec2& place) const
		{
			glm::vec3 sum(0.0f);
			float heights = 0.0f;
			for (const Wave& wave : Waves)
			{
				const float angle = glm::two_pi<float>() * glm::dot(wave.Periods, place) + wave.Phase;
				sum += glm::vec3(wave.Height * std::sin(angle), wave.Height * std::cos(angle) * wave.Periods);
				heights += wave.Height;
			}
			return sum / heights;
		}
	};

	// Bumps, a roughness that varies with them, between two values, and a color (as sRGB) that wear darkens by up to that part.
	void AddRelief(SceneTestAssets& assets, MaterialProperties& material, const Relief& relief, float steepness, float smoothest, float roughest, float wear)
	{
		constexpr uint32_t c_Texels = 256;
		std::vector<uint8_t> normals;
		std::vector<uint8_t> roughness;
		std::vector<uint8_t> colors;
		for (uint32_t y = 0; y < c_Texels; y++)
		{
			for (uint32_t x = 0; x < c_Texels; x++)
			{
				const glm::vec3 at = relief.At((glm::vec2(x, y) + 0.5f) / static_cast<float>(c_Texels));
				const glm::vec3 normal = glm::normalize(glm::vec3(-steepness * at.y, -steepness * at.z, 1.0f));
				const auto encode = [](float value) { return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)); };
				AppendPixel(normals, encode(normal.x * 0.5f + 0.5f), encode(normal.y * 0.5f + 0.5f), encode(normal.z * 0.5f + 0.5f), 255);
				const uint8_t rough = encode(glm::mix(smoothest, roughest, std::clamp(0.5f + 1.5f * at.x, 0.0f, 1.0f)));
				AppendPixel(roughness, 255, rough, 0, 255);
				const uint8_t worn = encode(std::clamp(1.0f - wear * std::clamp(0.5f + 3.0f * at.x, 0.0f, 1.0f), 0.0f, 1.0f)); // Encoded as sRGB
				AppendPixel(colors, worn, worn, worn, 255);
			}
		}
		const auto addMap = [&](std::vector<uint8_t>& pixels, TextureFormat format, bool isNormalMap)
		{
			std::vector<TextureMip> mips(1);
			mips.front().Width = c_Texels;
			mips.front().Height = c_Texels;
			mips.front().Data = std::move(pixels);
			REQUIRE(TextureUtils::GenerateMips(mips, format, isNormalMap));
			TextureSpecification specification;
			specification.Format = format;
			specification.Filter = TextureFilter::Linear;
			specification.Wrap = TextureWrap::Repeat;
			specification.DebugName = "Relief";
			return assets.Add(Texture::Create(specification, std::move(mips)), "Relief");
		};
		material.NormalMap = addMap(normals, TextureFormat::RGBA8, true);
		material.RoughnessMap = addMap(roughness, TextureFormat::RGBA8, false);
		material.BaseColorMap = addMap(colors, TextureFormat::RGBA8SRGB, false);
		material.Roughness = 1.0f;
	}

	// A closed room of 8 x 6 m like the First Person sample's: bumpy concrete, varnished crates of planks and a painted barrel, lit by the
	// sunlit ground behind a window and by a bulb.
	struct LivedInRoom
	{
		Scene Contents;
		std::vector<std::pair<std::string, std::vector<uint32_t>>> Materials;

		explicit LivedInRoom(SceneTestAssets& assets)
		{
			for (const AssetHandle builtin : { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(builtin));
			PostProcessComponent& post = AddTemporalPostProcess(Contents, TemporalAntiAliasingPreset::Sharp);
			post.Tonemapper = TonemapOperator::Filmic;
			post.Exposure = -9.0f;
			AddSun(Contents, SunDirection(35.0f, 200.0f), 110000.0f);
			SkyLightComponent& sky = Contents.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(60.0f, 65.0f, 75.0f), glm::vec3(60.0f, 65.0f, 75.0f)), "Sky");

			MaterialProperties ground;
			ground.BaseColor = glm::vec4(0.35f, 0.33f, 0.28f, 1.0f);
			ground.Roughness = 1.0f;
			AddBox("Ground", assets.AddMaterial(ground), glm::vec3(0.0f, -0.55f, 0.0f), glm::vec3(80.0f, 1.0f, 80.0f));

			MaterialProperties concrete;
			concrete.BaseColor = glm::vec4(0.45f, 0.45f, 0.43f, 1.0f);
			AddRelief(assets, concrete, Relief(3.0f, 40.0f, 24), 0.35f, 0.7f, 0.78f, 0.2f);
			concrete.UVTiling = glm::vec2(0.5f);
			concrete.UVProjection = MaterialUVProjection::BoxObject;
			const AssetHandle wall = assets.AddMaterial(concrete);
			AddRelief(assets, concrete, Relief(3.0f, 40.0f, 24), 0.35f, 0.46f, 0.56f, 0.2f);
			const AssetHandle floor = assets.AddMaterial(concrete);
			AddSurface("floor", { AddBox("Floor", floor, glm::vec3(0.0f, -0.05f, 0.0f), glm::vec3(8.4f, 0.1f, 6.4f)) });
			std::vector<Entity> walls;
			walls.push_back(AddBox("Roof", wall, glm::vec3(0.0f, 3.8f, 0.0f), glm::vec3(8.4f, 0.2f, 6.4f)));
			walls.push_back(AddBox("East", wall, glm::vec3(4.1f, 1.85f, 0.0f), glm::vec3(0.2f, 3.7f, 6.0f)));
			walls.push_back(AddBox("North", wall, glm::vec3(0.0f, 1.85f, -3.1f), glm::vec3(8.4f, 3.7f, 0.2f)));
			walls.push_back(AddBox("South", wall, glm::vec3(0.0f, 1.85f, 3.1f), glm::vec3(8.4f, 3.7f, 0.2f)));
			// The west wall, around its window.
			walls.push_back(AddBox("Sill", wall, glm::vec3(-4.1f, 0.45f, 0.0f), glm::vec3(0.2f, 0.9f, 6.0f)));
			walls.push_back(AddBox("Lintel", wall, glm::vec3(-4.1f, 3.05f, 0.0f), glm::vec3(0.2f, 1.3f, 6.0f)));
			walls.push_back(AddBox("West South", wall, glm::vec3(-4.1f, 1.65f, 1.925f), glm::vec3(0.2f, 1.5f, 2.15f)));
			walls.push_back(AddBox("West North", wall, glm::vec3(-4.1f, 1.65f, -1.925f), glm::vec3(0.2f, 1.5f, 2.15f)));
			AddSurface("walls", walls);

			// Crates of four boards, varnished between the scratches: 12 mm apart, so that each has edges of its own.
			MaterialProperties varnish;
			varnish.BaseColor = glm::vec4(0.42f, 0.27f, 0.14f, 1.0f);
			AddRelief(assets, varnish, Relief(2.0f, 30.0f, 24), 0.5f, 0.42f, 0.75f, 0.25f);
			varnish.UVTiling = glm::vec2(1.0f);
			varnish.UVProjection = MaterialUVProjection::BoxObject;
			const AssetHandle wood = assets.AddMaterial(varnish);
			std::vector<Entity> planks;
			for (const glm::vec4& crate : { glm::vec4(2.5f, 0.0f, -1.6f, 0.0f), glm::vec4(2.5f, 0.52f, -1.6f, 0.17f), glm::vec4(1.7f, 0.0f, -2.4f, 0.4f) })
			{
				for (int plank = 0; plank < 4; plank++)
				{
					Entity board = AddBox("Plank", wood, glm::vec3(crate) + glm::vec3(0.0f, 0.065f + 0.127f * static_cast<float>(plank), 0.0f), glm::vec3(1.16f, 0.115f, 0.53f));
					board.GetComponent<TransformComponent>().Rotation = glm::angleAxis(crate.w, glm::vec3(0.0f, 1.0f, 0.0f));
					planks.push_back(board);
				}
			}
			AddSurface("crates", planks);

			MaterialProperties paint;
			paint.BaseColor = glm::vec4(0.12f, 0.2f, 0.32f, 1.0f);
			AddRelief(assets, paint, Relief(2.0f, 30.0f, 24), 0.3f, 0.4f, 0.55f, 0.6f);
			paint.UVTiling = glm::vec2(3.0f);
			AddSurface("barrel", { AddMesh(Contents, assets.Add(MeshFactory::CreateCylinder(0.31f, 0.93f, 64), "Barrel"), assets.AddMaterial(paint), glm::vec3(0.9f, 0.465f, -1.1f), "Barrel") });

			MaterialProperties glow;
			glow.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			glow.EmissiveColor = glm::vec3(1.0f, 0.8f, 0.55f);
			glow.EmissiveIntensity = 20000.0f;
			AddMesh(Contents, BuiltinAssets::SphereMesh, assets.AddMaterial(glow), glm::vec3(0.0f, 2.9f, 0.0f), "Bulb").GetComponent<TransformComponent>().Scale = glm::vec3(0.07f);
			Entity lamp = Contents.CreateEntity("Lamp");
			lamp.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.8f, 0.0f);
			PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
			light.Intensity = 2000.0f;
			light.Color = glm::vec3(1.0f, 0.85f, 0.65f);
		}

	private:
		Entity AddBox(const char* name, AssetHandle material, const glm::vec3& center, const glm::vec3& size)
		{
			Entity box = AddMesh(Contents, BuiltinAssets::CubeMesh, material, center, name);
			box.GetComponent<TransformComponent>().Scale = size;
			return box;
		}

		void AddSurface(const char* name, const std::vector<Entity>& entities)
		{
			std::vector<uint32_t> ids;
			for (const Entity entity : entities)
				ids.push_back(static_cast<uint32_t>(entity.GetHandle()) + 1);
			Materials.emplace_back(name, std::move(ids));
		}
	};

	struct SteadyMode
	{
		const char* Name;
		ReflectionsQuality Reflections;
		GlobalIlluminationLevel GlobalIllumination;
	};

	// Renders frames in a row as a window presents them, the camera `step` meters farther to its side each frame, and measures the room's
	// materials.
	std::vector<SurfaceSteadiness> MeasureRoom(GPUContext& gpu, LivedInRoom& room, const SteadyMode& mode, const glm::vec3& eye, const glm::vec3& target, float step)
	{
		constexpr glm::uvec2 c_Size(640, 360);
		constexpr int c_Frames = 16;
		PostProcessComponent& post = GetPostProcess(room.Contents);
		post.ScreenSpaceReflections = mode.Reflections != ReflectionsQuality::Off;
		post.GlobalIllumination = mode.GlobalIllumination != GlobalIlluminationLevel::Off;
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality.Reflections = mode.Reflections;
		specification.Quality.GlobalIllumination = mode.GlobalIllumination;
		specification.DebugName = "Steady";
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size.x, c_Size.y);
		const glm::vec3 aside = glm::normalize(glm::cross(target - eye, glm::vec3(0.0f, 1.0f, 0.0f)));
		const auto lookFrom = [&](int frame)
		{
			const glm::vec3 moved = aside * (step * static_cast<float>(frame));
			return LookAt(eye + moved, target + moved, static_cast<float>(c_Size.x) / static_cast<float>(c_Size.y), 62.0f);
		};
		constexpr int c_Before = 32; // Frames that TAA's history needs to be whole
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(room.Contents, lookFrom(-c_Before)));
			const SceneRendererStats& stats = renderer.GetStats();
			return stats.EnvironmentLighting && stats.PendingAssets == 0 && !stats.TracedReflectionsPending && !stats.ScreenSpaceReflectionsPending
				&& stats.LocalShadowViewsPending == 0 && (!post.GlobalIllumination || stats.GlobalIlluminationSettled);
		}));
		REQUIRE(renderer.GetStats().TracedReflections == (mode.Reflections >= ReflectionsQuality::Traced));
		for (int frame = -c_Before; frame < 0; frame++)
			REQUIRE(renderer.Render(room.Contents, lookFrom(frame)));
		PresentedFrames frames;
		for (int frame = 0; frame < c_Frames; frame++)
		{
			REQUIRE(renderer.Render(room.Contents, lookFrom(frame)));
			CHECK(renderer.GetStats().TemporalFrames > static_cast<uint32_t>(c_Before + frame));
			frames.Add(ReadPresentedFrame(renderer, lookFrom(frame)));
		}
		std::vector<SurfaceSteadiness> materials;
		for (const auto& [name, entities] : room.Materials)
		{
			materials.push_back(frames.Measure(entities));
			const SurfaceSteadiness& steady = materials.back();
			MESSAGE(fmt::format("{} {}: {} pixels, range {:.2f}, p99 {:.1f}, block {:.1f}, second difference {:.2f}", mode.Name, name, steady.Pixels, steady.MeanRange, steady.P99Range,
				steady.LargestBlock, steady.MeanSecondDifference));
		}
		return materials;
	}

}

TEST_SUITE("GPU.SceneRenderer.TracedReflections")
{
	TEST_CASE("In a lived-in room every material is as steady from frame to frame as without reflections, standing still and strafing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		LivedInRoom room(assets);
		const glm::vec3 eye(0.3f, 1.5f, 0.4f);
		const glm::vec3 target(2.0f, 0.45f, -1.7f);
		constexpr float c_StepAside = 0.025f; // 1.5 m/s at 60 frames a second
		// Each beside the same frames without reflections: traced global illumination turns its rays every frame and has a grain of its own.
		struct Pair
		{
			SteadyMode Without;
			std::vector<SteadyMode> With;
		};
		const std::vector<Pair> pairs = {
			{ { "no reflections", ReflectionsQuality::Off, GlobalIlluminationLevel::Off },
				{ { "Traced", ReflectionsQuality::Traced, GlobalIlluminationLevel::Off }, { "TracedHigh", ReflectionsQuality::TracedHigh, GlobalIlluminationLevel::Off } } },
			{ { "no reflections, traced GI", ReflectionsQuality::Off, GlobalIlluminationLevel::HighTraced },
				{ { "Traced, traced GI", ReflectionsQuality::Traced, GlobalIlluminationLevel::HighTraced } } }
		};
		for (const float step : { 0.0f, c_StepAside })
		{
			for (const Pair& pair : pairs)
			{
				const std::vector<SurfaceSteadiness> without = MeasureRoom(gpu, room, pair.Without, eye, target, step);
				for (const SteadyMode& mode : pair.With)
				{
					const std::vector<SurfaceSteadiness> with = MeasureRoom(gpu, room, mode, eye, target, step);
					REQUIRE(with.size() == without.size());
					for (size_t index = 0; index < with.size(); index++)
					{
						const std::string what = fmt::format("{}, {}, {}", mode.Name, step > 0.0f ? "strafing" : "still", room.Materials[index].first);
						CAPTURE(what);
						REQUIRE(with[index].Pixels > 1000);
						REQUIRE(without[index].Pixels > 1000);
						// A quarter more, and what the output's rounding to whole codes does.
						CHECK(with[index].P99Range <= 1.25 * without[index].P99Range + 1.0);
						CHECK(with[index].LargestBlock <= 1.25 * without[index].LargestBlock + 1.0);
						CHECK(with[index].MeanSecondDifference <= 1.25 * without[index].MeanSecondDifference + 0.1);
					}
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
