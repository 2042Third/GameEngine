// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Instance.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"

#include "Strata/Animation/RootMotion.h"
#include "Strata/Animation/Skeleton.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace Strata
{

	AnimationGraphInstance::AnimationGraphInstance(Ref<const AnimationGraphDefinition> definition, Ref<const Skeleton> skeleton, std::span<const Ref<Asset>> resources,
		Ref<const AnimationGraphBinding> binding)
		: m_Definition(std::move(definition)), m_Skeleton(std::move(skeleton)), m_Binding(std::move(binding)), m_Probes(m_Definition ? m_Definition->GetProbeCapacity() : 0)
	{
		ST_CORE_ASSERT(m_Definition && m_Skeleton, "An animation graph instance needs a definition and a skeleton");
		if (!m_Binding)
			m_Binding = AnimationGraphBinding::Create(*m_Definition, m_Skeleton);
		// Resources beyond the definition's are ignored; missing ones stay null (nodes get null for them).
		m_Resources.resize(m_Definition->GetResources().size());
		std::copy_n(resources.begin(), std::min(resources.size(), m_Resources.size()), m_Resources.begin());
		for (const AnimationParameterDefinition& parameter : m_Definition->GetParameters())
			m_Parameters.push_back(parameter.Default);
		m_Tasks.SetCapacity(m_Definition->GetTaskCapacity());
		m_ActiveNodes.reserve(m_Definition->GetNodes().size());

		m_Context.Definition = m_Definition.get();
		m_Context.AnimatedSkeleton = m_Skeleton.get();
		m_Context.Parameters = m_Parameters;
		m_Context.Binding = m_Binding.get();
		m_Context.Tasks = &m_Tasks;
		m_Context.Events = &m_Events;
		m_Context.Probes = &m_Probes;
		m_Context.ActiveNodes = &m_ActiveNodes;
		m_CachedPoses.Prepare(m_Skeleton->GetJointCount(), m_Definition->GetCachedPoseCapacity());
		m_Context.CachedPoses = &m_CachedPoses;

		m_Memory = static_cast<std::byte*>(::operator new(std::max<size_t>(m_Definition->GetInstanceSize(), 1), std::align_val_t(m_Definition->GetInstanceAlignment())));
		m_Nodes.reserve(m_Definition->GetNodes().size());
		if (!m_Binding->IsFor(*m_Definition, *m_Skeleton))
		{
			DestroyNodes();
			return;
		}
		for (const AnimationNodeDefinition& node : m_Definition->GetNodes())
		{
			// Every input of the node is constructed already: nodes come in dependency order.
			const AnimationNodeInstantiation instantiation { *m_Definition, node, m_Nodes, *m_Skeleton, *m_Binding, m_Resources };
			GraphNode* created = node.Descriptor->Instantiate(m_Memory + node.InstanceOffset, instantiation);
			ST_CORE_ASSERT(!created || created->GetValueType() == node.Descriptor->Output, "Animation node type '{}' makes nodes of another output type",
				node.Descriptor->Name);
			if (!created || created->GetValueType() != node.Descriptor->Output)
			{
				if (created)
					created->~GraphNode();
				DestroyNodes();
				return;
			}
			m_Nodes.push_back(created);
		}
		m_Context.Nodes = m_Nodes;
		m_Valid = m_Definition->GetRootNode() != c_NoGraphNode;
		for (size_t index = 0; index < m_Nodes.size(); index++)
		{
			std::string problem = m_Nodes[index]->DescribeProblem();
			if (!problem.empty())
				m_Problems.push_back(AnimationGraphNodeProblem { static_cast<GraphNodeIndex>(index), std::move(problem) });
		}
		for (GraphNodeIndex persistent : m_Definition->GetPersistentNodes())
			m_Nodes[static_cast<size_t>(persistent)]->Initialize(m_Context);
	}

	AnimationGraphInstance::~AnimationGraphInstance()
	{
		if (m_Valid)
		{
			GraphNode* root = m_Nodes[static_cast<size_t>(m_Definition->GetRootNode())];
			if (root->IsInitialized())
				root->Shutdown(m_Context);
			for (GraphNodeIndex persistent : m_Definition->GetPersistentNodes())
				m_Nodes[static_cast<size_t>(persistent)]->Shutdown(m_Context);
		}
		DestroyNodes();
	}

	void AnimationGraphInstance::DestroyNodes()
	{
		for (auto node = m_Nodes.rbegin(); node != m_Nodes.rend(); ++node)
			(*node)->~GraphNode();
		m_Nodes.clear();
		if (m_Memory)
			::operator delete(m_Memory, std::align_val_t(m_Definition->GetInstanceAlignment()));
		m_Memory = nullptr;
		m_Valid = false;
	}

	bool AnimationGraphInstance::SetFloat(uint32_t parameter, float value)
	{
		const std::span<const AnimationParameterDefinition> parameters = m_Definition->GetParameters();
		if (parameter >= parameters.size() || parameters[parameter].Type != GraphParameterType::Float || !std::isfinite(value))
			return false;
		m_Parameters[parameter].Float = value;
		return true;
	}

	bool AnimationGraphInstance::SetBool(uint32_t parameter, bool value)
	{
		const std::span<const AnimationParameterDefinition> parameters = m_Definition->GetParameters();
		if (parameter >= parameters.size() || (parameters[parameter].Type != GraphParameterType::Bool && parameters[parameter].Type != GraphParameterType::Trigger))
			return false;
		m_Parameters[parameter].Bool = value;
		return true;
	}

	bool AnimationGraphInstance::SetID(uint32_t parameter, AnimationID value)
	{
		const std::span<const AnimationParameterDefinition> parameters = m_Definition->GetParameters();
		if (parameter >= parameters.size() || parameters[parameter].Type != GraphParameterType::ID)
			return false;
		m_Parameters[parameter].ID = value;
		return true;
	}

	bool AnimationGraphInstance::SetVector(uint32_t parameter, const glm::vec3& value)
	{
		const std::span<const AnimationParameterDefinition> parameters = m_Definition->GetParameters();
		if (parameter >= parameters.size() || parameters[parameter].Type != GraphParameterType::Vector || !std::isfinite(value.x) || !std::isfinite(value.y)
			|| !std::isfinite(value.z))
			return false;
		m_Parameters[parameter].Vector = value;
		return true;
	}

	bool AnimationGraphInstance::SetTarget(uint32_t parameter, const AnimationTarget& value)
	{
		const std::span<const AnimationParameterDefinition> parameters = m_Definition->GetParameters();
		if (parameter >= parameters.size() || parameters[parameter].Type != GraphParameterType::Target)
			return false;
		m_Parameters[parameter].Target = value;
		return true;
	}

	void AnimationGraphInstance::ResetParameters()
	{
		const std::span<const AnimationParameterDefinition> parameters = m_Definition->GetParameters();
		for (size_t index = 0; index < parameters.size(); index++)
			m_Parameters[index] = parameters[index].Default;
	}

	PoseNodeResult AnimationGraphInstance::Update(float deltaTime, const AnimationTransform& worldTransform)
	{
		// The last update's tasks have run: what its nodes destroyed is free now.
		m_CachedPoses.ReleaseDestroyed();
		m_Tasks.Reset();
		m_Events.Reset();
		m_Probes.Reset();
		m_ActiveNodes.clear();
		m_PrePhysicsRan = false;
		m_PostPhysicsPending = false;
		m_LastResult = PoseNodeResult();
		if (!m_Valid)
			return m_LastResult;

		m_Context.UpdateID++;
		if (m_Debugging)
			std::copy(m_Parameters.begin(), m_Parameters.end(), m_UpdateParameters.begin());
		m_Context.DeltaTime = std::isfinite(deltaTime) ? deltaTime : 0.0f;
		m_Context.WorldTransform = worldTransform;
		m_Context.WorldTransformInverse = worldTransform.GetInverse();
		m_Context.Branch = BranchState::Active;
		m_Context.Layer = nullptr;

		PoseNode* root = static_cast<PoseNode*>(m_Nodes[static_cast<size_t>(m_Definition->GetRootNode())]);
		if (!root->IsInitialized())
			root->Initialize(m_Context, m_StartTime);
		m_LastResult = root->Update(m_Context);
		return m_LastResult;
	}

	SyncTrackTime AnimationGraphInstance::GetRootTime() const
	{
		if (!m_Valid)
			return SyncTrackTime();
		const PoseNode* root = static_cast<const PoseNode*>(m_Nodes[static_cast<size_t>(m_Definition->GetRootNode())]);
		if (!root->IsInitialized())
			return SyncTrackTime();
		return root->GetSyncTrack().GetTime(root->GetCurrentTime());
	}

	PoseTaskStageContext AnimationGraphInstance::MakeStageContext(const AnimationTransform& worldTransform)
	{
		PoseTaskStageContext context;
		context.AnimatedSkeleton = m_Skeleton.get();
		context.Binding = m_Binding.get();
		context.DeltaTime = m_Context.DeltaTime;
		context.WorldTransform = worldTransform;
		context.WorldTransformInverse = worldTransform.GetInverse();
		context.ProbeResults = m_Probes.GetResults();
		context.CachedPoses = &m_CachedPoses;
		return context;
	}

	PoseTaskStatus AnimationGraphInstance::ExecutePrePhysicsTasks(PoseBufferPool& pool, std::span<JointPose> outPose)
	{
		// Already ran: the waiting tasks' inputs are in the instance's pool, not in this one.
		if (m_PostPhysicsPending)
			return PoseTaskStatus::PostPhysicsPending;
		pool.Prepare(m_Skeleton->GetJointCount(), m_Definition->GetPoseBufferCount());
		const PoseTaskStageContext context = MakeStageContext(m_Context.WorldTransform);
		const PoseTaskStatus status = m_Tasks.Execute(PoseTaskStage::PrePhysics, pool, context, outPose);
		m_PrePhysicsRan = true;
		m_PostPhysicsPending = status == PoseTaskStatus::PostPhysicsPending;
		// The worker's pool serves the next animator now: what the waiting tasks read moves into this instance's pool.
		if (m_PostPhysicsPending)
			m_Tasks.MovePendingResults(pool, m_PostPhysicsPool);
		return status;
	}

	PoseTaskStatus AnimationGraphInstance::ExecutePostPhysicsTasks(const AnimationTransform& worldTransform, std::span<JointPose> outPose)
	{
		if (!m_PrePhysicsRan)
			m_PostPhysicsPool.Prepare(m_Skeleton->GetJointCount(), m_Definition->GetPoseBufferCount());
		const PoseTaskStageContext context = MakeStageContext(worldTransform);
		const PoseTaskStatus status = m_Tasks.Execute(PoseTaskStage::PostPhysics, m_PostPhysicsPool, context, outPose);
		m_PrePhysicsRan = true;
		m_PostPhysicsPending = false;
		return status;
	}

	void AnimationGraphInstance::SetRootMotion(const RootMotionSetup* setup)
	{
		m_Context.RootMotion = setup && setup->IsFor(*m_Skeleton) ? setup : nullptr;
	}

	GraphNode* AnimationGraphInstance::GetNode(GraphNodeIndex index) const
	{
		if (index < 0 || static_cast<size_t>(index) >= m_Nodes.size())
			return nullptr;
		return m_Nodes[static_cast<size_t>(index)];
	}

	bool AnimationGraphInstance::ReadNodeValue(GraphNodeIndex index, GraphParameterValue& outValue)
	{
		GraphNode* node = GetNode(index);
		if (!m_Valid || !node || !node->IsNodeActive(m_Context.UpdateID))
			return false;
		// Nodes cache their value for the update they were updated in, so this reads what the update computed; parameter
		// nodes track themselves active on every read, which must not add to the update's list.
		const GraphValueType type = node->GetValueType();
		if (type != GraphValueType::Bool && type != GraphValueType::ID && type != GraphValueType::Float && type != GraphValueType::Vector
			&& type != GraphValueType::Target)
			return false;
		const size_t activeNodes = m_ActiveNodes.size();
		// Nodes that cache nothing read the parameters the update began with (they only read them here: triggers are consumed
		// while nodes update, never while their values are read).
		const std::span<GraphParameterValue> parameters = m_Context.Parameters;
		if (m_Debugging)
			m_Context.Parameters = m_UpdateParameters;
		ValueNode& value = static_cast<ValueNode&>(*node);
		switch (type)
		{
			case GraphValueType::Bool: outValue.Bool = value.GetValue<bool>(m_Context); break;
			case GraphValueType::ID: outValue.ID = value.GetValue<AnimationID>(m_Context); break;
			case GraphValueType::Float: outValue.Float = value.GetValue<float>(m_Context); break;
			case GraphValueType::Vector: outValue.Vector = value.GetValue<glm::vec3>(m_Context); break;
			case GraphValueType::Target: outValue.Target = value.GetValue<AnimationTarget>(m_Context); break;
			default: break;
		}
		m_Context.Parameters = parameters;
		m_ActiveNodes.resize(activeNodes);
		return true;
	}

	void AnimationGraphInstance::SetDebugging(bool debugging)
	{
		m_Tasks.SetTimed(debugging);
		if (debugging == m_Debugging)
			return;
		m_Debugging = debugging;
		// Until the next update, the parameters it begins with are the current ones.
		if (debugging)
			m_UpdateParameters = m_Parameters;
		else
			std::vector<GraphParameterValue>().swap(m_UpdateParameters);
	}

}
