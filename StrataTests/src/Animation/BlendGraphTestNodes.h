#pragma once

#include "Animation/GraphTestHarness.h"
#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Graph/GraphNode.h"
#include "Strata/Animation/SyncTrack.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace Strata::Tests
{

	// Node types for the tests of the blend, layer, bone mask, speed scale and selector nodes, in a registry of their own
	// (with the engine's types; it accepts c_TestClipSourceType where a clip is asked for, as the engine will accept clip
	// documents):
	//   TestBlends.Pose          A hand-made pose of the arm skeleton (Variant: GetFixedPose's 0 and 1, 2 additive; -1
	//                            registers no task) with time: Duration seconds, Markers evenly spaced sync events named
	//                            L and R in turn, looping; a Generic graph event Event every update (when set) and a root
	//                            motion of Move along +X per update; a probe every update when Probe is set
	//   TestBlends.LayerMachine  A state machine playing its entry state's Pose; in a layer it multiplies the entry
	//                            state's LayerWeight into the layer's weight and combines the node's Mask (when set) with
	//                            the layer's mask, as states do
	//   TestBlends.MaskSink      Passes its Input through and keeps the bone mask its Mask input gives each update
	AnimationNodeRegistry& GetBlendTestNodeRegistry();

	inline nlohmann::json JsonArray(std::initializer_list<nlohmann::json> items)
	{
		nlohmann::json array = nlohmann::json::array();
		for (const nlohmann::json& item : items)
			array.push_back(item);
		return array;
	}

	// A node of the harness's instance by its document id (REQUIREs it).
	template<typename T>
	T& FindGraphNode(GraphTestHarness& harness, std::string_view id)
	{
		T* node = dynamic_cast<T*>(harness.GetInstance().GetNode(harness.GetDefinition().FindNode(id)));
		REQUIRE(node);
		return *node;
	}

	// A clip with sync markers and immediate events, of the asset type the blend test registry accepts for Clip nodes (as a
	// clip document will be). Markers and events are fractions of the clip.
	class TestSyncClipSource : public Asset, public AnimationClipSource
	{
	public:
		struct Event
		{
			std::string Name;
			float Time = 0.0f;
		};

		TestSyncClipSource(Ref<AnimationClip> clip, std::vector<SyncTrack::EventMarker> markers, std::vector<Event> events = {});

		AssetType GetType() const override;
		const AnimationClip* GetAnimationClip() const override { return m_Clip.get(); }
		const SyncTrack& GetSyncTrack() const override { return m_SyncTrack; }
		void SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const override;
	private:
		Ref<AnimationClip> m_Clip;
		SyncTrack m_SyncTrack;
		std::vector<Event> m_Events;
	};

	class TestMaskSinkNode : public PoseNode
	{
	public:
		explicit TestMaskSinkNode(const AnimationNodeInstantiation& instantiation);
		const SyncTrack& GetSyncTrack() const override { return m_Input->GetSyncTrack(); }
		PoseNodeResult Update(GraphContext& context, const SyncTrackTimeRange* updateRange = nullptr) override;
		// The mask of the last update.
		const BoneMaskTaskList& GetList() const { return m_List; }
	protected:
		void InitializePoseInternal(GraphContext& context, const SyncTrackTime& initialTime) override;
		void ShutdownInternal(GraphContext& context) override;
	private:
		PoseNode* m_Input = nullptr;
		BoneMaskValueNode* m_Mask = nullptr;
		BoneMaskTaskList m_List;
	};

}
