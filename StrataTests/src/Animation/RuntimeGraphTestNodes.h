#pragma once

#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/CachedPose.h"
#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Asset/Asset.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Strata::Tests
{

	// Node types for the tests of the graph runtime's value nodes, cached poses, events and root motion, in a registry of
	// their own (with the engine's types):
	//   Test.ValueRecorder  Passes its optional pose Input through (no pose without one) and reads its optional value
	//                       inputs (Float, Bool, ID, Vector) every update (TestValueRecorderNode shows what it read)
	//   Test.Freeze         Writes its Input's pose into a cached pose while Freeze is false; while it is true it does not
	//                       update Input and reads the cached pose instead
	//   Test.Hoard          Passes Input through, holding four cached poses (MaxCachedPoses 4)
	//   Test.ResultBlend    Updates Source (as a branch being left when SourceLeaving is set) then Target, blends their
	//                       poses by Weight (the Weight input, or the property) and returns PoseNodeResults::Blend with
	//                       its RootMotion mode
	// It accepts c_RuntimeTestClipSourceType where an AnimationClip is asked for (RuntimeTestClipSource).
	AnimationNodeRegistry& GetRuntimeTestNodeRegistry();
	constexpr AssetType c_RuntimeTestClipSourceType = AssetType::Prefab;

	// A clip with events, as a clip document is: immediate events (Duration 0) and duration events, in fractions of the
	// clip, sampled with AnimationClipSource's semantics.
	class RuntimeTestClipSource : public Asset, public AnimationClipSource
	{
	public:
		struct Event
		{
			std::string Name;
			float Start = 0.0f;
			float Duration = 0.0f;
		};

		RuntimeTestClipSource(Ref<AnimationClip> clip, std::vector<Event> events);

		AssetType GetType() const override { return c_RuntimeTestClipSourceType; }
		const AnimationClip* GetAnimationClip() const override { return m_Clip.get(); }
		const SyncTrack& GetSyncTrack() const override { return SyncTrack::GetDefault(); }
		void SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const override;
	private:
		Ref<AnimationClip> m_Clip;
		std::vector<Event> m_Events;
	};

	class TestValueRecorderNode : public PoseNode
	{
	public:
		struct Values
		{
			float Float = 0.0f;
			bool Bool = false;
			AnimationID ID = c_NoAnimationID;
			glm::vec3 Vector = glm::vec3(0.0f);
		};

		explicit TestValueRecorderNode(const AnimationNodeInstantiation& instantiation);
		const SyncTrack& GetSyncTrack() const override { return m_Input ? m_Input->GetSyncTrack() : SyncTrack::GetDefault(); }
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
		Values m_Values;
	};

	class TestFreezeNode : public PoseNode
	{
	public:
		explicit TestFreezeNode(const AnimationNodeInstantiation& instantiation);
		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		PoseNode* m_Input = nullptr;
		BoolValueNode* m_Freeze = nullptr;
		CachedPoseID m_Cache = c_NoCachedPose;
	};

}
