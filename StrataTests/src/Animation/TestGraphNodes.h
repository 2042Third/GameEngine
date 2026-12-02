#pragma once

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>

namespace Strata::Tests
{

	// Node types for the graph contract's tests, registered in a registry of the test's own (with the engine's types):
	//   Test.ConstFloat   Float value (property Value), counting how often it computes
	//   Test.Add          Float A (required) + B (optional; 0 when unconnected)
	//   Test.Bool         Bool value (property Value)
	//   Test.Parameter    Float value of a Float parameter (property Parameter); persistent
	//   Test.Clock        Pose node with time: Duration seconds, Markers evenly spaced sync events, an optional Clip asset;
	//                     its pose is the rest pose
	//   Test.Offset       Pose node moving joint 0 of its Input by Distance (or the Amount input) along +X while Enabled
	//                     (Distance has an InactiveReason); a Joint property it does not use
	//   Test.Blend        Pose node averaging the translations of its dynamic Source inputs (2 to 4)
	//   Test.PostPhysics  Pose node passing its Input through a post-physics task
	//   Test.Prepared     Pose node whose Prepare fails when its Fail property is set and shares its Value otherwise
	//   Test.StateMachine State machine that plays its entry state (state property Speed; transition properties Duration
	//                     and Blend, Duration inactive without Blend; state results Pose and optional Weight; transition
	//                     result Condition); uses the BoneMask property Mask
	void RegisterTestGraphNodes(AnimationNodeRegistry& registry);

	// A registry with the engine's node types and the test types.
	AnimationNodeRegistry& GetTestNodeRegistry();

	class TestConstFloatNode : public FloatValueNode
	{
	public:
		explicit TestConstFloatNode(const AnimationNodeInstantiation& instantiation);
		uint32_t GetComputeCount() const { return m_ComputeCount; }
	protected:
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		float m_Value = 0.0f;
		float m_Cached = 0.0f;
		uint32_t m_ComputeCount = 0;
	};

	class TestParameterNode : public FloatValueNode
	{
	public:
		explicit TestParameterNode(const AnimationNodeInstantiation& instantiation);
		static uint32_t GetLiveInitializations() { return s_LiveInitializations; }
	protected:
		void InitializeInternal(GraphContext& context) override;
		void ShutdownInternal(GraphContext& context) override;
		void GetValueInternal(GraphContext& context, void* outValue) override;
	private:
		int32_t m_Parameter = -1;
		static inline uint32_t s_LiveInitializations = 0;
	};

	class TestClockNode : public PoseNode
	{
	public:
		explicit TestClockNode(const AnimationNodeInstantiation& instantiation);
		const SyncTrack& GetSyncTrack() const override { return m_SyncTrack; }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
	private:
		SyncTrack m_SyncTrack;
		float m_DurationSetting = 1.0f;
	};

}
