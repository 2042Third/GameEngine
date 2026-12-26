#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/JobSystem.h"

#include <nvrhi/nvrhi.h>

#include <span>
#include <utility>
#include <vector>

namespace Strata
{

	// The device's pipelines and what they are made from (binding layouts, input layouts, specialized shaders), one of each
	// content for every renderer: a second renderer of a scene (another editor view, a mirrored view, a thumbnail) compiles
	// nothing the first one did. Compiling a forward pipeline takes the driver 5 to 7 ms on the reference machine.
	//
	// Binding layouts are shared because NVRHI's validation compares the layouts of a pipeline and of the sets bound with it by
	// their address. What is made stays until the renderer shuts down, also when its renderer goes: another often follows that needs
	// the same (a project opened again, a thumbnail, a mirror that comes back).
	//
	// Main thread only. The Prepare functions alone compile on a worker, whose job touches nothing but the device.
	class PipelineCache
	{
	public:
		explicit PipelineCache(nvrhi::IDevice* device);
		// Waits for the pipelines being compiled.
		~PipelineCache();

		PipelineCache(const PipelineCache&) = delete;
		PipelineCache& operator=(const PipelineCache&) = delete;

		// Each returns null where the device fails to create the object, and tries again the next time it is asked.
		nvrhi::BindingLayoutHandle GetBindingLayout(const nvrhi::BindingLayoutDesc& desc);
		nvrhi::InputLayoutHandle GetInputLayout(std::span<const nvrhi::VertexAttributeDesc> attributes, nvrhi::IShader* vertexShader);
		nvrhi::ShaderHandle GetShaderSpecialization(nvrhi::IShader* shader, const nvrhi::ShaderSpecialization& constant);
		nvrhi::ComputePipelineHandle GetComputePipeline(const nvrhi::ComputePipelineDesc& desc);
		// A pipeline fits every framebuffer of the same formats and sample counts, whatever its size. One that is being prepared is
		// waited for.
		nvrhi::GraphicsPipelineHandle GetGraphicsPipeline(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo);

		// Has the pipeline compiled on a worker, unless it is there or on its way. True once GetGraphicsPipeline returns without
		// compiling or waiting (also after a failure: GetGraphicsPipeline then tries once more and reports it).
		bool PrepareGraphicsPipeline(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo);
		// The same for GetComputePipeline.
		bool PrepareComputePipeline(const nvrhi::ComputePipelineDesc& desc);

		// What was created since the start, for tests and the pictures of what a renderer costs: requests a cached object answered
		// are not counted.
		struct Counts
		{
			uint32_t GraphicsPipelines = 0;
			uint32_t ComputePipelines = 0;
			uint32_t BindingLayouts = 0;
			uint32_t InputLayouts = 0;
			uint32_t ShaderSpecializations = 0;
		};
		const Counts& GetCreatedCounts() const { return m_Created; }
		// The two Prepare functions' calls since the start, whatever answered them: whether something prepared at all.
		uint64_t GetPrepareRequestCount() const { return m_PrepareRequests; }

		// Whether two pipelines of these descriptions are the same (exposed for tests: a field this misses would hand a pass
		// another pass's pipeline).
		static bool IsSame(const nvrhi::GraphicsPipelineDesc& a, const nvrhi::GraphicsPipelineDesc& b);
		static bool IsSame(const nvrhi::BindingLayoutDesc& a, const nvrhi::BindingLayoutDesc& b);
	private:
		struct GraphicsEntry
		{
			nvrhi::GraphicsPipelineDesc Desc; // Holds its shaders and layouts, so that their addresses stay theirs
			nvrhi::FramebufferInfo Framebuffer;
			Ref<nvrhi::GraphicsPipelineHandle> Pipeline; // Written by the job until it completed
			JobHandle Job;
		};

		struct ComputeEntry
		{
			nvrhi::ComputePipelineDesc Desc;
			Ref<nvrhi::ComputePipelineHandle> Pipeline; // Written by the job until it completed
			JobHandle Job;
		};

		struct SpecializationEntry
		{
			nvrhi::ShaderHandle Base;
			uint32_t ConstantID = 0;
			uint32_t Value = 0;
			nvrhi::ShaderHandle Shader;
		};

		struct InputLayoutEntry
		{
			std::vector<nvrhi::VertexAttributeDesc> Attributes;
			nvrhi::InputLayoutHandle Layout;
		};

		GraphicsEntry* FindGraphics(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo);
		ComputeEntry* FindCompute(const nvrhi::ComputePipelineDesc& desc);

		nvrhi::IDevice* m_Device;
		// Searched from the front: a few hundred entries told apart by their first pointers, and renderers keep what they were
		// given, so a frame that needs nothing new never searches.
		std::vector<GraphicsEntry> m_GraphicsPipelines;
		std::vector<ComputeEntry> m_ComputePipelines;
		std::vector<std::pair<nvrhi::BindingLayoutDesc, nvrhi::BindingLayoutHandle>> m_BindingLayouts;
		std::vector<InputLayoutEntry> m_InputLayouts;
		std::vector<SpecializationEntry> m_Specializations;
		Counts m_Created;
		uint64_t m_PrepareRequests = 0;
	};

}
