#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneEffect.h"

#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 64;

	// What a test pass saw, in the order the renderer called it.
	struct EffectPassLog
	{
		std::vector<std::string> Calls;
		SceneEffectFrame Frame;
		bool Prepares = true;     // What Prepare returns
		uint32_t PendingAssets = 0; // What ContributeStats reports
		uint32_t Passes = 0;      // Passes the factory made
	};

	class LoggingEffectPass final : public ISceneEffectPass
	{
	public:
		explicit LoggingEffectPass(EffectPassLog& log)
			: m_Log(&log)
		{
		}

		bool Prepare(const SceneEffectFrame& frame) override
		{
			m_Log->Calls.push_back("Prepare");
			m_Log->Frame = frame;
			return m_Log->Prepares;
		}

		void RecordCompute(nvrhi::ICommandList*) override { m_Log->Calls.push_back("RecordCompute"); }

		void DrawTranslucent(nvrhi::ICommandList*, nvrhi::IFramebuffer* framebuffer) override
		{
			m_Log->Calls.push_back("DrawTranslucent");
			CHECK(framebuffer == m_Log->Frame.TranslucentFramebuffer);
		}

		void ContributeStats(SceneEffectStats& stats) override
		{
			m_Log->Calls.push_back("ContributeStats");
			stats.Instances += 3;
			stats.PendingAssets += m_Log->PendingAssets;
		}

	private:
		EffectPassLog* m_Log = nullptr;
	};

	// Registers the logging pass for as long as it lives (renderers made meanwhile get one).
	class ScopedEffectPass
	{
	public:
		explicit ScopedEffectPass(EffectPassLog& log)
		{
			REQUIRE(SceneEffectRegistry::Register("Tests.LoggingEffect", [&log](const SceneEffectPassContext& context) -> Scope<ISceneEffectPass>
			{
				CHECK(context.Device != nullptr);
				log.Passes++;
				return CreateScope<LoggingEffectPass>(log);
			}));
		}
		~ScopedEffectPass() { SceneEffectRegistry::Unregister("Tests.LoggingEffect"); }

		ScopedEffectPass(const ScopedEffectPass&) = delete;
		ScopedEffectPass& operator=(const ScopedEffectPass&) = delete;
	};

	void AddLitBox(Scene& scene, SceneTestAssets& assets)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.4f)), 10.0f, true);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(MaterialProperties()), glm::vec3(0.0f), "Box");
	}

	std::vector<uint8_t> RenderHDR(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		REQUIRE(renderer.Render(scene, camera));
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		return image.Pixels;
	}

}

TEST_SUITE("GPU.SceneEffect")
{
	TEST_CASE("Effect passes are made per renderer and called in the frame's order with its targets")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddLitBox(scene, assets);
		const SceneCamera camera = LookAt(glm::vec3(2.0f, 2.0f, 3.0f), glm::vec3(0.0f));

		EffectPassLog log;
		ScopedEffectPass registration(log);
		SceneRenderer renderer(ExactSpecification());
		CHECK(log.Passes == 1);
		renderer.SetViewportSize(c_Size, c_Size);
		REQUIRE(renderer.Render(scene, camera));
		CHECK(log.Calls == std::vector<std::string> { "Prepare", "RecordCompute", "DrawTranslucent", "ContributeStats" });

		const SceneEffectFrame& frame = log.Frame;
		CHECK(frame.EffectScene == &scene);
		CHECK(frame.DeviceFrame == Renderer::GetFrameNumber());
		CHECK(frame.ViewportSize == glm::uvec2(c_Size));
		CHECK(frame.CameraPosition == camera.Position);
		CHECK(frame.Near == camera.Near);
		// Camera-relative: the view only rotates.
		CHECK(glm::vec3(frame.View[3]) == glm::vec3(0.0f));
		CHECK(frame.StepAlpha == scene.GetStepAlpha());
		CHECK(frame.PreExposure > 0.0f);
		CHECK(frame.SceneBindingLayout != nullptr);
		CHECK(frame.SceneBindingSet != nullptr);
		CHECK(frame.BindlessLayout != nullptr);
		CHECK(frame.BindlessTable != nullptr);
		CHECK(frame.DepthTexture == renderer.GetDepthTexture());
		CHECK(frame.CommandList != nullptr);
		CHECK(frame.GPUTimer != nullptr);
		CHECK(frame.VisibleTextures != nullptr);
		// The HDR target with the depth attached read-only.
		REQUIRE(frame.TranslucentFramebuffer != nullptr);
		const nvrhi::FramebufferDesc& targets = frame.TranslucentFramebuffer->getDesc();
		REQUIRE(targets.colorAttachments.size() == 1);
		CHECK(targets.colorAttachments[0].texture == renderer.GetHDRTexture());
		CHECK(targets.depthAttachment.texture == renderer.GetDepthTexture());
		CHECK(targets.depthAttachment.isReadOnly);
		CHECK(renderer.GetStats().Effects.Instances == 3);

		// A pass with nothing to do records nothing, and still reports; its pending assets count in the frame's.
		log.Calls.clear();
		log.Prepares = false;
		log.PendingAssets = 2;
		REQUIRE(renderer.Render(scene, camera));
		CHECK(log.Calls == std::vector<std::string> { "Prepare", "ContributeStats" });
		CHECK(renderer.GetStats().Effects.PendingAssets == 2);
		CHECK(renderer.GetStats().PendingAssets >= 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame whose effect passes do nothing is the frame without them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddLitBox(scene, assets);
		const SceneCamera camera = LookAt(glm::vec3(2.0f, 2.0f, 3.0f), glm::vec3(0.0f));

		SceneRenderer without(ExactSpecification());
		without.SetViewportSize(c_Size, c_Size);
		const std::vector<uint8_t> first = RenderHDR(without, scene, camera);
		CHECK(without.GetStats().Effects == SceneEffectStats());
		const std::vector<uint8_t> second = RenderHDR(without, scene, camera);

		EffectPassLog log;
		ScopedEffectPass registration(log);
		SceneRenderer with(ExactSpecification());
		with.SetViewportSize(c_Size, c_Size);
		CHECK(RenderHDR(with, scene, camera) == first);
		CHECK(log.Calls.size() == 4);
		log.Prepares = false;
		CHECK(RenderHDR(with, scene, camera) == second);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Factories are replaced by name and removed")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const size_t before = SceneEffectRegistry::GetAll().size();
		CHECK_FALSE(SceneEffectRegistry::Register("", [](const SceneEffectPassContext&) -> Scope<ISceneEffectPass> { return nullptr; }));
		CHECK_FALSE(SceneEffectRegistry::Register("Tests.Empty", SceneEffectFactory()));
		// A factory that makes no pass leaves the renderer without one.
		REQUIRE(SceneEffectRegistry::Register("Tests.Empty", [](const SceneEffectPassContext&) -> Scope<ISceneEffectPass> { return nullptr; }));
		REQUIRE(SceneEffectRegistry::Register("Tests.Empty", [](const SceneEffectPassContext&) -> Scope<ISceneEffectPass> { return nullptr; }));
		CHECK(SceneEffectRegistry::GetAll().size() == before + 1);
		{
			SceneTestAssets assets;
			Scene scene;
			AddLitBox(scene, assets);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(scene, LookAt(glm::vec3(2.0f, 2.0f, 3.0f), glm::vec3(0.0f))));
			CHECK(renderer.GetStats().Effects == SceneEffectStats());
		}
		CHECK(SceneEffectRegistry::Unregister("Tests.Empty"));
		CHECK_FALSE(SceneEffectRegistry::Unregister("Tests.Empty"));
		CHECK(SceneEffectRegistry::GetAll().size() == before);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
