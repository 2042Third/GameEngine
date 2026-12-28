#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/JobSystem.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <span>
#include <string>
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
		// compiling or waiting (also after a failure: GetGraphicsPipeline then tries once more and reports it). While `maxPending`
		// pipelines are on their way (GetPendingCount), a further one is not asked for yet: a later call does.
		bool PrepareGraphicsPipeline(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo, uint32_t maxPending = c_Unlimited);
		// The same for GetComputePipeline.
		bool PrepareComputePipeline(const nvrhi::ComputePipelineDesc& desc, uint32_t maxPending = c_Unlimited);
		static constexpr uint32_t c_Unlimited = UINT32_MAX;

		// Forgets every object, as in a program that just started: whoever holds one keeps it, and the next request makes another
		// (tests of what is there in time). Waits for the pipelines being compiled.
		void Clear();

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
		// Pipelines asked for with a Prepare function that no worker finished yet.
		uint32_t GetPendingCount() const;
		// Pipelines the main thread compiled or waited for, since the start: each held up a frame, or a renderer's construction.
		uint32_t GetWaitCount() const { return m_Waits; }
		// The shaders of the latest of them ("Scene/Mesh.vert + Scene/ForwardOpaque.frag"): what to prepare where there should be none.
		const std::string& GetLastWait() const { return m_LastWait; }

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
		// The Prepare functions, which count what is asked for ahead of its need; PipelineRequests::Create starts what is needed now.
		bool StartGraphics(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo, uint32_t maxPending);
		bool StartCompute(const nvrhi::ComputePipelineDesc& desc, uint32_t maxPending);
		friend class PipelineRequests;
		void CountWait(const nvrhi::ComputePipelineDesc& desc);
		void CountWait(const nvrhi::GraphicsPipelineDesc& desc);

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
		uint32_t m_Waits = 0;
		std::string m_LastWait;
	};

	// Pipelines asked for together, so that a pass names what it draws with in one place, for the frame that needs it and for what
	// prepares it: Create has all of them compiled side by side, on the workers and the calling thread, and returns once they are
	// there; Prepare asks for them and never waits. One after the other, the pipelines of a renderer took 2.9 s and those of a
	// level's first frame 5.3 s where the driver had none of them stored (First Person on the reference machine).
	class PipelineRequests
	{
	public:
		// What the requests are for. Those only prepared write no handle, so what they were gathered from may go before they do.
		enum class Purpose : uint8_t
		{
			Create = 0,
			Prepare
		};
		explicit PipelineRequests(Purpose purpose = Purpose::Create)
			: m_Purpose(purpose)
		{
		}

		// `outPipeline` receives the pipeline in Create, and stays where it is until then.
		void Add(const nvrhi::ComputePipelineDesc& desc, nvrhi::ComputePipelineHandle& outPipeline);
		void Add(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo, nvrhi::GraphicsPipelineHandle& outPipeline);
		// For what is only prepared: Create compiles it, and whoever draws with it asks the cache.
		void Add(const nvrhi::GraphicsPipelineDesc& desc, const nvrhi::FramebufferInfo& framebufferInfo);
		// For a pipeline that cannot be asked for (its shader is missing): Create returns false, and its handle stays null.
		void AddMissing() { m_Missing = true; }
		bool IsEmpty() const { return m_Compute.empty() && m_Graphics.empty(); }

		// Fills every handle (Purpose::Create). False where the device could not create one, whose handle is null.
		bool Create(PipelineCache& pipelines) const;
		// True once every pipeline is there. At most `maxPending` of the cache's pipelines are left waiting for a worker or
		// compiling at a time, so that a program goes on drawing meanwhile: the others are asked for by later calls.
		bool Prepare(PipelineCache& pipelines, uint32_t maxPending) const;
	private:
		struct ComputeRequest
		{
			nvrhi::ComputePipelineDesc Desc;
			nvrhi::ComputePipelineHandle* Pipeline = nullptr;
		};
		struct GraphicsRequest
		{
			nvrhi::GraphicsPipelineDesc Desc;
			nvrhi::FramebufferInfo Framebuffer;
			nvrhi::GraphicsPipelineHandle* Pipeline = nullptr;
		};

		Purpose m_Purpose;
		std::vector<ComputeRequest> m_Compute;
		std::vector<GraphicsRequest> m_Graphics;
		bool m_Missing = false;
	};

}
