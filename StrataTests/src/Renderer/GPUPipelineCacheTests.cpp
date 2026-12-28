#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "TestHelpers.h"

#include "Strata/Core/JobSystem.h"
#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/PipelineCacheFile.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/ShaderLibrary.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <thread>
#include <vector>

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
		MaterialProperties glass;
		glass.Transmission = 0.8f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(glass), glm::vec3(0.0f, 1.2f, 0.0f), "Glass");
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
		// Input layouts by their attributes, and specialized shaders by the shader, the constant and its value.
		const nvrhi::ShaderHandle vertexShader = Renderer::GetShaderLibrary().Get("PostProcess/Fullscreen.vert");
		nvrhi::VertexAttributeDesc attribute;
		attribute.setName("POSITION").setFormat(nvrhi::Format::RGB32_FLOAT).setElementStride(12);
		const nvrhi::InputLayoutHandle positions = cache.GetInputLayout({ &attribute, 1 }, vertexShader);
		REQUIRE(positions);
		CHECK(cache.GetInputLayout({ &attribute, 1 }, vertexShader) == positions);
		attribute.setElementStride(16);
		CHECK(cache.GetInputLayout({ &attribute, 1 }, vertexShader) != positions);
		CHECK(cache.GetCreatedCounts().InputLayouts == 2);
		const nvrhi::ShaderHandle specialized = cache.GetShaderSpecialization(vertexShader, nvrhi::ShaderSpecialization::UInt32(0, 1));
		REQUIRE(specialized);
		CHECK(cache.GetShaderSpecialization(vertexShader, nvrhi::ShaderSpecialization::UInt32(0, 1)) == specialized);
		CHECK(cache.GetShaderSpecialization(vertexShader, nvrhi::ShaderSpecialization::UInt32(0, 2)) != specialized);
		CHECK(cache.GetShaderSpecialization(vertexShader, nvrhi::ShaderSpecialization::UInt32(1, 1)) != specialized);
		CHECK(cache.GetCreatedCounts().ShaderSpecializations == 3);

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
		constexpr uint32_t c_Workers = 2;
		ScopedJobSystem jobs(c_Workers, 1);
		PipelineCache cache(gpu.GetNvrhiDevice());
		const nvrhi::GraphicsPipelineDesc desc = DepthOnly();
		const nvrhi::FramebufferInfo depth32 = nvrhi::FramebufferInfo().setDepthFormat(nvrhi::Format::D32);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (!cache.PrepareGraphicsPipeline(desc, depth32) && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		REQUIRE(cache.PrepareGraphicsPipeline(desc, depth32));
		CHECK(cache.GetPrepareRequestCount() >= 2);
		CHECK(cache.GetGraphicsPipeline(desc, depth32));
		CHECK(cache.GetCreatedCounts().GraphicsPipelines == 1);

		// While every worker is busy nothing compiles: asking for one leaves the caller alone, however often.
		nvrhi::GraphicsPipelineDesc other = desc;
		other.renderState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::Always);
		std::atomic<uint32_t> busy = 0;
		std::atomic<bool> finish = false;
		std::vector<JobHandle> blockers;
		for (uint32_t worker = 0; worker < c_Workers; worker++)
		{
			blockers.push_back(JobSystem::Submit([&busy, &finish]()
			{
				busy++;
				finish.wait(false);
			}));
		}
		while (busy < c_Workers && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		const bool occupied = busy == c_Workers;
		CHECK(occupied);
		if (occupied)
		{
			CHECK_FALSE(cache.PrepareGraphicsPipeline(other, depth32));
			CHECK_FALSE(cache.PrepareGraphicsPipeline(other, depth32));
			// One asked for while it is on its way is not made twice.
			CHECK(cache.GetGraphicsPipeline(other, depth32));
			CHECK(cache.GetCreatedCounts().GraphicsPipelines == 2);
			CHECK(cache.PrepareGraphicsPipeline(other, depth32));

			// A cache that goes takes what waits for a worker with it.
			PipelineCache leaving(gpu.GetNvrhiDevice());
			CHECK_FALSE(leaving.PrepareGraphicsPipeline(desc, depth32));
		}
		finish = true;
		finish.notify_all();
		JobSystem::WaitAll(blockers);

		// And one that goes while a worker compiles waits for it; the main thread makes others meanwhile.
		{
			PipelineCache leaving(gpu.GetNvrhiDevice());
			for (const nvrhi::ComparisonFunc function : { nvrhi::ComparisonFunc::Never, nvrhi::ComparisonFunc::Less, nvrhi::ComparisonFunc::Equal,
				nvrhi::ComparisonFunc::Greater })
			{
				other.renderState.depthStencilState.setDepthFunc(function);
				leaving.PrepareGraphicsPipeline(other, depth32);
				CHECK(cache.GetGraphicsPipeline(other, depth32));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A prepared compute pipeline is compiled once, on a worker")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_Workers = 2;
		ScopedJobSystem jobs(c_Workers, 1);
		PipelineCache cache(gpu.GetNvrhiDevice());
		// One small pass, whose layouts hold a different number of textures it does not read: each another pipeline.
		const auto getPass = [&cache](uint32_t unused)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Compute;
			layout.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(0), nvrhi::BindingLayoutItem::Texture_SRV(2), nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::MotionBlurParameters)) };
			for (uint32_t texture = 0; texture < unused; texture++)
				layout.bindings.push_back(nvrhi::BindingLayoutItem::Texture_SRV(60 + texture));
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get("PostProcess/MotionBlurNeighbors.comp");
			REQUIRE(desc.CS);
			desc.bindingLayouts = { cache.GetBindingLayout(layout) };
			REQUIRE(desc.bindingLayouts[0]);
			return desc;
		};
		const nvrhi::ComputePipelineDesc desc = getPass(0);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (!cache.PrepareComputePipeline(desc) && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		REQUIRE(cache.PrepareComputePipeline(desc));
		CHECK(cache.GetPrepareRequestCount() >= 2);
		const nvrhi::ComputePipelineHandle pipeline = cache.GetComputePipeline(desc);
		CHECK(pipeline);
		CHECK(cache.GetComputePipeline(desc) == pipeline);
		CHECK(cache.GetCreatedCounts().ComputePipelines == 1);

		// While every worker is busy nothing compiles, and the caller goes on.
		const nvrhi::ComputePipelineDesc other = getPass(1);
		std::atomic<uint32_t> busy = 0;
		std::atomic<bool> finish = false;
		std::vector<JobHandle> blockers;
		for (uint32_t worker = 0; worker < c_Workers; worker++)
		{
			blockers.push_back(JobSystem::Submit([&busy, &finish]()
			{
				busy++;
				finish.wait(false);
			}));
		}
		while (busy < c_Workers && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		const bool occupied = busy == c_Workers;
		CHECK(occupied);
		if (occupied)
		{
			CHECK_FALSE(cache.PrepareComputePipeline(other));
			CHECK_FALSE(cache.PrepareComputePipeline(other));
			// One asked for while it is on its way is not made twice.
			CHECK(cache.GetComputePipeline(other));
			CHECK(cache.GetCreatedCounts().ComputePipelines == 2);
			CHECK(cache.PrepareComputePipeline(other));

			// A cache that goes takes what waits for a worker with it.
			PipelineCache leaving(gpu.GetNvrhiDevice());
			CHECK_FALSE(leaving.PrepareComputePipeline(desc));
		}
		finish = true;
		finish.notify_all();
		JobSystem::WaitAll(blockers);

		// And one that goes while a worker compiles waits for it; the main thread makes others meanwhile.
		{
			PipelineCache leaving(gpu.GetNvrhiDevice());
			for (uint32_t unused = 2; unused < 6; unused++)
			{
				leaving.PrepareComputePipeline(getPass(unused));
				CHECK(cache.GetComputePipeline(getPass(unused)));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Pipelines asked for together are compiled side by side, and prepared a few at a time")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_Workers = 2;
		ScopedJobSystem jobs(c_Workers, 1);
		PipelineCache cache(gpu.GetNvrhiDevice());
		const nvrhi::FramebufferInfo depth32 = nvrhi::FramebufferInfo().setDepthFormat(nvrhi::Format::D32);
		constexpr std::array c_Functions = { nvrhi::ComparisonFunc::Never, nvrhi::ComparisonFunc::Less, nvrhi::ComparisonFunc::Equal,
			nvrhi::ComparisonFunc::Greater, nvrhi::ComparisonFunc::Always };
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(0), nvrhi::BindingLayoutItem::Texture_SRV(2), nvrhi::BindingLayoutItem::Texture_UAV(0),
			nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::MotionBlurParameters)) };
		nvrhi::ComputePipelineDesc computeDesc;
		computeDesc.CS = Renderer::GetShaderLibrary().Get("PostProcess/MotionBlurNeighbors.comp");
		REQUIRE(computeDesc.CS);
		computeDesc.bindingLayouts = { cache.GetBindingLayout(layout) };

		nvrhi::ComputePipelineHandle compute;
		std::array<nvrhi::GraphicsPipelineHandle, c_Functions.size()> graphics;
		PipelineRequests requests;
		CHECK(requests.IsEmpty());
		CHECK(requests.Create(cache)); // Nothing to make
		requests.Add(computeDesc, compute);
		for (size_t index = 0; index < c_Functions.size(); index++)
		{
			nvrhi::GraphicsPipelineDesc desc = DepthOnly();
			desc.renderState.depthStencilState.setDepthFunc(c_Functions[index]);
			requests.Add(desc, depth32, graphics[index]);
		}
		CHECK_FALSE(requests.IsEmpty());

		// While every worker is busy: what is prepared waits for one, two at a time, and the caller for nothing.
		std::atomic<uint32_t> busy = 0;
		std::atomic<bool> finish = false;
		std::vector<JobHandle> blockers;
		for (uint32_t worker = 0; worker < c_Workers; worker++)
		{
			blockers.push_back(JobSystem::Submit([&busy, &finish]()
			{
				busy++;
				finish.wait(false);
			}));
		}
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (busy < c_Workers && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		CHECK(busy == c_Workers);
		if (busy == c_Workers)
		{
			CHECK_FALSE(requests.Prepare(cache, 2));
			CHECK_FALSE(requests.Prepare(cache, 2));
			CHECK(cache.GetPendingCount() == 2);
			CHECK_FALSE(compute); // Create alone fills the handles
		}
		finish = true;
		finish.notify_all();
		JobSystem::WaitAll(blockers);
		bool ready = false;
		while (!ready && std::chrono::steady_clock::now() < deadline)
		{
			ready = requests.Prepare(cache, 2);
			CHECK(cache.GetPendingCount() <= 2);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		CHECK(ready);
		CHECK(cache.GetPendingCount() == 0);
		CHECK(cache.GetWaitCount() == 0);

		// What was prepared is there: nothing holds up the caller.
		CHECK(requests.Create(cache));
		CHECK(cache.GetWaitCount() == 0);
		CHECK(compute);
		for (const nvrhi::GraphicsPipelineHandle& pipeline : graphics)
			CHECK(pipeline);
		CHECK(cache.GetCreatedCounts().GraphicsPipelines == c_Functions.size());
		CHECK(cache.GetCreatedCounts().ComputePipelines == 1);

		// What was not is waited for, each once, and made once.
		PipelineCache other(gpu.GetNvrhiDevice());
		CHECK(requests.Create(other));
		CHECK(other.GetWaitCount() <= c_Functions.size() + 1);
		CHECK(other.GetCreatedCounts().GraphicsPipelines == c_Functions.size());
		CHECK(other.GetCreatedCounts().ComputePipelines == 1);
		// One whose shader is missing takes nothing from the others.
		compute = nullptr;
		requests.AddMissing();
		CHECK_FALSE(requests.Create(other));
		CHECK(compute);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What the driver compiled is kept in a file once nothing new comes, and when the program ends")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(2, 1);
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("PipelineCacheFile");
		const std::filesystem::path path = directory / "Pipelines.cache";
		// Pipelines no other test makes: each a layout of its own.
		static uint32_t s_Unused = 0;
		PipelineCache cache(gpu.GetNvrhiDevice());
		const auto compileAnother = [&cache]()
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Compute;
			layout.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(0), nvrhi::BindingLayoutItem::Texture_SRV(2), nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::PushConstants(1, sizeof(RenderData::MotionBlurParameters)) };
			s_Unused++;
			for (uint32_t texture = 0; texture < s_Unused; texture++)
				layout.bindings.push_back(nvrhi::BindingLayoutItem::Texture_SRV(80 + texture));
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get("PostProcess/MotionBlurNeighbors.comp");
			REQUIRE(desc.CS);
			desc.bindingLayouts = { cache.GetBindingLayout(layout) };
			REQUIRE(cache.GetComputePipeline(desc));
		};
		const size_t before = gpu.GetDevice().GetPipelineCacheSize();
		PipelineCacheSaver saver(gpu.GetDevice(), path);
		// Nothing new: no file, however long it runs.
		for (uint32_t look = 0; look < 4; look++)
		{
			saver.Update(look * 2.0 * PipelineCacheSaver::c_Interval);
			JobSystem::Wait(JobSystem::SubmitIO([] {}));
		}
		saver.Flush();
		CHECK_FALSE(std::filesystem::exists(path));

		compileAnother();
		const size_t after = gpu.GetDevice().GetPipelineCacheSize();
		if (before == 0 || after == before)
		{
			MESSAGE("skipped: a driver that gives its pipeline cache's data");
			return;
		}
		// The device names itself in the data, and what was compiled is in it.
		const std::vector<uint8_t> data = gpu.GetDevice().GetPipelineCacheData();
		CHECK(data.size() == after);

		// One look finds something new, the next that nothing followed.
		double time = 100.0;
		saver.Update(time);
		CHECK_FALSE(std::filesystem::exists(path));
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (!std::filesystem::exists(path) && std::chrono::steady_clock::now() < deadline)
		{
			time += PipelineCacheSaver::c_Interval;
			saver.Update(time);
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		saver.Flush(); // Waits for the job
		CHECK(PipelineCacheFile::Read(path).size() == after);

		// The end of the program writes what no look had settled on.
		compileAnother();
		saver.Flush();
		CHECK(PipelineCacheFile::Read(path).size() == gpu.GetDevice().GetPipelineCacheSize());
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
