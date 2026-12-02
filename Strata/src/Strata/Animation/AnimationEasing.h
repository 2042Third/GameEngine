// Derived from Esoterica (MIT, c99a946): Code/Base/Math/Easing.h
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Strata
{

	// Easing curves (Esoterica's Math::Easing operations, http://easings.net): map a progress t in [0, 1] onto a weight,
	// 0 at 0 and 1 at 1. Transitions shape their blend weight with them.
	enum class EasingOperation : uint8_t
	{
		Linear = 0,
		InQuad,
		OutQuad,
		InOutQuad,
		InCubic,
		OutCubic,
		InOutCubic,
		InQuart,
		OutQuart,
		InOutQuart,
		InQuint,
		OutQuint,
		InOutQuint,
		InSine,
		OutSine,
		InOutSine,
		InExpo,
		OutExpo,
		InOutExpo,
		InCirc,
		OutCirc,
		InOutCirc
	};

	constexpr uint32_t c_EasingOperationCount = static_cast<uint32_t>(EasingOperation::InOutCirc) + 1;

	namespace AnimationEasing
	{

		// The operation's value at t (not clamped: Expo dips a little below 0 near t = 0, as Esoterica's does; callers clamp
		// what must stay within [0, 1]). t outside [0, 1] extrapolates the curve.
		float Evaluate(EasingOperation operation, float t);

		const char* ToString(EasingOperation operation);
		std::optional<EasingOperation> FromString(std::string_view text);

	}

}
