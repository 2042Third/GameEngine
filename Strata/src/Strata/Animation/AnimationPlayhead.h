#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Strata
{

	// Where a looping playhead ended after an advance: its time in the clip, within [0, duration) (ending exactly on a loop
	// boundary leaves it at the start), and the loop boundaries it crossed (forward positive, backward negative).
	struct PlayheadAdvance
	{
		float Time = 0.0f;
		int64_t Crossings = 0;
	};

	namespace AnimationPlayhead
	{

		// Loops of one clip an update passes events for at most (a very short clip at a very large time step): the players'
		// common bound, which decides where the playhead lands, so they share it.
		constexpr uint32_t c_MaxEventLoops = 4;

		// Advances a looping playhead at `position` (seconds, within [0, duration]) by `seconds` (negative: backwards) through
		// a clip of `duration` seconds (> 0), the one arithmetic every player of clips shares (AnimatorInstance's states and the
		// graph's Clip node), so that they sample the same times bit for bit. `onPass(from, to, includeFrom)` is called for
		// each stretch the playhead passes within one loop, in order (events in (from, to] forward or [to, from) backward;
		// includeFrom asks for an event at `from` itself too: the start of the advance when `includeStart`, and the restart
		// after every loop boundary). Beyond `maxLoops` loops the earliest are skipped without passes (a very short clip at a
		// very large time step), their crossings still counted.
		template<typename OnPass>
		PlayheadAdvance AdvanceLooping(float position, float seconds, float duration, bool includeStart, uint32_t maxLoops, OnPass&& onPass)
		{
			int64_t crossings = 0;
			float remaining = seconds;
			bool includeFrom = includeStart;
			const float maxSpan = duration * static_cast<float>(maxLoops);
			if (std::abs(remaining) > maxSpan)
			{
				const float skipped = std::abs(remaining) - maxSpan;
				const float skippedInClip = std::fmod(skipped, duration);
				// The whole loops in what is skipped (what fmod leaves out is a whole number of durations, up to rounding), then
				// the part of a loop.
				const int64_t wholeLoops = static_cast<int64_t>(std::round((skipped - skippedInClip) / duration));
				if (remaining > 0.0f)
				{
					crossings += wholeLoops + (position + skippedInClip >= duration ? 1 : 0);
					position = std::fmod(position + skippedInClip, duration);
				}
				else
				{
					crossings -= wholeLoops + (position - skippedInClip < 0.0f ? 1 : 0);
					position = std::fmod(position - skippedInClip + duration, duration);
				}
				remaining = remaining > 0.0f ? maxSpan : -maxSpan;
				includeFrom = false;
			}
			while (remaining != 0.0f)
			{
				if (remaining > 0.0f)
				{
					const float step = std::min(remaining, duration - position);
					onPass(position, position + step, includeFrom);
					position += step;
					remaining -= step;
					if (remaining > 0.0f || position >= duration)
					{
						// Back to the start: an event at time 0 is passed again.
						position = 0.0f;
						includeFrom = true;
						crossings++;
						if (remaining <= 0.0f)
							break;
						continue;
					}
				}
				else
				{
					const float step = std::max(remaining, -position);
					onPass(position, position + step, includeFrom);
					position += step;
					remaining -= step;
					if (remaining < 0.0f || position <= 0.0f)
					{
						position = duration;
						includeFrom = true;
						// Ending exactly at the start is no crossing (the playhead stays there); going on past it is.
						if (remaining >= 0.0f)
							break;
						crossings--;
						continue;
					}
				}
				includeFrom = false;
			}
			return PlayheadAdvance { position >= duration ? 0.0f : position, crossings };
		}

	}

}
