#include "stpch.h"
#include "Strata/Renderer/SceneRendererGlobalIllumination.h"

#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/ShaderLibrary.h"

#include <initializer_list>

// What global illumination's passes bind, and their pipelines. A pass's binding layout follows from its first binding set (every set
// of a pass holds the same items), so the sets are described in one place for the frames that make them of the renderer's textures
// and for what compiles the pipelines before there are any (SceneRenderer::PreparePipelines): a set's items are the same with null
// in the place of every texture and buffer.

namespace Strata
{

	namespace
	{

		// A compute layout holding exactly a binding set's items. Every constant buffer of these passes is volatile.
		nvrhi::BindingLayoutHandle GetLayoutFor(const nvrhi::BindingSetDesc& set)
		{
			nvrhi::BindingLayoutDesc desc;
			desc.visibility = nvrhi::ShaderType::Compute;
			for (const nvrhi::BindingSetItem& item : set.bindings)
			{
				nvrhi::BindingLayoutItem layoutItem = {};
				layoutItem.slot = item.slot;
				layoutItem.type = item.type == nvrhi::ResourceType::ConstantBuffer ? nvrhi::ResourceType::VolatileConstantBuffer : item.type;
				layoutItem.size = item.type == nvrhi::ResourceType::PushConstants ? static_cast<uint16_t>(item.range.byteSize) : uint16_t(1);
				desc.bindings.push_back(layoutItem);
			}
			return Renderer::GetPipelines().GetBindingLayout(desc);
		}

		// The voxelizer's layouts: the GI's constants (b1) and push constants (b2), the scene's instances and tables, the geometry
		// pool, the frame's work; the level's textures, the scratch, the tiles and (but in the tiles' layout) their arguments.
		nvrhi::BindingLayoutHandle GetVoxelLayout(bool tileArguments)
		{
			nvrhi::BindingLayoutDesc desc;
			desc.visibility = nvrhi::ShaderType::Compute;
			desc.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(1),
				nvrhi::BindingLayoutItem::PushConstants(2, sizeof(RenderData::VoxelPassParameters)),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(30),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(31),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(32),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(33),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(34),
				nvrhi::BindingLayoutItem::RawBuffer_SRV(35),
				nvrhi::BindingLayoutItem::RawBuffer_SRV(36),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(37),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(38),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(39),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::Texture_UAV(1),
				nvrhi::BindingLayoutItem::Texture_UAV(2),
				nvrhi::BindingLayoutItem::RawBuffer_UAV(3),
				nvrhi::BindingLayoutItem::StructuredBuffer_UAV(4),
				nvrhi::BindingLayoutItem::RawBuffer_UAV(6),
				nvrhi::BindingLayoutItem::Texture_UAV(7)
			};
			if (tileArguments)
				desc.bindings.push_back(nvrhi::BindingLayoutItem::RawBuffer_UAV(5));
			return Renderer::GetPipelines().GetBindingLayout(desc);
		}

		// The dynamic layer's: the frame's bricks and boxes, a level's textures and what its bricks held.
		nvrhi::BindingLayoutHandle GetMoverLayout()
		{
			nvrhi::BindingLayoutDesc desc;
			desc.visibility = nvrhi::ShaderType::Compute;
			desc.bindings = {
				nvrhi::BindingLayoutItem::VolatileConstantBuffer(1),
				nvrhi::BindingLayoutItem::PushConstants(2, sizeof(RenderData::VoxelMoverPassParameters)),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0),
				nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
				nvrhi::BindingLayoutItem::Texture_UAV(0),
				nvrhi::BindingLayoutItem::Texture_UAV(1),
				nvrhi::BindingLayoutItem::Texture_UAV(2),
				nvrhi::BindingLayoutItem::RawBuffer_UAV(3),
				nvrhi::BindingLayoutItem::Texture_UAV(4)
			};
			return Renderer::GetPipelines().GetBindingLayout(desc);
		}

	}

	bool SceneRenderer::GlobalIlluminationResources::AddPipelines(PipelineRequests& pipelines, nvrhi::IBuffer* frameConstants, nvrhi::ISampler* linearClamp)
	{
		VoxelLayout = GetVoxelLayout(true);
		TilesLayout = GetVoxelLayout(false);
		MoverLayout = GetMoverLayout();
		if (!VoxelLayout || !TilesLayout || !MoverLayout)
			return false;
		AddComputePipeline(pipelines, "GI/VoxelTriangles.comp", VoxelLayout, TrianglesPipeline);
		AddComputePipeline(pipelines, "GI/VoxelTiles.comp", TilesLayout, TilesPipeline);
		AddComputePipeline(pipelines, "GI/VoxelFill.comp", VoxelLayout, FillPipeline);
		AddComputePipeline(pipelines, "GI/VoxelFinalize.comp", VoxelLayout, FinalizePipeline);
		AddComputePipeline(pipelines, "GI/VoxelMovers.comp", MoverLayout, MoverPipeline);
		bool complete = true;
		VisitLightSets(frameConstants, linearClamp, Renderer::GetBlackCubeTexture(),
			[&](Pass GlobalIlluminationResources::* member, const nvrhi::BindingSetDesc& set, const char* shader, bool)
		{
			Pass& pass = this->*member;
			if (pass.Layout)
				return;
			pass.Layout = GetLayoutFor(set);
			complete = complete && pass.Layout;
			AddComputePipeline(pipelines, shader, pass.Layout, pass.Pipeline);
		});
		return complete;
	}

	bool SceneRenderer::GlobalIlluminationResources::AddRayPipelines(PipelineRequests& pipelines, const nvrhi::BindingLayoutVector& sceneLayouts)
	{
		bool complete = true;
		VisitRaySets([&](Pass GlobalIlluminationResources::* member, const nvrhi::BindingSetDesc& set, const char* shader, bool traces)
		{
			Pass& pass = this->*member;
			if (pass.Layout)
				return;
			pass.Layout = GetLayoutFor(set);
			pass.Traces = traces;
			complete = complete && pass.Layout;
			if (!traces || !pass.Layout)
			{
				AddComputePipeline(pipelines, shader, pass.Layout, pass.Pipeline);
				return;
			}
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get(shader);
			ST_CORE_VERIFY(desc.CS, "SceneRenderer: shader {} is missing", shader);
			desc.bindingLayouts = sceneLayouts;
			desc.bindingLayouts.push_back(pass.Layout);
			pipelines.Add(desc, pass.Pipeline);
		});
		return complete;
	}

	void SceneRenderer::GlobalIlluminationResources::DescribeOnly(const GlobalIlluminationLayout& layout)
	{
		Layout = layout;
		Levels.resize(layout.Levels.size());
		Cascades.resize(layout.Cascades.size());
		if (layout.Cascades.size() > 1)
			Near.Cascades.resize(layout.NearProbes.Cascades.size());
	}

	void SceneRenderer::GlobalIlluminationResources::VisitLightSets(nvrhi::IBuffer* frameConstants, nvrhi::ISampler* linearClamp, nvrhi::ITexture* environment,
		const SetVisitor& visit) const
	{
		const uint32_t levels = static_cast<uint32_t>(Levels.size());
		const uint32_t cascades = static_cast<uint32_t>(Cascades.size());
		nvrhi::ITexture* black = Renderer::GetBlack3DTexture();
		nvrhi::ITexture* zeroUint = Renderer::GetZero3DUintTexture();
		// What every light pass reads: the frame's and the GI's constants, the push constants, the sky, the levels' material
		// and normal (and, for the march, radiance).
		// The near cascades' passes push GINearProbePassParameters, the field's GIProbePassParameters.
		const auto common = [&](bool radiance, uint32_t pushBytes = sizeof(RenderData::GIProbePassParameters))
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(0, frameConstants),
				nvrhi::BindingSetItem::ConstantBuffer(1, ConstantBuffer),
				nvrhi::BindingSetItem::PushConstants(2, pushBytes),
				nvrhi::BindingSetItem::Texture_SRV(6, environment),
				nvrhi::BindingSetItem::Sampler(8, linearClamp),
				nvrhi::BindingSetItem::Sampler(12, RepeatSampler)
			};
			const auto add3D = [&](uint32_t slot, nvrhi::ITexture* texture)
			{
				desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(slot, texture ? texture : black, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
					nvrhi::TextureDimension::Texture3D));
			};
			for (uint32_t level = 0; level < RenderData::c_GIMaxVoxelLevels; level++)
			{
				const bool present = level < levels;
				add3D(41 + level, present ? Levels[level].Material.Get() : nullptr);
				add3D(45 + level, present ? Levels[level].Normal.Get() : nullptr);
				if (radiance)
					add3D(49 + level, present ? Levels[level].Radiance.Get() : nullptr);
				// The marches' cell variants (Include/GIMarch.slang's ST_GI_CELL_MARCH) read the levels' cells.
				// A level the layout lacks binds the unsigned placeholder: the cells are declared Texture3D<uint4>, and a view's numeric
				// type must match the shader's.
				if (radiance && Layout.Cells)
					desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(67 + level, present ? Levels[level].Cells.Get() : zeroUint,
						nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D));
			}
			return desc;
		};
		const auto add3D = [&](nvrhi::BindingSetDesc& desc, uint32_t slot, nvrhi::ITexture* texture)
		{
			desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(slot, texture ? texture : black, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
				nvrhi::TextureDimension::Texture3D));
		};
		const auto addUAV = [](nvrhi::BindingSetDesc& desc, uint32_t slot, nvrhi::ITexture* texture)
		{
			desc.bindings.push_back(nvrhi::BindingSetItem::Texture_UAV(slot, texture, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
				nvrhi::TextureDimension::Texture3D));
		};
		for (uint32_t level = 0; level < levels; level++)
		{
			nvrhi::BindingSetDesc desc = common(false);
			add3D(desc, 53, Levels[level].Emission);
			// Re-injection reads the field the frame before left through Include/GIField.slang: its constants (b3), its faces
			// (that frame's alone, not the history's), cascade 0's validity, its probes' depth moments and voxel levels 0-2 for the
			// gather's visibility.
			desc.bindings.push_back(nvrhi::BindingSetItem::ConstantBuffer(3, PreviousFieldBuffer));
			add3D(desc, 35, FrameField);
			add3D(desc, 37, Cascades.front().Validity);
			for (uint32_t fieldLevel = 0; fieldLevel < 3; fieldLevel++)
				add3D(desc, 38 + fieldLevel, fieldLevel < levels ? Levels[fieldLevel].Material.Get() : nullptr);
			add3D(desc, 54, FieldDepth);
			addUAV(desc, 0, Levels[level].Radiance);
			desc.bindings.push_back(nvrhi::BindingSetItem::RawBuffer_UAV(7, Counters));
			visit(&GlobalIlluminationResources::Inject, desc, "GI/VoxelInject.comp", false);
		}
		for (uint32_t level = 1; level < levels; level++)
		{
			nvrhi::BindingSetDesc desc = common(false);
			add3D(desc, 49, Levels[level - 1].Radiance);
			addUAV(desc, 0, Levels[level].Radiance);
			visit(&GlobalIlluminationResources::Downsample, desc, "GI/VoxelDownsample.comp", false);
		}
		for (uint32_t k = 0; k < cascades; k++)
		{
			const Cascade& cascade = Cascades[k];
			nvrhi::BindingSetDesc validity = common(false);
			addUAV(validity, 0, cascade.Validity);
			validity.bindings.push_back(nvrhi::BindingSetItem::RawBuffer_UAV(7, Counters));
			visit(&GlobalIlluminationResources::Validity, validity, "GI/ProbeValidity.comp", false);
			const bool top = k + 1 == cascades;
			if (!top)
			{
				nvrhi::BindingSetDesc weights = common(false);
				add3D(weights, 56, cascade.Validity);
				add3D(weights, 57, Cascades[k + 1].Validity);
				addUAV(weights, 0, cascade.WeightsA);
				addUAV(weights, 1, cascade.WeightsB);
				visit(&GlobalIlluminationResources::Weights, weights, "GI/ProbeWeights.comp", false);
			}
			if (k == 0)
				continue; // FieldReduce marches cascade 0
			nvrhi::BindingSetDesc march = common(true);
			add3D(march, 57, cascade.Validity);
			add3D(march, 58, top ? nullptr : cascade.WeightsA.Get());
			add3D(march, 59, top ? nullptr : cascade.WeightsB.Get());
			add3D(march, 60, top ? nullptr : Cascades[k + 1].Atlas.Get());
			addUAV(march, 0, cascade.Atlas);
			visit(&GlobalIlluminationResources::March, march, Layout.Cells ? "GI/CascadeMarchCells.comp" : "GI/CascadeMarch.comp", false);
		}
		nvrhi::BindingSetDesc reduce = common(true);
		const bool single = cascades == 1;
		add3D(reduce, 57, Cascades.front().Validity);
		add3D(reduce, 58, single ? nullptr : Cascades.front().WeightsA.Get());
		add3D(reduce, 59, single ? nullptr : Cascades.front().WeightsB.Get());
		add3D(reduce, 60, single ? nullptr : Cascades[1].Atlas.Get());
		addUAV(reduce, 0, Field);
		addUAV(reduce, 1, FieldDepth);
		addUAV(reduce, 2, FieldIrradiance);
		addUAV(reduce, 3, FieldHistory);
		addUAV(reduce, 4, FrameField);
		addUAV(reduce, 5, FieldMean);
		addUAV(reduce, 6, FieldIrradianceMean);
		addUAV(reduce, 7, FieldBound);
		reduce.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(61, HistoryRegions));
		visit(&GlobalIlluminationResources::Reduce, reduce, Layout.Cells ? "GI/FieldReduceCells.comp" : "GI/FieldReduce.comp", false);
		// The near cascades' sets, in their own passes (near cascade k's validity and weights set k, its march's k - 1, the
		// finest's reduce 0): each one's parents are the next near cascade's probes, the last's the top cascade's.
		const NearProbeTextures& nearTextures = Near;
		constexpr uint32_t c_NearPushBytes = sizeof(RenderData::GINearProbePassParameters);
		if (cascades > 1 && nearTextures.Cascades.size() + 1 == cascades)
		{
			const size_t nearCount = nearTextures.Cascades.size();
			for (size_t k = 0; k < nearCount; k++)
			{
				const Cascade& cascade = nearTextures.Cascades[k];
				const Cascade& parent = k + 1 < nearCount ? nearTextures.Cascades[k + 1] : Cascades.back();
				nvrhi::BindingSetDesc nearValidity = common(false, c_NearPushBytes);
				addUAV(nearValidity, 0, cascade.Validity);
				nearValidity.bindings.push_back(nvrhi::BindingSetItem::RawBuffer_UAV(7, Counters));
				visit(&GlobalIlluminationResources::NearValidity, nearValidity, "GI/ProbeValidityNear.comp", false);
				nvrhi::BindingSetDesc nearWeights = common(false, c_NearPushBytes);
				add3D(nearWeights, 56, cascade.Validity);
				add3D(nearWeights, 57, parent.Validity);
				addUAV(nearWeights, 0, cascade.WeightsA);
				addUAV(nearWeights, 1, cascade.WeightsB);
				visit(&GlobalIlluminationResources::NearWeights, nearWeights, "GI/ProbeWeightsNear.comp", false);
				if (k == 0)
					continue; // The finest near cascade's rays go straight into its field (the reduce below)
				nvrhi::BindingSetDesc march = common(true, c_NearPushBytes);
				add3D(march, 57, cascade.Validity);
				add3D(march, 58, cascade.WeightsA);
				add3D(march, 59, cascade.WeightsB);
				add3D(march, 60, parent.Atlas);
				addUAV(march, 0, cascade.Atlas);
				visit(&GlobalIlluminationResources::NearMarch, march, Layout.Cells ? "GI/CascadeMarchNearCells.comp" : "GI/CascadeMarchNear.comp", false);
			}
			const Cascade& finest = nearTextures.Cascades.front();
			nvrhi::BindingSetDesc nearReduce = common(true, c_NearPushBytes);
			add3D(nearReduce, 57, finest.Validity);
			add3D(nearReduce, 58, finest.WeightsA);
			add3D(nearReduce, 59, finest.WeightsB);
			// The finest near cascade's parents: the next near cascade, or the top cascade where it is the only one. No layout has one
			// near cascade today (Ultra has the field's count less one, three: GlobalIlluminationLayout.cpp), so the second form runs in
			// no test; it is the last near cascade's own binding (CascadeMarchNear below), which Ultra's tests run.
			add3D(nearReduce, 60, nearCount > 1 ? nearTextures.Cascades[1].Atlas.Get() : Cascades.back().Atlas.Get());
			addUAV(nearReduce, 0, nearTextures.Field);
			addUAV(nearReduce, 1, nearTextures.Depth);
			addUAV(nearReduce, 2, nearTextures.Irradiance);
			addUAV(nearReduce, 3, nearTextures.History);
			addUAV(nearReduce, 4, nearTextures.Unused);
			addUAV(nearReduce, 5, nearTextures.FieldMean);
			addUAV(nearReduce, 6, nearTextures.IrradianceMean);
			nearReduce.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(61, HistoryRegions));
			visit(&GlobalIlluminationResources::NearReduce, nearReduce, Layout.Cells ? "GI/FieldReduceNearCells.comp" : "GI/FieldReduceNear.comp", false);
		}
	}

	void SceneRenderer::GlobalIlluminationResources::VisitRaySets(const SetVisitor& visit) const
	{
		nvrhi::ITexture* black = Renderer::GetBlack3DTexture();
		const auto add3D = [&](nvrhi::BindingSetDesc& desc, uint32_t slot, nvrhi::ITexture* texture)
		{
			desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(slot, texture ? texture : black, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
				nvrhi::TextureDimension::Texture3D));
		};
		const auto addUAV = [](nvrhi::BindingSetDesc& desc, uint32_t slot, nvrhi::ITexture* texture)
		{
			desc.bindings.push_back(nvrhi::BindingSetItem::Texture_UAV(slot, texture, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
				nvrhi::TextureDimension::Texture3D));
		};
		// What the rays of a cascade read of the GI's own (Include/GIRays.slang's slots): its probes, its parents' rays, and the field the
		// frame before left with the voxel levels its gather looks through.
		const auto traceSet = [&](const Cascade& cascade, const Cascade* parent, uint32_t pushBytes)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::PushConstants(5, pushBytes),
				nvrhi::BindingSetItem::ConstantBuffer(6, ConstantBuffer),
				nvrhi::BindingSetItem::ConstantBuffer(7, PreviousFieldBuffer),
				nvrhi::BindingSetItem::Sampler(12, RepeatSampler)
			};
			add3D(desc, 91, cascade.Origins ? cascade.Origins : cascade.Validity);
			add3D(desc, 92, parent ? cascade.WeightsA.Get() : nullptr);
			add3D(desc, 93, parent ? cascade.WeightsB.Get() : nullptr);
			add3D(desc, 94, parent ? parent->Atlas.Get() : nullptr);
			add3D(desc, 95, FrameField);
			add3D(desc, 96, PreviousValidity);
			for (uint32_t level = 0; level < 3; level++)
				add3D(desc, 97 + level, level < Levels.size() ? Levels[level].Material.Get() : nullptr);
			add3D(desc, 100, FieldDepth);
			addUAV(desc, 0, cascade.Atlas);
			return desc;
		};
		// The probes' parents' weights by rays between them (GI/ProbeWeights.comp's ST_GI_TRACED).
		const auto weightsSet = [&](const Cascade& cascade, const Cascade& parent, uint32_t pushBytes)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::PushConstants(5, pushBytes),
				nvrhi::BindingSetItem::ConstantBuffer(6, ConstantBuffer)
			};
			add3D(desc, 91, cascade.Origins ? cascade.Origins : cascade.Validity);
			add3D(desc, 92, parent.Validity);
			addUAV(desc, 0, cascade.WeightsA);
			addUAV(desc, 1, cascade.WeightsB);
			return desc;
		};
		// Where the finest cascade's rays start: its probes the voxels moved, placed again among the triangles.
		const auto originSet = [&](const Cascade& cascade, uint32_t pushBytes)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::PushConstants(5, pushBytes),
				nvrhi::BindingSetItem::ConstantBuffer(6, ConstantBuffer)
			};
			add3D(desc, 91, cascade.Validity);
			addUAV(desc, 0, cascade.Origins);
			return desc;
		};
		// FieldReduce.comp over the traced rays: what it reads and writes with the march, but the voxels.
		const auto reduceSet = [&](const Cascade& cascade, std::initializer_list<nvrhi::ITexture*> outputs, uint32_t pushBytes)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(1, ConstantBuffer),
				nvrhi::BindingSetItem::PushConstants(2, pushBytes),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(61, HistoryRegions)
			};
			add3D(desc, 57, cascade.Origins ? cascade.Origins : cascade.Validity);
			add3D(desc, 62, cascade.Atlas);
			add3D(desc, 63, cascade.Validity);
			uint32_t slot = 0;
			for (nvrhi::ITexture* output : outputs)
				addUAV(desc, slot++, output);
			return desc;
		};
		for (size_t k = 0; k < Cascades.size(); k++)
		{
			const Cascade* parent = k + 1 < Cascades.size() ? &Cascades[k + 1] : nullptr;
			visit(&GlobalIlluminationResources::Trace, traceSet(Cascades[k], parent, sizeof(RenderData::GIProbePassParameters)), "GI/CascadeRays.comp", true);
			if (parent)
				visit(&GlobalIlluminationResources::TracedWeights, weightsSet(Cascades[k], *parent, sizeof(RenderData::GIProbePassParameters)), "GI/ProbeWeightsRays.comp", true);
		}
		visit(&GlobalIlluminationResources::TracedOrigins, originSet(Cascades.front(), sizeof(RenderData::GIProbePassParameters)), "GI/ProbeOriginRays.comp", true);
		visit(&GlobalIlluminationResources::TracedReduce, reduceSet(Cascades.front(), { Field, FieldDepth, FieldIrradiance, FieldHistory, FrameField, FieldMean,
			FieldIrradianceMean, FieldBound }, sizeof(RenderData::GIProbePassParameters)), "GI/FieldReduceRays.comp", false);
		const NearProbeTextures& nearTextures = Near;
		if (!nearTextures.Cascades.empty())
		{
			for (size_t k = 0; k < nearTextures.Cascades.size(); k++)
			{
				const Cascade& parent = k + 1 < nearTextures.Cascades.size() ? nearTextures.Cascades[k + 1] : Cascades.back();
				visit(&GlobalIlluminationResources::NearTrace, traceSet(nearTextures.Cascades[k], &parent, sizeof(RenderData::GINearProbePassParameters)), "GI/CascadeRaysNear.comp", true);
				visit(&GlobalIlluminationResources::NearTracedWeights, weightsSet(nearTextures.Cascades[k], parent, sizeof(RenderData::GINearProbePassParameters)), "GI/ProbeWeightsNearRays.comp",
					true);
			}
			visit(&GlobalIlluminationResources::NearTracedReduce, reduceSet(nearTextures.Cascades.front(), { nearTextures.Field, nearTextures.Depth, nearTextures.Irradiance,
				nearTextures.History, nearTextures.Unused, nearTextures.FieldMean, nearTextures.IrradianceMean }, sizeof(RenderData::GINearProbePassParameters)),
				"GI/FieldReduceNearRays.comp", false);
		}
	}

}
