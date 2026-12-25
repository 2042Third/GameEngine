#pragma once

#include <cmath>

namespace Strata
{

	// How a clip is drafted from one that walks (ClipDerivation).
	struct ClipDraftSettings
	{
		static constexpr float c_MinStride = 0.2f;
		static constexpr float c_MaxStride = 1.5f;
		static constexpr float c_MaxHipTurn = 60.0f;

		// Degrees from the way the source walks to the way the draft goes: 90 to the character's left, -90 to its right, 180 back.
		float Turn = 90.0f;
		// The length of a step, as a share of the source's. A strafe takes shorter steps than a walk: longer ones cross the legs.
		float Stride = 0.65f;
		// Degrees the feet turn into the way the draft goes, sideways. The knees and the body follow by a part of it.
		float HipTurn = 20.0f;

		// A step back can be nearly as long as one ahead.
		static float GetUsualStride(float turn) { return std::abs(turn) > 135.0f ? 0.9f : 0.65f; }

		bool IsValid() const
		{
			return std::abs(Turn) <= 180.0f && Stride >= c_MinStride && Stride <= c_MaxStride && HipTurn >= 0.0f && HipTurn <= c_MaxHipTurn;
		}

		bool operator==(const ClipDraftSettings&) const = default;
	};

}
