// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Node.h
#pragma once

#include "Strata/Animation/Graph/AnimationGraphTypes.h"
#include "Strata/Animation/Graph/GraphContext.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"
#include "Strata/Animation/SyncTrack.h"
#include "Strata/Core/Assert.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>

namespace Strata
{

	struct AnimationNodeDefinition;
	struct AnimationNodeInstantiation;

	// A node of a graph instance. Nodes live in one block per instance (AnimationGraphInstance), made by their type's
	// instantiate function from the compiled definition, and point at their inputs. A node is initialized when a parent
	// starts using it and shut down when the last one stops (reference counted: a value node may feed several), and is
	// updated at most once per update (value nodes cache their value by update id).
	class GraphNode
	{
	public:
		explicit GraphNode(const AnimationNodeInstantiation& instantiation);
		virtual ~GraphNode();

		GraphNode(const GraphNode&) = delete;
		GraphNode& operator=(const GraphNode&) = delete;

		virtual GraphValueType GetValueType() const = 0;
		GraphNodeIndex GetNodeIndex() const;
		const AnimationNodeDefinition& GetDefinition() const { return *m_Definition; }

		bool IsInitialized() const { return m_InitializationCount > 0; }
		void Initialize(GraphContext& context);
		void Shutdown(GraphContext& context);

		// Whether the node was updated in the update with this id.
		bool IsNodeActive(uint32_t updateID) const { return m_LastUpdateID == updateID; }
		bool WasUpdated(const GraphContext& context) const { return IsNodeActive(context.UpdateID); }
		// Marks the node updated in this update (value nodes cache by it) and tracks it as active.
		void MarkNodeActive(GraphContext& context);
		// What keeps the node from doing its work, in words ("" when nothing): a Clip node whose asset is missing plays
		// nothing. Asked once, when the instance is made (AnimationGraphInstance::GetProblems).
		virtual std::string DescribeProblem() const { return {}; }
	protected:
		// Called by the first Initialize: initialize the inputs used from the start (and count the node initialized by
		// calling the base). ShutdownInternal is called by the last Shutdown: shut the inputs down.
		virtual void InitializeInternal(GraphContext& context);
		virtual void ShutdownInternal(GraphContext& context);
	private:
		friend class PoseNode;
		const AnimationNodeDefinition* m_Definition = nullptr;
		uint32_t m_LastUpdateID = 0xFFFFFFFF;
		int32_t m_InitializationCount = 0;
	};

	// What a pose node's update produces: the task whose result is its pose (none: no pose, the parent decides), the root
	// motion of the update and the events it sampled.
	struct PoseNodeResult
	{
		PoseTaskIndex Task = c_NoPoseTask;
		AnimationTransform RootMotionDelta;
		SampledEventRange Events;

		bool HasRegisteredTasks() const { return Task != c_NoPoseTask; }
	};

	// A node whose output is a pose. It has a duration and a time (the fraction of its duration it is at, as of this and
	// the previous update) and a sync track; an update moves it by the time step, or, synchronized, through a range of
	// sync time its parent gives (so that it keeps the phase of the other nodes it is blended with).
	class PoseNode : public GraphNode
	{
	public:
		using GraphNode::GraphNode;
		using GraphNode::Initialize;

		GraphValueType GetValueType() const final { return GraphValueType::Pose; }

		virtual const SyncTrack& GetSyncTrack() const = 0;
		float GetPreviousTime() const { return m_PreviousTime; }
		float GetCurrentTime() const { return m_CurrentTime; }
		float GetDuration() const { return m_Duration; }

		// Initializes the node to start at a sync time (Initialize(context) starts at the start).
		void Initialize(GraphContext& context, const SyncTrackTime& initialTime);

		// Moves the node one update: synchronized through `updateRange` when given, else by the context's time step.
		virtual PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) = 0;
	protected:
		// The first Initialize: resets the times and duration (derived nodes set their duration), then the node's own work.
		virtual void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime);
	private:
		void InitializeInternal(GraphContext& context) final { InitializePoseInternal(context, SyncTrackTime()); }
	protected:
		float m_Duration = 0.0f;     // Seconds
		float m_CurrentTime = 0.0f;  // Fraction of the duration
		float m_PreviousTime = 0.0f; // Fraction of the duration
	};

	// A node whose output is a layer (GraphValueType::Layer), which only layer blend nodes read: it describes one layer
	// (its pose input, weight, root motion weight, bone mask, blend mode, whether it is synchronized and whether its events
	// count) for the blend node, which updates the layer's pose with a GraphLayerContext set up from it. A layer output
	// links to one input, as a pose output does. The layer node types derive from it.
	class LayerNode : public GraphNode
	{
	public:
		using GraphNode::GraphNode;

		GraphValueType GetValueType() const final { return GraphValueType::Layer; }
	};

	template<typename T>
	struct GraphValueTypeOf
	{
		static constexpr GraphValueType Value = GraphValueType::Unknown;
	};
	template<> struct GraphValueTypeOf<bool> { static constexpr GraphValueType Value = GraphValueType::Bool; };
	template<> struct GraphValueTypeOf<AnimationID> { static constexpr GraphValueType Value = GraphValueType::ID; };
	template<> struct GraphValueTypeOf<float> { static constexpr GraphValueType Value = GraphValueType::Float; };
	template<> struct GraphValueTypeOf<glm::vec3> { static constexpr GraphValueType Value = GraphValueType::Vector; };
	template<> struct GraphValueTypeOf<AnimationTarget> { static constexpr GraphValueType Value = GraphValueType::Target; };
	template<> struct GraphValueTypeOf<const BoneMaskTaskList*> { static constexpr GraphValueType Value = GraphValueType::BoneMask; };

	// A node whose output is a value (the types of GraphValueTypeOf). Values are computed on request and cached by the
	// node for the update (WasUpdated), so a value read by several nodes is computed once.
	class ValueNode : public GraphNode
	{
	public:
		using GraphNode::GraphNode;

		template<typename T>
		T GetValue(GraphContext& context)
		{
			ST_CORE_ASSERT(GraphValueTypeOf<T>::Value == GetValueType(), "Animation graph: a {} value read from a {} node",
				GraphValueTypeToString(GraphValueTypeOf<T>::Value), GraphValueTypeToString(GetValueType()));
			T value {};
			GetValueInternal(context, &value);
			return value;
		}

		// Sets the value of a node that holds one (parameters); others ignore it.
		template<typename T>
		void SetValue(const T& value)
		{
			ST_CORE_ASSERT(GraphValueTypeOf<T>::Value == GetValueType(), "Animation graph: a {} value set on a {} node",
				GraphValueTypeToString(GraphValueTypeOf<T>::Value), GraphValueTypeToString(GetValueType()));
			SetValueInternal(&value);
		}
	protected:
		// Writes the value (of the node's type) to outValue.
		virtual void GetValueInternal(GraphContext& context, void* outValue) = 0;
		virtual void SetValueInternal(const void* value);
	};

	class BoolValueNode : public ValueNode
	{
	public:
		using ValueNode::ValueNode;
		GraphValueType GetValueType() const final { return GraphValueType::Bool; }
	};

	class IDValueNode : public ValueNode
	{
	public:
		using ValueNode::ValueNode;
		GraphValueType GetValueType() const final { return GraphValueType::ID; }
	};

	class FloatValueNode : public ValueNode
	{
	public:
		using ValueNode::ValueNode;
		GraphValueType GetValueType() const final { return GraphValueType::Float; }
	};

	class VectorValueNode : public ValueNode
	{
	public:
		using ValueNode::ValueNode;
		GraphValueType GetValueType() const final { return GraphValueType::Vector; }
	};

	class TargetValueNode : public ValueNode
	{
	public:
		using ValueNode::ValueNode;
		GraphValueType GetValueType() const final { return GraphValueType::Target; }
	};

	class BoneMaskValueNode : public ValueNode
	{
	public:
		using ValueNode::ValueNode;
		GraphValueType GetValueType() const final { return GraphValueType::BoneMask; }
	};

}
