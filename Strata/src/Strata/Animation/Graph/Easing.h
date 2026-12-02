// Derived from Esoterica (MIT, c99a946): Code/Base/Math/Easing.h
#pragma once

#include <glm/gtc/constants.hpp>

#include <cmath>
#include <cstdint>

namespace Strata
{

	// Easing curves (Esoterica's Math::Easing): each maps a fraction t in [0, 1] to how far an eased change has gone, 0 at
	// 0 and (nearly) 1 at 1. In curves start slowly, Out curves end slowly, InOut curves do both. The order is the order of
	// the option names nodes' Easing properties list (GetEasingNames).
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

	namespace Easing
	{

		constexpr uint32_t c_OperationCount = static_cast<uint32_t>(EasingOperation::InOutCirc) + 1;

		// The option names of an Easing property, in the enum's order.
		inline const char* const* GetNames()
		{
			static const char* const s_Names[c_OperationCount] = { "Linear", "InQuad", "OutQuad", "InOutQuad", "InCubic", "OutCubic", "InOutCubic", "InQuart",
				"OutQuart", "InOutQuart", "InQuint", "OutQuint", "InOutQuint", "InSine", "OutSine", "InOutSine", "InExpo", "OutExpo", "InOutExpo", "InCirc",
				"OutCirc", "InOutCirc" };
			return s_Names;
		}

		enum class Curve : uint8_t
		{
			Linear = 0,
			Quad,
			Cubic,
			Quart,
			Quint,
			Sine,
			Expo,
			Circ
		};

		inline float In(Curve curve, float t)
		{
			switch (curve)
			{
				case Curve::Quad: return t * t;
				case Curve::Cubic: return t * t * t;
				case Curve::Quart: return t * t * t * t;
				case Curve::Quint: return t * t * t * t * t;
				case Curve::Sine: return 1.0f - std::cos(t * glm::half_pi<float>());
				// Esoterica's: 2^(10 (t - 1)) - 0.001, so 0 maps to (almost) 0.
				case Curve::Expo: return std::pow(2.0f, 10.0f * (t - 1.0f)) - 0.001f;
				case Curve::Circ: return -(std::sqrt(std::fmax(0.0f, 1.0f - t * t)) - 1.0f);
				case Curve::Linear: break;
			}
			return t;
		}

		inline float Out(Curve curve, float t) { return 1.0f - In(curve, 1.0f - t); }

		inline float InOut(Curve curve, float t)
		{
			if (t < 0.5f)
				return In(curve, 2.0f * t) * 0.5f;
			return Out(curve, 2.0f * t - 1.0f) * 0.5f + 0.5f;
		}

		// The eased fraction at t (clamped to [0, 1] first; 0 for a t that is not a number). An operation out of range is
		// linear.
		inline float Evaluate(EasingOperation operation, float t)
		{
			t = std::isnan(t) ? 0.0f : std::fmin(std::fmax(t, 0.0f), 1.0f);
			const uint32_t index = static_cast<uint32_t>(operation);
			if (index == 0 || index >= c_OperationCount)
				return t;
			// Operations come in threes (In, Out, InOut) per curve after Linear.
			const Curve curve = static_cast<Curve>(1 + (index - 1) / 3);
			switch ((index - 1) % 3)
			{
				case 0: return In(curve, t);
				case 1: return Out(curve, t);
				default: return InOut(curve, t);
			}
		}

	}

}
