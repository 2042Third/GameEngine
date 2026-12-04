#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace Strata
{

	// What a person types into a number field, evaluated as Blender's fields do (the Inspector's typing, UI/PropertyWidgets):
	// - arithmetic with + - * /, parentheses and unary minus, with the usual precedence ("2*3+1" is 7, "90/4" 22.5);
	// - a leading +, * or / works on the field's current value ("+0.5" adds half a unit, "*2" doubles it, "/4" quarters it);
	//   a leading minus is a negative number ("-3" is -3), as people mean it;
	// - numbers in the C locale's form (a point for decimals, an optional exponent: "1.5e3"), each followed by an optional
	//   unit: "m" (metres, the unit lengths are in), "cm" (a hundredth), "mm" (a thousandth) and "deg" (degrees, the unit
	//   angles show in), with or without a space ("150 cm", "90deg"), where the field takes them (Units);
	// Spaces are ignored between tokens. Returns nothing for anything else: garbage, an empty text, a division by zero, a
	// result or an intermediate value that is not finite (overflow), more than c_MaxLength characters or parentheses nested
	// deeper than c_MaxDepth. The caller then leaves the value as it was.
	namespace NumericExpression
	{

		constexpr size_t c_MaxLength = 256;
		constexpr int c_MaxDepth = 32;

		// The units a field takes: any of them; lengths (m, cm, mm: positions, sizes and other numbers, whose unit the
		// reflection does not say); angles (deg: rotations); none (whole numbers). A unit the field does not take is refused.
		enum class Units : uint8_t
		{
			Any = 0,
			Length,
			Angle,
			None
		};

		std::optional<double> Evaluate(std::string_view text, double current, Units units = Units::Any);
		// Whether the text starts with a leading +, * or / (it works on the current value).
		bool IsRelative(std::string_view text);

	}

}
