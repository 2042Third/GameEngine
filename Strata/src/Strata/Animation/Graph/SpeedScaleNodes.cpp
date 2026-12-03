// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_SpeedScale.cpp,
// Code/Engine/Animation/Graph/Nodes/Animation_RuntimeGraphNode_Passthrough.cpp
#include "stpch.h"
#include "Strata/Animation/Graph/SpeedScaleNodes.h"

#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/ClipReferenceNode.h"
#include "Strata/Animation/Graph/PoseNodeHelpers.h"
#include "Strata/Core/Assert.h"

#include <cmath>

namespace Strata
{

	namespace
	{

		// Esoterica's Math::IsNearZero.
		constexpr float c_NearZero = 1.0e-6f;

		float NonNegative(float value)
		{
			return std::isfinite(value) && value > 0.0f ? value : 0.0f;
		}

		template<typename Node>
		void RegisterSpeedScaleNode(AnimationNodeRegistry& registry, const char* valuePin, const char* valueDescription, const char* defaultName,
			float defaultValue, float maximum, const char* description, AnimationNodePrepareFunction prepare = nullptr)
		{
			AnimationNodeDescriptor descriptor = MakeAnimationNodeDescriptor<Node>(Node::c_TypeName, "Time", GraphValueType::Pose, description);
			descriptor.Inputs = { { "Input", GraphValueType::Pose, true, "The pose to play faster or slower" },
				{ valuePin, GraphValueType::Float, false, valueDescription } };
			descriptor.Properties.push_back(AnimationNodeProperty::Float(defaultName, defaultValue, 0.0f, maximum,
				std::string("The value while the ") + valuePin + " input is unconnected"));
			descriptor.Prepare = prepare;
			std::string error;
			const bool registered = registry.Register(std::move(descriptor), &error);
			ST_CORE_VERIFY(registered, "{}", error);
		}

	}

	SpeedScaleBaseNode::SpeedScaleBaseNode(const AnimationNodeInstantiation& instantiation)
		: PoseNode(instantiation),
		  m_Input(instantiation.GetInput<PoseNode>(c_InputPin)),
		  m_Value(instantiation.GetInput<FloatValueNode>(c_ValuePin)),
		  m_DefaultValue(NonNegative(instantiation.Node.GetFloat(c_DefaultValueProperty)))
	{
	}

	void SpeedScaleBaseNode::InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime)
	{
		PoseNode::InitializePoseInternal(context, initialTime);
		m_Input->Initialize(context, initialTime);
		if (m_Value)
			m_Value->Initialize(context);
		m_Multiplier = 1.0f;
		m_Duration = m_Input->GetDuration();
		m_PreviousTime = m_Input->GetPreviousTime();
		m_CurrentTime = m_Input->GetCurrentTime();
	}

	void SpeedScaleBaseNode::ShutdownInternal(GraphContext& context)
	{
		if (m_Value)
			m_Value->Shutdown(context);
		m_Input->Shutdown(context);
		PoseNode::ShutdownInternal(context);
	}

	float SpeedScaleBaseNode::ReadValue(GraphContext& context) const
	{
		return m_Value ? NonNegative(m_Value->GetValue<float>(context)) : m_DefaultValue;
	}

	PoseNodeResult SpeedScaleBaseNode::Update(GraphContext& context, const SyncTrackTimeRange* updateRange)
	{
		MarkNodeActive(context);
		m_Multiplier = NonNegative(CalculateSpeedMultiplier(context));
		const bool holds = m_Multiplier <= c_NearZero;
		PoseNodeResult result;
		if (updateRange)
		{
			// Synchronized: the parent's range decides; the duration tells it how fast this node would like to be.
			result = m_Input->Update(context, updateRange);
			m_Duration = holds ? 0.0f : m_Input->GetDuration() / m_Multiplier;
		}
		else
		{
			const float deltaTime = context.DeltaTime;
			context.DeltaTime = holds ? 0.0f : deltaTime * m_Multiplier;
			result = m_Input->Update(context);
			context.DeltaTime = deltaTime;
			m_Duration = holds ? 0.0f : m_Input->GetDuration() / m_Multiplier;
		}
		m_PreviousTime = m_Input->GetPreviousTime();
		m_CurrentTime = m_Input->GetCurrentTime();
		return result;
	}

	float SpeedScaleNode::CalculateSpeedMultiplier(GraphContext& context) const
	{
		return ReadValue(context);
	}

	float DurationScaleNode::CalculateSpeedMultiplier(GraphContext& context) const
	{
		const float desiredDuration = ReadValue(context);
		const float inputDuration = m_Input->GetDuration();
		if (!(inputDuration > 0.0f))
			return 1.0f;
		return desiredDuration <= c_NearZero ? 0.0f : inputDuration / desiredDuration;
	}

	VelocityBasedSpeedScaleNode::VelocityBasedSpeedScaleNode(const AnimationNodeInstantiation& instantiation)
		: SpeedScaleBaseNode(instantiation),
		  m_Clip(dynamic_cast<const ClipReferenceNode*>(m_Input))
	{
	}

	float VelocityBasedSpeedScaleNode::CalculateSpeedMultiplier(GraphContext& context) const
	{
		// Prepare refuses other inputs; a registry without that check (a test's) gets the input's own speed.
		if (!m_Clip)
			return 1.0f;
		const float desiredVelocity = ReadValue(context);
		if (desiredVelocity <= c_NearZero)
			return 0.0f;
		const float averageVelocity = m_Clip->GetAverageLinearVelocity(context);
		return averageVelocity <= c_NearZero ? 0.0f : desiredVelocity / averageVelocity;
	}

	void RegisterSpeedScaleNodes(AnimationNodeRegistry& registry)
	{
		RegisterSpeedScaleNode<SpeedScaleNode>(registry, "Scale", "The playback rate (1: unchanged, 0: holds the pose)", "DefaultScale", 1.0f, 100.0f,
			"Plays its input faster or slower by the Scale input");
		RegisterSpeedScaleNode<DurationScaleNode>(registry, "Duration", "The seconds the input should last", "DefaultDuration", 1.0f, 3600.0f,
			"Plays its input so that it lasts the Duration input's seconds");
		RegisterSpeedScaleNode<VelocityBasedSpeedScaleNode>(registry, "DesiredVelocity", "The speed the clip's root should move at (units per second)",
			"DefaultVelocity", 1.0f, 100.0f,
			"Plays a clip at the rate that moves its root at the DesiredVelocity input (its input plays one clip: a Clip node or a clip selector)",
			[](const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>&, std::string& outError)
			{
				if (PoseNodeHelpers::IsClipReference(preparation.Graph, preparation.Node.GetInput(SpeedScaleBaseNode::c_InputPin)))
					return true;
				outError = "its Input must play one clip (a Clip node or a clip selector), whose root velocity it reads";
				return false;
			});
	}

}
