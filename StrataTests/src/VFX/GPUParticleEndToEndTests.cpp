#include <doctest/doctest.h>

#include "Editor/VFXPreview.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "VFX/ParticleFixtures.h"
#include "VFX/ParticleRenderFixtures.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleRenderer.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"

#include <glm/gtc/packing.hpp>

#include <chrono>
#include <cstring>
#include <string>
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

	// A scene with one entity playing an effect, run in Simulate (the Effects system runs, scripts do not).
	struct RunningEffect
	{
		SceneTestAssets Assets;
		Scene SceneData;
		Entity Effect;
		AssetHandle Handle = UUID::Null();

		explicit RunningEffect(const nlohmann::json& content, const glm::vec3& position = glm::vec3(0.0f))
		{
			AddNeutralPostProcess(SceneData);
			SceneData.GetSettings().FixedTimestep = c_Step;
			SceneData.GetSettings().MaxFixedStepsPerFrame = 8;
			Handle = Assets.Add(CreateEffect(content), "Glow");
			Effect = SceneData.CreateEntity("Glow");
			Effect.GetComponent<TransformComponent>().Translation = position;
			// A seed of its own: 0 would take one from the entity's random UUID, and two runs would spawn differently.
			ParticleSystemComponent& component = Effect.AddComponent<ParticleSystemComponent>();
			component.Effect = Handle;
			component.Seed = 1234;
			SceneData.OnRuntimeStart(SceneRuntimeMode::Simulate);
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

	Scope<SceneRenderer> MakeRenderer()
	{
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(ExactSpecification());
		renderer->SetViewportSize(c_Size, c_Size);
		return renderer;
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
		// Every step the world recorded was simulated, none twice.
		CHECK(simulated >= 12);
		CHECK(simulated <= effect.SceneData.GetFixedStepCount());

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

	TEST_CASE("A running scene draws the same image run after run, whatever the frames' grouping of its steps")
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
		const auto run = [&](uint32_t stepsPerFrame) -> ReadbackImage
		{
			RunningEffect effect(content);
			Scope<SceneRenderer> renderer = MakeRenderer();
			for (int frame = 0; frame < static_cast<int>(48 / stepsPerFrame); frame++)
			{
				effect.SceneData.OnUpdateRuntime(c_Step * static_cast<float>(stepsPerFrame));
				REQUIRE(renderer->Render(effect.SceneData, camera));
			}
			CHECK(effect.World().GetLatestStep() == effect.SceneData.GetFixedStepCount());
			return ReadHDR(*renderer);
		};
		const ReadbackImage single = run(1);
		const ReadbackImage again = run(1);
		const ReadbackImage grouped = run(4);
		CHECK(ColumnsLight(single, 0, c_Size) > 0.0f);
		CHECK(single.Pixels == again.Pixels);
		CHECK(single.Pixels == grouped.Pixels);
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
			for (int frame = 0; frame < 100 && result == VFXPreview::SeekResult::Waiting; frame++)
				result = preview.Seek(1.5, &error, &number);
			while (result == VFXPreview::SeekResult::Stepping)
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
}
