#pragma once

#include "Strata/Math/ColorGradient.h"
#include "Strata/Math/FloatCurve.h"
#include "Strata/VFX/ParticleSceneGPU.h"

#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// How a ParticleValue gives a number (ParticleGPU::ValueMode).
	enum class ParticleValueMode : uint8_t
	{
		Constant = 0,
		Range,      // Uniform between Min and Max per particle
		Curve,      // Over the particle's normalized age, or the emitter's normalized cycle time for values taken at spawn
		CurveRange  // Between Curve and CurveMax per particle
	};

	// A number a module takes: a constant, a random range, a curve or a random point between two curves, optionally times a
	// user parameter of the asset (a Float parameter's value).
	struct ParticleValue
	{
		ParticleValueMode Mode = ParticleValueMode::Constant;
		float Min = 0.0f; // Constant: the value; Range: its bounds
		float Max = 0.0f;
		FloatCurve Curve;
		FloatCurve CurveMax; // CurveRange's second curve
		std::string Parameter; // Empty: none

		static ParticleValue Constant(float value);
		static ParticleValue Range(float min, float max);
		static ParticleValue FromCurve(FloatCurve curve);

		// The smallest and largest numbers it can give before its parameter (curves by their value range).
		float GetSmallest() const;
		float GetLargest() const;

		bool operator==(const ParticleValue&) const = default;
	};

	// How a ParticleColorValue gives a color.
	enum class ParticleColorMode : uint8_t
	{
		Color = 0,          // One color
		Gradient,           // Over the particle's normalized age (or the emitter's cycle for colors taken at spawn)
		RandomFromGradient, // A random point of the gradient per particle
		Temperature         // A blackbody's color, Temperature in kelvin (a constant, a range or a curve), luminance 1
	};

	// A color a module takes, linear RGB and alpha, optionally times a user Color parameter.
	struct ParticleColorValue
	{
		ParticleColorMode Mode = ParticleColorMode::Color;
		glm::vec4 Color = glm::vec4(1.0f); // Color; times the others
		ColorGradient Gradient;
		ParticleValue Temperature = ParticleValue::Constant(6500.0f);
		std::string Parameter;

		static ParticleColorValue Constant(const glm::vec4& color);

		bool operator==(const ParticleColorValue&) const = default;
	};

	// Temperatures the blackbody colors cover (kelvin): values are clamped to them.
	constexpr float c_MinTemperature = 800.0f;
	constexpr float c_MaxTemperature = 12000.0f;

	// The color of a blackbody at `kelvin` (clamped to [c_MinTemperature, c_MaxTemperature]) in linear Rec. 709 with luminance
	// 1: Planck's law integrated against the CIE 1931 2-degree observer from 380 to 780 nm (the functions as Wyman, Sloan and
	// Shirley's multi-lobe fit, "Simple Analytic Approximations to the CIE XYZ Color Matching Functions", JCGT 2013), negative
	// channels clamped to 0. Flames (1,000 to 1,900 K) and sparks reach below the white balance's locus.
	glm::vec3 BlackbodyColor(float kelvin);

	// Reading and writing values in effect documents (ParticleSystemAsset). Readers fail (nullopt, with the reason) for the
	// wrong JSON types, too many points or stops and numbers that are not finite; numbers are clamped to [min, max] when
	// max > min.
	namespace ParticleValueJson
	{

		// [[parameter, value], ...] (straight segments) or [[parameter, value, inTangent, outTangent(, "Locked")], ...].
		nlohmann::json CurveToJson(const FloatCurve& curve);
		std::optional<FloatCurve> CurveFromJson(const nlohmann::json& json, float min, float max, std::string* outError);

		// {"Colors": [[position, r, g, b], ...], "Alphas": [[position, a], ...]}.
		nlohmann::json GradientToJson(const ColorGradient& gradient);
		std::optional<ColorGradient> GradientFromJson(const nlohmann::json& json, std::string* outError);

		// A number (a constant), or {"Constant": x} | {"Range": [a, b]} | {"Curve": curve} | {"CurveRange": [curve, curve]},
		// with "Parameter": name.
		nlohmann::json ValueToJson(const ParticleValue& value);
		std::optional<ParticleValue> ValueFromJson(const nlohmann::json& json, float min, float max, std::string* outError);

		// [r, g, b, a] (a color), or {"Color": [r, g, b, a]} | {"Gradient": gradient} | {"RandomFromGradient": gradient} |
		// {"Temperature": value}, with "Color" times the others and "Parameter": name.
		nlohmann::json ColorToJson(const ParticleColorValue& value);
		std::optional<ParticleColorValue> ColorFromJson(const nlohmann::json& json, std::string* outError);

	}

	// Curve and gradient rows an asset's bake makes (ParticleGPU::c_CurveSamples samples each), and the GPU forms of values.
	class ParticleTableBuilder
	{
	public:
		// A user parameter's slot by name and whether its type fits (Float for values, Color for colors); nullopt with the reason.
		using ParameterResolver = std::function<std::optional<uint32_t>(std::string_view name, bool color, std::string* outError)>;

		explicit ParticleTableBuilder(ParameterResolver resolver);

		// The value times `scale` (unit conversions: degrees to radians). False, with the reason, for a parameter that does not
		// resolve or more rows than a row index holds.
		bool BakeValue(const ParticleValue& value, float scale, ParticleGPU::GPUValue& outValue, std::string* outError);
		bool BakeColor(const ParticleColorValue& value, ParticleGPU::GPUColorValue& outValue, std::string* outError);
		// A value the simulation integrates over its parameter (the rotation over life): each curve row is followed by its
		// running sums of trapezoids (sample k: the integral up to sample k, times c_CurveSamples - 1), so the integral costs
		// two reads instead of a loop over the samples (ParticleMath::IntegrateCurveRow).
		bool BakeIntegratedValue(const ParticleValue& value, float scale, ParticleGPU::GPUValue& outValue, std::string* outError);

		const std::vector<float>& GetCurveRows() const { return m_Curves; }         // CurveRowCount * c_CurveSamples
		const std::vector<glm::vec4>& GetGradientRows() const { return m_Gradients; } // GradientRowCount * c_CurveSamples
		uint32_t GetCurveRowCount() const;
		uint32_t GetGradientRowCount() const;

	private:
		std::optional<uint32_t> AddCurveRow(const FloatCurve& curve, float scale, std::string* outError);
		std::optional<uint32_t> AddIntegratedCurveRow(const FloatCurve& curve, float scale, std::string* outError);
		bool BakeValueRows(const ParticleValue& value, float scale, bool integrated, ParticleGPU::GPUValue& outValue, std::string* outError);
		std::optional<uint32_t> AddGradientRow(const std::function<glm::vec4(float)>& evaluate, std::string* outError);
		bool ResolveParameter(const std::string& name, bool color, uint32_t& outSlot, std::string* outError);

	private:
		ParameterResolver m_Resolver;
		std::vector<float> m_Curves;
		std::vector<glm::vec4> m_Gradients;
	};

}
