// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Node.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/GraphNode.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"

namespace Strata
{

	GraphNode::GraphNode(const AnimationNodeInstantiation& instantiation)
		: m_Definition(&instantiation.Node)
	{
	}

	GraphNode::~GraphNode()
	{
		ST_CORE_ASSERT(m_InitializationCount == 0, "Animation graph node {} ('{}') is destroyed while initialized", GetNodeIndex(), m_Definition->Id);
	}

	GraphNodeIndex GraphNode::GetNodeIndex() const
	{
		return m_Definition->Index;
	}

	void GraphNode::Initialize(GraphContext& context)
	{
		if (IsInitialized())
			++m_InitializationCount;
		else
			InitializeInternal(context);
	}

	void GraphNode::Shutdown(GraphContext& context)
	{
		ST_CORE_ASSERT(IsInitialized(), "Animation graph node {} ('{}') is shut down more often than initialized", GetNodeIndex(), m_Definition->Id);
		if (!IsInitialized())
			return;
		if (--m_InitializationCount == 0)
			ShutdownInternal(context);
	}

	void GraphNode::MarkNodeActive(GraphContext& context)
	{
		m_LastUpdateID = context.UpdateID;
		context.TrackActiveNode(GetNodeIndex());
	}

	void GraphNode::InitializeInternal(GraphContext&)
	{
		ST_CORE_ASSERT(!IsInitialized(), "Animation graph node {} is initialized twice", GetNodeIndex());
		++m_InitializationCount;
	}

	void GraphNode::ShutdownInternal(GraphContext&)
	{
		m_LastUpdateID = 0xFFFFFFFF;
	}

	void PoseNode::Initialize(GraphContext& context, const SyncTrackTime& initialTime)
	{
		if (IsInitialized())
			++m_InitializationCount;
		else
			InitializePoseInternal(context, initialTime);
	}

	void PoseNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime&)
	{
		GraphNode::InitializeInternal(context);
		m_PreviousTime = 0.0f;
		m_CurrentTime = 0.0f;
		// Nodes set their duration as they initialize; 0 is not a valid duration until they do.
		m_Duration = 0.0f;
	}

	void ValueNode::SetValueInternal(const void*)
	{
		ST_CORE_ASSERT(false, "Animation graph node {} ('{}') holds no value to set", GetNodeIndex(), GetDefinition().Id);
	}

}
