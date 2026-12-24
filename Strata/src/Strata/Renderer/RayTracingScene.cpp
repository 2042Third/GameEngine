#include "stpch.h"
#include "Strata/Renderer/RayTracingScene.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Log.h"
#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/AssetResolveCache.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/MaterialData.h"
#include "Strata/Renderer/MeshAccelerationStructures.h"
#include "Strata/Renderer/ProxyVisibility.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/ShaderLibrary.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureStreamer.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Strata
{

	namespace
	{

		// Slots a frame looks up again when nothing changed, which keeps their assets and structures in use: all of them within
		// c_SlotCycleFrames. Each costs a look into the asset manager per texture, so small scenes take their time too.
		constexpr uint32_t c_MinSlotsPerFrame = 4;
		constexpr uint32_t c_SlotCycleFrames = 64;
		constexpr uint32_t c_LightGridWords = RenderData::c_RayLightLevels * RenderData::c_RayLightGridCells * RenderData::c_RayLightCellLights;
		constexpr uint32_t c_InstanceGroupSize = 64;                   // RayTracing/BuildInstances.comp's numthreads
		constexpr uint32_t c_LightGridGroupSize = 4;                   // RayTracing/BuildLightGrid.comp's, each way
		constexpr uint32_t c_InstanceNumbers = 1u << 24;               // What an instance's own number can name
		constexpr auto c_TopLevelFlags = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;

		// The fewest texture coordinate units per unit of the mesh along any of its surfaces: those show their texels largest.
		// Meshes without texture coordinates have none (0): their textures are of one color.
		float GetUVDensity(const Mesh& mesh)
		{
			float density = 0.0f;
			for (const Submesh& submesh : mesh.GetSubmeshes())
			{
				for (glm::length_t axis = 0; axis < 3; axis++)
				{
					const float along = submesh.UVDensity[axis];
					if (along > 0.0f && std::isfinite(along) && (density == 0.0f || along < density))
						density = along;
				}
			}
			return density;
		}

	}

	RayTracingScene::RayTracingScene(nvrhi::IDevice* device, std::string name)
		: m_Device(device), m_Name(std::move(name))
	{
		using Item = nvrhi::BindingLayoutItem;
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = {
			Item::RayTracingAccelStruct(80),
			Item::StructuredBuffer_SRV(81), // Records
			Item::RawBuffer_SRV(82),        // Positions
			Item::RawBuffer_SRV(83),        // Attributes
			Item::RawBuffer_SRV(84),        // Indices
			Item::StructuredBuffer_SRV(85), // Light records
			Item::StructuredBuffer_SRV(86), // Light grid
			Item::ConstantBuffer(4)
		};
		m_Layout = m_Device->createBindingLayout(layout);

		const auto createPipeline = [this](const char* shader, nvrhi::IBindingLayout* bindingLayout)
		{
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get(shader);
			ST_CORE_VERIFY(desc.CS, "RayTracingScene: shader {} is missing", shader);
			desc.bindingLayouts = { bindingLayout };
			return m_Device->createComputePipeline(desc);
		};
		nvrhi::BindingLayoutDesc instances;
		instances.visibility = nvrhi::ShaderType::Compute;
		for (uint32_t slot = 0; slot <= 8; slot++)
			instances.bindings.push_back(Item::StructuredBuffer_SRV(slot));
		instances.bindings.push_back(Item::StructuredBuffer_UAV(0));
		instances.bindings.push_back(Item::StructuredBuffer_UAV(1));
		instances.bindings.push_back(Item::PushConstants(0, sizeof(RenderData::RayInstanceParameters)));
		m_InstanceLayout = m_Device->createBindingLayout(instances);
		m_InstancePipeline = createPipeline("RayTracing/BuildInstances.comp", m_InstanceLayout);

		nvrhi::BindingLayoutDesc lights;
		lights.visibility = nvrhi::ShaderType::Compute;
		lights.bindings = { Item::StructuredBuffer_SRV(0), Item::StructuredBuffer_UAV(0), Item::PushConstants(0, sizeof(RenderData::RayLightGridParameters)) };
		m_LightGridLayout = m_Device->createBindingLayout(lights);
		m_LightGridPipeline = createPipeline("RayTracing/BuildLightGrid.comp", m_LightGridLayout);
	}

	RayTracingScene::~RayTracingScene()
	{
		std::vector<nvrhi::ResourceHandle> resources;
		CollectResources(resources);
		if (Renderer::IsInitialized())
			Renderer::ReleaseDeferred(std::move(resources));
	}

	void RayTracingScene::CollectResources(std::vector<nvrhi::ResourceHandle>& resources)
	{
		const auto collect = [&resources](nvrhi::IResource* resource)
		{
			if (resource)
				resources.emplace_back(resource);
		};
		for (nvrhi::IBindingSet* set : { m_BindingSet.Get(), m_InstanceSet.Get(), m_LightGridSet.Get() })
			collect(set);
		for (nvrhi::IBuffer* buffer : { m_RayMeshBuffer.Get(), m_Instances.Get(), m_Records.Get(), m_LightGrid.Get(), m_Constants.Get() })
			collect(buffer);
		collect(m_TopLevel);
	}

	void RayTracingScene::ResetScene()
	{
		m_Usage.Reset();
		m_Ready = false;
		m_Meshes.clear();
		m_UVDensities.clear();
		m_Materials.clear();
		// The buffer's entries are of the scene before: every one is written again.
		m_RayMeshes.clear();
		m_DirtyMeshFirst = 0;
		m_DirtyMeshEnd = ~0u;
		m_LevelsMet = 0;
		m_Stats.Meshes = 0;
		m_Stats.MeshesWaiting = 0;
	}

	int32_t RayTracingScene::GetMeshLevel(uint32_t slot) const
	{
		return slot < m_Meshes.size() && m_Meshes[slot].Met ? static_cast<int32_t>(m_Meshes[slot].MetLevel) : -1;
	}

	RenderData::RayLightGridParameters RayTracingScene::PlaceLightGrid(const glm::dvec3& camera)
	{
		RenderData::RayLightGridParameters place;
		std::array<double, RenderData::c_RayLightLevels> sizes = {};
		double size = RenderData::c_RayLightCellMeters;
		for (double& level : sizes)
		{
			level = size;
			size *= 4.0;
		}
		const glm::dvec3 anchor = glm::floor(camera / sizes.back()) * sizes.back();
		place.Anchor = glm::vec4(glm::vec3(anchor), 0.0f);
		for (uint32_t level = 0; level < RenderData::c_RayLightLevels; level++)
		{
			const glm::dvec3 cell = glm::floor(camera / sizes[level]) - glm::dvec3(RenderData::c_RayLightGridSize / 2u);
			place.Levels[level] = glm::vec4(glm::vec3(cell * sizes[level] - anchor), static_cast<float>(sizes[level]));
		}
		return place;
	}

	bool RayTracingScene::EnsureBuffer(nvrhi::BufferHandle& buffer, uint64_t elements, uint32_t stride, const char* name, bool buildInput, std::string& outError)
	{
		const uint64_t required = std::max<uint64_t>(elements, 1) * stride;
		if (buffer && buffer->getDesc().byteSize >= required)
			return true;
		// A slowly growing scene does not replace them every frame.
		uint64_t capacity = buffer ? buffer->getDesc().byteSize : uint64_t(64) * stride;
		while (capacity < required)
			capacity *= 2;
		nvrhi::BufferDesc desc;
		desc.byteSize = capacity;
		desc.structStride = stride;
		desc.canHaveUAVs = true;
		desc.isAccelStructBuildInput = buildInput;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.debugName = m_Name + "." + name;
		nvrhi::BufferHandle created = m_Device->createBuffer(desc);
		if (!created)
		{
			outError = fmt::format("failed to allocate the {} buffer ({} bytes)", name, capacity);
			return false;
		}
		if (buffer)
			Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(buffer.Get()) });
		buffer = created;
		return true;
	}

	bool RayTracingScene::EnsureBindingSet(nvrhi::BindingSetHandle& set, const nvrhi::BindingSetDesc& desc, nvrhi::IBindingLayout* layout)
	{
		// The set in hand holds what it names: nothing new can stand at a gone resource's address.
		if (set && *set->getDesc() == desc)
			return true;
		nvrhi::BindingSetHandle created = m_Device->createBindingSet(desc, layout);
		if (!created)
			return false;
		if (set)
			Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(set.Get()) });
		set = created;
		return true;
	}

	bool RayTracingScene::EnsureBuffers(const Frame& frame, std::string& outError)
	{
		if (!EnsureBuffer(m_RayMeshBuffer, m_RayMeshes.size(), sizeof(RenderData::RayMesh), "RayMeshes", false, outError)
			|| !EnsureBuffer(m_Instances, frame.Scene->GetProxyCapacity(), sizeof(nvrhi::rt::InstanceDesc), "RayInstances", true, outError)
			|| !EnsureBuffer(m_Records, frame.SceneGPU->GetInstanceCapacity(), sizeof(RenderData::RayRecord), "RayRecords", false, outError)
			|| !EnsureBuffer(m_LightGrid, c_LightGridWords, sizeof(uint32_t), "RayLightGrid", false, outError))
			return false;
		if (!m_Constants)
		{
			nvrhi::BufferDesc desc;
			desc.byteSize = sizeof(RenderData::RaySceneConstants);
			desc.isConstantBuffer = true;
			desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
			desc.keepInitialState = true;
			desc.debugName = m_Name + ".RaySceneConstants";
			m_Constants = m_Device->createBuffer(desc);
			if (!m_Constants)
			{
				outError = "failed to allocate the ray tracing constants";
				return false;
			}
		}
		const size_t wanted = std::max<size_t>(frame.Scene->GetProxyCapacity(), 1);
		if (!m_TopLevel || m_TopLevel->getDesc().topLevelMaxInstances < wanted)
		{
			size_t capacity = m_TopLevel ? m_TopLevel->getDesc().topLevelMaxInstances : 64;
			while (capacity < wanted)
				capacity *= 2;
			nvrhi::rt::AccelStructDesc desc;
			desc.isTopLevel = true;
			desc.topLevelMaxInstances = capacity;
			desc.buildFlags = c_TopLevelFlags;
			desc.debugName = m_Name + ".RayTopLevel";
			nvrhi::rt::AccelStructHandle created = m_Device->createAccelStruct(desc);
			if (!created)
			{
				outError = fmt::format("failed to allocate a top-level acceleration structure of {} instances", capacity);
				return false;
			}
			if (m_TopLevel)
				Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(m_TopLevel.Get()) });
			m_TopLevel = created;
			// The driver is asked once, not by every frame's statistics.
			m_TopLevelBytes = m_Device->getAccelStructMemoryRequirements(m_TopLevel).size;
		}
		return true;
	}

	void RayTracingScene::UpdateMesh(const Frame& frame, const RaySceneSettings& settings, MeshAccelerationStructures& structures, uint32_t slot)
	{
		MeshState& state = m_Meshes[slot];
		const bool wasWaiting = state.Waiting;
		const bool wasMet = state.Met;
		const bool wasReduced = state.Met && state.MetLevel > 0;
		RenderData::RayMesh met;
		state.Waiting = false;
		state.Met = false;

		const AssetHandle handle = frame.Scene->GetMeshHandle(slot);
		if (state.Mesh != handle)
		{
			state = MeshState {};
			state.Mesh = handle;
			m_UVDensities[slot] = 0.0f;
		}
		const float scale = m_Usage.GetMeshScale(slot);
		if (handle.IsValid() && scale > 0.0f)
		{
			m_Stats.MeshesChecked++;
			const Ref<Mesh> mesh = frame.Assets->Resolve<Mesh>(handle, AssetPriority::Low);
			if (!mesh)
			{
				// Unloaded: just asked for, or a mesh nobody knows, which no manager ever loads.
				const AssetState assetState = AssetManager::GetAssetState(handle);
				state.Waiting = assetState == AssetState::Loading || (assetState == AssetState::Unloaded && AssetManager::IsHandleValid(handle));
				state.Geometry = 0;
			}
			else if (!mesh->GetGeometry())
			{
				state.Waiting = true; // Not uploaded yet
				state.Geometry = 0;
			}
			else if (!mesh->IsSkinned())
			{
				const bool replaced = state.Geometry != mesh->GetGeometryHandle();
				if (replaced || state.Scale != scale || m_MeshLevelError != settings.LevelError)
				{
					state.Level = MeshAccelerationStructures::ChooseLevel(*mesh, settings.LevelError / scale);
					state.Scale = scale;
				}
				if (replaced)
				{
					state.Geometry = mesh->GetGeometryHandle();
					state.MetLevel = state.Level;
					m_UVDensities[slot] = GetUVDensity(*mesh);
				}
				uint64_t address = structures.Request(mesh, state.Level);
				if (address != 0)
				{
					state.MetLevel = state.Level;
				}
				else
				{
					const AccelerationStructureState structureState = structures.GetState(mesh, state.Level);
					state.Waiting = structureState == AccelerationStructureState::Waiting || structureState == AccelerationStructureState::Invalid;
					// The level met so far stands in while the new one is built.
					if (state.MetLevel != state.Level)
						address = structures.Request(mesh, state.MetLevel);
				}
				if (address != 0)
				{
					state.Met = true;
					met.AddressLow = static_cast<uint32_t>(address);
					met.AddressHigh = static_cast<uint32_t>(address >> 32);
					met.Geometry = state.Geometry;
					met.Level = state.MetLevel;
				}
			}
		}

		m_Stats.MeshesWaiting += (state.Waiting ? 1u : 0u) - (wasWaiting ? 1u : 0u);
		m_Stats.Meshes += (state.Met ? 1u : 0u) - (wasMet ? 1u : 0u);
		m_LevelsMet += (state.Met && state.MetLevel > 0 ? 1u : 0u) - (wasReduced ? 1u : 0u);
		RenderData::RayMesh& entry = m_RayMeshes[slot];
		if (entry.AddressLow != met.AddressLow || entry.AddressHigh != met.AddressHigh || entry.Geometry != met.Geometry || entry.Level != met.Level)
		{
			entry = met;
			const bool dirty = m_DirtyMeshFirst < m_DirtyMeshEnd;
			m_DirtyMeshFirst = dirty ? std::min(m_DirtyMeshFirst, slot) : slot;
			m_DirtyMeshEnd = dirty ? std::max(m_DirtyMeshEnd, slot + 1) : slot + 1;
		}
	}

	void RayTracingScene::UpdateMeshes(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings)
	{
		MeshAccelerationStructures* structures = Renderer::GetMeshAccelerationStructures();
		const AccelerationStructures* built = Renderer::GetAccelerationStructures();
		const uint32_t slots = std::min(static_cast<uint32_t>(m_Meshes.size()), frame.Scene->GetMeshSlotCapacity());
		m_Stats.MeshesChecked = 0;
		if (structures && built)
		{
			// Structures come and move, meshes load, slots change hands, scales change: every slot is looked up again. Between that, a
			// share of them, which keeps their meshes and structures in use.
			const bool all = m_MeshStructuresVersion != built->GetVersion() || m_MeshTablesVersion != frame.SceneGPU->GetTablesVersion()
				|| m_MeshSlotsVersion != frame.Scene->GetSlotsVersion() || m_MeshUsageVersion != m_Usage.GetMeshVersion() || m_MeshLevelError != settings.LevelError
				|| m_Stats.MeshesWaiting > 0;
			const uint32_t share = all ? slots : std::min(slots, std::max(c_MinSlotsPerFrame, slots / c_SlotCycleFrames + 1));
			for (uint32_t index = 0; index < share; index++)
			{
				if (m_NextMesh >= slots)
					m_NextMesh = 0;
				UpdateMesh(frame, settings, *structures, m_NextMesh++);
			}
			m_MeshStructuresVersion = built->GetVersion();
			m_MeshTablesVersion = frame.SceneGPU->GetTablesVersion();
			m_MeshSlotsVersion = frame.Scene->GetSlotsVersion();
			m_MeshUsageVersion = m_Usage.GetMeshVersion();
			m_MeshLevelError = settings.LevelError;
		}
		m_DirtyMeshEnd = std::min(m_DirtyMeshEnd, static_cast<uint32_t>(m_RayMeshes.size()));
		if (m_DirtyMeshFirst < m_DirtyMeshEnd)
		{
			commandList->writeBuffer(m_RayMeshBuffer, m_RayMeshes.data() + m_DirtyMeshFirst, (m_DirtyMeshEnd - m_DirtyMeshFirst) * sizeof(RenderData::RayMesh),
				m_DirtyMeshFirst * sizeof(RenderData::RayMesh));
			m_DirtyMeshFirst = 0;
			m_DirtyMeshEnd = 0;
		}
	}

	void RayTracingScene::UpdateMaterials(const Frame& frame, const RaySceneSettings& settings, float unitPixels)
	{
		const uint32_t slots = std::min(m_Usage.GetMaterialSlotCount(), frame.Scene->GetMaterialSlotCapacity());
		if (slots > m_Materials.size())
			m_Materials.resize(slots);
		m_Stats.MaterialsChecked = 0;
		if (slots == 0)
			return;
		// The materials whose turn it is, [first, first + share) around the end, and those not loaded with their textures yet.
		const uint32_t share = std::min(slots, std::max(c_MinSlotsPerFrame, slots / c_SlotCycleFrames + 1));
		const uint32_t first = m_NextMaterial < slots ? m_NextMaterial : 0;
		m_NextMaterial = (first + share) % slots;
		for (uint32_t slot = 0; slot < slots; slot++)
		{
			const RaySceneUsage::Material use = m_Usage.GetMaterial(slot);
			if (use.UVPixels <= 0.0f)
				continue;
			MaterialState& state = m_Materials[slot];
			const AssetHandle handle = frame.Scene->GetMaterialHandle(slot);
			if (state.Material != handle)
				state = MaterialState { handle, false };
			if (state.Resolved && (slot + slots - first) % slots >= share)
				continue;
			state.Resolved = true;
			if (!handle.IsValid())
				continue;
			m_Stats.MaterialsChecked++;
			const Ref<Material> material = frame.Assets->Resolve<Material>(handle, AssetPriority::Low);
			if (!material)
			{
				state.Resolved = AssetManager::GetAssetState(handle) == AssetState::Failed;
				continue;
			}
			const MaterialProperties& properties = material->GetProperties();
			const bool box = (frame.SceneGPU->GetMaterialFlags(slot) & RenderData::c_CullMaterialBoxProjected) != 0;
			const float uvPixels = (box ? use.WorldPixels : use.UVPixels) * settings.TextureDetail;
			const std::array<AssetHandle, MaterialGPU::c_TextureMapCount> maps = MaterialGPU::GetTextureMaps(properties);
			for (size_t index = 0; index < maps.size(); index++)
			{
				// A packed map several slots name is one texture.
				if (!maps[index].IsValid() || std::find(maps.begin(), maps.begin() + index, maps[index]) != maps.begin() + index)
					continue;
				const Ref<Texture> texture = frame.Assets->Resolve<Texture>(maps[index], AssetPriority::Low);
				if (!texture)
				{
					state.Resolved = state.Resolved && AssetManager::GetAssetState(maps[index]) == AssetState::Failed;
					continue;
				}
				VisibleTextureUse visible;
				visible.Texture = maps[index];
				visible.Size = std::max(texture->GetWidth(), texture->GetHeight());
				visible.MipCount = texture->GetMipCount();
				// Its rank among the levels to read: behind what the view shows as large.
				visible.PixelSize = std::min(use.WorldPixels, unitPixels) * settings.TextureDetail;
				visible.UVScale = std::max(std::abs(properties.UVTiling.x), std::abs(properties.UVTiling.y));
				visible.UVPixels = uvPixels;
				frame.Textures->push_back(visible);
			}
		}
	}

	bool RayTracingScene::UpdateLights(nvrhi::ICommandList* commandList, const Frame& frame)
	{
		nvrhi::IBuffer* records = frame.SceneGPU->GetLightRecordBuffer();
		const uint32_t count = records ? frame.SceneGPU->GetLightCapacity() : 0u;
		m_Stats.Lights = count;
		if (count == 0)
		{
			m_LightGridBuilt = false;
			return true;
		}
		RenderData::RayLightGridParameters place = PlaceLightGrid(glm::dvec3(frame.Camera->Position));
		place.Counts.x = count;
		const uint64_t version = frame.Scene->GetLights().GetVersion();
		if (m_LightGridBuilt && m_LightGridSceneId == frame.Scene->GetId() && m_LightGridVersion == version && m_LightGridPlace.Counts == place.Counts
			&& m_LightGridPlace.Anchor == place.Anchor && std::equal(std::begin(place.Levels), std::end(place.Levels), std::begin(m_LightGridPlace.Levels)))
			return true;

		nvrhi::BindingSetDesc desc;
		desc.bindings = { nvrhi::BindingSetItem::StructuredBuffer_SRV(0, records), nvrhi::BindingSetItem::StructuredBuffer_UAV(0, m_LightGrid),
			nvrhi::BindingSetItem::PushConstants(0, sizeof(RenderData::RayLightGridParameters)) };
		if (!EnsureBindingSet(m_LightGridSet, desc, m_LightGridLayout))
			return false;
		nvrhi::ComputeState state;
		state.pipeline = m_LightGridPipeline;
		state.bindings = { m_LightGridSet };
		commandList->setComputeState(state);
		commandList->setPushConstants(&place, sizeof(place));
		const glm::uvec3 groups = RenderData::c_RayLightGridSize / c_LightGridGroupSize;
		commandList->dispatch(groups.x, groups.y, groups.z * RenderData::c_RayLightLevels);
		m_LightGridPlace = place;
		m_LightGridVersion = version;
		m_LightGridSceneId = frame.Scene->GetId();
		m_LightGridBuilt = true;
		m_Stats.LightGrids++;
		return true;
	}

	bool RayTracingScene::Update(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings, std::string& outError)
	{
		ST_PROFILE_FUNCTION();
		const RenderScene& scene = *frame.Scene;
		if (m_SceneId != scene.GetId())
		{
			if (m_SceneId != 0 && scene.GetCloneSource() == m_SceneId)
				m_Usage.ContinueAs(scene); // The same slots and proxies: what is met goes on
			else
				ResetScene();
			m_SceneId = scene.GetId();
			m_MeshSlotsVersion = 0; // The slots are looked up again
		}
		const size_t slots = std::max<size_t>(scene.GetMeshSlotCapacity(), 1);
		if (slots < m_Meshes.size())
			ResetScene();
		m_Meshes.resize(slots);
		m_RayMeshes.resize(slots);
		m_UVDensities.resize(slots, 0.0f);

		const TextureStreamingPolicy::ViewScale scale = TextureStreamingPolicy::GetViewScale(*frame.Camera, frame.ViewportHeight);
		RaySceneView view;
		view.Position = glm::dvec3(frame.Camera->Position);
		view.Reach = settings.Reach;
		view.MinAngle = settings.MinAngle;
		view.UnitPixels = scale.UnitPixels;
		view.Near = std::max(scale.Near, 0.01f);
		view.Orthographic = scale.Orthographic;
		m_Usage.Update(scene, view, m_UVDensities);
		m_Stats.ProxiesRead = m_Usage.GetProxiesRead();

		const nvrhi::IBuffer* rayMeshes = m_RayMeshBuffer;
		if (!EnsureBuffers(frame, outError))
			return false;
		if (rayMeshes != m_RayMeshBuffer)
		{
			m_DirtyMeshFirst = 0;
			m_DirtyMeshEnd = static_cast<uint32_t>(m_RayMeshes.size());
		}
		UpdateMeshes(commandList, frame, settings);
		UpdateMaterials(frame, settings, frame.ViewportHeight);
		m_Ready = m_Ready || (m_Stats.MeshesWaiting == 0 && frame.SceneGPU->GetDeferredProxies() == 0);

		// The geometry pool's tables say where the records' triangles are; the GPU-driven path records them later in the frame.
		const Ref<GeometryPool> pool = Renderer::GetGeometryPool();
		if (!pool || !pool->RecordTableUploads(commandList))
		{
			outError = "the geometry pool's tables could not be uploaded (see the previous error)";
			return false;
		}
		const uint32_t proxies = scene.GetProxyCapacity();
		m_Stats.Proxies = proxies;
		if (proxies > 0)
		{
			using Item = nvrhi::BindingSetItem;
			nvrhi::BindingSetDesc desc;
			desc.bindings = {
				Item::StructuredBuffer_SRV(0, frame.SceneGPU->GetProxyBuffer()),
				Item::StructuredBuffer_SRV(1, frame.SceneGPU->GetProxyVisibilityBuffer()),
				Item::StructuredBuffer_SRV(2, frame.SceneGPU->GetInstanceBuffer()),
				Item::StructuredBuffer_SRV(3, frame.SceneGPU->GetMeshTableBuffer()),
				Item::StructuredBuffer_SRV(4, frame.SceneGPU->GetMaterialFlagBuffer()),
				Item::StructuredBuffer_SRV(5, pool->GetEntryBuffer()),
				Item::StructuredBuffer_SRV(6, pool->GetSubmeshBuffer()),
				Item::StructuredBuffer_SRV(7, pool->GetLODBuffer()),
				Item::StructuredBuffer_SRV(8, m_RayMeshBuffer),
				Item::StructuredBuffer_UAV(0, m_Instances),
				Item::StructuredBuffer_UAV(1, m_Records),
				Item::PushConstants(0, sizeof(RenderData::RayInstanceParameters))
			};
			if (!EnsureBindingSet(m_InstanceSet, desc, m_InstanceLayout))
			{
				outError = "failed to create the binding set of the ray tracing instances";
				return false;
			}
			RenderData::RayInstanceParameters parameters;
			parameters.CameraPosition = frame.Camera->Position;
			parameters.Reach = settings.Reach;
			parameters.ProxyCount = proxies;
			parameters.MeshCount = std::min(static_cast<uint32_t>(m_RayMeshes.size()), frame.SceneGPU->GetMeshSlotCount());
			parameters.ExcludeBits = frame.Filter->Exclude;
			parameters.RequireBits = frame.Filter->Require;
			parameters.MinAngle = settings.MinAngle;
			parameters.InstanceCapacity = static_cast<uint32_t>(std::min<uint64_t>(frame.SceneGPU->GetInstanceCapacity(), c_InstanceNumbers));
			nvrhi::ComputeState state;
			state.pipeline = m_InstancePipeline;
			state.bindings = { m_InstanceSet };
			commandList->setComputeState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch((proxies + c_InstanceGroupSize - 1) / c_InstanceGroupSize);
		}
		commandList->buildTopLevelAccelStructFromBuffer(m_TopLevel, m_Instances, 0, proxies, c_TopLevelFlags);

		if (!UpdateLights(commandList, frame))
		{
			outError = "failed to create the binding set of the ray tracing light grid";
			return false;
		}
		RenderData::RaySceneConstants constants;
		constants.Reach = glm::vec4(settings.Reach, m_LevelsMet > 0 ? settings.LevelError : 0.0f, m_LightGridBuilt ? 1.0f : 0.0f, 0.0f);
		if (m_LightGridBuilt)
		{
			constants.LightAnchor = glm::vec4(frame.Camera->Position - glm::vec3(m_LightGridPlace.Anchor), 0.0f);
			std::copy(std::begin(m_LightGridPlace.Levels), std::end(m_LightGridPlace.Levels), std::begin(constants.LightLevels));
		}
		commandList->writeBuffer(m_Constants, &constants, sizeof(constants));

		using Item = nvrhi::BindingSetItem;
		nvrhi::BindingSetDesc desc;
		desc.bindings = {
			Item::RayTracingAccelStruct(80, m_TopLevel),
			Item::StructuredBuffer_SRV(81, m_Records),
			Item::RawBuffer_SRV(82, pool->GetPositionBuffer(GeometryArena::Static)),
			Item::RawBuffer_SRV(83, pool->GetAttributeBuffer(GeometryArena::Static)),
			Item::RawBuffer_SRV(84, pool->GetIndexBuffer()),
			// Without lights nothing reads the records (Reach.z): any buffer of theirs will do.
			Item::StructuredBuffer_SRV(85, m_LightGridBuilt ? frame.SceneGPU->GetLightRecordBuffer() : m_LightGrid.Get()),
			Item::StructuredBuffer_SRV(86, m_LightGrid),
			Item::ConstantBuffer(4, m_Constants)
		};
		if (!EnsureBindingSet(m_BindingSet, desc, m_Layout))
		{
			outError = "failed to create the ray tracing scene's binding set";
			return false;
		}
		m_Stats.Bytes = m_TopLevelBytes + m_Instances->getDesc().byteSize + m_Records->getDesc().byteSize
			+ m_LightGrid->getDesc().byteSize + m_RayMeshBuffer->getDesc().byteSize;
		return true;
	}

}
