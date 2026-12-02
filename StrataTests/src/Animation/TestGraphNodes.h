#pragma once

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>
#include <span>
#include <vector>

namespace Strata::Tests
{

	// Node types for the graph contract's tests, registered in a registry of the test's own (with the engine's types):
	//   Test.ConstFloat   Float value (property Value), counting how often it computes
	//   Test.Add          Float A (required) + B (optional; 0 when unconnected)
	//   Test.Bool         Bool value (property Value)
	//   Test.Parameter    Float value of a Float parameter (property Parameter); persistent
	//   Test.Clock        Pose node with time: Duration seconds, Markers evenly spaced sync events, an optional Clip asset
	//                     (GetClip: the loaded clip the instance was given); its pose is the rest pose
	//   Test.Offset       Pose node moving its Joint (joint 0 when empty) of its Input by Distance (or the Amount input)
	//                     along +X while Enabled (Distance has an InactiveReason)
	//   Test.Blend        Pose node averaging the translations of its dynamic Source inputs (2 to 4)
	//   Test.PostPhysics  Pose node passing its Input through a post-physics task
	//   Test.Probe        Pose node requesting a probe down from the animator (MaxDistance) and placing joint 0 of its Input
	//                     at the hit, in character space, after physics
	//   Test.Layer        Layer of a pose Input
	//   Test.Layers       Pose node passing its Base through; optional dynamic Layer inputs with per-input Weight and
	//                     Joint, a list Events (ID, Time), a BoneMask property Mask (TestLayersNode shows what it read)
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
		// The clip its Clip property names, as the instance was given it (null: none, or not given).
		const AnimationClip* GetClip() const { return m_Clip; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
	private:
		SyncTrack m_SyncTrack;
		float m_DurationSetting = 1.0f;
		const AnimationClip* m_Clip = nullptr;
	};

	// What Test.Layers read from its definition and binding when it was made.
	class TestLayersNode : public PoseNode
	{
	public:
		struct LayerInfo
		{
			bool Connected = false;
			float Weight = 0.0f;
			JointIndex Joint = c_NoJoint;
		};
		struct EventInfo
		{
			AnimationID ID = c_NoAnimationID;
			float Time = 0.0f;
		};

		explicit TestLayersNode(const AnimationNodeInstantiation& instantiation);
		const SyncTrack& GetSyncTrack() const override { return m_Base->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;

		std::span<const LayerInfo> GetLayers() const { return m_Layers; }
		std::span<const EventInfo> GetEvents() const { return m_Events; }
		std::span<const float> GetMaskWeights() const { return m_MaskWeights; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		PoseNode* m_Base = nullptr;
		std::vector<LayerInfo> m_Layers;
		std::vector<EventInfo> m_Events;
		std::span<const float> m_MaskWeights;
	};

}
