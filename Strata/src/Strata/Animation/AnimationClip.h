#pragma once

#include "Strata/Animation/AnimationClipEventList.h"
#include "Strata/Animation/AnimationClipSource.h"
#include "Strata/Animation/AnimationTypes.h"
#include "Strata/Animation/ClipFacts.h"
#include "Strata/Asset/Asset.h"

#include <array>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class Skeleton;

	enum class AnimationPath : uint8_t
	{
		Translation = 0,
		Rotation,
		Scale
	};

	// How a channel's value runs between two keys (glTF's samplers).
	enum class AnimationInterpolation : uint8_t
	{
		Step = 0,   // The earlier key's value until the next key
		Linear,     // Linear (rotations: spherical linear) between the keys
		CubicSpline // Cubic Hermite spline with the keys' in- and out-tangents
	};

	const char* AnimationPathToString(AnimationPath path);
	const char* AnimationInterpolationToString(AnimationInterpolation interpolation);

	// A channel as authored (importers, tests): the values of one part of one joint's transform over time.
	struct AnimationChannelData
	{
		std::string Target; // Joint name (clips bind to skeletons by name)
		AnimationPath Path = AnimationPath::Translation;
		AnimationInterpolation Interpolation = AnimationInterpolation::Linear;
		std::vector<float> Times; // Seconds, strictly increasing, not negative
		// Per key the path's components (3, rotations 4 as x, y, z, w); cubic splines store in-tangent, value and out-tangent
		// per key.
		std::vector<float> Values;
	};

	// One channel of a clip (indices into the clip's arrays).
	struct AnimationChannel
	{
		uint32_t Target = 0; // Into GetTargetNames()
		AnimationPath Path = AnimationPath::Translation;
		AnimationInterpolation Interpolation = AnimationInterpolation::Linear;
		uint32_t KeyCount = 0;
		uint32_t FirstTime = 0;  // Into the clip's key times (channels with the same times share them)
		uint32_t FirstValue = 0; // Into the clip's values
	};

	// Where a clip's channels write in a skeleton's pose: the joint of each channel (c_NoJoint for targets the skeleton does
	// not have, which are skipped) and, for root motion, the channels of the skeleton's root motion joint. Made once per
	// clip and skeleton (AnimationClip::Bind).
	struct AnimationClipBinding
	{
		std::vector<JointIndex> ChannelJoints;
		std::array<int32_t, 3> RootMotionChannels = { -1, -1, -1 }; // Per AnimationPath: the channel, or -1
		uint32_t BoundChannels = 0;
	};

	// Keyframed joint transforms over time: an animation imported from a model ("Animation/<name>" sub-assets of glTF
	// files). Channels name their joint, so a clip plays on any skeleton with joints of those names; joints without a
	// channel keep their rest pose. The clip lasts until its last key (Duration); before a channel's first key and after
	// its last one the channel holds the key's value. Events (named moments) are authored per state in the animation
	// controller, since imported clips carry none. A clip is its own AnimationClipSource for graphs' Clip nodes: without facts
	// it has no events and the default sync track (one event spanning the clip).
	//
	// Facts: what the importer measured of a clip from Blender or of a mirrored one (ClipAnalysis). A clip with facts keeps
	// step with other clips by itself: its sync track has a marker per foot mark, and it has the foot phases and a "Footstep"
	// event where a foot lands. A model's own clips are stored without them, so that no existing game hears new footsteps.
	//
	// Cooked format ("STAC"): a header, the target names, the channels, the shared key times and the values, then, in version
	// 2, the facts. A clip without facts is stored as version 1, as it always was. Deserialize validates everything (counts and
	// ranges of every channel, times strictly increasing and finite, values finite).
	class AnimationClip : public Asset, public AnimationClipSource
	{
	public:
		static AssetType GetStaticType() { return AssetType::AnimationClip; }
		AssetType GetType() const override { return GetStaticType(); }

		static constexpr uint32_t c_CookedVersion = 2;
		static constexpr uint32_t c_MaxChannels = 3u * 65535u;
		static constexpr uint64_t c_MaxKeys = 1ull << 24;      // Over all channels
		static constexpr uint64_t c_MaxValues = 1ull << 26;    // Floats over all channels
		static constexpr uint32_t c_MaxNameLength = 1024;
		static constexpr uint32_t c_MaxFootMarks = SyncTrack::c_MaxEvents;
		static constexpr std::string_view c_FootstepEvent = "Footstep"; // The event of a landing foot

		// Validates (null with the reason), normalizes rotation values and shares identical key times between channels.
		static Ref<AnimationClip> Create(std::string name, std::vector<AnimationChannelData> channels, std::string* outError = nullptr);

		// Removes keys that interpolating their neighbours reproduces (Step: repeated values; Linear: values on the line or
		// arc between the neighbours kept), within a tolerance far below what shows: the importer's keyframe reduction of
		// baked animations. The first and last keys always stay. Cubic splines are left as they are. A long channel takes a
		// while: `isCancelled` (optional) is asked every c_ReductionCancelInterval keys, and returning true stops the
		// reduction, which then returns false and leaves the channel as it was.
		static bool ReduceKeys(AnimationChannelData& channel, const std::function<bool()>& isCancelled = {});
		static constexpr size_t c_ReductionCancelInterval = 256;

		// Puts the keys of a cubic spline's rotations on one side of the sphere: q and -q are the same rotation, but the spline
		// between a key and a negated neighbour runs the long way round (linear channels take the shorter arc by themselves).
		// Exporters negate single keys, and make a tangent from a spline handle they negated too: such a tangent points along the
		// key instead of along the sphere, and is turned back. Other channels stay as they are.
		static void AlignRotationKeys(AnimationChannelData& channel);

		std::vector<uint8_t> Serialize() const;
		static Ref<AnimationClip> Deserialize(std::span<const uint8_t> data, std::string* outError = nullptr);

		AssetMemoryUsage GetMemoryUsage() const override;

		const std::string& GetName() const { return m_Name; }
		float GetDuration() const { return m_Duration; }
		const std::vector<std::string>& GetTargetNames() const { return m_TargetNames; }
		const std::vector<AnimationChannel>& GetChannels() const { return m_Channels; }
		uint64_t GetKeyCount() const;
		// The key times of one of the clip's channels, in seconds.
		std::span<const float> GetTimes(const AnimationChannel& channel) const { return std::span<const float>(m_Times).subspan(channel.FirstTime, channel.KeyCount); }
		// The rate its keys were sampled at (frames per second, for editors that count in the clip's frames), estimated from
		// the shortest step between two keys of a channel (baked clips keep some neighbouring keys after reduction); 0 when
		// that says nothing plausible: no channel with two keys, or a rate outside c_MinFrameRate to c_MaxFrameRate.
		float EstimateFrameRate() const;
		static constexpr float c_MinFrameRate = 10.0f;
		static constexpr float c_MaxFrameRate = 240.0f;

		// The channels' joints in `skeleton` (see AnimationClipBinding).
		AnimationClipBinding Bind(const Skeleton& skeleton) const;

		// Writes every bound channel's value at `time` (seconds; clamped to each channel's keys) into `pose`, one entry per
		// skeleton joint; joints without a channel keep what `pose` holds (the caller starts from the rest pose).
		void Sample(const AnimationClipBinding& binding, float time, std::span<JointPose> pose) const;
		// Stores what was measured of the clip, before anything shares it (importers). Refused, false with the reason: marks that
		// are not in time order within the clip, more than c_MaxFootMarks of them, or a velocity that is not finite.
		bool SetFacts(ClipFacts facts, std::string* outError = nullptr);
		// The tracks that tell what the feet do, for facts SetFacts takes: "Feet" (the sync track, each mark lasting until the next)
		// and "Footsteps" (c_FootstepEvent where a foot lands). A clip setup of a clip without stored facts can hold them.
		static std::array<AnimationEventTrack, 2> MakeFeetTracks(const ClipFacts& facts, float duration);
		// The facts stored in the clip, or null.
		const ClipFacts* GetFacts() const { return m_Facts.get(); }
		// The stored facts, else what `measure` finds, called once per skeleton (Skeleton::GetId) and kept with the reason it gives
		// for finding none (ClipAnalysis::Measure).
		Ref<const ClipFacts> GetMeasuredFacts(uint64_t skeletonId, const std::function<std::optional<ClipFacts>(std::string&)>& measure, std::string* outReason = nullptr) const;

		// AnimationClipSource: the clip itself, with the sync track and the events of its facts.
		const AnimationClip* GetAnimationClip() const override { return this; }
		const SyncTrack& GetSyncTrack() const override;
		void SampleEvents(const AnimationClipEventQuery& query, SampledEventBuffer& events) const override;

		// One channel's value at `time`, written into the part of `pose` the channel animates.
		void SampleChannel(const AnimationChannel& channel, float time, JointPose& pose) const;
		// The root motion joint's pose at `time`: `restPose` with the root motion channels applied.
		JointPose SampleRootMotionJoint(const AnimationClipBinding& binding, float time, const JointPose& restPose) const;
	private:
		AnimationClip() = default;

		uint32_t FindKey(const AnimationChannel& channel, float time) const;
	private:
		std::string m_Name;
		float m_Duration = 0.0f;
		std::vector<std::string> m_TargetNames;
		std::vector<AnimationChannel> m_Channels;
		std::vector<float> m_Times;
		std::vector<float> m_Values;
		Ref<const ClipFacts> m_Facts;
		AnimationClipEventList m_FactEvents; // The facts as events

		// GetMeasuredFacts' answers: the last few.
		struct MeasuredFacts
		{
			uint64_t SkeletonId = 0;
			Ref<const ClipFacts> Facts;
			std::string Reason; // For none
		};
		static constexpr size_t c_MaxMeasuredSkeletons = 4;
		mutable std::mutex m_MeasuredMutex;
		mutable std::vector<MeasuredFacts> m_Measured;
	};

}
