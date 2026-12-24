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
#include <cmath>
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

		// Where the joints' parts of the mesh are in a pose (null: the bind pose), of the joints that move any vertex.
		void GatherJointCenters(const MeshSkinBinding& skin, const RenderData::AffineTransform* palette, std::vector<glm::vec3>& outCenters)
		{
			outCenters.clear();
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

		uint32_t CountTriangles(std::span<const AccelerationGeometry> geometries)
		{
			uint32_t triangles = 0;
			for (const AccelerationGeometry& geometry : geometries)
				triangles += geometry.IndexCount / 3;
			return triangles;
		}

	}

	void PlanCharacterWork(std::span<const CharacterBuildState> states, std::span<CharacterWork> outWork)
	{
		uint32_t builds = 0;
		uint64_t triangles = 0;
		std::vector<std::pair<float, size_t>> overdue; // How much, and the state's place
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
			float urgency = state.OtherLevel ? 1.0f : 0.0f;
			// One that was never refitted is as good as new, however old.
			if (state.RefitsSinceBuild > 0 || state.Moved)
			{
				urgency = std::max(urgency, static_cast<float>(state.FramesSinceBuild) / static_cast<float>(c_CharacterRebuildFrames));
				if (state.FramesSinceBuild >= c_CharacterMinRebuildFrames)
					urgency = std::max(urgency, state.Drift / c_CharacterMaxDrift);
			}
			if (urgency >= 1.0f)
				overdue.emplace_back(urgency, index);
		}
		std::stable_sort(overdue.begin(), overdue.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		uint32_t rebuilds = 0;
		uint64_t rebuildTriangles = 0;
		for (const std::pair<float, size_t>& candidate : overdue)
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

	RayTracingCharacters::RayTracingCharacters(nvrhi::IDevice* device, Ref<const VertexSkinning> skinning, std::string name)
		: m_Device(device), m_Name(std::move(name)), m_Skinning(std::move(skinning)), m_Pool(Renderer::GetGeometryPool())
	{
	}

	RayTracingCharacters::~RayTracingCharacters()
	{
		Reset();
	}

	void RayTracingCharacters::CollectResources(std::vector<nvrhi::ResourceHandle>& resources) const
	{
		if (m_BindingSet)
			resources.emplace_back(m_BindingSet.Get());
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

	void RayTracingCharacters::Reset()
	{
		for (Character& character : m_Characters)
			Release(character);
		m_Characters.clear();
		m_Entries.clear();
		m_AllStale = true;
	}

	void RayTracingCharacters::FollowClone(const RenderScene& clone)
	{
		for (Character& character : m_Characters)
		{
			if (character.Proxy < clone.GetProxyCapacity())
				character.Entity = clone.GetEntity(character.Proxy);
		}
		m_AllStale = true;
	}

	bool RayTracingCharacters::IsInReach(const Frame& frame, uint32_t proxy, float& outDistance)
	{
		const AABB& bounds = frame.Scene->GetWorldBounds(proxy);
		const glm::vec3 extents = (bounds.Max - bounds.Min) * 0.5f;
		const glm::vec3 center(glm::dvec3(bounds.Min) + glm::dvec3(extents) - frame.Camera);
		outDistance = glm::length(glm::max(glm::abs(center) - extents, glm::vec3(0.0f)));
		if (frame.Reach > 0.0f && outDistance > frame.Reach)
			return false;
		return !(glm::length(extents) < frame.MinAngle * outDistance);
	}

	void RayTracingCharacters::Choose(const Frame& frame)
	{
		const auto isMet = [this](uint32_t proxy)
		{
			const auto found = std::lower_bound(m_Characters.begin(), m_Characters.end(), proxy, [](const Character& character, uint32_t value) { return character.Proxy < value; });
			return found != m_Characters.end() && found->Proxy == proxy;
		};
		constexpr uint32_t wanted = RenderProxyFlags::Active | RenderProxyFlags::Indexed;
		m_Candidates.clear();
		for (const uint32_t slot : frame.MeshSlots)
		{
			const uint32_t entry = frame.SceneGPU->GetMeshTableEntry(slot);
			if ((entry & RenderData::c_CullMeshSkinnedArena) == 0 || (entry & ~RenderData::c_CullMeshSkinnedArena) == c_InvalidGeometry)
				continue;
			for (const uint32_t proxy : frame.Scene->GetMeshUsers(slot))
			{
				float distance = 0.0f;
				if ((frame.Scene->GetProxyFlags(proxy) & wanted) != wanted || frame.Scene->GetInstanceCount(proxy) == 0 || !frame.SceneGPU->IsResident(proxy)
					|| !IsInReach(frame, proxy, distance))
					continue;
				const entt::entity animator = frame.Scene->GetSkinAnimator(proxy);
				m_Candidates.push_back({ isMet(proxy) ? distance * c_KeepNearer : distance, animator != entt::null ? animator : frame.Scene->GetEntity(proxy), proxy });
			}
		}
		m_Stats.LeftOut = 0;
		if (m_Candidates.size() > c_MaxCharacters)
		{
			// The meshes of one animator are as near as the nearest of them, and are met together or not at all: a body without its
			// head would be worse than none.
			std::sort(m_Candidates.begin(), m_Candidates.end(), [](const Candidate& a, const Candidate& b) { return std::tie(a.Animator, a.Distance) < std::tie(b.Animator, b.Distance); });
			for (size_t index = 1; index < m_Candidates.size(); index++)
			{
				if (m_Candidates[index].Animator == m_Candidates[index - 1].Animator)
					m_Candidates[index].Distance = m_Candidates[index - 1].Distance;
			}
			std::sort(m_Candidates.begin(), m_Candidates.end(),
				[](const Candidate& a, const Candidate& b) { return std::tie(a.Distance, a.Animator, a.Proxy) < std::tie(b.Distance, b.Animator, b.Proxy); });
			size_t count = c_MaxCharacters;
			while (count > 0 && m_Candidates[count - 1].Animator == m_Candidates[c_MaxCharacters].Animator)
				count--;
			// One of more meshes than are met at all has as many as fit.
			count = count > 0 ? count : c_MaxCharacters;
			m_Stats.LeftOut = static_cast<uint32_t>(m_Candidates.size() - count);
			m_Candidates.resize(count);
		}
		m_Chosen.clear();
		for (const Candidate& candidate : m_Candidates)
			m_Chosen.push_back(candidate.Proxy);
		std::sort(m_Chosen.begin(), m_Chosen.end());

		// Both ascend by proxy: what is chosen again stays what it is, unless its entity or its mesh is another by now.
		std::vector<Character> characters;
		characters.reserve(m_Chosen.size());
		size_t before = 0;
		for (const uint32_t proxy : m_Chosen)
		{
			for (; before < m_Characters.size() && m_Characters[before].Proxy < proxy; before++)
				Release(m_Characters[before]);
			const uint32_t slot = frame.Scene->GetMeshSlot(proxy);
			const GeometryHandle source = frame.SceneGPU->GetMeshTableEntry(slot) & ~RenderData::c_CullMeshSkinnedArena;
			const entt::entity entity = frame.Scene->GetEntity(proxy);
			if (before < m_Characters.size() && m_Characters[before].Proxy == proxy)
			{
				Character& known = m_Characters[before++];
				if (known.Entity == entity && known.MeshSlot == slot && known.Source == source)
				{
					characters.push_back(std::move(known));
					continue;
				}
				Release(known);
			}
			Character& character = characters.emplace_back();
			character.Proxy = proxy;
			character.Entity = entity;
			character.MeshSlot = slot;
			character.Source = source;
		}
		for (; before < m_Characters.size(); before++)
			Release(m_Characters[before]);
		m_Characters = std::move(characters);
	}

	void RayTracingCharacters::MarkChangedPalettes(const RenderScene& scene)
	{
		m_PaletteRanges.clear();
		const bool all = std::exchange(m_AllStale, false) || !scene.GetPaletteChanges(m_PaletteVersion, m_PaletteRanges);
		m_PaletteVersion = scene.GetPaletteVersion();
		std::sort(m_PaletteRanges.begin(), m_PaletteRanges.end());
		for (Character& character : m_Characters)
		{
			const bool posed = (scene.GetProxyFlags(character.Proxy) & RenderProxyFlags::Skinned) != 0;
			const uint32_t palette = posed ? scene.GetPaletteFirst(character.Proxy) : VertexSkinJob::c_BindPose;
			bool changed = all || palette != character.Palette;
			if (!changed && posed)
			{
				// Changes are of whole palettes.
				const auto found = std::lower_bound(m_PaletteRanges.begin(), m_PaletteRanges.end(), std::pair<uint32_t, uint32_t>(palette, 0u));
				changed = found != m_PaletteRanges.end() && found->first < palette + scene.GetPaletteCount(character.Proxy);
			}
			character.Palette = palette;
			character.Stale = character.Stale || changed;
		}
	}

	void RayTracingCharacters::Prepare(const Frame& frame)
	{
		m_Jobs.clear();
		m_Geometries.clear();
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
		// The pool copied its buffers when it grew, perhaps before the GPU had run what the frame before wrote into them.
		if (m_PoolBuffers != pool->GetBufferVersion())
			m_AllStale = true;
		m_PoolBuffers = pool->GetBufferVersion();
		MarkChangedPalettes(*frame.Scene);

		const std::span<const RenderData::InstanceData> instances = frame.Scene->GetInstances();
		const std::span<const RenderData::AffineTransform> palettes = frame.Scene->GetPalette();
		const auto gatherCenters = [&](const Character& character, const Mesh& mesh)
		{
			GatherJointCenters(*mesh.GetSkinBinding(), character.Palette == VertexSkinJob::c_BindPose ? nullptr : &palettes[character.Palette], m_Centers);
		};
		std::vector<Ref<Mesh>> meshes(m_Characters.size()); // Null: nothing is done for the character in this frame
		std::vector<size_t> planned;
		m_States.clear();
		for (size_t index = 0; index < m_Characters.size(); index++)
		{
			Character& character = m_Characters[index];
			if (const entt::entity animator = frame.Scene->GetSkinAnimator(character.Proxy); animator != entt::null)
				m_Animators.push_back(animator);
			const Ref<Mesh> mesh = frame.Assets->Resolve<Mesh>(frame.Scene->GetMeshHandle(character.MeshSlot), AssetPriority::Low);
			if (!mesh || !mesh->IsSkinned() || !mesh->GetGeometry() || mesh->GetGeometryHandle() != character.Source)
				continue;
			const uint32_t vertices = static_cast<uint32_t>(mesh->GetPositions().size());
			if (character.Posed == c_InvalidGeometry)
			{
				// The pool gives out vertices with indices only: the fewest there are, which nothing reads.
				character.Posed = pool->Allocate(GeometryArena::Static, vertices, 1, GeometryPool::c_NextFrame).Handle;
				pool->SetUploading(character.Posed, false);
			}
			if (character.Structure == c_InvalidAccelerationStructure)
				character.Structure = structures->AddDynamic(fmt::format("character {} (mesh {})", static_cast<uint32_t>(character.Entity),
					static_cast<uint64_t>(mesh->Handle)));

			const float scale = RaySceneUsage::GetDetailScale(instances[frame.Scene->GetFirstInstance(character.Proxy)].World);
			if (character.Scale != scale || character.LevelError != frame.LevelError)
			{
				character.Scale = scale;
				character.LevelError = frame.LevelError;
				character.Level = MeshAccelerationStructures::ChooseLevel(*mesh, scale > 0.0f ? frame.LevelError / scale : 0.0f);
			}
			std::vector<AccelerationGeometry> geometries;
			MeshAccelerationStructures::DescribeAt(*mesh, character.Level, *pool, 0, geometries);
			CharacterBuildState& build = character.Build;
			build.Triangles = CountTriangles(geometries);
			if (character.Posed == c_InvalidGeometry || build.Triangles == 0 || structures->GetState(character.Structure) == AccelerationStructureState::Failed)
				continue;
			build.Built = structures->GetAddress(character.Structure) != 0;
			build.Moved = character.Stale || character.Behind;
			build.OtherLevel = build.Built && character.Level != character.BuiltLevel;
			build.FramesSinceBuild++;
			if (build.Built && build.Moved && (m_Frames + character.Proxy) % c_DriftFrames == 0)
			{
				gatherCenters(character, *mesh);
				build.Drift = MeasurePoseDrift(character.BuiltCenters, m_Centers, glm::length(mesh->GetBounds().GetSize()));
			}
			meshes[index] = mesh;
			planned.push_back(index);
			m_States.push_back(build);
		}
		std::sort(m_Animators.begin(), m_Animators.end());
		m_Animators.erase(std::unique(m_Animators.begin(), m_Animators.end()), m_Animators.end());

		m_Work.assign(m_States.size(), CharacterWork::None);
		PlanCharacterWork(m_States, m_Work);
		m_Geometries.reserve(planned.size()); // The builds point into them
		for (size_t index = 0; index < planned.size(); index++)
		{
			Character& character = m_Characters[planned[index]];
			const Mesh& mesh = *meshes[planned[index]];
			const CharacterWork work = m_Work[index];
			if (work == CharacterWork::None || work == CharacterWork::Wait)
				continue;
			const uint32_t firstVertex = pool->Find(character.Posed)->FirstVertex;
			if (character.Stale)
			{
				m_Jobs.push_back({ mesh.GetGeometry()->FirstVertex, firstVertex, static_cast<uint32_t>(mesh.GetPositions().size()), character.Palette });
				character.Behind = true;
			}
			const bool refit = work == CharacterWork::Refit;
			MeshAccelerationStructures::DescribeAt(mesh, refit ? character.BuiltLevel : character.Level, *pool, firstVertex, m_Geometries.emplace_back());
			m_Builds.push_back({ character.Structure, m_Geometries.back(), refit });
			m_BuildOwners.push_back(planned[index]);
			if (!refit)
			{
				gatherCenters(character, mesh);
				character.BuiltCenters = m_Centers;
			}
		}
	}

	bool RayTracingCharacters::Record(nvrhi::ICommandList* commandList, const RenderSceneGPU& sceneGPU)
	{
		m_Entries.clear();
		m_HasLevels = false;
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
				if (m_BindingSet)
					Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(m_BindingSet.Get()) });
				m_BindingSet = created;
			}
			m_Skinning->Record(commandList, *pool, m_BindingSet, m_Jobs);
		}
		structures->RecordDynamic(commandList, m_Builds);
		for (size_t index = 0; index < m_Builds.size(); index++)
		{
			Character& character = m_Characters[m_BuildOwners[index]];
			const AccelerationStructures::DynamicBuild& build = m_Builds[index];
			character.Stale = false; // Its vertices were posed above, whatever became of the structure
			if (!build.Done)
			{
				// Without the memory for another level it goes on with the one it has.
				character.Level = character.Build.Built ? character.BuiltLevel : character.Level;
				continue;
			}
			character.Behind = false;
			if (build.Refit)
			{
				character.Build.RefitsSinceBuild++;
				m_Stats.Refits++;
				continue;
			}
			character.BuiltLevel = character.Level;
			character.Build.FramesSinceBuild = 0;
			character.Build.RefitsSinceBuild = 0;
			character.Build.Drift = 0.0f;
			m_Stats.Builds++;
		}
		m_Stats.Skinned = static_cast<uint32_t>(m_Jobs.size());

		for (const Character& character : m_Characters)
		{
			const GeometryAllocation* posed = pool->Find(character.Posed);
			if (posed)
				m_Stats.VertexBytes += GeometryPool::GetAllocationBytes(GeometryArena::Static, posed->VertexCount, posed->IndexCount);
			const uint64_t address = structures->GetAddress(character.Structure);
			if (!posed || address == 0)
			{
				// Not uploaded, without triangles or refused by the device: nothing to wait for (the mesh is, by whoever asks for it).
				if (character.Build.Triangles > 0 && structures->GetState(character.Structure) == AccelerationStructureState::Waiting)
					m_Stats.Waiting++;
				continue;
			}
			RenderData::RayCharacter& entry = m_Entries.emplace_back();
			entry.Proxy = character.Proxy;
			entry.AddressLow = static_cast<uint32_t>(address);
			entry.AddressHigh = static_cast<uint32_t>(address >> 32);
			entry.Geometry = character.Source;
			entry.FirstVertex = posed->FirstVertex;
			entry.Level = character.BuiltLevel;
			m_HasLevels = m_HasLevels || character.BuiltLevel > 0;
			m_Stats.Characters++;
			m_Stats.Triangles += character.Build.Triangles;
		}
		return true;
	}

}
