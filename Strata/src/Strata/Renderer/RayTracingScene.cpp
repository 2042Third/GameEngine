#include "stpch.h"
#include "Strata/Renderer/RayTracingScene.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/Log.h"
#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/AssetResolveCache.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/MaterialData.h"
#include "Strata/Renderer/MeshAccelerationStructures.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/ProxyVisibility.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RenderLights.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/ShaderLibrary.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureStreamer.h"
#include "Strata/Renderer/TextureTable.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

namespace Strata
{

	namespace
	{

		// Every mesh's structures are asked for again within this many frames, whatever changed: MeshAccelerationStructures lets go of
		// those nothing asked for.
		constexpr uint32_t c_RequestCycleFrames = 256;
		static_assert(c_RequestCycleFrames * 2 < MeshAccelerationStructures::c_UnusedFrames);
		// The share of the view's height hits' textures claim to cover (TextureStreamingPolicy::RankRaise multiplies it by at most a
		// dozen missing levels): less than a pixel of the view at 4K, so whatever it draws comes first, while they keep their order
		// among themselves.
		constexpr float c_TextureCoverage = 1.0f / 65536.0f;
		constexpr uint32_t c_LightGridWords = RenderData::c_RayLightLevels * RenderData::c_RayLightGridCells * RenderData::c_RayLightCellLights;
		constexpr size_t c_KeepBlock = 256;                            // Slots kept loaded by one call (KeepAssets)
		constexpr uint32_t c_InstanceGroupSize = 64;                   // RayTracing/BuildInstances.comp's numthreads
		constexpr uint32_t c_LightGridGroupSize = 4;                   // RayTracing/BuildLightGrid.comp's, each way
		constexpr uint32_t c_InstanceNumbers = 1u << 24;               // What an instance's own number can name
		constexpr auto c_TopLevelFlags = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
		constexpr uint64_t c_NeverCompared = ~0ull;                    // No version of anything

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

		// Whether an asset that is not loaded is on its way: a failed one never comes, and one the manager does not know (deleted)
		// stays unloaded for ever.
		bool IsComing(const AssetManagerBase* manager, AssetHandle handle)
		{
			if (!manager)
				return false;
			const AssetState state = manager->GetAssetState(handle);
			return state == AssetState::Loading || (state == AssetState::Unloaded && manager->IsHandleValid(handle));
		}

		Ref<const VertexSkinning> GetSkinning(const Ref<const RayTracingPrograms>& programs)
		{
			ST_CORE_ASSERT(programs, "A ray tracing scene needs its programs");
			return programs->Skinning;
		}

	}

	Ref<const RayTracingPrograms> RayTracingPrograms::Create()
	{
		const Ref<RayTracingPrograms> programs = CreateRef<RayTracingPrograms>();
		PipelineRequests pipelines;
		programs->AddPipelines(pipelines);
		if (!pipelines.Create(Renderer::GetPipelines()) || !programs->Layout || !programs->InstancePipeline || !programs->LightGridPipeline
			|| !programs->Skinning->IsComplete())
			return nullptr;
		return programs;
	}

	void RayTracingPrograms::AddPipelines(PipelineRequests& pipelines)
	{
		PipelineCache& cache = Renderer::GetPipelines();
		using Item = nvrhi::BindingLayoutItem;
		nvrhi::BindingLayoutDesc layout;
		layout.visibility = nvrhi::ShaderType::Compute;
		layout.bindings = {
			Item::RayTracingAccelStruct(80),
			Item::StructuredBuffer_SRV(81), // Records
			Item::RawBuffer_SRV(82),        // Positions
			Item::RawBuffer_SRV(83),        // Attributes
			Item::RawBuffer_SRV(84),        // Indices
			Item::StructuredBuffer_SRV(87), // Light records
			Item::StructuredBuffer_SRV(88), // Light grid
			Item::ConstantBuffer(4)
		};
		Layout = cache.GetBindingLayout(layout);

		const auto addPipeline = [&pipelines](const char* shader, nvrhi::IBindingLayout* bindingLayout, nvrhi::ComputePipelineHandle& outPipeline)
		{
			nvrhi::ComputePipelineDesc desc;
			desc.CS = Renderer::GetShaderLibrary().Get(shader);
			ST_CORE_VERIFY(desc.CS, "RayTracingScene: shader {} is missing", shader);
			desc.bindingLayouts = { bindingLayout };
			if (bindingLayout)
				pipelines.Add(desc, outPipeline);
			else
				pipelines.AddMissing();
		};
		nvrhi::BindingLayoutDesc instances;
		instances.visibility = nvrhi::ShaderType::Compute;
		for (uint32_t slot = 0; slot <= 9; slot++)
			instances.bindings.push_back(Item::StructuredBuffer_SRV(slot));
		instances.bindings.push_back(Item::StructuredBuffer_UAV(0));
		instances.bindings.push_back(Item::StructuredBuffer_UAV(1));
		instances.bindings.push_back(Item::PushConstants(0, sizeof(RenderData::RayInstanceParameters)));
		InstanceLayout = cache.GetBindingLayout(instances);
		addPipeline("RayTracing/BuildInstances.comp", InstanceLayout, InstancePipeline);

		nvrhi::BindingLayoutDesc lights;
		lights.visibility = nvrhi::ShaderType::Compute;
		lights.bindings = { Item::StructuredBuffer_SRV(0), Item::StructuredBuffer_UAV(0), Item::PushConstants(0, sizeof(RenderData::RayLightGridParameters)) };
		LightGridLayout = cache.GetBindingLayout(lights);
		addPipeline("RayTracing/BuildLightGrid.comp", LightGridLayout, LightGridPipeline);
		const Ref<VertexSkinning> skinning = CreateRef<VertexSkinning>();
		skinning->AddPipelines(pipelines);
		Skinning = skinning;
	}

	RayTracingScene::RayTracingScene(nvrhi::IDevice* device, Ref<const RayTracingPrograms> programs, std::string name)
		: m_Device(device), m_Name(std::move(name)), m_Characters(device, GetSkinning(programs)), m_Programs(std::move(programs))
	{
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
		for (nvrhi::IBuffer* buffer : { m_RayMeshBuffer.Get(), m_RayCharacterBuffer.Get(), m_Instances.Get(), m_Records.Get(), m_LightGrid.Get(), m_Constants.Get() })
			collect(buffer);
		collect(m_TopLevel);
	}

	bool RayTracingScene::IsReadyFor(const RenderScene& scene) const
	{
		return m_Ready && m_SceneId != 0 && (m_SceneId == scene.GetId() || m_SceneId == scene.GetCloneSource());
	}

	void RayTracingScene::ResetScene()
	{
		m_Usage.Reset();
		m_Ready = false;
		m_Meshes.clear();
		m_UVDensities.clear();
		m_Materials.clear();
		m_MeshQueue.clear();
		m_WaitingMeshes.clear();
		m_MaterialQueue.clear();
		m_WaitingMaterials.clear();
		m_SkinnedMeshes.clear();
		m_Characters.Reset();
		m_KeptMeshes.clear();
		m_KeptMaterials.clear();
		m_TextureUsesChanged = true;
		// The buffer's entries are of the scene before: every one is written again.
		m_RayMeshes.clear();
		m_LevelsMet = 0;
		m_MeshesWaiting = 0;
		m_MaterialsWaiting = 0;
		m_MeshSlotsVersion = c_NeverCompared;
		m_MaterialSlotsVersion = c_NeverCompared;
		m_Stats.Meshes = 0;
		m_Stats.TexturesWaiting = 0;
		m_Stats.GlassMaterials = 0;
		m_Stats.BlendedMaterials = 0;
		m_Stats.CoatedMaterials = 0;
		m_Stats.OccludedMaterials = 0;
	}

	void RayTracingScene::MarkMeshesDirty(uint32_t first, uint32_t end)
	{
		const bool dirty = m_DirtyMeshFirst < m_DirtyMeshEnd;
		m_DirtyMeshFirst = dirty ? std::min(m_DirtyMeshFirst, first) : first;
		m_DirtyMeshEnd = dirty ? std::max(m_DirtyMeshEnd, end) : end;
	}

	RaySceneSettings RaySceneSettings::Merge(const RaySceneSettings& first, const RaySceneSettings& second)
	{
		RaySceneSettings merged;
		// 0 is no limit: the farthest reach.
		merged.Reach = first.Reach > 0.0f && second.Reach > 0.0f ? std::max(first.Reach, second.Reach) : 0.0f;
		merged.MinAngle = std::min(first.MinAngle, second.MinAngle);
		merged.LevelError = std::min(first.LevelError, second.LevelError);
		merged.TextureDetail = std::max(first.TextureDetail, second.TextureDetail);
		return merged;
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
			|| !EnsureBuffer(m_RayCharacterBuffer, RayTracingCharacters::c_MaxCharacters, sizeof(RenderData::RayCharacter), "RayCharacters", false, outError)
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

	void RayTracingScene::SetMet(uint32_t slot, uint64_t address, uint32_t level, bool waiting)
	{
		MeshState& state = m_Meshes[slot];
		const bool met = address != 0;
		m_Stats.Meshes += (met ? 1u : 0u) - (state.Met ? 1u : 0u);
		m_LevelsMet += (met && level > 0 ? 1u : 0u) - (state.Met && state.MetLevel > 0 ? 1u : 0u);
		m_MeshesWaiting += (waiting ? 1u : 0u) - (state.Waiting ? 1u : 0u);
		state.Met = met;
		state.MetLevel = met ? level : 0;
		state.Waiting = waiting;
		if (waiting && !state.Listed)
		{
			state.Listed = true;
			m_WaitingMeshes.push_back(slot);
		}

		RenderData::RayMesh entry;
		if (met)
		{
			entry.AddressLow = static_cast<uint32_t>(address);
			entry.AddressHigh = static_cast<uint32_t>(address >> 32);
			entry.Geometry = state.Geometry;
			entry.Level = level;
		}
		if (m_RayMeshes[slot] != entry)
		{
			m_RayMeshes[slot] = entry;
			m_GeometryVersion++;
			MarkMeshesDirty(slot, slot + 1);
		}
	}

	void RayTracingScene::ForgetMesh(uint32_t slot)
	{
		SetMet(slot, 0, 0, false);
		MeshState& state = m_Meshes[slot];
		// It stays in the lists it is in, which find nothing to do.
		MeshState forgotten;
		forgotten.Queued = state.Queued;
		forgotten.Listed = state.Listed;
		forgotten.SkinnedListed = state.SkinnedListed;
		state = forgotten;
		m_KeptMeshes[slot] = UUID::Null();
		m_UVDensities[slot] = 0.0f;
	}

	void RayTracingScene::MeetMesh(const AccelerationStructures& built, uint32_t slot)
	{
		MeshState& state = m_Meshes[slot];
		if (state.Structure == c_InvalidAccelerationStructure)
			return;
		const AccelerationStructureState structure = built.GetState(state.Structure);
		// One that went (Invalid) is asked for again when the waiting mesh's turn comes.
		const bool waiting = structure == AccelerationStructureState::Waiting || structure == AccelerationStructureState::Invalid;
		if (const uint64_t address = built.GetAddress(state.Structure); address != 0)
		{
			state.StandIn = c_InvalidAccelerationStructure;
			SetMet(slot, address, state.Level, waiting);
			return;
		}
		// The level met so far stands in while the new one is built, and for one that cannot be.
		SetMet(slot, built.GetAddress(state.StandIn), state.StandInLevel, waiting);
	}

	void RayTracingScene::LookUpMesh(const Frame& frame, const RaySceneSettings& settings, MeshAccelerationStructures& structures, uint32_t slot)
	{
		MeshState& state = m_Meshes[slot];
		const AssetHandle handle = frame.Scene->GetMeshHandle(slot);
		const float scale = m_Usage.GetMeshScale(slot);
		if (!handle.IsValid() || !(scale > 0.0f))
		{
			ForgetMesh(slot);
			return;
		}
		m_Stats.MeshesChecked++;
		const uint64_t version = frame.SceneGPU->GetMeshSlotVersion(slot);
		if (state.Mesh != handle || state.Version != version)
			ForgetMesh(slot);
		state.Mesh = handle;
		state.Version = version;
		const Ref<Mesh> mesh = frame.Assets->Resolve<Mesh>(handle, AssetPriority::Low);
		m_KeptMeshes[slot] = mesh ? handle : UUID::Null();
		// Its level is chosen for these, also when there is nothing to choose from: they are what the slot is compared with.
		const bool chosen = state.Geometry != 0 && state.Scale == scale && state.LevelError == settings.LevelError;
		state.Scale = scale;
		state.LevelError = settings.LevelError;
		if (!mesh || !mesh->GetGeometry())
		{
			SetMet(slot, 0, 0, mesh ? true : IsComing(frame.Manager, handle));
			return;
		}
		if (mesh->IsSkinned())
		{
			// Its proxies are met one by one, in their poses.
			SetMet(slot, 0, 0, false);
			m_UVDensities[slot] = GetUVDensity(*mesh);
			state.Skinned = true;
			if (!std::exchange(state.SkinnedListed, true))
				m_SkinnedMeshes.push_back(slot);
			return;
		}
		if (state.Geometry != mesh->GetGeometryHandle())
		{
			state.Geometry = mesh->GetGeometryHandle();
			m_UVDensities[slot] = GetUVDensity(*mesh);
		}
		if (!chosen)
		{
			const uint32_t level = MeshAccelerationStructures::ChooseLevel(*mesh, settings.LevelError / scale);
			if (level != state.Level && state.Met)
			{
				state.StandIn = state.MetLevel == state.Level ? state.Structure : state.StandIn;
				state.StandInLevel = state.MetLevel;
			}
			state.Level = level;
		}
		structures.Request(mesh, state.Level, &state.Structure);
		if (state.StandIn != c_InvalidAccelerationStructure)
			structures.Request(mesh, state.StandInLevel, &state.StandIn);
		MeetMesh(*Renderer::GetAccelerationStructures(), slot);
	}

	void RayTracingScene::FindChangedMeshes(const Frame& frame, const RaySceneSettings& settings)
	{
		const uint32_t slots = std::min(static_cast<uint32_t>(m_Meshes.size()), frame.Scene->GetMeshSlotCapacity());
		for (uint32_t slot = 0; slot < slots; slot++)
		{
			MeshState& state = m_Meshes[slot];
			const float scale = m_Usage.GetMeshScale(slot);
			const AssetHandle handle = frame.Scene->GetMeshHandle(slot);
			const bool needed = scale > 0.0f && handle.IsValid();
			// Another mesh, or the mesh as another object: rays must not meet the one before with its records.
			const bool replaced = state.Mesh.IsValid() && (state.Mesh != handle || state.Version != frame.SceneGPU->GetMeshSlotVersion(slot));
			if (replaced || (!needed && state.Mesh.IsValid()))
				ForgetMesh(slot);
			if (needed && !state.Queued && (!state.Mesh.IsValid() || state.Scale != scale || state.LevelError != settings.LevelError))
			{
				state.Queued = true;
				m_MeshQueue.push_back(slot);
			}
		}
	}

	void RayTracingScene::FollowCopy(const Frame& frame)
	{
		const uint32_t slots = std::min(static_cast<uint32_t>(m_Meshes.size()), frame.Scene->GetMeshSlotCapacity());
		for (uint32_t slot = 0; slot < slots; slot++)
		{
			MeshState& state = m_Meshes[slot];
			// The table's entry of a mesh of the static arena is its geometry.
			if (state.Mesh.IsValid() && state.Mesh == frame.Scene->GetMeshHandle(slot) && state.Geometry == frame.SceneGPU->GetMeshTableEntry(slot))
				state.Version = frame.SceneGPU->GetMeshSlotVersion(slot);
			else
				state.Version = c_NeverCompared;
		}
		for (MaterialState& state : m_Materials)
			state.Version = c_NeverCompared;
		m_MeshSlotsVersion = c_NeverCompared;
		m_MaterialSlotsVersion = c_NeverCompared;
	}

	void RayTracingScene::UpdateMeshes(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings)
	{
		MeshAccelerationStructures* structures = Renderer::GetMeshAccelerationStructures();
		AccelerationStructures* built = Renderer::GetAccelerationStructures();
		const uint32_t slots = std::min(static_cast<uint32_t>(m_Meshes.size()), frame.Scene->GetMeshSlotCapacity());
		m_Stats.MeshesChecked = 0;
		if (structures && built)
		{
			built->MarkInUse();
			// Structures were built, moved or went: every address is read again at once, which looks nothing up.
			if (m_StructuresVersion != built->GetVersion())
			{
				m_StructuresVersion = built->GetVersion();
				for (uint32_t slot = 0; slot < slots; slot++)
					MeetMesh(*built, slot);
			}
			if (m_MeshSlotsVersion != frame.SceneGPU->GetMeshSlotsVersion() || m_MeshUsageVersion != m_Usage.GetMeshVersion() || m_LevelError != settings.LevelError)
			{
				m_MeshSlotsVersion = frame.SceneGPU->GetMeshSlotsVersion();
				m_MeshUsageVersion = m_Usage.GetMeshVersion();
				m_LevelError = settings.LevelError;
				FindChangedMeshes(frame, settings);
			}
			uint32_t lookups = c_MaxMeshLookups;
			for (; lookups > 0 && !m_MeshQueue.empty(); lookups--)
			{
				const uint32_t slot = m_MeshQueue.front();
				m_MeshQueue.pop_front();
				m_Meshes[slot].Queued = false;
				LookUpMesh(frame, settings, *structures, slot);
			}
			// Assets that arrive change their slots, and structures that are built the version above; what fails, or finds no memory,
			// says nothing.
			for (size_t turns = std::min<size_t>(lookups, m_WaitingMeshes.size()); turns > 0; turns--)
			{
				if (m_NextWaitingMesh >= m_WaitingMeshes.size())
					m_NextWaitingMesh = 0;
				const uint32_t slot = m_WaitingMeshes[m_NextWaitingMesh];
				if (m_Meshes[slot].Waiting)
				{
					if (built->GetState(m_Meshes[slot].Structure) == AccelerationStructureState::Invalid)
						LookUpMesh(frame, settings, *structures, slot);
					else
						MeetMesh(*built, slot);
				}
				if (m_Meshes[slot].Waiting)
				{
					m_NextWaitingMesh++;
					continue;
				}
				m_Meshes[slot].Listed = false;
				m_WaitingMeshes[m_NextWaitingMesh] = m_WaitingMeshes.back();
				m_WaitingMeshes.pop_back();
			}
			for (uint32_t turns = std::min(slots, slots / c_RequestCycleFrames + 1); turns > 0; turns--)
			{
				if (m_NextMesh >= slots)
					m_NextMesh = 0;
				if (m_Meshes[m_NextMesh].Geometry != 0)
					LookUpMesh(frame, settings, *structures, m_NextMesh);
				m_NextMesh++;
			}
		}
		m_Stats.MeshesWaiting = m_MeshesWaiting + static_cast<uint32_t>(m_MeshQueue.size());
		if (m_DirtyMeshFirst < m_DirtyMeshEnd)
		{
			commandList->writeBuffer(m_RayMeshBuffer, m_RayMeshes.data() + m_DirtyMeshFirst, (m_DirtyMeshEnd - m_DirtyMeshFirst) * sizeof(RenderData::RayMesh),
				m_DirtyMeshFirst * sizeof(RenderData::RayMesh));
			m_DirtyMeshFirst = 0;
			m_DirtyMeshEnd = 0;
		}
	}

	void RayTracingScene::ForgetMaterial(uint32_t slot)
	{
		MaterialState& state = m_Materials[slot];
		m_MaterialsWaiting -= state.Waiting ? 1 : 0;
		m_TextureUsesChanged = m_TextureUsesChanged || !state.Textures.empty();
		m_WaitingTexturesChanged = m_WaitingTexturesChanged || !state.WaitingTextures.empty();
		CountMaterialKinds(state, -1);
		MaterialState forgotten;
		forgotten.Queued = state.Queued;
		forgotten.Listed = state.Listed;
		state = std::move(forgotten);
		m_KeptMaterials[slot] = UUID::Null();
	}

	void RayTracingScene::CountMaterialKinds(const MaterialState& state, int32_t sign)
	{
		const uint32_t step = static_cast<uint32_t>(sign);
		m_Stats.GlassMaterials += state.Glass ? step : 0u;
		m_Stats.BlendedMaterials += state.Blended ? step : 0u;
		m_Stats.CoatedMaterials += state.Coated ? step : 0u;
		m_Stats.OccludedMaterials += state.Occluded ? step : 0u;
	}

	void RayTracingScene::CountWaitingTextures()
	{
		if (!m_WaitingTexturesChanged)
			return;
		m_WaitingTexturesChanged = false;
		m_WaitingTextures.clear();
		for (const uint32_t slot : m_WaitingMaterials)
			m_WaitingTextures.insert(m_WaitingTextures.end(), m_Materials[slot].WaitingTextures.begin(), m_Materials[slot].WaitingTextures.end());
		std::sort(m_WaitingTextures.begin(), m_WaitingTextures.end());
		const auto distinct = std::unique(m_WaitingTextures.begin(), m_WaitingTextures.end());
		m_Stats.TexturesWaiting = static_cast<uint32_t>(distinct - m_WaitingTextures.begin());
	}

	void RayTracingScene::LookUpMaterial(const Frame& frame, uint32_t slot)
	{
		MaterialState& state = m_Materials[slot];
		const AssetHandle handle = frame.Scene->GetMaterialHandle(slot);
		if (!handle.IsValid() || !(m_Usage.GetMaterial(slot).UVPixels > 0.0f))
		{
			ForgetMaterial(slot);
			return;
		}
		m_Stats.MaterialsChecked++;
		state.Material = handle;
		state.Version = frame.SceneGPU->GetMaterialSlotVersion(slot);
		const Ref<Material> material = frame.Assets->Resolve<Material>(handle, AssetPriority::Low);
		m_KeptMaterials[slot] = material ? handle : UUID::Null();
		bool waiting = !material && IsComing(frame.Manager, handle);
		std::vector<MaterialTexture> textures;
		std::vector<AssetHandle> waitingTextures;
		CountMaterialKinds(state, -1);
		state.Glass = false;
		state.Blended = false;
		state.Coated = false;
		state.Occluded = false;
		if (material)
		{
			const MaterialProperties& properties = material->GetProperties();
			const uint32_t flags = frame.SceneGPU->GetMaterialFlags(slot);
			const bool boxProjected = (flags & RenderData::c_CullMaterialBoxProjected) != 0;
			const bool transmissive = (flags & RenderData::c_CullMaterialTransmissive) != 0;
			// Metal lets no light through: a scanned lantern's brass that says it transmits is no glass.
			state.Glass = transmissive && (properties.Metallic < 1.0f || properties.MetallicMap.IsValid());
			state.Blended = !transmissive && (flags & RenderData::c_CullMaterialTransparent) != 0;
			state.Coated = properties.Clearcoat > 0.0f;
			state.Occluded = !properties.Unlit && properties.OcclusionMap.IsValid() && properties.OcclusionStrength > 0.0f;
			const float uvScale = std::max(std::abs(properties.UVTiling.x), std::abs(properties.UVTiling.y));
			m_TextureUsesChanged = m_TextureUsesChanged || state.BoxProjected != boxProjected || state.UVScale != uvScale;
			state.BoxProjected = boxProjected;
			state.UVScale = uvScale;
			const std::array<AssetHandle, MaterialGPU::c_TextureMapCount> maps = MaterialGPU::GetTextureMaps(properties);
			for (size_t index = 0; index < maps.size(); index++)
			{
				// A packed map several slots name is one texture.
				if (!maps[index].IsValid() || std::find(maps.begin(), maps.begin() + index, maps[index]) != maps.begin() + index)
					continue;
				if (const Ref<Texture> texture = frame.Assets->Resolve<Texture>(maps[index], AssetPriority::Low))
					textures.push_back({ maps[index], std::max(texture->GetWidth(), texture->GetHeight()), texture->GetMipCount() });
				else if (IsComing(frame.Manager, maps[index]))
					waitingTextures.push_back(maps[index]);
			}
		}
		m_TextureUsesChanged = m_TextureUsesChanged || state.Textures != textures;
		state.Textures = std::move(textures);
		CountMaterialKinds(state, 1);
		waiting = waiting || !waitingTextures.empty();
		m_WaitingTexturesChanged = m_WaitingTexturesChanged || state.WaitingTextures != waitingTextures;
		state.WaitingTextures = std::move(waitingTextures);
		m_MaterialsWaiting += (waiting ? 1u : 0u) - (state.Waiting ? 1u : 0u);
		state.Waiting = waiting;
		if (waiting && !state.Listed)
		{
			state.Listed = true;
			m_WaitingMaterials.push_back(slot);
		}
	}

	void RayTracingScene::FindChangedMaterials(const Frame& frame)
	{
		const uint32_t slots = std::min(static_cast<uint32_t>(m_Materials.size()), frame.Scene->GetMaterialSlotCapacity());
		for (uint32_t slot = 0; slot < slots; slot++)
		{
			MaterialState& state = m_Materials[slot];
			const AssetHandle handle = frame.Scene->GetMaterialHandle(slot);
			const bool needed = m_Usage.GetMaterial(slot).UVPixels > 0.0f && handle.IsValid();
			if (state.Material.IsValid() && (!needed || state.Material != handle))
				ForgetMaterial(slot);
			if (needed && !state.Queued && (!state.Material.IsValid() || state.Version != frame.SceneGPU->GetMaterialSlotVersion(slot)))
			{
				state.Queued = true;
				m_MaterialQueue.push_back(slot);
			}
		}
	}

	void RayTracingScene::BuildTextureUses(const RaySceneSettings& settings, float viewportHeight)
	{
		if (!m_TextureUsesChanged && m_TextureUsesDetail == settings.TextureDetail && m_TextureUsesHeight == viewportHeight)
			return;
		m_TextureUsesChanged = false;
		m_TextureUsesDetail = settings.TextureDetail;
		m_TextureUsesHeight = viewportHeight;
		m_TextureUses.clear();
		m_KeptTextures.clear();
		m_KeepNewTextures = true;
		for (uint32_t slot = 0; slot < m_Materials.size(); slot++)
		{
			const MaterialState& state = m_Materials[slot];
			if (state.Textures.empty())
				continue;
			const RaySceneUsage::Material use = m_Usage.GetMaterial(slot);
			for (const MaterialTexture& texture : state.Textures)
			{
				VisibleTextureUse visible;
				visible.Texture = texture.Texture;
				visible.Size = texture.Size;
				visible.MipCount = texture.MipCount;
				visible.PixelSize = std::min(use.WorldPixels, viewportHeight) * c_TextureCoverage;
				visible.UVScale = state.UVScale;
				visible.UVPixels = (state.BoxProjected ? use.WorldPixels : use.UVPixels) * settings.TextureDetail;
				m_TextureUses.push_back(visible);
				m_KeptTextures.push_back(texture.Texture);
			}
		}
		// Many materials name the same ones.
		std::sort(m_KeptTextures.begin(), m_KeptTextures.end());
		m_KeptTextures.erase(std::unique(m_KeptTextures.begin(), m_KeptTextures.end()), m_KeptTextures.end());

		m_WantedLevels.clear();
		for (const VisibleTextureUse& use : m_TextureUses)
			m_WantedLevels.push_back({ .Texture = use.Texture, .Wanted = TextureStreamingPolicy::ComputeWantedLevel(use.Size, use.MipCount, use.UVScale, use.UVPixels) });
		std::sort(m_WantedLevels.begin(), m_WantedLevels.end(),
			[](const TextureLevel& a, const TextureLevel& b) { return a.Texture != b.Texture ? a.Texture < b.Texture : a.Wanted < b.Wanted; });
		m_WantedLevels.erase(std::unique(m_WantedLevels.begin(), m_WantedLevels.end(), [](const TextureLevel& a, const TextureLevel& b) { return a.Texture == b.Texture; }),
			m_WantedLevels.end());
		m_WantedLevelsChanged = true;
	}

	uint64_t RayTracingScene::FollowTextureLevels(AssetResolveCache& assets)
	{
		const TextureTable& table = Renderer::GetTextureTable();
		if (m_TextureTableVersion == table.GetUploadVersion() && !m_WantedLevelsChanged)
			return m_TextureLevelsVersion;
		m_TextureTableVersion = table.GetUploadVersion();
		m_WantedLevelsChanged = false;
		for (TextureLevel& level : m_WantedLevels)
		{
			const Ref<Texture> texture = assets.FindResident<Texture>(level.Texture);
			level.TableIndex = texture ? texture->GetTableIndex() : 0u;
			level.Level = texture ? std::max(static_cast<float>(texture->GetResidentLevel()) + table.GetMinLod(level.TableIndex), static_cast<float>(level.Wanted)) : -1.0f;
		}
		if (!std::equal(m_WantedLevels.begin(), m_WantedLevels.end(), m_ReadLevels.begin(), m_ReadLevels.end(),
			[](const TextureLevel& a, const TextureLevel& b) { return a.IsReadAlike(b); }))
		{
			m_ReadLevels = m_WantedLevels;
			m_TextureLevelsVersion++;
		}
		return m_TextureLevelsVersion;
	}

	void RayTracingScene::UpdateMaterials(const Frame& frame, const RaySceneSettings& settings)
	{
		const uint32_t slots = std::min(m_Usage.GetMaterialSlotCount(), frame.Scene->GetMaterialSlotCapacity());
		if (slots > m_Materials.size())
		{
			m_Materials.resize(slots);
			m_KeptMaterials.resize(slots, UUID::Null());
		}
		m_Stats.MaterialsChecked = 0;
		if (m_MaterialSlotsVersion != frame.SceneGPU->GetMaterialSlotsVersion() || m_MaterialUsageVersion != m_Usage.GetMaterialVersion())
		{
			m_TextureUsesChanged = m_TextureUsesChanged || m_MaterialUsageVersion != m_Usage.GetMaterialVersion();
			m_MaterialSlotsVersion = frame.SceneGPU->GetMaterialSlotsVersion();
			m_MaterialUsageVersion = m_Usage.GetMaterialVersion();
			FindChangedMaterials(frame);
		}
		uint32_t lookups = c_MaxMaterialLookups;
		for (; lookups > 0 && !m_MaterialQueue.empty(); lookups--)
		{
			const uint32_t slot = m_MaterialQueue.front();
			m_MaterialQueue.pop_front();
			m_Materials[slot].Queued = false;
			LookUpMaterial(frame, slot);
		}
		// What arrives changes its slots; what fails says nothing.
		for (size_t turns = std::min<size_t>(lookups, m_WaitingMaterials.size()); turns > 0; turns--)
		{
			if (m_NextWaitingMaterial >= m_WaitingMaterials.size())
				m_NextWaitingMaterial = 0;
			const uint32_t slot = m_WaitingMaterials[m_NextWaitingMaterial];
			if (m_Materials[slot].Waiting)
				LookUpMaterial(frame, slot);
			if (m_Materials[slot].Waiting)
			{
				m_NextWaitingMaterial++;
				continue;
			}
			m_Materials[slot].Listed = false;
			m_WaitingMaterials[m_NextWaitingMaterial] = m_WaitingMaterials.back();
			m_WaitingMaterials.pop_back();
		}
		m_Stats.MaterialsWaiting = m_MaterialsWaiting + static_cast<uint32_t>(m_MaterialQueue.size());
		CountWaitingTextures();
		BuildTextureUses(settings, frame.ViewportHeight);
		frame.Textures->insert(frame.Textures->end(), m_TextureUses.begin(), m_TextureUses.end());
	}

	void RayTracingScene::KeepAssets(const Frame& frame)
	{
		if (!frame.Manager)
			return;
		// Residency takes what was not asked for within the frames in flight and two more as not in use: half a frame, in blocks that
		// stay where they are when slots are added, is often enough, also for a view drawn every other frame.
		m_KeepOdd = !m_KeepOdd;
		for (const std::vector<AssetHandle>* kept : { &m_KeptMeshes, &m_KeptMaterials })
		{
			const std::span<const AssetHandle> handles = *kept;
			for (size_t first = m_KeepOdd ? c_KeepBlock : 0; first < handles.size(); first += 2 * c_KeepBlock)
				frame.Manager->KeepLoadedAssets(handles.subspan(first, std::min(c_KeepBlock, handles.size() - first)));
		}
		if (m_KeepOdd || m_KeepNewTextures)
			frame.Manager->KeepLoadedAssets(m_KeptTextures);
		m_KeepNewTextures = false;
	}

	bool RayTracingScene::UpdateCharacters(nvrhi::ICommandList* commandList, const Frame& frame, const RaySceneSettings& settings)
	{
		std::erase_if(m_SkinnedMeshes, [this](uint32_t slot)
		{
			m_Meshes[slot].SkinnedListed = m_Meshes[slot].Skinned;
			return !m_Meshes[slot].Skinned;
		});
		RayTracingCharacters::Frame characters;
		characters.Scene = frame.Scene;
		characters.SceneGPU = frame.SceneGPU;
		characters.Assets = frame.Assets;
		characters.Camera = glm::dvec3(frame.Camera->Position);
		characters.Reach = settings.Reach;
		characters.MinAngle = settings.MinAngle;
		characters.LevelError = settings.LevelError;
		characters.MeshSlots = m_SkinnedMeshes;
		m_Characters.Prepare(characters);
		// Stages follow each other, never one in another.
		const bool timed = frame.Timer && m_Characters.HasWork();
		const FrameStageID stage = timed ? frame.Timer->GetStage() : c_InvalidFrameStage;
		if (timed)
			frame.Timer->Next(RendererGPUStages::Get().RayCharacters);
		const bool recorded = m_Characters.Record(commandList, *frame.SceneGPU);
		if (timed)
			frame.Timer->Next(stage);
		m_Stats.Characters = m_Characters.GetStats();
		if (!recorded)
			return false;
		const std::span<const RenderData::RayCharacter> entries = m_Characters.GetEntries();
		// Which of them are met, and at which level. One that only has another place in memory is met as before.
		const auto isMetAlike = [](const RenderData::RayCharacter& a, const RenderData::RayCharacter& b)
		{
			return a.Proxy == b.Proxy && a.Geometry == b.Geometry && a.Level == b.Level;
		};
		if (m_Characters.HasMoved() || !std::equal(entries.begin(), entries.end(), m_RayCharacters.begin(), m_RayCharacters.end(), isMetAlike))
			m_GeometryVersion++;
		if (!std::equal(entries.begin(), entries.end(), m_RayCharacters.begin(), m_RayCharacters.end()))
		{
			m_RayCharacters.assign(entries.begin(), entries.end());
			if (!m_RayCharacters.empty())
				commandList->writeBuffer(m_RayCharacterBuffer, m_RayCharacters.data(), m_RayCharacters.size() * sizeof(RenderData::RayCharacter));
		}
		return true;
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
		if (!EnsureBindingSet(m_LightGridSet, desc, m_Programs->LightGridLayout))
			return false;
		nvrhi::ComputeState state;
		state.pipeline = m_Programs->LightGridPipeline;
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
		bool copied = m_SceneGPU != frame.SceneGPU;
		if (m_SceneId != scene.GetId())
		{
			if (m_SceneId != 0 && scene.GetCloneSource() == m_SceneId)
			{
				m_Usage.ContinueAs(scene); // The same slots and proxies: what is met goes on
				m_Characters.FollowClone(scene);
			}
			else
				ResetScene();
			m_SceneId = scene.GetId();
			copied = true;
		}
		const size_t slots = std::max<size_t>(scene.GetMeshSlotCapacity(), 1);
		if (slots < m_Meshes.size())
			ResetScene();
		if (slots > m_Meshes.size())
		{
			// The buffer holds anything where it was never written, also what looks like a mesh of another scene.
			MarkMeshesDirty(static_cast<uint32_t>(m_Meshes.size()), static_cast<uint32_t>(slots));
			m_Meshes.resize(slots);
			m_RayMeshes.resize(slots);
			m_UVDensities.resize(slots, 0.0f);
			m_KeptMeshes.resize(slots, UUID::Null());
		}
		if (copied)
			FollowCopy(frame);
		m_SceneGPU = frame.SceneGPU;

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
			MarkMeshesDirty(0, static_cast<uint32_t>(m_RayMeshes.size()));
		UpdateMeshes(commandList, frame, settings);
		UpdateMaterials(frame, settings);
		KeepAssets(frame);
		if (!UpdateCharacters(commandList, frame, settings))
		{
			outError = "failed to create the binding set of the ray tracing scene's skinning";
			return false;
		}
		m_Ready = m_Ready || (m_Usage.IsComplete() && m_Stats.MeshesWaiting == 0 && m_Stats.Characters.Waiting == 0 && frame.SceneGPU->GetDeferredProxies() == 0);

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
				Item::StructuredBuffer_SRV(9, m_RayCharacterBuffer),
				Item::StructuredBuffer_UAV(0, m_Instances),
				Item::StructuredBuffer_UAV(1, m_Records),
				Item::PushConstants(0, sizeof(RenderData::RayInstanceParameters))
			};
			if (!EnsureBindingSet(m_InstanceSet, desc, m_Programs->InstanceLayout))
			{
				outError = "failed to create the binding set of the ray tracing instances";
				return false;
			}
			RenderData::RayInstanceParameters parameters;
			parameters.CameraPosition = frame.Camera->Position;
			parameters.Reach = settings.Reach;
			parameters.ProxyCount = proxies;
			parameters.MeshCount = std::min(static_cast<uint32_t>(m_RayMeshes.size()), frame.SceneGPU->GetMeshSlotCount());
			if (!Renderer::GetGraphicsDevice().GetInfo().SupportsInactiveInstances)
			{
				// Any mesh met will do, or else the first character: that is where the count ends without a mesh. Without either no
				// instance has a structure, and none is lost.
				parameters.StandIn = 0;
				while (parameters.StandIn < parameters.MeshCount && (m_RayMeshes[parameters.StandIn].AddressLow | m_RayMeshes[parameters.StandIn].AddressHigh) == 0)
					parameters.StandIn++;
			}
			parameters.ExcludeBits = frame.Filter->Exclude;
			parameters.RequireBits = frame.Filter->Require;
			parameters.MinAngle = settings.MinAngle;
			parameters.InstanceCapacity = static_cast<uint32_t>(std::min<uint64_t>(frame.SceneGPU->GetInstanceCapacity(), c_InstanceNumbers));
			parameters.CharacterCount = static_cast<uint32_t>(m_RayCharacters.size());
			nvrhi::ComputeState state;
			state.pipeline = m_Programs->InstancePipeline;
			state.bindings = { m_InstanceSet };
			commandList->setComputeState(state);
			commandList->setPushConstants(&parameters, sizeof(parameters));
			commandList->dispatch((proxies + c_InstanceGroupSize - 1) / c_InstanceGroupSize);
		}
		// NVRHI says why a build failed in its messages only, and rays would go on meeting the frame before's structure: more instances
		// than it was made for cannot be, and the driver's answer to a shortage of memory to build in stays NVRHI's.
		ST_CORE_VERIFY(proxies <= m_TopLevel->getDesc().topLevelMaxInstances, "The top level is made for {} instances, not {}",
			m_TopLevel->getDesc().topLevelMaxInstances, proxies);
		// Builds read their instances as shaders read buffers (the Vulkan specification's "Acceleration Structure Building"), and
		// NVRHI's state for what builds read holds the access to structures alone: both, in the one barrier the build places.
		commandList->setBufferState(m_Instances, nvrhi::ResourceStates::ShaderResource);
		commandList->buildTopLevelAccelStructFromBuffer(m_TopLevel, m_Instances, 0, proxies, c_TopLevelFlags);

		if (!UpdateLights(commandList, frame))
		{
			outError = "failed to create the binding set of the ray tracing light grid";
			return false;
		}
		m_LevelErrorMet = m_LevelsMet > 0 || m_Characters.HasLevels() ? settings.LevelError : 0.0f;
		RenderData::RaySceneConstants constants;
		constants.Reach = glm::vec4(settings.Reach, m_LevelErrorMet, m_LightGridBuilt ? 1.0f : 0.0f, 0.0f);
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
			Item::StructuredBuffer_SRV(87, m_LightGridBuilt ? frame.SceneGPU->GetLightRecordBuffer() : m_LightGrid.Get()),
			Item::StructuredBuffer_SRV(88, m_LightGrid),
			Item::ConstantBuffer(4, m_Constants)
		};
		if (!EnsureBindingSet(m_BindingSet, desc, m_Programs->Layout))
		{
			outError = "failed to create the ray tracing scene's binding set";
			return false;
		}
		m_Stats.Bytes = m_TopLevelBytes + m_Instances->getDesc().byteSize + m_Records->getDesc().byteSize
			+ m_LightGrid->getDesc().byteSize + m_RayMeshBuffer->getDesc().byteSize + m_RayCharacterBuffer->getDesc().byteSize;
		return true;
	}

}
