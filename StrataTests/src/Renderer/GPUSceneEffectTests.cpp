#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneEffect.h"

#include <glm/gtc/packing.hpp>

#include <cstring>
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

	glm::vec4 GetHDRPixel(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		const size_t offset = (static_cast<size_t>(y) * image.Width + x) * 4 * sizeof(uint16_t);
		uint16_t halves[4] = {};
		std::memcpy(halves, image.Pixels.data() + offset, sizeof(halves));
		return glm::vec4(glm::unpackHalf1x16(halves[0]), glm::unpackHalf1x16(halves[1]), glm::unpackHalf1x16(halves[2]), glm::unpackHalf1x16(halves[3]));
	}

	float GetDepth(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		float depth = 0.0f;
		std::memcpy(&depth, image.Pixels.data() + (static_cast<size_t>(y) * image.Width + x) * sizeof(float), sizeof(float));
		return depth;
	}

	// A pass that does real work in each hook: Prepare clears a texture of its own on the frame's command list, RecordCompute
	// copies that texture and the scene's depth (finished by then), DrawTranslucent draws a red triangle over the top half of
	// the view at depth 0.5, tested against the scene's depth (reversed-Z: what is nearer hides it) and writing none.
	class DrawingEffectPass final : public ISceneEffectPass
	{
	public:
		explicit DrawingEffectPass(nvrhi::IDevice* device)
			: m_Device(device)
		{
		}

		bool Prepare(const SceneEffectFrame& frame) override
		{
			m_Frame = frame;
			const nvrhi::TextureDesc& depthDesc = frame.DepthTexture->getDesc();
			if (!m_Marker || m_Marker->getDesc().width != depthDesc.width || m_Marker->getDesc().height != depthDesc.height)
			{
				nvrhi::TextureDesc desc;
				desc.width = depthDesc.width;
				desc.height = depthDesc.height;
				desc.format = nvrhi::Format::RGBA8_UNORM;
				desc.isRenderTarget = true;
				desc.initialState = nvrhi::ResourceStates::CopyDest;
				desc.keepInitialState = true;
				desc.debugName = "Tests.EffectMarker";
				m_Marker = m_Device->createTexture(desc);
				desc.debugName = "Tests.EffectMarkerCopy";
				m_MarkerCopy = m_Device->createTexture(desc);
				nvrhi::TextureDesc depthCopy = depthDesc;
				depthCopy.isRenderTarget = false;
				depthCopy.isUAV = false;
				depthCopy.initialState = nvrhi::ResourceStates::CopyDest;
				depthCopy.keepInitialState = true;
				depthCopy.debugName = "Tests.EffectDepthCopy";
				m_DepthCopy = m_Device->createTexture(depthCopy);
			}
			frame.CommandList->clearTextureFloat(m_Marker, nvrhi::AllSubresources, nvrhi::Color(0.0f, 1.0f, 0.0f, 1.0f));
			return true;
		}

		void RecordCompute(nvrhi::ICommandList* commandList) override
		{
			CHECK(commandList == m_Frame.CommandList);
			commandList->copyTexture(m_MarkerCopy, nvrhi::TextureSlice(), m_Marker, nvrhi::TextureSlice());
			commandList->copyTexture(m_DepthCopy, nvrhi::TextureSlice(), m_Frame.DepthTexture, nvrhi::TextureSlice());
		}

		void DrawTranslucent(nvrhi::ICommandList* commandList, nvrhi::IFramebuffer* framebuffer) override
		{
			if (!m_Pipeline || m_PipelineFramebuffer != framebuffer)
			{
				nvrhi::GraphicsPipelineDesc desc;
				desc.VS = Renderer::GetShaderLibrary().Get("Debug/ColorTriangle.vert");
				desc.PS = Renderer::GetShaderLibrary().Get("Debug/ColorTriangle.frag");
				desc.primType = nvrhi::PrimitiveType::TriangleList;
				desc.renderState.rasterState.setCullNone();
				desc.renderState.depthStencilState.setDepthTestEnable(true).setDepthWriteEnable(false).setDepthFunc(nvrhi::ComparisonFunc::GreaterOrEqual);
				m_Pipeline = m_Device->createGraphicsPipeline(desc, framebuffer->getFramebufferInfo());
				REQUIRE(m_Pipeline);
				m_PipelineFramebuffer = framebuffer;
			}
			nvrhi::GraphicsState state;
			state.pipeline = m_Pipeline;
			state.framebuffer = framebuffer;
			state.viewport.addViewportAndScissorRect(nvrhi::Viewport(static_cast<float>(m_Frame.ViewportSize.x), static_cast<float>(m_Frame.ViewportSize.y)));
			commandList->setGraphicsState(state);
			commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
			Draws++;
		}

		void ContributeStats(SceneEffectStats& stats) override { stats.Instances += 1; }

		nvrhi::ITexture* GetMarkerCopy() const { return m_MarkerCopy; }
		nvrhi::ITexture* GetDepthCopy() const { return m_DepthCopy; }
		const SceneEffectFrame& GetFrame() const { return m_Frame; }
		uint32_t Draws = 0;

	private:
		nvrhi::IDevice* m_Device = nullptr;
		SceneEffectFrame m_Frame;
		nvrhi::TextureHandle m_Marker;
		nvrhi::TextureHandle m_MarkerCopy;
		nvrhi::TextureHandle m_DepthCopy;
		nvrhi::GraphicsPipelineHandle m_Pipeline;
		nvrhi::IFramebuffer* m_PipelineFramebuffer = nullptr;
	};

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
		// The HDR target and the reactive mask (one channel, the HDR target's size), with the depth attached read-only.
		REQUIRE(frame.TranslucentFramebuffer != nullptr);
		const nvrhi::FramebufferDesc& targets = frame.TranslucentFramebuffer->getDesc();
		REQUIRE(targets.colorAttachments.size() == 2);
		CHECK(targets.colorAttachments[0].texture == renderer.GetHDRTexture());
		REQUIRE(targets.colorAttachments[1].texture != nullptr);
		CHECK(targets.colorAttachments[1].texture->getDesc().format == nvrhi::Format::R8_UNORM);
		CHECK(targets.colorAttachments[1].texture->getDesc().width == renderer.GetHDRTexture()->getDesc().width);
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

	TEST_CASE("A pass's work lands in the frame: its commands in order, the scene's depth finished, its draw depth-tested into the HDR image")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddLitBox(scene, assets);
		// The triangle's depth 0.5 lies about 1.6 m away (near 0.8 m, reversed-Z): the box's face, 1.5 m away, is nearer and
		// hides it; the sky (depth 0) is farther.
		SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		camera.Near = 0.8f;
		camera.Projection = Math::PerspectiveReverseZ(camera.VerticalFOV, 1.0f, camera.Near, camera.Far);

		SceneRenderer without(ExactSpecification());
		without.SetViewportSize(c_Size, c_Size);
		REQUIRE(without.Render(scene, camera));
		ReadbackImage plain;
		REQUIRE(Renderer::ReadTexture(without.GetHDRTexture(), plain));

		DrawingEffectPass* pass = nullptr;
		REQUIRE(SceneEffectRegistry::Register("Tests.DrawingEffect", [&pass](const SceneEffectPassContext& context) -> Scope<ISceneEffectPass>
		{
			Scope<DrawingEffectPass> made = CreateScope<DrawingEffectPass>(context.Device);
			pass = made.get();
			return made;
		}));
		{
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(pass);
			REQUIRE(renderer.Render(scene, camera));
			CHECK(pass->Draws == 1);
			ReadbackImage image;
			ReadbackImage depth;
			ReadbackImage depthAtCompute;
			ReadbackImage marker;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			REQUIRE(Renderer::ReadTexture(renderer.GetDepthTexture(), depth));
			REQUIRE(Renderer::ReadTexture(pass->GetDepthCopy(), depthAtCompute));
			REQUIRE(Renderer::ReadTexture(pass->GetMarkerCopy(), marker));
			REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
			// Prepare's clear reached RecordCompute's copy: one command list, in the hooks' order.
			CHECK(GetPixelRGBA8(marker, 1, 1) == glm::u8vec4(0, 255, 0, 255));
			// The depth RecordCompute copied is the frame's finished depth.
			CHECK(depthAtCompute.Pixels == depth.Pixels);

			// Top half: red where the scene lies beyond depth 0.5, the scene's own pixel where it is nearer; the bottom half
			// is the frame without the pass.
			uint32_t covered = 0;
			uint32_t hidden = 0;
			for (uint32_t y = 0; y < c_Size; y++)
			{
				for (uint32_t x = 0; x < c_Size; x++)
				{
					CAPTURE(x);
					CAPTURE(y);
					const glm::vec4 pixel = GetHDRPixel(image, x, y);
					const glm::vec4 original = GetHDRPixel(plain, x, y);
					// The triangle's edges: the apex row and its slanted sides are left out (rasterization rules).
					const float ndcX = (static_cast<float>(x) + 0.5f) / c_Size * 2.0f - 1.0f;
					const float ndcY = 1.0f - (static_cast<float>(y) + 0.5f) / c_Size * 2.0f;
					const bool inside = ndcY > 0.02f && std::abs(ndcX) < (1.0f - ndcY) - 0.05f;
					const bool outside = ndcY < -0.02f || std::abs(ndcX) > (1.0f - ndcY) + 0.05f;
					const float sceneDepth = GetDepth(depth, x, y);
					if (inside && sceneDepth < 0.49f)
					{
						CHECK(pixel == glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
						covered++;
					}
					else if (outside || (inside && sceneDepth > 0.51f))
					{
						CHECK(pixel == original);
						hidden += inside ? 1 : 0;
					}
				}
			}
			CHECK(covered > 100);
			CHECK(hidden > 20);
			CHECK(renderer.GetStats().Effects.Instances == 1);

			// Statistics are the frame's own, never summed over frames; a resize hands the pass the new targets.
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().Effects.Instances == 1);
			renderer.SetViewportSize(c_Size / 2, c_Size / 2);
			REQUIRE(renderer.Render(scene, camera));
			CHECK(pass->Draws == 3);
			CHECK(pass->GetFrame().ViewportSize == glm::uvec2(c_Size / 2));
			CHECK(pass->GetFrame().TranslucentFramebuffer->getDesc().colorAttachments[0].texture == renderer.GetHDRTexture());
			CHECK(renderer.GetHDRTexture()->getDesc().width == c_Size / 2);
		}
		CHECK(SceneEffectRegistry::Unregister("Tests.DrawingEffect"));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Probe captures call no pass, HDR frames and lighting views are told to the passes, and every renderer and pass has its own")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddLitBox(scene, assets);
		const SceneCamera camera = LookAt(glm::vec3(2.0f, 2.0f, 3.0f), glm::vec3(0.0f));

		EffectPassLog log;
		ScopedEffectPass registration(log);
		EffectPassLog declining;
		declining.Prepares = false;
		REQUIRE(SceneEffectRegistry::Register("Tests.DecliningEffect", [&declining](const SceneEffectPassContext&) -> Scope<ISceneEffectPass>
		{
			declining.Passes++;
			return CreateScope<LoggingEffectPass>(declining);
		}));
		{
			SceneRenderer first(ExactSpecification());
			SceneRenderer second(ExactSpecification());
			CHECK(log.Passes == 2);
			CHECK(declining.Passes == 2);
			first.SetViewportSize(c_Size, c_Size);
			second.SetViewportSize(c_Size, c_Size);

			SceneRenderOptions capture;
			capture.ProbeCapture = true;
			capture.HDROutput = true;
			REQUIRE(first.Render(scene, camera, nullptr, capture));
			CHECK(log.Calls.empty());
			CHECK(declining.Calls.empty());
			CHECK(first.GetStats().Effects == SceneEffectStats());

			// Both passes are prepared and report; only the one that has work records it.
			SceneRenderOptions hdr;
			hdr.HDROutput = true;
			hdr.LightingView = SceneLightingView::Lighting;
			REQUIRE(second.Render(scene, camera, nullptr, hdr));
			CHECK(log.Calls == std::vector<std::string> { "Prepare", "RecordCompute", "DrawTranslucent", "ContributeStats" });
			CHECK(declining.Calls == std::vector<std::string> { "Prepare", "ContributeStats" });
			CHECK(log.Frame.HDROutput);
			CHECK(log.Frame.LightingView == SceneLightingView::Lighting);
			CHECK(second.GetStats().Effects.Instances == 6);
			log.Calls.clear();
			REQUIRE(first.Render(scene, camera));
			CHECK_FALSE(log.Frame.HDROutput);
			CHECK(log.Frame.LightingView == SceneLightingView::None);
			CHECK(first.GetStats().Effects.Instances == 6);
		}
		CHECK(SceneEffectRegistry::Unregister("Tests.DecliningEffect"));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
