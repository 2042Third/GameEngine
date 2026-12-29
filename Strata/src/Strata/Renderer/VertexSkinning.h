#pragma once

#include "Strata/Core/Base.h"

#include <nvrhi/nvrhi.h>

#include <cstdint>
#include <span>

namespace Strata
{

	class GeometryPool;
	class PipelineRequests;

	// A skinned mesh's vertices to be posed into a range of the geometry pool's static arena.
	struct VertexSkinJob
	{
		static constexpr uint32_t c_BindPose = ~0u;

		uint32_t SourceVertex = 0;      // The mesh's first vertex in the skinned arena (GeometryAllocation::FirstVertex)
		uint32_t DestinationVertex = 0; // The range's in the static arena
		uint32_t VertexCount = 0;
		uint32_t Palette = c_BindPose;  // The pose's first joint in the palettes, or c_BindPose: the vertices are copied as they are
	};

	// The part of a job from its vertex `first` on that one dispatch takes: every device runs 65,535 work groups in one.
	VertexSkinJob GetDispatchPart(const VertexSkinJob& job, uint32_t first);

	// Skins vertices with a compute shader (RayTracing/SkinVertices.comp) where the view's draws skin them in the vertex shader:
	// for whatever needs the posed triangles themselves, as rays do. The results are what a mesh without a skin has in the static
	// arena, in the instance's local space. Runs on every device. Main thread only.
	class VertexSkinning
	{
	public:
		// Null when the device makes one of its objects not.
		static Ref<const VertexSkinning> Create();
		// Makes the layout and asks for the pipeline: for whoever has more to compile beside it, or only prepares it.
		void AddPipelines(PipelineRequests& pipelines);
		bool IsComplete() const { return m_Layout && m_Pipeline; }

		// The set Record reads and writes through: the pool's buffers and the palettes (RenderSceneGPU::GetPaletteBuffer, or any
		// buffer of RenderData::AffineTransform). To be described anew when one of them was replaced.
		static nvrhi::BindingSetDesc DescribeBindings(const GeometryPool& pool, nvrhi::IBuffer* palettes);
		nvrhi::IBindingLayout* GetLayout() const { return m_Layout; }

		// Records the jobs, whose destinations must not overlap: they run side by side. What reads the results afterwards through
		// the command list waits for them.
		void Record(nvrhi::ICommandList* commandList, const GeometryPool& pool, nvrhi::IBindingSet* bindings, std::span<const VertexSkinJob> jobs) const;
	private:
		nvrhi::BindingLayoutHandle m_Layout;
		nvrhi::ComputePipelineHandle m_Pipeline;
	};

}
