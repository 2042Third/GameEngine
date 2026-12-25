#include <doctest/doctest.h>

#include "Strata/Renderer/PipelineCache.h"

#include <functional>
#include <vector>

using namespace Strata;

TEST_SUITE("Renderer.PipelineCache")
{
	TEST_CASE("Pipelines that differ in one state are not the same")
	{
		const nvrhi::GraphicsPipelineDesc base;
		CHECK(PipelineCache::IsSame(base, nvrhi::GraphicsPipelineDesc()));
		// A field the comparison misses would hand a pass the pipeline of another one.
		const std::vector<std::function<void(nvrhi::GraphicsPipelineDesc&)>> changes = {
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.primType = nvrhi::PrimitiveType::LineList; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.patchControlPoints = 3; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.fillMode = nvrhi::RasterFillMode::Wireframe; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.cullMode = nvrhi::RasterCullMode::Front; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.frontCounterClockwise = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.depthClipEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.scissorEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.multisampleEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.antialiasedLineEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.depthBias = 1; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.depthBiasClamp = 1.0f; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.slopeScaledDepthBias = 1.0f; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.forcedSampleCount = 4; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.programmableSamplePositionsEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.conservativeRasterEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.quadFillEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.samplePositionsX[3] = 1; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.rasterState.samplePositionsY[3] = 1; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.depthTestEnable = false; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.depthWriteEnable = false; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.depthFunc = nvrhi::ComparisonFunc::Equal; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.stencilEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.stencilReadMask = 1; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.stencilWriteMask = 1; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.stencilRefValue = 1; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.dynamicStencilRef = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.frontFaceStencil.failOp = nvrhi::StencilOp::Zero; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.frontFaceStencil.depthFailOp = nvrhi::StencilOp::Zero; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.backFaceStencil.passOp = nvrhi::StencilOp::Zero; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.depthStencilState.backFaceStencil.stencilFunc = nvrhi::ComparisonFunc::Never; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.blendState.targets[1].blendEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.blendState.alphaToCoverageEnable = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.renderState.singlePassStereo.enabled = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.shadingRateState.enabled = true; },
			[](nvrhi::GraphicsPipelineDesc& desc) { desc.bindingLayouts.push_back(nullptr); },
		};
		for (size_t index = 0; index < changes.size(); index++)
		{
			CAPTURE(index);
			nvrhi::GraphicsPipelineDesc changed;
			changes[index](changed);
			CHECK_FALSE(PipelineCache::IsSame(base, changed));
			CHECK(PipelineCache::IsSame(changed, changed));
		}
	}

	TEST_CASE("Binding layouts that differ in one item are not the same")
	{
		nvrhi::BindingLayoutDesc base;
		base.visibility = nvrhi::ShaderType::Compute;
		base.bindings = { nvrhi::BindingLayoutItem::Texture_SRV(0), nvrhi::BindingLayoutItem::PushConstants(0, 16) };
		CHECK(PipelineCache::IsSame(base, nvrhi::BindingLayoutDesc(base)));
		const std::vector<std::function<void(nvrhi::BindingLayoutDesc&)>> changes = {
			[](nvrhi::BindingLayoutDesc& desc) { desc.visibility = nvrhi::ShaderType::All; },
			[](nvrhi::BindingLayoutDesc& desc) { desc.registerSpace = 1; },
			[](nvrhi::BindingLayoutDesc& desc) { desc.registerSpaceIsDescriptorSet = true; },
			[](nvrhi::BindingLayoutDesc& desc) { desc.bindings[0] = nvrhi::BindingLayoutItem::Texture_SRV(1); },
			[](nvrhi::BindingLayoutDesc& desc) { desc.bindings[0] = nvrhi::BindingLayoutItem::Texture_UAV(0); },
			[](nvrhi::BindingLayoutDesc& desc) { desc.bindings[1] = nvrhi::BindingLayoutItem::PushConstants(0, 32); },
			[](nvrhi::BindingLayoutDesc& desc) { desc.bindings.pop_back(); },
			[](nvrhi::BindingLayoutDesc& desc) { desc.bindingOffsets.shaderResource++; },
			[](nvrhi::BindingLayoutDesc& desc) { desc.bindingOffsets.sampler++; },
			[](nvrhi::BindingLayoutDesc& desc) { desc.bindingOffsets.constantBuffer++; },
			[](nvrhi::BindingLayoutDesc& desc) { desc.bindingOffsets.unorderedAccess++; },
		};
		for (size_t index = 0; index < changes.size(); index++)
		{
			CAPTURE(index);
			nvrhi::BindingLayoutDesc changed = base;
			changes[index](changed);
			CHECK_FALSE(PipelineCache::IsSame(base, changed));
		}
	}
}
