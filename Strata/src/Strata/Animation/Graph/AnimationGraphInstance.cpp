#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"

#include "Strata/Animation/Skeleton.h"

#include <cmath>
#include <new>

namespace Strata
{

	AnimationGraphInstance::AnimationGraphInstance(Ref<const AnimationGraphDefinition> definition, Ref<const Skeleton> skeleton)
		: m_Definition(std::move(definition)), m_Skeleton(std::move(skeleton))
	{
		ST_CORE_ASSERT(m_Definition && m_Skeleton, "An animation graph instance needs a definition and a skeleton");
		for (const AnimationParameterDefinition& parameter : m_Definition->GetParameters())
			m_Parameters.push_back(parameter.Default);
		m_Tasks.SetCapacity(m_Definition->GetTaskCapacity());
		m_ActiveNodes.reserve(m_Definition->GetNodes().size());

		m_Context.Definition = m_Definition.get();
		m_Context.AnimatedSkeleton = m_Skeleton.get();
		m_Context.Parameters = m_Parameters;
		m_Context.Tasks = &m_Tasks;
		m_Context.Events = &m_Events;
		m_Context.ActiveNodes = &m_ActiveNodes;

		m_Memory = static_cast<std::byte*>(::operator new(std::max<size_t>(m_Definition->GetInstanceSize(), 1), std::align_val_t(m_Definition->GetInstanceAlignment())));
		m_Nodes.reserve(m_Definition->GetNodes().size());
		for (const AnimationNodeDefinition& node : m_Definition->GetNodes())
		{
			// Every input of the node is constructed already: nodes come in dependency order.
			const AnimationNodeInstantiation instantiation { *m_Definition, node, m_Nodes };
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
		m_Valid = m_Definition->GetRootNode() != c_NoGraphNode;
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
		m_Tasks.Reset();
		m_Events.Reset();
		m_ActiveNodes.clear();
		m_LastResult = PoseNodeResult();
		if (!m_Valid)
			return m_LastResult;

		m_Context.UpdateID++;
		m_Context.DeltaTime = std::isfinite(deltaTime) ? deltaTime : 0.0f;
		m_Context.WorldTransform = worldTransform;
		m_Context.Branch = BranchState::Active;
		m_Context.Layer = nullptr;

		PoseNode* root = static_cast<PoseNode*>(m_Nodes[static_cast<size_t>(m_Definition->GetRootNode())]);
		if (!root->IsInitialized())
			root->Initialize(m_Context, SyncTrackTime());
		m_LastResult = root->Update(m_Context);
		return m_LastResult;
	}

	PoseTaskStatus AnimationGraphInstance::ExecuteTasks(PoseTaskStage stage, PoseBufferPool& pool, std::span<JointPose> outPose)
	{
		if (stage != PoseTaskStage::PostPhysics)
			pool.Prepare(m_Skeleton->GetJointCount(), m_Definition->GetPoseBufferCount());
		return m_Tasks.Execute(stage, pool, *m_Skeleton, m_Context.DeltaTime, outPose);
	}

	GraphNode* AnimationGraphInstance::GetNode(GraphNodeIndex index) const
	{
		if (index < 0 || static_cast<size_t>(index) >= m_Nodes.size())
			return nullptr;
		return m_Nodes[static_cast<size_t>(index)];
	}

}
