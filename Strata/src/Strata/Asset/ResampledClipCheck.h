#pragma once

#if ST_WITH_ANIMATION

#include <span>
#include <string>
#include <string_view>

namespace Strata
{

	class AnimationClip;
	class Skeleton;

	// Notices clips that Blender cut to whole frames: it keys an action at its scene's frame rate and ends it at the last whole
	// frame, so clips made at 30 frames a second that went through a new scene, which has 24, end a part of a frame early and
	// hitch where they loop.
	class ResampledClipCheck
	{
	public:
		struct ModelClip
		{
			std::string Name;
			const AnimationClip* Clip = nullptr;
		};

		// The warning, with the way to fix it in Blender; "" for a file by another program and for clips that show no such cut.
		// Told by the loops alone: several must miss a part of a frame, and none may close at a length such a cut would spoil.
		static std::string Run(const Skeleton& skeleton, std::span<const ModelClip> clips, std::string_view generator);
	};

}

#endif
