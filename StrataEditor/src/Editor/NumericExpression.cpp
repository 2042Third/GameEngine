#include "Editor/NumericExpression.h"

#include <cmath>
#include <cstdint>
#include <string_view>

namespace Strata::NumericExpression
{

	namespace
	{

		// Exact powers of ten up to 10^22 (doubles hold them exactly), so a number with few digits is read as the closest
		// double to it, as a compiler reads the literal.
		double PowerOfTen(int exponent)
		{
			double result = 1.0;
			for (int index = 0; index < exponent; index++)
				result *= 10.0;
			return result;
		}

		bool IsDigit(char character)
		{
			return character >= '0' && character <= '9';
		}

		// A recursive descent over the text: expression := term (('+' | '-') term)*, term := unary (('*' | '/') unary)*,
		// unary := '-' unary | primary, primary := number unit? | '(' expression ')'. Every step fails (returns nothing)
		// on what it cannot read; Evaluate then rejects the whole text.
		class Parser
		{
		public:
			Parser(std::string_view text, Units units)
				: m_Text(text), m_Units(units)
			{
			}

			std::optional<double> ParseAll()
			{
				std::optional<double> value = ParseExpression(0);
				SkipSpaces();
				if (!value || m_Position != m_Text.size())
					return std::nullopt;
				return value;
			}

			std::optional<double> ParseExpression(int depth)
			{
				std::optional<double> value = ParseTerm(depth);
				while (value)
				{
					SkipSpaces();
					if (Accept('+'))
						value = Combine(*value, ParseTerm(depth), '+');
					else if (Accept('-'))
						value = Combine(*value, ParseTerm(depth), '-');
					else
						break;
				}
				return value;
			}

			std::optional<double> ParseTerm(int depth)
			{
				std::optional<double> value = ParseUnary(depth);
				while (value)
				{
					SkipSpaces();
					if (Accept('*'))
						value = Combine(*value, ParseUnary(depth), '*');
					else if (Accept('/'))
						value = Combine(*value, ParseUnary(depth), '/');
					else
						break;
				}
				return value;
			}

			std::optional<double> ParseUnary(int depth)
			{
				SkipSpaces();
				if (depth > c_MaxDepth)
					return std::nullopt;
				if (Accept('-'))
				{
					const std::optional<double> value = ParseUnary(depth + 1);
					return value ? std::optional<double>(-*value) : std::nullopt;
				}
				return ParsePrimary(depth);
			}

			std::optional<double> ParsePrimary(int depth)
			{
				SkipSpaces();
				if (Accept('('))
				{
					if (depth >= c_MaxDepth)
						return std::nullopt;
					const std::optional<double> value = ParseExpression(depth + 1);
					SkipSpaces();
					if (!value || !Accept(')'))
						return std::nullopt;
					return value;
				}
				const std::optional<double> number = ParseNumber();
				if (!number)
					return std::nullopt;
				const std::optional<double> unit = ParseUnit();
				if (!unit)
					return std::nullopt;
				return Finite(*number * *unit);
			}

			// Digits with an optional fraction and exponent, read without the C library (whose decimal point follows the locale).
			std::optional<double> ParseNumber()
			{
				uint64_t mantissa = 0;
				int digits = 0;
				int scale = 0; // The decimal exponent the mantissa's digits are off by
				bool any = false;
				while (m_Position < m_Text.size() && IsDigit(m_Text[m_Position]))
				{
					AddDigit(mantissa, digits, scale, m_Text[m_Position] - '0', false);
					any = true;
					m_Position++;
				}
				if (m_Position < m_Text.size() && m_Text[m_Position] == '.')
				{
					m_Position++;
					while (m_Position < m_Text.size() && IsDigit(m_Text[m_Position]))
					{
						AddDigit(mantissa, digits, scale, m_Text[m_Position] - '0', true);
						any = true;
						m_Position++;
					}
				}
				if (!any)
					return std::nullopt;
				// An exponent: 'e' followed by a signed integer (an 'e' not followed by one is no exponent and fails as a unit).
				if (m_Position + 1 < m_Text.size() && (m_Text[m_Position] == 'e' || m_Text[m_Position] == 'E'))
				{
					size_t position = m_Position + 1;
					bool negative = false;
					if (m_Text[position] == '+' || m_Text[position] == '-')
					{
						negative = m_Text[position] == '-';
						position++;
					}
					if (position < m_Text.size() && IsDigit(m_Text[position]))
					{
						int exponent = 0;
						while (position < m_Text.size() && IsDigit(m_Text[position]))
						{
							// Far beyond any double: the result is then infinite or zero, and rejected or kept as such.
							if (exponent < 10000)
								exponent = exponent * 10 + (m_Text[position] - '0');
							position++;
						}
						scale += negative ? -exponent : exponent;
						m_Position = position;
					}
				}
				double value = static_cast<double>(mantissa);
				if (value == 0.0)
					return 0.0;
				if (scale > 0)
					value = scale <= 22 ? value * PowerOfTen(scale) : value * std::pow(10.0, scale);
				else if (scale < 0)
					value = -scale <= 22 ? value / PowerOfTen(-scale) : value / std::pow(10.0, -scale);
				return Finite(value);
			}

			// The factor of the unit after a number: none is 1.
			std::optional<double> ParseUnit()
			{
				SkipSpaces();
				const auto take = [this](std::string_view unit)
				{
					if (m_Text.substr(m_Position, unit.size()) != unit)
						return false;
					// A unit ends where a word would: "cmx" is no unit.
					const size_t end = m_Position + unit.size();
					if (end < m_Text.size() && ((m_Text[end] >= 'a' && m_Text[end] <= 'z') || (m_Text[end] >= 'A' && m_Text[end] <= 'Z')))
						return false;
					m_Position = end;
					return true;
				};
				// Units the field does not take are refused, as other words are (a length in degrees is a mistake).
				const bool lengths = m_Units == Units::Any || m_Units == Units::Length;
				const bool angles = m_Units == Units::Any || m_Units == Units::Angle;
				if (take("cm"))
					return lengths ? std::optional<double>(0.01) : std::nullopt;
				if (take("mm"))
					return lengths ? std::optional<double>(0.001) : std::nullopt;
				if (take("deg"))
					return angles ? std::optional<double>(1.0) : std::nullopt;
				if (take("m"))
					return lengths ? std::optional<double>(1.0) : std::nullopt;
				if (m_Position < m_Text.size() && ((m_Text[m_Position] >= 'a' && m_Text[m_Position] <= 'z') || (m_Text[m_Position] >= 'A' && m_Text[m_Position] <= 'Z')))
					return std::nullopt;
				return 1.0;
			}
		private:
			// Digits past the 19th of the mantissa only scale it (they are below a double's precision anyway).
			static void AddDigit(uint64_t& mantissa, int& digits, int& scale, int digit, bool fraction)
			{
				if (digits < 19)
				{
					if (mantissa != 0 || digit != 0)
						digits++;
					mantissa = mantissa * 10 + static_cast<uint64_t>(digit);
					if (fraction)
						scale--;
				}
				else if (!fraction)
				{
					scale++;
				}
			}

			static std::optional<double> Finite(double value)
			{
				return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
			}

			static std::optional<double> Combine(double left, std::optional<double> right, char operation)
			{
				if (!right)
					return std::nullopt;
				switch (operation)
				{
					case '+': return Finite(left + *right);
					case '-': return Finite(left - *right);
					case '*': return Finite(left * *right);
					case '/': return *right == 0.0 ? std::nullopt : Finite(left / *right);
					default: return std::nullopt;
				}
			}

			void SkipSpaces()
			{
				while (m_Position < m_Text.size() && (m_Text[m_Position] == ' ' || m_Text[m_Position] == '\t'))
					m_Position++;
			}

			bool Accept(char character)
			{
				if (m_Position < m_Text.size() && m_Text[m_Position] == character)
				{
					m_Position++;
					return true;
				}
				return false;
			}
		private:
			std::string_view m_Text;
			Units m_Units = Units::Any;
			size_t m_Position = 0;
		};

		std::string_view Trim(std::string_view text)
		{
			while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
				text.remove_prefix(1);
			while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
				text.remove_suffix(1);
			return text;
		}

	}

	bool IsRelative(std::string_view text)
	{
		text = Trim(text);
		return !text.empty() && (text.front() == '+' || text.front() == '*' || text.front() == '/');
	}

	std::optional<double> Evaluate(std::string_view text, double current, Units units)
	{
		if (text.size() > c_MaxLength)
			return std::nullopt;
		text = Trim(text);
		if (text.empty())
			return std::nullopt;
		// A leading +, * or / continues from the current value.
		const char first = text.front();
		if (first == '+' || first == '*' || first == '/')
		{
			if (!std::isfinite(current))
				return std::nullopt;
			const std::optional<double> operand = Parser(text.substr(1), units).ParseAll();
			if (!operand)
				return std::nullopt;
			double result = 0.0;
			if (first == '+')
				result = current + *operand;
			else if (first == '*')
				result = current * *operand;
			else if (*operand == 0.0)
				return std::nullopt;
			else
				result = current / *operand;
			return std::isfinite(result) ? std::optional<double>(result) : std::nullopt;
		}
		return Parser(text, units).ParseAll();
	}

}
