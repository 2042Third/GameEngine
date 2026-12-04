#include <doctest/doctest.h>

#include "Editor/NumericExpression.h"

#include <limits>
#include <optional>
#include <string>
#include <string_view>

using namespace Strata;

namespace
{

	double Value(std::string_view text, double current = 0.0)
	{
		const std::optional<double> value = NumericExpression::Evaluate(text, current);
		INFO(std::string(text));
		REQUIRE(value.has_value());
		return *value;
	}

	bool Rejects(std::string_view text, double current = 0.0)
	{
		return !NumericExpression::Evaluate(text, current).has_value();
	}

}

TEST_SUITE("Editor.NumericExpression")
{
	TEST_CASE("Numbers read as the closest double, in the C locale's form")
	{
		CHECK(Value("2") == 2.0);
		CHECK(Value("0.1") == 0.1);
		CHECK(Value("12.375") == 12.375);
		CHECK(Value(".5") == 0.5);
		CHECK(Value("3.") == 3.0);
		CHECK(Value("1.5e3") == 1500.0);
		CHECK(Value("25E-2") == 0.25);
		CHECK(Value("  7  ") == 7.0);
		CHECK(Value("0.000000000000000000000000001") == doctest::Approx(1e-27));
	}

	TEST_CASE("Operators take their usual precedence, parentheses group and minus negates")
	{
		CHECK(Value("2*3+1") == 7.0);
		CHECK(Value("1+2*3") == 7.0);
		CHECK(Value("(1+2)*3") == 9.0);
		CHECK(Value("90/4") == 22.5);
		CHECK(Value("10-4-3") == 3.0);
		CHECK(Value("16/4/2") == 2.0);
		CHECK(Value("-3") == -3.0);
		CHECK(Value("--3") == 3.0);
		CHECK(Value("2*-3") == -6.0);
		CHECK(Value("-(2+3)*2") == -10.0);
		CHECK(Value("( 1 + 1 ) * ( 2 )") == 4.0);
	}

	TEST_CASE("A leading +, * or / works on the current value; a leading minus is a negative number")
	{
		CHECK(Value("+0.5", 2.0) == 2.5);
		CHECK(Value("*2", 1.25) == 2.5);
		CHECK(Value("/4", 10.0) == 2.5);
		CHECK(Value("+2*3", 1.0) == 7.0);
		CHECK(Value("-0.5", 2.0) == -0.5);
		CHECK(Rejects("/0", 3.0));
		CHECK(Rejects("+", 3.0));
	}

	TEST_CASE("Units scale the number they follow")
	{
		CHECK(Value("150cm") == doctest::Approx(1.5));
		CHECK(Value("150 cm") == doctest::Approx(1.5));
		CHECK(Value("2m") == 2.0);
		CHECK(Value("250mm") == doctest::Approx(0.25));
		CHECK(Value("90deg") == 90.0);
		CHECK(Value("1m+50cm") == doctest::Approx(1.5));
		CHECK(Value("+10cm", 1.0) == doctest::Approx(1.1));
		CHECK(Rejects("2km"));
		CHECK(Rejects("2cmx"));
		CHECK(Rejects("cm"));
	}

	TEST_CASE("A field takes only its own kind of unit: lengths in metres, angles in degrees, counts and colours none")
	{
		using NumericExpression::Units;
		CHECK(NumericExpression::Evaluate("150cm", 0.0, Units::Length) == doctest::Approx(1.5));
		CHECK_FALSE(NumericExpression::Evaluate("90deg", 0.0, Units::Length).has_value());
		CHECK(NumericExpression::Evaluate("90deg", 0.0, Units::Angle) == doctest::Approx(90.0));
		CHECK_FALSE(NumericExpression::Evaluate("2m", 0.0, Units::Angle).has_value());
		CHECK_FALSE(NumericExpression::Evaluate("3cm", 0.0, Units::None).has_value());
		CHECK_FALSE(NumericExpression::Evaluate("3deg", 0.0, Units::None).has_value());
		CHECK(NumericExpression::Evaluate("3*2", 0.0, Units::None) == doctest::Approx(6.0));
		// Unitless numbers are fine everywhere.
		CHECK(NumericExpression::Evaluate("+1", 2.0, Units::Angle) == doctest::Approx(3.0));
	}

	TEST_CASE("Relative expressions are those that start from the current value")
	{
		CHECK(NumericExpression::IsRelative("+1"));
		CHECK(NumericExpression::IsRelative(" *2"));
		CHECK(NumericExpression::IsRelative("/2"));
		CHECK_FALSE(NumericExpression::IsRelative("-1"));
		CHECK_FALSE(NumericExpression::IsRelative("2+1"));
		CHECK_FALSE(NumericExpression::IsRelative(""));
	}

	TEST_CASE("Garbage, overflow and division by zero are rejected")
	{
		for (const char* text : { "", "   ", "abc", "1+", "*", "(1", "1)", "1 2", "1..2", "1,5", "2**3", "1/0", "1/(2-2)", "1e999", "1e308*10",
			"-1e308-1e308", "nan", "inf", "0x10" })
		{
			CAPTURE(text);
			CHECK(Rejects(text, 1.0));
		}
		// Too long, or nested too deep for the parser's stack.
		CHECK(Rejects(std::string(NumericExpression::c_MaxLength + 1, '1')));
		const std::string deep = std::string(NumericExpression::c_MaxDepth + 1, '(') + "1" + std::string(NumericExpression::c_MaxDepth + 1, ')');
		CHECK(Rejects(deep));
		const std::string fine = std::string(4, '(') + "1" + std::string(4, ')');
		CHECK(Value(fine) == 1.0);
		const std::string negations(NumericExpression::c_MaxDepth + 2, '-');
		CHECK(Rejects(negations + "1"));
		// A relative operation on a value that is no number.
		CHECK(Rejects("+1", std::numeric_limits<double>::infinity()));
	}
}
