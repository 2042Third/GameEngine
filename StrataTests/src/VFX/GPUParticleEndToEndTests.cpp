#include <doctest/doctest.h>

#if ST_TESTS_HAVE_EDITOR
	#include "Editor/EditorContext.h"
	#include "Editor/ParticleSystemEdit.h"
	#include "Editor/VFXPreview.h"
#endif
#include "Asset/AssetTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "VFX/ParticleFixtures.h"
#include "VFX/ParticleRenderFixtures.h"
#include "Strata/Renderer/BufferReadback.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneWorkBudget.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleRenderer.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// The particles end to end: the scene's Effects system (or the editor's preview) steps its world, every renderer's particle
// pass simulates it on the GPU through the world's ParticleSceneGPU and draws it. The simulation's and the renderer's own
// suites (GPU.VFX.Simulation, GPU.VFX.Render) check each half against the CPU twin and a filled pool.

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr uint32_t c_Size = 64;
	// A step of an exact binary fraction: frames of one step and of four add up to the same accumulator, so the step alpha (and
	// with it the drawn image) of both groupings is the same.
	constexpr float c_Step = 1.0f / 64.0f;

	// An additive, unlit effect of `rate` particles a second, lasting `lifetime`, that stay where they spawn (no speed), in
	// `space`; drawn as 0.25 m quads of 100 nits.
	nlohmann::json MakeGlowContent(float rate, float lifetime, const std::string& space = "World")
	{
		nlohmann::json modules = nlohmann::json::array();
		modules.push_back({ { "Type", "Spawn" }, { "Rate", rate } });
		nlohmann::json content = MakeEffect({ { "Blend", 1.0 } }, modules, space);
		content["Emitters"][0]["Capacity"] = 1024;
		content["Emitters"][0]["Modules"].back() = { { "Type", "Initial" }, { "Lifetime", lifetime }, { "Speed", 0.0 }, { "Size", 0.25 } };
		return content;
	}

	// A scene with one entity playing an effect, run in Simulate (the Effects system runs, scripts do not) unless `mode` says
	// Play; `prepare` changes the scene before it starts (lights, post-processing, scripts). Its effect goes into `assets`, or
	// into an asset manager of its own made active (one active manager at a time: scenes that run together share one).
	struct RunningEffect
	{
		std::optional<SceneTestAssets> OwnAssets;
		Scene SceneData;
		Entity Effect;
		AssetHandle Handle = UUID::Null();

		explicit RunningEffect(const nlohmann::json& content, const glm::vec3& position = glm::vec3(0.0f),
			const std::function<void(RunningEffect&)>& prepare = {}, SceneRuntimeMode mode = SceneRuntimeMode::Simulate, SceneTestAssets* assets = nullptr)
		{
			if (!assets)
				assets = &OwnAssets.emplace();
			SceneData.GetSettings().FixedTimestep = c_Step;
			SceneData.GetSettings().MaxFixedStepsPerFrame = 8;
			Handle = assets->Add(CreateEffect(content), "Glow");
			Effect = SceneData.CreateEntity("Glow");
			Effect.GetComponent<TransformComponent>().Translation = position;
			Effect.MarkModified<TransformComponent>();
			// A seed of its own: 0 would take one from the entity's random UUID, and two runs would spawn differently.
			ParticleSystemComponent& component = Effect.AddComponent<ParticleSystemComponent>();
			component.Effect = Handle;
			component.Seed = 1234;
			if (prepare)
				prepare(*this);
			else
				AddNeutralPostProcess(SceneData);
			SceneData.OnRuntimeStart(mode);
			REQUIRE(SceneData.GetSystem<EffectsSystem>());
		}

		~RunningEffect() { SceneData.OnRuntimeStop(); }

		ParticleWorld& World() { return SceneData.GetSystem<EffectsSystem>()->GetWorld(); }

		void MoveTo(const glm::vec3& position)
		{
			Effect.GetComponent<TransformComponent>().Translation = position;
			Effect.MarkModified<TransformComponent>();
			SceneData.BreakInterpolation(Effect);
		}
	};

	Scope<SceneRenderer> MakeRenderer(uint32_t size = c_Size, const SceneRendererSpecification& specification = ExactSpecification())
	{
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(specification);
		renderer->SetViewportSize(size, size);
		return renderer;
	}

	// The bytes of the scene's GPU particle pool (its ParticleSceneGPU, which the scene's renderers share).
	std::vector<uint8_t> ReadPool(const ParticleWorld& world)
	{
		const Ref<ParticleSceneGPU> sceneGPU = ParticleSceneGPU::Acquire(Renderer::GetDevice(), world);
		REQUIRE(sceneGPU);
		const ParticleGPU::ParticleSceneBuffers buffers = sceneGPU->GetBuffers();
		REQUIRE(buffers.Particles);
		REQUIRE(buffers.PoolCapacity > 0);
		const uint64_t bytes = uint64_t(buffers.PoolCapacity) * sizeof(ParticleGPU::GPUParticle);
		nvrhi::IDevice* device = Renderer::GetDevice();
		device->waitForIdle();
		BufferReadback readback(device, bytes, "Tests.PoolReadback");
		REQUIRE(readback.IsValid());
		nvrhi::CommandListHandle commandList = device->createCommandList();
		commandList->open();
		readback.Record(commandList, buffers.Particles, 0, bytes);
		commandList->close();
		device->executeCommandList(commandList);
		readback.Submit();
		readback.Wait();
		std::vector<uint8_t> pool(bytes);
		REQUIRE(readback.Read(pool.data(), pool.size()));
		return pool;
	}

	ReadbackImage ReadHDR(SceneRenderer& renderer)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		return image;
	}

	float Luminance(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		const size_t offset = (static_cast<size_t>(y) * image.Width + x) * 4 * sizeof(uint16_t);
		uint16_t halves[4] = {};
		std::memcpy(halves, image.Pixels.data() + offset, sizeof(halves));
		return glm::unpackHalf1x16(halves[0]) + glm::unpackHalf1x16(halves[1]) + glm::unpackHalf1x16(halves[2]);
	}

	// The light in the image's columns [first, last).
	float ColumnsLight(const ReadbackImage& image, uint32_t first, uint32_t last)
	{
		float sum = 0.0f;
		for (uint32_t y = 0; y < image.Height; y++)
		{
			for (uint32_t x = first; x < last; x++)
				sum += Luminance(image, x, y);
		}
		return sum;
	}

	// The particle counts of the renderer's frames, once the GPU's count came back (frames late), rendering until at least
	// `minimumDrawn` particles were drawn, by the clock.
	SceneEffectStats RenderUntilDrawn(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, uint32_t minimumDrawn)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		SceneEffectStats stats;
		do
		{
			REQUIRE(renderer.Render(scene, camera));
			Renderer::GetDevice()->waitForIdle();
			stats = renderer.GetStats().Effects;
		} while (stats.DrawnParticles < minimumDrawn && std::chrono::steady_clock::now() < deadline);
		return stats;
	}

	// The alive count once it no longer changes (no steps run meanwhile; the GPU's count comes back frames late), by the clock.
	uint32_t RenderUntilAliveSettled(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		uint32_t alive = 0;
		int same = 0;
		while (same < 4 && std::chrono::steady_clock::now() < deadline)
		{
			REQUIRE(renderer.Render(scene, camera));
			Renderer::GetDevice()->waitForIdle();
			const uint32_t now = renderer.GetStats().Effects.AliveParticles;
			same = now == alive && now > 0 ? same + 1 : 0;
			alive = now;
		}
		CHECK(same >= 4);
		return alive;
	}

#if ST_TESTS_HAVE_EDITOR
	glm::vec3 ReadPixel(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		const size_t offset = (static_cast<size_t>(y) * image.Width + x) * 4 * sizeof(uint16_t);
		uint16_t halves[4] = {};
		std::memcpy(halves, image.Pixels.data() + offset, sizeof(halves));
		return glm::vec3(glm::unpackHalf1x16(halves[0]), glm::unpackHalf1x16(halves[1]), glm::unpackHalf1x16(halves[2]));
	}
#endif

}

TEST_SUITE("GPU.VFX.EndToEnd")
{
	TEST_CASE("A running scene's effect is simulated on the GPU once a frame for all its views, and drawn alike in each")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		RunningEffect effect(MakeGlowContent(240.0f, 2.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		Scope<SceneRenderer> first = MakeRenderer();
		Scope<SceneRenderer> second = MakeRenderer();
		uint64_t simulated = 0;
		for (int frame = 0; frame < 12; frame++)
		{
			effect.SceneData.OnUpdateRuntime(c_Step);
			REQUIRE(first->Render(effect.SceneData, camera));
			REQUIRE(second->Render(effect.SceneData, camera));
			// The first view of the frame simulates the frame's step; the second finds nothing left to do.
			CHECK(first->GetStats().Effects.SimulatedSteps >= 1);
			CHECK(second->GetStats().Effects.SimulatedSteps == 0);
			CHECK(first->GetStats().Effects.DrawnInstances == 1);
			CHECK(second->GetStats().Effects.DrawnInstances == 1);
			simulated += first->GetStats().Effects.SimulatedSteps;
		}
		// Every step the world recorded was simulated, none twice (the first update precedes the first frame).
		CHECK(simulated == effect.SceneData.GetFixedStepCount());
		CHECK(simulated == effect.World().GetLatestStep());

		// The particles the world spawned are alive on the GPU and drawn (counts read back frames later).
		const SceneEffectStats stats = RenderUntilDrawn(*first, effect.SceneData, camera, 20);
		CHECK(stats.AliveParticles >= 20);
		CHECK(stats.DrawnParticles == stats.AliveParticles);
		CHECK(stats.SimulatedSteps == 0);

		// Both views drew the same particles: the same image, bit for bit, and light at the effect.
		REQUIRE(second->Render(effect.SceneData, camera));
		const ReadbackImage a = ReadHDR(*first);
		const ReadbackImage b = ReadHDR(*second);
		CHECK(a.Pixels == b.Pixels);
		CHECK(ColumnsLight(a, c_Size / 2 - 4, c_Size / 2 + 4) > 0.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The first particles of a game whose scene was prepared compile nothing, whether the scene plays them or a script does")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		Scope<SceneRenderer> renderer = MakeRenderer();
		// The scene prepared has no effect of its own.
		RunningEffect effect(MakeGlowContent(240.0f, 2.0f), glm::vec3(0.0f), {}, SceneRuntimeMode::Simulate, &assets);
		Scene loaded;
		AddNeutralPostProcess(loaded);
		AddMesh(loaded, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
		bool ready = false;
		while (!ready && std::chrono::steady_clock::now() < deadline)
		{
			SceneWorkBudget budget = SceneWorkBudget::ForFrame(loaded.GetSettings());
			const bool complete = RenderScene::PrepareLoadedScene(loaded, budget);
			ready = renderer->PreparePipelines(loaded, {}, nullptr, 2) && complete;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(ready);
		const uint32_t waits = pipelines.GetWaitCount();
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		REQUIRE(renderer->Render(loaded, camera));
		for (int frame = 0; frame < 6; frame++)
		{
			effect.SceneData.OnUpdateRuntime(c_Step);
			REQUIRE(renderer->Render(effect.SceneData, camera));
			CHECK_MESSAGE(pipelines.GetWaitCount() == waits, "frame ", frame, " waited for ", pipelines.GetLastWait());
		}
		CHECK(RenderUntilDrawn(*renderer, effect.SceneData, camera, 1).DrawnParticles > 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A running scene draws the same image and keeps the same pool run after run, whatever the frames' grouping of its steps and its views")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.5f, 4.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		nlohmann::json content = MakeGlowContent(120.0f, 1.5f);
		// Moving particles: speed, gravity and noise, so that every step matters.
		content["Emitters"][0]["Modules"].back()["Speed"] = nlohmann::json { { "Range", { 0.5, 1.5 } } };
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Shape" }, { "Shape", "Cone" }, { "Angle", 30 }, { "Radius", 0.1 } });
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Forces" }, { "Gravity", 0.2 } });
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Noise" }, { "Strength", 0.5 }, { "Frequency", 1.0 } });
		// 240 steps of particles living 1.5 s (96 steps): slots are reused about twice over.
		struct Outcome
		{
			ReadbackImage Image;
			std::vector<uint8_t> Pool;
		};
		const auto run = [&](uint32_t stepsPerFrame, uint32_t views) -> Outcome
		{
			RunningEffect effect(content);
			std::vector<Scope<SceneRenderer>> renderers;
			for (uint32_t view = 0; view < views; view++)
				renderers.push_back(MakeRenderer());
			for (int frame = 0; frame < static_cast<int>(240 / stepsPerFrame); frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step * static_cast<float>(stepsPerFrame));
				for (const Scope<SceneRenderer>& renderer : renderers)
					REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			CHECK(effect.World().GetLatestStep() == effect.SceneData.GetFixedStepCount());
			CHECK(effect.World().GetLatestStep() == 240);
			return { ReadHDR(*renderers.front()), ReadPool(effect.World()) };
		};
		const Outcome single = run(1, 1);
		const Outcome again = run(1, 1);
		const Outcome grouped = run(4, 1);
		const Outcome fourViews = run(1, 4);
		CHECK(ColumnsLight(single.Image, 0, c_Size) > 0.0f);
		CHECK(single.Image.Pixels == again.Image.Pixels);
		CHECK(single.Image.Pixels == grouped.Image.Pixels);
		CHECK(single.Image.Pixels == fourViews.Image.Pixels);
		CHECK(single.Pool == again.Pool);
		CHECK(single.Pool == grouped.Pool);
		CHECK(single.Pool == fourViews.Pool);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Local-space particles move with their entity, world-space ones stay where they spawned")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f));
		for (const std::string space : { "Local", "World" })
		{
			CAPTURE(space);
			RunningEffect effect(MakeGlowContent(240.0f, 10.0f, space), glm::vec3(-1.5f, 0.0f, 0.0f));
			Scope<SceneRenderer> renderer = MakeRenderer();
			for (int frame = 0; frame < 20; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			const ReadbackImage before = ReadHDR(*renderer);
			CHECK(ColumnsLight(before, 0, c_Size / 2) > 0.0f);
			CHECK(ColumnsLight(before, c_Size / 2, c_Size) == 0.0f);

			// Moved to the right (a teleport) and stopped spawning: what is drawn is what spawned on the left.
			REQUIRE(effect.World().Stop(effect.SceneData.GetSystem<EffectsSystem>()->FindInstance(effect.Effect), false));
			effect.MoveTo(glm::vec3(1.5f, 0.0f, 0.0f));
			for (int frame = 0; frame < 4; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			const ReadbackImage after = ReadHDR(*renderer);
			if (space == "Local")
			{
				CHECK(ColumnsLight(after, 0, c_Size / 2) == 0.0f);
				CHECK(ColumnsLight(after, c_Size / 2, c_Size) > 0.0f);
			}
			else
			{
				CHECK(ColumnsLight(after, 0, c_Size / 2) > 0.0f);
				CHECK(ColumnsLight(after, c_Size / 2, c_Size) == 0.0f);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

#if ST_TESTS_HAVE_EDITOR
	// The editor's preview and its presets (StrataEditorCore): builds without the editor leave these cases out.
	TEST_CASE("The editor's preview draws an edited scene's effect, and a seek to a time draws the same image every time")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		nlohmann::json content = MakeGlowContent(60.0f, 1.0f);
		content["Emitters"][0]["Modules"].back()["Speed"] = nlohmann::json { { "Range", { 0.5, 1.0 } } };
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Shape" }, { "Shape", "Sphere" }, { "Radius", 0.3 } });
		const AssetHandle handle = assets.Add(CreateEffect(content), "Glow");
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity entity = scene.CreateEntity("Glow");
		entity.AddComponent<ParticleSystemComponent>().Effect = handle;
		const UUID selection[] = { entity.GetUUID() };
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		Scope<SceneRenderer> renderer = MakeRenderer();
		// The scene's caches settle in its first frame; from then on the preview changes nothing of it.
		REQUIRE(renderer->Render(scene, camera));
		const uint64_t transformsVersion = scene.GetTransformsVersion();
		const uint64_t hierarchyVersion = scene.GetHierarchyVersion();

		VFXPreview preview(scene);
		preview.Update(0.0f, selection);
		REQUIRE(preview.GetPreviewedCount() == 1);
		const auto seek = [&]() -> ReadbackImage
		{
			uint64_t number = 0;
			std::string error;
			VFXPreview::SeekResult result = preview.Seek(1.5, &error, &number);
			// The test's assets are in memory, resident from the start: nothing to wait for.
			REQUIRE(result != VFXPreview::SeekResult::Waiting);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (result == VFXPreview::SeekResult::Stepping && std::chrono::steady_clock::now() < deadline)
				result = preview.ContinueSeek(number, &error);
			INFO(error);
			REQUIRE(result == VFXPreview::SeekResult::Done);
			// Paused at the time: the frames after the seek simulate its recorded steps and draw them.
			REQUIRE(renderer->Render(scene, camera));
			CHECK(renderer->GetStats().Effects.SimulatedSteps > 0);
			preview.Update(0.0f, selection);
			REQUIRE(renderer->Render(scene, camera));
			CHECK(renderer->GetStats().Effects.SimulatedSteps == 0);
			return ReadHDR(*renderer);
		};
		const ReadbackImage first = seek();
		const ReadbackImage second = seek();
		CHECK(ColumnsLight(first, 0, c_Size) > 0.0f);
		CHECK(first.Pixels == second.Pixels);
		// The preview never writes the scene.
		CHECK(scene.GetTransformsVersion() == transformsVersion);
		CHECK(scene.GetHierarchyVersion() == hierarchyVersion);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Every preset draws through the real simulation with its flipbooks: the fire warm, not white; smoke, sparks and dust lit and in view")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_PresetSize = 128;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f, 0.8f, 0.0f));
		// The editor's presets as built, with their flipbooks imported as a project imports them (their .meta files' settings).
		const std::filesystem::path presets = EditorContext::GetDefaultPresetsDirectory();
		SceneTestAssets assets;
		std::vector<std::pair<std::string, AssetHandle>> flipbooks;
		for (const char* name : { "Flame_mask.png", "Smoke_mask.png", "Smoke_nor_gl.png" })
			flipbooks.push_back(AddTextureFile(assets, presets / "VFX" / "Flipbooks" / name));
		for (const char* preset : { "Fire", "Campfire", "Smoke", "Sparks", "Dust" })
		{
			CAPTURE(preset);
			std::optional<nlohmann::json> content = ParticleSystemEdit::MakePresetContent(presets, preset);
			REQUIRE(content);
			// Every preset but Sparks (whose few puffs of smoke draw the soft untextured shape) draws flipbooks, never the
			// untextured shape for want of one.
			CHECK((ReplaceTextureHandles(*content, flipbooks) > 0) == (std::string(preset) != "Sparks"));
			// Under a sky, so that the lit presets (smoke, dust) show; placed at the origin as Shift+A places them on the ground.
			RunningEffect effect(*content, glm::vec3(0.0f), [](RunningEffect& running)
			{
				AddNeutralPostProcess(running.SceneData);
				SkyLightComponent& sky = running.SceneData.CreateEntity("Sky").AddComponent<SkyLightComponent>();
				sky.AmbientColor = glm::vec3(2.0f);
				sky.ShowBackground = false;
			}, SceneRuntimeMode::Simulate, &assets);
			Scope<SceneRenderer> renderer = MakeRenderer(c_PresetSize);
			for (int frame = 0; frame < 80; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			CHECK(renderer->GetStats().Effects.DrawnInstances == 1);
			const SceneEffectStats stats = RenderUntilDrawn(*renderer, effect.SceneData, camera, 1);
			CHECK(stats.DrawnParticles > 0);
			const ReadbackImage image = ReadHDR(*renderer);
			CHECK(ColumnsLight(image, 0, c_PresetSize) > 0.0f);
			if (std::string(preset) == "Fire" || std::string(preset) == "Campfire")
			{
				// The flames' blackbody colors over their life: they are orange (red over green over blue, little blue), never
				// the white every particle drew before the modules over life reached the draw. Counted where the flames stand,
				// 0.2 to 0.5 m up: elsewhere the brightest pixel may be an ember, whiter than its flames, or the lit smoke.
				uint32_t flames = 0;
				uint32_t orange = 0;
				for (uint32_t y = 71; y < 77; y++)
				{
					for (uint32_t x = 60; x < 68; x++)
					{
						const glm::vec3 color = ReadPixel(image, x, y);
						flames++;
						if (color.r > 0.05f && color.r > color.g && color.g > color.b && color.b < 0.25f * color.r)
							orange++;
					}
				}
				MESSAGE(std::string(preset), ": ", orange, " of ", flames, " pixels of its flames are orange");
				CHECK(static_cast<float>(orange) > 0.8f * static_cast<float>(flames));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Campfire preset covers a sunlit wall behind it with its flames, where Fire only tints it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_PresetSize = 128;
		// A white wall in the noon sun, which fills the view and which the exposure follows, as a camera's does outdoors.
		constexpr float c_WallNits = 6000.0f;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.7f, 3.0f), glm::vec3(0.0f, 0.7f, 0.0f));
		const std::filesystem::path presets = EditorContext::GetDefaultPresetsDirectory();
		SceneTestAssets assets;
		std::vector<std::pair<std::string, AssetHandle>> flipbooks;
		for (const char* name : { "Flame_mask.png", "Smoke_mask.png", "Smoke_nor_gl.png" })
			flipbooks.push_back(AddTextureFile(assets, presets / "VFX" / "Flipbooks" / name));
		const AssetHandle wallMaterial = assets.AddMaterial(Emitting(c_WallNits));

		// The share of the picture that reads as flame: at least as bright as the wall in red, with most of the blue gone.
		const auto measureFlames = [&](const char* preset)
		{
			std::optional<nlohmann::json> content = ParticleSystemEdit::MakePresetContent(presets, preset);
			REQUIRE(content);
			REQUIRE(ReplaceTextureHandles(*content, flipbooks) > 0);
			RunningEffect effect(*content, glm::vec3(0.0f), [&](RunningEffect& running)
			{
				AddNeutralPostProcess(running.SceneData).AutoExposure = true;
				Entity wall = AddMesh(running.SceneData, BuiltinAssets::QuadMesh, wallMaterial, glm::vec3(0.0f, 0.0f, -2.0f), "Wall");
				wall.GetComponent<TransformComponent>().Scale = glm::vec3(40.0f);
				wall.MarkModified<TransformComponent>();
			}, SceneRuntimeMode::Simulate, &assets);
			Scope<SceneRenderer> renderer = MakeRenderer(c_PresetSize);
			for (int frame = 0; frame < 80; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				renderer->JumpExposureAdaptation();
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			CHECK(RenderUntilDrawn(*renderer, effect.SceneData, camera, 1).DrawnParticles > 0);
			const ReadbackImage image = ReadHDR(*renderer);
			const glm::vec3 wall = ReadPixel(image, 2, c_PresetSize / 2);
			REQUIRE(wall.r > 0.0f);
			uint32_t flames = 0;
			for (uint32_t y = 0; y < c_PresetSize; y++)
			{
				for (uint32_t x = 0; x < c_PresetSize; x++)
				{
					const glm::vec3 color = ReadPixel(image, x, y);
					if (color.r > 0.9f * wall.r && color.b < 0.4f * wall.b)
						flames++;
				}
			}
			return static_cast<float>(flames) / static_cast<float>(c_PresetSize * c_PresetSize);
		};
		const float fire = measureFlames("Fire");
		const float campfire = measureFlames("Campfire");
		MESSAGE("Flames over the sunlit wall: Fire ", fire * 100.0f, "% of the picture, Campfire ", campfire * 100.0f, "%");
		CHECK(fire < 0.001f);
		CHECK(campfire > 0.015f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Campfire preset's flames keep their color at dusk, when the camera exposes for the dark ground around them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_PresetSize = 128;
		// What a dusk sky leaves on the ground: four stops and more below the flames.
		constexpr float c_DuskNits = 20.0f;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.7f, 3.0f), glm::vec3(0.0f, 0.7f, 0.0f));
		const std::filesystem::path presets = EditorContext::GetDefaultPresetsDirectory();
		SceneTestAssets assets;
		std::vector<std::pair<std::string, AssetHandle>> flipbooks;
		for (const char* name : { "Flame_mask.png", "Smoke_mask.png", "Smoke_nor_gl.png" })
			flipbooks.push_back(AddTextureFile(assets, presets / "VFX" / "Flipbooks" / name));
		const AssetHandle wallMaterial = assets.AddMaterial(Emitting(c_DuskNits));

		// The displayed color of the flames' body (its middle, 0.4 to 0.7 m up), with every emitter's headroom replaced.
		const auto measureBody = [&](std::optional<float> headroom)
		{
			std::optional<nlohmann::json> content = ParticleSystemEdit::MakePresetContent(presets, "Campfire");
			REQUIRE(content);
			REQUIRE(ReplaceTextureHandles(*content, flipbooks) > 0);
			if (headroom)
			{
				for (nlohmann::json& emitter : (*content)["Emitters"])
					emitter["Renderer"]["EmissionHeadroom"] = *headroom;
			}
			RunningEffect effect(*content, glm::vec3(0.0f), [&](RunningEffect& running)
			{
				PostProcessComponent& postProcess = AddNeutralPostProcess(running.SceneData);
				postProcess.AutoExposure = true;
				postProcess.Tonemapper = TonemapOperator::Filmic;
				Entity wall = AddMesh(running.SceneData, BuiltinAssets::QuadMesh, wallMaterial, glm::vec3(0.0f, 0.0f, -2.0f), "Wall");
				wall.GetComponent<TransformComponent>().Scale = glm::vec3(40.0f);
				wall.MarkModified<TransformComponent>();
			}, SceneRuntimeMode::Simulate, &assets);
			Scope<SceneRenderer> renderer = MakeRenderer(c_PresetSize);
			for (int frame = 0; frame < 80; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				renderer->JumpExposureAdaptation();
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			CHECK(RenderUntilDrawn(*renderer, effect.SceneData, camera, 1).DrawnParticles > 0);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer->GetOutputTexture(), image));
			REQUIRE(image.Pixels.size() == static_cast<size_t>(c_PresetSize) * c_PresetSize * 4);
			glm::vec3 sum(0.0f);
			uint32_t count = 0;
			for (uint32_t y = 64; y < 78; y++)
			{
				for (uint32_t x = 58; x < 70; x++)
				{
					const uint8_t* pixel = image.Pixels.data() + (static_cast<size_t>(y) * c_PresetSize + x) * 4;
					sum += glm::vec3(pixel[0], pixel[1], pixel[2]);
					count++;
				}
			}
			return sum / static_cast<float>(count);
		};
		const auto saturation = [](const glm::vec3& color) { return 1.0f - std::min({ color.r, color.g, color.b }) / std::max({ color.r, color.g, color.b, 1.0f }); };
		const glm::vec3 body = measureBody(std::nullopt);
		const glm::vec3 burnt = measureBody(3.0f); // The effect editor's default, for flames that are not lit for the noon sun
		MESSAGE("The flames' body at dusk: ", body.r, " ", body.g, " ", body.b, " (saturation ", saturation(body), "); with 3 stops of headroom ",
			burnt.r, " ", burnt.g, " ", burnt.b, " (", saturation(burnt), ")");
		CHECK(body.r > 200.0f); // Still the brightest thing in the picture
		CHECK(body.r > body.g);
		CHECK(body.g > body.b);
		CHECK(saturation(body) > 0.38f);
		CHECK(saturation(burnt) < 0.3f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Sparks simulated on the GPU keep their light with temporal anti-aliasing on and off")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::optional<nlohmann::json> content = ParticleSystemEdit::MakePresetContent(EditorContext::GetDefaultPresetsDirectory(), "Sparks");
		REQUIRE(content);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 5.0f), glm::vec3(0.0f, 0.8f, 0.0f));
		const auto render = [&](bool temporal)
		{
			RunningEffect effect(*content, glm::vec3(0.0f), [temporal](RunningEffect& running)
			{
				if (temporal)
					AddTemporalPostProcess(running.SceneData, TemporalAntiAliasingPreset::Sharp);
				else
					AddNeutralPostProcess(running.SceneData);
			});
			Scope<SceneRenderer> renderer = MakeRenderer(128);
			for (int frame = 0; frame < 48; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			CHECK(renderer->GetStats().TemporalAntiAliasing == temporal);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer->GetResolvedHDRTexture(), image));
			return ColumnsLight(image, 0, image.Width) / renderer->GetStats().PreExposure;
		};
		const float without = render(false);
		const float with = render(true);
		CHECK(without > 0.0f);
		// The reactive mask shows the moving sparks from the frame alone: TAA neither averages them away nor smears extra light.
		CHECK(with >= 0.8f * without);
		CHECK(with <= 1.25f * without);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

#endif

	TEST_CASE("Effects density scales what the real simulation spawns over time")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// 240 a second living 10 s: after a second all are alive, so the alive count is what was spawned.
		const nlohmann::json content = MakeGlowContent(240.0f, 10.0f);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		const auto alive = [&](RendererQualityPreset preset)
		{
			RunningEffect effect(content);
			SceneRendererSpecification specification = ExactSpecification();
			specification.Quality = RendererQuality::GetPreset(preset);
			Scope<SceneRenderer> renderer = MakeRenderer(c_Size, specification);
			for (int frame = 0; frame < 64; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			return RenderUntilAliveSettled(*renderer, effect.SceneData, camera);
		};
		const uint32_t medium = alive(RendererQualityPreset::Medium);
		const uint32_t low = alive(RendererQualityPreset::Low);
		CAPTURE(medium);
		CAPTURE(low);
		CHECK(medium >= 200);
		CHECK(static_cast<float>(low) >= 0.4f * static_cast<float>(medium));
		CHECK(static_cast<float>(low) <= 0.6f * static_cast<float>(medium));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A script's effects reach the GPU: an entity's played and cleared, and one played without an entity")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		// Particles that stay where they spawn for 10 s: only a clearing stop removes them.
		RunningEffect effect(MakeGlowContent(120.0f, 10.0f), glm::vec3(-2.0f, 0.0f, 0.0f), [](RunningEffect& running)
		{
			AddNeutralPostProcess(running.SceneData);
			running.Effect.GetComponent<ParticleSystemComponent>().PlayOnStart = false;
			ScriptEntry& entry = AddScriptEntry(running.Effect, "EffectShow");
			AddFieldOverride(entry, "Effect", PropertyType::Asset, PropertyValue(UUID(running.Handle)));
		}, SceneRuntimeMode::Play);
		const ScriptSystem& scripts = GetScriptSystem(effect.SceneData);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f));
		Scope<SceneRenderer> renderer = MakeRenderer();
		const auto runTo = [&](int32_t step)
		{
			// By the clock: a script that stopped counting (faulted) fails here instead of looping.
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			int32_t steps = 0;
			while ((steps = GetField<int32_t>(scripts, effect.Effect, "EffectShow", "Steps")) < step && std::chrono::steady_clock::now() < deadline)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			CAPTURE(step);
			REQUIRE_FALSE(engine->IsFaulted());
			REQUIRE(steps >= step);
			// The frames after the step draw what it simulated.
			REQUIRE(renderer->Render(effect.SceneData, camera));
			return ReadHDR(*renderer);
		};
		// Played by the script: the entity's particles on the left.
		const ReadbackImage played = runTo(30);
		CHECK(ColumnsLight(played, 0, c_Size / 2) > 0.0f);
		CHECK(ColumnsLight(played, c_Size / 2, c_Size) == 0.0f);
		// Stopped with its particles cleared, and the effect played at (2, 0, 0) without an entity: only the right.
		const ReadbackImage moved = runTo(70);
		CHECK(ColumnsLight(moved, 0, c_Size / 2) == 0.0f);
		CHECK(ColumnsLight(moved, c_Size / 2, c_Size) > 0.0f);
		// That one stopped and cleared too: nothing.
		const ReadbackImage cleared = runTo(100);
		CHECK(GetField<bool>(scripts, effect.Effect, "EffectShow", "Done"));
		CHECK(ColumnsLight(cleared, 0, c_Size) == 0.0f);
		CHECK_FALSE(engine->IsFaulted());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("One renderer drawing two running scenes in turn draws each as a renderer of its own does")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f));
		RunningEffect first(MakeGlowContent(120.0f, 2.0f), glm::vec3(-1.5f, 0.0f, 0.0f));
		RunningEffect second(MakeGlowContent(240.0f, 2.0f), glm::vec3(1.5f, 0.0f, 0.0f), {}, SceneRuntimeMode::Simulate, &*first.OwnAssets);
		Scope<SceneRenderer> shared = MakeRenderer();
		Scope<SceneRenderer> firstOwn = MakeRenderer();
		Scope<SceneRenderer> secondOwn = MakeRenderer();
		for (int frame = 0; frame < 16; frame++)
		{
			CAPTURE(frame);
			first.SceneData.OnUpdateRuntime(c_Step);
			second.SceneData.OnUpdateRuntime(c_Step);
			// The shared renderer switches worlds every frame (the edited scene, the game's copy, the edited scene again): it
			// draws each world's own GPU particles, never the other's.
			Scene& scene = frame % 2 == 0 ? first.SceneData : second.SceneData;
			SceneRenderer& own = frame % 2 == 0 ? *firstOwn : *secondOwn;
			REQUIRE(shared->Render(scene, camera));
			REQUIRE(own.Render(scene, camera));
			const ReadbackImage a = ReadHDR(*shared);
			const ReadbackImage b = ReadHDR(own);
			CHECK(a.Pixels == b.Pixels);
			// The other scene's renderer keeps its world simulated in its frames.
			REQUIRE((frame % 2 == 0 ? *secondOwn : *firstOwn).Render(frame % 2 == 0 ? second.SceneData : first.SceneData, camera));
		}
		const ReadbackImage a = ReadHDR(*firstOwn);
		const ReadbackImage b = ReadHDR(*secondOwn);
		CHECK(ColumnsLight(a, 0, c_Size / 2) > 0.0f);
		CHECK(ColumnsLight(a, c_Size / 2, c_Size) == 0.0f);
		CHECK(ColumnsLight(b, 0, c_Size / 2) == 0.0f);
		CHECK(ColumnsLight(b, c_Size / 2, c_Size) > 0.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Effects out of view keep simulating, and come into view as if watched all along")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		nlohmann::json content = MakeGlowContent(120.0f, 1.0f);
		content["Emitters"][0]["Modules"].back()["Speed"] = nlohmann::json { { "Range", { 0.5, 1.0 } } };
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Shape" }, { "Shape", "Sphere" }, { "Radius", 0.3 } });
		// Bounds that hold a second of the particles (1 m a second at most), well behind the camera that looks away.
		content["Bounds"]["Extents"] = { 1.5, 1.5, 1.5 };
		const SceneCamera toward = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f));
		const SceneCamera away = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, 8.0f));
		const auto run = [&](bool lookAway)
		{
			RunningEffect effect(content);
			Scope<SceneRenderer> renderer = MakeRenderer();
			for (int frame = 0; frame < 96; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				REQUIRE(renderer->Render(effect.SceneData, lookAway ? away : toward));
				if (lookAway)
				{
					CHECK(renderer->GetStats().Effects.SimulatedSteps >= 1);
					CHECK(renderer->GetStats().Effects.DrawnInstances == 0);
				}
			}
			REQUIRE(renderer->Render(effect.SceneData, toward));
			CHECK(renderer->GetStats().Effects.DrawnInstances == 1);
			return ReadHDR(*renderer);
		};
		const ReadbackImage watched = run(false);
		const ReadbackImage unwatched = run(true);
		CHECK(ColumnsLight(watched, 0, c_Size) > 0.0f);
		CHECK(watched.Pixels == unwatched.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("An effect 20 km out draws as it does at the origin")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		nlohmann::json content = MakeGlowContent(120.0f, 1.0f);
		content["Emitters"][0]["Modules"].back()["Speed"] = nlohmann::json { { "Range", { 0.5, 1.0 } } };
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Shape" }, { "Shape", "Sphere" }, { "Radius", 0.3 } });
		const auto run = [&](const glm::vec3& origin)
		{
			RunningEffect effect(content, origin);
			Scope<SceneRenderer> renderer = MakeRenderer();
			const SceneCamera camera = LookAt(origin + glm::vec3(0.0f, 0.0f, 4.0f), origin);
			for (int frame = 0; frame < 64; frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step);
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			return ReadHDR(*renderer);
		};
		// Offsets exact in float, so that both scenes keep the same offsets from their effect and camera: the same image.
		const ReadbackImage atOrigin = run(glm::vec3(0.0f));
		const ReadbackImage farOut = run(glm::vec3(20'480.0f, 0.0f, -10'240.0f));
		CHECK(ColumnsLight(atOrigin, 0, c_Size) > 0.0f);
		CHECK(farOut.Pixels == atOrigin.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
