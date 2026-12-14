// The particle renderer's costs (PerfGPU.VFX, Release and Dist, with a GPU): 100,000 sparks simulated, sorted, lit and drawn
// at 1920x1080 (the whole pipeline), lit smoke filling a 3840x2160 view, the overdraw case, the Showcase's fire pit at
// 3840x2160 (the acceptance scene's effects with their flipbooks), the editor's four textured presets at 3840x2160 (what
// every placed preset costs) and the CPU side of a view over 4,096 idle effects.
// Smoke4K and the view's culling use the fixture simulation, which fills the pool (VFX/ParticleRenderFixtures.h):
// GPU.EffectsSimulate holds its uploads of the scene's tables (about 100 KiB a frame here, where the GPU simulation stands
// in a game), GPU.Effects the compaction, sort and lighting, GPU.EffectsDraw the draw. Smoke4K is the three, as it was
// measured before the simulation had a stage of its own.

#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Perf/SceneGenerators.h"
#include "VFX/ParticleRenderFixtures.h"
#if ST_TESTS_HAVE_EDITOR
	#include "Editor/ParticleSystemEdit.h"
#endif

#include "Strata/Core/FileSystem.h"
#include "Strata/Core/FrameProfiler.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneEffect.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/VFXComponents.h"

#include <doctest/doctest.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr uint32_t c_Width4K = 3840;
	constexpr uint32_t c_Height4K = 2160;
	constexpr int c_WarmupFrames = 10;
	constexpr int c_MeasuredFrames = 60;
	// Puffs of a quarter of the view's height: about 3.5% of the image each, so about 20 layers over every pixel.
	constexpr uint32_t c_Puffs = 640;

	constexpr uint32_t c_SparkEffects = 4;
	constexpr uint32_t c_SparksPerEffect = 25'600; // 100k sparks in all, each living a second at 25,600 a second

	// Sparks as the preset throws them (PerfGPU.VFX.Sparks100k.Simulation's), drawn: stretched along their motion, additive,
	// cooling along a blackbody curve and shrinking over their life (the modules over life the draw reads per vertex).
	nlohmann::json MakeDrawnSparksContent()
	{
		const nlohmann::json modules = nlohmann::json::array({ { { "Type", "Spawn" }, { "Rate", c_SparksPerEffect } },
			{ { "Type", "Shape" }, { "Shape", "Cone" }, { "Radius", 0.1 }, { "Angle", 35 } },
			{ { "Type", "Initial" }, { "Lifetime", { { "Range", { 0.98, 1.0 } } } }, { "Speed", { { "Range", { 3, 7 } } } }, { "Size", 0.02 } },
			{ { "Type", "Forces" }, { "Gravity", 1 }, { "Drag", 0.3 } },
			{ { "Type", "Collision" }, { "Planes", { { { "Normal", { 0, 1, 0 } }, { "Height", 0 }, { "Space", "World" } } } }, { "Bounce", 0.4 },
				{ "Friction", 0.2 } },
			{ { "Type", "ColorOverLife" }, { "Color", { { "Temperature", { { "Curve", { { 0, 2400 }, { 1, 1100 } } } } } } } },
			{ { "Type", "SizeOverLife" }, { "Size", { { "Curve", { { 0, 1 }, { 1, 0.2 } } } } } } });
		const nlohmann::json renderer = { { "Mode", "Stretched" }, { "StretchSeconds", 0.02 }, { "Blend", 1.0 }, { "Emission", 4000.0 } };
		return { { "Bounds", { { "Center", { 0, 1, 0 } }, { "Extents", { 4, 2, 4 } } } },
			{ "Emitters", nlohmann::json::array({ { { "Name", "Sparks" }, { "Capacity", c_SparksPerEffect },
				{ "Simulation", { { "Duration", 1 }, { "Looping", true } } }, { "Modules", modules }, { "Renderer", renderer } } }) } };
	}

	// The Showcase sample's directory in the source tree, read only (its effect and flipbooks, never opened as a project).
	std::filesystem::path GetShowcaseAssets()
	{
		return FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Samples" / "Showcase" / "Assets";
	}

	// The median over the measured frames of a GPU stage's time, in milliseconds (0 when it ran in none).
	double MedianGPUStageMs(const char* name)
	{
		const FrameProfiler& profiler = FrameProfiler::Get();
		const FrameStageID stage = profiler.FindStage(name);
		std::vector<float> samples;
		for (uint32_t age = 0; age < std::min<uint32_t>(profiler.GetRecordedFrameCount(), c_MeasuredFrames); age++)
		{
			const FrameSample frame = profiler.GetFrame(age);
			if (frame.HasGPU && stage < frame.GPUStageMs.size())
				samples.push_back(frame.GPUStageMs[stage]);
		}
		if (samples.empty())
			return 0.0;
		std::sort(samples.begin(), samples.end());
		return samples[samples.size() / 2];
	}

}

TEST_SUITE("PerfGPU.VFX")
{
	TEST_CASE("100,000 sparks simulated, sorted, lit and drawn at 1920x1080")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE("PerfGPU.VFX.Sparks100k: not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		const AssetHandle sparks = assets.Add(CreateEffect(MakeDrawnSparksContent()), "Sparks");
		// Four fountains of sparks in a running scene: its Effects system steps them and the renderer's pass simulates them on
		// the GPU, as in a game.
		Scene scene;
		scene.GetSettings().FixedTimestep = 1.0f / 60.0f;
		for (uint32_t index = 0; index < c_SparkEffects; index++)
		{
			Entity effect = scene.CreateEntity("Sparks");
			effect.GetComponent<TransformComponent>().Translation = glm::vec3(-6.0f + 4.0f * static_cast<float>(index), 0.0f, 0.0f);
			effect.MarkModified<TransformComponent>();
			ParticleSystemComponent& component = effect.AddComponent<ParticleSystemComponent>();
			component.Effect = sparks;
			component.Seed = 100 + index;
		}
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.4f, 0.45f, 0.5f);
		scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
		scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
		REQUIRE(scene.GetSystem<EffectsSystem>());
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 14.0f), glm::vec3(0.0f, 1.2f, 0.0f), 16.0f / 9.0f);

		// A frame: the scene's step, then the view. The first second fills every pool.
		const auto measure = [&](RendererQualityPreset preset, const char* name)
		{
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(preset);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(1920, 1080);
			const auto frame = [&]
			{
				scene.OnUpdateRuntime(1.0f / 60.0f);
				REQUIRE(renderer.Render(scene, camera));
			};
			for (int warmup = 0; warmup < 70; warmup++)
				frame();
			const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, frame);
			const SceneEffectStats& effects = renderer.GetStats().Effects;
			CHECK(effects.DrawnInstances == c_SparkEffects);
			const double simulate = MedianGPUStageMs("GPU.EffectsSimulate");
			const double prepare = MedianGPUStageMs("GPU.Effects");
			const double draw = MedianGPUStageMs("GPU.EffectsDraw");
			MESSAGE("PerfGPU.VFX.Sparks100k (", name, "): ", effects.AliveParticles, " alive, ", effects.DrawnParticles,
				" drawn; GPU.EffectsSimulate ", simulate, " ms, GPU.Effects ", prepare, " ms, GPU.EffectsDraw ", draw, " ms median, GPU ",
				measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy");
			return std::pair<uint32_t, double>(effects.AliveParticles, simulate + prepare + draw);
		};
		Perf::CheckBudgetsConfirmed({ "PerfGPU.VFX.Sparks100k" }, [&]
		{
			const auto [alive, milliseconds] = measure(RendererQualityPreset::Medium, "Medium");
			// The counts come back frames late; the pools are full (a few sparks die short of their second).
			CHECK(alive >= c_SparkEffects * c_SparksPerEffect * 9 / 10);
			return Perf::MetricValues { { "PerfGPU.VFX.Sparks100k", milliseconds } };
		});
		// Low spawns half (its effects density): reported beside Medium, not budgeted.
		const auto [lowAlive, lowMilliseconds] = measure(RendererQualityPreset::Low, "Low");
		CHECK(lowAlive < c_SparkEffects * c_SparksPerEffect * 6 / 10);
		CHECK(lowMilliseconds > 0.0);
		scene.OnRuntimeStop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Lit smoke filling a 4K view: twenty layers of soft puffs under the sun and the sky")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE("PerfGPU.VFX.Smoke4K: not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		const nlohmann::json smoke = { { "Lighting", "Lit" }, { "Albedo", { 0.6, 0.6, 0.6 } }, { "Emission", 0.0 }, { "SoftDistance", 0.5 },
			{ "MaxScreenSize", 0.25 }, { "CameraFade", { 0.3, 1.0 } } };
		nlohmann::json content = MakeEffect(smoke);
		content["Emitters"][0]["Capacity"] = 1024;
		ParticleScene particles(content, glm::vec3(0.0f), false);
		AddSun(particles.SceneData, SunDirection(35.0f, 30.0f), 8.0f, true);
		particles.SceneData.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.4f, 0.45f, 0.5f);
		particles.SceneData.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
		// Puffs from 4 to 14 m ahead, spread over the view.
		std::mt19937 random(4096);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		for (uint32_t puff = 0; puff < c_Puffs; puff++)
		{
			const float depth = 4.0f + 10.0f * unit(random);
			const glm::vec3 position((unit(random) - 0.5f) * depth * 1.8f, (unit(random) - 0.5f) * depth * 1.0f, -depth);
			particles.Add(position, depth, glm::vec4(1.0f, 1.0f, 1.0f, 0.35f), glm::vec3(0.0f, 0.3f, 0.0f), 0.0f, 10.0f);
		}
		ScopedSimulation simulation(particles.Simulation);
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::Medium);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width4K, c_Height4K);
		const SceneCamera camera = LookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K));

		Perf::CheckBudgetsConfirmed({ "PerfGPU.VFX.Smoke4K" }, [&]
		{
			const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, [&]
			{
				REQUIRE(renderer.Render(particles.SceneData, camera));
			});
			const SceneEffectStats& effects = renderer.GetStats().Effects;
			CHECK(effects.DrawnInstances == 1);
			CHECK(effects.DrawnParticles == c_Puffs);
			const double compute = MedianGPUStageMs("GPU.EffectsSimulate") + MedianGPUStageMs("GPU.Effects");
			const double draw = MedianGPUStageMs("GPU.EffectsDraw");
			MESSAGE("PerfGPU.VFX.Smoke4K: GPU.EffectsSimulate + GPU.Effects ", compute, " ms, GPU.EffectsDraw ", draw, " ms median, GPU ",
				measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy");
			return Perf::MetricValues { { "PerfGPU.VFX.Smoke4K", compute + draw } };
		});
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Showcase's fire pit at 3840x2160: flames, embers and lit smoke from their flipbooks")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE("PerfGPU.VFX.ShowcaseFirePit: not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// The sample's effects as GenerateShowcaseProps.py made them, their texture handles turned into this test's.
		const std::filesystem::path sample = GetShowcaseAssets();
		std::vector<std::pair<std::string, AssetHandle>> textures;
		for (const char* name : { "Flame_mask.png", "Smoke_mask.png", "Smoke_nor_gl.png" })
			textures.push_back(AddTextureFile(assets, sample / "Generated" / "VFX" / name));
		uint32_t replaced = 0;
		const auto loadEffect = [&](const char* name)
		{
			const std::optional<std::string> text = FileSystem::ReadText(sample / "Effects" / (std::string(name) + ".stparticles"));
			REQUIRE(text);
			std::optional<nlohmann::json> document = JsonUtils::Parse(*text);
			REQUIRE(document);
			REQUIRE(document->contains("ParticleSystem"));
			nlohmann::json content = (*document)["ParticleSystem"];
			replaced += ReplaceTextureHandles(content, textures);
			return assets.Add(CreateEffect(content), name);
		};
		const AssetHandle campfire = loadEffect("Campfire");
		const AssetHandle lanternFlame = loadEffect("LanternFlame");
		CHECK(replaced == 4); // The flames' and the smoke's flipbooks, the smoke's normals and the lantern's flame

		// The fire pit as the sample holds it at dusk: the fire on a ground, its shadowed light where the flames are, a lantern
		// 4 m away, a low sun, a dim sky and the scene's step.
		Scene scene;
		scene.GetSettings().FixedTimestep = 1.0f / 60.0f;
		Entity fire = scene.CreateEntity("Campfire");
		fire.AddComponent<ParticleSystemComponent>().Effect = campfire;
		Entity lantern = scene.CreateEntity("Lantern");
		lantern.GetComponent<TransformComponent>().Translation = glm::vec3(-3.0f, 1.0f, -2.6f);
		lantern.AddComponent<ParticleSystemComponent>().Effect = lanternFlame;
		MaterialProperties groundMaterial;
		groundMaterial.BaseColor = glm::vec4(0.2f, 0.17f, 0.14f, 1.0f);
		groundMaterial.Roughness = 1.0f;
		AddMesh(scene, assets.Add(MeshFactory::CreatePlane(40.0f), "Ground"), assets.AddMaterial(groundMaterial), glm::vec3(0.0f), "Ground");
		Entity fireLight = scene.CreateEntity("Fire");
		fireLight.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 1.2f, 0.0f);
		PointLightComponent& light = fireLight.AddComponent<PointLightComponent>();
		light.Color = glm::vec3(1.0f, 0.55f, 0.25f);
		light.Intensity = 400.0f;
		light.Range = 12.0f;
		light.SourceRadius = 0.25f;
		light.CastShadows = true;
		light.ShadowFilterRadius = PointLightComponent::c_MaxShadowFilterRadius;
		AddSun(scene, SunDirection(2.0f, 16.0f), 240.0f, true);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.02f, 0.025f, 0.035f);
		scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
		scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
		REQUIRE(scene.GetSystem<EffectsSystem>());
		// The LookDev shot showcase.shot6.firepit's view of it: 4.9 m away with its 50 degree field of view, the flames and
		// the smoke above them in frame.
		const SceneCamera camera = LookAt(glm::vec3(3.5f, 1.55f, 3.0f), glm::vec3(-0.2f, 0.7f, -0.2f),
			static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K), 50.0f);
		SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
		specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::Medium);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width4K, c_Height4K);
		const auto frame = [&]
		{
			scene.OnUpdateRuntime(1.0f / 60.0f);
			REQUIRE(renderer.Render(scene, camera));
		};
		// Six seconds: the smoke's longest life, so every emitter runs as it does once the fire has burned a while (the textures
		// are uploaded by then).
		for (int warmup = 0; warmup < 360; warmup++)
			frame();

		Perf::CheckBudgetsConfirmed({ "PerfGPU.VFX.ShowcaseFirePit" }, [&]
		{
			const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, frame);
			const SceneEffectStats& effects = renderer.GetStats().Effects;
			CHECK(effects.DrawnInstances == 2);
			CHECK(effects.DrawnParticles > 0);
			const double simulate = MedianGPUStageMs("GPU.EffectsSimulate");
			const double prepare = MedianGPUStageMs("GPU.Effects");
			const double draw = MedianGPUStageMs("GPU.EffectsDraw");
			// The counts come from the renderer's lagged readbacks: they vary between runs that time the same particles.
			MESSAGE("PerfGPU.VFX.ShowcaseFirePit: ", effects.AliveParticles, " alive, ", effects.DrawnParticles, " drawn (readback); GPU.EffectsSimulate ",
				simulate, " ms, GPU.Effects ", prepare, " ms, GPU.EffectsDraw ", draw, " ms median, GPU ",
				measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy");
			return Perf::MetricValues { { "PerfGPU.VFX.ShowcaseFirePit", simulate + prepare + draw } };
		});
		scene.OnRuntimeStop();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

#if ST_TESTS_HAVE_EDITOR
	// The editor's presets (StrataEditorCore's light for Fire): builds without the editor leave this case out.
	TEST_CASE("The editor's effect presets at 3840x2160: each one 6 m away, filling the view as the look-dev's far shots do")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!Perf::MeasuresGPU())
		{
			MESSAGE("PerfGPU.VFX.Preset: not measured, the device writes no timestamps");
			return;
		}
		Perf::ScopedApplicationJobSystem jobs;
		SceneTestAssets assets;
		// The presets as the editor copies them (Presets/VFX), their flipbooks' handles turned into this test's.
		const std::filesystem::path presets = FileSystem::FromUTF8(STRATA_SOURCE_DIR) / "Presets" / "VFX";
		std::vector<std::pair<std::string, AssetHandle>> textures;
		for (const char* name : { "Flame_mask.png", "Smoke_mask.png", "Smoke_nor_gl.png" })
			textures.push_back(AddTextureFile(assets, presets / "Flipbooks" / name));
		MaterialProperties groundMaterial;
		groundMaterial.BaseColor = glm::vec4(0.3f, 0.28f, 0.25f, 1.0f);
		groundMaterial.Roughness = 1.0f;
		const AssetHandle ground = assets.Add(MeshFactory::CreatePlane(40.0f), "Ground");
		const AssetHandle groundMaterialHandle = assets.AddMaterial(groundMaterial);

		struct Preset
		{
			const char* Name;
			float TargetHeight; // Where the look-dev's far shot looks
		};
		for (const Preset preset : { Preset { "Fire", 0.7f }, Preset { "Smoke", 1.6f }, Preset { "Sparks", 0.7f }, Preset { "Dust", 0.4f } })
		{
			INFO(preset.Name);
			const std::optional<std::string> text = FileSystem::ReadText(presets / (std::string(preset.Name) + ".stparticles"));
			REQUIRE(text);
			std::optional<nlohmann::json> document = JsonUtils::Parse(*text);
			REQUIRE(document);
			nlohmann::json content = (*document)["ParticleSystem"];
			// Drawn with their flipbooks, as a project draws them (Sparks' puffs are untextured).
			CHECK((ReplaceTextureHandles(content, textures) > 0) == (std::string_view(preset.Name) != "Sparks"));
			const AssetHandle effect = assets.Add(CreateEffect(content), preset.Name);

			// The preset at noon on a ground, as placed in a new project (Fire with its light, as vfx.addPreset adds it).
			Scene scene;
			scene.GetSettings().FixedTimestep = 1.0f / 60.0f;
			scene.CreateEntity(preset.Name).AddComponent<ParticleSystemComponent>().Effect = effect;
			AddMesh(scene, ground, groundMaterialHandle, glm::vec3(0.0f), "Ground");
			if (const ParticleSystemEdit::PresetLight* light = ParticleSystemEdit::FindPresetLight(preset.Name))
			{
				Entity fireLight = scene.CreateEntity(std::string(light->Name));
				fireLight.GetComponent<TransformComponent>().Translation = light->Translation;
				fireLight.AddComponent<PointLightComponent>(light->Light);
			}
			AddSun(scene, SunDirection(40.0f, 16.0f), 120000.0f, true);
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>();
			scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
			REQUIRE(scene.GetSystem<EffectsSystem>());
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 6.0f), glm::vec3(0.0f, preset.TargetHeight, 0.0f),
				static_cast<float>(c_Width4K) / static_cast<float>(c_Height4K), 50.0f);
			SceneRendererSpecification specification = Perf::MeasuredRendererSpecification();
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::Medium);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width4K, c_Height4K);
			const auto frame = [&]
			{
				scene.OnUpdateRuntime(1.0f / 60.0f);
				REQUIRE(renderer.Render(scene, camera));
			};
			// Seven seconds: the longest life of a preset's particles, so each runs as it does once it has played a while.
			for (int warmup = 0; warmup < 420; warmup++)
				frame();

			const std::string key = fmt::format("PerfGPU.VFX.Preset.{}", preset.Name);
			Perf::CheckBudgetsConfirmed({ key }, [&]
			{
				const Perf::FrameMeasurement measurement = Perf::MeasureFrames(gpu, c_WarmupFrames, c_MeasuredFrames, frame);
				const SceneEffectStats& effects = renderer.GetStats().Effects;
				CHECK(effects.DrawnInstances == 1);
				CHECK(effects.DrawnParticles > 0);
				const double simulate = MedianGPUStageMs("GPU.EffectsSimulate");
				const double prepare = MedianGPUStageMs("GPU.Effects");
				const double draw = MedianGPUStageMs("GPU.EffectsDraw");
				MESSAGE(key, ": ", effects.AliveParticles, " alive, ", effects.DrawnParticles, " drawn (readback); GPU.EffectsSimulate ", simulate,
					" ms, GPU.Effects ", prepare, " ms, GPU.EffectsDraw ", draw, " ms median, GPU ", measurement.GPU ? measurement.GPU->MedianMs : 0.0, " ms busy");
				return Perf::MetricValues { { key, simulate + prepare + draw } };
			});
			scene.OnRuntimeStop();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
#endif

	TEST_CASE("A view's culling of 4,096 idle effects: the CPU side of a frame's particles")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// 4,096 instances 4 m apart on a 64 x 64 grid (the CPU bookkeeping case of Perf.VFX.Instances4k), seen across from
		// above one edge: about a third in view.
		Scene scene;
		ParticleWorld& world = ParticleWorld::Ensure(scene);
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeEffect(nlohmann::json::object()));
		asset->Handle = c_FixtureEffect;
		ParticleInstanceSettings settings;
		settings.Effect = c_FixtureEffect;
		for (uint32_t index = 0; index < 4096; index++)
		{
			ParticlePose pose;
			pose.Position = glm::vec3(static_cast<float>(index % 64) * 4.0f, 0.0f, static_cast<float>(index / 64) * 4.0f);
			REQUIRE(world.Create(settings, pose, true) != 0);
		}
		world.Step(1, c_FixtureStep, ResolveOnly(c_FixtureEffect, asset));
		REQUIRE(world.FindStep(1));
		REQUIRE(world.FindStep(1)->Instances.size() == 4096);
		FixtureSimulation fixture;
		ScopedSimulation simulation(fixture);

		nvrhi::IDevice* device = Renderer::GetDevice();
		ParticleRenderer renderer(SceneEffectPassContext { "Perf.Instances4k", device });
		const SceneCamera camera = LookAt(glm::vec3(128.0f, 30.0f, -40.0f), glm::vec3(128.0f, 0.0f, 128.0f), 16.0f / 9.0f);
		glm::mat4 view = camera.View;
		view[3] = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // Camera-relative: the view only rotates
		std::vector<VisibleTextureUse> textures;
		nvrhi::CommandListHandle commandList = device->createCommandList();
		SceneEffectFrame frame;
		frame.EffectScene = &scene;
		frame.DeviceFrame = 1;
		frame.ViewportSize = glm::uvec2(1920, 1080);
		frame.CameraPosition = camera.Position;
		frame.CameraForward = glm::normalize(glm::vec3(0.0f, -30.0f, 168.0f));
		frame.Near = camera.Near;
		frame.Far = camera.Far;
		frame.View = view;
		frame.Projection = camera.Projection;
		frame.ViewProjection = camera.Projection * view;
		frame.UnjitteredViewProjection = frame.ViewProjection;
		frame.StepAlpha = 1.0f;
		frame.EffectsDensity = 1.0f;
		frame.VisibleTextures = &textures;
		frame.CommandList = commandList;

		commandList->open();
		Perf::CheckBudgetConfirmed("PerfGPU.VFX.Instances4k.View", [&]
		{
			const Perf::Measurement prepare = Perf::Measure("Instances4k (one view's culling)", 10, 120, [&]
			{
				textures.clear();
				REQUIRE(renderer.Prepare(frame));
			});
			SceneEffectStats stats;
			renderer.ContributeStats(stats);
			CHECK(stats.Instances == 4096);
			CHECK(stats.DrawnInstances > 512);
			CHECK(stats.DrawnInstances < 4096);
			MESSAGE("PerfGPU.VFX.Instances4k.View: ", stats.DrawnInstances, " of 4096 drawn, ", prepare.MedianMs, " ms median");
			return prepare.MedianMs;
		});
		commandList->close();
		device->executeCommandList(commandList);
		device->waitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
