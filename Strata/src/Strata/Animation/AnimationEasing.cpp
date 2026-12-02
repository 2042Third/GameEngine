// Derived from Esoterica (MIT, c99a946): Code/Base/Math/Easing.h
#include "stpch.h"
#include "Strata/Animation/AnimationEasing.h"

#include <array>
#include <cmath>
#include <numbers>

namespace Strata
{

	namespace
	{

		enum class EasingFunction : uint8_t
		{
			Quad = 0,
			Cubic,
			Quart,
			Quint,
			Sine,
			Expo,
			Circ
		};

		constexpr std::array<const char*, c_EasingOperationCount> c_EasingNames = { "Linear", "InQuad", "OutQuad", "InOutQuad", "InCubic", "OutCubic",
			"InOutCubic", "InQuart", "OutQuart", "InOutQuart", "InQuint", "OutQuint", "InOutQuint", "InSine", "OutSine", "InOutSine", "InExpo", "OutExpo",
			"InOutExpo", "InCirc", "OutCirc", "InOutCirc" };

		float In(EasingFunction function, float t)
		{
			switch (function)
			{
				case EasingFunction::Quad: return t * t;
				case EasingFunction::Cubic: return t * t * t;
				case EasingFunction::Quart: return t * t * t * t;
				case EasingFunction::Quint: return t * t * t * t * t;
				case EasingFunction::Sine: return 1.0f - std::cos(t * std::numbers::pi_v<float> * 0.5f);
				case EasingFunction::Expo: return std::pow(2.0f, 10.0f * (t - 1.0f)) - 0.001f;
				case EasingFunction::Circ: return -(std::sqrt(std::max(1.0f - t * t, 0.0f)) - 1.0f);
			}
			return t;
		}

		float Out(EasingFunction function, float t)
		{
			return 1.0f - In(function, 1.0f - t);
		}

		float InOut(EasingFunction function, float t)
		{
			if (t < 0.5f)
				return In(function, 2.0f * t) * 0.5f;
			return Out(function, 2.0f * t - 1.0f) * 0.5f + 0.5f;
		}

	}

	namespace AnimationEasing
	{

		float Evaluate(EasingOperation operation, float t)
		{
			if (operation == EasingOperation::Linear)
				return t;
			// The operations after Linear come in threes per function: In, Out, InOut.
			const uint32_t index = static_cast<uint32_t>(operation) - 1;
			const EasingFunction function = static_cast<EasingFunction>(index / 3);
			switch (index % 3)
			{
				case 0: return In(function, t);
				case 1: return Out(function, t);
				default: return InOut(function, t);
			}
		}

		const char* ToString(EasingOperation operation)
		{
			const uint32_t index = static_cast<uint32_t>(operation);
			return index < c_EasingNames.size() ? c_EasingNames[index] : "Linear";
		}

		std::optional<EasingOperation> FromString(std::string_view text)
		{
			for (uint32_t index = 0; index < c_EasingNames.size(); index++)
			{
				if (text == c_EasingNames[index])
					return static_cast<EasingOperation>(index);
			}
			return std::nullopt;
		}

	}

}
