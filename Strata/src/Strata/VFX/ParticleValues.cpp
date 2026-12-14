#include "stpch.h"
#include "Strata/VFX/ParticleValues.h"

#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>

namespace Strata
{

	namespace
	{

		// The largest magnitude a baked curve sample takes (finite in every sum the simulation makes of a few of them).
		constexpr float c_MaxBakedValue = 1.0e30f;

		void Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
		}

		float Clamp(float value, float min, float max)
		{
			return max > min ? std::clamp(value, min, max) : value;
		}

		bool ReadNumber(const nlohmann::json& json, float& outValue)
		{
			if (!json.is_number())
				return false;
			const double value = json.get<double>();
			if (!std::isfinite(value) || std::abs(value) > 3.0e38)
				return false;
			outValue = static_cast<float>(value);
			return true;
		}

		// The temperature row's kelvin at a parameter: the curve or the range's interpolation.
		float ClampTemperature(float kelvin)
		{
			return std::clamp(std::isfinite(kelvin) ? kelvin : c_MinTemperature, c_MinTemperature, c_MaxTemperature);
		}

		// The CIE 1931 functions as Wyman, Sloan and Shirley's multi-lobe fit: a piecewise Gaussian of two widths.
		float Lobe(float x, float mean, float below, float above)
		{
			const float t = (x - mean) / (x < mean ? below : above);
			return std::exp(-0.5f * t * t);
		}

	}

	ParticleValue ParticleValue::Constant(float value)
	{
		ParticleValue result;
		result.Min = value;
		result.Max = value;
		return result;
	}

	ParticleValue ParticleValue::Range(float min, float max)
	{
		ParticleValue result;
		result.Mode = ParticleValueMode::Range;
		result.Min = min;
		result.Max = max;
		return result;
	}

	ParticleValue ParticleValue::FromCurve(FloatCurve curve)
	{
		ParticleValue result;
		result.Mode = ParticleValueMode::Curve;
		result.Curve = std::move(curve);
		return result;
	}

	float ParticleValue::GetSmallest() const
	{
		switch (Mode)
		{
			case ParticleValueMode::Constant:   return Min;
			case ParticleValueMode::Range:      return std::min(Min, Max);
			case ParticleValueMode::Curve:      return Curve.GetValueRange().x;
			case ParticleValueMode::CurveRange: return std::min(Curve.GetValueRange().x, CurveMax.GetValueRange().x);
		}
		return Min;
	}

	float ParticleValue::GetLargest() const
	{
		switch (Mode)
		{
			case ParticleValueMode::Constant:   return Min;
			case ParticleValueMode::Range:      return std::max(Min, Max);
			case ParticleValueMode::Curve:      return Curve.GetValueRange().y;
			case ParticleValueMode::CurveRange: return std::max(Curve.GetValueRange().y, CurveMax.GetValueRange().y);
		}
		return Min;
	}

	ParticleColorValue ParticleColorValue::Constant(const glm::vec4& color)
	{
		ParticleColorValue result;
		result.Color = color;
		return result;
	}

	glm::vec3 BlackbodyColor(float kelvin)
	{
		const double temperature = ClampTemperature(kelvin);
		// Planck's law per wavelength (the constant factor 2hc^2 cancels in the normalization).
		constexpr double c_SecondRadiation = 1.438776877e-2; // hc / k, meter kelvin
		glm::dvec3 xyz(0.0);
		for (int wavelength = 380; wavelength <= 780; wavelength += 5)
		{
			const double meters = wavelength * 1.0e-9;
			const double radiance = 1.0 / (std::pow(meters, 5.0) * (std::exp(c_SecondRadiation / (meters * temperature)) - 1.0));
			const float x = static_cast<float>(wavelength);
			const double xBar = 1.056 * Lobe(x, 599.8f, 37.9f, 31.0f) + 0.362 * Lobe(x, 442.0f, 16.0f, 26.7f) - 0.065 * Lobe(x, 501.1f, 20.4f, 26.2f);
			const double yBar = 0.821 * Lobe(x, 568.8f, 46.9f, 40.5f) + 0.286 * Lobe(x, 530.9f, 16.3f, 31.1f);
			const double zBar = 1.217 * Lobe(x, 437.0f, 11.8f, 36.0f) + 0.681 * Lobe(x, 459.0f, 26.0f, 13.8f);
			xyz += radiance * glm::dvec3(xBar, yBar, zBar);
		}
		// XYZ to linear Rec. 709 (D65).
		glm::dvec3 rgb(3.2404542 * xyz.x - 1.5371385 * xyz.y - 0.4985314 * xyz.z, -0.9692660 * xyz.x + 1.8760108 * xyz.y + 0.0415560 * xyz.z,
			0.0556434 * xyz.x - 0.2040259 * xyz.y + 1.0572252 * xyz.z);
		rgb = glm::max(rgb, glm::dvec3(0.0));
		const double luminance = 0.2126 * rgb.r + 0.7152 * rgb.g + 0.0722 * rgb.b;
		if (!(luminance > 0.0))
			return glm::vec3(1.0f);
		return glm::vec3(rgb / luminance);
	}

	////////////////////////////////////////////////////////////////////////////////
	// JSON
	////////////////////////////////////////////////////////////////////////////////

	nlohmann::json ParticleValueJson::CurveToJson(const FloatCurve& curve)
	{
		nlohmann::json points = nlohmann::json::array();
		for (const FloatCurve::Point& point : curve.GetPoints())
		{
			nlohmann::json entry = nlohmann::json::array({ FloatToJson(point.Parameter), FloatToJson(point.Value), FloatToJson(point.InTangent),
				FloatToJson(point.OutTangent) });
			if (point.Mode == FloatCurve::TangentMode::Locked)
				entry.push_back("Locked");
			points.push_back(std::move(entry));
		}
		return points;
	}

	std::optional<FloatCurve> ParticleValueJson::CurveFromJson(const nlohmann::json& json, float min, float max, std::string* outError)
	{
		if (!json.is_array() || json.empty())
		{
			Fail(outError, "a curve must be an array of points [parameter, value] or [parameter, value, inTangent, outTangent]");
			return std::nullopt;
		}
		if (json.size() > FloatCurve::c_MaxPoints)
		{
			Fail(outError, fmt::format("a curve has at most {} points ({} given)", FloatCurve::c_MaxPoints, json.size()));
			return std::nullopt;
		}
		std::vector<FloatCurve::Point> points;
		bool anyTangents = false;
		bool allTangents = true;
		for (const nlohmann::json& entry : json)
		{
			const size_t size = entry.is_array() ? entry.size() : 0;
			if (size != 2 && size != 4 && size != 5)
			{
				Fail(outError, "a curve point must be [parameter, value] or [parameter, value, inTangent, outTangent] (with \"Locked\" fifth)");
				return std::nullopt;
			}
			FloatCurve::Point point;
			bool numbers = ReadNumber(entry[0], point.Parameter) && ReadNumber(entry[1], point.Value);
			if (size >= 4)
				numbers = numbers && ReadNumber(entry[2], point.InTangent) && ReadNumber(entry[3], point.OutTangent);
			if (!numbers)
			{
				Fail(outError, "a curve point's numbers must be finite");
				return std::nullopt;
			}
			if (size == 5)
			{
				if (!entry[4].is_string() || entry[4].get<std::string>() != "Locked")
				{
					Fail(outError, "a curve point's fifth entry can only be \"Locked\"");
					return std::nullopt;
				}
				point.Mode = FloatCurve::TangentMode::Locked;
			}
			point.Value = Clamp(point.Value, min, max);
			anyTangents = anyTangents || size >= 4;
			allTangents = allTangents && size >= 4;
			points.push_back(point);
		}
		if (anyTangents && !allTangents)
		{
			Fail(outError, "a curve's points either all give their tangents or none do");
			return std::nullopt;
		}
		FloatCurve curve(std::move(points));
		if (!anyTangents)
		{
			// Points without tangents make straight segments.
			std::vector<FloatCurve::Point> sorted = curve.GetPoints();
			FloatCurve::MakeLinearTangents(sorted);
			curve.SetPoints(std::move(sorted));
		}
		return curve;
	}

	nlohmann::json ParticleValueJson::GradientToJson(const ColorGradient& gradient)
	{
		nlohmann::json colors = nlohmann::json::array();
		for (const ColorGradient::ColorStop& stop : gradient.GetColorStops())
			colors.push_back(nlohmann::json::array({ FloatToJson(stop.Position), FloatToJson(stop.Color.r), FloatToJson(stop.Color.g), FloatToJson(stop.Color.b) }));
		nlohmann::json alphas = nlohmann::json::array();
		for (const ColorGradient::AlphaStop& stop : gradient.GetAlphaStops())
			alphas.push_back(nlohmann::json::array({ FloatToJson(stop.Position), FloatToJson(stop.Alpha) }));
		return { { "Colors", std::move(colors) }, { "Alphas", std::move(alphas) } };
	}

	std::optional<ColorGradient> ParticleValueJson::GradientFromJson(const nlohmann::json& json, std::string* outError)
	{
		if (!json.is_object())
		{
			Fail(outError, "a gradient must be an object {\"Colors\": [[position, r, g, b], ...], \"Alphas\": [[position, a], ...]}");
			return std::nullopt;
		}
		for (const auto& [key, value] : json.items())
		{
			if (key != "Colors" && key != "Alphas")
			{
				Fail(outError, fmt::format("a gradient has no \"{}\" (only \"Colors\" and \"Alphas\")", key));
				return std::nullopt;
			}
		}
		std::vector<ColorGradient::ColorStop> colors;
		std::vector<ColorGradient::AlphaStop> alphas;
		auto readStops = [&](const char* key, size_t width, auto add) -> bool
		{
			const nlohmann::json* stops = JsonUtils::Find(json, key);
			if (!stops)
				return true;
			if (!stops->is_array() || stops->size() > ColorGradient::c_MaxStops)
			{
				Fail(outError, fmt::format("a gradient's \"{}\" must be an array of at most {} stops", key, ColorGradient::c_MaxStops));
				return false;
			}
			for (const nlohmann::json& stop : *stops)
			{
				float numbers[4] = {};
				bool valid = stop.is_array() && stop.size() == width;
				for (size_t index = 0; valid && index < width; index++)
					valid = ReadNumber(stop[index], numbers[index]);
				if (!valid)
				{
					Fail(outError, fmt::format("a gradient's \"{}\" stops are arrays of {} finite numbers", key, width));
					return false;
				}
				numbers[0] = std::clamp(numbers[0], 0.0f, 1.0f);
				add(numbers);
			}
			return true;
		};
		const bool read = readStops("Colors", 4, [&](const float* numbers)
				{ colors.push_back({ numbers[0], glm::max(glm::vec3(numbers[1], numbers[2], numbers[3]), glm::vec3(0.0f)) }); })
			&& readStops("Alphas", 2, [&](const float* numbers) { alphas.push_back({ numbers[0], std::clamp(numbers[1], 0.0f, 1.0f) }); });
		if (!read)
			return std::nullopt;
		return ColorGradient(std::move(colors), std::move(alphas));
	}

	nlohmann::json ParticleValueJson::ValueToJson(const ParticleValue& value)
	{
		nlohmann::json json;
		switch (value.Mode)
		{
			case ParticleValueMode::Constant:
				if (value.Parameter.empty())
					return FloatToJson(value.Min);
				json["Constant"] = FloatToJson(value.Min);
				break;
			case ParticleValueMode::Range:
				json["Range"] = nlohmann::json::array({ FloatToJson(value.Min), FloatToJson(value.Max) });
				break;
			case ParticleValueMode::Curve:
				json["Curve"] = CurveToJson(value.Curve);
				break;
			case ParticleValueMode::CurveRange:
				json["CurveRange"] = nlohmann::json::array({ CurveToJson(value.Curve), CurveToJson(value.CurveMax) });
				break;
		}
		if (!value.Parameter.empty())
			json["Parameter"] = value.Parameter;
		return json;
	}

	std::optional<ParticleValue> ParticleValueJson::ValueFromJson(const nlohmann::json& json, float min, float max, std::string* outError)
	{
		ParticleValue value;
		if (json.is_number())
		{
			float number = 0.0f;
			if (!ReadNumber(json, number))
			{
				Fail(outError, "a value must be finite");
				return std::nullopt;
			}
			return ParticleValue::Constant(Clamp(number, min, max));
		}
		if (!json.is_object())
		{
			Fail(outError, "a value must be a number or an object with one of \"Constant\", \"Range\", \"Curve\" or \"CurveRange\"");
			return std::nullopt;
		}
		int kinds = 0;
		for (const auto& [key, entry] : json.items())
		{
			if (key == "Parameter")
			{
				if (!entry.is_string() || entry.get<std::string>().empty())
				{
					Fail(outError, "a value's \"Parameter\" must name a parameter of the effect");
					return std::nullopt;
				}
				value.Parameter = entry.get<std::string>();
				continue;
			}
			kinds++;
			if (key == "Constant")
			{
				value.Mode = ParticleValueMode::Constant;
				if (!ReadNumber(entry, value.Min))
				{
					Fail(outError, "a value's \"Constant\" must be a finite number");
					return std::nullopt;
				}
				value.Min = Clamp(value.Min, min, max);
				value.Max = value.Min;
			}
			else if (key == "Range")
			{
				value.Mode = ParticleValueMode::Range;
				if (!entry.is_array() || entry.size() != 2 || !ReadNumber(entry[0], value.Min) || !ReadNumber(entry[1], value.Max))
				{
					Fail(outError, "a value's \"Range\" must be [min, max] of finite numbers");
					return std::nullopt;
				}
				value.Min = Clamp(value.Min, min, max);
				value.Max = Clamp(value.Max, min, max);
			}
			else if (key == "Curve")
			{
				value.Mode = ParticleValueMode::Curve;
				std::optional<FloatCurve> curve = CurveFromJson(entry, min, max, outError);
				if (!curve)
					return std::nullopt;
				value.Curve = std::move(*curve);
			}
			else if (key == "CurveRange")
			{
				value.Mode = ParticleValueMode::CurveRange;
				if (!entry.is_array() || entry.size() != 2)
				{
					Fail(outError, "a value's \"CurveRange\" must be [curve, curve]");
					return std::nullopt;
				}
				std::optional<FloatCurve> first = CurveFromJson(entry[0], min, max, outError);
				std::optional<FloatCurve> second = first ? CurveFromJson(entry[1], min, max, outError) : std::nullopt;
				if (!second)
					return std::nullopt;
				value.Curve = std::move(*first);
				value.CurveMax = std::move(*second);
			}
			else
			{
				Fail(outError, fmt::format("a value has no \"{}\" (one of \"Constant\", \"Range\", \"Curve\", \"CurveRange\", and \"Parameter\")", key));
				return std::nullopt;
			}
		}
		if (kinds != 1)
		{
			Fail(outError, "a value must have exactly one of \"Constant\", \"Range\", \"Curve\" or \"CurveRange\"");
			return std::nullopt;
		}
		return value;
	}

	nlohmann::json ParticleValueJson::ColorToJson(const ParticleColorValue& value)
	{
		const nlohmann::json color = nlohmann::json::array({ FloatToJson(value.Color.r), FloatToJson(value.Color.g), FloatToJson(value.Color.b),
			FloatToJson(value.Color.a) });
		if (value.Mode == ParticleColorMode::Color && value.Parameter.empty())
			return color;
		nlohmann::json json;
		switch (value.Mode)
		{
			case ParticleColorMode::Color:
				break;
			case ParticleColorMode::Gradient:
				json["Gradient"] = GradientToJson(value.Gradient);
				break;
			case ParticleColorMode::RandomFromGradient:
				json["RandomFromGradient"] = GradientToJson(value.Gradient);
				break;
			case ParticleColorMode::Temperature:
				json["Temperature"] = ValueToJson(value.Temperature);
				break;
		}
		json["Color"] = color;
		if (!value.Parameter.empty())
			json["Parameter"] = value.Parameter;
		return json;
	}

	std::optional<ParticleColorValue> ParticleValueJson::ColorFromJson(const nlohmann::json& json, std::string* outError)
	{
		auto readColor = [&](const nlohmann::json& entry, glm::vec4& outColor) -> bool
		{
			float channels[4] = {};
			bool valid = entry.is_array() && (entry.size() == 3 || entry.size() == 4);
			for (size_t index = 0; valid && index < entry.size(); index++)
				valid = ReadNumber(entry[index], channels[index]);
			if (!valid)
			{
				Fail(outError, "a color must be [r, g, b] or [r, g, b, a] of finite numbers (linear)");
				return false;
			}
			outColor = glm::vec4(std::max(channels[0], 0.0f), std::max(channels[1], 0.0f), std::max(channels[2], 0.0f),
				entry.size() == 4 ? std::clamp(channels[3], 0.0f, 1.0f) : 1.0f);
			return true;
		};

		ParticleColorValue value;
		if (json.is_array())
		{
			if (!readColor(json, value.Color))
				return std::nullopt;
			return value;
		}
		if (!json.is_object())
		{
			Fail(outError, "a color value must be [r, g, b, a] or an object with \"Color\", \"Gradient\", \"RandomFromGradient\" or \"Temperature\"");
			return std::nullopt;
		}
		int kinds = 0;
		for (const auto& [key, entry] : json.items())
		{
			if (key == "Color")
			{
				if (!readColor(entry, value.Color))
					return std::nullopt;
			}
			else if (key == "Parameter")
			{
				if (!entry.is_string() || entry.get<std::string>().empty())
				{
					Fail(outError, "a color's \"Parameter\" must name a Color parameter of the effect");
					return std::nullopt;
				}
				value.Parameter = entry.get<std::string>();
			}
			else if (key == "Gradient" || key == "RandomFromGradient")
			{
				kinds++;
				value.Mode = key == "Gradient" ? ParticleColorMode::Gradient : ParticleColorMode::RandomFromGradient;
				std::optional<ColorGradient> gradient = GradientFromJson(entry, outError);
				if (!gradient)
					return std::nullopt;
				value.Gradient = std::move(*gradient);
			}
			else if (key == "Temperature")
			{
				kinds++;
				value.Mode = ParticleColorMode::Temperature;
				std::optional<ParticleValue> temperature = ValueFromJson(entry, c_MinTemperature, c_MaxTemperature, outError);
				if (!temperature)
					return std::nullopt;
				if (temperature->Mode == ParticleValueMode::CurveRange || !temperature->Parameter.empty())
				{
					Fail(outError, "a color's \"Temperature\" is a constant, a range or a curve in kelvin, without a parameter");
					return std::nullopt;
				}
				value.Temperature = std::move(*temperature);
			}
			else
			{
				Fail(outError, fmt::format("a color value has no \"{}\"", key));
				return std::nullopt;
			}
		}
		if (kinds > 1)
		{
			Fail(outError, "a color value has at most one of \"Gradient\", \"RandomFromGradient\" and \"Temperature\"");
			return std::nullopt;
		}
		return value;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Baking
	////////////////////////////////////////////////////////////////////////////////

	ParticleTableBuilder::ParticleTableBuilder(ParameterResolver resolver)
		: m_Resolver(std::move(resolver))
	{
	}

	uint32_t ParticleTableBuilder::GetCurveRowCount() const
	{
		return static_cast<uint32_t>(m_Curves.size() / ParticleGPU::c_CurveSamples);
	}

	uint32_t ParticleTableBuilder::GetGradientRowCount() const
	{
		return static_cast<uint32_t>(m_Gradients.size() / ParticleGPU::c_CurveSamples);
	}

	std::optional<uint32_t> ParticleTableBuilder::AddCurveRow(const FloatCurve& curve, float scale, std::string* outError)
	{
		const uint32_t row = GetCurveRowCount();
		if (row >= ParticleGPU::c_NoRow)
		{
			Fail(outError, "the effect has too many curves");
			return std::nullopt;
		}
		const size_t first = m_Curves.size();
		m_Curves.resize(first + ParticleGPU::c_CurveSamples);
		curve.Sample(std::span<float>(m_Curves.data() + first, ParticleGPU::c_CurveSamples));
		// Tangents may overshoot between the keys (which the reader clamped to their field's range): a curve whose keys are
		// all at or above 0 (lifetimes, sizes, rates) never bakes below 0, and no sample leaves the finite floats.
		bool nonNegative = true;
		for (const FloatCurve::Point& point : curve.GetPoints())
			nonNegative = nonNegative && point.Value >= 0.0f;
		for (size_t sample = first; sample < m_Curves.size(); sample++)
		{
			float value = m_Curves[sample] * scale;
			if (!std::isfinite(value))
				value = value > 0.0f ? c_MaxBakedValue : (value < 0.0f ? -c_MaxBakedValue : 0.0f);
			value = std::clamp(value, nonNegative ? 0.0f : -c_MaxBakedValue, c_MaxBakedValue);
			m_Curves[sample] = value;
		}
		return row;
	}

	std::optional<uint32_t> ParticleTableBuilder::AddGradientRow(const std::function<glm::vec4(float)>& evaluate, std::string* outError)
	{
		const uint32_t row = GetGradientRowCount();
		if (row >= ParticleGPU::c_NoRow)
		{
			Fail(outError, "the effect has too many gradients");
			return std::nullopt;
		}
		for (uint32_t sample = 0; sample < ParticleGPU::c_CurveSamples; sample++)
			m_Gradients.push_back(evaluate(static_cast<float>(sample) / static_cast<float>(ParticleGPU::c_CurveSamples - 1)));
		return row;
	}

	bool ParticleTableBuilder::ResolveParameter(const std::string& name, bool color, uint32_t& outSlot, std::string* outError)
	{
		outSlot = ParticleGPU::c_NoParameter;
		if (name.empty())
			return true;
		const std::optional<uint32_t> slot = m_Resolver ? m_Resolver(name, color, outError) : std::nullopt;
		if (!slot)
		{
			if (!m_Resolver)
				Fail(outError, fmt::format("the parameter \"{}\" is not declared", name));
			return false;
		}
		outSlot = *slot;
		return true;
	}

	std::optional<uint32_t> ParticleTableBuilder::AddIntegratedCurveRow(const FloatCurve& curve, float scale, std::string* outError)
	{
		const std::optional<uint32_t> row = AddCurveRow(curve, scale, outError);
		if (!row)
			return std::nullopt;
		if (*row + 1 >= ParticleGPU::c_NoRow)
		{
			Fail(outError, "the effect has too many curves");
			return std::nullopt;
		}
		// The sums in the order the simulation once added them up (sample by sample in float), so the values stay as they were.
		const size_t first = size_t(*row) * ParticleGPU::c_CurveSamples;
		m_Curves.resize(first + 2 * ParticleGPU::c_CurveSamples);
		float sum = 0.0f;
		m_Curves[first + ParticleGPU::c_CurveSamples] = 0.0f;
		for (uint32_t sample = 1; sample < ParticleGPU::c_CurveSamples; sample++)
		{
			sum += (m_Curves[first + sample - 1] + m_Curves[first + sample]) * 0.5f;
			m_Curves[first + ParticleGPU::c_CurveSamples + sample] = sum;
		}
		return row;
	}

	bool ParticleTableBuilder::BakeValue(const ParticleValue& value, float scale, ParticleGPU::GPUValue& outValue, std::string* outError)
	{
		return BakeValueRows(value, scale, false, outValue, outError);
	}

	bool ParticleTableBuilder::BakeIntegratedValue(const ParticleValue& value, float scale, ParticleGPU::GPUValue& outValue, std::string* outError)
	{
		return BakeValueRows(value, scale, true, outValue, outError);
	}

	bool ParticleTableBuilder::BakeValueRows(const ParticleValue& value, float scale, bool integrated, ParticleGPU::GPUValue& outValue, std::string* outError)
	{
		const auto addRow = [&](const FloatCurve& curve) { return integrated ? AddIntegratedCurveRow(curve, scale, outError) : AddCurveRow(curve, scale, outError); };
		uint32_t parameter = ParticleGPU::c_NoParameter;
		if (!ResolveParameter(value.Parameter, false, parameter, outError))
			return false;
		outValue = {};
		outValue.Mode = static_cast<uint32_t>(value.Mode) | (parameter << 8);
		switch (value.Mode)
		{
			case ParticleValueMode::Constant:
				outValue.A = value.Min * scale;
				outValue.B = outValue.A;
				return true;
			case ParticleValueMode::Range:
				outValue.A = value.Min * scale;
				outValue.B = value.Max * scale;
				return true;
			case ParticleValueMode::Curve:
			{
				const std::optional<uint32_t> row = addRow(value.Curve);
				if (!row)
					return false;
				outValue.Tables = *row | (ParticleGPU::c_NoRow << 16);
				return true;
			}
			case ParticleValueMode::CurveRange:
			{
				const std::optional<uint32_t> first = addRow(value.Curve);
				const std::optional<uint32_t> second = first ? addRow(value.CurveMax) : std::nullopt;
				if (!second)
					return false;
				outValue.Tables = *first | (*second << 16);
				return true;
			}
		}
		return false;
	}

	bool ParticleTableBuilder::BakeColor(const ParticleColorValue& value, ParticleGPU::GPUColorValue& outValue, std::string* outError)
	{
		outValue = {};
		if (!ResolveParameter(value.Parameter, true, outValue.Parameter, outError))
			return false;
		outValue.Color = value.Color;
		std::optional<uint32_t> row;
		switch (value.Mode)
		{
			case ParticleColorMode::Color:
				outValue.Mode = static_cast<uint32_t>(ParticleGPU::ColorMode::Constant);
				return true;
			case ParticleColorMode::Gradient:
			case ParticleColorMode::RandomFromGradient:
				outValue.Mode = static_cast<uint32_t>(value.Mode == ParticleColorMode::Gradient ? ParticleGPU::ColorMode::Gradient
					: ParticleGPU::ColorMode::RandomFromGradient);
				row = AddGradientRow([&value](float position) { return value.Gradient.Evaluate(position); }, outError);
				break;
			case ParticleColorMode::Temperature:
			{
				const ParticleValue& temperature = value.Temperature;
				if (temperature.Mode == ParticleValueMode::Constant)
				{
					outValue.Mode = static_cast<uint32_t>(ParticleGPU::ColorMode::Constant);
					outValue.Color *= glm::vec4(BlackbodyColor(temperature.Min), 1.0f);
					return true;
				}
				// A range becomes a gradient from its low to its high end, sampled at random; a curve one over its parameter.
				const bool range = temperature.Mode == ParticleValueMode::Range;
				outValue.Mode = static_cast<uint32_t>(range ? ParticleGPU::ColorMode::RandomFromGradient : ParticleGPU::ColorMode::Gradient);
				row = AddGradientRow([&temperature, range](float position)
				{
					const float kelvin = range ? temperature.Min + (temperature.Max - temperature.Min) * position : temperature.Curve.Evaluate(position);
					return glm::vec4(BlackbodyColor(kelvin), 1.0f);
				}, outError);
				break;
			}
		}
		if (!row)
			return false;
		outValue.Table = *row;
		return true;
	}

}
