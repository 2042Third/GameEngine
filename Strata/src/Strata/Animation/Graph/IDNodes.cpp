// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_IDs.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/IDNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Core/Assert.h"

#include <algorithm>
#include <string>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_ComparisonProperty = 0;
		constexpr uint32_t c_IDsList = 0;

	}

	IDCompareNode::IDCompareNode(const AnimationNodeInstantiation& instantiation)
		: BoolValueNode(instantiation), m_Input(instantiation.GetInput<IDValueNode>(0))
	{
		const AnimationNodeDefinition& node = instantiation.Node;
		m_Comparison = node.GetInt(c_ComparisonProperty) == static_cast<int32_t>(Comparison::DoesNotMatch) ? Comparison::DoesNotMatch : Comparison::Matches;
		if (c_IDsList < node.Lists.size())
		{
			m_IDs.reserve(node.Lists[c_IDsList].size());
			for (const AnimationPropertyValues& item : node.Lists[c_IDsList])
				m_IDs.push_back(MakeAnimationID(item.GetString(0)));
		}
	}

	void IDCompareNode::InitializeInternal(GraphContext& context)
	{
		BoolValueNode::InitializeInternal(context);
		if (m_Input)
			m_Input->Initialize(context);
		m_Result = false;
	}

	void IDCompareNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Input)
			m_Input->Shutdown(context);
		BoolValueNode::ShutdownInternal(context);
	}

	void IDCompareNode::GetValueInternal(GraphContext& context, void* outValue)
	{
		if (!WasUpdated(context))
		{
			MarkNodeActive(context);
			const AnimationID id = m_Input ? m_Input->GetValue<AnimationID>(context) : c_NoAnimationID;
			const bool listed = std::find(m_IDs.begin(), m_IDs.end(), id) != m_IDs.end();
			if (m_Comparison == Comparison::Matches)
				m_Result = m_IDs.empty() ? id == c_NoAnimationID : listed;
			else
				m_Result = !listed;
		}
		*static_cast<bool*>(outValue) = m_Result;
	}

	void RegisterIDNodes(AnimationNodeRegistry& registry)
	{
		AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<IDCompareNode>(IDCompareNode::c_TypeName, "Values/ID", GraphValueType::Bool,
			"Whether the ID input is one of the listed IDs (Matches; an empty list matches no id) or none of them (DoesNotMatch)");
		descriptor.Inputs = { { "Input", GraphValueType::ID, true, "The id compared" } };
		descriptor.Properties.push_back(AnimationNodeProperty::Enum("Comparison", { "Matches", "DoesNotMatch" }, 0, "Whether the id must be listed or not"));
		AnimationNodeListDescriptor ids;
		ids.Name = "IDs";
		ids.DisplayName = "IDs";
		ids.Description = "The ids compared with";
		ids.Fields.push_back(AnimationNodeProperty::EventID("ID", "An id"));
		descriptor.Lists.push_back(std::move(ids));
		std::string error;
		const bool registered = registry.Register(std::move(descriptor), &error);
		ST_CORE_VERIFY(registered, "{}", error);
	}

}
