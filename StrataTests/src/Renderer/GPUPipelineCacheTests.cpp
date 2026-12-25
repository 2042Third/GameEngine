#include <doctest/doctest.h>

#include "Renderer/SceneRendererTestUtils.h"

#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/ShaderLibrary.h"

#include <chrono>
#include <thread>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// A depth-only fullscreen pipeline: the smallest there is.
	nvrhi::GraphicsPipelineDesc DepthOnly()
	{
		nvrhi::GraphicsPipelineDesc desc;
		desc.VS = Renderer::GetShaderLibrary().Get("PostProcess/Fullscreen.vert");
		REQUIRE(desc.VS);
		desc.renderState.rasterState.setCullNone();
		return desc;
	}

	// What a frame can need that another frame does not: a masked, a blended, a glass and a double-sided mirrored surface, a sun
	// and a shadowed point light.
	void FillScene(SceneTestAssets& assets, Scene& scene)
	{
		MaterialProperties masked = UnlitColor(glm::vec4(1.0f, 0.5f, 0.2f, 1.0f));
		masked.AlphaMode = MaterialAlphaMode::Mask;
		MaterialProperties blended = UnlitColor(glm::vec4(0.2f, 0.5f, 1.0f, 0.5f));
		blended.AlphaMode = MaterialAlphaMode::Blend;
		MaterialProperties doubleSided;
		doubleSided.DoubleSided = true;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(masked), glm::vec3(-1.5f, 0.0f, 0.0f), "Masked");
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(blended), glm::vec3(0.0f, 0.0f, 1.0f), "Blended");
		Entity mirrored = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(doubleSided), glm::vec3(1.5f, 0.0f, 0.0f),
			"Mirrored");
		mirrored.GetComponent<TransformComponent>().Scale.x = -1.0f;
		mirrored.MarkModified<TransformComponent>();
		AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		Entity light = AddPointLight(scene, glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(1.0f), 500.0f, 10.0f);
		light.GetComponent<PointLightComponent>().CastShadows = true;
		light.MarkModified<PointLightComponent>();
	}

}

TEST_SUITE("GPU.Renderer.PipelineCache")
{
	TEST_CASE("One pipeline serves every request for its content")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		PipelineCache cache(gpu.GetNvrhiDevice());

		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = { nvrhi::BindingLayoutItem::Texture_SRV(0) };
		const nvrhi::BindingLayoutHandle first = cache.GetBindingLayout(layout);
		REQUIRE(first);
		CHECK(cache.GetBindingLayout(layout) == first);
		layout.bindings.push_back(nvrhi::BindingLayoutItem::Texture_UAV(0));
		CHECK(cache.GetBindingLayout(layout) != first);
		CHECK(cache.GetCreatedCounts().BindingLayouts == 2);

		nvrhi::GraphicsPipelineDesc desc = DepthOnly();
		const nvrhi::FramebufferInfo depth32 = nvrhi::FramebufferInfo().setDepthFormat(nvrhi::Format::D32);
		const nvrhi::GraphicsPipelineHandle pipeline = cache.GetGraphicsPipeline(desc, depth32);
		REQUIRE(pipeline);
		CHECK(cache.GetGraphicsPipeline(desc, depth32) == pipeline);
		// Another framebuffer's formats, and another state, are other pipelines.
		CHECK(cache.GetGraphicsPipeline(desc, nvrhi::FramebufferInfo().setDepthFormat(nvrhi::Format::D16)) != pipeline);
		desc.renderState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::Always);
		CHECK(cache.GetGraphicsPipeline(desc, depth32) != pipeline);
		CHECK(cache.GetCreatedCounts().GraphicsPipelines == 3);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A prepared pipeline is compiled once, on a worker")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		PipelineCache cache(gpu.GetNvrhiDevice());
		const nvrhi::GraphicsPipelineDesc desc = DepthOnly();
		const nvrhi::FramebufferInfo depth32 = nvrhi::FramebufferInfo().setDepthFormat(nvrhi::Format::D32);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (!cache.PrepareGraphicsPipeline(desc, depth32) && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		REQUIRE(cache.PrepareGraphicsPipeline(desc, depth32));
		const nvrhi::GraphicsPipelineHandle pipeline = cache.GetGraphicsPipeline(desc, depth32);
		CHECK(pipeline);
		CHECK(cache.GetCreatedCounts().GraphicsPipelines == 1);

		// One asked for while it is on its way is waited for, not made twice.
		nvrhi::GraphicsPipelineDesc other = desc;
		other.renderState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::Always);
		cache.PrepareGraphicsPipeline(other, depth32);
		CHECK(cache.GetGraphicsPipeline(other, depth32));
		CHECK(cache.GetCreatedCounts().GraphicsPipelines == 2);

		// A cache that goes while one is being compiled waits for it.
		{
			PipelineCache leaving(gpu.GetNvrhiDevice());
			leaving.PrepareGraphicsPipeline(desc, depth32);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A second renderer of a scene compiles nothing the first one did")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const Ref<Scene> scene = CreateRef<Scene>();
		FillScene(assets, *scene);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f));

		SceneRenderer first(ExactSpecification());
		first.SetViewportSize(c_SceneTestSize, c_SceneTestSize);
		const ReadbackImage expected = RenderToImage(first, *scene, camera);
		const PipelineCache::Counts before = Renderer::GetPipelines().GetCreatedCounts();
		SceneRenderer second(ExactSpecification());
		second.SetViewportSize(c_SceneTestSize, c_SceneTestSize);
		const ReadbackImage image = RenderToImage(second, *scene, camera);
		const PipelineCache::Counts& after = Renderer::GetPipelines().GetCreatedCounts();
		CHECK(after.GraphicsPipelines == before.GraphicsPipelines);
		CHECK(after.ComputePipelines == before.ComputePipelines);
		CHECK(after.BindingLayouts == before.BindingLayouts);
		CHECK(after.InputLayouts == before.InputLayouts);
		CHECK(after.ShaderSpecializations == before.ShaderSpecializations);
		CHECK(before.GraphicsPipelines > 0);
		CHECK(before.ComputePipelines > 0);
		CHECK(MaxDifference(image, expected) == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
