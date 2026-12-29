#include <doctest/doctest.h>

#include "Renderer/FlickerMetrics.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"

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
	// sunlit ground behind a window and by a bulb. The sample's own crates are Editor/GPUSampleReflectionTests.cpp's: these ones, made up,
	// have never flickered.
	struct LivedInRoom
	{
		Scene Contents;
		std::vector<std::pair<std::string, std::vector<uint32_t>>> Materials;

		// `wear`: how much wear darkens the barrel's paint. The texture's own edges hide what moves on a worn one.
		explicit LivedInRoom(SceneTestAssets& assets, float wear = 0.6f)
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
			AddRelief(assets, paint, Relief(2.0f, 30.0f, 24), 0.3f, 0.4f, 0.55f, wear);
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

		Entity AddBox(const char* name, AssetHandle material, const glm::vec3& center, const glm::vec3& size)
		{
			Entity box = AddMesh(Contents, BuiltinAssets::CubeMesh, material, center, name);
			box.GetComponent<TransformComponent>().Scale = size;
			return box;
		}

	private:
		void AddSurface(const char* name, const std::vector<Entity>& entities)
		{
			std::vector<uint32_t> ids;
			for (const Entity entity : entities)
				ids.push_back(static_cast<uint32_t>(entity.GetHandle()) + 1);
			Materials.emplace_back(name, std::move(ids));
		}
	};

	// Wet ground before what screen-space rays find in some frames and miss in others: a fence of dark boards with the bright sky in the slits
	// between them, and thin bright slats before a dark wall, each no wider than a pixel or two.
	struct WetYard
	{
		Scene Contents;
		std::vector<uint32_t> Ground;

		WetYard(SceneTestAssets& assets, float roughness)
		{
			for (const AssetHandle builtin : { BuiltinAssets::CubeMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(builtin));
			PostProcessComponent& post = AddTemporalPostProcess(Contents, TemporalAntiAliasingPreset::Sharp);
			post.Tonemapper = TonemapOperator::Filmic;
			Contents.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap =
				assets.Add(CreateEnvironmentTexture(glm::vec3(2.5f, 2.6f, 2.8f), glm::vec3(0.3f)), "Sky");

			MaterialProperties water;
			water.BaseColor = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
			water.Roughness = roughness;
			Ground.push_back(static_cast<uint32_t>(AddBox("Ground", assets.AddMaterial(water), glm::vec3(0.0f, -0.5f, -20.0f), glm::vec3(60.0f, 1.0f, 60.0f)).GetHandle()) + 1);

			const AssetHandle board = assets.AddMaterial(UnlitColor({ 0.03f, 0.025f, 0.02f, 1.0f }));
			for (int row = 0; row < 12; row++)
				AddBox("Board", board, glm::vec3(-3.0f, 0.13f + 0.2f * static_cast<float>(row), -8.0f), glm::vec3(5.6f, 0.185f, 0.04f));

			AddBox("Wall", assets.AddMaterial(UnlitColor({ 0.02f, 0.02f, 0.02f, 1.0f })), glm::vec3(3.0f, 1.3f, -8.3f), glm::vec3(5.6f, 2.6f, 0.1f));
			const AssetHandle slat = assets.AddMaterial(UnlitColor({ 3.0f, 2.7f, 2.2f, 1.0f }));
			for (int row = 0; row < 8; row++)
				AddBox("Slat", slat, glm::vec3(3.0f, 0.25f + 0.3f * static_cast<float>(row), -8.0f), glm::vec3(5.0f, 0.015f, 0.03f));
		}

	private:
		Entity AddBox(const char* name, AssetHandle material, const glm::vec3& center, const glm::vec3& size)
		{
			Entity box = AddMesh(Contents, BuiltinAssets::CubeMesh, material, center, name);
			box.GetComponent<TransformComponent>().Scale = size;
			return box;
		}
	};

	struct SteadyMode
	{
		const char* Name;
		ReflectionsQuality Reflections;
		GlobalIlluminationLevel GlobalIllumination;
	};

	constexpr glm::uvec2 c_Size(640, 360);

	SceneCamera LookInto(const glm::vec3& eye, const glm::vec3& target)
	{
		return LookAt(eye, target, static_cast<float>(c_Size.x) / static_cast<float>(c_Size.y), 62.0f);
	}

	SceneRendererSpecification SteadySpecification(const SteadyMode& mode)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality.Reflections = mode.Reflections;
		specification.Quality.GlobalIllumination = mode.GlobalIllumination;
		specification.DebugName = "Steady";
		return specification;
	}

	void WaitUntilReady(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera));
			const SceneRendererStats& stats = renderer.GetStats();
			return stats.EnvironmentLighting && stats.PendingAssets == 0 && !stats.TracedReflectionsPending && !stats.ScreenSpaceReflectionsPending
				&& stats.LocalShadowViewsPending == 0 && (!GetPostProcess(scene).GlobalIllumination || stats.GlobalIlluminationSettled);
		}));
	}

	// Presents frames in a row, the camera `step` meters farther to its side each frame, and measures the room's materials.
	std::vector<SurfaceSteadiness> MeasureRoom(GPUContext& gpu, LivedInRoom& room, const SteadyMode& mode, float step)
	{
		const glm::vec3 eye(0.3f, 1.5f, 0.4f);
		const glm::vec3 target(2.0f, 0.45f, -1.7f);
		PostProcessComponent& post = GetPostProcess(room.Contents);
		post.ScreenSpaceReflections = mode.Reflections != ReflectionsQuality::Off;
		post.GlobalIllumination = mode.GlobalIllumination != GlobalIlluminationLevel::Off;
		SceneRenderer renderer(SteadySpecification(mode));
		renderer.SetViewportSize(c_Size.x, c_Size.y);
		const glm::vec3 aside = glm::normalize(glm::cross(target - eye, glm::vec3(0.0f, 1.0f, 0.0f)));
		const auto lookFrom = [&](int frame)
		{
			const glm::vec3 moved = aside * (step * static_cast<float>(frame));
			return LookInto(eye + moved, target + moved);
		};
		WaitUntilReady(gpu, renderer, room.Contents, lookFrom(-32));
		REQUIRE(renderer.GetStats().TracedReflections == (mode.Reflections >= ReflectionsQuality::Traced));
		const PresentedFrames frames = RecordPresentedFrames(renderer, room.Contents, lookFrom);
		std::vector<SurfaceSteadiness> materials;
		for (const auto& [name, entities] : room.Materials)
		{
			materials.push_back(frames.Measure(entities));
			const SurfaceSteadiness& steady = materials.back();
			MESSAGE(fmt::format("{} {} {}: {} pixels, range {:.2f}, p99 {:.1f}, block {:.1f}, second difference {:.2f}, block jump {:.2f}", mode.Name, step > 0.0f ? "strafing" : "still", name,
				steady.Pixels, steady.MeanRange, steady.P99Range, steady.LargestBlock, steady.MeanSecondDifference, steady.P99BlockJump));
		}
		return materials;
	}

	// The wet ground's frames in a row, the camera `step` meters farther to its side each frame.
	SurfaceSteadiness MeasureYard(GPUContext& gpu, WetYard& yard, const SteadyMode& mode, float step)
	{
		GetPostProcess(yard.Contents).ScreenSpaceReflections = mode.Reflections != ReflectionsQuality::Off;
		SceneRenderer renderer(SteadySpecification(mode));
		renderer.SetViewportSize(c_Size.x, c_Size.y);
		const auto lookFrom = [&](int frame)
		{
			const glm::vec3 moved(step * static_cast<float>(frame), 0.0f, 0.0f);
			return LookInto(glm::vec3(0.0f, 1.0f, 0.0f) + moved, glm::vec3(0.0f, 0.1f, -5.0f) + moved);
		};
		WaitUntilReady(gpu, renderer, yard.Contents, lookFrom(-32));
		REQUIRE(renderer.Render(yard.Contents, lookFrom(-32))); // Checkerboard traces from the second frame on
		REQUIRE(renderer.GetStats().ScreenSpaceReflections == (mode.Reflections != ReflectionsQuality::Off));
		const SurfaceSteadiness steady = RecordPresentedFrames(renderer, yard.Contents, lookFrom).Measure(yard.Ground);
		MESSAGE(fmt::format("{} {}: {} pixels, range {:.2f}, p99 {:.1f}, block {:.1f}, second difference {:.2f}, block jump {:.2f}", mode.Name, step > 0.0f ? "strafing" : "still",
			steady.Pixels, steady.MeanRange, steady.P99Range, steady.LargestBlock, steady.MeanSecondDifference, steady.P99BlockJump));
		return steady;
	}

	constexpr float c_StepAside = 0.025f; // 1.5 m/s at 60 frames a second

	// Every material of the room beside the same frames without reflections, still and strafing: a quarter more, and what the output's rounding
	// to whole codes does, which a block's mean of 64 pixels hardly shows.
	void CheckRoomIsSteady(GPUContext& gpu, LivedInRoom& room, const SteadyMode& without, const std::vector<SteadyMode>& modes)
	{
		for (const float step : { 0.0f, c_StepAside })
		{
			const std::vector<SurfaceSteadiness> before = MeasureRoom(gpu, room, without, step);
			for (const SteadyMode& mode : modes)
			{
				const std::vector<SurfaceSteadiness> with = MeasureRoom(gpu, room, mode, step);
				REQUIRE(with.size() == before.size());
				for (size_t index = 0; index < with.size(); index++)
				{
					const std::string what = fmt::format("{}, {}, {}", mode.Name, step > 0.0f ? "strafing" : "still", room.Materials[index].first);
					CAPTURE(what);
					REQUIRE(with[index].Pixels > 1000);
					REQUIRE(before[index].Pixels > 1000);
					CHECK(with[index].P99Range <= 1.25 * before[index].P99Range + 1.0);
					CHECK(with[index].MeanSecondDifference <= 1.25 * before[index].MeanSecondDifference + 0.1);
					// The boards are about as narrow here as faces are that change from one kind of rays to the other: a patch of one ranges over
					// 1.5 codes with TracedHigh.
					const double most = mode.Reflections == ReflectionsQuality::TracedHigh && room.Materials[index].first == "crates" ? 1.25 : 0.5;
					if (step == 0.0f)
						CHECK(with[index].LargestBlock <= 1.25 * before[index].LargestBlock + most);
				}
			}
		}
	}

}

TEST_SUITE("GPU.SceneRenderer.TracedReflections")
{
	// Turning, walking, night, other sizes and TracedHigh with traced global illumination were judged by hand (Docs/DeveloperGuide.md,
	// "Traced reflections").
	TEST_CASE("In a lived-in room every material is as steady from frame to frame as without reflections, standing still and strafing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		LivedInRoom room(assets);
		CheckRoomIsSteady(gpu, room, { "no reflections", ReflectionsQuality::Off, GlobalIlluminationLevel::Off },
			{ { "Traced", ReflectionsQuality::Traced, GlobalIlluminationLevel::Off }, { "TracedHigh", ReflectionsQuality::TracedHigh, GlobalIlluminationLevel::Off } });
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// Beside the same frames without reflections: traced global illumination turns its rays every frame and has a grain of its own.
	TEST_CASE("In a lived-in room with global illumination every material is as steady from frame to frame as without reflections")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		LivedInRoom room(assets);
		CheckRoomIsSteady(gpu, room, { "no reflections, traced GI", ReflectionsQuality::Off, GlobalIlluminationLevel::HighTraced },
			{ { "Traced, traced GI", ReflectionsQuality::Traced, GlobalIlluminationLevel::HighTraced } });
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// A known limit: on smooth, rounded paint the reflection boils as the view moves, for the lobe's one ray in two pixels goes another way
	// wherever the surface slides on, and nothing of the texture hides it. The limits are what it does, so that it gets no worse unseen;
	// standing still it keeps the room's.
	TEST_CASE("A smoothly painted barrel is steady standing still, and moving boils no more than it is known to")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		LivedInRoom room(assets, 0.0f);
		const auto barrel = static_cast<size_t>(std::find_if(room.Materials.begin(), room.Materials.end(), [](const auto& material) { return material.first == "barrel"; }) - room.Materials.begin());
		REQUIRE(barrel < room.Materials.size());
		const SteadyMode without { "no reflections", ReflectionsQuality::Off, GlobalIlluminationLevel::Off };
		const SurfaceSteadiness still = MeasureRoom(gpu, room, without, 0.0f)[barrel];
		for (const SteadyMode& mode : { SteadyMode { "Traced", ReflectionsQuality::Traced, GlobalIlluminationLevel::Off }, SteadyMode { "TracedHigh", ReflectionsQuality::TracedHigh, GlobalIlluminationLevel::Off } })
		{
			const std::string what = mode.Name;
			CAPTURE(what);
			const SurfaceSteadiness with = MeasureRoom(gpu, room, mode, 0.0f)[barrel];
			REQUIRE(with.Pixels > 1000);
			CHECK(with.P99Range <= 1.25 * still.P99Range + 1.0);
			CHECK(with.LargestBlock <= 1.25 * still.LargestBlock + 0.5);
			CHECK(with.MeanSecondDifference <= 1.25 * still.MeanSecondDifference + 0.1);
			const SurfaceSteadiness strafing = MeasureRoom(gpu, room, mode, c_StepAside)[barrel];
			REQUIRE(strafing.Pixels > 1000);
			CHECK(strafing.P99Range <= 8.0);
			CHECK(strafing.MeanSecondDifference <= 0.75);
			CHECK(strafing.P99BlockJump <= 3.0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// One face has one way of finding its light, to its edges and however small it is: with two that find another amount, a plain glossy box
	// shows a square in its middle.
	TEST_CASE("A small plain face shows an even share of the light that the same place of a large one shows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		LivedInRoom room(assets);
		MaterialProperties gloss;
		gloss.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
		gloss.Metallic = 1.0f;
		gloss.Roughness = 0.4f;
		// Before the eye, facing the window behind it.
		const glm::vec3 center(1.4f, 1.6f, 0.2f);
		Entity panel = room.AddBox("Panel", assets.AddMaterial(gloss), center, glm::vec3(0.02f, 0.9f, 0.9f));
		const uint32_t id = static_cast<uint32_t>(panel.GetHandle()) + 1;
		const glm::uvec2 size(1280, 720);
		const SceneCamera camera = LookInto(glm::vec3(0.0f, 1.6f, 0.35f), center);
		GetPostProcess(room.Contents).ScreenSpaceReflections = true;
		SceneRenderer renderer(SteadySpecification({ "Traced", ReflectionsQuality::Traced, GlobalIlluminationLevel::Off }));
		renderer.SetViewportSize(size.x, size.y);
		const auto present = [&](float width)
		{
			panel.GetComponent<TransformComponent>().Scale = glm::vec3(0.02f, width, width);
			panel.MarkModified<TransformComponent>();
			WaitUntilReady(gpu, renderer, room.Contents, camera);
			for (int frame = 0; frame < 32; frame++)
				REQUIRE(renderer.Render(room.Contents, camera));
			REQUIRE(renderer.GetStats().TracedReflections);
			return ReadPresentedFrame(renderer, camera);
		};
		const FlickerFrame large = present(0.9f);
		struct Face
		{
			float Width;
			double Difference; // At most, on average
			double Step;
			double Block;
		};
		// As wide as makes a picture of the room, as is between, and as sends rays as a curved one does (Effects/ReflectionRays.comp). A bright
		// face loses a quarter of its codes there, and in between patches of it change: known limits, as low as they were measured.
		const std::vector<Face> faces = {
			{ 0.3f, 3.0, 8.0, 2.0 },
			{ 0.1f, 72.0, 28.0, 19.0 },
			{ 0.095f, 72.0, 28.0, 18.0 },
			{ 0.09f, 72.0, 28.0, 18.0 },
			{ 0.085f, 72.0, 28.0, 18.0 },
			{ 0.05f, 55.0, 16.0, 3.0 }
		};
		for (const Face& face : faces)
		{
			CAPTURE(face.Width);
			const FlickerFrame small = present(face.Width);
			const SurfaceSteadiness steady = RecordPresentedFrames(renderer, room.Contents, [&camera](int) { return camera; }).Measure({ id });
			std::vector<double> off(small.Value.size(), -1.0);
			double difference = 0.0;
			double light = 0.0;
			size_t pixels = 0;
			for (uint32_t y = 3; y + 3 < size.y; y++)
			{
				for (uint32_t x = 3; x + 3 < size.x; x++)
				{
					// Away from its edges, which TAA blends with what lies behind.
					const size_t pixel = static_cast<size_t>(y) * size.x + x;
					bool inside = true;
					for (const size_t beside : { pixel - 3, pixel + 3, pixel - 3 * static_cast<size_t>(size.x), pixel + 3 * static_cast<size_t>(size.x) })
						inside = inside && small.EntityIDs[beside] == id && large.EntityIDs[beside] == id;
					if (!inside)
						continue;
					off[pixel] = 255.0 + static_cast<double>(small.Value[pixel]) - large.Value[pixel];
					difference += std::abs(off[pixel] - 255.0);
					light += large.Value[pixel];
					pixels++;
				}
			}
			// How much the difference changes within four pixels: an edge that the face itself does not have.
			double step = 0.0;
			for (size_t pixel = 0; pixel < off.size(); pixel++)
			{
				if (off[pixel] < 0.0)
					continue;
				for (const size_t beside : { pixel + 4, pixel + 4 * static_cast<size_t>(size.x) })
					step = beside < off.size() && off[beside] >= 0.0 ? std::max(step, std::abs(off[pixel] - off[beside])) : step;
			}
			REQUIRE(pixels > 100);
			light /= static_cast<double>(pixels);
			difference /= static_cast<double>(pixels);
			MESSAGE(fmt::format("{} m: {} pixels of {:.0f} codes, off by {:.2f}, steps of {:.1f}, block {:.2f}, range {:.2f}", face.Width, pixels, light, difference, step, steady.LargestBlock, steady.MeanRange));
			CHECK(light > 40.0); // The window's light is on it
			CHECK(difference <= face.Difference);
			CHECK(step <= face.Step);
			CHECK(steady.LargestBlock <= face.Block);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// What holds the surfaces still for the rays reads them another way: only in frames that trace them.
	TEST_CASE("Under temporal anti-aliasing too a traced mode draws its screen-space neighbor to the bit until its rays are ready")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		LivedInRoom room(assets);
		GetPostProcess(room.Contents).ScreenSpaceReflections = true;
		SceneRenderer traced(SteadySpecification({ "Traced", ReflectionsQuality::Traced, GlobalIlluminationLevel::Off }));
		SceneRenderer spatial(SteadySpecification({ "Spatial", ReflectionsQuality::Spatial, GlobalIlluminationLevel::Off }));
		traced.SetViewportSize(c_Size.x, c_Size.y);
		spatial.SetViewportSize(c_Size.x, c_Size.y);
		const SceneCamera camera = LookInto(glm::vec3(0.3f, 1.5f, 0.4f), glm::vec3(2.0f, 0.45f, -1.7f));
		uint32_t compared = 0;
		// Side by side from the first frame, so that TAA's offsets are the same ones.
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(traced.Render(room.Contents, camera));
			REQUIRE(spatial.Render(room.Contents, camera));
			if (traced.GetStats().TracedReflections)
				return true;
			CHECK((traced.GetStats().Jitter == spatial.GetStats().Jitter));
			CHECK(TAA::ReadHDRBits(traced.GetHDRTexture()) == TAA::ReadHDRBits(spatial.GetHDRTexture()));
			compared++;
			return false;
		}));
		CHECK(compared > 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.SceneRenderer.SSR")
{
	TEST_CASE("Slits between dark boards and thin bright slats stand still in wet ground")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const float roughness : { 0.04f, 0.2f })
		{
			CAPTURE(roughness);
			WetYard yard(assets, roughness);
			for (const float step : { 0.0f, c_StepAside })
			{
				const SurfaceSteadiness without = MeasureYard(gpu, yard, { "no reflections", ReflectionsQuality::Off, GlobalIlluminationLevel::Off }, step);
				for (const SteadyMode& mode : { SteadyMode{ "Checkerboard", ReflectionsQuality::Checkerboard, GlobalIlluminationLevel::Off },
					SteadyMode{ "Spatial", ReflectionsQuality::Spatial, GlobalIlluminationLevel::Off }, SteadyMode{ "SpatialHigh", ReflectionsQuality::SpatialHigh, GlobalIlluminationLevel::Off } })
				{
					const std::string what = fmt::format("{}, {}", mode.Name, step > 0.0f ? "strafing" : "still");
					CAPTURE(what);
					const SurfaceSteadiness with = MeasureYard(gpu, yard, mode, step);
					REQUIRE(with.Pixels > 10000);
					// A reflection has edges as what it shows does, and they move with the frame's offset too. Before wave 11's fix the blocks stood 46
					// to 72 codes above, the second differences 2.4 to 7.4 and the jumps 22 to 72 (strafing 6.6 to 29).
					CHECK(with.LargestBlock <= without.LargestBlock + 18.0);
					CHECK(with.MeanSecondDifference <= without.MeanSecondDifference + 0.8);
					CHECK(with.P99BlockJump <= without.P99BlockJump + (step > 0.0f ? 5.0 : 7.0));
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
