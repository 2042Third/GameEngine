// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Timeline/Timeline.cpp (filling gaps between duration items)
#include "Editor/AssetFileAction.h"
#include "Editor/ClipDrafts.h"
#include "Editor/ClipMotion.h"
#include "Editor/ClipPlayback.h"
#include "Editor/ClipSetupEdit.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ModelClipEdit.h"
#include "Editor/SceneEdit.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The clip.* commands: animation clip setups (".stclip"), the events, sync track, looping and root motion of an imported
// clip that animation graphs play. Every edit is one undo step (ClipSetupEdit::SetData), and the clip timeline makes its
// edits through these commands. clip.rename, clip.mirror, clip.derive and clip.remove edit a model's clips themselves, in the file beside
// the model (ModelClipEdit); clip.play shows one in the Scene view (ClipPlayback).

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		constexpr const char* c_EventFields = "Events: {\"Start\": seconds, \"Duration\": seconds (duration tracks only, above 0), \"ID\": text (ID tracks: "
			"required; Transition tracks: optional marker id), \"Foot\": \"LeftFootDown\" | \"RightFootPassing\" | \"RightFootDown\" | "
			"\"LeftFootPassing\" | \"None\" (Foot tracks), \"Rule\": \"AllowTransition\" | \"ConditionallyAllowTransition\" | \"BlockTransition\" "
			"(Transition tracks)}";

		nlohmann::json TracksSchema()
		{
			return { { "type", "array" }, { "items", { { "type", "object" } } },
				{ "description", std::string("Event tracks: [{\"Name\" (unique), \"Type\": \"ID\" | \"Foot\" (foot phases) | \"Transition\" (where "
					"transitions may leave the state), \"Kind\": \"Immediate\" (moments; ID tracks only, their default) | \"Duration\" (spans), "
					"\"Sync\": true for the track whose events make the clip's sync track (at most one), \"Measured\": true for a Foot or Footsteps track that holds "
					"what the clip's feet do and follows the clip (without Events it is filled in; with others than the clip's it is a track like any other), "
					"\"Events\": [...]}]. ") + c_EventFields } };
		}

		// "Measured" tracks somebody gives: without events they get what the clip's feet do; those with other events than that are theirs.
		bool FillMeasuredTracks(const EditorContext& context, AnimationClipSetupData& data, std::string& outError)
		{
			for (AnimationEventTrack& track : data.Tracks)
			{
				if (!track.Measured)
					continue;
				AnimationClipSetupData measured;
				measured.Clip = data.Clip;
				measured.Tracks = { track };
				std::string error;
				const bool found = ClipSetupEdit::MeasureTracks(context, measured, false, &error);
				if (!track.Events.empty())
				{
					track.Measured = found && measured.Tracks[0].Events == track.Events;
					continue;
				}
				if (!found)
				{
					outError = fmt::format("Track '{}': {}", track.Name, error);
					return false;
				}
				track = std::move(measured.Tracks[0]);
			}
			return true;
		}

		// An optional number of seconds; records the problem in `arguments` when it is not one.
		std::optional<float> ReadSeconds(const nlohmann::json& parameters, std::string_view name, CommandArguments& arguments)
		{
			const auto value = parameters.find(name);
			if (value == parameters.end() || value->is_null())
				return std::nullopt;
			if (!value->is_number() || !std::isfinite(value->get<double>()) || value->get<double>() < 0.0
				|| value->get<double>() > static_cast<double>(AnimationClipSetup::c_MaxTime))
			{
				arguments.SetError(fmt::format("Parameter '{}' must be a number of seconds from 0 to {}", name, AnimationClipSetup::c_MaxTime));
				return std::nullopt;
			}
			return static_cast<float>(value->get<double>());
		}

		std::optional<bool> ReadOptionalBool(const nlohmann::json& parameters, std::string_view name, CommandArguments& arguments)
		{
			const auto value = parameters.find(name);
			if (value == parameters.end() || value->is_null())
				return std::nullopt;
			if (!value->is_boolean())
			{
				arguments.SetError(fmt::format("Parameter '{}' must be true or false", name));
				return std::nullopt;
			}
			return value->get<bool>();
		}

		// The tracks of a "tracks" parameter (the document's form); null with the problem.
		std::optional<std::vector<AnimationEventTrack>> ReadTracks(const nlohmann::json& parameters, std::string& outError)
		{
			const auto tracks = parameters.find("tracks");
			if (tracks == parameters.end() || tracks->is_null())
				return std::vector<AnimationEventTrack>();
			if (!tracks->is_array())
			{
				outError = "Parameter 'tracks' must be an array of tracks";
				return std::nullopt;
			}
			std::vector<AnimationEventTrack> result;
			for (const nlohmann::json& object : *tracks)
			{
				std::optional<AnimationEventTrack> track = AnimationClipSetup::TrackFromJson(object, &outError);
				if (!track)
					return std::nullopt;
				result.push_back(std::move(*track));
			}
			return result;
		}

		std::string ListTracks(const AnimationClipSetupData& data)
		{
			std::string names;
			for (const AnimationEventTrack& track : data.Tracks)
				names += (names.empty() ? "" : ", ") + track.Name;
			return names.empty() ? "none" : names;
		}

		// The track a "track" parameter names, recording the problem when there is none.
		AnimationEventTrack* FindTrack(AnimationClipSetupData& data, const std::string& name, CommandArguments& arguments, std::string_view parameter = "track")
		{
			AnimationEventTrack* track = data.FindTrack(name);
			if (!track)
				arguments.SetError(fmt::format("Parameter '{}': the clip has no track '{}' (its tracks: {})", parameter, name, ListTracks(data)));
			return track;
		}

		// The event an "event" index names in a track, recording the problem when there is none.
		int64_t ReadEventIndex(CommandArguments& arguments, const AnimationEventTrack* track)
		{
			const int64_t index = arguments.GetInt("event", -1, 0, static_cast<int64_t>(AnimationClipSetup::c_MaxEventsPerTrack) - 1);
			if (!arguments.IsValid() || !track)
				return -1;
			if (index < 0 || static_cast<size_t>(index) >= track->Events.size())
			{
				arguments.SetError(fmt::format("Parameter 'event': track '{}' has {} events (indices from 0, by start time)", track->Name, track->Events.size()));
				return -1;
			}
			return index;
		}

		// Inserts an event where sorting by start keeps it (after events starting at the same time); its index.
		size_t InsertEvent(AnimationEventTrack& track, AnimationClipEvent event)
		{
			const auto position = std::upper_bound(track.Events.begin(), track.Events.end(), event.StartTime,
				[](float start, const AnimationClipEvent& other) { return start < other.StartTime; });
			const size_t index = static_cast<size_t>(position - track.Events.begin());
			track.Events.insert(position, std::move(event));
			return index;
		}

		// Commits edited data in one undo step and answers with the setup as clip.info describes it (plus `extra`). Events
		// past the clip's end and invalid content are refused before anything changes.
		EditorCommandResult CommitSetup(EditorContext& context, AssetHandle handle, const AnimationClipSetupData& data, const std::string& action,
			nlohmann::json extra = nlohmann::json::object())
		{
			std::string error;
			EditorCommandError kind = EditorCommandError::Failed;
			if (!AnimationClipSetup::Validate(data, &error))
				return EditorCommandResult::InvalidParameters(fmt::format("Invalid clip setup: {}", error));
			const std::optional<float> duration = ClipSetupEdit::GetClipDuration(data.Clip, &error, &kind);
			if (!duration)
				return EditorCommandResult::Fail(error, kind);
			if (!ClipSetupEdit::CheckEventTimes(data, *duration, &error))
				return EditorCommandResult::InvalidParameters(error);
			const std::string name = fmt::format("{} in {}", action, context.GetAssetManager()->GetMetadata(handle)->Name);
			if (!ClipSetupEdit::SetData(context, handle, data, name, {}, &error, &kind))
				return EditorCommandResult::Fail(error, kind);
			const Ref<AnimationClipSetup> loaded = AssetManager::LoadAssetSync<AnimationClipSetup>(handle);
			if (!loaded)
				return EditorCommandResult::Fail(fmt::format("Loading the clip setup failed: {}", context.GetAssetManager()->GetAssetError(handle)));
			nlohmann::json result = ClipSetupEdit::Describe(handle, loaded);
			for (auto& [key, value] : extra.items())
				result[key] = value;
			return EditorCommandResult::Ok(std::move(result));
		}

		// Resolves the "clip" parameter and reads the setup's data; the failure as a result otherwise.
		std::optional<EditorCommandResult> ReadSetup(EditorContext& context, CommandArguments& arguments, AssetHandle& outHandle, AnimationClipSetupData& outData)
		{
			if (!context.GetAssetManager())
				return EditorCommandResult::Fail("No project is open (project.open or project.create)");
			outHandle = ResolveAsset(context, arguments, "clip", AssetType::AnimationClipSetup);
			if (!arguments.IsValid())
				return arguments.Fail();
			std::string error;
			EditorCommandError kind = EditorCommandError::Failed;
			std::optional<AnimationClipSetupData> data = ClipSetupEdit::GetData(context, outHandle, &error, &kind);
			if (!data)
				return EditorCommandResult::Fail(error, kind);
			outData = std::move(*data);
			return std::nullopt;
		}

		// The event of addEvent's flat parameters for a track of a type and kind, checked as the document checks events.
		std::optional<AnimationClipEvent> ReadEventParameters(const nlohmann::json& parameters, const AnimationEventTrack& track, CommandArguments& arguments)
		{
			const std::optional<float> start = ReadSeconds(parameters, "start", arguments);
			const std::optional<float> duration = ReadSeconds(parameters, "duration", arguments);
			const std::string id = arguments.GetString("id", std::string());
			const std::string foot = arguments.GetString("foot", std::string());
			const std::string rule = arguments.GetString("rule", std::string());
			if (!arguments.IsValid())
				return std::nullopt;
			if (!start)
			{
				arguments.SetError("Parameter 'start' (seconds) is required");
				return std::nullopt;
			}
			const char* type = AnimationEventTypeToString(track.Type);
			if (arguments.Has("foot") && track.Type != AnimationEventType::Foot)
				arguments.SetError(fmt::format("Parameter 'foot' applies to Foot tracks; '{}' is a {} track", track.Name, type));
			if (arguments.Has("rule") && track.Type != AnimationEventType::Transition)
				arguments.SetError(fmt::format("Parameter 'rule' applies to Transition tracks; '{}' is a {} track", track.Name, type));
			if (arguments.Has("id") && track.Type == AnimationEventType::Foot)
				arguments.SetError(fmt::format("Parameter 'id' does not apply to Foot tracks (the phase names a foot event); '{}' is one", track.Name));
			if (track.Kind == AnimationEventTrackKind::Immediate && duration.value_or(0.0f) != 0.0f)
				arguments.SetError(fmt::format("Track '{}' holds immediate events: they have no duration", track.Name));
			if (track.Kind == AnimationEventTrackKind::Duration && !(duration.value_or(0.0f) > 0.0f))
				arguments.SetError(fmt::format("Track '{}' holds duration events: 'duration' (seconds, above 0) is required", track.Name));
			if (!arguments.IsValid())
				return std::nullopt;

			AnimationClipEvent event;
			event.StartTime = *start;
			event.Duration = track.Kind == AnimationEventTrackKind::Duration ? *duration : 0.0f;
			event.ID = id;
			if (track.Type == AnimationEventType::Foot && !foot.empty())
			{
				const std::optional<FootPhase> phase = FootPhaseFromString(foot);
				if (!phase)
				{
					arguments.SetError(fmt::format("Parameter 'foot': unknown phase '{}' (LeftFootDown, RightFootPassing, RightFootDown, LeftFootPassing or None)", foot));
					return std::nullopt;
				}
				event.Foot = *phase;
			}
			if (track.Type == AnimationEventType::Transition && !rule.empty())
			{
				const std::optional<TransitionRule> parsed = TransitionRuleFromString(rule);
				if (!parsed)
				{
					arguments.SetError(fmt::format("Parameter 'rule': unknown rule '{}' (AllowTransition, ConditionallyAllowTransition or BlockTransition)", rule));
					return std::nullopt;
				}
				event.Rule = *parsed;
			}
			return event;
		}

	}

	namespace
	{

		// Whether two joints can be a skeleton's feet; else why not, with those that reach the ground at rest.
		bool CheckFeet(const Skeleton& skeleton, const std::string& left, const std::string& right, std::string& outError)
		{
			for (const std::string& name : { left, right })
			{
				if (skeleton.FindJoint(name) != c_NoJoint)
					continue;
				constexpr float c_NearGround = 0.15f; // Of the figure's height
				constexpr size_t c_MaxNamed = 16;
				std::vector<glm::mat4> rest(skeleton.GetJointCount());
				skeleton.ComputeModelTransforms(skeleton.GetRestPose(), rest);
				const auto [lowest, highest] = std::minmax_element(rest.begin(), rest.end(), [](const glm::mat4& a, const glm::mat4& b) { return a[3].y < b[3].y; });
				const float ground = (*lowest)[3].y + ((*highest)[3].y - (*lowest)[3].y) * c_NearGround;
				std::string grounded;
				size_t named = 0;
				for (size_t joint = 0; joint < rest.size() && named < c_MaxNamed; joint++)
				{
					if (rest[joint][3].y > ground)
						continue;
					grounded += (grounded.empty() ? "" : ", ") + skeleton.GetJointNames()[joint];
					named++;
				}
				outError = fmt::format("The model has no joint '{}'. Its joints near the ground at rest: {}", name, grounded);
				return false;
			}
			// The rule is the skeleton's own, on a copy.
			const Ref<Skeleton> copy = Skeleton::Create(skeleton.GetJointNames(), skeleton.GetParents(), skeleton.GetRestPose(), skeleton.GetRootMotionJoint(), &outError);
			return copy && copy->SetFeet(copy->FindJoint(left), copy->FindJoint(right), &outError);
		}

	}

	void RegisterClipCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "clip.create",
			"Creates an animation clip setup (.stclip) for an imported animation clip: its events (ID events such as footstep sounds, Foot phases, "
			"Transition markers; moments or spans, in seconds of the clip), the track whose events make its sync track (which keeps blended clips in "
			"phase), and whether animation graphs may loop it and sample its root motion. Animation graphs (version 2 controllers) play it through a "
			"Clip node naming the setup in place of the clip: its ID and Foot events reach scripts' OnAnimationEvent, and FootIK locks feet by its "
			"Foot phases. Version 1 controllers and an Animator's own Clip play bare clips and never see these events. Without tracks, a clip whose feet step starts "
			"with two that are measured: Feet (its sync track) and Footsteps (an event where a foot lands). A track with \"Measured\": true follows the "
			"clip when it is exported again, as long as the clip carries its steps (clips from Blender, and those of a model with the import setting "
			"ClipSteps); changing one of its events ends that. Returns it as clip.info describes it.",
			ObjectSchema({ { "path", StringSchema("Path relative to the asset directory, ending in .stclip, e.g. \"Animations/Walk.stclip\"") },
				{ "source", AssetSchema("The animation clip it sets up (animation.info lists a model's clips)") },
				{ "loop", BoolSchema("Whether graphs play it looping (default true)") },
				{ "rootMotion", BoolSchema("Whether graphs sample its root motion (default true)") },
				{ "tracks", TracksSchema() } }, { "path", "source" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const std::string path = arguments.GetString("path");
				AnimationClipSetupData data;
				data.Clip = ResolveAsset(context, arguments, "source", AssetType::AnimationClip);
				data.Loop = ReadOptionalBool(parameters, "loop", arguments).value_or(true);
				data.RootMotion = ReadOptionalBool(parameters, "rootMotion", arguments).value_or(true);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!path.ends_with(GetNativeAssetExtension(AssetType::AnimationClipSetup)))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'path': '{}' must end in .stclip", path));
				std::string error;
				std::optional<std::vector<AnimationEventTrack>> tracks = ReadTracks(parameters, error);
				if (!tracks)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid clip setup: {}", error));
				data.Tracks = std::move(*tracks);
				// Without tracks it starts with what the clip's feet do.
				if (arguments.Has("tracks") ? !FillMeasuredTracks(context, data, error) : !ClipSetupEdit::MeasureTracks(context, data, true, &error))
					return EditorCommandResult::InvalidParameters(error);
				if (!AnimationClipSetup::Validate(data, &error))
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid clip setup: {}", error));
				EditorCommandError kind = EditorCommandError::Failed;
				const std::optional<float> duration = ClipSetupEdit::GetClipDuration(data.Clip, &error, &kind);
				if (!duration)
					return EditorCommandResult::Fail(error, kind);
				if (!ClipSetupEdit::CheckEventTimes(data, *duration, &error))
					return EditorCommandResult::InvalidParameters(error);
				const std::optional<std::string> document = ClipSetupEdit::BuildDocument(data, &error);
				if (!document)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid clip setup: {}", error));
				const AssetHandle handle = assets->CreateNativeAsset(path, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(document->data()), document->size()), &error);
				if (!handle.IsValid())
					return EditorCommandResult::Fail(error);
				const Ref<AnimationClipSetup> setup = AssetManager::LoadAssetSync<AnimationClipSetup>(handle);
				if (!setup)
					return EditorCommandResult::Fail(fmt::format("Loading the clip setup failed: {}", assets->GetAssetError(handle)));
				return EditorCommandResult::Ok(ClipSetupEdit::Describe(handle, setup));
			} });

		registry.Register({ "clip.setEvents",
			"Replaces all event tracks of an animation clip setup (the tracks given are the setup's tracks afterwards; [] removes them all; one with \"Measured\": true and no Events gets what the clip's feet do and follows it). One "
			"undo step; graphs and previews use the new events at once. Returns the setup as clip.info describes it.",
			ObjectSchema({ { "clip", AssetSchema("The animation clip setup (.stclip)") }, { "tracks", TracksSchema() } }, { "clip", "tracks" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				AssetHandle handle;
				AnimationClipSetupData data;
				if (std::optional<EditorCommandResult> failed = ReadSetup(context, arguments, handle, data))
					return std::move(*failed);
				std::string error;
				std::optional<std::vector<AnimationEventTrack>> tracks = ReadTracks(parameters, error);
				if (!tracks)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid clip setup: {}", error));
				data.Tracks = std::move(*tracks);
				if (!FillMeasuredTracks(context, data, error))
					return EditorCommandResult::InvalidParameters(error);
				AnimationClipSetup::SortEvents(data);
				return CommitSetup(context, handle, data, "Set events");
			} });

		registry.Register({ "clip.setOptions",
			"Changes an animation clip setup's source clip, looping or root motion (those given; the events stay, and must fit a new source clip). One "
			"undo step. Returns the setup as clip.info describes it.",
			ObjectSchema({ { "clip", AssetSchema("The animation clip setup (.stclip)") },
				{ "source", AssetSchema("Another animation clip to set up") },
				{ "loop", BoolSchema("Whether graphs play it looping") },
				{ "rootMotion", BoolSchema("Whether graphs sample its root motion") } }, { "clip" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				AssetHandle handle;
				AnimationClipSetupData data;
				if (std::optional<EditorCommandResult> failed = ReadSetup(context, arguments, handle, data))
					return std::move(*failed);
				if (arguments.Has("source"))
					data.Clip = ResolveAsset(context, arguments, "source", AssetType::AnimationClip);
				if (const std::optional<bool> loop = ReadOptionalBool(parameters, "loop", arguments))
					data.Loop = *loop;
				if (const std::optional<bool> rootMotion = ReadOptionalBool(parameters, "rootMotion", arguments))
					data.RootMotion = *rootMotion;
				if (!arguments.IsValid())
					return arguments.Fail();
				// Measured tracks go with the clip; those of a clip without steps keep the events and follow nothing.
				if (arguments.Has("source") && !ClipSetupEdit::MeasureTracks(context, data, false))
				{
					for (AnimationEventTrack& track : data.Tracks)
						track.Measured = false;
				}
				return CommitSetup(context, handle, data, "Set options");
			} });

		registry.Register({ "clip.addEvent",
			"Adds an event to a track of an animation clip setup: an ID event (id), a Foot phase (foot) or a Transition marker (rule, optional id), at "
			"start seconds, lasting duration seconds in duration tracks. A track that does not exist yet is made (trackType, default ID; immediate "
			"without a duration, a duration track with one). One undo step. Returns the setup and the event's index in its track (events are by "
			"start time).",
			ObjectSchema({ { "clip", AssetSchema("The animation clip setup (.stclip)") },
				{ "track", StringSchema("The track's name") },
				{ "trackType", StringSchema("A new track's type: \"ID\" (default), \"Foot\" or \"Transition\" (these two hold duration events)") },
				{ "start", NumberSchema("Seconds from the clip's start") },
				{ "duration", NumberSchema("Seconds (duration tracks; above 0)") },
				{ "id", StringSchema("ID events: the id (required); Transition events: an optional marker id") },
				{ "foot", StringSchema("Foot events: LeftFootDown (default), RightFootPassing, RightFootDown, LeftFootPassing or None") },
				{ "rule", StringSchema("Transition events: AllowTransition (default), ConditionallyAllowTransition or BlockTransition") } },
				{ "clip", "track", "start" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				AssetHandle handle;
				AnimationClipSetupData data;
				if (std::optional<EditorCommandResult> failed = ReadSetup(context, arguments, handle, data))
					return std::move(*failed);
				const std::string trackName = arguments.GetString("track");
				const std::string trackType = arguments.GetString("trackType", std::string());
				if (!arguments.IsValid())
					return arguments.Fail();
				AnimationEventTrack* track = data.FindTrack(trackName);
				if (track && !trackType.empty() && trackType != AnimationEventTypeToString(track->Type))
				{
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'trackType': track '{}' exists and is a {} track", trackName,
						AnimationEventTypeToString(track->Type)));
				}
				if (!track)
				{
					const std::optional<AnimationEventType> type = trackType.empty() ? AnimationEventType::ID : AnimationEventTypeFromString(trackType);
					if (!type)
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'trackType': unknown type '{}' (ID, Foot or Transition)", trackType));
					const std::optional<float> duration = ReadSeconds(parameters, "duration", arguments);
					AnimationEventTrack created;
					created.Name = trackName;
					created.Type = *type;
					created.Kind = *type != AnimationEventType::ID || duration.value_or(0.0f) > 0.0f ? AnimationEventTrackKind::Duration : AnimationEventTrackKind::Immediate;
					data.Tracks.push_back(std::move(created));
					track = &data.Tracks.back();
				}
				std::optional<AnimationClipEvent> event = ReadEventParameters(parameters, *track, arguments);
				if (!event)
					return arguments.Fail();
				const size_t index = InsertEvent(*track, std::move(*event));
				return CommitSetup(context, handle, data, "Add event", { { "track", trackName }, { "event", index } });
			} });

		registry.Register({ "clip.moveEvent",
			"Moves or resizes an event of an animation clip setup: a new start (seconds), a new duration (duration tracks) and/or another track of "
			"the same type and kind (toTrack). One undo step. Returns the setup and the event's track and index afterwards (events are by start time).",
			ObjectSchema({ { "clip", AssetSchema("The animation clip setup (.stclip)") },
				{ "track", StringSchema("The event's track") },
				{ "event", IntegerSchema("The event's index in its track (from 0, by start time)", 0, AnimationClipSetup::c_MaxEventsPerTrack - 1) },
				{ "start", NumberSchema("The new start in seconds") },
				{ "duration", NumberSchema("The new duration in seconds (duration tracks; above 0)") },
				{ "toTrack", StringSchema("Another track of the same type and kind to move it to") } }, { "clip", "track", "event" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				AssetHandle handle;
				AnimationClipSetupData data;
				if (std::optional<EditorCommandResult> failed = ReadSetup(context, arguments, handle, data))
					return std::move(*failed);
				const std::string trackName = arguments.GetString("track");
				const std::string toTrackName = arguments.GetString("toTrack", trackName);
				const std::optional<float> start = ReadSeconds(parameters, "start", arguments);
				const std::optional<float> duration = ReadSeconds(parameters, "duration", arguments);
				if (!arguments.IsValid())
					return arguments.Fail();
				AnimationEventTrack* track = FindTrack(data, trackName, arguments);
				const int64_t index = ReadEventIndex(arguments, track);
				AnimationEventTrack* target = FindTrack(data, toTrackName, arguments, "toTrack");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (target->Type != track->Type || target->Kind != track->Kind)
				{
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'toTrack': '{}' holds {} {} events, '{}' {} {} events", toTrackName,
						AnimationEventTrackKindToString(target->Kind), AnimationEventTypeToString(target->Type), trackName,
						AnimationEventTrackKindToString(track->Kind), AnimationEventTypeToString(track->Type)));
				}
				if (duration && track->Kind == AnimationEventTrackKind::Immediate)
					return EditorCommandResult::InvalidParameters(fmt::format("Track '{}' holds immediate events: they have no duration", trackName));
				if (duration && !(*duration > 0.0f))
					return EditorCommandResult::InvalidParameters("Parameter 'duration' must be above 0 seconds");
				AnimationClipEvent event = track->Events[static_cast<size_t>(index)];
				event.StartTime = start.value_or(event.StartTime);
				event.Duration = duration.value_or(event.Duration);
				track->Events.erase(track->Events.begin() + index);
				const size_t moved = InsertEvent(*target, std::move(event));
				return CommitSetup(context, handle, data, "Move event", { { "track", toTrackName }, { "event", moved } });
			} });

		registry.Register({ "clip.removeEvent",
			"Removes an event from a track of an animation clip setup (the track stays, also when empty). One undo step. Returns the setup.",
			ObjectSchema({ { "clip", AssetSchema("The animation clip setup (.stclip)") },
				{ "track", StringSchema("The event's track") },
				{ "event", IntegerSchema("The event's index in its track (from 0, by start time)", 0, AnimationClipSetup::c_MaxEventsPerTrack - 1) } },
				{ "clip", "track", "event" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				AssetHandle handle;
				AnimationClipSetupData data;
				if (std::optional<EditorCommandResult> failed = ReadSetup(context, arguments, handle, data))
					return std::move(*failed);
				const std::string trackName = arguments.GetString("track");
				if (!arguments.IsValid())
					return arguments.Fail();
				AnimationEventTrack* track = FindTrack(data, trackName, arguments);
				const int64_t index = ReadEventIndex(arguments, track);
				if (!arguments.IsValid())
					return arguments.Fail();
				track->Events.erase(track->Events.begin() + index);
				return CommitSetup(context, handle, data, "Remove event");
			} });

		registry.Register({ "clip.setSyncTrack",
			"Chooses the track of an animation clip setup whose events make its sync track (one sync event per event, from its start to the next "
			"one's), or none (null: the clip's own steps when its import measured them, else one sync event spanning the clip). fillGaps (duration tracks) first stretches every event of the track to the next "
			"one's start and the last to the clip's end, as foot phases tile a walk. One undo step. Returns the setup with the sync track it makes.",
			ObjectSchema({ { "clip", AssetSchema("The animation clip setup (.stclip)") },
				{ "track", { { "type", { "string", "null" } }, { "description", "The track's name, or null for no sync track" } } },
				{ "fillGaps", BoolSchema("Stretch the track's duration events to tile the clip first (default false)") } }, { "clip", "track" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				AssetHandle handle;
				AnimationClipSetupData data;
				if (std::optional<EditorCommandResult> failed = ReadSetup(context, arguments, handle, data))
					return std::move(*failed);
				const bool fillGaps = arguments.GetBool("fillGaps", false);
				AnimationEventTrack* chosen = nullptr;
				if (arguments.Has("track"))
				{
					const std::string trackName = arguments.GetString("track");
					if (arguments.IsValid())
						chosen = FindTrack(data, trackName, arguments);
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (fillGaps && (!chosen || chosen->Kind != AnimationEventTrackKind::Duration))
					return EditorCommandResult::InvalidParameters("Parameter 'fillGaps' needs a track of duration events");
				for (AnimationEventTrack& track : data.Tracks)
					track.IsSyncTrack = &track == chosen;
				if (fillGaps && !chosen->Events.empty())
				{
					std::string error;
					EditorCommandError kind = EditorCommandError::Failed;
					const std::optional<float> clipDuration = ClipSetupEdit::GetClipDuration(data.Clip, &error, &kind);
					if (!clipDuration)
						return EditorCommandResult::Fail(error, kind);
					// Esoterica's FillGapsForDurationItems. An event left without length (two starting together) is refused by
					// the sync track's checks.
					for (size_t index = 0; index < chosen->Events.size(); index++)
					{
						AnimationClipEvent& event = chosen->Events[index];
						const float end = index + 1 < chosen->Events.size() ? chosen->Events[index + 1].StartTime : *clipDuration;
						event.Duration = std::max(end - event.StartTime, 0.0f);
					}
				}
				return CommitSetup(context, handle, data, "Set sync track");
			} });

		registry.Register(MayDefer({ "clip.rename",
			"Gives an animation clip of a glTF model another name, in one undo step. Its handle stays, so controllers, clip setups and scenes that "
			"play it still do. The name is kept in the file beside the model (<model file>.stkeys, commit it with the model), never written into the "
			"model, without blanks around it. Fails for a name another clip of the model has (upper and lower case count as the same). Reads and "
			"writes in the background and answers once the clips are imported, so editor.batch refuses it. "
			"Returns {clip, model, path (the model's), key (what its handle comes from, never changes), exists, name, origin: Model (from the "
			"model's own file), Blender (keys from a Blender file replace or add it) Mirror or Draft (made from another clip)}.",
			ObjectSchema({ { "clip", AssetSchema("The animation clip (animation.info lists a model's clips), not a clip setup") },
				{ "name", StringSchema("Its new name") } }, { "clip", "name" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const ModelClipEdit::Target target = ModelClipEdit::ReadTarget(context, arguments, "clip");
				const std::string name = arguments.GetString("name");
				if (!arguments.IsValid())
					return arguments.Fail();
				return ModelClipEdit::Run(context, target.Model, fmt::format("Rename Clip {} to {}", target.Name, name),
					[key = target.Key, name](ModelClipFile& file, std::span<const ModelOwnClip> own, std::string& outError) { return file.Rename(key, name, own, &outError); },
					[target](EditorContext& context) { return ModelClipEdit::DescribeTarget(context, target); });
			} }));

		registry.Register(MayDefer({ "clip.remove",
			"Removes an animation clip that came from Blender, a mirrored one or a draft, from the file beside its model (<model file>.stkeys), in one undo "
			"step. A clip the model's own file has too comes back as it is there; any other is gone, so the command fails while something uses it "
			"(the error's data lists it: referencedBy, as asset.findReferences returns it) or another clip is made from it. Saving the Blender file again "
			"does not bring the removed version back until its action changes. Clips of the model's own file cannot be removed. Waits for asset edits "
			"being saved in the background, so editor.batch refuses it. Returns what clip.rename returns; exists tells whether the model still "
			"has the clip.",
			ObjectSchema({ { "clip", AssetSchema("The animation clip (animation.info lists a model's clips with their origin), not a clip setup") } }, { "clip" }),
			AfterAssetEditSaves([](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const ModelClipEdit::Target target = ModelClipEdit::ReadTarget(context, arguments, "clip");
				if (!arguments.IsValid())
					return arguments.Fail();
				return ModelClipEdit::Run(context, target.Model, fmt::format("Remove Clip {}", target.Name),
					[key = target.Key](ModelClipFile& file, std::span<const ModelOwnClip> own, std::string& outError) { return file.Remove(key, own, &outError); },
					[target](EditorContext& context) { return ModelClipEdit::DescribeTarget(context, target); },
					// Asked right before the edit: another command may have used the clip while the model was imported.
					[target](EditorContext& context, std::span<const ModelOwnClip> own) -> std::optional<EditorCommandResult>
					{
						return ModelClipFile::IsOwn(target.Key, own) ? std::nullopt : ModelClipEdit::CheckUnused(context, target.Model, target.Clip, target.Name);
					});
			}) }));

		registry.Register(MayDefer({ "clip.mirror",
			"Adds a clip that is another one mirrored, left and right swapped (a step to the right from a step to the left), in one undo step. It is made "
			"by the model's import and follows every change of the clip it mirrors. Fails for a clip that is itself a mirror (a draft can be mirrored) and for a name another clip "
			"of the model has. Answers once the clips are imported, so editor.batch refuses it. Returns what clip.rename returns, of the new clip, and "
			"mirrorOf (the clip it follows).",
			ObjectSchema({ { "clip", AssetSchema("The animation clip to mirror (animation.info lists a model's clips), not a clip setup") },
				{ "name", StringSchema("The new clip's name") } }, { "clip", "name" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const ModelClipEdit::Target target = ModelClipEdit::ReadTarget(context, arguments, "clip");
				const std::string name = arguments.GetString("name");
				if (!arguments.IsValid())
					return arguments.Fail();
				const Ref<std::string> key = CreateRef<std::string>(); // Written by the edit, read once it ended
				return ModelClipEdit::Run(context, target.Model, fmt::format("Mirror Clip {} as {}", target.Name, name),
					[key, source = target.Key, name](ModelClipFile& file, std::span<const ModelOwnClip> own, std::string& outError)
					{
						*key = file.AddMirror(source, name, own, &outError);
						return !key->empty();
					},
					[key, target](EditorContext& context)
					{
						ModelClipEdit::Target added = target;
						added.Key = *key;
						added.Clip = DeriveSubAssetHandle(target.Model, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, *key));
						nlohmann::json result = ModelClipEdit::DescribeTarget(context, added);
						result["mirrorOf"] = UUIDToJson(target.Clip);
						return result;
					});
			} }));

		registry.Register(MayDefer({ "clip.derive",
			"Drafts a clip that goes another way from one that walks: a strafe or a walk back, in one undo step and without Blender. The feet's path is turned "
			"and shortened, and the legs are solved again with the character's own bones; body and arms keep the walk's timing. It is a draft to start from: "
			"look at it (clip.play), use it (animgraph.useClip), and let a person finish it in Blender (blender.edit with detach). It is made by the model's "
			"import and follows every change of the clip it is made from. Given a draft, it changes that one's settings instead (no name or mirror then). "
			"Fails, with the reason, for a clip whose feet do not step (clip.analyze), that goes another way than its character faces (draft from the walk ahead) or that is itself made from another one, for a character without two "
			"legs of a thigh, a shin and a foot (named foot or ankle, with a left and a right one), for steps its legs cannot reach and for a name another clip has. "
			"Answers once the clips are imported, so editor.batch refuses it. Returns what clip.rename returns, of the draft, and draftOf (the clip it follows), "
			"turn, stride, hipTurn, direction and groundSpeed (as clip.analyze) and mirror (the mirrored clip, or null).",
			ObjectSchema({ { "clip", AssetSchema("The clip that walks (animation.info lists a model's clips), or a draft to change") },
				{ "name", StringSchema("The new clip's name, e.g. \"StrafeLeft\"") },
				{ "direction", { { "type", "string" }, { "enum", { "left", "right", "back" } }, { "description", "Where it goes (default left)" } } },
				{ "turn", NumberSchema("Instead of direction, for the ways between: degrees from the walk's way to its left (-180 to 180; 45: ahead and left)") },
				{ "stride", NumberSchema("Length of a step as a share of the walk's, 0.2 to 1.5 (default 0.65, back 0.9, or less where this character's legs would do the "
					"splits: the answer says which). Longer steps to the side are a split, shorter ones scurry") },
				{ "hipTurn", NumberSchema("Degrees the feet turn into the way it goes, 0 to 60 (default 20); hips and knees follow by a part of it. Nothing for a walk back") },
				{ "mirror", StringSchema("Also adds its mirrored clip, with this name, e.g. \"StrafeRight\"") } }, { "clip" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const ModelClipEdit::Target target = ModelClipEdit::ReadTarget(context, arguments, "clip");
				if (!arguments.IsValid())
					return arguments.Fail();
				const EditorAssetManager& assets = *context.GetAssetManager();
				const std::optional<nlohmann::json> record = assets.GetImportRecord(target.Model);
				const std::string subAssetKey = fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, target.Key);
				const std::optional<ClipDraftSettings> present = record ? GltfImporter::FindClipDraft(*record, subAssetKey) : std::nullopt;
				const std::string name = present ? std::string() : arguments.GetString("name");
				const std::string mirror = arguments.GetString("mirror", "");
				if (present && (arguments.Has("name") || arguments.Has("mirror")))
					arguments.SetError(fmt::format("'{}' is a draft, whose settings this changes: rename it with clip.rename, mirror it with clip.mirror", target.Name));
				ClipDraftSettings settings = present.value_or(ClipDraftSettings());
				if (arguments.Has("turn") && arguments.Has("direction"))
					arguments.SetError("Give 'direction' or 'turn', not both");
				if (arguments.Has("turn"))
					settings.Turn = arguments.GetFloat("turn", settings.Turn, -180.0f, 180.0f);
				else if (arguments.Has("direction") || !present)
				{
					const std::string direction = arguments.GetString("direction", "left");
					if (direction != "left" && direction != "right" && direction != "back")
						arguments.SetError(fmt::format("Parameter 'direction' is \"left\", \"right\" or \"back\", not \"{}\"", direction));
					settings.Turn = direction == "left" ? 90.0f : direction == "right" ? -90.0f : 180.0f;
				}
				const bool usualStride = !present && !arguments.Has("stride");
				settings.Stride = arguments.GetFloat("stride", settings.Stride, ClipDraftSettings::c_MinStride, ClipDraftSettings::c_MaxStride);
				settings.HipTurn = arguments.GetFloat("hipTurn", settings.HipTurn, 0.0f, ClipDraftSettings::c_MaxHipTurn);
				if (!arguments.IsValid())
					return arguments.Fail();

				// The import would leave a draft out that cannot be made: tried first, by the edit's job.
				const AssetHandle followed = present ? DeriveSubAssetHandle(target.Model, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix,
					GltfImporter::FindClipSource(*record, subAssetKey))) : target.Clip;
				std::string error;
				const Ref<AnimationClip> source = ClipMotion::LoadClip(assets, followed, &error);
				if (!source)
					return EditorCommandResult::Fail(error);
				const Ref<Skeleton> skeleton = AssetManager::LoadAssetSync<Skeleton>(ClipMotion::FindSkeleton(assets, followed));
				if (!skeleton)
					return EditorCommandResult::Fail(fmt::format("The skeleton of '{}' cannot be loaded", target.Path));

				struct Added
				{
					std::string Key;
					std::string Mirror;
					ClipDrafts::Draft Made;
				};
				const Ref<Added> added = CreateRef<Added>(); // Written by the edit, read once it ended
				return ModelClipEdit::Run(context, target.Model, present ? fmt::format("Change Draft {}", target.Name) : fmt::format("Draft Clip {} from {}", name, target.Name),
					[added, source, skeleton, key = target.Key, changes = present.has_value(), name, mirror, settings, usualStride](ModelClipFile& file,
						std::span<const ModelOwnClip> own, std::string& outError)
					{
						added->Made = ClipDrafts::Make(*source, *skeleton, name, settings, usualStride);
						const ClipDrafts::Draft& made = added->Made;
						added->Key = changes ? key : file.AddDraft(key, name, made.Settings, own, &outError);
						if (added->Key.empty() || (changes && !file.SetDraft(key, made.Settings, &outError)))
							return false;
						if (!mirror.empty() && (added->Mirror = file.AddMirror(added->Key, mirror, own, &outError)).empty())
						{
							outError = fmt::format("The mirrored clip: {}", outError);
							return false;
						}
						if (!made.Clip)
							outError = fmt::format("No draft of '{}' can be made. {}", source->GetName(), StringUtils::Capitalize(made.Error));
						return made.Clip != nullptr;
					},
					[added, target, followed](EditorContext& context)
					{
						const auto findClip = [&target](const std::string& key) { return DeriveSubAssetHandle(target.Model, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, key)); };
						ModelClipEdit::Target draft = target;
						draft.Key = added->Key;
						draft.Clip = findClip(added->Key);
						nlohmann::json result = ModelClipEdit::DescribeTarget(context, draft);
						result["draftOf"] = UUIDToJson(followed);
						const std::optional<ClipFacts>& facts = added->Made.Facts;
						result["turn"] = added->Made.Settings.Turn;
						result["stride"] = added->Made.Settings.Stride;
						result["hipTurn"] = added->Made.Settings.HipTurn;
						result["direction"] = facts ? nlohmann::json(ClipMotion::DescribeDirection(facts->GroundVelocity)) : nlohmann::json(nullptr);
						result["groundSpeed"] = facts ? nlohmann::json(facts->GetGroundSpeed()) : nlohmann::json(nullptr);
						result["mirror"] = added->Mirror.empty() ? nlohmann::json(nullptr) : nlohmann::json(UUIDToJson(findClip(added->Mirror)));
						return result;
					});
			} }));

		registry.Register(MayDefer({ "clip.play",
			"Plays an animation clip over and over on a character of the edited scene, without a clip setup, a selection or a graph, and without changing "
			"the scene: on `entity`, or on the selected or first animator with the clip's skeleton. It goes on until another clip plays, clip.play with "
			"stop, a change of the scene that is open, or play.start. Fails while the game plays, and when the scene has no such character (add the "
			"clip's model to it). show also points the Scene view at the character when it is outside of it or tiny. Answers once the pose shows. "
			"Returns {playing, clip, entity, duration}.",
			ObjectSchema({ { "clip", AssetSchema("The animation clip to play, not a clip setup; not with stop") },
				{ "entity", EntitySchema("An entity with an Animator component (default: the selected or first one the clip fits)") },
				{ "show", BoolSchema("Point the active Scene view at the character unless it shows it well already (default false)") },
				{ "stop", BoolSchema("End the clip that plays instead (default false)") } }),
			[](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				if (arguments.GetBool("stop", false))
				{
					if (arguments.Has("clip") || arguments.Has("entity"))
						arguments.SetError("Parameter 'stop' ends whatever plays: give no clip or entity with it");
					if (!arguments.IsValid())
						return arguments.Fail();
					context.GetClipPlayback().Stop(context);
					return EditorCommandResult::Ok({ { "playing", false } });
				}
				if (!context.GetAssetManager())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				if (!arguments.Has("clip") && arguments.IsValid())
					arguments.SetError("Missing parameter 'clip'");
				if (!arguments.IsValid())
					return arguments.Fail();
				const AssetHandle clip = ResolveAsset(context, arguments, "clip", AssetType::AnimationClip);
				const Entity entity = arguments.FindEntity(*context.GetEditScene(), "entity");
				const bool show = arguments.GetBool("show", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				if (!context.GetClipPlayback().Play(context, clip, entity, &error))
					return EditorCommandResult::Fail(error);
				return EditorCommandResult::Defer([clip, show](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					const ClipPlayback& playback = context.GetClipPlayback();
					if (playback.GetClip() != clip)
						return EditorCommandResult::Fail(playback.GetError().empty() ? std::string("The clip was stopped before it showed") : playback.GetError());
					if (!playback.IsShown())
						return std::nullopt;
					if (show)
						context.GetViewport().GetActiveView().Reveal(context, context.GetActiveScene()->GetEntityByUUID(playback.GetEntity()));
					return EditorCommandResult::Ok({ { "playing", true }, { "clip", UUIDToJson(clip) }, { "entity", UUIDToJson(playback.GetEntity()) },
						{ "duration", playback.GetDuration() } });
				});
			}, EditorCommandKind::Session }));

		registry.Register({ "clip.analyze",
			"Measures what the feet of an animation clip do, as clips from Blender are measured when they are imported: when they land and pass, which "
			"way the character steps and how fast it has to move for its planted feet not to slide. Changes nothing. Returns {clip, name, duration, "
			"steps (false with the reason for a clip that does not loop, stands still or never lifts a foot), feet: [{time (seconds), phase: LeftFootDown, "
			"RightFootPassing, RightFootDown or LeftFootPassing}], direction (\"forward\", \"left\", \"back and right\"...), groundVelocity: [x, z] and "
			"groundSpeed (units of the model per second at the clip's own speed: multiply by the character's scale; a model faces +z, its left is "
			"+x), stored (true when the clip itself carries the steps: graphs keep it in step and hear its footsteps without a clip setup)}.",
			ObjectSchema({ { "clip", AssetSchema("An animation clip of a model (animation.info lists them), or a clip setup (its clip is measured)") } }, { "clip" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (!context.GetAssetManager())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "clip", AssetType::None);
				if (!arguments.IsValid())
					return arguments.Fail();
				const AssetType type = context.GetAssetManager()->GetAssetType(handle);
				if (type != AssetType::AnimationClip && type != AssetType::AnimationClipSetup)
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'clip' names a {}, not an animation clip or clip setup", AssetTypeToString(type)));
				std::string error;
				const std::optional<ClipMotion> motion = ClipMotion::Measure(*context.GetAssetManager(), handle, &error);
				if (!motion)
					return EditorCommandResult::Fail(error);
				nlohmann::json value = { { "clip", UUIDToJson(motion->Clip) }, { "name", motion->Name }, { "duration", motion->Duration }, { "steps", motion->Facts != nullptr } };
				if (!motion->Facts)
				{
					value["reason"] = motion->Reason;
					return EditorCommandResult::Ok(std::move(value));
				}
				nlohmann::json feet = nlohmann::json::array();
				for (const ClipFootMark& mark : motion->Facts->Feet)
					feet.push_back({ { "time", mark.Time }, { "phase", FootPhaseToString(mark.Phase) } });
				value["feet"] = std::move(feet);
				value["direction"] = ClipMotion::DescribeDirection(motion->Facts->GroundVelocity);
				value["groundVelocity"] = { motion->Facts->GroundVelocity.x, motion->Facts->GroundVelocity.y };
				value["groundSpeed"] = motion->Facts->GetGroundSpeed();
				const Ref<AnimationClip> clip = AssetManager::LoadAssetSync<AnimationClip>(motion->Clip);
				value["stored"] = clip && clip->GetFacts() != nullptr;
				return EditorCommandResult::Ok(std::move(value));
			}, EditorCommandKind::Query, EditorCommandResults::Content, true });

		registry.Register(MayDefer({ "clip.setBody",
			"Names the joints that are a model's feet, where their names do not say it (a rig whose joints are called Bone.012): its clips are then measured "
			"like any other's (clip.analyze), so that walks keep in step, can be used for moving (animgraph.useClip) and be drafted from (clip.derive). "
			"Legs are found from the feet up. Kept in the model's import settings LeftFoot and RightFoot; the model is imported again in the "
			"background; two empty names go back to finding feet by name. One undo step (none when nothing changes). Fails, changing nothing, for a joint the model does not have, naming the joints that reach the ground at rest. "
			"Answers once the clips are imported: {model, leftFoot, rightFoot, clips: [{clip, name, steps, direction and "
			"groundSpeed, or the reason for no steps}]}.",
			ObjectSchema({ { "model", AssetSchema("A model with bones") }, { "leftFoot", StringSchema("The joint that is the left foot (a model faces +z, its left "
				"is +x)") }, { "rightFoot", StringSchema("The joint that is the right foot") } }, { "model", "leftFoot", "rightFoot" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (!context.GetAssetManager())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				EditorAssetManager& assets = *context.GetAssetManager();
				CommandArguments arguments(parameters);
				const AssetHandle model = ResolveAsset(context, arguments, "model", AssetType::Model);
				const std::string left = arguments.GetString("leftFoot");
				const std::string right = arguments.GetString("rightFoot");
				if (!arguments.IsValid())
					return arguments.Fail();
				Ref<Skeleton> skeleton;
				for (const AssetHandle asset : assets.GetImportInfo(model).SubAssets)
				{
					if (assets.GetAssetType(asset) == AssetType::Skeleton)
						skeleton = AssetManager::LoadAssetSync<Skeleton>(asset);
				}
				if (!skeleton)
					return EditorCommandResult::InvalidParameters("Parameter 'model': the model has no bones, or they do not load");
				std::string error;
				if (left.empty() != right.empty())
					return EditorCommandResult::InvalidParameters("Name both feet, or neither to find them by their names");
				if (!left.empty() && !CheckFeet(*skeleton, left, right, error))
					return EditorCommandResult::InvalidParameters(error);
				ImportSettingsChange change;
				if (!assets.SetImportSettingsInBackground(model, { { "LeftFoot", left }, { "RightFoot", right } }, &error, &change))
					return EditorCommandResult::Fail(error);
				// Recorded before the import ends, as asset.setImportSettings does: the settings are changed whatever becomes of it.
				if (!change.IsEmpty())
				{
					const std::optional<AssetMetadata> metadata = assets.GetMetadata(model);
					const std::string file = metadata ? FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).filename()) : model.ToString();
					context.GetUndoStack().Record(CreateScope<ImportSettingsAction>(assets, fmt::format("Set Feet of {}", SceneEdit::QuoteName(file)), model, std::move(change)));
				}
				const std::weak_ptr<AssetManagerBase> started = assets.weak_from_this();
				struct Answer
				{
					std::optional<std::vector<AssetHandle>> Clips; // Once they are imported
					size_t Next = 0;
					nlohmann::json Items = nlohmann::json::array();
				};
				const Ref<Answer> answer = CreateRef<Answer>();
				return EditorCommandResult::Defer([started, model, left, right, answer](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					const Ref<AssetManagerBase> manager = started.lock();
					const EditorAssetManager* current = context.GetAssetManager();
					if (!manager || manager.get() != current)
						return EditorCommandResult::Fail("The project was closed before the import finished");
					if (!answer->Clips)
					{
						if (current->IsImportPending(model))
							return std::nullopt;
						const AssetImportInfo info = current->GetImportInfo(model);
						if (!current->GetMetadata(model) || !info.Error.empty())
							return EditorCommandResult::Fail(info.Error.empty() ? std::string("The model was deleted before its import finished") : fmt::format("Import failed: {}", info.Error));
						answer->Clips = info.SubAssets;
						std::erase_if(*answer->Clips, [current](AssetHandle asset) { return current->GetAssetType(asset) != AssetType::AnimationClip; });
					}
					// One a frame: a library has hundreds, and measuring one takes milliseconds.
					if (answer->Next < answer->Clips->size())
					{
						const AssetHandle clip = (*answer->Clips)[answer->Next];
						const std::optional<ClipMotion> motion = ClipMotion::Find(*current, clip);
						if (ClipMotion::IsLoading(*current, clip))
							return std::nullopt; // What was found is still the version before the import, if anything
						answer->Next++;
						if (!motion)
							return std::nullopt;
						nlohmann::json item = { { "clip", UUIDToJson(clip) }, { "name", motion->Name }, { "steps", motion->Facts != nullptr } };
						if (motion->Facts)
						{
							item["direction"] = ClipMotion::DescribeDirection(motion->Facts->GroundVelocity);
							item["groundSpeed"] = motion->Facts->GetGroundSpeed();
						}
						else
						{
							item["reason"] = motion->Reason;
						}
						answer->Items.push_back(std::move(item));
						return std::nullopt;
					}
					return EditorCommandResult::Ok({ { "model", UUIDToJson(model) }, { "leftFoot", left }, { "rightFoot", right }, { "clips", std::move(answer->Items) } });
				});
			} }));

		registry.Register({ "clip.info",
			"Describes an animation clip setup: its content (source clip, loop, rootMotion, tracks with their events in seconds), the source clip's "
			"name and duration, the sync track it makes on that clip (events with ids, starts and durations as fractions of the clip) and how many "
			"events start past the clip's end (droppedEvents: a clip re-imported shorter).",
			ObjectSchema({ { "clip", AssetSchema("The animation clip setup (.stclip)") } }, { "clip" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				if (!context.GetAssetManager())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "clip", AssetType::AnimationClipSetup);
				if (!arguments.IsValid())
					return arguments.Fail();
				const Ref<AnimationClipSetup> setup = AssetManager::LoadAssetSync<AnimationClipSetup>(handle);
				if (!setup)
					return EditorCommandResult::Fail(fmt::format("Loading the clip setup failed: {}", context.GetAssetManager()->GetAssetError(handle)));
				return EditorCommandResult::Ok(ClipSetupEdit::Describe(handle, setup));
			}, EditorCommandKind::Query, EditorCommandResults::Content, true });
	}

}
