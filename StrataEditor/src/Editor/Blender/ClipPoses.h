#pragma once

#include <Strata/Animation/AnimationTypes.h>

#include <nlohmann/json.hpp>

#include <cstdint>

namespace Strata
{

	class AnimationClip;
	class Skeleton;

	// The poses of clips as Blender and Strata exchange them: every joint's transform from its parent, in the units of the model's own
	// file. An imported skeleton and imported clips are in the import's Scale; clips read from what Blender exported
	// (GltfImporter::ReadClip) are in the file's units already, a scale of 1. Everything here works on any thread.
	namespace ClipPoses
	{

		// A clip and the scale its translations were imported with.
		struct Source
		{
			const AnimationClip& Clip;
			float Scale = 1.0f;
		};

		// How far two clips are apart at their worst moment and joint.
		struct Difference
		{
			float Distance = 0.0f; // Between a joint's places in the model, as a share of the skeleton's size
			float Degrees = 0.0f;  // Between a joint's turns from its parent
			float Stretch = 0.0f;  // Between a joint's scales
			float Seconds = 0.0f;  // Between the clips' lengths

			// Whether the clips are the same but for this much, lengths within half a frame.
			bool IsWithin(float distance, float degrees, float seconds) const
			{
				return Distance <= distance && Degrees <= degrees && Stretch <= distance && Seconds <= seconds;
			}
		};

		// Compares two clips on a skeleton at every frame of the longer one (`rate` frames a second) and half way between frames.
		Difference Compare(const Source& first, const Source& second, const Skeleton& skeleton, float skeletonScale, double rate);

		// The skeleton as strata_export.py takes it: [{"name", "parent", "translation", "rotation" (x, y, z, w), "scale"}].
		nlohmann::json MakeJoints(const Skeleton& skeleton, float scale);
		// A clip as strata_blender.make_clip takes it, a pose for every frame: {"rest": {joint: [translation, rotation, scale]},
		// "frames": [[frame, {joint: ...}], ...], "cyclic"}. A clip that ends as it began repeats.
		nlohmann::json MakeNumbers(const Source& clip, const Skeleton& skeleton, float skeletonScale, double rate);
		// A clip of `frames` frames that stands still in the pose another one has at `time`; the rest pose without a clip.
		nlohmann::json MakeStillNumbers(const Source* clip, float time, uint32_t frames, const Skeleton& skeleton, float skeletonScale);

		// The most frames numbers are made of: longer clips are cut (15 minutes at 24 frames a second).
		inline constexpr uint32_t c_MaxFrames = 21600;

	}

}
