#include <doctest/doctest.h>

#include "Renderer/FlickerMetrics.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"

#include "Strata/Math/Math.h"
#include "Strata/Renderer/MeshFactory.h"

#include <spdlog/fmt/fmt.h>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// Reflections in motion, on rays and on the screen's own picture, as they are presented: frames in a row with temporal anti-aliasing running,
// never a settled picture, which is the mean of a cycle of its offsets and so shows nothing of what jumps between them.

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

	// A wet street by night between two rows of posts with bulbs of 30 cm, and walls behind them. The nearest bulbs' mirror images lie below the
	// view: their light reaches the ground before the eye only by the lobe's own rays (Effects/ReflectionFill.comp).
	struct StreetOfLamps
	{
		Scene Contents;
		std::vector<uint32_t> Beside; // The ground before the nearest lamps
		std::vector<uint32_t> Ahead;  // And the rest, with the lamps' streaks

		explicit StreetOfLamps(SceneTestAssets& assets, float roughness = 0.3f)
		{
			for (const AssetHandle builtin : { BuiltinAssets::CubeMesh, BuiltinAssets::SphereMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(builtin));
			PostProcessComponent& post = AddTemporalPostProcess(Contents, TemporalAntiAliasingPreset::Sharp);
			post.Tonemapper = TonemapOperator::Filmic;
			post.Exposure = -2.5f;
			SkyLightComponent& sky = Contents.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(0.02f, 0.025f, 0.04f), glm::vec3(0.01f)), "Night");

			MaterialProperties wet;
			wet.BaseColor = glm::vec4(0.08f, 0.08f, 0.09f, 1.0f);
			wet.Roughness = roughness;
			const AssetHandle ground = assets.AddMaterial(wet);
			Beside.push_back(AddBox(ground, glm::vec3(0.0f, -0.05f, 22.0f), glm::vec3(80.0f, 0.1f, 30.0f)));
			Ahead.push_back(AddBox(ground, glm::vec3(0.0f, -0.05f, -23.0f), glm::vec3(80.0f, 0.1f, 60.0f)));
			MaterialProperties brick;
			brick.BaseColor = glm::vec4(0.35f, 0.22f, 0.16f, 1.0f);
			brick.Roughness = 0.8f;
			MaterialProperties paint;
			paint.BaseColor = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
			paint.Roughness = 0.6f;
			MaterialProperties glow;
			glow.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			glow.EmissiveColor = glm::vec3(1.0f, 0.75f, 0.45f);
			glow.EmissiveIntensity = 2500.0f;
			const AssetHandle wall = assets.AddMaterial(brick);
			const AssetHandle post0 = assets.AddMaterial(paint);
			const AssetHandle bulb = assets.AddMaterial(glow);
			for (const float side : { -1.0f, 1.0f })
			{
				AddBox(wall, glm::vec3(9.0f * side, 4.0f, -10.0f), glm::vec3(1.0f, 8.0f, 50.0f));
				for (int row = 0; row < 6; row++)
				{
					const glm::vec3 foot(4.5f * side, 0.0f, 6.0f - 7.0f * static_cast<float>(row));
					AddBox(post0, foot + glm::vec3(0.0f, 1.9f, 0.0f), glm::vec3(0.12f, 3.8f, 0.12f));
					AddMesh(Contents, BuiltinAssets::SphereMesh, bulb, foot + glm::vec3(0.0f, 4.0f, 0.0f), "Bulb").GetComponent<TransformComponent>().Scale = glm::vec3(0.3f);
					Entity lamp = Contents.CreateEntity("Lamp");
					lamp.GetComponent<TransformComponent>().Translation = foot + glm::vec3(0.0f, 3.75f, 0.0f);
					PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
					light.Intensity = 180.0f;
					light.Range = 18.0f;
					light.Color = glm::vec3(1.0f, 0.75f, 0.45f);
				}
			}
		}

	private:
		uint32_t AddBox(AssetHandle material, const glm::vec3& center, const glm::vec3& size)
		{
			Entity box = AddMesh(Contents, BuiltinAssets::CubeMesh, material, center, "Box");
			box.GetComponent<TransformComponent>().Scale = size;
			return static_cast<uint32_t>(box.GetHandle()) + 1;
		}
	};

	// How a yard's boards and slats lie, and what its ground is.
	struct YardKind
	{
		const char* Name;
		bool Upright;    // The slits and slats stand, else they lie level
		bool Bumpy;      // The ground's bumps and roughness (0.3 to 0.45) come from maps, else it is even
		float Roughness; // An even ground's
	};

	// Wet ground before what screen-space rays find in some frames and miss in others: a fence of dark boards with the bright sky in the slits
	// between them, and thin bright slats before a dark wall, each no wider than a pixel or two.
	struct WetYard
	{
		Scene Contents;
		std::vector<uint32_t> Ground;

		WetYard(SceneTestAssets& assets, const YardKind& kind)
		{
			for (const AssetHandle builtin : { BuiltinAssets::CubeMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(builtin));
			PostProcessComponent& post = AddTemporalPostProcess(Contents, TemporalAntiAliasingPreset::Sharp);
			post.Tonemapper = TonemapOperator::Filmic;
			Contents.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap =
				assets.Add(CreateEnvironmentTexture(glm::vec3(2.5f, 2.6f, 2.8f), glm::vec3(0.3f)), "Sky");

			MaterialProperties water;
			water.BaseColor = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
			water.Roughness = kind.Roughness;
			if (kind.Bumpy)
			{
				AddRelief(assets, water, Relief(3.0f, 40.0f, 24), 0.25f, 0.3f, 0.45f, 0.0f);
				water.UVTiling = glm::vec2(0.5f);
				water.UVProjection = MaterialUVProjection::BoxObject;
			}
			Ground.push_back(static_cast<uint32_t>(AddBox("Ground", assets.AddMaterial(water), glm::vec3(0.0f, -0.5f, -20.0f), glm::vec3(60.0f, 1.0f, 60.0f)).GetHandle()) + 1);

			const AssetHandle board = assets.AddMaterial(UnlitColor({ 0.03f, 0.025f, 0.02f, 1.0f }));
			const AssetHandle slat = assets.AddMaterial(UnlitColor({ 3.0f, 2.7f, 2.2f, 1.0f }));
			AddBox("Wall", assets.AddMaterial(UnlitColor({ 0.02f, 0.02f, 0.02f, 1.0f })), glm::vec3(3.0f, 1.3f, -8.3f), glm::vec3(5.6f, 2.6f, 0.1f));
			if (kind.Upright)
			{
				for (int column = 0; column < 28; column++)
					AddBox("Board", board, glm::vec3(-0.3f - 0.2f * static_cast<float>(column), 1.2f, -8.0f), glm::vec3(0.185f, 2.4f, 0.04f));
				for (int column = 0; column < 16; column++)
					AddBox("Slat", slat, glm::vec3(0.7f + 0.3f * static_cast<float>(column), 1.2f, -8.0f), glm::vec3(0.015f, 2.2f, 0.03f));
				return;
			}
			for (int row = 0; row < 12; row++)
				AddBox("Board", board, glm::vec3(-3.0f, 0.13f + 0.2f * static_cast<float>(row), -8.0f), glm::vec3(5.6f, 0.185f, 0.04f));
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

	// Wet, polished metal ground before a dark wall, for what a case puts there.
	struct DarkYard
	{
		Scene Contents;
		std::vector<uint32_t> Ground;

		DarkYard(SceneTestAssets& assets, float roughness, float wall)
		{
			for (const AssetHandle builtin : { BuiltinAssets::CubeMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(builtin));
			PostProcessComponent& post = AddTemporalPostProcess(Contents, TemporalAntiAliasingPreset::Sharp);
			post.Tonemapper = TonemapOperator::Filmic;
			post.ScreenSpaceReflections = true;
			Contents.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(0.1f), glm::vec3(0.1f)), "Sky");
			MaterialProperties metal;
			metal.BaseColor = glm::vec4(0.9f, 0.9f, 0.9f, 1.0f);
			metal.Metallic = 1.0f;
			metal.Roughness = roughness;
			Ground.push_back(static_cast<uint32_t>(AddBox("Ground", assets.AddMaterial(metal), glm::vec3(0.0f, -0.5f, -20.0f), glm::vec3(60.0f, 1.0f, 60.0f)).GetHandle()) + 1);
			AddBox("Wall", assets.AddMaterial(UnlitColor({ 0.02f, 0.02f, 0.02f, 1.0f })), glm::vec3(0.0f, 3.0f, wall), glm::vec3(30.0f, 6.0f, 0.1f));
		}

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
	template<typename Yard>
	SurfaceSteadiness MeasureYard(GPUContext& gpu, Yard& yard, const char* kind, const SteadyMode& mode, float step)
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
		MESSAGE(fmt::format("{}, {} {}: {} pixels, range {:.2f}, p99 {:.1f}, block {:.1f}, second difference {:.2f}, block jump {:.2f}", kind, mode.Name, step > 0.0f ? "strafing" : "still",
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

	// A lamp whose mirror image lies beside the view is met by a few of the lobe's rays, now by one and now by none: what each brought stood on the
	// ground as a round glow of its own, that came whole in one frame and went in another.
	TEST_CASE("On a wet street the light of lamps beside the view does not come and go as the view moves")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		StreetOfLamps street(assets);
		const glm::uvec2 size(1280, 720);
		const auto measure = [&](const SteadyMode& mode, const glm::vec3& step)
		{
			GetPostProcess(street.Contents).ScreenSpaceReflections = mode.Reflections != ReflectionsQuality::Off;
			SceneRenderer renderer(SteadySpecification(mode));
			renderer.SetViewportSize(size.x, size.y);
			const auto lookFrom = [&](int frame)
			{
				const glm::vec3 eye = glm::vec3(0.6f, 1.65f, 12.0f) + step * static_cast<float>(frame);
				return LookAt(eye, eye + glm::vec3(-1.0f, -0.45f, -18.0f), static_cast<float>(size.x) / static_cast<float>(size.y), 60.0f);
			};
			WaitUntilReady(gpu, renderer, street.Contents, lookFrom(-32));
			REQUIRE(renderer.GetStats().TracedReflections == (mode.Reflections >= ReflectionsQuality::Traced));
			const PresentedFrames frames = RecordPresentedFrames(renderer, street.Contents, lookFrom);
			const std::vector<SurfaceSteadiness> grounds = { frames.Measure(street.Beside), frames.Measure(street.Ahead) };
			for (const SurfaceSteadiness& steady : grounds)
				MESSAGE(fmt::format("{} {} {}: {} pixels, range {:.2f}, p99 {:.1f}, block {:.1f}, second difference {:.2f}, block jump {:.2f}", mode.Name,
					step == glm::vec3(0.0f) ? "still" : step.x != 0.0f ? "strafing" : "walking", &steady == grounds.data() ? "beside" : "ahead", steady.Pixels, steady.MeanRange, steady.P99Range, steady.LargestBlock,
					steady.MeanSecondDifference, steady.P99BlockJump));
			return grounds;
		};
		for (const glm::vec3& step : { glm::vec3(0.0f), glm::vec3(c_StepAside, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -c_StepAside) })
		{
			CAPTURE(step.x);
			CAPTURE(step.z);
			const std::vector<SurfaceSteadiness> spatial = measure({ "SpatialHigh", ReflectionsQuality::SpatialHigh, GlobalIlluminationLevel::Off }, step);
			const std::vector<SurfaceSteadiness> traced = measure({ "Traced", ReflectionsQuality::Traced, GlobalIlluminationLevel::Off }, step);
			for (size_t ground = 0; ground < traced.size(); ground++)
			{
				CAPTURE(ground);
				REQUIRE(traced[ground].Pixels > 100'000);
				CHECK(traced[ground].P99BlockJump <= 1.25 * spatial[ground].P99BlockJump + 0.25);
				CHECK(traced[ground].MeanSecondDifference <= 1.25 * spatial[ground].MeanSecondDifference + 0.02);
				// Standing still, no patch changes with temporal anti-aliasing's offset: at the far posts' feet the ends of the lamps' streaks did,
				// by 15 codes, where what was near was looked up in the picture, now the post and now the lamp.
				if (step == glm::vec3(0.0f))
					CHECK(traced[ground].LargestBlock <= 2.0);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// The same street where the reflections go other ways: on wetter ground, whose rays are the mirror's, in a view without perspective, and in one
	// of so many rows that the picture has a ray in two pixels and the lobes' places are fewer.
	TEST_CASE("The ends of lamps' streaks in a wet street stand still on smoother ground, without perspective and in a high view")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		struct Look
		{
			const char* Name;
			glm::uvec2 Size;
			float Roughness;
			float Height; // In meters, without perspective
			double LargestBlock;
		};
		const std::vector<Look> looks = {
			{ "smoother ground", glm::uvec2(1920, 1080), 0.2f, 0.0f, 5.5 }, // On its narrower streaks a little is left: before, 23
			{ "without perspective", glm::uvec2(1280, 720), 0.3f, 12.0f, 4.0 },
			{ "a high view", glm::uvec2(960, 1600), 0.3f, 0.0f, 4.5 }
		};
		for (const Look& look : looks)
		{
			const std::string what = look.Name;
			CAPTURE(what);
			SceneTestAssets assets;
			StreetOfLamps street(assets, look.Roughness);
			const SteadyMode mode { "Traced", ReflectionsQuality::Traced, GlobalIlluminationLevel::Off };
			GetPostProcess(street.Contents).ScreenSpaceReflections = true;
			SceneRenderer renderer(SteadySpecification(mode));
			renderer.SetViewportSize(look.Size.x, look.Size.y);
			const float aspect = static_cast<float>(look.Size.x) / static_cast<float>(look.Size.y);
			const glm::vec3 eye = look.Height > 0.0f ? glm::vec3(0.6f, 8.0f, 6.0f) : glm::vec3(0.6f, 1.65f, 12.0f);
			SceneCamera camera = LookAt(eye, eye + glm::vec3(-1.0f, look.Height > 0.0f ? -7.0f : -0.45f, -18.0f), aspect, 60.0f);
			if (look.Height > 0.0f)
			{
				camera.Projection = Math::OrthographicReverseZ(-0.5f * look.Height * aspect, 0.5f * look.Height * aspect, -0.5f * look.Height, 0.5f * look.Height, 0.1f, 100.0f);
				camera.Orthographic = true;
				camera.VerticalFOV = look.Height;
			}
			WaitUntilReady(gpu, renderer, street.Contents, camera);
			REQUIRE(renderer.GetStats().TracedReflections);
			const SurfaceSteadiness steady = RecordPresentedFrames(renderer, street.Contents, [&camera](int) { return camera; }).Measure(street.Ahead);
			MESSAGE(fmt::format("{}: {} pixels, range {:.2f}, p99 {:.1f}, block {:.2f}, second difference {:.3f}, block jump {:.2f}", look.Name, steady.Pixels, steady.MeanRange, steady.P99Range,
				steady.LargestBlock, steady.MeanSecondDifference, steady.P99BlockJump));
			REQUIRE(steady.Pixels > 100'000);
			CHECK(steady.LargestBlock <= look.LargestBlock);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// Waves turn what a mirror shows of them at every pixel: a ray that met a slope finer than its pixel would sparkle as the view moves.
	TEST_CASE("Rippling water in a mirror is as steady as the water itself, near and far")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		for (const float waves : { 2.0f, 0.4f })
		{
			CAPTURE(waves);
			SceneTestAssets assets;
			Scene scene;
			for (const AssetHandle builtin : { BuiltinAssets::CubeMesh, BuiltinAssets::PlaneMesh, BuiltinAssets::DefaultMaterial })
				REQUIRE(assets.Manager->LoadAssetSync(builtin));
			PostProcessComponent& post = AddTemporalPostProcess(scene, TemporalAntiAliasingPreset::Sharp);
			post.Tonemapper = TonemapOperator::Filmic;
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = assets.Add(CreateEnvironmentTexture(glm::vec3(2.0f), glm::vec3(0.1f)), "Gradient");
			MaterialProperties water;
			water.BaseColor = glm::vec4(0.02f, 0.04f, 0.05f, 1.0f);
			water.Roughness = 0.05f;
			water.Ripples = 0.4f;
			water.RippleSize = waves;
			Entity pond = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(water), glm::vec3(0.0f), "Water");
			pond.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f);
			MaterialProperties silver;
			silver.BaseColor = glm::vec4(0.95f, 0.95f, 0.95f, 1.0f);
			silver.Metallic = 1.0f;
			silver.Roughness = 0.03f;
			Entity mirror = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(silver), glm::vec3(0.0f, 2.2f, -4.0f), "Mirror");
			mirror.GetComponent<TransformComponent>().Scale = glm::vec3(7.0f, 4.0f, 0.2f);
			for (const float step : { 0.0f, c_StepAside })
			{
				CAPTURE(step);
				std::vector<SurfaceSteadiness> measured; // The mirror and the water, of each mode
				for (const SteadyMode& mode : { SteadyMode { "SpatialHigh", ReflectionsQuality::SpatialHigh, GlobalIlluminationLevel::Off },
						 SteadyMode { "Traced", ReflectionsQuality::Traced, GlobalIlluminationLevel::Off } })
				{
					GetPostProcess(scene).ScreenSpaceReflections = mode.Reflections != ReflectionsQuality::Off;
					SceneRenderer renderer(SteadySpecification(mode));
					renderer.SetViewportSize(c_Size.x, c_Size.y);
					const auto lookFrom = [&](int frame)
					{
						const glm::vec3 eye(step * static_cast<float>(frame), 2.6f, 4.0f);
						return LookInto(eye, eye + glm::vec3(0.0f, -1.4f, -8.0f));
					};
					WaitUntilReady(gpu, renderer, scene, lookFrom(-32));
					const PresentedFrames frames = RecordPresentedFrames(renderer, scene, lookFrom);
					for (const Entity& surface : { mirror, pond })
					{
						const SurfaceSteadiness steady = frames.Measure({ static_cast<uint32_t>(surface.GetHandle()) + 1 });
						MESSAGE(fmt::format("waves {} m, {}, {}, {}: {} pixels, range {:.2f}, p99 {:.1f}, block {:.1f}, second difference {:.2f}, block jump {:.2f}", waves, mode.Name,
							step > 0.0f ? "strafing" : "still", surface == mirror ? "mirror" : "water", steady.Pixels, steady.MeanRange, steady.P99Range, steady.LargestBlock,
							steady.MeanSecondDifference, steady.P99BlockJump));
						measured.push_back(steady);
					}
				}
				const SurfaceSteadiness& spatial = measured[0];
				const SurfaceSteadiness& mirrored = measured[2];
				const SurfaceSteadiness& direct = measured[3];
				REQUIRE(mirrored.Pixels > 30'000);
				CHECK(mirrored.MeanRange <= direct.MeanRange);
				CHECK(mirrored.MeanSecondDifference <= direct.MeanSecondDifference);
				CHECK(mirrored.P99BlockJump <= 0.5 * spatial.P99BlockJump); // Whose rays lose the water at the edge of the screen
			}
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
		// As wide as makes a picture of the room, as sends both kinds of rays, and as sends rays as a curved one does (Effects/ReflectionRays.comp).
		// A bright face loses a quarter of its codes there, and where most of its pixels still show the lobe's light patches of it change: known
		// limits, a little above what was measured.
		const std::vector<Face> faces = {
			{ 0.3f, 3.0, 8.0, 2.0 },
			{ 0.1f, 4.0, 5.0, 5.0 },
			{ 0.095f, 6.0, 5.0, 6.0 },
			{ 0.09f, 20.0, 7.0, 8.5 },
			{ 0.085f, 36.0, 8.0, 18.0 },
			{ 0.05f, 53.0, 16.0, 3.0 }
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
		// How far each kind of ground may be above the same without reflections, per mode.
		struct Limits
		{
			double Block[3]; // Standing still: the worst block
			double SecondDifference[2]; // Still, strafing
			double Jump[2];
		};
		const std::pair<YardKind, Limits> yards[] = {
			{ { "level, roughness 0.04", false, false, 0.04f }, { { 11.0, 8.0, 8.0 }, { 0.5, 0.85 }, { 6.0, 4.3 } } },
			{ { "level, roughness 0.2", false, false, 0.2f }, { { 15.0, 11.5, 13.0 }, { 0.8, 0.8 }, { 7.0, 5.0 } } },
			{ { "upright, roughness 0.04", true, false, 0.04f }, { { 25.0, 8.0, 8.0 }, { 0.3, 1.7 }, { 5.2, 4.8 } } },
			{ { "level, bumpy", false, true, 1.0f }, { { 6.0, 3.3, 3.0 }, { 0.1, 0.25 }, { 0.5, 2.3 } } }
		};
		for (const auto& [kind, limits] : yards)
		{
			CAPTURE(kind.Name);
			WetYard yard(assets, kind);
			for (const float step : { 0.0f, c_StepAside })
			{
				const size_t moving = step > 0.0f ? 1 : 0;
				const SurfaceSteadiness without = MeasureYard(gpu, yard, kind.Name, { "no reflections", ReflectionsQuality::Off, GlobalIlluminationLevel::Off }, step);
				const SteadyMode modes[] = { { "Checkerboard", ReflectionsQuality::Checkerboard, GlobalIlluminationLevel::Off }, { "Spatial", ReflectionsQuality::Spatial, GlobalIlluminationLevel::Off },
					{ "SpatialHigh", ReflectionsQuality::SpatialHigh, GlobalIlluminationLevel::Off } };
				for (size_t index = 0; index < std::size(modes); index++)
				{
					const std::string what = fmt::format("{}, {}", modes[index].Name, step > 0.0f ? "strafing" : "still");
					CAPTURE(what);
					const SurfaceSteadiness with = MeasureYard(gpu, yard, kind.Name, modes[index], step);
					REQUIRE(with.Pixels > 10000);
					// A reflection has edges as what it shows does, and they move with the frame's offset too: a quarter or so above what they do
					// now. Rays that meet the depth as it is drawn put the blocks 33 to 79 codes above over the even level ground, 13 to 34 over
					// the upright slits and 9 to 11 over the bumps.
					if (step == 0.0f)
						CHECK(with.LargestBlock <= without.LargestBlock + limits.Block[index]);
					CHECK(with.MeanSecondDifference <= without.MeanSecondDifference + limits.SecondDifference[moving]);
					CHECK(with.P99BlockJump <= without.P99BlockJump + limits.Jump[moving]);
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A thin post far before the wall behind it stays in wet ground")
	{
		// The depth that rays meet is without slats that lie before one surface. A post that stands free is as narrow, but its image lies elsewhere
		// than what is behind it.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		DarkYard yard(assets, 0.04f, -14.0f);
		yard.AddBox("Post", assets.AddMaterial(UnlitColor({ 0.8f, 0.8f, 0.8f, 1.0f })), glm::vec3(0.0f, 0.8f, -5.0f), glm::vec3(0.02f, 1.6f, 0.02f)); // A pixel and a fifth
		const SceneCamera camera = LookInto(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.1f, -5.0f));
		for (const SteadyMode& mode : { SteadyMode{ "Checkerboard", ReflectionsQuality::Checkerboard, GlobalIlluminationLevel::Off }, SteadyMode{ "Spatial", ReflectionsQuality::Spatial, GlobalIlluminationLevel::Off } })
		{
			CAPTURE(mode.Name);
			SceneRenderer renderer(SteadySpecification(mode));
			renderer.SetViewportSize(c_Size.x, c_Size.y);
			WaitUntilReady(gpu, renderer, yard.Contents, camera);
			for (int frame = 0; frame < 32; frame++)
				REQUIRE(renderer.Render(yard.Contents, camera));
			REQUIRE(renderer.GetStats().ScreenSpaceReflections);
			const FlickerFrame picture = ReadPresentedFrame(renderer, camera);
			// The light across the post, at the height where the wall is behind it, or across its image: what a row's luma there is beyond that beside it.
			const auto lightAcross = [&](float height)
			{
				const glm::vec4 clip = camera.Projection * camera.View * glm::vec4(0.0f, height, -5.0f, 1.0f);
				const size_t row = static_cast<size_t>((0.5f - 0.5f * clip.y / clip.w) * static_cast<float>(c_Size.y)) * c_Size.x;
				const double beside = 0.5 * (picture.Value[row + c_Size.x / 2 - 8] + picture.Value[row + c_Size.x / 2 + 8]);
				double light = 0.0;
				for (size_t x = c_Size.x / 2 - 5; x <= c_Size.x / 2 + 5; x++)
					light += picture.Value[row + x] - beside;
				return light;
			};
			const double shown = lightAcross(1.1f);
			const double reflected = lightAcross(-1.1f);
			MESSAGE(fmt::format("{}: the post {:.0f} codes, its reflection {:.0f}", mode.Name, shown, reflected));
			REQUIRE(shown > 50.0);
			CHECK(reflected > 0.35 * shown); // Nothing is left of it where whatever is narrow lies on what is behind it
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Sparks a pixel wide light no squares in wet ground")
	{
		// A ray meets such a spark in some of the offsets' frames only, and the resolve would spread its light over its neighborhood.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		DarkYard yard(assets, 0.2f, -14.0f);
		const AssetHandle spark = assets.AddMaterial(UnlitColor({ 20.0f, 19.0f, 17.0f, 1.0f }));
		for (int index = 0; index < 48; index++)
			yard.AddBox("Spark", spark, glm::vec3(-4.8f + 0.21f * static_cast<float>(index), 0.37f + 0.083f * static_cast<float>(index * 7 % 24), -8.2f), glm::vec3(0.03f));
		const SurfaceSteadiness without = MeasureYard(gpu, yard, "sparks", { "no reflections", ReflectionsQuality::Off, GlobalIlluminationLevel::Off }, 0.0f);
		for (const SteadyMode& mode : { SteadyMode{ "Checkerboard", ReflectionsQuality::Checkerboard, GlobalIlluminationLevel::Off }, SteadyMode{ "Spatial", ReflectionsQuality::Spatial, GlobalIlluminationLevel::Off } })
		{
			CAPTURE(mode.Name);
			const SurfaceSteadiness with = MeasureYard(gpu, yard, "sparks", mode, 0.0f);
			CHECK(with.LargestBlock <= without.LargestBlock + 10.0); // 44 at Checkerboard with nothing held back
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
