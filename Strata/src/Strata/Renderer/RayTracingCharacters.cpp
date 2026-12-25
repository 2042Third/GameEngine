#include "stpch.h"
#include "Strata/Renderer/RayTracingCharacters.h"

#include "Strata/Renderer/AssetResolveCache.h"
#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshAccelerationStructures.h"
#include "Strata/Renderer/RaySceneUsage.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"

#include <algorithm>
#include <limits>
#include <tuple>

namespace Strata
{

	namespace
	{

		// A character met keeps its place against one this much nearer: two at the same distance do not take turns.
		constexpr float c_KeepNearer = 0.9f;
		// Every built character's pose is compared with the one it was built at once in this many frames.
		constexpr uint32_t c_DriftFrames = 4;
		// A camera that moves farther than this in a frame was put elsewhere.
		constexpr double c_JumpMeters = 16.0;

		// Appends where the joints' parts of the mesh are in a pose (null: the bind pose), of the joints that move any vertex.
		void GatherJointCenters(const MeshSkinBinding& skin, const RenderData::AffineTransform* palette, std::vector<glm::vec3>& outCenters)
		{
			for (size_t joint = 0; joint < skin.JointBounds.size(); joint++)
			{
				const AABB& bounds = skin.JointBounds[joint];
				if (!bounds.IsValid())
					continue;
				const glm::vec4 center(bounds.GetCenter(), 1.0f);
				if (palette)
					outCenters.emplace_back(glm::dot(palette[joint].Rows[0], center), glm::dot(palette[joint].Rows[1], center), glm::dot(palette[joint].Rows[2], center));
				else
					outCenters.emplace_back(center);
			}
		}

	}

	void PlanCharacterWork(std::span<const CharacterBuildState> states, std::span<CharacterWork> outWork)
	{
		uint32_t builds = 0;
		uint64_t triangles = 0;
		std::vector<std::pair<float, size_t>> due; // How much (1: now), and the state's place
		for (size_t index = 0; index < states.size(); index++)
		{
			const CharacterBuildState& state = states[index];
			if (!state.Built)
			{
				const bool fits = builds == 0 || (builds < c_MaxCharacterFirstBuilds && triangles + state.Triangles <= c_MaxCharacterFirstTriangles);
				outWork[index] = fits ? CharacterWork::Build : CharacterWork::Wait;
				builds += fits ? 1 : 0;
				triangles += fits ? state.Triangles : 0;
				continue;
			}
			outWork[index] = state.Moved ? CharacterWork::Refit : CharacterWork::None;
			if (state.Short)
				continue;
			float urgency = state.OtherLevel ? 1.0f : 0.0f;
			urgency = std::max(urgency, static_cast<float>(state.FramesRefitted) / static_cast<float>(c_CharacterRebuildFrames));
			if (state.FramesSinceBuild >= c_CharacterMinRebuildFrames && (state.Moved || state.FramesRefitted > 0))
				urgency = std::max(urgency, state.Drift / c_CharacterMaxDrift);
			if (urgency >= c_CharacterRebuildAlong)
				due.emplace_back(urgency, index);
		}
		std::stable_sort(due.begin(), due.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		if (due.empty() || due.front().first < 1.0f)
			return;
		uint32_t rebuilds = 0;
		uint64_t rebuildTriangles = 0;
		for (const std::pair<float, size_t>& candidate : due)
		{
			const uint32_t count = states[candidate.second].Triangles;
			if (rebuilds > 0 && (rebuilds >= c_MaxCharacterRebuilds || rebuildTriangles + count > c_MaxCharacterRebuildTriangles))
				break;
			outWork[candidate.second] = CharacterWork::Build;
			rebuilds++;
			rebuildTriangles += count;
		}
	}

	float MeasurePoseDrift(std::span<const glm::vec3> builtCenters, std::span<const glm::vec3> centers, float size)
	{
		// Another skin's joints are nowhere near.
		if (builtCenters.size() != centers.size())
			return std::numeric_limits<float>::max();
		if (centers.empty() || !(size > 0.0f))
			return 0.0f;
		glm::vec3 mean(0.0f);
		for (size_t index = 0; index < centers.size(); index++)
			mean += centers[index] - builtCenters[index];
		mean /= static_cast<float>(centers.size());
		float farthest = 0.0f;
		for (size_t index = 0; index < centers.size(); index++)
			farthest = std::max(farthest, glm::length(centers[index] - builtCenters[index] - mean));
		return farthest / size;
	}

	RayTracingCharacters::RayTracingCharacters(nvrhi::IDevice* device, Ref<const VertexSkinning> skinning)
		: m_Device(device), m_Skinning(std::move(skinning)), m_Pool(Renderer::GetGeometryPool())
	{
	}

	RayTracingCharacters::~RayTracingCharacters()
	{
		Reset();
	}

	void RayTracingCharacters::Release(Character& character)
	{
		if (const Ref<GeometryPool> pool = m_Pool.lock())
			pool->Free(character.Posed);
		if (AccelerationStructures* structures = Renderer::IsInitialized() ? Renderer::GetAccelerationStructures() : nullptr)
			structures->Remove(character.Structure);
		character.Posed = c_InvalidGeometry;
		character.Structure = c_InvalidAccelerationStructure;
	}

	void RayTracingCharacters::ReleaseBindings()
	{
		if (m_BindingSet && Renderer::IsInitialized())
			Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(m_BindingSet.Get()) });
		m_BindingSet = nullptr;
	}

	void RayTracingCharacters::Reset()
	{
		for (Character& character : m_Characters)
			Release(character);
		m_Characters.clear();
		m_Entries.clear();
		m_AllStale = true;
		m_ReadAll = true;
		ReleaseBindings();
	}

	void RayTracingCharacters::FollowClone(const RenderScene& clone)
	{
		for (Character& character : m_Characters)
		{
			if (character.Proxy < clone.GetProxyCapacity())
				character.Entity = clone.GetEntity(character.Proxy);
		}
		m_AllStale = true;
		m_ReadAll = true;
	}

	bool RayTracingCharacters::IsMet(uint32_t proxy) const
	{
		const auto found = std::lower_bound(m_Characters.begin(), m_Characters.end(), proxy, [](const Character& character, uint32_t value) { return character.Proxy < value; });
		return found != m_Characters.end() && found->Proxy == proxy;
	}

	bool RayTracingCharacters::IsSkinnedMesh(const Frame& frame, uint32_t slot)
	{
		const uint32_t entry = frame.SceneGPU->GetMeshTableEntry(slot);
		return (entry & RenderData::c_CullMeshSkinnedArena) != 0 && (entry & ~RenderData::c_CullMeshSkinnedArena) != c_InvalidGeometry;
	}

	bool RayTracingCharacters::IsInReach(const Frame& frame, uint32_t proxy, float& outDistance)
	{
		constexpr uint32_t wanted = RenderProxyFlags::Active | RenderProxyFlags::Indexed;
		if (proxy >= frame.Scene->GetProxyCapacity() || (frame.Scene->GetProxyFlags(proxy) & wanted) != wanted || frame.Scene->GetInstanceCount(proxy) == 0
			|| !frame.SceneGPU->IsResident(proxy))
			return false;
		const AABB& bounds = frame.Scene->GetWorldBounds(proxy);
		const glm::vec3 extents = (bounds.Max - bounds.Min) * 0.5f;
		const glm::vec3 center(glm::dvec3(bounds.Min) + glm::dvec3(extents) - frame.Camera);
		outDistance = glm::length(glm::max(glm::abs(center) - extents, glm::vec3(0.0f)));
		if (frame.Reach > 0.0f && outDistance > frame.Reach)
			return false;
		return !(glm::length(extents) < frame.MinAngle * outDistance);
	}

	bool RayTracingCharacters::ReadProxies(const Frame& frame, bool all)
	{
		if (all)
		{
			m_ReadSlots.assign(frame.MeshSlots.begin(), frame.MeshSlots.end());
			m_Found.clear();
			m_NextSlot = 0;
			m_NextUser = 0;
		}
		size_t users = 0;
		for (const uint32_t slot : m_ReadSlots)
			users += frame.Scene->GetMeshUsers(slot).size();
		size_t share = all ? users : std::max<size_t>(c_MinProxiesPerFrame, users / c_CycleFrames + 1);
		for (; m_NextSlot < m_ReadSlots.size(); m_NextSlot++, m_NextUser = 0)
		{
			const uint32_t slot = m_ReadSlots[m_NextSlot];
			if (!IsSkinnedMesh(frame, slot))
				continue;
			const std::span<const uint32_t> proxies = frame.Scene->GetMeshUsers(slot);
			for (; m_NextUser < proxies.size(); m_NextUser++)
			{
				if (share == 0)
					return false;
				share--;
				const uint32_t proxy = proxies[m_NextUser];
				float distance = 0.0f;
				if (IsMet(proxy) || !IsInReach(frame, proxy, distance))
					continue;
				const entt::entity animator = frame.Scene->GetSkinAnimator(proxy);
				m_Found.push_back({ distance, animator != entt::null ? animator : frame.Scene->GetEntity(proxy), proxy });
			}
		}
		m_NextSlot = 0;
		return true;
	}

	void RayTracingCharacters::SelectNearest(const Frame& frame)
	{
		// Those met are not looked for: one that the cycle missed because the lists changed meanwhile would vanish for a cycle.
		for (const Character& character : m_Characters)
		{
			float distance = 0.0f;
			if (!IsInReach(frame, character.Proxy, distance) || !IsSkinnedMesh(frame, frame.Scene->GetMeshSlot(character.Proxy)))
				continue;
			const entt::entity animator = frame.Scene->GetSkinAnimator(character.Proxy);
			m_Found.push_back({ distance * c_KeepNearer, animator != entt::null ? animator : frame.Scene->GetEntity(character.Proxy), character.Proxy });
		}
		m_LeftOut = 0;
		if (m_Found.size() > c_MaxCharacters)
		{
			const auto isNearer = [](const Candidate& a, const Candidate& b) { return std::tie(a.Distance, a.Animator, a.Proxy) < std::tie(b.Distance, b.Animator, b.Proxy); };
			const size_t found = m_Found.size();
			// The meshes of one animator are as near as the nearest of them, and are met together or not at all: a body without its
			// head would be worse than none. An animator without any mesh among the nearest c_MaxCharacters has no chance (those
			// that have one come before it, and are as many meshes or more), so only the others' meshes are put in order.
			std::nth_element(m_Found.begin(), m_Found.begin() + (c_MaxCharacters - 1), m_Found.end(), isNearer);
			m_NearestAnimators.clear();
			for (size_t index = 0; index < c_MaxCharacters; index++)
				m_NearestAnimators.push_back(m_Found[index].Animator);
			std::sort(m_NearestAnimators.begin(), m_NearestAnimators.end());
			m_NearestAnimators.erase(std::unique(m_NearestAnimators.begin(), m_NearestAnimators.end()), m_NearestAnimators.end());
			std::erase_if(m_Found, [this](const Candidate& candidate) { return !std::binary_search(m_NearestAnimators.begin(), m_NearestAnimators.end(), candidate.Animator); });
			std::sort(m_Found.begin(), m_Found.end(), [](const Candidate& a, const Candidate& b) { return std::tie(a.Animator, a.Distance) < std::tie(b.Animator, b.Distance); });
			for (size_t index = 1; index < m_Found.size(); index++)
			{
				if (m_Found[index].Animator == m_Found[index - 1].Animator)
					m_Found[index].Distance = m_Found[index - 1].Distance;
			}
			std::sort(m_Found.begin(), m_Found.end(), isNearer);
			if (m_Found.size() > c_MaxCharacters)
			{
				size_t count = c_MaxCharacters;
				while (count > 0 && m_Found[count - 1].Animator == m_Found[c_MaxCharacters].Animator)
					count--;
				// One of more meshes than are met at all has as many as fit.
				m_Found.resize(count > 0 ? count : c_MaxCharacters);
			}
			m_LeftOut = static_cast<uint32_t>(found - m_Found.size());
		}
		m_Chosen.clear();
		for (const Candidate& candidate : m_Found)
			m_Chosen.push_back(candidate.Proxy);
		m_Found.clear();
	}

	void RayTracingCharacters::Choose(const Frame& frame)
	{
		// What a share per frame would find late: a scene, a mesh or proxies that just came, and what a cut shows.
		const bool deferred = frame.SceneGPU->GetDeferredProxies() != 0;
		const bool all = std::exchange(m_ReadAll, false) || (m_Deferred && !deferred) || glm::distance(m_Camera, frame.Camera) > c_JumpMeters || m_Reach != frame.Reach
			|| m_MinAngle != frame.MinAngle || !std::equal(frame.MeshSlots.begin(), frame.MeshSlots.end(), m_ReadSlots.begin(), m_ReadSlots.end());
		m_Deferred = deferred;
		m_Camera = frame.Camera;
		m_Reach = frame.Reach;
		m_MinAngle = frame.MinAngle;
		if (ReadProxies(frame, all))
		{
			SelectNearest(frame);
		}
		else
		{
			m_Chosen.clear();
			for (const Character& character : m_Characters)
				m_Chosen.push_back(character.Proxy);
		}
		// The cycle may have found them frames ago.
		std::erase_if(m_Chosen, [&frame](uint32_t proxy)
		{
			float distance = 0.0f;
			return !IsInReach(frame, proxy, distance) || !IsSkinnedMesh(frame, frame.Scene->GetMeshSlot(proxy));
		});
		std::sort(m_Chosen.begin(), m_Chosen.end());
		m_Chosen.erase(std::unique(m_Chosen.begin(), m_Chosen.end()), m_Chosen.end());
		m_Stats.LeftOut = m_LeftOut;

		// Both ascend by proxy: what is chosen again stays what it is, unless its entity or its mesh is another by now.
		m_NextCharacters.clear();
		size_t before = 0;
		for (const uint32_t proxy : m_Chosen)
		{
			for (; before < m_Characters.size() && m_Characters[before].Proxy < proxy; before++)
				Release(m_Characters[before]);
			const uint32_t slot = frame.Scene->GetMeshSlot(proxy);
			const entt::entity entity = frame.Scene->GetEntity(proxy);
			if (before < m_Characters.size() && m_Characters[before].Proxy == proxy)
			{
				Character& known = m_Characters[before++];
				if (known.Entity == entity && known.MeshSlot == slot)
				{
					m_NextCharacters.push_back(std::move(known));
					continue;
				}
				Release(known);
			}
			Character& character = m_NextCharacters.emplace_back();
			character.Proxy = proxy;
			character.Entity = entity;
			character.MeshSlot = slot;
		}
		for (; before < m_Characters.size(); before++)
			Release(m_Characters[before]);
		m_Characters.swap(m_NextCharacters);
		m_NextCharacters.clear();
	}

	void RayTracingCharacters::MarkChangedPalettes(const RenderScene& scene)
	{
		const bool all = std::exchange(m_AllStale, false);
		for (Character& character : m_Characters)
		{
			const bool posed = (scene.GetProxyFlags(character.Proxy) & RenderProxyFlags::Skinned) != 0;
			const uint32_t palette = posed ? scene.GetPaletteFirst(character.Proxy) : VertexSkinJob::c_BindPose;
			const uint64_t version = posed ? scene.GetPaletteVersion(character.Proxy) : 0;
			character.Stale = character.Stale || all || palette != character.Palette || version != character.PaletteVersion;
			character.Palette = palette;
			character.PaletteVersion = version;
		}
	}

	void RayTracingCharacters::FollowMesh(Character& character, const Ref<Mesh>& mesh, GeometryPool& pool, AccelerationStructures& structures)
	{
		if (character.Source.lock() != mesh)
		{
			// Another object of the mesh, loaded anew: other vertices, other triangles.
			Release(character);
			Character fresh;
			fresh.Proxy = character.Proxy;
			fresh.Entity = character.Entity;
			fresh.MeshSlot = character.MeshSlot;
			fresh.Palette = character.Palette;
			fresh.PaletteVersion = character.PaletteVersion;
			fresh.Source = mesh;
			character = std::move(fresh);
		}
		character.Geometry = mesh->GetGeometryHandle();
		if (character.Posed == c_InvalidGeometry)
		{
			// The pool gives out vertices with indices only: the fewest there are, which nothing reads.
			character.PosedVertices = static_cast<uint32_t>(mesh->GetPositions().size());
			const GeometryPool::AllocateResult range = pool.Allocate(GeometryArena::Static, character.PosedVertices, 1, GeometryPool::c_NextFrame);
			character.Posed = range.Handle;
			character.Refused = range.Handle == c_InvalidGeometry && !range.Retry;
			if (range.Handle != c_InvalidGeometry)
				pool.SetUploading(range.Handle, false);
		}
		if (character.Structure == c_InvalidAccelerationStructure)
			character.Structure = structures.AddDynamic(fmt::format("character {} (mesh {})", static_cast<uint32_t>(character.Entity), static_cast<uint64_t>(mesh->Handle)));
	}

	void RayTracingCharacters::Prepare(const Frame& frame)
	{
		m_Jobs.clear();
		m_Planned.clear();
		m_States.clear();
		m_Geometries.clear();
		m_BuildCenters.clear();
		m_Builds.clear();
		m_BuildOwners.clear();
		m_Animators.clear();
		m_Stats = RayCharacterStats();
		m_Frames++;
		const Ref<GeometryPool> pool = m_Pool.lock();
		AccelerationStructures* structures = Renderer::GetAccelerationStructures();
		if (!pool || !structures)
			return;
		Choose(frame);
		if (m_PoolBuffers != pool->GetBufferVersion())
		{
			// The pool copied its buffers when it grew, perhaps before the GPU had run what the frame before wrote into them. The
			// binding set would keep the old ones for as long as nothing is posed.
			m_AllStale = true;
			ReleaseBindings();
		}
		m_PoolBuffers = pool->GetBufferVersion();
		MarkChangedPalettes(*frame.Scene);

		const std::span<const RenderData::InstanceData> instances = frame.Scene->GetInstances();
		const std::span<const RenderData::AffineTransform> palettes = frame.Scene->GetPalette();
		const auto gatherCenters = [&palettes](const Character& character, const Mesh& mesh, std::vector<glm::vec3>& outCenters)
		{
			GatherJointCenters(*mesh.GetSkinBinding(), character.Palette == VertexSkinJob::c_BindPose ? nullptr : &palettes[character.Palette], outCenters);
		};
		uint32_t resolvedSlot = ~0u;
		Ref<Mesh> mesh; // Of resolvedSlot, as a crowd shows few meshes; null: not what the frame draws, if there is any
		for (size_t index = 0; index < m_Characters.size(); index++)
		{
			Character& character = m_Characters[index];
			if (const entt::entity animator = frame.Scene->GetSkinAnimator(character.Proxy); animator != entt::null)
				m_Animators.push_back(animator);
			if (resolvedSlot != character.MeshSlot)
			{
				resolvedSlot = character.MeshSlot;
				mesh = frame.Assets->Resolve<Mesh>(frame.Scene->GetMeshHandle(resolvedSlot), AssetPriority::Low);
				const GeometryHandle drawn = frame.SceneGPU->GetMeshTableEntry(resolvedSlot) & ~RenderData::c_CullMeshSkinnedArena;
				if (mesh && (!mesh->IsSkinned() || !mesh->GetGeometry() || mesh->GetGeometryHandle() != drawn))
					mesh = nullptr;
			}
			if (mesh)
				FollowMesh(character, mesh, *pool, *structures);
			character.Current = mesh != nullptr;
			if (!mesh)
				continue;

			CharacterBuildState& build = character.Build;
			const float scale = RaySceneUsage::GetDetailScale(instances[frame.Scene->GetFirstInstance(character.Proxy)].World);
			if (character.Scale != scale || character.LevelError != frame.LevelError)
			{
				character.Scale = scale;
				character.LevelError = frame.LevelError;
				character.Level = MeshAccelerationStructures::ChooseLevel(*mesh, scale > 0.0f ? frame.LevelError / scale : 0.0f);
				build.Triangles = MeshAccelerationStructures::CountTriangles(*mesh, character.Level);
			}
			if (character.Posed == c_InvalidGeometry || build.Triangles == 0 || structures->GetState(character.Structure) == AccelerationStructureState::Failed)
				continue;
			build.Built = structures->GetAddress(character.Structure) != 0;
			build.Moved = character.Stale || character.Behind;
			build.OtherLevel = build.Built && character.Level != character.BuiltLevel;
			build.Short = m_Frames < character.ShortUntil;
			build.FramesSinceBuild++;
			build.FramesRefitted += build.FramesRefitted > 0 ? 1 : 0;
			if (build.Built && build.Moved && (m_Frames + character.Proxy) % c_DriftFrames == 0)
			{
				m_Centers.clear();
				gatherCenters(character, *mesh, m_Centers);
				build.Drift = MeasurePoseDrift(character.BuiltCenters, m_Centers, glm::length(mesh->GetBounds().GetSize()));
			}
			m_Planned.push_back({ index, mesh.get() }); // The frame's resolve cache holds the mesh
			m_States.push_back(build);
		}
		std::sort(m_Animators.begin(), m_Animators.end());
		m_Animators.erase(std::unique(m_Animators.begin(), m_Animators.end()), m_Animators.end());

		m_Work.assign(m_States.size(), CharacterWork::None);
		PlanCharacterWork(m_States, m_Work);
		for (size_t index = 0; index < m_Planned.size(); index++)
		{
			Character& character = m_Characters[m_Planned[index].Owner];
			const Mesh& source = *m_Planned[index].Source;
			const CharacterWork work = m_Work[index];
			if (work == CharacterWork::None || work == CharacterWork::Wait)
				continue;
			const uint32_t firstVertex = pool->Find(character.Posed)->FirstVertex;
			if (character.Stale)
			{
				m_Jobs.push_back({ source.GetGeometry()->FirstVertex, firstVertex, static_cast<uint32_t>(source.GetPositions().size()), character.Palette });
				character.Behind = true;
			}
			const bool refit = work == CharacterWork::Refit;
			BuildOwner& owner = m_BuildOwners.emplace_back();
			owner.Owner = m_Planned[index].Owner;
			owner.FirstGeometry = m_Geometries.size();
			MeshAccelerationStructures::DescribeAt(source, refit ? character.BuiltLevel : character.Level, *pool, firstVertex, m_Geometries);
			owner.GeometryCount = m_Geometries.size() - owner.FirstGeometry;
			owner.FirstCenter = m_BuildCenters.size();
			if (!refit)
				gatherCenters(character, source, m_BuildCenters);
			owner.CenterCount = m_BuildCenters.size() - owner.FirstCenter;
			m_Builds.push_back({ character.Structure, {}, refit });
		}
		for (size_t index = 0; index < m_Builds.size(); index++)
			m_Builds[index].Geometries = std::span<const AccelerationGeometry>(m_Geometries).subspan(m_BuildOwners[index].FirstGeometry, m_BuildOwners[index].GeometryCount);
	}

	bool RayTracingCharacters::Record(nvrhi::ICommandList* commandList, const RenderSceneGPU& sceneGPU)
	{
		m_Entries.clear();
		m_HasLevels = false;
		m_Moved = !m_Jobs.empty();
		const Ref<GeometryPool> pool = m_Pool.lock();
		AccelerationStructures* structures = Renderer::GetAccelerationStructures();
		if (!pool || !structures)
			return true;
		if (!m_Jobs.empty())
		{
			const nvrhi::BindingSetDesc desc = VertexSkinning::DescribeBindings(*pool, sceneGPU.GetPaletteBuffer());
			if (!m_BindingSet || *m_BindingSet->getDesc() != desc)
			{
				nvrhi::BindingSetHandle created = m_Device->createBindingSet(desc, m_Skinning->GetLayout());
				if (!created)
					return false;
				ReleaseBindings();
				m_BindingSet = created;
			}
			m_Skinning->Record(commandList, *pool, m_BindingSet, m_Jobs);
		}
		structures->RecordDynamic(commandList, m_Builds);
		for (size_t index = 0; index < m_Builds.size(); index++)
		{
			const BuildOwner& owner = m_BuildOwners[index];
			Character& character = m_Characters[owner.Owner];
			const AccelerationStructures::DynamicBuild& build = m_Builds[index];
			character.Stale = false; // Its vertices were posed above, whatever became of the structure
			if (!build.Done)
			{
				// It goes on with the structure it has, if any, and with refits of that, until there may be memory for another.
				character.ShortUntil = m_Frames + AccelerationStructures::c_RetryFrames;
				continue;
			}
			m_Moved = m_Moved || character.Behind;
			character.Behind = false;
			if (build.Refit)
			{
				character.Build.FramesRefitted = std::max(character.Build.FramesRefitted, 1u);
				m_Stats.Refits++;
				continue;
			}
			character.BuiltLevel = character.Level;
			character.BuiltTriangles = character.Build.Triangles;
			const auto centers = m_BuildCenters.begin() + static_cast<ptrdiff_t>(owner.FirstCenter);
			character.BuiltCenters.assign(centers, centers + static_cast<ptrdiff_t>(owner.CenterCount));
			character.Build.FramesSinceBuild = 0;
			character.Build.FramesRefitted = 0;
			character.Build.Drift = 0.0f;
			m_Stats.Builds++;
		}
		m_Stats.Skinned = static_cast<uint32_t>(m_Jobs.size());

		for (const Character& character : m_Characters)
		{
			const GeometryAllocation* posed = pool->Find(character.Posed);
			if (posed)
				m_Stats.VertexBytes += GeometryPool::GetAllocationBytes(GeometryArena::Static, character.PosedVertices, posed->IndexCount);
			if (!character.Current)
				continue;
			const uint64_t address = structures->GetAddress(character.Structure);
			if (!posed || address == 0)
			{
				// Without triangles, or refused by the pool or the device: nothing to wait for.
				if (character.Build.Triangles > 0 && !character.Refused && structures->GetState(character.Structure) == AccelerationStructureState::Waiting)
					m_Stats.Waiting++;
				continue;
			}
			RenderData::RayCharacter& entry = m_Entries.emplace_back();
			entry.Proxy = character.Proxy;
			entry.AddressLow = static_cast<uint32_t>(address);
			entry.AddressHigh = static_cast<uint32_t>(address >> 32);
			entry.Geometry = character.Geometry;
			entry.FirstVertex = posed->FirstVertex;
			entry.Level = character.BuiltLevel;
			m_HasLevels = m_HasLevels || character.BuiltLevel > 0;
			m_Stats.Characters++;
			m_Stats.Triangles += character.BuiltTriangles;
		}
		return true;
	}

}
