// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceDescriptors/ResourceDescriptor_AnimationClip.cpp,
// Code/EngineTools/Animation/Events/AnimationEventTracks.cpp, Code/Engine/Animation/Events/AnimationEvent_Foot.cpp,
// Code/Engine/Animation/Events/AnimationEvent_Transition.cpp
#include "stpch.h"
#include "Strata/Animation/AnimationClipSetup.h"

#include "Strata/Animation/SyncTrack.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace Strata
{

	namespace
	{

		constexpr std::string_view c_DocumentKey = "AnimationClipSetup";

		bool IsValidName(std::string_view name)
		{
			if (name.empty() || name.size() > AnimationClipSetup::c_MaxNameLength)
				return false;
			return std::none_of(name.begin(), name.end(), [](char character) { return static_cast<unsigned char>(character) < 0x20 || character == 0x7F; });
		}

		bool Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		}

		// Every member of an object must be one of `allowed` (documents and commands refuse what they would ignore).
		bool CheckMembers(const nlohmann::json& object, std::initializer_list<std::string_view> allowed, std::string_view what, std::string* outError)
		{
			for (const auto& [key, value] : object.items())
			{
				if (std::find(allowed.begin(), allowed.end(), std::string_view(key)) == allowed.end())
					return Fail(outError, fmt::format("{}: unknown member \"{}\"", what, key));
			}
			return true;
		}

		// An optional time in seconds: finite, 0 to c_MaxTime.
		bool ReadTime(const nlohmann::json& object, std::string_view key, float& inOut, std::string_view what, std::string* outError)
		{
			const nlohmann::json* value = JsonUtils::Find(object, key);
			if (!value)
				return true;
			if (!value->is_number())
				return Fail(outError, fmt::format("{}: \"{}\" must be a number of seconds", what, key));
			const double number = value->get<double>();
			if (!std::isfinite(number) || number < 0.0 || number > AnimationClipSetup::c_MaxTime)
				return Fail(outError, fmt::format("{}: \"{}\" must be 0 to {} seconds", what, key, AnimationClipSetup::c_MaxTime));
			inOut = static_cast<float>(number);
			return true;
		}

		bool ReadBool(const nlohmann::json& object, std::string_view key, bool& inOut, std::string_view what, std::string* outError)
		{
			const nlohmann::json* value = JsonUtils::Find(object, key);
			if (!value)
				return true;
			if (!value->is_boolean())
				return Fail(outError, fmt::format("{}: \"{}\" must be true or false", what, key));
			inOut = value->get<bool>();
			return true;
		}

		// An optional string member read into `out`; false when present but not a string.
		bool ReadString(const nlohmann::json& object, std::string_view key, std::string& out, std::string_view what, std::string* outError)
		{
			const nlohmann::json* value = JsonUtils::Find(object, key);
			if (!value)
				return true;
			if (!value->is_string())
				return Fail(outError, fmt::format("{}: \"{}\" must be a string", what, key));
			out = value->get<std::string>();
			return true;
		}

		AnimationEventTrackKind GetDefaultKind(AnimationEventType type)
		{
			return type == AnimationEventType::ID ? AnimationEventTrackKind::Immediate : AnimationEventTrackKind::Duration;
		}

		std::string DescribeEvent(const AnimationEventTrack& track, size_t index)
		{
			return fmt::format("Track '{}', event {}", track.Name, index);
		}

	}

	const char* AnimationEventTypeToString(AnimationEventType type)
	{
		switch (type)
		{
			case AnimationEventType::ID:         return "ID";
			case AnimationEventType::Foot:       return "Foot";
			case AnimationEventType::Transition: return "Transition";
		}
		return "ID";
	}

	std::optional<AnimationEventType> AnimationEventTypeFromString(std::string_view text)
	{
		for (AnimationEventType type : { AnimationEventType::ID, AnimationEventType::Foot, AnimationEventType::Transition })
		{
			if (text == AnimationEventTypeToString(type))
				return type;
		}
		return std::nullopt;
	}

	const char* FootPhaseToString(FootPhase phase)
	{
		switch (phase)
		{
			case FootPhase::LeftFootDown:     return "LeftFootDown";
			case FootPhase::RightFootPassing: return "RightFootPassing";
			case FootPhase::RightFootDown:    return "RightFootDown";
			case FootPhase::LeftFootPassing:  return "LeftFootPassing";
			case FootPhase::None:             return "None";
		}
		return "None";
	}

	std::optional<FootPhase> FootPhaseFromString(std::string_view text)
	{
		for (FootPhase phase : { FootPhase::LeftFootDown, FootPhase::RightFootPassing, FootPhase::RightFootDown, FootPhase::LeftFootPassing, FootPhase::None })
		{
			if (text == FootPhaseToString(phase))
				return phase;
		}
		return std::nullopt;
	}

	const char* TransitionRuleToString(TransitionRule rule)
	{
		switch (rule)
		{
			case TransitionRule::AllowTransition:              return "AllowTransition";
			case TransitionRule::ConditionallyAllowTransition: return "ConditionallyAllowTransition";
			case TransitionRule::BlockTransition:              return "BlockTransition";
		}
		return "AllowTransition";
	}

	std::optional<TransitionRule> TransitionRuleFromString(std::string_view text)
	{
		for (TransitionRule rule : { TransitionRule::AllowTransition, TransitionRule::ConditionallyAllowTransition, TransitionRule::BlockTransition })
		{
			if (text == TransitionRuleToString(rule))
				return rule;
		}
		return std::nullopt;
	}

	const char* AnimationEventTrackKindToString(AnimationEventTrackKind kind)
	{
		return kind == AnimationEventTrackKind::Duration ? "Duration" : "Immediate";
	}

	std::optional<AnimationEventTrackKind> AnimationEventTrackKindFromString(std::string_view text)
	{
		if (text == "Immediate")
			return AnimationEventTrackKind::Immediate;
		if (text == "Duration")
			return AnimationEventTrackKind::Duration;
		return std::nullopt;
	}

	////////////////////////////////////////////////////////////////////////////////
	// AnimationClipSetupData
	////////////////////////////////////////////////////////////////////////////////

	const AnimationEventTrack* AnimationClipSetupData::FindTrack(std::string_view name) const
	{
		for (const AnimationEventTrack& track : Tracks)
		{
			if (track.Name == name)
				return &track;
		}
		return nullptr;
	}

	AnimationEventTrack* AnimationClipSetupData::FindTrack(std::string_view name)
	{
		return const_cast<AnimationEventTrack*>(std::as_const(*this).FindTrack(name));
	}

	const AnimationEventTrack* AnimationClipSetupData::FindSyncTrack() const
	{
		for (const AnimationEventTrack& track : Tracks)
		{
			if (track.IsSyncTrack)
				return &track;
		}
		return nullptr;
	}

	////////////////////////////////////////////////////////////////////////////////
	// AnimationClipSetup
	////////////////////////////////////////////////////////////////////////////////

	bool AnimationClipSetup::Validate(const AnimationClipSetupData& data, std::string* outError)
	{
		if (!data.Clip.IsValid())
			return Fail(outError, "The clip setup names no animation clip (\"Clip\")");
		if (data.Tracks.size() > c_MaxTracks)
			return Fail(outError, fmt::format("A clip has at most {} event tracks ({} given)", c_MaxTracks, data.Tracks.size()));

		std::unordered_set<std::string> names;
		const AnimationEventTrack* syncTrack = nullptr;
		for (const AnimationEventTrack& track : data.Tracks)
		{
			if (!IsValidName(track.Name))
				return Fail(outError, fmt::format("Track name '{}' must be 1 to {} characters without control characters", track.Name, c_MaxNameLength));
			if (!names.insert(track.Name).second)
				return Fail(outError, fmt::format("Two tracks are named '{}'", track.Name));
			// Esoterica's tracks: ID tracks hold moments or spans, foot phases and transition markers are spans.
			if (track.Type != AnimationEventType::ID && track.Kind != AnimationEventTrackKind::Duration)
				return Fail(outError, fmt::format("Track '{}': {} tracks hold duration events", track.Name, AnimationEventTypeToString(track.Type)));
			if (track.Measured && track.Type != AnimationEventType::Foot && (track.Type != AnimationEventType::ID || track.Kind != AnimationEventTrackKind::Immediate))
				return Fail(outError, fmt::format("Track '{}': only a Foot track and a track of ID moments are measured", track.Name));
			if (track.Events.size() > c_MaxEventsPerTrack)
				return Fail(outError, fmt::format("Track '{}' has {} events (at most {})", track.Name, track.Events.size(), c_MaxEventsPerTrack));
			if (track.IsSyncTrack)
			{
				if (syncTrack)
					return Fail(outError, fmt::format("Tracks '{}' and '{}' are both the sync track (a clip has at most one)", syncTrack->Name, track.Name));
				syncTrack = &track;
				if (track.Events.size() > SyncTrack::c_MaxEvents)
					return Fail(outError, fmt::format("The sync track '{}' has {} events (a sync track has at most {})", track.Name, track.Events.size(), SyncTrack::c_MaxEvents));
			}

			for (size_t index = 0; index < track.Events.size(); index++)
			{
				const AnimationClipEvent& event = track.Events[index];
				const std::string what = DescribeEvent(track, index);
				if (!std::isfinite(event.StartTime) || event.StartTime < 0.0f || event.StartTime > c_MaxTime)
					return Fail(outError, fmt::format("{}: the start must be 0 to {} seconds", what, c_MaxTime));
				if (!std::isfinite(event.Duration) || event.Duration < 0.0f || event.StartTime + event.Duration > c_MaxTime)
					return Fail(outError, fmt::format("{}: the duration must not be negative, and the event must end within {} seconds", what, c_MaxTime));
				if (track.Kind == AnimationEventTrackKind::Immediate && event.Duration != 0.0f)
					return Fail(outError, fmt::format("{}: events of immediate tracks have no duration", what));
				if (track.Kind == AnimationEventTrackKind::Duration && !(event.Duration > 0.0f))
					return Fail(outError, fmt::format("{}: events of duration tracks last longer than 0 seconds", what));
				switch (track.Type)
				{
					case AnimationEventType::ID:
						if (!IsValidName(event.ID))
							return Fail(outError, fmt::format("{}: the ID must be 1 to {} characters without control characters", what, c_MaxNameLength));
						break;
					case AnimationEventType::Transition:
						if (!event.ID.empty() && !IsValidName(event.ID))
							return Fail(outError, fmt::format("{}: the marker ID must be empty or 1 to {} characters without control characters", what, c_MaxNameLength));
						break;
					case AnimationEventType::Foot:
						if (!event.ID.empty())
							return Fail(outError, fmt::format("{}: foot events have no ID (their phase names them)", what));
						break;
				}
			}

			// Esoterica's compiler: two sync events starting together would make an event of no length.
			if (track.IsSyncTrack)
			{
				std::vector<float> starts;
				starts.reserve(track.Events.size());
				for (const AnimationClipEvent& event : track.Events)
					starts.push_back(event.StartTime);
				std::sort(starts.begin(), starts.end());
				for (size_t index = 1; index < starts.size(); index++)
				{
					if (starts[index] - starts[index - 1] < c_SyncStartTolerance)
						return Fail(outError, fmt::format("The sync track '{}' has two events starting at {} seconds", track.Name, starts[index]));
				}
			}
		}
		return true;
	}

	void AnimationClipSetup::SortEvents(AnimationClipSetupData& data)
	{
		for (AnimationEventTrack& track : data.Tracks)
		{
			std::stable_sort(track.Events.begin(), track.Events.end(),
				[](const AnimationClipEvent& a, const AnimationClipEvent& b) { return a.StartTime < b.StartTime; });
		}
	}

	Ref<AnimationClipSetup> AnimationClipSetup::Create(AnimationClipSetupData data, std::string* outError)
	{
		if (!Validate(data, outError))
			return nullptr;
		SortEvents(data);
		Ref<AnimationClipSetup> setup(new AnimationClipSetup());
		setup->m_Data = std::move(data);
		return setup;
	}

	std::optional<AnimationClipEvent> AnimationClipSetup::EventFromJson(const nlohmann::json& object, AnimationEventType type, AnimationEventTrackKind kind,
		std::string* outError)
	{
		if (!object.is_object())
		{
			Fail(outError, "An event must be an object");
			return std::nullopt;
		}
		const std::string_view what = "Event";
		// The members its type uses, and Duration only in duration tracks.
		bool membersValid = false;
		const bool duration = kind == AnimationEventTrackKind::Duration;
		switch (type)
		{
			case AnimationEventType::ID:
				membersValid = duration ? CheckMembers(object, { "Start", "Duration", "ID" }, what, outError) : CheckMembers(object, { "Start", "ID" }, what, outError);
				break;
			case AnimationEventType::Foot:
				membersValid = duration ? CheckMembers(object, { "Start", "Duration", "Foot" }, what, outError) : CheckMembers(object, { "Start", "Foot" }, what, outError);
				break;
			case AnimationEventType::Transition:
				membersValid = duration ? CheckMembers(object, { "Start", "Duration", "Rule", "ID" }, what, outError)
					: CheckMembers(object, { "Start", "Rule", "ID" }, what, outError);
				break;
		}
		if (!membersValid)
			return std::nullopt;

		AnimationClipEvent event;
		if (!JsonUtils::Find(object, "Start"))
		{
			Fail(outError, "Event: \"Start\" (seconds) is required");
			return std::nullopt;
		}
		if (!ReadTime(object, "Start", event.StartTime, what, outError) || !ReadTime(object, "Duration", event.Duration, what, outError)
			|| !ReadString(object, "ID", event.ID, what, outError))
			return std::nullopt;
		if (type == AnimationEventType::Foot)
		{
			std::string phase = FootPhaseToString(FootPhase::LeftFootDown);
			if (!ReadString(object, "Foot", phase, what, outError))
				return std::nullopt;
			const std::optional<FootPhase> parsed = FootPhaseFromString(phase);
			if (!parsed)
			{
				Fail(outError, fmt::format("Event: unknown foot phase '{}' (LeftFootDown, RightFootPassing, RightFootDown, LeftFootPassing or None)", phase));
				return std::nullopt;
			}
			event.Foot = *parsed;
		}
		if (type == AnimationEventType::Transition)
		{
			std::string rule = TransitionRuleToString(TransitionRule::AllowTransition);
			if (!ReadString(object, "Rule", rule, what, outError))
				return std::nullopt;
			const std::optional<TransitionRule> parsed = TransitionRuleFromString(rule);
			if (!parsed)
			{
				Fail(outError, fmt::format("Event: unknown transition rule '{}' (AllowTransition, ConditionallyAllowTransition or BlockTransition)", rule));
				return std::nullopt;
			}
			event.Rule = *parsed;
		}
		return event;
	}

	std::optional<AnimationEventTrack> AnimationClipSetup::TrackFromJson(const nlohmann::json& object, std::string* outError)
	{
		if (!object.is_object())
		{
			Fail(outError, "A track must be an object");
			return std::nullopt;
		}
		if (!CheckMembers(object, { "Name", "Type", "Kind", "Sync", "Measured", "Events" }, "Track", outError))
			return std::nullopt;
		AnimationEventTrack track;
		std::string type = "ID";
		if (!ReadString(object, "Name", track.Name, "Track", outError) || !ReadString(object, "Type", type, "Track", outError))
			return std::nullopt;
		if (!JsonUtils::Find(object, "Name"))
		{
			Fail(outError, "Track: \"Name\" is required");
			return std::nullopt;
		}
		const std::optional<AnimationEventType> parsedType = AnimationEventTypeFromString(type);
		if (!parsedType)
		{
			Fail(outError, fmt::format("Track '{}': unknown type '{}' (ID, Foot or Transition)", track.Name, type));
			return std::nullopt;
		}
		track.Type = *parsedType;
		std::string kind = AnimationEventTrackKindToString(GetDefaultKind(track.Type));
		if (!ReadString(object, "Kind", kind, "Track", outError))
			return std::nullopt;
		const std::optional<AnimationEventTrackKind> parsedKind = AnimationEventTrackKindFromString(kind);
		if (!parsedKind)
		{
			Fail(outError, fmt::format("Track '{}': unknown kind '{}' (Immediate or Duration)", track.Name, kind));
			return std::nullopt;
		}
		track.Kind = *parsedKind;
		if (!ReadBool(object, "Sync", track.IsSyncTrack, "Track", outError) || !ReadBool(object, "Measured", track.Measured, "Track", outError))
			return std::nullopt;

		if (const nlohmann::json* events = JsonUtils::Find(object, "Events"))
		{
			if (!events->is_array())
			{
				Fail(outError, fmt::format("Track '{}': \"Events\" must be an array", track.Name));
				return std::nullopt;
			}
			if (events->size() > c_MaxEventsPerTrack)
			{
				Fail(outError, fmt::format("Track '{}' has {} events (at most {})", track.Name, events->size(), c_MaxEventsPerTrack));
				return std::nullopt;
			}
			for (size_t index = 0; index < events->size(); index++)
			{
				std::string error;
				std::optional<AnimationClipEvent> event = EventFromJson((*events)[index], track.Type, track.Kind, &error);
				if (!event)
				{
					Fail(outError, fmt::format("{}: {}", DescribeEvent(track, index), error));
					return std::nullopt;
				}
				track.Events.push_back(std::move(*event));
			}
		}
		return track;
	}

	std::optional<AnimationClipSetupData> AnimationClipSetup::DataFromJson(const nlohmann::json& content, std::string* outError)
	{
		if (!content.is_object())
		{
			Fail(outError, "The clip setup must be an object");
			return std::nullopt;
		}
		if (!CheckMembers(content, { "Clip", "Loop", "RootMotion", "Tracks" }, "Clip setup", outError))
			return std::nullopt;
		AnimationClipSetupData data;
		const nlohmann::json* clip = JsonUtils::Find(content, "Clip");
		const std::optional<UUID> handle = clip ? UUIDFromJson(*clip) : std::nullopt;
		if (!handle || !handle->IsValid())
		{
			Fail(outError, "Clip setup: \"Clip\" must be the handle of an animation clip");
			return std::nullopt;
		}
		data.Clip = *handle;
		if (!ReadBool(content, "Loop", data.Loop, "Clip setup", outError) || !ReadBool(content, "RootMotion", data.RootMotion, "Clip setup", outError))
			return std::nullopt;
		if (const nlohmann::json* tracks = JsonUtils::Find(content, "Tracks"))
		{
			if (!tracks->is_array())
			{
				Fail(outError, "Clip setup: \"Tracks\" must be an array");
				return std::nullopt;
			}
			if (tracks->size() > c_MaxTracks)
			{
				Fail(outError, fmt::format("A clip has at most {} event tracks ({} given)", c_MaxTracks, tracks->size()));
				return std::nullopt;
			}
			for (const nlohmann::json& object : *tracks)
			{
				std::optional<AnimationEventTrack> track = TrackFromJson(object, outError);
				if (!track)
					return std::nullopt;
				data.Tracks.push_back(std::move(*track));
			}
		}
		if (!Validate(data, outError))
			return std::nullopt;
		SortEvents(data);
		return data;
	}

	nlohmann::json AnimationClipSetup::EventToJson(const AnimationEventTrack& track, const AnimationClipEvent& event)
	{
		nlohmann::json object = { { "Start", FloatToJson(event.StartTime) } };
		if (track.Kind == AnimationEventTrackKind::Duration)
			object["Duration"] = FloatToJson(event.Duration);
		switch (track.Type)
		{
			case AnimationEventType::ID:
				object["ID"] = event.ID;
				break;
			case AnimationEventType::Foot:
				object["Foot"] = FootPhaseToString(event.Foot);
				break;
			case AnimationEventType::Transition:
				object["Rule"] = TransitionRuleToString(event.Rule);
				object["ID"] = event.ID;
				break;
		}
		return object;
	}

	nlohmann::json AnimationClipSetup::TrackToJson(const AnimationEventTrack& track)
	{
		nlohmann::json events = nlohmann::json::array();
		for (const AnimationClipEvent& event : track.Events)
			events.push_back(EventToJson(track, event));
		nlohmann::json object = { { "Name", track.Name }, { "Type", AnimationEventTypeToString(track.Type) }, { "Kind", AnimationEventTrackKindToString(track.Kind) },
			{ "Sync", track.IsSyncTrack }, { "Events", std::move(events) } };
		if (track.Measured)
			object["Measured"] = true;
		return object;
	}

	nlohmann::json AnimationClipSetup::DataToJson(const AnimationClipSetupData& data)
	{
		nlohmann::json tracks = nlohmann::json::array();
		for (const AnimationEventTrack& track : data.Tracks)
			tracks.push_back(TrackToJson(track));
		return { { "Clip", UUIDToJson(data.Clip) }, { "Loop", data.Loop }, { "RootMotion", data.RootMotion }, { "Tracks", std::move(tracks) } };
	}

	namespace
	{

		const nlohmann::json* ReadSetupDocument(const nlohmann::json& json, std::string* outError)
		{
			const nlohmann::json* header = JsonUtils::Find(json, "Strata");
			if (!header || !header->is_object() || JsonUtils::GetString(*header, "Format") != c_DocumentKey)
			{
				Fail(outError, "Not a Strata animation clip setup document");
				return nullptr;
			}
			const uint64_t version = JsonUtils::GetUInt(*header, "Version", 0);
			if (version == 0 || version > AnimationClipSetup::c_FormatVersion)
			{
				Fail(outError, fmt::format("Unsupported animation clip setup version {}", version));
				return nullptr;
			}
			const nlohmann::json* content = JsonUtils::Find(json, c_DocumentKey);
			if (!content || !content->is_object())
			{
				Fail(outError, "The document has no \"AnimationClipSetup\" object");
				return nullptr;
			}
			return content;
		}

	}

	Ref<AnimationClipSetup> AnimationClipSetup::FromJson(const nlohmann::json& document, std::string* outError)
	{
		const nlohmann::json* content = ReadSetupDocument(document, outError);
		if (!content)
			return nullptr;
		std::optional<AnimationClipSetupData> data = DataFromJson(*content, outError);
		if (!data)
			return nullptr;
		return Create(std::move(*data), outError);
	}

	Ref<AnimationClipSetup> AnimationClipSetup::Deserialize(std::span<const uint8_t> data, std::string* outError)
	{
		const std::optional<nlohmann::json> json = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), outError);
		if (!json)
			return nullptr;
		return FromJson(*json, outError);
	}

	bool AnimationClipSetup::CollectReferences(const nlohmann::json& document, std::vector<AssetHandle>& outReferences, std::string* outError)
	{
		const nlohmann::json* content = ReadSetupDocument(document, outError);
		if (!content)
			return false;
		const std::optional<AnimationClipSetupData> data = DataFromJson(*content, outError);
		if (!data)
			return false;
		outReferences.push_back(data->Clip);
		return true;
	}

	nlohmann::json AnimationClipSetup::Serialize() const
	{
		nlohmann::json json;
		const bool measured = std::any_of(m_Data.Tracks.begin(), m_Data.Tracks.end(), [](const AnimationEventTrack& track) { return track.Measured; });
		json["Strata"] = { { "Format", c_DocumentKey }, { "Version", measured ? c_FormatVersion : 1u } };
		json[std::string(c_DocumentKey)] = DataToJson(m_Data);
		return json;
	}

	AssetMemoryUsage AnimationClipSetup::GetMemoryUsage() const
	{
		uint64_t bytes = sizeof(AnimationClipSetup) + m_Data.Tracks.capacity() * sizeof(AnimationEventTrack);
		for (const AnimationEventTrack& track : m_Data.Tracks)
		{
			bytes += track.Name.capacity() + track.Events.capacity() * sizeof(AnimationClipEvent);
			for (const AnimationClipEvent& event : track.Events)
				bytes += event.ID.capacity();
		}
		// The bound form (the clip is an asset of its own and counts there).
		bytes += m_Events.GetMemoryUsage();
		return AssetMemoryUsage { bytes };
	}

}
