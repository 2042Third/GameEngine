#include "stpch.h"
#include "Strata/Renderer/SceneRendererGlobalIllumination.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Core/Profiling.h"
#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RayTracingData.h"
#include "Strata/Renderer/RayTracingScene.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/ShaderLibrary.h"
#include "Strata/Renderer/Texture.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>

// Global illumination: world-space radiance cascades over a voxel clipmap (Docs/DeveloperGuide.md, "Global illumination").
// Each frame that wants GI, the clipmap (VoxelClipmap) follows the camera and the scene on the CPU and lists what changed;
// GPU.RadianceCascades voxelizes it batch by batch (GI/VoxelTriangles.comp, VoxelTiles.comp, VoxelFill.comp, VoxelFinalize.comp)
// into each level's textures, then lights it: the sun and emission injected into every voxel (GI/VoxelInject.comp), the probe
// cascades' validity and weights (ProbeValidity.comp, ProbeWeights.comp), their rays top down with the merge (CascadeMarch.comp)
// and cascade 0 reduced to the irradiance field (FieldReduce.comp), which the forward pass gathers for the gi and open views
// (Include/GIField.slang). The voxels and probes views draw over the image (GI/VoxelView.frag, ProbeView.frag). Nothing is made
// before the first frame that wants GI, and the first frame that does not releases everything.

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_GroupSize = 64;
		constexpr uint32_t c_MaxDispatchGroups = 65535;
		// The counters' words: tiles made, tile list overflows (VoxelTriangles), cascade 0's dead probes (ProbeValidity), unused,
		// surface voxels (VoxelInject), three unused.
		constexpr uint32_t c_CounterWords = RenderData::c_GICounterWords;
		constexpr uint32_t c_LightGroupSize = 4; // Inject, validity, weights, reduce: 4 x 4 x 4 threads
		constexpr uint32_t c_MarchGroupSize = 8; // CascadeMarch: 8 x 8 x 1 rays

		// The bounce's gain as re-injection uses it: within [0, 1] (a gain above 1 would let the series diverge), 0 (one bounce)
		// for non-finite settings and for layouts that bounce once (Low).
		float GetBounceGain(const GlobalIlluminationSettings& settings, const GlobalIlluminationLayout& layout)
		{
			return layout.Bounces && std::isfinite(settings.BounceGain) ? std::clamp(settings.BounceGain, 0.0f, 1.0f) : 0.0f;
		}

		// A compute layout holding exactly a binding set's items (a volatile constant buffer as one).
		nvrhi::BindingLayoutHandle GetLayoutFor(const nvrhi::BindingSetDesc& set)
		{
			nvrhi::BindingLayoutDesc desc;
			desc.visibility = nvrhi::ShaderType::Compute;
			for (const nvrhi::BindingSetItem& item : set.bindings)
			{
				nvrhi::BindingLayoutItem layoutItem = {};
				layoutItem.slot = item.slot;
				layoutItem.type = item.type;
				layoutItem.size = 1;
				if (item.type == nvrhi::ResourceType::PushConstants)
					layoutItem.size = static_cast<uint16_t>(item.range.byteSize);
				else if (item.type == nvrhi::ResourceType::ConstantBuffer && static_cast<nvrhi::IBuffer*>(item.resourceHandle)->getDesc().isVolatile)
					layoutItem.type = nvrhi::ResourceType::VolatileConstantBuffer;
				desc.bindings.push_back(layoutItem);
			}
			return Renderer::GetPipelines().GetBindingLayout(desc);
		}

		bool ReadTexture3D(nvrhi::IDevice* device, nvrhi::ITexture* texture, std::vector<uint8_t>& outTexels);

		// A field texture (toroidal: probe i of the grid at storage probe (i + fieldTexel) mod the grid, `probeTexels` texels a probe
		// in x and y) read in the grid's order.
		bool ReadFieldTexture(nvrhi::IDevice* device, nvrhi::ITexture* texture, const glm::uvec2& probeTexels, const glm::uvec3& grid,
			const glm::ivec4& fieldTexel, std::vector<uint8_t>& outTexels)
		{
			std::vector<uint8_t> stored;
			if (!ReadTexture3D(device, texture, stored))
				return false;
			const nvrhi::TextureDesc& desc = texture->getDesc();
			const glm::uvec3 size(desc.width, desc.height, desc.depth);
			if (size != glm::uvec3(grid.x * probeTexels.x, grid.y * probeTexels.y, grid.z))
				return false;
			const size_t texelBytes = nvrhi::getFormatInfo(desc.format).bytesPerBlock;
			const glm::uvec3 offset(fieldTexel);
			outTexels.resize(stored.size());
			for (uint32_t z = 0; z < size.z; z++)
			{
				for (uint32_t y = 0; y < size.y; y++)
				{
					for (uint32_t x = 0; x < size.x; x++)
					{
						const glm::uvec3 probe(x / probeTexels.x, y / probeTexels.y, z);
						const glm::uvec3 source = (probe + offset) % grid;
						const size_t from = ((static_cast<size_t>(source.z) * size.y + source.y * probeTexels.y + y % probeTexels.y) * size.x
							+ source.x * probeTexels.x + x % probeTexels.x) * texelBytes;
						const size_t to = ((static_cast<size_t>(z) * size.y + y) * size.x + x) * texelBytes;
						std::memcpy(outTexels.data() + to, stored.data() + from, texelBytes);
					}
				}
			}
			return true;
		}

		// A 3D texture as the GPU holds it, texels in rows of x, then y, then z (tests and tools: waits for the GPU).
		bool ReadTexture3D(nvrhi::IDevice* device, nvrhi::ITexture* texture, std::vector<uint8_t>& outTexels)
		{
			outTexels.clear();
			if (!texture)
				return false;
			const nvrhi::TextureDesc& source = texture->getDesc();
			nvrhi::TextureDesc stagingDesc;
			stagingDesc.dimension = nvrhi::TextureDimension::Texture3D;
			stagingDesc.width = source.width;
			stagingDesc.height = source.height;
			stagingDesc.depth = source.depth;
			stagingDesc.format = source.format;
			stagingDesc.initialState = nvrhi::ResourceStates::CopyDest;
			stagingDesc.keepInitialState = true;
			stagingDesc.debugName = "GIReadback";
			nvrhi::StagingTextureHandle staging = device->createStagingTexture(stagingDesc, nvrhi::CpuAccessMode::Read);
			nvrhi::CommandListHandle commandList = device->createCommandList();
			if (!staging || !commandList)
				return false;
			// One copy per depth slice: staging copies take a slice at a time.
			commandList->open();
			for (uint32_t z = 0; z < source.depth; z++)
			{
				const nvrhi::TextureSlice slice = nvrhi::TextureSlice().setOrigin(0, 0, static_cast<int>(z)).setSize(source.width, source.height, 1);
				commandList->copyTexture(staging, slice, texture, slice);
			}
			commandList->close();
			device->executeCommandList(commandList);
			device->waitForIdle();
			size_t rowPitch = 0;
			const uint8_t* mapped = static_cast<const uint8_t*>(device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch));
			if (!mapped)
				return false;
			const size_t texelBytes = nvrhi::getFormatInfo(source.format).bytesPerBlock;
			const size_t row = static_cast<size_t>(source.width) * texelBytes;
			outTexels.resize(row * source.height * source.depth);
			for (uint32_t z = 0; z < source.depth; z++)
			{
				for (uint32_t y = 0; y < source.height; y++)
					std::memcpy(outTexels.data() + (static_cast<size_t>(z) * source.height + y) * row, mapped + (static_cast<size_t>(z) * source.height + y) * rowPitch, row);
			}
			device->unmapStagingTexture(staging);
			// The GPU is idle: what finished command lists still hold (this copy's staging texture, released renderers'
			// resources) goes now; tools and tests that read in a loop pump no frames that would collect it.
			device->runGarbageCollection();
			return true;
		}

		// The render scene's GPU copy and the scene's assets as the voxel clipmap reads them.
		class RendererVoxelSource final : public IVoxelSceneSource
		{
		public:
			RendererVoxelSource(const RenderScene& renderScene, const RenderSceneGPU& sceneGPU, const AssetManagerBase* assets)
				: m_RenderScene(renderScene), m_SceneGPU(sceneGPU), m_Assets(assets)
			{
			}

			bool IsResident(uint32_t proxy) const override { return m_SceneGPU.IsResident(proxy); }
			uint64_t GetTablesVersion() const override { return m_SceneGPU.GetTablesVersion(); }
			uint32_t GetMeshTableEntry(uint32_t meshSlot) const override { return m_SceneGPU.GetMeshTableEntry(meshSlot); }

			Ref<const Mesh> GetMesh(uint32_t meshSlot) const override
			{
				if (!m_Assets || meshSlot >= m_RenderScene.GetMeshSlotCapacity())
					return nullptr;
				return m_Assets->PeekLoadedAsset<Mesh>(m_RenderScene.GetMeshHandle(meshSlot));
			}

			// The material's diffuse albedo (BaseColor times 1 - Metallic: a metal bounces no diffuse light) and emission, each
			// times its map's mean once the map is loaded (the CPU's means: the voxelizer reads no texture).
			RenderData::GIMaterial GetMaterial(uint32_t materialSlot) const override
			{
				RenderData::GIMaterial material = {};
				material.Flags = m_SceneGPU.GetMaterialFlags(materialSlot);
				const RenderData::MaterialData* data = m_SceneGPU.GetMaterialData(materialSlot);
				if (!data || material.Flags == 0)
					return material;
				glm::vec3 albedo = glm::vec3(data->BaseColor) * (1.0f - std::clamp(data->Metallic, 0.0f, 1.0f));
				glm::vec3 emission = glm::vec3(data->Emissive);
				Ref<Material> loaded;
				if (m_Assets && materialSlot < m_RenderScene.GetMaterialSlotCapacity())
				{
					loaded = m_Assets->PeekLoadedAsset<Material>(m_RenderScene.GetMaterialHandle(materialSlot));
					if (!loaded)
						loaded = m_Assets->PeekLoadedAsset<Material>(BuiltinAssets::DefaultMaterial);
				}
				if (loaded)
				{
					const MaterialProperties& properties = loaded->GetProperties();
					if (const Ref<Texture> map = properties.BaseColorMap.IsValid() ? m_Assets->PeekLoadedAsset<Texture>(properties.BaseColorMap) : nullptr)
						albedo *= glm::vec3(map->GetLinearMean());
					if (const Ref<Texture> map = properties.EmissiveMap.IsValid() ? m_Assets->PeekLoadedAsset<Texture>(properties.EmissiveMap) : nullptr)
						emission *= glm::vec3(map->GetLinearMean());
				}
				material.Albedo = GlobalIllumination::PackAlbedo(albedo);
				material.Emission = GlobalIllumination::PackRGB9E5(emission);
				return material;
			}
		private:
			const RenderScene& m_RenderScene;
			const RenderSceneGPU& m_SceneGPU;
			const AssetManagerBase* m_Assets;
		};

		bool SameLayout(const GlobalIlluminationLayout& a, const GlobalIlluminationLayout& b)
		{
			if (a.Levels.size() != b.Levels.size() || a.BatchVoxels != b.BatchVoxels || a.MoverBricks != b.MoverBricks
				|| a.NearProbes.Cascades.size() != b.NearProbes.Cascades.size() || a.Cells != b.Cells || a.Rays != b.Rays)
				return false;
			for (size_t k = 0; k < a.NearProbes.Cascades.size(); k++)
			{
				if (a.NearProbes.Cascades[k].Grid != b.NearProbes.Cascades[k].Grid || a.NearProbes.Cascades[k].DirectionsPerAxis != b.NearProbes.Cascades[k].DirectionsPerAxis)
					return false;
			}
			for (size_t level = 0; level < a.Levels.size(); level++)
			{
				if (a.Levels[level].VoxelSize != b.Levels[level].VoxelSize || a.Levels[level].Dimensions != b.Levels[level].Dimensions)
					return false;
			}
			return true;
		}

		uint32_t DivideUp(uint32_t value, uint32_t divisor)
		{
			return (value + divisor - 1) / divisor;
		}

		// A display color as RGBA8 (red in the low byte), as the lighting views pack theirs.
		uint32_t PackDisplayColor(const glm::vec4& color)
		{
			uint32_t packed = 0;
			for (int channel = 0; channel < 4; channel++)
			{
				const float value = std::isfinite(color[channel]) ? std::clamp(color[channel], 0.0f, 1.0f) : 0.0f;
				packed |= static_cast<uint32_t>(std::lround(value * 255.0f)) << (8 * channel);
			}
			return packed;
		}

	}

	bool SceneRenderer::IsGlobalIlluminationView(SceneLightingView view)
	{
		return view == SceneLightingView::Voxels || view == SceneLightingView::GlobalIllumination || view == SceneLightingView::OpenShare
			|| view == SceneLightingView::Probes;
	}

	bool SceneRenderer::IsGlobalIlluminationOverlayView(SceneLightingView view)
	{
		return view == SceneLightingView::Voxels || view == SceneLightingView::Probes;
	}

	const GlobalIlluminationLayout* SceneRenderer::GetGlobalIlluminationLayout() const
	{
		return m_GI ? &m_GI->Layout : nullptr;
	}

	const VoxelClipmap* SceneRenderer::GetVoxelClipmap() const
	{
		return m_GI ? m_GI->Clipmap.get() : nullptr;
	}

	uint64_t SceneRenderer::GetGlobalIlluminationMemoryBytes() const
	{
		return m_GI ? m_GI->MemoryBytes : 0;
	}

	std::array<nvrhi::ITexture*, 12> SceneRenderer::GetBoundGITextures() const
	{
		if (m_Lent.Field)
			return m_Lent.Field->Textures;
		nvrhi::ITexture* black = Renderer::GetBlack3DTexture();
		nvrhi::ITexture* zero = Renderer::GetZero3DUintTexture();
		std::array<nvrhi::ITexture*, 12> textures = { black, black, black, black, black, zero, black, black, black, black, zero, black };
		if (!m_GI)
			return textures;
		if (m_GI->FieldIrradiance)
			textures[0] = m_GI->FieldIrradiance;
		if (!m_GI->Cascades.empty() && m_GI->Cascades.front().Validity)
			textures[1] = m_GI->Cascades.front().Validity;
		for (uint32_t level = 0; level < 3 && level < m_GI->Levels.size(); level++)
			textures[2 + level] = m_GI->Levels[level].Material;
		if (m_GI->FieldDepth)
			textures[5] = m_GI->FieldDepth;
		if (m_GI->Field)
			textures[6] = m_GI->Field;
		// The near probes' harmonics, ambient cubes, validity and depth moments (SRV 61-64).
		const GlobalIlluminationResources::NearProbeTextures& nearTextures = m_GI->Near;
		if (nearTextures.Irradiance && nearTextures.Field && !nearTextures.Cascades.empty() && nearTextures.Cascades.front().Validity && nearTextures.Depth)
		{
			textures[7] = nearTextures.Irradiance;
			textures[8] = nearTextures.Field;
			textures[9] = nearTextures.Cascades.front().Validity;
			textures[10] = nearTextures.Depth;
		}
		// Cascade 0's bounds for the never-black floor (SRV 65).
		if (m_GI->FieldBound)
			textures[11] = m_GI->FieldBound;
		return textures;
	}

	std::optional<SceneRenderer::LentField> SceneRenderer::GetLentField() const
	{
		// The frame before must have drawn this scene, recorded its light whole and shaded with it; a renderer whose frame this is has
		// not touched the textures yet.
		if (!m_SceneGoesOn || !m_GI || !m_FieldFrame || m_FieldIntensity <= 0.0f || m_GI->FieldRender == 0 || m_GI->FieldRender != m_RenderCount || !(m_GI->LastField.FieldSize.w > 0.0f))
			return std::nullopt;
		return LentField { m_GI->LastField, m_GI->LastCamera, GetBoundGITextures(), m_FieldIntensity };
	}

	RenderData::GIFieldConstants SceneRenderer::MoveField(const LentField& field, const glm::dvec3& camera)
	{
		RenderData::GIFieldConstants moved = field.Constants;
		const glm::dvec3 center = field.Camera - camera;
		const auto move = [&center](glm::vec4& origin) { origin = glm::vec4(glm::vec3(glm::dvec3(glm::vec3(origin)) + center), origin.w); };
		move(moved.FieldOrigin);
		for (glm::vec4& origin : moved.VoxelOrigin)
			move(origin);
		move(moved.NearOrigin);
		moved.FieldCenter = glm::vec4(glm::vec3(center), field.Constants.FieldCenter.w);
		return moved;
	}

	bool SceneRenderer::EnsureGlobalIlluminationResources(const GlobalIlluminationLayout& layout)
	{
		if (m_GI && SameLayout(m_GI->Layout, layout))
			return true;
		if (m_GI)
		{
			std::vector<nvrhi::ResourceHandle> released;
			ReleaseGlobalIllumination(released);
			Renderer::ReleaseDeferred(std::move(released));
		}

		Scope<GlobalIlluminationResources> gi = CreateScope<GlobalIlluminationResources>();
		gi->Layout = layout;
		gi->Clipmap = CreateScope<VoxelClipmap>(layout);
		const std::string name = m_Specification.DebugName + ".GI.";
		uint64_t bytes = 0;
		bool created = true;

		// `counted`: its bytes are the layout's (GlobalIlluminationLayout::GetMemory); a placeholder the bindings need is not. Textures
		// only shaders' UAVs and copies touch (the cells) stay unordered access between frames instead of a round trip a frame.
		const auto createTexture = [&](nvrhi::Format format, const glm::uvec3& dimensions, const std::string& debugName, bool counted = true,
			nvrhi::ResourceStates state = nvrhi::ResourceStates::ShaderResource)
		{
			nvrhi::TextureDesc desc;
			desc.dimension = nvrhi::TextureDimension::Texture3D;
			desc.width = dimensions.x;
			desc.height = dimensions.y;
			desc.depth = dimensions.z;
			desc.format = format;
			desc.isUAV = true;
			desc.initialState = state;
			desc.keepInitialState = true;
			desc.debugName = debugName;
			nvrhi::TextureHandle texture = m_Device->createTexture(desc);
			created = created && texture;
			if (counted)
				bytes += static_cast<uint64_t>(dimensions.x) * dimensions.y * dimensions.z * nvrhi::getFormatInfo(format).bytesPerBlock;
			return texture;
		};
		for (uint32_t level = 0; level < layout.Levels.size(); level++)
		{
			const glm::uvec3 dimensions = layout.Levels[level].Dimensions;
			GlobalIlluminationResources::Level textures;
			textures.Material = createTexture(nvrhi::Format::RGBA8_UNORM, dimensions, name + "Material" + std::to_string(level));
			textures.Emission = createTexture(nvrhi::Format::R32_UINT, dimensions, name + "Emission" + std::to_string(level));
			textures.Normal = createTexture(nvrhi::Format::RGBA8_SNORM, dimensions, name + "Normal" + std::to_string(level));
			textures.Radiance = createTexture(nvrhi::Format::RGBA16_FLOAT, dimensions, name + "Radiance" + std::to_string(level));
			// RGBA16_UINT, a base storage format (RG32_UINT needs the extended ones), whose 8 bytes are the cells' two words. Without the
			// cells a texel the voxelizer's and the movers' bindings take, which no pass writes (c_VoxelPassCells).
			textures.Cells = createTexture(nvrhi::Format::RGBA16_UINT, layout.Cells ? dimensions : glm::uvec3(1), name + "Cells" + std::to_string(level), layout.Cells,
				nvrhi::ResourceStates::UnorderedAccess);
			gi->Levels.push_back(textures);
		}
		// The probes: per cascade its validity, its weights (but the top's) and its rays (probe-major a x a tiles); the field.
		for (uint32_t k = 0; k < layout.Cascades.size(); k++)
		{
			const ProbeCascadeLayout& cascade = layout.Cascades[k];
			const std::string index = std::to_string(k);
			GlobalIlluminationResources::Cascade textures;
			textures.Validity = createTexture(nvrhi::Format::RGBA8_UNORM, cascade.Grid, name + "Validity" + index);
			if (k + 1 < layout.Cascades.size())
			{
				textures.WeightsA = createTexture(nvrhi::Format::RGBA8_UNORM, cascade.Grid, name + "WeightsA" + index);
				textures.WeightsB = createTexture(nvrhi::Format::RGBA8_UNORM, cascade.Grid, name + "WeightsB" + index);
			}
			// Cascade 0's marched rays go straight into the field (FieldReduce.comp): no atlas.
			const uint32_t a = cascade.DirectionsPerAxis;
			if (k == 0 && layout.Rays)
				textures.Origins = createTexture(nvrhi::Format::RGBA8_UNORM, cascade.Grid, name + "Origins");
			if (k > 0 || layout.Rays)
				textures.Atlas = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(cascade.Grid.x * a, cascade.Grid.y * a, cascade.Grid.z), name + "Atlas" + index);
			gi->Cascades.push_back(textures);
		}
		const ProbeCascadeLayout& firstCascade = layout.Cascades.front();
		if (layout.Rays && layout.Bounces)
			gi->PreviousValidity = createTexture(nvrhi::Format::RGBA8_UNORM, firstCascade.Grid, name + "PreviousValidity");
		gi->Field = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(3 * firstCascade.Grid.x, 2 * firstCascade.Grid.y, firstCascade.Grid.z), name + "Field");
		// The probes' depth moments (FieldReduce.comp): a tile per probe, of the mean distance to the first hit and its variance, a
		// texel per ray of cascade 0 inside a one-texel border.
		ST_CORE_VERIFY(firstCascade.DirectionsPerAxis * firstCascade.DirectionsPerAxis == RenderData::c_GIFieldDirections
				&& firstCascade.DirectionsPerAxis + 2 == RenderData::c_GIFieldDepthTexels,
			"SceneRenderer: global illumination's first cascade must march {} directions", RenderData::c_GIFieldDirections);
		// R32_UINT holding two halves (PackHalf2x16), not RG16F: that is an extended storage format, which devices may lack.
		gi->FieldDepth = createTexture(nvrhi::Format::R32_UINT, glm::uvec3(firstCascade.Grid.x * RenderData::c_GIFieldDepthTexels,
			firstCascade.Grid.y * RenderData::c_GIFieldDepthTexels, firstCascade.Grid.z), name + "FieldDepth");
		// The probes' irradiance as scene passes read it (FieldReduce.comp): nine coefficients, 3 x 3 texels a probe.
		gi->FieldIrradiance = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(3 * firstCascade.Grid.x, 3 * firstCascade.Grid.y,
			firstCascade.Grid.z), name + "FieldIrradiance");
		// The probes' history state (FieldReduce.comp): c_GIHistoryStateTexels texels a probe.
		gi->FieldHistory = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(RenderData::c_GIHistoryStateTexels * firstCascade.Grid.x, firstCascade.Grid.y, firstCascade.Grid.z),
			name + "FieldHistory");
		// This frame's faces alone, which the next frame's re-injection reads (FieldReduce.comp); a layout without bounces
		// re-injects nothing and keeps a texel to bind.
		const glm::uvec3 frameFieldSize = gi->Layout.Bounces ? glm::uvec3(3 * firstCascade.Grid.x, 2 * firstCascade.Grid.y, firstCascade.Grid.z) : glm::uvec3(1);
		gi->FrameField = createTexture(nvrhi::Format::RGBA16_FLOAT, frameFieldSize, name + "FrameField");
		// The history's first running means of the faces and the harmonics, laid out as Field and FieldIrradiance, in single precision
		// (FieldReduce.comp).
		gi->FieldMean = createTexture(nvrhi::Format::RGBA32_FLOAT, glm::uvec3(3 * firstCascade.Grid.x, 2 * firstCascade.Grid.y, firstCascade.Grid.z),
			name + "FieldMean");
		gi->FieldIrradianceMean = createTexture(nvrhi::Format::RGBA32_FLOAT, glm::uvec3(3 * firstCascade.Grid.x, 3 * firstCascade.Grid.y,
			firstCascade.Grid.z), name + "FieldIrradianceMean");
		// Each probe's bound for the forward join's never-black floor (FieldReduce.comp writes it with the faces; Include/GIField.slang's
		// ApplyNeverBlack skips the floor's probes where the bound shows it cannot raise the light).
		gi->FieldBound = createTexture(nvrhi::Format::R32_FLOAT, firstCascade.Grid, name + "FieldBound");
		// The near cascades: per cascade its validity, its weights over its parents (the next near cascade's probes, the last's the
		// top cascade's) and its rays but the finest's; the finest's FieldReduce textures, laid out as cascade 0's but the frame's
		// faces (a texel bound in their place, which the near probes never write).
		if (!layout.NearProbes.Cascades.empty() && layout.Cascades.size() > 1)
		{
			GlobalIlluminationResources::NearProbeTextures& nearTextures = gi->Near;
			for (uint32_t k = 0; k < layout.NearProbes.Cascades.size(); k++)
			{
				const ProbeCascadeLayout& cascade = layout.NearProbes.Cascades[k];
				const std::string index = std::to_string(k);
				GlobalIlluminationResources::Cascade textures;
				textures.Validity = createTexture(nvrhi::Format::RGBA8_UNORM, cascade.Grid, name + "NearValidity" + index);
				if (k == 0 && layout.Rays)
					textures.Origins = createTexture(nvrhi::Format::RGBA8_UNORM, cascade.Grid, name + "NearOrigins");
				textures.WeightsA = createTexture(nvrhi::Format::RGBA8_UNORM, cascade.Grid, name + "NearWeightsA" + index);
				textures.WeightsB = createTexture(nvrhi::Format::RGBA8_UNORM, cascade.Grid, name + "NearWeightsB" + index);
				const uint32_t a = cascade.DirectionsPerAxis;
				if (k > 0 || layout.Rays)
					textures.Atlas = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(cascade.Grid.x * a, cascade.Grid.y * a, cascade.Grid.z), name + "NearAtlas" + index);
				nearTextures.Cascades.push_back(textures);
			}
			const glm::uvec3 nearGrid = layout.NearProbes.Cascades.front().Grid;
			nearTextures.Field = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(3 * nearGrid.x, 2 * nearGrid.y, nearGrid.z), name + "NearField");
			nearTextures.Depth = createTexture(nvrhi::Format::R32_UINT, glm::uvec3(nearGrid.x * RenderData::c_GIFieldDepthTexels, nearGrid.y * RenderData::c_GIFieldDepthTexels,
				nearGrid.z), name + "NearFieldDepth");
			nearTextures.Irradiance = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(3 * nearGrid.x, 3 * nearGrid.y, nearGrid.z), name + "NearFieldIrradiance");
			nearTextures.History = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(RenderData::c_GIHistoryStateTexels * nearGrid.x, nearGrid.y, nearGrid.z),
				name + "NearFieldHistory");
			nearTextures.FieldMean = createTexture(nvrhi::Format::RGBA32_FLOAT, glm::uvec3(3 * nearGrid.x, 2 * nearGrid.y, nearGrid.z), name + "NearFieldMean");
			nearTextures.IrradianceMean = createTexture(nvrhi::Format::RGBA32_FLOAT, glm::uvec3(3 * nearGrid.x, 3 * nearGrid.y, nearGrid.z), name + "NearFieldIrradianceMean");
			nearTextures.Unused = createTexture(nvrhi::Format::RGBA16_FLOAT, glm::uvec3(1), name + "NearUnused");
		}
		// Cascade 0's solid angle normalization, the same every frame (its faces' cosine sums turn with the frame's rotation:
		// PrepareGlobalIllumination).
		gi->SolidAngleNorms = glm::vec4(GlobalIllumination::GetSolidAngleNormalization(firstCascade.DirectionsPerAxis), 0.0f, 0.0f, 0.0f);

		// Buffers the voxelizer writes start and stay in UnorderedAccess; what the CPU writes is read as ShaderResource.
		const auto createBuffer = [&](uint64_t byteSize, uint32_t stride, bool raw, bool unorderedAccess, const char* debugName)
		{
			nvrhi::BufferDesc desc;
			desc.byteSize = byteSize;
			desc.structStride = stride;
			desc.canHaveRawViews = raw;
			desc.canHaveUAVs = unorderedAccess;
			desc.initialState = unorderedAccess ? nvrhi::ResourceStates::UnorderedAccess : nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			desc.debugName = name + debugName;
			nvrhi::BufferHandle buffer = m_Device->createBuffer(desc);
			created = created && buffer;
			bytes += byteSize;
			return buffer;
		};
		const uint32_t scratchWords = RenderData::c_GIScratchWords + (layout.Cells ? RenderData::c_GICellScratchWords : 0);
		gi->Scratch = createBuffer(static_cast<uint64_t>(layout.BatchVoxels) * scratchWords * sizeof(uint32_t), 0, true, true, "Scratch");
		gi->Tiles = createBuffer(static_cast<uint64_t>(RenderData::c_GIMaxTiles) * 8, 8, false, true, "Tiles");
		{
			nvrhi::BufferDesc desc;
			desc.byteSize = 4 * sizeof(uint32_t);
			desc.canHaveRawViews = true;
			desc.canHaveUAVs = true;
			desc.isDrawIndirectArgs = true;
			desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
			desc.keepInitialState = true;
			desc.debugName = name + "TileArguments";
			gi->TileArguments = m_Device->createBuffer(desc);
			created = created && gi->TileArguments;
		}
		gi->Counters = createBuffer(c_CounterWords * sizeof(uint32_t), 0, true, true, "Counters");
		gi->Regions = createBuffer(static_cast<uint64_t>(RenderData::c_GIMaxRegions) * sizeof(RenderData::VoxelRegion), sizeof(RenderData::VoxelRegion), false, false,
			"Regions");
		gi->Items = createBuffer(static_cast<uint64_t>(RenderData::c_GIMaxWorkItems) * sizeof(RenderData::VoxelWorkItem), sizeof(RenderData::VoxelWorkItem), false,
			false, "Items");
		gi->Groups = createBuffer(static_cast<uint64_t>(RenderData::c_GIMaxTriangleGroups) * sizeof(RenderData::VoxelBatch), sizeof(RenderData::VoxelBatch), false,
			false, "Groups");
		gi->ConstantBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(RenderData::GlobalIlluminationConstants))
			.setIsConstantBuffer(true)
			.setIsVolatile(true)
			.setMaxVersions(c_FrameConstantVersions)
			.setDebugName(name + "Constants"));
		created = created && gi->ConstantBuffer;
		gi->PreviousFieldBuffer = m_Device->createBuffer(nvrhi::BufferDesc()
			.setByteSize(sizeof(RenderData::GIFieldConstants))
			.setIsConstantBuffer(true)
			.setIsVolatile(true)
			.setMaxVersions(c_FrameConstantVersions)
			.setDebugName(name + "PreviousField"));
		created = created && gi->PreviousFieldBuffer;
		gi->RepeatSampler = m_Device->createSampler(nvrhi::SamplerDesc().setAllFilters(true).setAllAddressModes(nvrhi::SamplerAddressMode::Wrap));
		created = created && gi->RepeatSampler;
		for (GlobalIlluminationResources::CounterReadback& readback : gi->Readbacks)
		{
			readback.Readback = CreateScope<BufferReadback>(m_Device, c_CounterWords * sizeof(uint32_t), name + "CountersReadback");
			created = created && readback.Readback->IsValid();
		}

		// The voxelizer's layouts: the GI's constants (b1) and push constants (b2), the scene's instances and tables, the geometry
		// pool, the frame's work; the level's textures, the scratch, the tiles and (but in the tiles' layout) their arguments.
		const auto makeLayout = [&](bool tileArguments)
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
			nvrhi::BindingLayoutHandle handle = Renderer::GetPipelines().GetBindingLayout(desc);
			created = created && handle;
			return handle;
		};
		gi->VoxelLayout = makeLayout(true);
		gi->TilesLayout = makeLayout(false);
		if (created)
		{
			gi->TrianglesPipeline = CreateComputePipeline("GI/VoxelTriangles.comp", gi->VoxelLayout);
			gi->TilesPipeline = CreateComputePipeline("GI/VoxelTiles.comp", gi->TilesLayout);
			gi->FillPipeline = CreateComputePipeline("GI/VoxelFill.comp", gi->VoxelLayout);
			gi->FinalizePipeline = CreateComputePipeline("GI/VoxelFinalize.comp", gi->VoxelLayout);
			created = gi->TrianglesPipeline && gi->TilesPipeline && gi->FillPipeline && gi->FinalizePipeline;
		}
		gi->VoxelSets.resize(layout.Levels.size());
		gi->TilesSets.resize(layout.Levels.size());

		// The dynamic layer of moving objects: its boxes and bricks (the CPU's), the backup of what its bricks held, and a binding
		// set per level, which names nothing of the scene.
		constexpr uint64_t c_BrickVoxels = RenderData::c_GIMoverBrickVoxels * RenderData::c_GIMoverBrickVoxels * RenderData::c_GIMoverBrickVoxels;
		gi->MoverBoxes = createBuffer(static_cast<uint64_t>(RenderData::c_GIMaxMoverBoxes) * sizeof(RenderData::VoxelMover), sizeof(RenderData::VoxelMover), false, false,
			"MoverBoxes");
		gi->MoverBricks = createBuffer(2ull * layout.MoverBricks * sizeof(RenderData::VoxelMoverBrick), sizeof(RenderData::VoxelMoverBrick), false, false, "MoverBricks");
		const uint32_t backupWords = RenderData::c_GIMoverBackupWords + (layout.Cells ? RenderData::c_GIMoverCellBackupWords : 0);
		gi->MoverBackup = createBuffer(layout.MoverBricks * c_BrickVoxels * backupWords * sizeof(uint32_t), 0, true, true, "MoverBackup");
		gi->HistoryRegions = createBuffer(static_cast<uint64_t>(RenderData::c_GIMaxHistoryRegions) * sizeof(RenderData::GIHistoryRegion),
			sizeof(RenderData::GIHistoryRegion), false, false, "HistoryRegions");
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
			gi->MoverLayout = Renderer::GetPipelines().GetBindingLayout(desc);
			created = created && gi->MoverLayout;
		}
		if (created)
		{
			gi->MoverPipeline = CreateComputePipeline("GI/VoxelMovers.comp", gi->MoverLayout);
			created = gi->MoverPipeline != nullptr;
		}
		for (uint32_t level = 0; level < layout.Levels.size() && created; level++)
		{
			const GlobalIlluminationResources::Level& textures = gi->Levels[level];
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(1, gi->ConstantBuffer),
				nvrhi::BindingSetItem::PushConstants(2, sizeof(RenderData::VoxelMoverPassParameters)),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(0, gi->MoverBricks),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(1, gi->MoverBoxes),
				nvrhi::BindingSetItem::Texture_UAV(0, textures.Material, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_UAV(1, textures.Emission, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_UAV(2, textures.Normal, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::RawBuffer_UAV(3, gi->MoverBackup),
				nvrhi::BindingSetItem::Texture_UAV(4, textures.Cells, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D)
			};
			gi->MoverSets.push_back(m_Device->createBindingSet(desc, gi->MoverLayout));
			created = created && gi->MoverSets.back();
		}

		if (!created)
		{
			std::vector<nvrhi::ResourceHandle> released;
			m_GI = std::move(gi);
			ReleaseGlobalIllumination(released);
			Renderer::ReleaseDeferred(std::move(released));
			m_Errors.Report("failed to create global illumination's resources; rendering without it");
			return false;
		}
		gi->MemoryBytes = bytes;
		m_GI = std::move(gi);
		return true;
	}

	void SceneRenderer::ReleaseGlobalIllumination(std::vector<nvrhi::ResourceHandle>& released)
	{
		if (!m_GI)
			return;
		auto release = [&released](auto& handle)
		{
			if (handle)
				released.emplace_back(handle.Get());
			handle = nullptr;
		};
		GlobalIlluminationResources& gi = *m_GI;
		for (GlobalIlluminationResources::Level& level : gi.Levels)
		{
			release(level.Material);
			release(level.Emission);
			release(level.Normal);
			release(level.Radiance);
			release(level.Cells);
		}
		for (GlobalIlluminationResources::Cascade& cascade : gi.Cascades)
		{
			release(cascade.Validity);
			release(cascade.Origins);
			release(cascade.WeightsA);
			release(cascade.WeightsB);
			release(cascade.Atlas);
		}
		release(gi.PreviousValidity);
		release(gi.Field);
		release(gi.FieldDepth);
		release(gi.FieldIrradiance);
		release(gi.FieldHistory);
		release(gi.FrameField);
		release(gi.FieldMean);
		release(gi.FieldIrradianceMean);
		release(gi.FieldBound);
		for (GlobalIlluminationResources::Cascade& cascade : gi.Near.Cascades)
		{
			release(cascade.Validity);
			release(cascade.Origins);
			release(cascade.WeightsA);
			release(cascade.WeightsB);
			release(cascade.Atlas);
		}
		release(gi.Near.Field);
		release(gi.Near.Depth);
		release(gi.Near.Irradiance);
		release(gi.Near.History);
		release(gi.Near.FieldMean);
		release(gi.Near.IrradianceMean);
		release(gi.Near.Unused);
		for (GlobalIlluminationResources::Pass* pass : gi.GetLightPasses())
		{
			for (nvrhi::BindingSetHandle& set : pass->Sets)
				release(set);
			release(pass->Pipeline);
			release(pass->Layout);
		}
		release(gi.ProbeViewSet);
		release(gi.ProbeViewPipeline);
		release(gi.ProbeViewLayout);
		release(gi.ConstantBuffer);
		release(gi.PreviousFieldBuffer);
		release(gi.Scratch);
		release(gi.Tiles);
		release(gi.TileArguments);
		release(gi.Counters);
		release(gi.Regions);
		release(gi.Items);
		release(gi.Groups);
		release(gi.Materials);
		for (nvrhi::BindingSetHandle& set : gi.MoverSets)
			release(set);
		release(gi.MoverPipeline);
		release(gi.MoverLayout);
		release(gi.MoverBoxes);
		release(gi.HistoryRegions);
		release(gi.MoverBricks);
		release(gi.MoverBackup);
		release(gi.RepeatSampler);
		for (nvrhi::BindingSetHandle& set : gi.VoxelSets)
			release(set);
		for (nvrhi::BindingSetHandle& set : gi.TilesSets)
			release(set);
		release(gi.ViewSet);
		release(gi.TrianglesPipeline);
		release(gi.TilesPipeline);
		release(gi.FillPipeline);
		release(gi.FinalizePipeline);
		release(gi.ViewPipeline);
		release(gi.VoxelLayout);
		release(gi.TilesLayout);
		release(gi.ViewLayout);
		m_GI.reset();
		m_GIFrame = false;
	}

	void SceneRenderer::GlobalIlluminationResources::SetFieldHistory(bool goesOn, const glm::i64vec3& shift)
	{
		RenderData::GlobalIlluminationConstants& constants = Constants;
		HistoryFrames = goesOn ? HistoryFrames + 1 : 1;
		constants.History = glm::ivec4(goesOn ? glm::ivec3(shift) : glm::ivec3(0), goesOn ? 1 : 0);
		// w: no cycle of turns until SettleGlobalIllumination finds the light's inputs still.
		constants.HistoryLimits = glm::vec4(static_cast<float>(RenderData::c_GIHistoryFrames), Layout.Bounces ? 1.0f : 0.0f, 0.0f, -1.0f);
		// The history's tuning, as FieldReduce.comp reads it (the frame's constants start from zero).
		constants.HistoryTuning[0] = glm::vec4(RenderData::c_GIHistoryChange, RenderData::c_GIHistoryDrift);
		constants.HistoryTuning[1] = glm::vec4(RenderData::c_GIHistoryDriftRate, RenderData::c_GIHistoryDriftClamp,
			static_cast<float>(RenderData::c_GIHistoryNoiseFrames), RenderData::c_GIHistoryNoiseClamp);
		constants.HistoryTuning[2] = glm::vec4(RenderData::c_GIHistoryNoiseInitial, RenderData::c_GIHistoryNoiseFloor, RenderData::c_GIHistoryMove,
			static_cast<float>(RenderData::c_GIHistoryMoverFrames));
		constants.HistoryTuning[3] = glm::vec4(RenderData::c_GIHistoryMoverReach, static_cast<float>(RenderData::c_GIHistoryOutputFrames),
			RenderData::c_GIHistoryMoverNoise);
	}

	// A history that starts again draws what a fresh renderer's first frame draws (turn 0, the identity).
	void SceneRenderer::GlobalIlluminationResources::SetFieldTurn(uint32_t turn)
	{
		RenderData::GlobalIlluminationConstants& constants = Constants;
		Turn = turn;
		const glm::mat3 rotation = GlobalIllumination::GetFrameRotation(turn, RenderData::GetGIHistoryTurns(PlannedRays));
		for (uint32_t row = 0; row < 3; row++)
			constants.Rotation[row] = glm::vec4(rotation[0][row], rotation[1][row], rotation[2][row], 0.0f);
		const uint32_t directionsPerAxis = Layout.Cascades.front().DirectionsPerAxis;
		for (uint32_t face = 0; face < RenderData::c_GIFieldFaces; face++)
			constants.FaceWeights[face / 4][face % 4] = 1.0f / GlobalIllumination::GetFaceCosineSum(face, directionsPerAxis, rotation);
	}

	void SceneRenderer::PrepareGlobalIllumination(const RenderScene& renderScene, const Ref<AssetManagerBase>& assets, const SceneCamera& camera,
		const SceneRenderOptions& options)
	{
		ST_PROFILE_FUNCTION();
		GlobalIlluminationResources& gi = *m_GI;
		const RendererVoxelSource source(renderScene, *m_SceneGPU, assets.get());
		// Moving objects rest by the renderer's clock (the wall clock between its frames, or the time its options state).
		const VoxelClipmapSettings settings { m_Specification.GlobalIllumination.VoxelizeTrianglesPerFrame, m_Specification.GlobalIllumination.VoxelizeTrianglesOnCut,
			StepSeconds(gi.LastMoverTime, options) };
		const glm::dvec3 cameraPosition(camera.Position);
		if (!gi.Recorded)
			gi.Clipmap->Reset();
		gi.Recorded = false;
		gi.Clipmap->BuildFrame(renderScene, source, cameraPosition, settings, gi.Frame);

		// The levels as the frame leaves them, camera-relative (subtracted in double).
		RenderData::GlobalIlluminationConstants& constants = gi.Constants;
		constants = {};
		const uint32_t levels = static_cast<uint32_t>(gi.Layout.Levels.size());
		const glm::uvec3 dimensions = gi.Layout.Levels.front().Dimensions;
		constants.Dimensions = glm::uvec4(dimensions, levels);
		constants.Batch = glm::uvec4(gi.Layout.BatchVoxels, 0, 0, 0);
		for (uint32_t level = 0; level < levels; level++)
		{
			const VoxelClipmap::LevelState& state = gi.Clipmap->GetLevel(level);
			const double voxelSize = static_cast<double>(gi.Layout.Levels[level].VoxelSize);
			RenderData::GIVoxelLevelData& data = constants.Levels[level];
			const glm::vec3 origin = glm::vec3(glm::dvec3(state.Window) * voxelSize - cameraPosition);
			const bool valid = !state.Valid.IsEmpty();
			data.Origin = glm::vec4(origin, gi.Layout.Levels[level].VoxelSize);
			data.Texel = glm::ivec4(glm::ivec3(GlobalIllumination::GetTexel(state.Window, dimensions)), valid ? 1 : 0);
			data.ValidMinimum = glm::ivec4(glm::ivec3(state.Valid.Minimum - state.Window), 0);
			data.ValidMaximum = glm::ivec4(glm::ivec3(state.Valid.Maximum - state.Window), 0);
			data.Anchor = glm::vec4(glm::vec3(glm::dvec3(state.Anchor) * voxelSize), gi.Layout.Levels[level].Drop);
		}
		// The probe field, snapped to whole top-cascade steps around the camera so every probe keeps its world position.
		const ProbeCascadeLayout& firstCascade = gi.Layout.Cascades.front();
		const glm::dvec3 fieldMinimum = GlobalIllumination::GetFieldMinimum(gi.Layout, cameraPosition);
		const glm::vec3 fieldOrigin(fieldMinimum - cameraPosition);
		constants.FieldOrigin = glm::vec4(fieldOrigin, firstCascade.Spacing);
		constants.FieldGrid = glm::uvec4(firstCascade.Grid, static_cast<uint32_t>(gi.Layout.Cascades.size()));
		constants.SolidAngleNorms = gi.SolidAngleNorms;

		// The field's history (Docs/DeveloperGuide.md, "Global illumination": History) goes on from the frame before when that
		// frame of this renderer recorded its light whole and used its field, and this frame cuts nothing (a rebuild, another
		// render scene, a window's jump): the textures then hold that frame's field, its probes at their world places. A scroll
		// keeps the probes both grids share; those it brings in start again (FieldReduce.comp). ResetHistory (TAA's: a view
		// switched, a capture's incomplete frame) leaves it: the light it holds is the world's, whatever the screen shows.
		const VoxelFrame& work = gi.Frame;
		// Rays trace once every mesh in reach was met (as of the frame before): until then, and where they cannot be, the march stands in.
		// The first frame of either starts the history and the bounces again: they see the world a little differently, and what a
		// frame shows then depends on the frames of its own tracer alone.
		gi.PlannedRays = gi.Layout.Rays && !gi.RaysFailed && IsRaySceneReady();
		gi.VoxelsShown = options.LightingView == SceneLightingView::Voxels;
		const bool tracerChanged = gi.PlannedRays != gi.RayFrame;
		const glm::i64vec3 fieldProbe = GlobalIllumination::GetFieldProbeIndex(gi.Layout, fieldMinimum);
		const glm::i64vec3 shift = fieldProbe - gi.HistoryProbe;
		const glm::i64vec3 grid(firstCascade.Grid);
		const bool historyInGrid = glm::all(glm::lessThan(glm::abs(shift), grid));
		const bool historyGoesOn = gi.HistoryFrames > 0 && gi.FieldRender != 0 && gi.FieldRender == m_RenderCount
			&& gi.LastField.FieldSize.w > 0.0f && !work.Pending && !work.Cut && !work.Rebuilt && historyInGrid && !tracerChanged;
		gi.SetFieldHistory(historyGoesOn, shift);
		gi.HistoryProbe = fieldProbe;
		constants.FieldTexel = glm::ivec4(glm::ivec3(GlobalIllumination::GetFieldTexel(gi.Layout, fieldProbe)), 0);
		m_Stats.GIHistoryFrames = gi.HistoryFrames;

		// The near probes (GlobalIlluminationLayout::NearProbes): their grids, all with one minimum corner, snapped to whole steps of
		// the last near cascade's spacing around voxel level 0's window's center, the finest toroidal as the field's, its history
		// going on with the field's when the frame before recorded its light and the move keeps probes both grids share. Where the
		// last near cascade's probes lie among the top cascade's, their parents, from the minimum corners' difference (in double:
		// exact multiples of the spacings).
		const NearProbeLayout& nearLayout = gi.Layout.NearProbes;
		gi.NearFrame = gi.Near.Field && gi.Layout.Cascades.size() > 1
			&& nearLayout.Cascades.size() + 1 == gi.Layout.Cascades.size();
		if (gi.NearFrame)
		{
			const glm::dvec3 nearMinimum = GlobalIllumination::GetNearMinimum(gi.Layout, cameraPosition);
			const glm::i64vec3 nearProbe = GlobalIllumination::GetNearProbeIndex(gi.Layout, nearMinimum);
			const glm::i64vec3 nearShift = nearProbe - gi.NearHistoryProbe;
			const ProbeCascadeLayout& finest = nearLayout.Cascades.front();
			const bool nearInGrid = glm::all(glm::lessThan(glm::abs(nearShift), glm::i64vec3(finest.Grid)));
			const bool nearGoesOn = historyGoesOn && gi.NearRender != 0 && gi.NearRender == m_RenderCount && nearInGrid;
			const float parentSpacing = gi.Layout.Cascades.back().Spacing;
			constants.NearOrigin = glm::vec4(glm::vec3(nearMinimum - cameraPosition), finest.Spacing);
			constants.NearTexel = glm::ivec4(glm::ivec3(GlobalIllumination::GetNearTexel(gi.Layout, nearProbe)), 0);
			constants.NearHistory = glm::ivec4(nearGoesOn ? glm::ivec3(nearShift) : glm::ivec3(0), nearGoesOn ? 1 : 0);
			constants.NearParent = glm::vec4(glm::vec3((nearMinimum - fieldMinimum) / static_cast<double>(parentSpacing)), parentSpacing);
			gi.NearHistoryProbe = nearProbe;
		}

		// What the forward pass reads: the field (used unless the frame is pending) and voxel levels 0-2.
		RenderData::GIFieldConstants& field = m_GIFieldConstants;
		field = {};
		field.FieldOrigin = constants.FieldOrigin;
		field.FieldSize = glm::vec4(glm::vec3(firstCascade.Grid), work.Pending ? 0.0f : 1.0f);
		field.FieldCenter.w = gi.PlannedRays ? 1.0f : 0.0f;
		const float fieldReach = gi.Layout.FieldFullExtent.x + gi.Layout.FieldFade;
		field.FieldFade = glm::vec4(fieldReach, gi.Layout.FieldFullExtent.y + gi.Layout.FieldFade, fieldReach, gi.Layout.FieldFade);
		for (uint32_t level = 0; level < 3 && level < levels; level++)
		{
			const RenderData::GIVoxelLevelData& data = constants.Levels[level];
			field.VoxelOrigin[level] = glm::vec4(glm::vec3(data.Origin), data.Texel.w != 0 ? data.Origin.w : 0.0f);
			field.VoxelTexel[level] = glm::ivec4(glm::ivec3(data.Texel), 0);
			field.VoxelValidMinimum[level] = data.ValidMinimum;
			field.VoxelValidMaximum[level] = data.ValidMaximum;
		}
		field.VoxelDimensions = glm::vec4(glm::vec3(dimensions), m_Specification.GlobalIllumination.GapLight ? 1.0f : 0.0f);
		field.FieldTexel = glm::ivec4(glm::ivec3(constants.FieldTexel), m_Specification.GlobalIllumination.NeverBlack ? 1 : 0);
		if (gi.NearFrame)
		{
			// Their weight reaches 0 at their full extent plus the fade around their center, and their gather's biases are in voxels
			// of level 0.
			const float voxel = gi.Layout.Levels.front().VoxelSize;
			const float nearReach = nearLayout.FullExtent.x + nearLayout.Fade;
			field.NearOrigin = constants.NearOrigin;
			field.NearSize = glm::vec4(glm::vec3(nearLayout.Cascades.front().Grid), work.Pending ? 0.0f : 1.0f);
			field.NearFade = glm::vec4(nearReach, nearLayout.FullExtent.y + nearLayout.Fade, nearReach, nearLayout.Fade);
			field.NearTexel = constants.NearTexel;
			field.NearBias = glm::vec4(RenderData::c_GINearGatherNormalBiasVoxels * voxel, RenderData::c_GINearGatherViewBiasVoxels * voxel,
				nearLayout.Center, 0.0f);
		}

		// Re-injection (multi-bounce): VoxelInject reads the field the frame before left, when that frame of this renderer recorded its
		// light whole and used its field (not pending) and this frame cuts nothing (a rebuild or a jump starts again from one bounce).
		// Its constants are that frame's, relative to that frame's camera, with this frame's voxel levels moved there (the
		// visibility marches through the voxels as they are now); a camera-relative point plus Bounce.yzw is relative to it. The
		// field holds world positions, so a scroll or a move between the frames takes each point's light from the same place.
		const float bounceGain = GetBounceGain(m_Specification.GlobalIllumination, gi.Layout);
		const bool previousField = bounceGain > 0.0f && gi.FieldRender != 0 && gi.FieldRender == m_RenderCount && gi.LastField.FieldSize.w > 0.0f
			&& !work.Pending && !work.Cut && !work.Rebuilt && !tracerChanged;
		gi.PreviousField = gi.LastField;
		gi.PreviousField.FieldSize.w = previousField ? 1.0f : 0.0f;
		gi.PreviousField.NearSize.w = 0.0f; // Re-injection reads cascade 0's field alone (its frame's faces)
		for (uint32_t level = 0; level < 3 && level < levels; level++)
		{
			const VoxelClipmap::LevelState& state = gi.Clipmap->GetLevel(level);
			const double voxelSize = static_cast<double>(gi.Layout.Levels[level].VoxelSize);
			gi.PreviousField.VoxelOrigin[level] = glm::vec4(glm::vec3(glm::dvec3(state.Window) * voxelSize - gi.LastCamera), field.VoxelOrigin[level].w);
			gi.PreviousField.VoxelTexel[level] = field.VoxelTexel[level];
			gi.PreviousField.VoxelValidMinimum[level] = field.VoxelValidMinimum[level];
			gi.PreviousField.VoxelValidMaximum[level] = field.VoxelValidMaximum[level];
		}
		gi.PreviousField.VoxelDimensions = field.VoxelDimensions;
		constants.Bounce = glm::vec4(previousField ? bounceGain : 0.0f, glm::vec3(cameraPosition - gi.LastCamera));
		// Where something moves, for the field's history: the bounds of the frame's movers that moved since the frame before or
		// stopped c_GIHistoryMoverRestFrames frames ago or less, where they were the frame before (where a mover's shade was)
		// and where they were handed over to the static layer (below), relative to this camera. A mover's probes keep short histories for those frames after it stopped, so what they took in
		// of its approach leaves them as fast as the shade came (a history that grew from a few frames would keep a share of it
		// for as long again as it grew: a running mean forgets as 1 / n); after them a mover that waits where it stopped
		// (c_GIMoverRestSeconds) or stands still between moves is not one, and its probes' histories grow long again.
		gi.PreviousMoverBounds.swap(gi.MoverBounds);
		gi.MoverBounds.clear();
		const std::vector<GlobalIlluminationResources::MoverBox>& previousBounds = gi.PreviousMoverBounds;
		// Camera-relative floats moved back to the world: a still mover's bounds agree to well within a millimetre.
		constexpr double c_StillDistance = 1e-3;
		const auto findIn = [](const std::vector<GlobalIlluminationResources::MoverBox>& list, const GlobalIlluminationResources::MoverBox& box)
			-> const GlobalIlluminationResources::MoverBox*
		{
			for (const GlobalIlluminationResources::MoverBox& other : list)
			{
				const glm::dvec3 apart = glm::max(glm::abs(other.Minimum - box.Minimum), glm::abs(other.Maximum - box.Maximum));
				if (glm::max(apart.x, glm::max(apart.y, apart.z)) <= c_StillDistance)
					return &other;
			}
			return nullptr;
		};
		for (const RenderData::VoxelMover& mover : work.Movers)
		{
			const glm::dvec3 half(glm::abs(glm::vec3(mover.AxisX)) + glm::abs(glm::vec3(mover.AxisY)) + glm::abs(glm::vec3(mover.AxisZ)));
			const glm::dvec3 center = cameraPosition + glm::dvec3(glm::vec3(mover.Center));
			GlobalIlluminationResources::MoverBox box { center - half, center + half, 0 };
			const GlobalIlluminationResources::MoverBox* before = findIn(previousBounds, box);
			box.StillFrames = before ? std::min(before->StillFrames + 1, RenderData::c_GIHistoryMoverRestFrames + 1) : 0;
			gi.MoverBounds.push_back(box);
		}
		gi.HistoryRegionData.clear();
		uint32_t regionsLeftOut = 0;
		// `share`: of a whole history that the probes there keep at most (GIHistoryRegion).
		const auto addRegion = [&](const GlobalIlluminationResources::MoverBox& box, float share = 0.0f)
		{
			if (gi.HistoryRegionData.size() < RenderData::c_GIMaxHistoryRegions)
				gi.HistoryRegionData.push_back({ glm::vec4(glm::vec3(box.Minimum - cameraPosition), share), glm::vec4(glm::vec3(box.Maximum - cameraPosition), 0.0f) });
			else
				regionsLeftOut++;
		};
		// In order of need, so a full list leaves out the last: where the movers are now (their shade must follow them), where they
		// were if they moved on from there, then the hand-overs (below). The first two hold at most c_GIMaxMoverBoxes each.
		for (const GlobalIlluminationResources::MoverBox& box : gi.MoverBounds)
		{
			if (box.StillFrames <= RenderData::c_GIHistoryMoverRestFrames)
				addRegion(box);
		}
		// Where a mover was, if it moved on from there. A box that stood still the frame before and is gone now ended its rest:
		// its voxels fade over to the static layer (c_GIMoverFadeSeconds), whose light about it is not the movers' layer's (a
		// third more or less on the floor beside the Cornell box's prop), so it is a region while voxels fade and
		// c_GIHistoryMoverRestFrames frames after (the fades are not told apart: a frame with one keeps every hand-over).
		if (work.MoverFades == 0)
		{
			for (GlobalIlluminationResources::MoverBox& box : gi.HandedOverBounds)
				box.StillFrames++;
		}
		std::erase_if(gi.HandedOverBounds, [](const GlobalIlluminationResources::MoverBox& box) { return box.StillFrames > RenderData::c_GIHistoryMoverRestFrames; });
		for (const GlobalIlluminationResources::MoverBox& box : previousBounds)
		{
			if (findIn(gi.MoverBounds, box))
				continue;
			if (box.StillFrames == 0)
				addRegion(box);
			else if (gi.HandedOverBounds.size() < RenderData::c_GIMaxHistoryRegions)
				gi.HandedOverBounds.push_back({ box.Minimum, box.Maximum, 0 });
		}
		FollowGlobalIlluminationRayLight(renderScene, fieldMinimum);
		for (const GlobalIlluminationResources::RayCharacter& character : gi.Characters)
		{
			if (character.Box.StillFrames <= RenderData::c_GIHistoryMoverRestFrames)
				addRegion(character.Box);
		}
		for (const GlobalIlluminationResources::RayCharacter& character : gi.LeftCharacters)
			addRegion(character.Box);
		for (const GlobalIlluminationResources::RayLamp& lamp : gi.Lamps)
		{
			if (lamp.HistoryFrames <= 0.0f)
				continue;
			constexpr float c_Shortest = static_cast<float>(RenderData::c_GIHistoryMoverFrames);
			const float share = (lamp.HistoryFrames - c_Shortest) / (static_cast<float>(RenderData::c_GIHistoryFrames) - c_Shortest);
			addRegion(lamp.Box, glm::clamp(share, 0.0f, 1.0f));
			if (lamp.LeftHolds)
				addRegion(lamp.Left);
		}
		for (const GlobalIlluminationResources::MoverBox& box : gi.HandedOverBounds)
			addRegion(box);
		m_Stats.GIHistoryRegions = static_cast<uint32_t>(gi.HistoryRegionData.size());
		m_Stats.GIHistoryRegionsLeftOut = regionsLeftOut;
		constants.HistoryRegions = glm::uvec4(static_cast<uint32_t>(gi.HistoryRegionData.size()), 0u, 0u, 0u);
		constants.Orphan = glm::vec4(gi.Layout.OrphanWeight, 0.0f, 0.0f, 0.0f);
		gi.LastField = field;
		gi.LastCamera = cameraPosition;
		gi.FieldMinimum = fieldMinimum;

		m_Stats.GlobalIllumination = true;
		m_Stats.GlobalIlluminationPending = work.Pending;
		m_Stats.GlobalIlluminationSettled = !work.Pending && work.QueuedRegions == 0;
		m_Stats.GIVoxelizedTriangles = work.Triangles;
		m_Stats.GIQueuedRegions = work.QueuedRegions;
		m_Stats.GIWaitingProxies = work.WaitingProxies;
		m_Stats.GIMovingProxies = work.MovingProxies;
		m_Stats.GIMoverBricks = static_cast<uint32_t>(work.MoverBricks.size());
		m_Stats.GIMoverFades = work.MoverFades;
		m_Stats.GIMoversLeftOut = work.MoversLeftOut;
		m_Stats.GIUnvoxelizedSubmeshes = work.UnvoxelizedSubmeshes;
		if (work.UnvoxelizedSubmeshes > 0 && !gi.UnvoxelizedLogged)
		{
			ST_CORE_WARN("SceneRenderer '{}': global illumination leaves out submeshes past a mesh's {}th (or past a frame's limits): {} in "
				"this frame's regions (GIUnvoxelizedSubmeshes); a closed mesh missing some is voxelized open", m_Specification.DebugName,
				RenderData::c_VoxelItemMaxSubmesh + 1, work.UnvoxelizedSubmeshes);
			gi.UnvoxelizedLogged = true;
		}
	}

	void SceneRenderer::FollowGlobalIlluminationRayLight(const RenderScene& renderScene, const glm::dvec3& fieldMinimum)
	{
		GlobalIlluminationResources& gi = *m_GI;
		gi.RaysChanged = false;
		gi.LampsRecolored = false;
		gi.LampsFlicker = false;
		if (!gi.PlannedRays)
		{
			gi.Characters.clear();
			gi.LeftCharacters.clear();
			gi.Lamps.clear();
			gi.LampScene = 0;
			gi.RaysWaited = false;
			return;
		}
		// A material, a texture or a mesh that came since the scene was ready changes hits without a word: the light settles from
		// the frame on in which the last of them is there.
		const RaySceneStats& rayScene = m_RayTracingScene->GetStats();
		const bool raysWait = rayScene.MeshesWaiting + rayScene.MaterialsWaiting + rayScene.TexturesWaiting > 0;
		gi.RaysChanged = gi.RaysWaited && !raysWait;
		gi.RaysWaited = raysWait;
		const glm::dvec3 fieldMaximum = fieldMinimum + glm::dvec3(gi.Layout.FieldExtent);
		const auto reachesField = [&](const GlobalIlluminationResources::MoverBox& box)
		{
			return glm::all(glm::lessThanEqual(box.Minimum, fieldMaximum)) && glm::all(glm::greaterThanEqual(box.Maximum, fieldMinimum));
		};
		// The characters the frame before met (this frame's are chosen after this), where they are now.
		gi.PreviousCharacters.swap(gi.Characters);
		gi.Characters.clear();
		const auto findCharacter = [](const std::vector<GlobalIlluminationResources::RayCharacter>& list, uint32_t proxy) -> const GlobalIlluminationResources::RayCharacter*
		{
			const auto found = std::lower_bound(list.begin(), list.end(), proxy, [](const GlobalIlluminationResources::RayCharacter& other, uint32_t value) { return other.Proxy < value; });
			return found != list.end() && found->Proxy == proxy ? &*found : nullptr;
		};
		// In the same pose at the same place.
		const auto isStill = [](const GlobalIlluminationResources::RayCharacter& a, const GlobalIlluminationResources::RayCharacter& b)
		{
			return a.PaletteVersion == b.PaletteVersion && a.Transform == b.Transform;
		};
		for (const RenderData::RayCharacter& met : m_RayTracingScene->GetCharacters())
		{
			if (met.Proxy >= renderScene.GetProxyCapacity() || (renderScene.GetProxyFlags(met.Proxy) & RenderProxyFlags::Skin) == 0)
				continue;
			const AABB& bounds = renderScene.GetWorldBounds(met.Proxy);
			GlobalIlluminationResources::RayCharacter character { met.Proxy, renderScene.GetPaletteVersion(met.Proxy), renderScene.GetWorldTransform(met.Proxy),
				{ glm::dvec3(bounds.Min), glm::dvec3(bounds.Max), 0 } };
			const GlobalIlluminationResources::RayCharacter* before = findCharacter(gi.PreviousCharacters, met.Proxy);
			const bool still = before && isStill(*before, character);
			if (still)
				character.Box.StillFrames = std::min(before->Box.StillFrames + 1, RenderData::c_GIHistoryMoverRestFrames + 1);
			if (!reachesField(character.Box))
				continue;
			gi.RaysChanged = gi.RaysChanged || !still;
			gi.Characters.push_back(character);
		}
		// Where one was the frame before that moved on, or is gone. The places left earlier stay as long as a resting mover's does,
		// but those the character still reaches, whose own region holds them.
		const auto overlap = [](const GlobalIlluminationResources::MoverBox& a, const GlobalIlluminationResources::MoverBox& b)
		{
			return glm::all(glm::lessThanEqual(a.Minimum, b.Maximum)) && glm::all(glm::greaterThanEqual(a.Maximum, b.Minimum));
		};
		for (GlobalIlluminationResources::RayCharacter& left : gi.LeftCharacters)
			left.Box.StillFrames++;
		std::erase_if(gi.LeftCharacters, [&](const GlobalIlluminationResources::RayCharacter& left)
		{
			const GlobalIlluminationResources::RayCharacter* now = findCharacter(gi.Characters, left.Proxy);
			return left.Box.StillFrames > RenderData::c_GIHistoryMoverRestFrames || (now && overlap(left.Box, now->Box));
		});
		for (const GlobalIlluminationResources::RayCharacter& before : gi.PreviousCharacters)
		{
			const GlobalIlluminationResources::RayCharacter* now = findCharacter(gi.Characters, before.Proxy);
			if (!now || !isStill(before, *now))
			{
				gi.LeftCharacters.push_back(before);
				gi.LeftCharacters.back().Box.StillFrames = 0;
			}
			gi.RaysChanged = gi.RaysChanged || !now;
		}

		// The lights that changed since the frame before join those followed already.
		const RenderLights& lights = renderScene.GetLights();
		const std::span<const RenderData::LightRecord> records = lights.GetRecords();
		gi.LampChanges.clear();
		if (gi.LampScene != renderScene.GetId() || !lights.GetChanges(gi.LampVersion, gi.LampChanges))
		{
			gi.LampRecords.assign(records.begin(), records.end());
			gi.Lamps.clear();
			gi.RaysChanged = true;
		}
		const auto getColor = [](const RenderData::LightRecord& record) { return record.SpotAngles.z != 0.0f ? glm::vec3(record.Color) : glm::vec3(0.0f); };
		const auto getReach = [](const RenderData::LightRecord& record)
		{
			const glm::dvec3 center(glm::vec3(record.Bounds));
			const glm::dvec3 radius(static_cast<double>(record.Bounds.w));
			return GlobalIlluminationResources::MoverBox { center - radius, center + radius, 0 };
		};
		std::sort(gi.LampChanges.begin(), gi.LampChanges.end());
		gi.LampChanges.erase(std::unique(gi.LampChanges.begin(), gi.LampChanges.end()), gi.LampChanges.end());
		gi.LampRecords.resize(records.size());
		for (const uint32_t index : gi.LampChanges)
		{
			if (index >= records.size())
				continue;
			const RenderData::LightRecord before = gi.LampRecords[index];
			const RenderData::LightRecord& now = records[index];
			gi.LampRecords[index] = now;
			// Plain floats without padding.
			if (std::memcmp(&before, &now, sizeof(now)) == 0)
				continue;
			// A record lights nothing where its light is not drawn.
			const bool drawnBefore = before.SpotAngles.z != 0.0f;
			const bool drawn = now.SpotAngles.z != 0.0f;
			const GlobalIlluminationResources::MoverBox reachBefore = getReach(before);
			const GlobalIlluminationResources::MoverBox reach = getReach(now);
			if (!(drawnBefore && reachesField(reachBefore)) && !(drawn && reachesField(reach)))
				continue;
			auto lamp = std::lower_bound(gi.Lamps.begin(), gi.Lamps.end(), index, [](const GlobalIlluminationResources::RayLamp& other, uint32_t record) { return other.Record < record; });
			if (lamp == gi.Lamps.end() || lamp->Record != index)
			{
				GlobalIlluminationResources::RayLamp followed;
				followed.Record = index;
				followed.Held = getColor(before);
				lamp = gi.Lamps.insert(lamp, followed);
			}
			// Anything but its color: it moved, turned, came or went, and all of its light is another, here and where it was.
			RenderData::LightRecord recolored = before;
			recolored.Color = now.Color;
			if (std::memcmp(&recolored, &now, sizeof(now)) != 0)
			{
				lamp->FollowFrames = RenderData::c_GIHistoryMoverRestFrames + 1;
				lamp->Moved = true;
				if (drawnBefore && drawn && before.Bounds != now.Bounds)
				{
					lamp->Left = reachBefore;
					lamp->LeftHolds = true;
				}
			}
			lamp->Box = drawn ? reach : reachBefore;
		}
		gi.LampScene = renderScene.GetId();
		gi.LampVersion = lights.GetVersion();

		// How long the histories in reach of each are. One that moved, came or went shortens them as a mover does. One whose color
		// changed shortens them by how far it lies from what they hold, which follows it as a running mean over those frames does: a
		// flame that flickers about its brightness leaves a room's probes the frames their rays need, a fade is followed closely, and
		// once the light stands still the histories take in what is left of the change as if it had come at once.
		const auto getLargest = [](const glm::vec3& color) { return glm::max(color.x, glm::max(color.y, color.z)); };
		bool lampsUnsteady = false;
		for (GlobalIlluminationResources::RayLamp& lamp : gi.Lamps)
		{
			const glm::vec3 color = getColor(gi.LampRecords[lamp.Record]);
			const bool changedNow = lamp.Box.StillFrames == 0;
			const float largest = std::max(getLargest(color), getLargest(lamp.Held));
			const float change = largest > 0.0f ? getLargest(glm::abs(color - lamp.Held)) / largest : 0.0f;
			const bool differs = change >= RenderData::c_GIHistoryLightJump;
			// A flame may hold each brightness for some frames: a lamp known to flicker, or followed twice already for its color alone, stands
			// still only after a whole window, and any is remembered that long.
			constexpr uint32_t c_FlameSteps = 2;
			const bool flickered = lamp.Flicker.Known && lamp.Flicker.Flickers;
			const uint32_t rest = lamp.Steps >= c_FlameSteps ? RenderData::c_GILampWindowFrames : RenderData::c_GIHistoryMoverRestFrames;
			const uint32_t stillFrames = lamp.Box.StillFrames++;
			const bool stands = stillFrames >= rest;
			if (lamp.FollowFrames == 0 && differs && stands)
			{
				lamp.FollowFrames = RenderData::c_GIHistoryMoverRestFrames + 1;
				lamp.Steps++;
			}
			else if (lamp.FollowFrames == 0 && stillFrames >= RenderData::c_GILampWindowFrames)
				lamp.Done = true;
			if (lamp.Moved)
			{
				lamp.Flicker = {};
				lamp.Steps = 0;
				lamp.Recolored = false;
			}
			else
			{
				lamp.Flicker.Add(color);
				// The light settles anew when a lamp's color starts to change, and when it leaves the range it flickered in.
				if ((differs && !lamp.Recolored && !flickered) || (flickered && !lamp.Flicker.Known))
					gi.RaysChanged = true;
				lamp.Recolored = differs || (lamp.Recolored && (!stands || lamp.FollowFrames > 0));
			}
			if (lamp.Flicker.Known && lamp.Flicker.Flickers)
				lamp.Steps = c_FlameSteps; // Also once its brightness leaves the range it flickered in
			lampsUnsteady = lampsUnsteady || (lamp.Recolored && !(lamp.Flicker.Known && lamp.Flicker.Flickers));
			gi.LampsFlicker = gi.LampsFlicker || lamp.Recolored;
			if (lamp.FollowFrames > 0)
			{
				gi.RaysChanged = gi.RaysChanged || changedNow || lamp.FollowFrames == RenderData::c_GIHistoryMoverRestFrames + 1;
				lamp.HistoryFrames = static_cast<float>(RenderData::c_GIHistoryMoverFrames);
				lamp.Held = color;
				lamp.FollowFrames--;
				lamp.Moved = lamp.Moved && lamp.FollowFrames > 0;
				continue;
			}
			lamp.LeftHolds = false;
			lamp.HistoryFrames = 0.0f;
			// What it changes by less adds up, for Held stays.
			if (differs)
			{
				gi.LampsRecolored = gi.LampsRecolored || changedNow;
				// Known to fade: what it lights is not settled until it stands still, as after any other change.
				gi.RaysChanged = gi.RaysChanged || (changedNow && lamp.Flicker.Known && !lamp.Flicker.Flickers);
				lamp.HistoryFrames = GlobalIllumination::GetLampHistoryFrames(change);
				lamp.Held += (color - lamp.Held) / lamp.HistoryFrames;
			}
		}
		gi.LampsFlicker = gi.LampsFlicker && !lampsUnsteady;
		std::erase_if(gi.Lamps, [](const GlobalIlluminationResources::RayLamp& lamp) { return lamp.Done; });
	}

	void SceneRenderer::SettleGlobalIllumination(const RenderData::FrameConstants& frame)
	{
		GlobalIlluminationResources& gi = *m_GI;
		// With re-injection each bounce arrives a frame after the one before it: the light settles GetSettleFrames frames (by the
		// brightest albedo voxelized) after its inputs last changed (the voxels, the sun, the sky, the field's place) or the
		// bounce last started over (a cut, a frame that read no field of the frame before). One bounce is a function of the
		// frame's voxels: settled with them.
		GlobalIlluminationResources::LightInputs inputs;
		inputs.Light.SunDirection = frame.DirectionalLightDirection;
		inputs.Light.SunColor = frame.DirectionalLightColor;
		inputs.Light.Ambient = frame.AmbientColor;
		inputs.Light.Environment = frame.EnvironmentParams;
		inputs.Light.EnvironmentCube = GetEnvironmentCube();
		if (m_Environment && m_Environment->Atmosphere)
		{
			if (gi.LitAtmosphere != m_Environment->Atmosphere)
				gi.LitAtmosphereNumber++;
			gi.LitAtmosphere = m_Environment->Atmosphere;
			inputs.Light.Atmosphere = gi.LitAtmosphereNumber;
			inputs.Light.AtmosphereSun = m_Environment->AtmosphereSun;
		}
		inputs.FieldMinimum = gi.FieldMinimum;
		// The field's history then takes GetGIHistorySettleFrames more to take in the settled light, and as many after it started
		// again or the light changed. The field's place is no change of the light for it: a scroll keeps each probe's history
		// (those it brings in, at the field's faded edge, start again).
		const VoxelFrame& work = gi.Frame;
		GlobalIlluminationResources::LightInputs placed = gi.SettleInputs;
		placed.FieldMinimum = inputs.FieldMinimum;
		const bool lightChanged = !work.Batches.empty() || work.MaterialsChanged || work.MoversChanged || gi.RaysChanged || inputs != placed;
		const bool inputsChanged = lightChanged || inputs != gi.SettleInputs;
		const bool changed = gi.Constants.Bounce.x <= 0.0f || inputsChanged;
		const bool recolored = gi.LampsRecolored;
		// The light jumped (a light switched, a sun dragged or set, the sky changed): every probe holds this frame alone (its
		// turn goes on: the frame's first bounce, as a still view of the new light sees it in that turn), then a frame more each
		// frame up to c_GIHistoryJumpFrames while the bounces build up, as after the history started again (a cut, a pending
		// frame, a frame after one without the field), so no frame of the climb stays in it for long; the history then grows
		// again, a frame at a time (FieldReduce.comp).
		// Light that changes by less (a sun on its course, a light fading) keeps at most c_GIHistoryJumpFrames jumps of its change
		// in the history: c_GIHistoryJumpFrames frames at a jump a frame, the whole history at a 64th of one, so the field
		// follows a slow sun as it follows a fast one, its rays still turning (the history grows again a frame at a time once
		// the light stands still).
		const float lightChange = GlobalIllumination::GetLightChange(gi.SettleInputs.Light, inputs.Light);
		const bool lightJumped = lightChange > 1.0f;
		const bool restarted = gi.Constants.History.w == 0;
		const bool jumped = restarted || lightJumped;
		// The frame's turn of the rays: 0 where the history starts again, else the next one, but held while the light jumps frame
		// after frame (a sun dragged in the editor, a fast scripted day): each such frame holds that frame alone, and with the rays
		// turning as well every frame would draw another turn's blotches, a crawl over the whole field that fixed rays never had;
		// held, the field shows one turn's, which follow the light as fixed rays did. The turns go on once the light stops jumping.
		const bool holdTurn = !restarted && lightJumped && gi.LightJumped;
		gi.SetFieldTurn(restarted ? 0u : holdTurn ? gi.Turn : gi.Turn + 1u);
		gi.LightJumped = lightJumped;
		m_Stats.GITurn = gi.Turn;
		gi.SettleInputs = inputs;
		gi.ClimbFrames = jumped ? 0 : gi.ClimbFrames + 1;
		const uint32_t settleFrames = GlobalIllumination::GetSettleFrames(gi.Clipmap->GetBounceAlbedo() * GetBounceGain(m_Specification.GlobalIllumination, gi.Layout));
		constexpr float c_JumpFrames = static_cast<float>(RenderData::c_GIHistoryJumpFrames);
		if (gi.ClimbFrames < std::max(settleFrames, 1u))
			gi.Constants.HistoryLimits.x = std::min(static_cast<float>(gi.ClimbFrames + 1), c_JumpFrames);
		else if (lightChange * gi.Constants.HistoryLimits.x > c_JumpFrames)
			gi.Constants.HistoryLimits.x = std::max(c_JumpFrames / lightChange, c_JumpFrames);
		// The traced probes' tests for light that changed, less strict where only the sun and the sky may change it.
		const bool objectsChanged = work.MaterialsChanged || work.MoversChanged || work.MoverFades > 0 || gi.RaysChanged || recolored;
		gi.SteadyObjectFrames = objectsChanged ? 0 : gi.SteadyObjectFrames + 1;
		if (gi.PlannedRays && gi.SteadyObjectFrames >= RenderData::c_GIHistorySteadyFrames)
			gi.Constants.HistoryTuning[0] *= RenderData::c_GIHistorySteadyTests;
		gi.StableFrames = changed || recolored ? 0 : gi.StableFrames + 1;
		gi.StableInputFrames = lightChanged || recolored ? 0 : gi.StableInputFrames + 1;
		gi.StableFramesBesideLamps = changed ? 0 : gi.StableFramesBesideLamps + 1;
		gi.StableInputFramesBesideLamps = lightChanged ? 0 : gi.StableInputFramesBesideLamps + 1;
		// Whole cycles of turns (GI/FieldReduce.comp): once the light's inputs have stood still for the bounces' climb and
		// GetGIHistoryCycleDelayFrames more, cascade 0's probes average whole cycles of GetGIHistoryTurns frames, the frame's place in
		// them in HistoryLimits.w (the first cycle's frames as they are, later ones as many on modulo the cycle, which a
		// float keeps exactly); -1 while the light is not still.
		const uint32_t stillFrames = std::min(gi.ClimbFrames, gi.StableInputFrames);
		const uint32_t cycleStart = std::max(settleFrames, 1u) + RenderData::GetGIHistoryCycleDelayFrames(gi.PlannedRays);
		gi.Constants.HistoryLimits.w = GlobalIllumination::GetHistoryCycleFrame(stillFrames, cycleStart, RenderData::GetGIHistoryTurns(gi.PlannedRays));
		m_Stats.GISettleFrames = settleFrames;
		// One bounce is a function of the frame's voxels (settled with them, whatever the field read before): only the history waits.
		const bool bounces = gi.Constants.Bounce.x > 0.0f || GetBounceGain(m_Specification.GlobalIllumination, gi.Layout) > 0.0f;
		// Beside lamps that flicker and nothing else that changes the histories hold their mean, as good as it gets.
		const uint32_t stableFrames = gi.LampsFlicker ? gi.StableFramesBesideLamps : gi.StableFrames;
		const uint32_t stableInputFrames = gi.LampsFlicker ? gi.StableInputFramesBesideLamps : gi.StableInputFrames;
		const uint32_t historyFrames = RenderData::GetGIHistorySettleFrames(gi.PlannedRays);
		const bool bouncesSettled = !bounces || stableFrames >= settleFrames + historyFrames;
		const bool historySettled = gi.HistoryFrames >= historyFrames && stableInputFrames >= historyFrames;
		// Rays that wait for the scene's structures start the history again when they come, and what loads yet changes what they hit.
		m_Stats.GlobalIlluminationWaitsForRays = gi.Layout.Rays && !m_RayTracingFailed && !gi.RaysFailed && (!gi.PlannedRays || gi.RaysWaited);
		if (!bouncesSettled || !historySettled || m_Stats.GlobalIlluminationWaitsForRays)
			m_Stats.GlobalIlluminationSettled = false;
	}

	bool SceneRenderer::RecordGlobalIllumination(nvrhi::ICommandList* commandList)
	{
		ST_PROFILE_FUNCTION();
		GlobalIlluminationResources& gi = *m_GI;
		const VoxelFrame& frame = gi.Frame;
		commandList->writeBuffer(gi.ConstantBuffer, &gi.Constants, sizeof(gi.Constants));
		commandList->writeBuffer(gi.PreviousFieldBuffer, &gi.PreviousField, sizeof(gi.PreviousField));
		if (!gi.HistoryRegionData.empty())
			commandList->writeBuffer(gi.HistoryRegions, gi.HistoryRegionData.data(), gi.HistoryRegionData.size() * sizeof(RenderData::GIHistoryRegion));
		if (!gi.Cleared)
		{
			// Their first frame: no voxel holds garbage, also where no region reached yet.
			for (GlobalIlluminationResources::Level& level : gi.Levels)
			{
				commandList->clearTextureFloat(level.Material, nvrhi::AllSubresources, nvrhi::Color(0.0f));
				commandList->clearTextureUInt(level.Emission, nvrhi::AllSubresources, 0);
				commandList->clearTextureFloat(level.Normal, nvrhi::AllSubresources, nvrhi::Color(0.0f));
				commandList->clearTextureFloat(level.Radiance, nvrhi::AllSubresources, nvrhi::Color(0.0f));
				commandList->clearTextureUInt(level.Cells, nvrhi::AllSubresources, 0);
			}
			for (GlobalIlluminationResources::Cascade& cascade : gi.Cascades)
			{
				for (nvrhi::ITexture* texture : { cascade.Validity.Get(), cascade.Origins.Get(), cascade.WeightsA.Get(), cascade.WeightsB.Get(), cascade.Atlas.Get() })
				{
					if (texture)
						commandList->clearTextureFloat(texture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
				}
			}
			commandList->clearTextureFloat(gi.Field, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			commandList->clearTextureUInt(gi.FieldDepth, nvrhi::AllSubresources, 0);
			commandList->clearTextureFloat(gi.FieldIrradiance, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			commandList->clearTextureFloat(gi.FieldHistory, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			commandList->clearTextureFloat(gi.FrameField, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			commandList->clearTextureFloat(gi.FieldMean, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			commandList->clearTextureFloat(gi.FieldIrradianceMean, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			commandList->clearTextureFloat(gi.FieldBound, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			// The near probes' too: their reduce blends what their textures held before (by a weight of 1 on their first frame, which
			// garbage that is not a number would still reach).
			GlobalIlluminationResources::NearProbeTextures& nearTextures = gi.Near;
			for (GlobalIlluminationResources::Cascade& cascade : nearTextures.Cascades)
			{
				for (nvrhi::ITexture* texture : { cascade.Validity.Get(), cascade.Origins.Get(), cascade.WeightsA.Get(), cascade.WeightsB.Get(), cascade.Atlas.Get() })
				{
					if (texture)
						commandList->clearTextureFloat(texture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
				}
			}
			for (nvrhi::ITexture* texture : { nearTextures.Field.Get(), nearTextures.Irradiance.Get(), nearTextures.History.Get(), nearTextures.FieldMean.Get(), nearTextures.IrradianceMean.Get(),
				nearTextures.Unused.Get() })
			{
				if (texture)
					commandList->clearTextureFloat(texture, nvrhi::AllSubresources, nvrhi::Color(0.0f));
			}
			if (nearTextures.Depth)
				commandList->clearTextureUInt(nearTextures.Depth, nvrhi::AllSubresources, 0);
			gi.Cleared = true;
		}
		commandList->clearBufferUInt(gi.Counters, 0);

		// The material table: whole, when it changed (a buffer that grows makes the binding sets again).
		const std::span<const RenderData::GIMaterial> materials = gi.Clipmap->GetMaterials();
		if (materials.size() > gi.MaterialCapacity || !gi.Materials)
		{
			uint32_t capacity = std::max<uint32_t>(gi.MaterialCapacity, 256);
			while (capacity < materials.size())
				capacity *= 2;
			nvrhi::BufferDesc desc;
			desc.byteSize = static_cast<uint64_t>(capacity) * sizeof(RenderData::GIMaterial);
			desc.structStride = sizeof(RenderData::GIMaterial);
			desc.initialState = nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			desc.debugName = m_Specification.DebugName + ".GI.Materials";
			nvrhi::BufferHandle buffer = m_Device->createBuffer(desc);
			if (!buffer)
			{
				m_Errors.Report("failed to create global illumination's material table; its voxels wait");
				return false;
			}
			if (gi.Materials)
				Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(gi.Materials.Get()) });
			gi.MemoryBytes += desc.byteSize - static_cast<uint64_t>(gi.MaterialCapacity) * sizeof(RenderData::GIMaterial);
			gi.Materials = buffer;
			gi.MaterialCapacity = capacity;
			if (!materials.empty())
				commandList->writeBuffer(gi.Materials, materials.data(), materials.size_bytes());
		}
		else if (frame.MaterialsChanged && !materials.empty())
		{
			commandList->writeBuffer(gi.Materials, materials.data(), materials.size_bytes());
		}

		// The dynamic layer of moving objects, around the voxelization: first the bricks whose fade starts take what they show
		// (the layer of the frame before is still in the textures), then the bricks it wrote last put back what they held (the
		// voxelizer then writes the static voxels alone), afterwards this frame's bricks written again. No pass while nothing
		// moves or fades. A level's bricks are one dispatch, followed by a barrier: the level's bricks written after those put
		// back go through the same binding set, between whose dispatches NVRHI places none of its own.
		const auto dispatchMovers = [&](const std::vector<RenderData::VoxelMoverBrick>& bricks, uint32_t firstBrick, uint32_t mode)
		{
			nvrhi::ComputeState state;
			state.pipeline = gi.MoverPipeline;
			for (size_t first = 0; first < bricks.size();)
			{
				const uint32_t level = static_cast<uint32_t>(bricks[first].Texel.w);
				size_t end = first;
				while (end < bricks.size() && static_cast<uint32_t>(bricks[end].Texel.w) == level)
					end++;
				RenderData::VoxelMoverPassParameters parameters = {};
				parameters.Level = level;
				parameters.FirstBrick = firstBrick + static_cast<uint32_t>(first);
				parameters.BrickCount = static_cast<uint32_t>(end - first);
				parameters.Mode = mode;
				parameters.Flags = gi.Layout.Cells ? RenderData::c_VoxelPassCells : 0;
				state.bindings = { gi.MoverSets[level] };
				commandList->setComputeState(state);
				commandList->setPushConstants(&parameters, sizeof(parameters));
				commandList->dispatch(parameters.BrickCount);
				m_Stats.GIMoverDispatches++;
				const GlobalIlluminationResources::Level& textures = gi.Levels[level];
				commandList->setTextureState(textures.Material, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
				commandList->setTextureState(textures.Emission, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
				commandList->setTextureState(textures.Normal, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
				commandList->setTextureState(textures.Cells, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
				commandList->setBufferState(gi.MoverBackup, nvrhi::ResourceStates::UnorderedAccess);
				commandList->commitBarriers();
				first = end;
			}
		};
		const uint32_t restoredBricks = static_cast<uint32_t>(gi.ComposedBricks.size());
		if (restoredBricks > 0 || !frame.MoverBricks.empty())
		{
			ST_CORE_ASSERT(restoredBricks <= gi.Layout.MoverBricks && frame.MoverBricks.size() <= gi.Layout.MoverBricks, "SceneRenderer: more mover bricks than the layout holds");
			std::vector<RenderData::VoxelMoverBrick> bricks = gi.ComposedBricks;
			bricks.insert(bricks.end(), frame.MoverBricks.begin(), frame.MoverBricks.end());
			commandList->writeBuffer(gi.MoverBricks, bricks.data(), bricks.size() * sizeof(RenderData::VoxelMoverBrick));
			if (!frame.Movers.empty())
				commandList->writeBuffer(gi.MoverBoxes, frame.Movers.data(), frame.Movers.size() * sizeof(RenderData::VoxelMover));
			if (frame.MoverSnapshots > 0)
				dispatchMovers(frame.MoverBricks, restoredBricks, RenderData::c_VoxelMoverPassSnapshot);
			if (restoredBricks > 0)
			{
				dispatchMovers(gi.ComposedBricks, 0, RenderData::c_VoxelMoverPassRestore);
				gi.ComposedBricks.clear();
			}
		}
		const auto composeMovers = [&]()
		{
			if (frame.MoverBricks.empty())
				return;
			dispatchMovers(frame.MoverBricks, restoredBricks, RenderData::c_VoxelMoverPassCompose);
			gi.ComposedBricks = frame.MoverBricks;
		};
		if (frame.Batches.empty())
		{
			composeMovers();
			gi.Recorded = true;
			return RecordGlobalIlluminationLight(commandList);
		}

		// The geometry pool's tables, as the voxelizer reads them (the GPU-driven culling may not have run this frame).
		GeometryPool& pool = *Renderer::GetGeometryPool();
		if (!pool.RecordTableUploads(commandList))
		{
			m_Errors.Report("the geometry pool's tables could not be uploaded (see the previous error); global illumination's voxels wait");
			return false;
		}
		if (gi.BoundScene != m_SceneGPU || gi.BoundSceneBuffers != m_SceneGPU->GetBufferVersion() || gi.BoundPoolBuffers != pool.GetBufferVersion()
			|| gi.BoundPoolTables != pool.GetTableVersion() || gi.BoundMaterials != gi.Materials.Get() || !gi.VoxelSets[0])
		{
			for (uint32_t level = 0; level < gi.Levels.size(); level++)
			{
				const GlobalIlluminationResources::Level& textures = gi.Levels[level];
				nvrhi::BindingSetDesc desc;
				desc.bindings = {
					nvrhi::BindingSetItem::ConstantBuffer(1, gi.ConstantBuffer),
					nvrhi::BindingSetItem::PushConstants(2, sizeof(RenderData::VoxelPassParameters)),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_SceneGPU->GetInstanceBuffer()),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(30, gi.Materials),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(31, m_SceneGPU->GetMeshTableBuffer()),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(32, pool.GetEntryBuffer()),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(33, pool.GetSubmeshBuffer()),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(34, pool.GetLODBuffer()),
					nvrhi::BindingSetItem::RawBuffer_SRV(35, pool.GetPositionBuffer(GeometryArena::Static)),
					nvrhi::BindingSetItem::RawBuffer_SRV(36, pool.GetIndexBuffer()),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(37, gi.Regions),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(38, gi.Items),
					nvrhi::BindingSetItem::StructuredBuffer_SRV(39, gi.Groups),
					nvrhi::BindingSetItem::Texture_UAV(0, textures.Material, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
					nvrhi::BindingSetItem::Texture_UAV(1, textures.Emission, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
					nvrhi::BindingSetItem::Texture_UAV(2, textures.Normal, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
					nvrhi::BindingSetItem::RawBuffer_UAV(3, gi.Scratch),
					nvrhi::BindingSetItem::StructuredBuffer_UAV(4, gi.Tiles),
					nvrhi::BindingSetItem::RawBuffer_UAV(6, gi.Counters),
					nvrhi::BindingSetItem::Texture_UAV(7, textures.Cells, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D)
				};
				gi.TilesSets[level] = m_Device->createBindingSet(desc, gi.TilesLayout);
				desc.bindings.push_back(nvrhi::BindingSetItem::RawBuffer_UAV(5, gi.TileArguments));
				gi.VoxelSets[level] = m_Device->createBindingSet(desc, gi.VoxelLayout);
				if (!gi.VoxelSets[level] || !gi.TilesSets[level])
				{
					gi.VoxelSets[0] = nullptr; // Made again next frame
					m_Errors.Report("failed to create global illumination's voxelizer bindings; its voxels wait");
					return false;
				}
			}
			gi.BoundScene = m_SceneGPU;
			gi.BoundSceneBuffers = m_SceneGPU->GetBufferVersion();
			gi.BoundPoolBuffers = pool.GetBufferVersion();
			gi.BoundPoolTables = pool.GetTableVersion();
			gi.BoundMaterials = gi.Materials.Get();
		}

		commandList->writeBuffer(gi.Regions, frame.Regions.data(), frame.Regions.size() * sizeof(RenderData::VoxelRegion));
		if (!frame.Items.empty())
		{
			commandList->writeBuffer(gi.Items, frame.Items.data(), frame.Items.size() * sizeof(RenderData::VoxelWorkItem));
			commandList->writeBuffer(gi.Groups, frame.Groups.data(), frame.Groups.size() * sizeof(RenderData::VoxelBatch));
		}

		// Consecutive passes through one binding set read each other's writes to the scratch: explicit barriers between them.
		const auto scratchBarrier = [&]()
		{
			commandList->setBufferState(gi.Scratch, nvrhi::ResourceStates::UnorderedAccess);
			commandList->setBufferState(gi.Tiles, nvrhi::ResourceStates::UnorderedAccess);
			commandList->setBufferState(gi.Counters, nvrhi::ResourceStates::UnorderedAccess);
			commandList->commitBarriers();
		};
		for (const VoxelFrameBatch& batch : frame.Batches)
		{
			RenderData::VoxelPassParameters parameters = {};
			parameters.Level = batch.Level;
			parameters.FirstRegion = batch.FirstRegion;
			parameters.RegionCount = batch.RegionCount;
			parameters.FirstGroup = batch.FirstGroup;
			parameters.Voxels = batch.Voxels;
			parameters.Columns = batch.Columns;
			parameters.GroupCount = batch.GroupCount;
			parameters.Flags = gi.Layout.Cells ? RenderData::c_VoxelPassCells : 0;
			nvrhi::IBindingSet* voxelSet = gi.VoxelSets[batch.Level];

			commandList->clearBufferUInt(gi.Scratch, 0);
			const uint32_t arguments[4] = { 0, 1, 1, 0 };
			commandList->writeBuffer(gi.TileArguments, arguments, sizeof(arguments));

			nvrhi::ComputeState state;
			state.bindings = { voxelSet };
			// The triangles, in dispatches of at most c_MaxDispatchGroups groups.
			state.pipeline = gi.TrianglesPipeline;
			commandList->setComputeState(state);
			for (uint32_t first = 0; first < batch.GroupCount; first += c_MaxDispatchGroups)
			{
				RenderData::VoxelPassParameters part = parameters;
				part.FirstGroup = batch.FirstGroup + first;
				part.GroupCount = std::min(c_MaxDispatchGroups, batch.GroupCount - first);
				commandList->setPushConstants(&part, sizeof(part));
				commandList->dispatch(part.GroupCount);
			}
			scratchBarrier();

			// The large triangles' tiles, as many groups as VoxelTriangles listed.
			nvrhi::ComputeState tilesState;
			tilesState.pipeline = gi.TilesPipeline;
			tilesState.bindings = { gi.TilesSets[batch.Level] };
			tilesState.indirectParams = gi.TileArguments;
			commandList->setComputeState(tilesState);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatchIndirect(0);
			scratchBarrier();

			state.pipeline = gi.FillPipeline;
			commandList->setComputeState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch(DivideUp(batch.Columns, c_GroupSize));
			scratchBarrier();

			state.pipeline = gi.FinalizePipeline;
			commandList->setComputeState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch(DivideUp(batch.Voxels, c_GroupSize));
			scratchBarrier();
		}

		composeMovers();
		gi.Recorded = true;
		return RecordGlobalIlluminationLight(commandList);
	}

	void SceneRenderer::BindGlobalIlluminationRays()
	{
		GlobalIlluminationResources& gi = *m_GI;
		if (!gi.Layout.Rays || gi.RaysBound)
			return;
		if (gi.RaysPause > 0)
		{
			gi.RaysPause--;
			return;
		}
		gi.RaysBound = MakeGlobalIlluminationRaySets();
		if (gi.RaysBound)
		{
			gi.RaysFailed = false;
			return;
		}
		// The march stands in, and the log says why: once, however often it is tried again (from nothing).
		if (!gi.RaysFailed)
			m_Errors.Report("failed to create the pipelines or bindings of global illumination's rays; it marches through its voxels");
		gi.RaysFailed = true;
		gi.RaysPause = c_RayTracingPauseFrames;
		for (GlobalIlluminationResources::Pass* pass : gi.GetRayPasses())
			*pass = {};
	}

	bool SceneRenderer::MakeGlobalIlluminationRaySets()
	{
		GlobalIlluminationResources& gi = *m_GI;
		if (m_RayTracingRefusal == RayTracingRefusal::GlobalIllumination)
			return false;
		if (!m_RayTracingPrograms)
			m_RayTracingPrograms = RayTracingPrograms::Create(m_Device);
		if (!m_RayTracingPrograms)
			return false;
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
		bool created = true;
		// `traces`: a pipeline with the scene's, the bindless textures' and the ray tracing scene's sets before the pass's own.
		const auto makeSet = [&](GlobalIlluminationResources::Pass& pass, const nvrhi::BindingSetDesc& desc, const char* shader, bool traces)
		{
			pass.Traces = traces;
			if (!pass.Layout)
			{
				pass.Layout = GetLayoutFor(desc);
				if (pass.Layout && traces)
				{
					nvrhi::ComputePipelineDesc pipeline;
					pipeline.CS = Renderer::GetShaderLibrary().Get(shader);
					ST_CORE_VERIFY(pipeline.CS, "SceneRenderer: shader {} is missing", shader);
					pipeline.bindingLayouts = { m_SceneBindingLayout, Renderer::GetBindlessTextures().GetLayout(), m_RayTracingPrograms->Layout, pass.Layout };
					pass.Pipeline = Renderer::GetPipelines().GetComputePipeline(pipeline);
				}
				else if (pass.Layout)
					pass.Pipeline = CreateComputePipeline(shader, pass.Layout);
			}
			nvrhi::BindingSetHandle set = pass.Pipeline ? m_Device->createBindingSet(desc, pass.Layout) : nullptr;
			created = created && set;
			pass.Sets.push_back(set);
		};
		// What the rays of a cascade read of the GI's own (Include/GIRays.slang's slots): its probes, its parents' rays, and the field the
		// frame before left with the voxel levels its gather looks through.
		const auto traceSet = [&](const GlobalIlluminationResources::Cascade& cascade, const GlobalIlluminationResources::Cascade* parent, uint32_t pushBytes)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::PushConstants(5, pushBytes),
				nvrhi::BindingSetItem::ConstantBuffer(6, gi.ConstantBuffer),
				nvrhi::BindingSetItem::ConstantBuffer(7, gi.PreviousFieldBuffer),
				nvrhi::BindingSetItem::Sampler(12, gi.RepeatSampler)
			};
			add3D(desc, 91, cascade.Origins ? cascade.Origins : cascade.Validity);
			add3D(desc, 92, parent ? cascade.WeightsA.Get() : nullptr);
			add3D(desc, 93, parent ? cascade.WeightsB.Get() : nullptr);
			add3D(desc, 94, parent ? parent->Atlas.Get() : nullptr);
			add3D(desc, 95, gi.FrameField);
			add3D(desc, 96, gi.PreviousValidity);
			for (uint32_t level = 0; level < 3; level++)
				add3D(desc, 97 + level, level < gi.Levels.size() ? gi.Levels[level].Material.Get() : nullptr);
			add3D(desc, 100, gi.FieldDepth);
			addUAV(desc, 0, cascade.Atlas);
			return desc;
		};
		// The probes' parents' weights by rays between them (GI/ProbeWeights.comp's ST_GI_TRACED).
		const auto weightsSet = [&](const GlobalIlluminationResources::Cascade& cascade, const GlobalIlluminationResources::Cascade& parent, uint32_t pushBytes)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::PushConstants(5, pushBytes),
				nvrhi::BindingSetItem::ConstantBuffer(6, gi.ConstantBuffer)
			};
			add3D(desc, 91, cascade.Origins ? cascade.Origins : cascade.Validity);
			add3D(desc, 92, parent.Validity);
			addUAV(desc, 0, cascade.WeightsA);
			addUAV(desc, 1, cascade.WeightsB);
			return desc;
		};
		// Where the finest cascade's rays start: its probes the voxels moved, placed again among the triangles.
		const auto originSet = [&](const GlobalIlluminationResources::Cascade& cascade, uint32_t pushBytes)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::PushConstants(5, pushBytes),
				nvrhi::BindingSetItem::ConstantBuffer(6, gi.ConstantBuffer)
			};
			add3D(desc, 91, cascade.Validity);
			addUAV(desc, 0, cascade.Origins);
			return desc;
		};
		// FieldReduce.comp over the traced rays: what it reads and writes with the march, but the voxels.
		const auto reduceSet = [&](const GlobalIlluminationResources::Cascade& cascade, std::initializer_list<nvrhi::ITexture*> outputs, uint32_t pushBytes)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				nvrhi::BindingSetItem::ConstantBuffer(1, gi.ConstantBuffer),
				nvrhi::BindingSetItem::PushConstants(2, pushBytes),
				nvrhi::BindingSetItem::StructuredBuffer_SRV(61, gi.HistoryRegions)
			};
			add3D(desc, 57, cascade.Origins);
			add3D(desc, 62, cascade.Atlas);
			uint32_t slot = 0;
			for (nvrhi::ITexture* output : outputs)
				addUAV(desc, slot++, output);
			return desc;
		};
		for (size_t k = 0; k < gi.Cascades.size(); k++)
		{
			const GlobalIlluminationResources::Cascade* parent = k + 1 < gi.Cascades.size() ? &gi.Cascades[k + 1] : nullptr;
			makeSet(gi.Trace, traceSet(gi.Cascades[k], parent, sizeof(RenderData::GIProbePassParameters)), "GI/CascadeRays.comp", true);
			if (parent)
				makeSet(gi.TracedWeights, weightsSet(gi.Cascades[k], *parent, sizeof(RenderData::GIProbePassParameters)), "GI/ProbeWeightsRays.comp", true);
		}
		makeSet(gi.TracedOrigins, originSet(gi.Cascades.front(), sizeof(RenderData::GIProbePassParameters)), "GI/ProbeOriginRays.comp", true);
		makeSet(gi.TracedReduce, reduceSet(gi.Cascades.front(), { gi.Field, gi.FieldDepth, gi.FieldIrradiance, gi.FieldHistory, gi.FrameField, gi.FieldMean,
			gi.FieldIrradianceMean, gi.FieldBound }, sizeof(RenderData::GIProbePassParameters)), "GI/FieldReduceRays.comp", false);
		const GlobalIlluminationResources::NearProbeTextures& nearTextures = gi.Near;
		if (nearTextures.Field)
		{
			for (size_t k = 0; k < nearTextures.Cascades.size(); k++)
			{
				const GlobalIlluminationResources::Cascade& parent = k + 1 < nearTextures.Cascades.size() ? nearTextures.Cascades[k + 1] : gi.Cascades.back();
				makeSet(gi.NearTrace, traceSet(nearTextures.Cascades[k], &parent, sizeof(RenderData::GINearProbePassParameters)), "GI/CascadeRaysNear.comp", true);
				makeSet(gi.NearTracedWeights, weightsSet(nearTextures.Cascades[k], parent, sizeof(RenderData::GINearProbePassParameters)), "GI/ProbeWeightsNearRays.comp",
					true);
			}
			makeSet(gi.NearTracedOrigins, originSet(nearTextures.Cascades.front(), sizeof(RenderData::GINearProbePassParameters)), "GI/ProbeOriginRaysNear.comp", true);
			makeSet(gi.NearTracedReduce, reduceSet(nearTextures.Cascades.front(), { nearTextures.Field, nearTextures.Depth, nearTextures.Irradiance,
				nearTextures.History, nearTextures.Unused, nearTextures.FieldMean, nearTextures.IrradianceMean }, sizeof(RenderData::GINearProbePassParameters)),
				"GI/FieldReduceNearRays.comp", false);
		}
		return created;
	}

	bool SceneRenderer::RecordGlobalIlluminationLight(nvrhi::ICommandList* commandList)
	{
		ST_PROFILE_FUNCTION();
		GlobalIlluminationResources& gi = *m_GI;
		const GlobalIlluminationLayout& layout = gi.Layout;
		const uint32_t levels = static_cast<uint32_t>(gi.Levels.size());
		const uint32_t cascades = static_cast<uint32_t>(gi.Cascades.size());
		nvrhi::ITexture* black = Renderer::GetBlack3DTexture();
		nvrhi::ITexture* zeroUint = Renderer::GetZero3DUintTexture();
		nvrhi::ITexture* environment = GetEnvironmentCube() ? GetEnvironmentCube() : Renderer::GetBlackCubeTexture();

		// The binding sets, made again when the environment cube changes (the textures live as long as the resources).
		if (!gi.LightBound || gi.BoundEnvironment != environment)
		{
			// What every light pass reads: the frame's and the GI's constants, the push constants, the sky, the levels' material
			// and normal (and, for the march, radiance).
			// The near cascades' passes push GINearProbePassParameters, the field's GIProbePassParameters.
			const auto common = [&](bool radiance, uint32_t pushBytes = sizeof(RenderData::GIProbePassParameters))
			{
				nvrhi::BindingSetDesc desc;
				desc.bindings = {
					nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer),
					nvrhi::BindingSetItem::ConstantBuffer(1, gi.ConstantBuffer),
					nvrhi::BindingSetItem::PushConstants(2, pushBytes),
					nvrhi::BindingSetItem::Texture_SRV(6, environment),
					nvrhi::BindingSetItem::Sampler(8, m_LinearClampSampler),
					nvrhi::BindingSetItem::Sampler(12, gi.RepeatSampler)
				};
				const auto add3D = [&](uint32_t slot, nvrhi::ITexture* texture)
				{
					desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(slot, texture ? texture : black, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
						nvrhi::TextureDimension::Texture3D));
				};
				for (uint32_t level = 0; level < RenderData::c_GIMaxVoxelLevels; level++)
				{
					const bool present = level < levels;
					add3D(41 + level, present ? gi.Levels[level].Material.Get() : nullptr);
					add3D(45 + level, present ? gi.Levels[level].Normal.Get() : nullptr);
					if (radiance)
						add3D(49 + level, present ? gi.Levels[level].Radiance.Get() : nullptr);
					// The marches' cell variants (Include/GIMarch.slang's ST_GI_CELL_MARCH) read the levels' cells.
					// A level the layout lacks binds the unsigned placeholder: the cells are declared Texture3D<uint4>, and a view's numeric
					// type must match the shader's.
					if (radiance && gi.Layout.Cells)
						desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(67 + level, present ? gi.Levels[level].Cells.Get() : zeroUint,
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
			bool created = true;
			// A pass's layout and pipeline come with its first set (every set of a pass holds the same items).
			const auto makeSet = [&](GlobalIlluminationResources::Pass& pass, const nvrhi::BindingSetDesc& desc, const char* shader)
			{
				if (!pass.Layout)
				{
					pass.Layout = GetLayoutFor(desc);
					pass.Pipeline = pass.Layout ? CreateComputePipeline(shader, pass.Layout) : nullptr;
				}
				nvrhi::BindingSetHandle set = pass.Pipeline ? m_Device->createBindingSet(desc, pass.Layout) : nullptr;
				created = created && set;
				pass.Sets.push_back(set);
			};
			for (GlobalIlluminationResources::Pass* pass : gi.GetLightPasses())
				pass->Sets.clear();
			for (GlobalIlluminationResources::Pass* pass : gi.GetRayPasses())
				pass->Sets.clear();
			gi.RaysBound = false;
			for (uint32_t level = 0; level < levels; level++)
			{
				nvrhi::BindingSetDesc desc = common(false);
				add3D(desc, 53, gi.Levels[level].Emission);
				// Re-injection reads the field the frame before left through Include/GIField.slang: its constants (b3), its faces
				// (that frame's alone, not the history's), cascade 0's validity, its probes' depth moments and voxel levels 0-2 for the
				// gather's visibility.
				desc.bindings.push_back(nvrhi::BindingSetItem::ConstantBuffer(3, gi.PreviousFieldBuffer));
				add3D(desc, 35, gi.FrameField);
				add3D(desc, 37, gi.Cascades.front().Validity);
				for (uint32_t fieldLevel = 0; fieldLevel < 3; fieldLevel++)
					add3D(desc, 38 + fieldLevel, fieldLevel < levels ? gi.Levels[fieldLevel].Material.Get() : nullptr);
				add3D(desc, 54, gi.FieldDepth);
				addUAV(desc, 0, gi.Levels[level].Radiance);
				desc.bindings.push_back(nvrhi::BindingSetItem::RawBuffer_UAV(7, gi.Counters));
				makeSet(gi.Inject, desc, "GI/VoxelInject.comp");
			}
			for (uint32_t level = 1; level < levels; level++)
			{
				nvrhi::BindingSetDesc desc = common(false);
				add3D(desc, 49, gi.Levels[level - 1].Radiance);
				addUAV(desc, 0, gi.Levels[level].Radiance);
				makeSet(gi.Downsample, desc, "GI/VoxelDownsample.comp");
			}
			for (uint32_t k = 0; k < cascades; k++)
			{
				const GlobalIlluminationResources::Cascade& cascade = gi.Cascades[k];
				nvrhi::BindingSetDesc validity = common(false);
				addUAV(validity, 0, cascade.Validity);
				validity.bindings.push_back(nvrhi::BindingSetItem::RawBuffer_UAV(7, gi.Counters));
				makeSet(gi.Validity, validity, "GI/ProbeValidity.comp");
				const bool top = k + 1 == cascades;
				if (!top)
				{
					nvrhi::BindingSetDesc weights = common(false);
					add3D(weights, 56, cascade.Validity);
					add3D(weights, 57, gi.Cascades[k + 1].Validity);
					addUAV(weights, 0, cascade.WeightsA);
					addUAV(weights, 1, cascade.WeightsB);
					makeSet(gi.Weights, weights, "GI/ProbeWeights.comp");
				}
				if (k == 0)
					continue; // FieldReduce marches cascade 0
				nvrhi::BindingSetDesc march = common(true);
				add3D(march, 57, cascade.Validity);
				add3D(march, 58, top ? nullptr : cascade.WeightsA.Get());
				add3D(march, 59, top ? nullptr : cascade.WeightsB.Get());
				add3D(march, 60, top ? nullptr : gi.Cascades[k + 1].Atlas.Get());
				addUAV(march, 0, cascade.Atlas);
				makeSet(gi.March, march, gi.Layout.Cells ? "GI/CascadeMarchCells.comp" : "GI/CascadeMarch.comp");
			}
			nvrhi::BindingSetDesc reduce = common(true);
			const bool single = cascades == 1;
			add3D(reduce, 57, gi.Cascades.front().Validity);
			add3D(reduce, 58, single ? nullptr : gi.Cascades.front().WeightsA.Get());
			add3D(reduce, 59, single ? nullptr : gi.Cascades.front().WeightsB.Get());
			add3D(reduce, 60, single ? nullptr : gi.Cascades[1].Atlas.Get());
			addUAV(reduce, 0, gi.Field);
			addUAV(reduce, 1, gi.FieldDepth);
			addUAV(reduce, 2, gi.FieldIrradiance);
			addUAV(reduce, 3, gi.FieldHistory);
			addUAV(reduce, 4, gi.FrameField);
			addUAV(reduce, 5, gi.FieldMean);
			addUAV(reduce, 6, gi.FieldIrradianceMean);
			addUAV(reduce, 7, gi.FieldBound);
			reduce.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(61, gi.HistoryRegions));
			makeSet(gi.Reduce, reduce, gi.Layout.Cells ? "GI/FieldReduceCells.comp" : "GI/FieldReduce.comp");
			// The near cascades' sets, in their own passes (near cascade k's validity and weights set k, its march's k - 1, the
			// finest's reduce 0): each one's parents are the next near cascade's probes, the last's the top cascade's.
			const GlobalIlluminationResources::NearProbeTextures& nearTextures = gi.Near;
			constexpr uint32_t c_NearPushBytes = sizeof(RenderData::GINearProbePassParameters);
			if (nearTextures.Field && cascades > 1 && nearTextures.Cascades.size() + 1 == cascades)
			{
				const size_t nearCount = nearTextures.Cascades.size();
				for (size_t k = 0; k < nearCount; k++)
				{
					const GlobalIlluminationResources::Cascade& cascade = nearTextures.Cascades[k];
					const GlobalIlluminationResources::Cascade& parent = k + 1 < nearCount ? nearTextures.Cascades[k + 1] : gi.Cascades.back();
					nvrhi::BindingSetDesc nearValidity = common(false, c_NearPushBytes);
					addUAV(nearValidity, 0, cascade.Validity);
					nearValidity.bindings.push_back(nvrhi::BindingSetItem::RawBuffer_UAV(7, gi.Counters));
					makeSet(gi.NearValidity, nearValidity, "GI/ProbeValidityNear.comp");
					nvrhi::BindingSetDesc nearWeights = common(false, c_NearPushBytes);
					add3D(nearWeights, 56, cascade.Validity);
					add3D(nearWeights, 57, parent.Validity);
					addUAV(nearWeights, 0, cascade.WeightsA);
					addUAV(nearWeights, 1, cascade.WeightsB);
					makeSet(gi.NearWeights, nearWeights, "GI/ProbeWeightsNear.comp");
					if (k == 0)
						continue; // The finest near cascade's rays go straight into its field (the reduce below)
					nvrhi::BindingSetDesc march = common(true, c_NearPushBytes);
					add3D(march, 57, cascade.Validity);
					add3D(march, 58, cascade.WeightsA);
					add3D(march, 59, cascade.WeightsB);
					add3D(march, 60, parent.Atlas);
					addUAV(march, 0, cascade.Atlas);
					makeSet(gi.NearMarch, march, gi.Layout.Cells ? "GI/CascadeMarchNearCells.comp" : "GI/CascadeMarchNear.comp");
				}
				const GlobalIlluminationResources::Cascade& finest = nearTextures.Cascades.front();
				nvrhi::BindingSetDesc nearReduce = common(true, c_NearPushBytes);
				add3D(nearReduce, 57, finest.Validity);
				add3D(nearReduce, 58, finest.WeightsA);
				add3D(nearReduce, 59, finest.WeightsB);
				// The finest near cascade's parents: the next near cascade, or the top cascade where it is the only one. No layout has one
				// near cascade today (Ultra has the field's count less one, three: GlobalIlluminationLayout.cpp), so the second form runs in
				// no test; it is the last near cascade's own binding (CascadeMarchNear below), which Ultra's tests run.
				add3D(nearReduce, 60, nearCount > 1 ? nearTextures.Cascades[1].Atlas.Get() : gi.Cascades.back().Atlas.Get());
				addUAV(nearReduce, 0, nearTextures.Field);
				addUAV(nearReduce, 1, nearTextures.Depth);
				addUAV(nearReduce, 2, nearTextures.Irradiance);
				addUAV(nearReduce, 3, nearTextures.History);
				addUAV(nearReduce, 4, nearTextures.Unused);
				addUAV(nearReduce, 5, nearTextures.FieldMean);
				addUAV(nearReduce, 6, nearTextures.IrradianceMean);
				nearReduce.bindings.push_back(nvrhi::BindingSetItem::StructuredBuffer_SRV(61, gi.HistoryRegions));
				makeSet(gi.NearReduce, nearReduce, gi.Layout.Cells ? "GI/FieldReduceNearCells.comp" : "GI/FieldReduceNear.comp");
			}
			gi.LightBound = created;
			gi.BoundEnvironment = environment;
			if (!created)
			{
				m_Errors.Report("failed to create global illumination's light pipelines or bindings; its views show today's light");
				return false;
			}
		}

		// The rays against the scene's triangles, or the march through the voxels.
		BindGlobalIlluminationRays();
		const bool rays = gi.PlannedRays && gi.RaysBound && m_RayTracingFrame && IsRaySceneReady();
		gi.RayFrame = rays;
		m_Stats.GlobalIlluminationRays = rays;

		// Fewer frames in the histories, more rays in each.
		const uint32_t boost = rays ? GlobalIllumination::GetRayBoost(gi.Constants.HistoryLimits.x) : 1u;
		m_Stats.GIRayBoost = boost;
		const auto parameters = [&](uint32_t k)
		{
			RenderData::GIProbePassParameters pass = {};
			const ProbeCascadeLayout& cascade = layout.Cascades[k];
			const bool top = k + 1 == cascades;
			pass.Grid = glm::uvec4(cascade.Grid, k);
			if (!top)
				pass.ParentGrid = glm::uvec4(layout.Cascades[k + 1].Grid, layout.Cascades[k + 1].DirectionsPerAxis);
			pass.Interval = glm::vec4(cascade.Spacing, rays ? cascade.RayStart : cascade.IntervalStart,
				top ? -1.0f : (rays ? cascade.RayEnd : cascade.IntervalEnd) + cascade.Overlap, cascade.LeadIn);
			pass.DirectionsPerAxis = cascade.DirectionsPerAxis;
			pass.MinimumLevel = cascade.MinimumLevel;
			pass.SubRays = GlobalIllumination::GetSubRays(cascade.SubRays, k, boost);
			return pass;
		};
		// constants: GIProbePassParameters, or GINearProbePassParameters for the near cascades' passes.
		const auto dispatch = [&](const GlobalIlluminationResources::Pass& pass, size_t set, const auto& constants, uint32_t x, uint32_t y, uint32_t z)
		{
			nvrhi::ComputeState state;
			state.pipeline = pass.Pipeline;
			if (pass.Traces)
				state.bindings = { m_SceneBindingSet, Renderer::GetBindlessTextures().GetTable(), m_RayTracingScene->GetBindingSet(), pass.Sets[set] };
			else
				state.bindings = { pass.Sets[set] };
			commandList->setComputeState(state);
			commandList->setPushConstants(&constants, sizeof(constants));
			commandList->dispatch(x, y, z);
		};
		// A cascade's rays, a texel a group's thread.
		const auto dispatchRays = [&](const GlobalIlluminationResources::Pass& pass, size_t set, const ProbeCascadeLayout& cascade, const auto& constants)
		{
			const uint32_t a = cascade.DirectionsPerAxis;
			dispatch(pass, set, constants, DivideUp(cascade.Grid.x * a, c_MarchGroupSize), DivideUp(cascade.Grid.y * a, c_MarchGroupSize), cascade.Grid.z);
		};

		// Injection: every voxel of every level. Rays light what they hit themselves and leave it out, but where the voxels are shown.
		const glm::uvec3 dimensions = layout.Levels.front().Dimensions;
		const uint32_t litLevels = rays && !gi.VoxelsShown ? 0 : levels;
		for (uint32_t level = 0; level < litLevels; level++)
		{
			RenderData::GIProbePassParameters inject = {};
			inject.Level = level;
			dispatch(gi.Inject, level, inject, DivideUp(dimensions.x, c_LightGroupSize), DivideUp(dimensions.y, c_LightGroupSize), DivideUp(dimensions.z, c_LightGroupSize));
		}
		// The coarser levels take the finer levels' light where those hold the scene, finest first.
		for (uint32_t level = 1; level < litLevels; level++)
		{
			RenderData::GIProbePassParameters downsample = {};
			downsample.Level = level;
			dispatch(gi.Downsample, level - 1, downsample, DivideUp(dimensions.x, c_LightGroupSize), DivideUp(dimensions.y, c_LightGroupSize),
				DivideUp(dimensions.z, c_LightGroupSize));
		}
		if (rays && gi.PreviousValidity)
			commandList->copyTexture(gi.PreviousValidity, nvrhi::TextureSlice(), gi.Cascades.front().Validity, nvrhi::TextureSlice());
		// The probes' validity, where the finest's rays start, then their parents' weights (which read the next cascade's validity).
		for (uint32_t k = 0; k < cascades; k++)
		{
			const glm::uvec3 grid = layout.Cascades[k].Grid;
			dispatch(gi.Validity, k, parameters(k), DivideUp(grid.x, c_LightGroupSize), DivideUp(grid.y, c_LightGroupSize), DivideUp(grid.z, c_LightGroupSize));
		}
		if (rays)
		{
			const glm::uvec3 grid = layout.Cascades.front().Grid;
			dispatch(gi.TracedOrigins, 0, parameters(0), DivideUp(grid.x, c_LightGroupSize), DivideUp(grid.y, c_LightGroupSize), DivideUp(grid.z, c_LightGroupSize));
		}
		for (uint32_t k = 0; k + 1 < cascades; k++)
		{
			const glm::uvec3 grid = layout.Cascades[k].Grid;
			dispatch(rays ? gi.TracedWeights : gi.Weights, k, parameters(k), DivideUp(grid.x, c_LightGroupSize), DivideUp(grid.y, c_LightGroupSize),
				DivideUp(grid.z, c_LightGroupSize));
		}
		// The rays, top down: each cascade merges the one above it; cascade 0's go straight into the field, a group per probe.
		for (uint32_t k = cascades; rays && k-- > 0;)
		{
			dispatchRays(gi.Trace, k, layout.Cascades[k], parameters(k));
		}
		for (uint32_t k = cascades; !rays && k-- > 1;)
			dispatchRays(gi.March, k - 1, layout.Cascades[k], parameters(k));
		const glm::uvec3 grid = layout.Cascades.front().Grid;
		dispatch(rays ? gi.TracedReduce : gi.Reduce, 0, parameters(0), grid.x, grid.y, grid.z);
		// The next frame may read this field (re-injection), but where it holds both tracers' light: its history goes on from the
		// other's, for the frame was planned for that.
		gi.FieldRender = rays == gi.PlannedRays ? m_RenderCount + 1 : 0;
		// The near cascades (after the field's, whose top cascade the last near one continues into): their validity, their weights
		// over their parents, their rays top down, and the finest's into its own field. Their rays' hits take the bounces from this
		// frame's field, one bounce ahead of the field's own, at the places of the frame before: the slab of probes a scroll brought in
		// since lies past where the field's weight ends (ST_GI_FIELD's fade), so none of its light comes from the wrong side.
		const std::vector<ProbeCascadeLayout>& nearCascades = layout.NearProbes.Cascades;
		if (gi.NearFrame && gi.NearReduce.Sets.size() == 1)
		{
			const uint32_t nearCount = static_cast<uint32_t>(nearCascades.size());
			const auto nearParameters = [&](uint32_t k)
			{
				RenderData::GINearProbePassParameters nearPass = {};
				RenderData::GIProbePassParameters& pass = nearPass.Pass;
				const ProbeCascadeLayout& cascade = nearCascades[k];
				const bool last = k + 1 == nearCount;
				const ProbeCascadeLayout& parent = last ? layout.Cascades.back() : nearCascades[k + 1];
				pass.Grid = glm::uvec4(cascade.Grid, k);
				pass.ParentGrid = glm::uvec4(parent.Grid, parent.DirectionsPerAxis);
				pass.Interval = glm::vec4(cascade.Spacing, rays ? cascade.RayStart : cascade.IntervalStart,
					(rays ? cascade.RayEnd : cascade.IntervalEnd) + cascade.Overlap, cascade.LeadIn);
				pass.DirectionsPerAxis = cascade.DirectionsPerAxis;
				pass.MinimumLevel = cascade.MinimumLevel;
				pass.SubRays = GlobalIllumination::GetSubRays(cascade.SubRays, k, boost);
				nearPass.Near = glm::uvec4(last ? 1u : 0u, 0u, 0u, 0u);
				return nearPass;
			};
			for (uint32_t k = 0; k < nearCount; k++)
			{
				const glm::uvec3 nearGrid = nearCascades[k].Grid;
				dispatch(gi.NearValidity, k, nearParameters(k), DivideUp(nearGrid.x, c_LightGroupSize), DivideUp(nearGrid.y, c_LightGroupSize),
					DivideUp(nearGrid.z, c_LightGroupSize));
			}
			if (rays)
			{
				const glm::uvec3 finestGrid = nearCascades.front().Grid;
				dispatch(gi.NearTracedOrigins, 0, nearParameters(0), DivideUp(finestGrid.x, c_LightGroupSize), DivideUp(finestGrid.y, c_LightGroupSize),
					DivideUp(finestGrid.z, c_LightGroupSize));
			}
			for (uint32_t k = 0; k < nearCount; k++)
			{
				const glm::uvec3 nearGrid = nearCascades[k].Grid;
				dispatch(rays ? gi.NearTracedWeights : gi.NearWeights, k, nearParameters(k), DivideUp(nearGrid.x, c_LightGroupSize), DivideUp(nearGrid.y, c_LightGroupSize),
					DivideUp(nearGrid.z, c_LightGroupSize));
			}
			for (uint32_t k = nearCount; rays && k-- > 0;)
				dispatchRays(gi.NearTrace, k, nearCascades[k], nearParameters(k));
			for (uint32_t k = nearCount; !rays && k-- > 1;)
				dispatchRays(gi.NearMarch, k - 1, nearCascades[k], nearParameters(k));
			const glm::uvec3 nearGrid = nearCascades.front().Grid;
			dispatch(rays ? gi.NearTracedReduce : gi.NearReduce, 0, nearParameters(0), nearGrid.x, nearGrid.y, nearGrid.z);
			gi.NearRender = m_RenderCount + 1;
		}

		// The counters into the next free readback (a copy still under way leaves the frame unread).
		GlobalIlluminationResources::CounterReadback& readback = gi.Readbacks[gi.ReadbackIndex];
		if (!readback.Readback->IsPending() || readback.Readback->IsReady())
		{
			readback.Readback->Record(commandList, gi.Counters, 0, c_CounterWords * sizeof(uint32_t));
			readback.Render = m_RenderCount + 1;
			gi.ReadbackRecorded = true;
		}
		return true;
	}

	void SceneRenderer::SubmitGlobalIlluminationReadback()
	{
		if (!m_GI || !m_GI->ReadbackRecorded)
			return;
		m_GI->Readbacks[m_GI->ReadbackIndex].Readback->Submit();
		m_GI->ReadbackIndex = (m_GI->ReadbackIndex + 1) % static_cast<uint32_t>(m_GI->Readbacks.size());
		m_GI->ReadbackRecorded = false;
	}

	void SceneRenderer::ResolveGlobalIlluminationCounters(bool wait)
	{
		if (!m_GI)
			return;
		GlobalIlluminationResources::CounterReadback* newest = nullptr;
		for (GlobalIlluminationResources::CounterReadback& entry : m_GI->Readbacks)
		{
			if (!entry.Readback->IsPending() || (m_GPUStats.HasGICounters && entry.Render <= m_GPUStats.GICountersRender))
				continue;
			if (wait)
				entry.Readback->Wait();
			if (entry.Readback->IsReady() && (!newest || entry.Render > newest->Render))
				newest = &entry;
		}
		uint32_t counters[c_CounterWords] = {};
		if (!newest || !newest->Readback->Read(counters, sizeof(counters)))
			return;
		m_GPUStats.HasGICounters = true;
		m_GPUStats.GICountersRender = newest->Render;
		m_GPUStats.GITiles = counters[0];
		m_GPUStats.GITileOverflow = counters[1];
		const glm::uvec3 grid = m_GI->Layout.Cascades.front().Grid;
		const uint32_t probes = grid.x * grid.y * grid.z;
		m_GPUStats.GIDeadProbes = std::min(counters[2], probes);
		m_GPUStats.GILiveProbes = probes - m_GPUStats.GIDeadProbes;
		m_GPUStats.GISurfaceVoxels = counters[4];
	}

	bool SceneRenderer::DrawVoxelView(nvrhi::ICommandList* commandList, const SceneRenderOptions& options, const nvrhi::Viewport& viewport)
	{
		if (!m_GI)
			return false;
		GlobalIlluminationResources& gi = *m_GI;
		if (!gi.ViewPipeline)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Pixel;
			layout.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(0), nvrhi::BindingLayoutItem::VolatileConstantBuffer(1),
				nvrhi::BindingLayoutItem::PushConstants(2, sizeof(RenderData::VoxelViewParameters)), nvrhi::BindingLayoutItem::Sampler(0) };
			// Per level: the material at t0-3, the normal at t4-7, the radiance at t8-11.
			for (uint32_t slot = 0; slot < 3 * RenderData::c_GIMaxVoxelLevels; slot++)
				layout.bindings.push_back(nvrhi::BindingLayoutItem::Texture_SRV(slot));
			gi.ViewLayout = Renderer::GetPipelines().GetBindingLayout(layout);
			nvrhi::IShader* pixelShader = Renderer::GetShaderLibrary().Get("GI/VoxelView.frag");
			ST_CORE_VERIFY(pixelShader, "SceneRenderer: the voxels view's shader is missing");
			if (gi.ViewLayout)
			{
				// Replaces the image without blending or depth.
				nvrhi::GraphicsPipelineDesc desc;
				desc.primType = nvrhi::PrimitiveType::TriangleList;
				desc.VS = m_FullscreenVertexShader;
				desc.PS = pixelShader;
				desc.bindingLayouts = { gi.ViewLayout };
				desc.renderState.rasterState.setCullNone();
				desc.renderState.depthStencilState.setDepthTestEnable(false).setDepthWriteEnable(false);
				gi.ViewPipeline = Renderer::GetPipelines().GetGraphicsPipeline(desc, m_OutputFramebuffer->getFramebufferInfo());
			}
		}
		if (gi.ViewPipeline && !gi.ViewSet)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = { nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer), nvrhi::BindingSetItem::ConstantBuffer(1, gi.ConstantBuffer),
				nvrhi::BindingSetItem::PushConstants(2, sizeof(RenderData::VoxelViewParameters)), nvrhi::BindingSetItem::Sampler(0, gi.RepeatSampler) };
			for (uint32_t level = 0; level < RenderData::c_GIMaxVoxelLevels; level++)
			{
				const bool present = level < gi.Levels.size();
				desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(level, present ? gi.Levels[level].Material.Get() : Renderer::GetBlack3DTexture(),
					nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D));
				desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(RenderData::c_GIMaxVoxelLevels + level,
					present ? gi.Levels[level].Normal.Get() : Renderer::GetBlack3DTexture(), nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
					nvrhi::TextureDimension::Texture3D));
				desc.bindings.push_back(nvrhi::BindingSetItem::Texture_SRV(2 * RenderData::c_GIMaxVoxelLevels + level,
					present ? gi.Levels[level].Radiance.Get() : Renderer::GetBlack3DTexture(), nvrhi::Format::UNKNOWN, nvrhi::AllSubresources,
					nvrhi::TextureDimension::Texture3D));
			}
			gi.ViewSet = m_Device->createBindingSet(desc, gi.ViewLayout);
		}
		if (!gi.ViewPipeline || !gi.ViewSet)
		{
			m_Errors.Report("failed to create the voxels view's pipeline or bindings");
			return false;
		}
		nvrhi::GraphicsState state;
		state.pipeline = gi.ViewPipeline;
		state.framebuffer = m_OutputFramebuffer;
		state.viewport.addViewportAndScissorRect(viewport);
		state.bindings = { gi.ViewSet };
		commandList->setGraphicsState(state);
		const RenderData::VoxelViewParameters parameters = { PackDisplayColor(options.LightingColors.TwoSided), PackDisplayColor(options.LightingColors.Background), 0, 0 };
		commandList->setPushConstants(&parameters, sizeof(parameters));
		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		return true;
	}

	bool SceneRenderer::ReadGlobalIlluminationVoxels(uint32_t level, GlobalIlluminationTexture which, std::vector<uint8_t>& outTexels) const
	{
		outTexels.clear();
		if (!m_GI || level >= m_GI->Levels.size() || (which == GlobalIlluminationTexture::Cells && !m_GI->Layout.Cells))
			return false;
		const GlobalIlluminationResources::Level& textures = m_GI->Levels[level];
		nvrhi::ITexture* texture = which == GlobalIlluminationTexture::Material ? textures.Material.Get()
			: which == GlobalIlluminationTexture::Emission ? textures.Emission.Get()
			: which == GlobalIlluminationTexture::Normal ? textures.Normal.Get()
			: which == GlobalIlluminationTexture::Radiance ? textures.Radiance.Get() : textures.Cells.Get();
		return ReadTexture3D(m_Device, texture, outTexels);
	}

	bool SceneRenderer::ReadGlobalIlluminationValidity(uint32_t cascade, std::vector<uint8_t>& outTexels) const
	{
		outTexels.clear();
		if (!m_GI || cascade >= m_GI->Cascades.size())
			return false;
		return ReadTexture3D(m_Device, m_GI->Cascades[cascade].Validity, outTexels);
	}

	bool SceneRenderer::ReadGlobalIlluminationField(std::vector<uint8_t>& outTexels) const
	{
		outTexels.clear();
		return m_GI && ReadFieldTexture(m_Device, m_GI->Field, glm::uvec2(3, 2), m_GI->Layout.Cascades.front().Grid, m_GI->Constants.FieldTexel, outTexels);
	}

	bool SceneRenderer::ReadGlobalIlluminationFieldIrradiance(std::vector<uint8_t>& outTexels) const
	{
		outTexels.clear();
		return m_GI && ReadFieldTexture(m_Device, m_GI->FieldIrradiance, glm::uvec2(3, 3), m_GI->Layout.Cascades.front().Grid, m_GI->Constants.FieldTexel,
			outTexels);
	}

	bool SceneRenderer::ReadGlobalIlluminationFieldDepth(std::vector<uint8_t>& outTexels) const
	{
		outTexels.clear();
		return m_GI && ReadFieldTexture(m_Device, m_GI->FieldDepth, glm::uvec2(RenderData::c_GIFieldDepthTexels), m_GI->Layout.Cascades.front().Grid,
			m_GI->Constants.FieldTexel, outTexels);
	}

	bool SceneRenderer::DrawProbeView(nvrhi::ICommandList* commandList, const nvrhi::Viewport& viewport)
	{
		if (!m_GI)
			return false;
		GlobalIlluminationResources& gi = *m_GI;
		if (!gi.ProbeViewPipeline)
		{
			nvrhi::BindingLayoutDesc layout;
			layout.visibility = nvrhi::ShaderType::Pixel;
			layout.bindings = { nvrhi::BindingLayoutItem::VolatileConstantBuffer(0), nvrhi::BindingLayoutItem::VolatileConstantBuffer(3),
				nvrhi::BindingLayoutItem::Texture_SRV(35),
				nvrhi::BindingLayoutItem::Texture_SRV(37), nvrhi::BindingLayoutItem::Texture_SRV(41) };
			gi.ProbeViewLayout = Renderer::GetPipelines().GetBindingLayout(layout);
			nvrhi::IShader* pixelShader = Renderer::GetShaderLibrary().Get("GI/ProbeView.frag");
			ST_CORE_VERIFY(pixelShader, "SceneRenderer: the probes view's shader is missing");
			if (gi.ProbeViewLayout)
			{
				// Over the lit image without blending or depth: pixels without a probe in front of the scene are discarded.
				nvrhi::GraphicsPipelineDesc desc;
				desc.primType = nvrhi::PrimitiveType::TriangleList;
				desc.VS = m_FullscreenVertexShader;
				desc.PS = pixelShader;
				desc.bindingLayouts = { gi.ProbeViewLayout };
				desc.renderState.rasterState.setCullNone();
				desc.renderState.depthStencilState.setDepthTestEnable(false).setDepthWriteEnable(false);
				gi.ProbeViewPipeline = Renderer::GetPipelines().GetGraphicsPipeline(desc, m_OutputFramebuffer->getFramebufferInfo());
			}
		}
		if (gi.ProbeViewPipeline && !gi.ProbeViewSet)
		{
			nvrhi::BindingSetDesc desc;
			desc.bindings = { nvrhi::BindingSetItem::ConstantBuffer(0, m_FrameConstantBuffer), nvrhi::BindingSetItem::ConstantBuffer(3, m_GIFieldConstantBuffer),
				nvrhi::BindingSetItem::Texture_SRV(35, gi.Field, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(37, gi.Cascades.front().Validity, nvrhi::Format::UNKNOWN, nvrhi::AllSubresources, nvrhi::TextureDimension::Texture3D),
				nvrhi::BindingSetItem::Texture_SRV(41, m_DepthTexture) };
			gi.ProbeViewSet = m_Device->createBindingSet(desc, gi.ProbeViewLayout);
		}
		if (!gi.ProbeViewPipeline || !gi.ProbeViewSet)
		{
			m_Errors.Report("failed to create the probes view's pipeline or bindings");
			return false;
		}
		nvrhi::GraphicsState state;
		state.pipeline = gi.ProbeViewPipeline;
		state.framebuffer = m_OutputFramebuffer;
		state.viewport.addViewportAndScissorRect(viewport);
		state.bindings = { gi.ProbeViewSet };
		commandList->setGraphicsState(state);
		commandList->draw(nvrhi::DrawArguments().setVertexCount(3));
		return true;
	}

}
