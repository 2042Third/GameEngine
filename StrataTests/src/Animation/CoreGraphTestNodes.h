#pragma once

#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Graph/GraphNode.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace Strata::Tests
{

	// Node types for the tests of the core nodes and blends, in a registry of their own (with the engine's types):
	//   Test.FixedPose    A pose written by hand (property Variant: 0 and 1 full poses, 2 an additive one, 3 no pose)
	//   Test.BlendDriver  Updates Source and Target and blends them with one of the blend tasks (property Mode: Blend,
	//                     Overlay, Additive, ModelSpace), Weight, and a mask: none (Mask -1) or the graph's bone mask Mask
	//                     (an index past the graph's masks makes the task fail)
	//   Test.SyncDriver   Updates its Input synchronized through the range set with SetRange (unsynchronized without one)
	//   Test.ValueSink    Passes its Input through and reads its optional value inputs (Float, Bool, ID, Vector, Target)
	//                     every update (TestValueSinkNode shows what it read)
	//   It accepts c_TestClipSourceType where an AnimationClip is asked for, as the engine's registry will accept clip
	//   documents (AnimationNodeRegistry::AcceptAssetType).
	AnimationNodeRegistry& GetCoreTestNodeRegistry();
	// The asset type the tests' clip sources report: an asset type that is no clip, standing for a clip document's.
	constexpr AssetType c_TestClipSourceType = AssetType::Prefab;

	// The poses Test.FixedPose writes on the arm skeleton (CreateArmSkeleton), by variant.
	std::vector<JointPose> GetFixedPose(int32_t variant);

	class TestValueSinkNode : public PoseNode
	{
	public:
		struct Values
		{
			float Float = 0.0f;
			bool Bool = false;
			AnimationID ID = c_NoAnimationID;
			glm::vec3 Vector = glm::vec3(0.0f);
			AnimationTarget Target;
		};

		explicit TestValueSinkNode(const AnimationNodeInstantiation& instantiation);
		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		const Values& GetValues() const { return m_Values; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		PoseNode* m_Input = nullptr;
		FloatValueNode* m_Float = nullptr;
		BoolValueNode* m_Bool = nullptr;
		IDValueNode* m_ID = nullptr;
		VectorValueNode* m_Vector = nullptr;
		TargetValueNode* m_Target = nullptr;
		Values m_Values;
	};

	class TestSyncDriverNode : public PoseNode
	{
	public:
		explicit TestSyncDriverNode(const AnimationNodeInstantiation& instantiation);
		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		void SetRange(std::optional<SyncTrackTimeRange> range) { m_Range = range; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		PoseNode* m_Input = nullptr;
		std::optional<SyncTrackTimeRange> m_Range;
	};

}
