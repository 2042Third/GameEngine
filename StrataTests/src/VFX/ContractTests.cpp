// The VFX contract: the GPU layouts, values and their bake, the module registry, the ParticleSystem asset (format,
// references, capacities) and the CPU bookkeeping of a scene's effects (ParticleWorld) step by step.

#include "Asset/AssetTestUtils.h"
#include "Strata/Asset/AssetDependencies.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Reflection/ComponentRegistry.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/VFX/EffectsSystem.h"
#include "Strata/VFX/ParticleModules.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleSystemAsset.h"
#include "Strata/VFX/ParticleValues.h"
#include "Strata/VFX/ParticleWorld.h"
#include "Strata/VFX/VFXComponents.h"
#include "TestHelpers.h"
#include "VFX/ParticleFixtures.h"

#include <doctest/doctest.h>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <set>
#include <span>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr float c_Step = 1.0f / 60.0f;
	const AssetHandle c_Effect = UUID(0xEFFEC7000001ull);

	// Steps a world over one asset `steps` times from step `first`, returning the spawns of GPU emitter `emitter` per step.
	std::vector<uint32_t> StepAndCount(ParticleWorld& world, const Ref<const ParticleSystemAsset>& asset, uint32_t steps, uint64_t& next, uint32_t emitter = 0)
	{
		std::vector<uint32_t> counts;
		for (uint32_t step = 0; step < steps; step++)
		{
			world.Step(++next, c_Step, ResolveOnly(c_Effect, asset));
			counts.push_back(CountSpawns(*world.FindStep(next), emitter));
		}
		return counts;
	}

	uint32_t Sum(const std::vector<uint32_t>& counts)
	{
		uint32_t total = 0;
		for (uint32_t count : counts)
			total += count;
		return total;
	}

	ParticleInstanceSettings Settings()
	{
		ParticleInstanceSettings settings;
		settings.Effect = c_Effect;
		settings.Entity = UUID(0x1234);
		return settings;
	}

}

TEST_SUITE("VFX.Contract")
{
	TEST_CASE("The GPU layouts keep their sizes and offsets")
	{
		using namespace ParticleGPU;
		// The particle record: 80 bytes, fields where the shaders' mirror reads them.
		CHECK(offsetof(GPUParticle, Position) == 0);
		CHECK(offsetof(GPUParticle, Age) == 12);
		CHECK(offsetof(GPUParticle, PreviousPosition) == 16);
		CHECK(offsetof(GPUParticle, Lifetime) == 28);
		CHECK(offsetof(GPUParticle, Velocity) == 32);
		CHECK(offsetof(GPUParticle, SpawnIndex) == 44);
		CHECK(offsetof(GPUParticle, Size) == 48);
		CHECK(offsetof(GPUParticle, ColorRG) == 56);
		CHECK(offsetof(GPUParticle, Emitter) == 64);
		CHECK(offsetof(GPUParticle, RibbonDistance) == 76);
		CHECK(offsetof(GPUSpawnRecord, Start) == 32);
		CHECK(offsetof(GPUSpawnRecord, End) == 80);
		CHECK(offsetof(GPUInstance, Rotation) == 16);
		CHECK(offsetof(GPUInstance, Tint) == 48);
		CHECK(offsetof(GPUInstance, OriginShift) == 80);
		CHECK(offsetof(GPUInstance, Velocity) == 96);
		CHECK(offsetof(GPUEmitterParams, Simulation) == 16);
		CHECK(offsetof(GPUEmitterParams, Shape) == 32);
		CHECK(offsetof(GPUEmitterParams, Initial) == 112);
		CHECK(offsetof(GPUEmitterParams, Renderer) == sizeof(GPUEmitterParams) - sizeof(GPURenderer));
		CHECK(offsetof(GPUInitial, Color) == 128);
		CHECK(offsetof(GPUCollision, Planes) == 48);
		// Every structured buffer element is a multiple of 16 bytes.
		for (size_t size : { sizeof(GPUParticle), sizeof(GPUEmitter), sizeof(GPUEmitterParams), sizeof(GPUInstance), sizeof(GPUInstanceStep), sizeof(GPUSpawnRecord),
				 sizeof(GPUStep), sizeof(GPUCollisionPrimitive) })
			CHECK(size % 16 == 0);
		CHECK(offsetof(GPUInstanceStep, FirstPrimitive) == 12);
		CHECK(offsetof(GPUInstanceStep, PrimitiveCount) == 16);
	}

	TEST_CASE("Particle random numbers are stateless, in [0, 1) and differ by seed, spawn and stream")
	{
		using namespace ParticleGPU;
		CHECK(ParticleHash(1, 2, 3) == ParticleHash(1, 2, 3));
		CHECK(ParticleHash(1, 2, 3) != ParticleHash(2, 2, 3));
		CHECK(ParticleHash(1, 2, 3) != ParticleHash(1, 3, 3));
		CHECK(ParticleHash(1, 2, 3) != ParticleHash(1, 2, 4));
		double sum = 0.0;
		std::set<uint32_t> distinct;
		for (uint32_t spawn = 0; spawn < 10000; spawn++)
		{
			const float value = ParticleRandom(42, spawn, RandomStream::Lifetime);
			REQUIRE(value >= 0.0f);
			REQUIRE(value < 1.0f);
			sum += value;
			distinct.insert(ParticleHash(42, spawn, 0));
		}
		CHECK(sum / 10000.0 == doctest::Approx(0.5).epsilon(0.02));
		CHECK(distinct.size() == 10000);
	}

	TEST_CASE("Curve rows are sampled linearly between their samples, ends held")
	{
		std::vector<float> row(ParticleGPU::c_CurveSamples);
		for (uint32_t index = 0; index < row.size(); index++)
			row[index] = static_cast<float>(index);
		CHECK(ParticleGPU::SampleCurveRow(row.data(), 0.0f) == 0.0f);
		CHECK(ParticleGPU::SampleCurveRow(row.data(), 1.0f) == 127.0f);
		CHECK(ParticleGPU::SampleCurveRow(row.data(), -3.0f) == 0.0f);
		CHECK(ParticleGPU::SampleCurveRow(row.data(), 7.0f) == 127.0f);
		CHECK(ParticleGPU::SampleCurveRow(row.data(), 0.5f) == doctest::Approx(63.5f));
	}

	TEST_CASE("Values bake into their GPU form and evaluate as authored")
	{
		ParticleTableBuilder tables([](std::string_view name, bool color, std::string* outError) -> std::optional<uint32_t>
		{
			if (name == "Intensity" && !color)
				return 2u;
			if (outError)
				*outError = "no such parameter";
			return std::nullopt;
		});
		ParticleGPU::GPUValue value;
		REQUIRE(tables.BakeValue(ParticleValue::Constant(3.0f), 2.0f, value, nullptr));
		CHECK(ParticleGPU::EvaluateValue(value, 0.3f, 0.7f, nullptr, nullptr) == 6.0f);
		REQUIRE(tables.BakeValue(ParticleValue::Range(1.0f, 3.0f), 1.0f, value, nullptr));
		CHECK(ParticleGPU::EvaluateValue(value, 0.0f, 0.25f, nullptr, nullptr) == doctest::Approx(1.5f));

		// A curve's row is FloatCurve's evaluation at the samples (the Esoterica port), times the scale.
		const FloatCurve curve({ { 0.0f, 0.0f, 0.0f, 2.0f }, { 0.5f, 1.0f, 0.0f, 0.0f }, { 1.0f, 0.25f, -1.0f, -1.0f } });
		REQUIRE(tables.BakeValue(ParticleValue::FromCurve(curve), 2.0f, value, nullptr));
		CHECK(tables.GetCurveRowCount() == 1);
		for (uint32_t sample = 0; sample < ParticleGPU::c_CurveSamples; sample++)
		{
			const float parameter = static_cast<float>(sample) / static_cast<float>(ParticleGPU::c_CurveSamples - 1);
			CHECK(tables.GetCurveRows()[sample] == doctest::Approx(curve.Evaluate(parameter) * 2.0f));
		}
		CHECK(ParticleGPU::EvaluateValue(value, 0.5f, 0.0f, tables.GetCurveRows().data(), nullptr) == doctest::Approx(2.0f).epsilon(0.01));

		// Curve ranges take two rows; parameters multiply by their slot's x.
		ParticleValue range;
		range.Mode = ParticleValueMode::CurveRange;
		range.Curve = FloatCurve::Constant(1.0f);
		range.CurveMax = FloatCurve::Constant(3.0f);
		range.Parameter = "Intensity";
		REQUIRE(tables.BakeValue(range, 1.0f, value, nullptr));
		CHECK(tables.GetCurveRowCount() == 3);
		CHECK(((value.Mode >> 8) & 0xFFu) == 2u);
		const glm::vec4 parameters[ParticleGPU::c_MaxParameters] = { glm::vec4(1.0f), glm::vec4(1.0f), glm::vec4(10.0f) };
		CHECK(ParticleGPU::EvaluateValue(value, 0.2f, 0.5f, tables.GetCurveRows().data(), parameters) == doctest::Approx(20.0f));

		// A parameter that does not resolve is refused with the resolver's reason.
		ParticleValue unknown = ParticleValue::Constant(1.0f);
		unknown.Parameter = "Missing";
		std::string error;
		CHECK_FALSE(tables.BakeValue(unknown, 1.0f, value, &error));
		CHECK(error == "no such parameter");
	}

	TEST_CASE("Colors bake: gradients and temperatures become gradient rows")
	{
		ParticleTableBuilder tables(nullptr);
		ParticleGPU::GPUColorValue color;
		REQUIRE(tables.BakeColor(ParticleColorValue::Constant(glm::vec4(0.5f)), color, nullptr));
		CHECK(color.Mode == static_cast<uint32_t>(ParticleGPU::ColorMode::Constant));
		CHECK(color.Table == ParticleGPU::c_NoRow);

		ParticleColorValue gradient;
		gradient.Mode = ParticleColorMode::Gradient;
		gradient.Gradient = ColorGradient({ { 0.0f, glm::vec3(1.0f, 0.0f, 0.0f) }, { 1.0f, glm::vec3(0.0f, 0.0f, 1.0f) } }, { { 0.0f, 1.0f }, { 1.0f, 0.0f } });
		REQUIRE(tables.BakeColor(gradient, color, nullptr));
		CHECK(color.Table == 0);
		CHECK(tables.GetGradientRows().front() == glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
		CHECK(tables.GetGradientRows()[ParticleGPU::c_CurveSamples - 1] == glm::vec4(0.0f, 0.0f, 1.0f, 0.0f));

		// A constant temperature is a constant color; a range a random gradient from its low end to its high end.
		ParticleColorValue temperature;
		temperature.Mode = ParticleColorMode::Temperature;
		temperature.Temperature = ParticleValue::Constant(1500.0f);
		REQUIRE(tables.BakeColor(temperature, color, nullptr));
		CHECK(color.Mode == static_cast<uint32_t>(ParticleGPU::ColorMode::Constant));
		CHECK(glm::vec3(color.Color) == glm::vec3(BlackbodyColor(1500.0f)));
		temperature.Temperature = ParticleValue::Range(1200.0f, 6500.0f);
		REQUIRE(tables.BakeColor(temperature, color, nullptr));
		CHECK(color.Mode == static_cast<uint32_t>(ParticleGPU::ColorMode::RandomFromGradient));
		CHECK(glm::vec3(tables.GetGradientRows()[size_t(color.Table) * ParticleGPU::c_CurveSamples]) == glm::vec3(BlackbodyColor(1200.0f)));
		// Color parameters need a resolver.
		temperature.Parameter = "Glow";
		std::string error;
		CHECK_FALSE(tables.BakeColor(temperature, color, &error));
		CHECK(error.find("Glow") != std::string::npos);
	}

	TEST_CASE("Blackbody colors follow Planck's law: luminance 1, white near 6500 K, redder when cooler")
	{
		for (float kelvin : { 800.0f, 1200.0f, 1900.0f, 3000.0f, 6500.0f, 12000.0f })
		{
			CAPTURE(kelvin);
			const glm::vec3 color = BlackbodyColor(kelvin);
			CHECK(0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b == doctest::Approx(1.0f).epsilon(1.0e-4));
			CHECK(color.r >= 0.0f);
			CHECK(color.b >= 0.0f);
		}
		const glm::vec3 white = BlackbodyColor(6500.0f);
		CHECK(white.r == doctest::Approx(1.0f).epsilon(0.08));
		CHECK(white.g == doctest::Approx(1.0f).epsilon(0.08));
		CHECK(white.b == doctest::Approx(1.0f).epsilon(0.12));
		const glm::vec3 flame = BlackbodyColor(1500.0f);
		CHECK(flame.r > flame.g);
		CHECK(flame.g > flame.b);
		// Blue over red grows with the temperature; temperatures beyond the table are clamped to it.
		float previous = 0.0f;
		for (float kelvin = 1000.0f; kelvin <= 12000.0f; kelvin += 500.0f)
		{
			const glm::vec3 color = BlackbodyColor(kelvin);
			const float ratio = color.b / color.r;
			CHECK(ratio >= previous);
			previous = ratio;
		}
		CHECK(BlackbodyColor(100.0f) == BlackbodyColor(c_MinTemperature));
		CHECK(BlackbodyColor(1.0e6f) == BlackbodyColor(c_MaxTemperature));
		CHECK(BlackbodyColor(std::nanf("")) == BlackbodyColor(c_MinTemperature));
	}

	TEST_CASE("Values and colors round-trip through their JSON forms")
	{
		const char* values[] = { "2.5", R"({"Constant": 3, "Parameter": "Intensity"})", R"({"Range": [1, 2]})", R"({"Curve": [[0, 1], [1, 0]]})",
			R"({"Curve": [[0, 1, 0, 0], [1, 0, -1, -1, "Locked"]]})", R"({"CurveRange": [[[0, 0], [1, 1]], [[0, 1], [1, 2]]]})" };
		for (const char* text : values)
		{
			CAPTURE(text);
			std::string error;
			const std::optional<ParticleValue> value = ParticleValueJson::ValueFromJson(nlohmann::json::parse(text), 0.0f, 0.0f, &error);
			REQUIRE_MESSAGE(value, error);
			const std::optional<ParticleValue> again = ParticleValueJson::ValueFromJson(ParticleValueJson::ValueToJson(*value), 0.0f, 0.0f, &error);
			REQUIRE(again);
			CHECK(*again == *value);
		}
		const char* colors[] = { "[1, 0.5, 0.25, 1]", "[1, 0.5, 0.25]", R"({"Color": [2, 1, 1, 0.5], "Parameter": "Glow"})",
			R"({"Gradient": {"Colors": [[0, 1, 0, 0], [1, 0, 0, 1]], "Alphas": [[0, 1], [1, 0]]}})", R"({"RandomFromGradient": {"Colors": [[0, 1, 1, 1]]}})",
			R"({"Temperature": {"Curve": [[0, 1900], [1, 1200]]}, "Color": [1, 1, 1, 0.5]})", R"({"Temperature": 2000})" };
		for (const char* text : colors)
		{
			CAPTURE(text);
			std::string error;
			const std::optional<ParticleColorValue> value = ParticleValueJson::ColorFromJson(nlohmann::json::parse(text), &error);
			REQUIRE_MESSAGE(value, error);
			const std::optional<ParticleColorValue> again = ParticleValueJson::ColorFromJson(ParticleValueJson::ColorToJson(*value), &error);
			REQUIRE(again);
			CHECK(*again == *value);
		}
		// Clamped to the field's range; points without tangents make straight segments.
		const std::optional<ParticleValue> clamped = ParticleValueJson::ValueFromJson(nlohmann::json::parse(R"({"Range": [-5, 50]})"), 0.0f, 10.0f, nullptr);
		REQUIRE(clamped);
		CHECK(clamped->Min == 0.0f);
		CHECK(clamped->Max == 10.0f);
		const std::optional<ParticleValue> straight = ParticleValueJson::ValueFromJson(nlohmann::json::parse(R"({"Curve": [[0, 0], [1, 2]]})"), 0.0f, 0.0f, nullptr);
		REQUIRE(straight);
		CHECK(straight->Curve.Evaluate(0.25f) == doctest::Approx(0.5f));
	}

	TEST_CASE("Malformed values and colors are refused with the reason")
	{
		const char* values[] = { "\"text\"", "{}", R"({"Constant": 1, "Range": [1, 2]})", R"({"Range": [1]})", R"({"Curve": []})", R"({"Curve": [[0]]})",
			R"({"Curve": [[0, 1], [1, 2, 3, 4]]})", R"({"Curve": [[0, 1, 0, 0, "Free"]]})", R"({"CurveRange": [[[0, 1]]]})", R"({"Constant": 1, "Parameter": ""})",
			R"({"Spline": 1})", "1e999" };
		for (const char* text : values)
		{
			CAPTURE(text);
			const nlohmann::json json = nlohmann::json::parse(text, nullptr, false);
			std::string error;
			CHECK_FALSE(ParticleValueJson::ValueFromJson(json, 0.0f, 0.0f, &error));
			CHECK_FALSE(error.empty());
		}
		const char* colors[] = { "[1, 2]", "[1, 2, 3, 4, 5]", R"({"Gradient": {"Colors": [[0, 1, 1]]}})", R"({"Gradient": {"Stops": []}})",
			R"({"Gradient": {}, "Temperature": 1000})", R"({"Temperature": {"CurveRange": [[[0, 1000]], [[0, 2000]]]}})", R"({"Hue": 1})", "true" };
		for (const char* text : colors)
		{
			CAPTURE(text);
			std::string error;
			CHECK_FALSE(ParticleValueJson::ColorFromJson(nlohmann::json::parse(text), &error));
			CHECK_FALSE(error.empty());
		}
		// Too many curve points.
		nlohmann::json points = nlohmann::json::array();
		for (uint32_t point = 0; point <= FloatCurve::c_MaxPoints; point++)
			points.push_back({ point, 0 });
		CHECK_FALSE(ParticleValueJson::CurveFromJson(points, 0.0f, 0.0f, nullptr));
	}
}

TEST_SUITE("VFX.Modules")
{
	TEST_CASE("The built-in modules register in emitter order with sections first and last")
	{
		const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry();
		CHECK(registry.IsFrozen());
		std::vector<std::string> types;
		for (const ParticleModuleDescriptor* descriptor : registry.GetAll())
			types.push_back(descriptor->Type);
		CHECK(types == std::vector<std::string> { "Simulation", "Spawn", "Shape", "Initial", "Velocity", "Forces", "Noise", "Collision", "ColorOverLife",
			"SizeOverLife", "RotationOverLife", "Flipbook", "SubEmitters", "Light", "Renderer" });
		CHECK(registry.Find("Simulation")->Section);
		CHECK(registry.Find("Renderer")->Section);
		CHECK_FALSE(registry.Find("Spawn")->Section);
		CHECK(registry.Find("Teleport") == nullptr);
		for (const ParticleModuleDescriptor* descriptor : registry.GetAll())
		{
			CAPTURE(descriptor->Type);
			CHECK_FALSE(descriptor->Description.empty());
			CHECK_FALSE(descriptor->DisplayName.empty());
			for (const ParticleFieldDescriptor& field : descriptor->Fields)
			{
				CAPTURE(field.Name);
				CHECK_FALSE(field.Description.empty());
			}
			// Every module's schema describes each field, and the defaults bake.
			const nlohmann::json schema = registry.GetModuleSchema(*descriptor);
			CHECK(schema["properties"].size() == descriptor->Fields.size() + (descriptor->Section ? 0 : 2));
			const std::optional<ParticleModuleData> module = registry.MakeDefault(descriptor->Type);
			REQUIRE(module);
			ParticleTableBuilder tables(nullptr);
			const ParticleModuleBakeContext context { tables, [](std::string_view) -> std::optional<uint32_t> { return 0u; } };
			ParticleGPU::GPUEmitterParams params;
			std::string error;
			CHECK_MESSAGE(descriptor->Bake(context, module->Fields, params, &error), error);
			CHECK((params.ModuleFlags & descriptor->GPUFlag) == descriptor->GPUFlag);
		}
	}

	TEST_CASE("Registrations are validated and refused once frozen")
	{
		ParticleModuleRegistry registry;
		auto bake = [](const ParticleModuleBakeContext&, std::span<const ParticleFieldValue>, ParticleGPU::GPUEmitterParams&, std::string*) { return true; };
		ParticleModuleDescriptor descriptor;
		descriptor.Type = "Wind";
		descriptor.Bake = bake;
		ParticleFieldDescriptor field;
		field.Name = "Strength";
		field.Type = ParticleFieldType::Float;
		field.Default = 1.0f;
		descriptor.Fields.push_back(field);
		std::string error;
		CHECK(registry.Register(descriptor, &error));
		CHECK_FALSE(registry.Register(descriptor, &error));
		CHECK(error.find("taken") != std::string::npos);

		ParticleModuleDescriptor bad = descriptor;
		bad.Type = "lowercase";
		CHECK_FALSE(registry.Register(bad, &error));
		bad.Type = "NoBake";
		bad.Bake = nullptr;
		CHECK_FALSE(registry.Register(bad, &error));
		bad = descriptor;
		bad.Type = "WrongDefault";
		bad.Fields[0].Default = int64_t(1);
		CHECK_FALSE(registry.Register(bad, &error));
		bad = descriptor;
		bad.Type = "Twice";
		bad.Fields.push_back(field);
		CHECK_FALSE(registry.Register(bad, &error));
		bad = descriptor;
		bad.Type = "EmptyEnum";
		bad.Fields[0].Type = ParticleFieldType::Enum;
		bad.Fields[0].Default = std::string("A");
		CHECK_FALSE(registry.Register(bad, &error));
		bad = descriptor;
		bad.Type = "NestedList";
		ParticleFieldDescriptor inner;
		inner.Name = "Inner";
		inner.Type = ParticleFieldType::List;
		inner.Default = std::vector<ParticleListItem>();
		inner.MaxItems = 1;
		inner.Items = { field };
		ParticleFieldDescriptor outer = inner;
		outer.Name = "Outer";
		outer.Items = { inner };
		bad.Fields = { outer };
		CHECK_FALSE(registry.Register(bad, &error));
		bad.Type = "Reserved";
		bad.Fields = { field };
		bad.Fields[0].Name = "Type";
		CHECK_FALSE(registry.Register(bad, &error));

		registry.Freeze();
		descriptor.Type = "Later";
		CHECK_FALSE(registry.Register(descriptor, &error));
		CHECK(error.find("frozen") != std::string::npos);
		CHECK(registry.GetAll().size() == 1);
	}

	TEST_CASE("Module objects read their fields, clamp them, default the rest and warn about unknown ones")
	{
		const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry();
		std::vector<std::string> warnings;
		std::string error;
		const nlohmann::json object = nlohmann::json::parse(R"({"Type": "Shape", "Enabled": false, "Shape": "Sphere", "Radius": -3, "Angle": 120, "Wobble": 1})");
		const std::optional<ParticleModuleData> module = registry.ModuleFromJson(object, {}, &warnings, &error);
		REQUIRE_MESSAGE(module, error);
		const ParticleModuleDescriptor& shape = *registry.Find("Shape");
		CHECK_FALSE(module->Enabled);
		CHECK(ParticleFields::GetText(module->Fields, shape, "Shape") == "Sphere");
		CHECK(ParticleFields::GetFloat(module->Fields, shape, "Radius") == 0.0f);
		CHECK(ParticleFields::GetFloat(module->Fields, shape, "Angle") == 90.0f);
		CHECK(ParticleFields::GetFloat(module->Fields, shape, "Arc") == 360.0f);
		REQUIRE(warnings.size() == 1);
		CHECK(warnings[0].find("Wobble") != std::string::npos);
		// Without warnings (commands) unknown fields are refused.
		CHECK_FALSE(registry.ModuleFromJson(object, {}, nullptr, &error));
		CHECK(error.find("Wobble") != std::string::npos);
		// Round trip.
		const std::optional<ParticleModuleData> again = registry.ModuleFromJson(registry.ModuleToJson(*module), {}, nullptr, &error);
		REQUIRE(again);
		CHECK(*again == *module);

		for (const char* text : { R"({"Shape": "Cone"})", R"({"Type": "Simulation"})", R"({"Type": "Shape", "Shape": "Torus"})", R"({"Type": "Shape", "Radius": "big"})",
			R"({"Type": "Shape", "Position": [1, 2]})", R"({"Type": "Shape", "Enabled": 1})", R"({"Type": "Flipbook", "Columns": 1.5})",
			R"({"Type": "SubEmitters", "Entries": [1]})", R"({"Type": "SubEmitters", "Entries": [{}, {}, {}, {}, {}]})", "[]" })
		{
			CAPTURE(text);
			CHECK_FALSE(registry.ModuleFromJson(nlohmann::json::parse(text), {}, &warnings, &error));
		}
		// Sections are read by their key, without a type.
		const std::optional<ParticleModuleData> simulation = registry.ModuleFromJson(nlohmann::json::parse(R"({"Duration": 3})"), "Simulation", &warnings, &error);
		REQUIRE(simulation);
		CHECK(ParticleFields::GetFloat(simulation->Fields, *registry.Find("Simulation"), "Duration") == 3.0f);
		CHECK_FALSE(registry.ModuleFromJson(nlohmann::json::object(), "Spawn", &warnings, &error));
	}
}

TEST_SUITE("VFX.Asset")
{
	TEST_CASE("An effect using every module and value kind loads, bakes and round-trips")
	{
		std::vector<std::string> warnings;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeEveryModuleContent(), &warnings);
		for (const std::string& warning : warnings)
			FAIL_CHECK("Warning: ", warning);
		const ParticleSystemData& data = asset->GetData();
		CHECK(data.Seed == 77);
		CHECK(data.Parameters.size() == 3);
		REQUIRE(data.Emitters.size() == 4);
		CHECK(asset->GetType() == AssetType::ParticleSystem);

		// Every registered module type is used by some emitter.
		std::set<std::string> used;
		for (const ParticleEmitterData& emitter : data.Emitters)
		{
			for (const ParticleModuleData& module : emitter.Modules)
				used.insert(module.Type);
		}
		for (const ParticleModuleDescriptor* descriptor : ParticleModuleRegistry::GetProcessRegistry().GetAll())
		{
			if (!descriptor->Section)
				CHECK_MESSAGE(used.contains(descriptor->Type), descriptor->Type);
		}

		// The bake: module flags, sub-emitter children, degrees as radians, rows.
		using namespace ParticleGPU;
		const std::vector<GPUEmitterParams>& params = asset->GetEmitterParams();
		REQUIRE(params.size() == 4);
		CHECK((params[0].ModuleFlags & c_ModuleSubEmitters) != 0);
		CHECK((params[0].ModuleFlags & c_ModuleCollision) == 0);
		CHECK((params[1].ModuleFlags & c_ModuleCollision) != 0);
		CHECK(params[0].SubEmitters.Count == 2);
		CHECK(params[0].SubEmitters.Entries[0].Emitter == 1);
		CHECK(params[0].SubEmitters.Entries[0].Trigger == static_cast<uint32_t>(SubEmitterTrigger::Death));
		CHECK(params[0].SubEmitters.Entries[1].Emitter == 2);
		CHECK((params[1].Simulation.Flags & c_SimulationChild) != 0);
		CHECK((params[0].Simulation.Flags & c_SimulationChild) == 0);
		CHECK((params[0].Simulation.Flags & c_SimulationPrewarm) != 0);
		CHECK(params[0].Shape.Angle == doctest::Approx(10.0f * 3.14159265f / 180.0f));
		CHECK(params[0].Initial.Rotation.B == doctest::Approx(2.0f * 3.14159265f));
		CHECK(params[1].Collision.PlaneCount == 1);
		CHECK(params[1].Collision.PlaneWorldMask == 1);
		CHECK(params[1].Collision.LayerMask == 3);
		CHECK(params[2].Renderer.Lighting == static_cast<uint32_t>(LightingMode::Lit));
		CHECK((params[2].Renderer.Flags & c_RendererNormalMap) != 0);
		CHECK(params[0].Renderer.Emission == 15000.0f);
		CHECK(asset->GetCurveRowCount() >= 6);
		CHECK(asset->GetGradientRowCount() >= 4);
		CHECK(asset->GetEmitterSpawns()[1].Child);
		CHECK_FALSE(asset->GetEmitterSpawns()[3].Enabled);
		CHECK(asset->GetEmitterSpawns()[0].Texture == UUID(c_FlipbookTexture));
		// The Light module is the CPU's: the flames' light, and none for the others.
		const std::vector<ParticleEmitterLight>& lights = asset->GetEmitterLights();
		REQUIRE(lights.size() == 4);
		CHECK(lights[0].Enabled);
		CHECK(lights[0].Color == glm::vec3(1.0f, 0.6f, 0.3f));
		CHECK(static_cast<ValueMode>(lights[0].Intensity.Mode & 0xFFu) == ValueMode::Range);
		CHECK(lights[0].Intensity.A == 400.0f);
		CHECK(lights[0].Intensity.B == 600.0f);
		CHECK(lights[0].Range == 8.0f);
		CHECK(lights[0].Offset == glm::vec3(0.0f, 1.0f, 0.0f));
		CHECK(lights[0].Flicker == 0.25f);
		CHECK(lights[0].FlickerRate == 5.0f);
		CHECK(lights[0].FadeIn == 0.5f);
		CHECK(lights[0].FadeOut == 1.0f);
		CHECK(lights[0].CastShadows);
		CHECK(lights[0].ShadowFilterRadius == 2.0f);
		CHECK(lights[0].ShadowNormalBias == 1.5f); // Its default
		CHECK_FALSE(lights[1].Enabled);
		CHECK_FALSE(lights[2].Enabled);
		CHECK_FALSE(lights[3].Enabled);

		// Serialize, load again: the same data and the same bake.
		std::string error;
		const Ref<ParticleSystemAsset> again = ParticleSystemAsset::FromJson(asset->Serialize(), ParticleModuleRegistry::GetProcessRegistry(), &error);
		REQUIRE_MESSAGE(again, error);
		CHECK(again->GetData() == data);
		CHECK(again->GetCurveRows() == asset->GetCurveRows());
		CHECK(again->GetGradientRows() == asset->GetGradientRows());
		CHECK(std::memcmp(again->GetEmitterParams().data(), params.data(), params.size() * sizeof(GPUEmitterParams)) == 0);
		CHECK(again->GetBakeID() != asset->GetBakeID());
	}

	TEST_CASE("Unknown members, fields and module types warn, and the rest loads")
	{
		nlohmann::json content = MakeSimpleContent(10.0f, 1.0f);
		content["Weather"] = "Rain";
		content["Emitters"][0]["Glow"] = true;
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Lightning" }, { "Bolts", 3 } });
		content["Emitters"][0]["Modules"][0]["Jitter"] = 1;
		content["Emitters"][0]["Renderer"]["Holographic"] = true;
		std::vector<std::string> warnings;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content, &warnings);
		CHECK(warnings.size() == 5);
		CHECK(asset->GetWarnings() == warnings);
		CHECK(asset->GetData().Emitters[0].Modules.size() == 2);
		// Commands read strictly.
		std::string error;
		CHECK_FALSE(ParticleSystemAsset::DataFromJson(content, ParticleModuleRegistry::GetProcessRegistry(), nullptr, &error));
		CHECK(error.find("has no member") != std::string::npos);
	}

	TEST_CASE("Invalid effects are refused with the reason")
	{
		const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry();
		auto refused = [&registry](const nlohmann::json& content, std::string_view expected)
		{
			std::string error;
			CHECK_FALSE(ParticleSystemAsset::FromJson(MakeDocument(content), registry, &error));
			INFO("Error: ", error);
			CHECK(error.find(expected) != std::string::npos);
		};
		nlohmann::json content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"].push_back(content["Emitters"][0]);
		refused(content, "taken");

		content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back(content["Emitters"][0]["Modules"][0]);
		refused(content, "twice");

		content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Name"] = "";
		refused(content, "empty");

		content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Modules"][0]["Rate"] = { { "Constant", 10 }, { "Parameter", "Missing" } };
		refused(content, "Missing");

		content = MakeSimpleContent(10.0f, 1.0f);
		content["Parameters"] = nlohmann::json::array({ { { "Name", "Tint" }, { "Type", "Color" } } });
		content["Emitters"][0]["Modules"][0]["Rate"] = { { "Constant", 10 }, { "Parameter", "Tint" } };
		refused(content, "Float parameters");

		content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "SubEmitters" }, { "Entries", { { { "Emitter", "Main" } } } } });
		refused(content, "itself");

		content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "SubEmitters" }, { "Entries", { { { "Emitter", "Nowhere" } } } } });
		refused(content, "Nowhere");

		// A cycle through two emitters.
		content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"].push_back(content["Emitters"][0]);
		content["Emitters"][1]["Name"] = "Other";
		content["Emitters"][0]["Modules"].push_back({ { "Type", "SubEmitters" }, { "Entries", { { { "Emitter", "Other" } } } } });
		content["Emitters"][1]["Modules"].push_back({ { "Type", "SubEmitters" }, { "Entries", { { { "Emitter", "Main" } } } } });
		refused(content, "cycle");

		content = MakeSimpleContent(10.0f, 1.0f);
		for (int index = 1; index < 17; index++)
		{
			nlohmann::json emitter = content["Emitters"][0];
			emitter["Name"] = "E" + std::to_string(index);
			content["Emitters"].push_back(emitter);
		}
		refused(content, "at most 16");

		content = MakeSimpleContent(10.0f, 1.0f);
		content["Emitters"][0]["Capacity"] = 1 << 21;
		refused(content, "Capacity");
		content = MakeSimpleContent(10.0f, 1.0f);
		content["Seed"] = -1;
		refused(content, "Seed");
		content = MakeSimpleContent(10.0f, 1.0f);
		content["Bounds"] = { { "Center", { 0, 0 } } };
		refused(content, "Bounds");
		refused(nlohmann::json::array(), "object");

		std::string error;
		CHECK_FALSE(ParticleSystemAsset::FromJson({ { "Strata", { { "Format", "ParticleSystem" }, { "Version", 2 } } }, { "ParticleSystem", nlohmann::json::object() } },
			registry, &error));
		CHECK(error.find("version 2") != std::string::npos);
		CHECK_FALSE(ParticleSystemAsset::FromJson({ { "Strata", { { "Format", "Material" }, { "Version", 1 } } } }, registry, &error));
	}

	TEST_CASE("Capacities are derived from rates, lifetimes and bursts, and overrides below them warn")
	{
		// 40 a second for at most a second: 40 alive, rounded up to the pool's alignment.
		Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(40.0f, 1.0f));
		CHECK(asset->GetEmitterSpawns()[0].DerivedCapacity == 64);
		CHECK(asset->GetEmitterSpawns()[0].Capacity == 64);
		CHECK(asset->GetTotalCapacity() == 64);
		CHECK(asset->GetMaxLifetime() == doctest::Approx(1.0f));

		// 100 a second for two seconds and a burst of 30 every half second (five fires alive at once: one at each end of the
		// two seconds): 200 + 150 = 350, rounded to 384.
		nlohmann::json content = MakeSimpleContent(100.0f, 2.0f, true, 4.0f);
		content["Emitters"][0]["Modules"][0]["Bursts"] = { { { "Time", 0 }, { "Count", 30 }, { "Cycles", 0 }, { "Interval", 0.5 } } };
		asset = CreateEffect(content);
		CHECK(asset->GetEmitterSpawns()[0].DerivedCapacity == 384);

		std::vector<std::string> warnings;
		content = MakeSimpleContent(100.0f, 2.0f);
		content["Emitters"][0]["Capacity"] = 100;
		asset = CreateEffect(content, &warnings);
		CHECK(asset->GetEmitterSpawns()[0].Capacity == 128);
		REQUIRE(warnings.size() == 1);
		CHECK(warnings[0].find("capacity 100") != std::string::npos);

		// Children take their parents' rates times their counts.
		content = MakeSimpleContent(50.0f, 1.0f);
		nlohmann::json child = MakeSimpleContent(0.0f, 2.0f)["Emitters"][0];
		child["Name"] = "Child";
		content["Emitters"].push_back(child);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "SubEmitters" }, { "Entries", { { { "Emitter", "Child" }, { "Count", 3 } } } } });
		asset = CreateEffect(content);
		CHECK(asset->GetEmitterSpawns()[1].Child);
		CHECK(asset->GetEmitterSpawns()[1].DerivedCapacity == 320); // 150 a second for 2 seconds
		// The effect lives the parent's lifetime and its children's after its last spawn.
		CHECK(asset->GetMaxLifetime() == doctest::Approx(3.0f));
	}

	TEST_CASE("References are the emitters' textures, scanned as a document type")
	{
		const nlohmann::json document = MakeDocument(MakeEveryModuleContent());
		std::vector<AssetHandle> references;
		std::string error;
		REQUIRE(ParticleSystemAsset::CollectReferences(document, references, &error));
		CHECK(std::count(references.begin(), references.end(), UUID(c_FlipbookTexture)) == 2);
		CHECK(std::count(references.begin(), references.end(), UUID(c_NormalTexture)) == 1);
		references.clear();
		REQUIRE(AssetDependencies::ScanDocument(AssetType::ParticleSystem, document, references, &error));
		CHECK(references == std::vector<AssetHandle> { UUID(c_FlipbookTexture), UUID(c_NormalTexture) });
		CHECK_FALSE(AssetDependencies::ScanDocument(AssetType::ParticleSystem, nlohmann::json::object(), references, &error));
	}

	TEST_CASE("The loader is registered and reads stored documents")
	{
		FakeAssetManager manager;
		manager.AddStored(0xEFF1, AssetType::ParticleSystem, ToBytes(MakeDocument(MakeEveryModuleContent())), "Effects/Fire.stparticles");
		const Ref<Asset> loaded = manager.LoadAssetSync(UUID(0xEFF1));
		REQUIRE(loaded);
		CHECK(loaded->GetType() == AssetType::ParticleSystem);
		CHECK(std::static_pointer_cast<ParticleSystemAsset>(loaded)->GetData().Emitters.size() == 4);
		CHECK(loaded->GetMemoryUsage().Cpu > sizeof(ParticleSystemAsset));
	}
}

TEST_SUITE("VFX.Asset.Sweep")
{
	TEST_CASE("Truncated and corrupted documents are refused or load as valid effects that run")
	{
		const std::vector<uint8_t> bytes = ToBytes(MakeDocument(MakeEveryModuleContent()));
		// What loads is a valid effect: it reads back the same, its tables are finite, its capacities aligned, and a world
		// runs it.
		const auto check = [](std::span<const uint8_t> document)
		{
			std::string error;
			std::vector<std::string> warnings;
			const Ref<ParticleSystemAsset> asset = ParticleSystemAsset::Deserialize(document, &error, &warnings);
			if (!asset)
			{
				CHECK_FALSE(error.empty());
				return;
			}
			const Ref<ParticleSystemAsset> again = ParticleSystemAsset::FromJson(asset->Serialize(), ParticleModuleRegistry::GetProcessRegistry(), &error);
			REQUIRE(again);
			CHECK(again->GetData() == asset->GetData());
			for (const float sample : asset->GetCurveRows())
				CHECK(std::isfinite(sample));
			for (const glm::vec4& sample : asset->GetGradientRows())
				CHECK(std::isfinite(sample.x + sample.y + sample.z + sample.w));
			for (const ParticleEmitterSpawn& spawn : asset->GetEmitterSpawns())
				CHECK(spawn.Capacity % ParticleGPU::c_PoolAlignment == 0);
			ParticleWorld world;
			const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
			REQUIRE(instance != 0);
			for (uint64_t step = 1; step <= 120; step++)
				world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
			CHECK(std::isfinite(world.GetTime(instance)));
		};
		for (const size_t length : Tests::SelectSweepOffsets(bytes.size(), {}, 0, 256))
			check(std::span<const uint8_t>(bytes.data(), length));
		check(bytes);
		uint32_t state = 12345;
		const uint32_t rounds = Tests::SelectSweepIterations(64, 400);
		for (uint32_t round = 0; round < rounds; round++)
		{
			std::vector<uint8_t> corrupted = bytes;
			for (int flip = 0; flip < 3; flip++)
			{
				state = ParticleGPU::PCGHash(state);
				corrupted[state % corrupted.size()] = static_cast<uint8_t>(ParticleGPU::PCGHash(state + 1));
			}
			check(corrupted);
		}
	}
}

TEST_SUITE("VFX.World")
{
	TEST_CASE("A rate spawns at fractional offsets, so no spawn is lost or clumped between steps")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(10.0f, 1.0f));
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		REQUIRE(instance != 0);
		uint64_t step = 0;
		std::vector<uint32_t> counts = StepAndCount(world, asset, 6, step);
		// 10 a second in steps of 1/60 s: one every 6 steps, the first at the end of the sixth.
		CHECK(counts == std::vector<uint32_t> { 0, 0, 0, 0, 0, 1 });
		const ParticleStepRecord* record = world.FindStep(6);
		REQUIRE(record);
		REQUIRE(record->Spawns.size() == 1);
		CHECK(record->Spawns[0].FirstSpawn == 0);
		CHECK(record->Spawns[0].Burst == 0);
		CHECK(record->Spawns[0].FirstOffset == doctest::Approx(1.0f).epsilon(1.0e-3));
		CHECK(record->Instances.size() == 1);
		CHECK(record->Parameters.size() == ParticleGPU::c_MaxParameters);
		counts = StepAndCount(world, asset, 54, step);
		CHECK(Sum(counts) == 9);
		CHECK(world.GetSpawnCount(instance, 0) == 10);

		// 600 a second: 10 a step, the first at a tenth of the step, a tenth apart.
		ParticleWorld fast;
		const Ref<ParticleSystemAsset> fastAsset = CreateEffect(MakeSimpleContent(600.0f, 1.0f));
		fast.Create(Settings(), ParticlePose(), true);
		uint64_t fastStep = 0;
		CHECK(StepAndCount(fast, fastAsset, 3, fastStep) == std::vector<uint32_t> { 10, 10, 10 });
		const ParticleGPU::GPUSpawnRecord& spawn = fast.FindStep(2)->Spawns[0];
		CHECK(spawn.FirstSpawn == 10);
		CHECK(spawn.FirstOffset == doctest::Approx(0.1f).epsilon(1.0e-3));
		CHECK(spawn.OffsetStep == doctest::Approx(0.1f).epsilon(1.0e-3));
	}

	TEST_CASE("Bursts fire at their times, repeat per cycle and respect their probability")
	{
		nlohmann::json content = MakeSimpleContent(0.0f, 0.5f, true, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Spawn" }, { "Rate", 0 },
			{ "Bursts", { { { "Time", 0.5 }, { "Count", 30 }, { "Cycles", 2 }, { "Interval", 0.25 } }, { { "Time", 0.1 }, { "Count", 5 }, { "Probability", 0 } } } } });
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		world.Create(Settings(), ParticlePose(), true);
		uint64_t step = 0;
		const std::vector<uint32_t> counts = StepAndCount(world, asset, 120, step);
		// Two bursts of 30 per cycle (0.5 s and 0.75 s), two cycles; a step spawns what falls in (its start, its end], so
		// the burst at 0.5 s is the 30th step's. The burst of probability 0 never fires.
		std::vector<size_t> fired;
		for (size_t index = 0; index < counts.size(); index++)
		{
			if (counts[index] != 0)
			{
				fired.push_back(index + 1);
				CHECK(counts[index] == 30);
			}
		}
		CHECK(fired == std::vector<size_t> { 30, 45, 90, 105 });
		REQUIRE(world.FindStep(step));
		CHECK(world.FindStep(step)->Spawns.empty());
	}

	TEST_CASE("Rate over distance spawns along the emitter's path, never across a teleport")
	{
		nlohmann::json content = MakeSimpleContent(0.0f, 1.0f);
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Spawn" }, { "Rate", 0 }, { "RateOverDistance", 2 } });
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		uint64_t step = 0;
		ParticlePose pose;
		for (int index = 0; index < 4; index++)
		{
			pose.Position.x += 1.0f;
			world.SetPose(instance, pose);
			world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		}
		// The first step starts the effect where it is: what it moved before does not count.
		CHECK(world.GetSpawnCount(instance, 0) == 6);
		REQUIRE(world.FindStep(step)->Spawns.size() == 1);
		const ParticleGPU::GPUSpawnRecord& spawn = world.FindStep(step)->Spawns[0];
		// The path is relative to the instance's origin, which follows the effect (at x = 4 after the step).
		REQUIRE(world.FindStep(step)->Instances.size() == 1);
		CHECK(world.FindStep(step)->Instances[0].Origin.x == doctest::Approx(4.0f));
		CHECK(spawn.Start.Position.x == doctest::Approx(-1.0f));
		CHECK(spawn.End.Position.x == doctest::Approx(0.0f));
		CHECK(spawn.FirstOffset == doctest::Approx(0.5f));
		pose.Position.x += 50.0f;
		world.SetPose(instance, pose, true);
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetSpawnCount(instance, 0) == 6);
	}

	TEST_CASE("Prewarm spawns a cycle's worth before the first step, aged by negative offsets")
	{
		nlohmann::json content = MakeSimpleContent(60.0f, 0.5f, true, 2.0f);
		content["Emitters"][0]["Simulation"]["Prewarm"] = true;
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		world.Create(Settings(), ParticlePose(), true);
		uint64_t step = 0;
		const std::vector<uint32_t> counts = StepAndCount(world, asset, 1, step);
		// Half a second (the longest lifetime) at 60 a second, then the step's own.
		CHECK(counts[0] == 31);
		const ParticleGPU::GPUSpawnRecord& prewarm = world.FindStep(1)->Spawns[0];
		CHECK(prewarm.Count == 30);
		CHECK(prewarm.FirstOffset == doctest::Approx(-29.0f).epsilon(1.0e-3));
	}

	TEST_CASE("Start delays, one-shots, Stop, Pause and Restart follow the CPU's timings")
	{
		nlohmann::json content = MakeSimpleContent(60.0f, 0.5f, false, 1.0f);
		content["Emitters"][0]["Simulation"]["StartDelay"] = 0.5;
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		CHECK(world.IsPlaying(instance)); // Loading
		uint64_t step = 0;
		std::vector<uint32_t> counts = StepAndCount(world, asset, 30, step);
		CHECK(Sum(counts) == 0);
		CHECK(world.IsPlaying(instance));
		CHECK(world.IsAlive(instance));
		counts = StepAndCount(world, asset, 60, step);
		CHECK(Sum(counts) == 60);
		// The one-shot ended at 1.5 s: no longer playing, alive until its last particle's lifetime ran out.
		CHECK_FALSE(world.IsPlaying(instance));
		CHECK(world.IsAlive(instance));
		counts = StepAndCount(world, asset, 31, step);
		CHECK(Sum(counts) == 0);
		CHECK_FALSE(world.IsAlive(instance));

		// Play again from the start once finished.
		CHECK(world.Play(instance));
		CHECK(world.GetTime(instance) == 0.0);
		CHECK(world.IsPlaying(instance));

		// Pause holds time and spawns nothing; the GPU is told to hold the particles still.
		counts = StepAndCount(world, asset, 40, step);
		CHECK(world.Pause(instance));
		const double paused = world.GetTime(instance);
		counts = StepAndCount(world, asset, 10, step);
		CHECK(Sum(counts) == 0);
		CHECK(world.GetTime(instance) == paused);
		REQUIRE(world.FindStep(step)->Instances.size() == 1);
		const ParticleGPU::GPUInstance& gpu = world.FindStep(step)->Instances[0];
		CHECK(gpu.StepSeconds == 0.0f);
		CHECK((gpu.Flags & ParticleGPU::c_InstancePaused) != 0);
		CHECK(world.Play(instance));

		// Stop with clear: the ranges are cleared at the next step and nothing is alive.
		CHECK(world.Stop(instance, true));
		CHECK_FALSE(world.IsAlive(instance));
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.FindStep(step)->ClearedRanges.size() == 1);
		REQUIRE(world.FindStep(step)->Instances.size() == 1);
		CHECK((world.FindStep(step)->Instances[0].Flags & ParticleGPU::c_InstanceClear) != 0);

		// Restart: cleared, from the start (the delay again).
		CHECK(world.Restart(instance));
		counts = StepAndCount(world, asset, 1, step);
		CHECK(world.FindStep(step)->ClearedRanges.size() == 1);
		counts = StepAndCount(world, asset, 29, step);
		CHECK(Sum(counts) == 0);
		CHECK(world.IsPlaying(instance));
	}

	TEST_CASE("Emits, parameters and speeds act at the next step")
	{
		nlohmann::json content = MakeSimpleContent(0.0f, 1.0f);
		content["Parameters"] = nlohmann::json::array({ { { "Name", "Intensity" }, { "Type", "Float" }, { "Default", 1 } } });
		content["Emitters"][0]["Modules"].push_back({ { "Type", "Spawn" }, { "Rate", { { "Constant", 60 }, { "Parameter", "Intensity" } } } });
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(content);
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		std::string error;
		// Before the asset is in, parameters wait for it; emits are refused.
		CHECK(world.SetParameter(instance, "Intensity", glm::vec4(2.0f)));
		CHECK_FALSE(world.Emit(instance, 5, 0, &error));
		uint64_t step = 0;
		CHECK(StepAndCount(world, asset, 1, step)[0] == 2);
		CHECK_FALSE(world.SetParameter(instance, "Missing", glm::vec4(1.0f), &error));
		CHECK(error.find("Missing") != std::string::npos);
		CHECK(world.SetParameter(instance, "Intensity", glm::vec4(0.0f)));
		CHECK(world.Emit(instance, 25, -1));
		CHECK_FALSE(world.Emit(instance, 25, 3, &error));
		CHECK(StepAndCount(world, asset, 1, step)[0] == 25);
		const ParticleGPU::GPUSpawnRecord& emitted = world.FindStep(step)->Spawns[0];
		CHECK(emitted.Burst == 1);
		CHECK(emitted.FirstOffset == 1.0f);
		CHECK(world.FindStep(step)->Parameters[0].x == 0.0f);

		// Twice the speed: twice the spawns and twice the time per step.
		CHECK(world.SetParameter(instance, "Intensity", glm::vec4(1.0f)));
		CHECK(world.SetSpeed(instance, 2.0f));
		CHECK(Sum(StepAndCount(world, asset, 30, step)) == 60);
		CHECK(world.FindStep(step)->Instances[0].StepSeconds == doctest::Approx(2.0f * c_Step));
	}

	TEST_CASE("More spawns than slots keep only the newest, and budgets refuse what does not fit")
	{
		// 6000 a second for a 0.01 s lifetime: 64 slots, while a step spawns 100.
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(6000.0f, 0.01f));
		REQUIRE(asset->GetEmitterSpawns()[0].Capacity == 64);
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		uint64_t step = 0;
		CHECK(StepAndCount(world, asset, 1, step)[0] == 64);
		CHECK(world.GetSpawnCount(instance, 0) == 100);
		CHECK(world.FindStep(1)->Spawns[0].FirstSpawn == 36);

		ParticleWorldSettings small;
		small.MaxParticles = 64;
		small.MaxInstances = 2;
		ParticleWorld budget(small);
		const Ref<ParticleSystemAsset> large = CreateEffect(MakeSimpleContent(100.0f, 1.0f));
		const EffectInstanceID first = budget.Create(Settings(), ParticlePose(), true);
		const EffectInstanceID second = budget.Create(Settings(), ParticlePose(), true);
		std::string error;
		CHECK(budget.Create(Settings(), ParticlePose(), true, &error) == 0);
		CHECK(error.find("limit") != std::string::npos);
		budget.Step(1, c_Step, ResolveOnly(c_Effect, large));
		// 128 slots do not fit 64: both are refused, never dropped silently.
		CHECK(budget.GetRefusedCount() == 3);
		CHECK(budget.GetState(first) == ParticleInstanceState::Stopped);
		CHECK_FALSE(budget.IsLoaded(second));
		CHECK(budget.GetAllocatedParticles() == 0);
	}

	TEST_CASE("Assets bind once loaded; an edited asset keeps the instance running, a reshaped one restarts it")
	{
		ParticleWorld world;
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		uint64_t step = 0;
		world.Step(++step, c_Step, ResolveOnly(c_Effect, nullptr));
		CHECK_FALSE(world.IsLoaded(instance));
		CHECK(world.GetPendingCount() == 1);
		CHECK(world.FindStep(step)->Instances.empty());

		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 1.0f));
		StepAndCount(world, asset, 30, step);
		CHECK(world.IsLoaded(instance));
		const uint32_t firstSlot = world.GetEmitters()[0].FirstSlot;
		const double time = world.GetTime(instance);

		// The same emitters and capacities: same ranges, same times, new parameters.
		const Ref<ParticleSystemAsset> edited = CreateEffect(MakeSimpleContent(50.0f, 1.0f));
		const uint64_t version = world.GetTablesVersion();
		world.Step(++step, c_Step, ResolveOnly(c_Effect, edited));
		CHECK(world.GetEmitters()[0].FirstSlot == firstSlot);
		CHECK(world.GetTime(instance) == doctest::Approx(time + c_Step));
		CHECK(world.FindStep(step)->ClearedRanges.empty());
		CHECK(world.GetTablesVersion() > version);

		// Another capacity: cleared and played from the start.
		const Ref<ParticleSystemAsset> reshaped = CreateEffect(MakeSimpleContent(500.0f, 1.0f));
		world.Step(++step, c_Step, ResolveOnly(c_Effect, reshaped));
		CHECK(world.FindStep(step)->ClearedRanges.size() == 1);
		CHECK(world.GetTime(instance) == doctest::Approx(c_Step));
		CHECK(world.GetAllocatedParticles() == reshaped->GetTotalCapacity());

		// Destroying frees its ranges and clears them at the next step.
		CHECK(world.Destroy(instance));
		CHECK_FALSE(world.Exists(instance));
		world.Step(++step, c_Step, ResolveOnly(c_Effect, reshaped));
		CHECK(world.FindStep(step)->ClearedRanges.size() == 1);
		CHECK(world.GetAllocatedParticles() == 0);
		CHECK(world.GetInstanceCount() == 0);
	}

	TEST_CASE("The same steps and calls record the same bytes, and the ring keeps the latest steps")
	{
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeEveryModuleContent());
		auto run = [&asset](ParticleWorld& world)
		{
			const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
			ParticlePose pose;
			for (uint64_t step = 1; step <= 120; step++)
			{
				pose.Position = glm::vec3(std::sin(step * 0.1f), 0.0f, std::cos(step * 0.1f)) * 3.0f;
				world.SetPose(instance, pose);
				if (step == 50)
					world.Emit(instance, 7, 0);
				world.Step(step, c_Step, ResolveOnly(c_Effect, asset));
			}
		};
		ParticleWorld first;
		ParticleWorld second;
		run(first);
		run(second);
		CHECK(first.FindStep(112) == nullptr);
		for (uint64_t step = 113; step <= 120; step++)
		{
			const ParticleStepRecord* a = first.FindStep(step);
			const ParticleStepRecord* b = second.FindStep(step);
			REQUIRE(a);
			REQUIRE(b);
			REQUIRE(a->Spawns.size() == b->Spawns.size());
			CHECK(std::memcmp(a->Spawns.data(), b->Spawns.data(), a->Spawns.size() * sizeof(ParticleGPU::GPUSpawnRecord)) == 0);
			REQUIRE(a->Instances.size() == b->Instances.size());
			CHECK(std::memcmp(a->Instances.data(), b->Instances.data(), a->Instances.size() * sizeof(ParticleGPU::GPUInstance)) == 0);
		}
		CHECK(first.GetEmitters().size() == second.GetEmitters().size());
		CHECK(std::memcmp(first.GetEmitters().data(), second.GetEmitters().data(), first.GetEmitters().size() * sizeof(ParticleGPU::GPUEmitter)) == 0);
		CHECK(first.GetLatestStep() == 120);
	}

	TEST_CASE("Effects far from the origin are rebased, one-shots without an entity go once finished, idle worlds record nothing")
	{
		ParticleWorld world;
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(60.0f, 0.1f, false, 0.1f));
		ParticleInstanceSettings settings = Settings();
		settings.Entity = UUID::Null();
		ParticlePose pose;
		pose.Position = glm::vec3(20000.0f, 0.0f, 0.0f);
		const EffectInstanceID instance = world.Create(settings, pose, true);
		uint64_t step = 0;
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.FindStep(step)->Instances[0].Origin == pose.Position);
		pose.Position.x += 2000.0f;
		world.SetPose(instance, pose);
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		const ParticleGPU::GPUInstance& rebased = world.FindStep(step)->Instances[0];
		CHECK(rebased.Origin == pose.Position);
		CHECK(rebased.OriginShift == glm::vec3(2000.0f, 0.0f, 0.0f));
		// Spawn poses are relative to the new origin: the path starts 2 km behind it.
		CHECK(world.FindStep(step)->Spawns[0].Start.Position.x == doctest::Approx(-2000.0f));
		for (int index = 0; index < 30 && world.Exists(instance); index++)
			world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK_FALSE(world.Exists(instance));
		CHECK(world.GetAllocatedParticles() == 0);
		// The step it went in records its freed ranges; then the world is idle and steps record nothing.
		const uint64_t last = world.GetLatestStep();
		CHECK(last == step);
		REQUIRE(world.FindStep(last));
		CHECK_FALSE(world.FindStep(last)->ClearedRanges.empty());
		CHECK(world.IsIdle());
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.FindStep(step) == nullptr);
		CHECK(world.GetLatestStep() == last);
	}

	TEST_CASE("A Light module gives a light per instance: faded in and out with the spawning, flickering by the effect's time, drawn between steps")
	{
		// A looping emitter lit at 500 cd, 1 m above the effect, flickering by up to 30% six times a second, fading in over
		// 0.5 s and out over 1 s.
		nlohmann::json light = { { "Type", "Light" }, { "Intensity", 500.0f }, { "Offset", { 0.0f, 1.0f, 0.0f } }, { "Range", 6.0f },
			{ "Flicker", 0.3f }, { "FlickerRate", 6.0f }, { "FadeIn", 0.5f }, { "FadeOut", 1.0f }, { "CastShadows", true } };
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(10.0f, 1.0f, true, 2.0f, nlohmann::json::array({ light })));
		REQUIRE(asset->GetEmitterLights().size() == 1);
		REQUIRE(asset->GetEmitterLights()[0].Enabled);
		ParticleWorld world;
		ParticlePose pose;
		pose.Position = glm::vec3(3.0f, 0.0f, -2.0f);
		const EffectInstanceID instance = world.Create(Settings(), pose, true);
		uint64_t step = 0;
		std::vector<TransientLight> lights;
		world.GetTransientLights(1.0f, lights);
		CHECK(lights.empty()); // Not stepped yet

		// Fading in: below full until 0.5 s (30 steps), flickering within 30% of 500 cd afterwards, never steady.
		std::vector<float> intensities;
		for (int index = 0; index < 120; index++)
		{
			world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
			intensities.push_back(world.GetLightIntensity(instance, 0));
		}
		CHECK(intensities[0] > 0.0f);
		CHECK(intensities[0] < 500.0f * 1.3f * 0.05f);
		CHECK(intensities[14] < 500.0f * 1.3f * 0.55f);
		float smallest = 1.0e9f;
		float largest = 0.0f;
		for (size_t index = 30; index < intensities.size(); index++)
		{
			smallest = std::min(smallest, intensities[index]);
			largest = std::max(largest, intensities[index]);
		}
		CHECK(smallest >= 500.0f * 0.7f - 0.01f);
		CHECK(largest <= 500.0f * 1.3f + 0.01f);
		CHECK(largest - smallest > 500.0f * 0.1f);
		// Smooth: a step changes it by far less than its depth.
		for (size_t index = 31; index < intensities.size(); index++)
			CHECK(std::abs(intensities[index] - intensities[index - 1]) < 500.0f * 0.3f * 0.5f);

		// Drawn where the instance is drawn and between its step's intensities, keyed by its entity and emitter.
		pose.Position = glm::vec3(5.0f, 0.0f, -2.0f);
		world.SetPose(instance, pose);
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		const float before = intensities.back();
		const float after = world.GetLightIntensity(instance, 0);
		lights.clear();
		world.GetTransientLights(0.25f, lights);
		REQUIRE(lights.size() == 1);
		CHECK(lights[0].Position.x == doctest::Approx(3.5f));
		CHECK(lights[0].Position.y == doctest::Approx(1.0f));
		CHECK(lights[0].Intensity == doctest::Approx(before + (after - before) * 0.25f));
		// Shadows rank it by its intensity without the flicker: the module's, faded in, times the brightness.
		CHECK(lights[0].SteadyIntensity == doctest::Approx(500.0f));
		CHECK(lights[0].Range == 6.0f);
		CHECK(lights[0].CastShadows);
		CHECK(lights[0].Key != 0);
		CHECK(lights[0].Key < TransientLightRegistry::c_KeyLimit);
		const uint64_t key = lights[0].Key;

		// The same steps give the same light (deterministic: ParticleRandom by the effect's time, no state), with the same key.
		{
			ParticleWorld again;
			const EffectInstanceID other = again.Create(Settings(), ParticlePose { glm::vec3(3.0f, 0.0f, -2.0f) }, true);
			uint64_t otherStep = 0;
			for (int index = 0; index < 120; index++)
			{
				again.Step(++otherStep, c_Step, ResolveOnly(c_Effect, asset));
				CHECK(again.GetLightIntensity(other, 0) == intensities[static_cast<size_t>(index)]);
			}
			std::vector<TransientLight> otherLights;
			again.GetTransientLights(1.0f, otherLights);
			REQUIRE(otherLights.size() == 1);
			CHECK(otherLights[0].Key == key);
		}
		// Another entity's light has another key.
		ParticleInstanceSettings second = Settings();
		second.Entity = UUID(0x5678);
		world.Create(second, ParticlePose(), true);
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		lights.clear();
		world.GetTransientLights(1.0f, lights);
		REQUIRE(lights.size() == 2);
		CHECK(lights[0].Key != lights[1].Key);

		// Paused: held. Brightness and Tint scale it. Held (an inactive entity): off at once.
		CHECK(world.Pause(instance));
		const float paused = world.GetLightIntensity(instance, 0);
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetLightIntensity(instance, 0) == paused);
		CHECK(world.Play(instance));
		ParticleInstanceSettings dimmed = Settings();
		dimmed.Brightness = 0.0f;
		CHECK(world.SetSettings(instance, dimmed));
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetLightIntensity(instance, 0) == 0.0f);
		CHECK(world.SetSettings(instance, Settings()));
		CHECK(world.SetHeld(instance, true));
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetLightIntensity(instance, 0) == 0.0f);
		CHECK(world.SetHeld(instance, false));

		// Stopped: it fades out over a second (60 steps) after the fade in.
		for (int index = 0; index < 60; index++)
			world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetLightIntensity(instance, 0) > 500.0f * 0.69f);
		CHECK(world.Stop(instance, false));
		world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetLightIntensity(instance, 0) > 0.0f);
		for (int index = 0; index < 30; index++)
			world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetLightIntensity(instance, 0) > 0.0f);
		CHECK(world.GetLightIntensity(instance, 0) < 500.0f * 1.3f * 0.5f);
		for (int index = 0; index < 30; index++)
			world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
		CHECK(world.GetLightIntensity(instance, 0) == 0.0f);
		lights.clear();
		world.GetTransientLights(1.0f, lights);
		CHECK(lights.size() == 1); // The other entity's alone
	}

	TEST_CASE("A Light module's flicker has no jumps: every step changes it by less than the noise's steepest slope allows")
	{
		// Slow (half a knot a second, the second octave 1.2): the smooth noise moves little per step, where a jump at a knot of
		// either octave (two knots that are not the same value) would move it by a share of its whole range. Each octave is
		// value noise whose slope is at most 3 knots' worth per knot (2 for the range [-1, 1] times smoothstep's 1.5), the
		// second's 2.37 times as many knots: at most (0.7 + 0.3 * 2.37) * 3 per knot of the first.
		const float rate = 0.5f;
		nlohmann::json light = { { "Type", "Light" }, { "Intensity", 500.0f }, { "Flicker", 0.3f }, { "FlickerRate", rate }, { "FadeIn", 0.0f } };
		const Ref<ParticleSystemAsset> asset = CreateEffect(MakeSimpleContent(10.0f, 1.0f, true, 2.0f, nlohmann::json::array({ light })));
		ParticleWorld world;
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		const float steepest = 500.0f * 0.3f * (0.7f + 0.3f * 2.37f) * 3.0f * rate * c_Step;
		float previous = -1.0f;
		float largest = 0.0f;
		uint64_t step = 0;
		for (int index = 0; index < 1200; index++)
		{
			world.Step(++step, c_Step, ResolveOnly(c_Effect, asset));
			const float intensity = world.GetLightIntensity(instance, 0);
			if (previous >= 0.0f)
				largest = std::max(largest, std::abs(intensity - previous));
			previous = intensity;
		}
		CHECK(largest > 0.0f);
		CHECK(largest <= steepest * 1.01f);
	}

	TEST_CASE("A Light module's light turns and scales with its instance, takes its tint, goes out with a clearing stop, and outlives a one-shot's particles while it fades")
	{
		// 1 m to the side, 6 m reach, a 0.25 m source, steady.
		nlohmann::json light = { { "Type", "Light" }, { "Intensity", 400.0f }, { "Offset", { 1.0f, 0.0f, 0.0f } }, { "Range", 6.0f }, { "SourceRadius", 0.25f },
			{ "Color", { 1.0f, 0.5f, 0.25f } }, { "Flicker", 0.0f }, { "FadeIn", 0.0f }, { "FadeOut", 1.0f } };
		const Ref<ParticleSystemAsset> looping = CreateEffect(MakeSimpleContent(10.0f, 1.0f, true, 2.0f, nlohmann::json::array({ light })));
		ParticleWorld world;
		ParticlePose pose;
		pose.Position = glm::vec3(10.0f, 0.0f, 0.0f);
		pose.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)); // +X turns to -Z
		pose.Scale = glm::vec3(2.0f);
		ParticleInstanceSettings tinted = Settings();
		tinted.Tint = glm::vec4(0.5f, 1.0f, 1.0f, 1.0f);
		const EffectInstanceID instance = world.Create(tinted, pose, true);
		uint64_t step = 0;
		for (int index = 0; index < 3; index++)
			world.Step(++step, c_Step, ResolveOnly(c_Effect, looping));
		std::vector<TransientLight> lights;
		world.GetTransientLights(1.0f, lights);
		REQUIRE(lights.size() == 1);
		CHECK(lights[0].Position.x == doctest::Approx(10.0f));
		CHECK(lights[0].Position.y == doctest::Approx(0.0f));
		CHECK(lights[0].Position.z == doctest::Approx(-2.0f));
		CHECK(lights[0].Range == doctest::Approx(12.0f));
		CHECK(lights[0].SourceRadius == doctest::Approx(0.5f));
		CHECK(lights[0].Color.r == doctest::Approx(0.5f));
		CHECK(lights[0].Color.g == doctest::Approx(0.5f));
		CHECK(lights[0].Color.b == doctest::Approx(0.25f));
		CHECK(lights[0].Intensity == doctest::Approx(400.0f));
		// A stop that clears the particles puts the light out at once (no fade).
		CHECK(world.Stop(instance, true));
		world.Step(++step, c_Step, ResolveOnly(c_Effect, looping));
		CHECK(world.GetLightIntensity(instance, 0) == 0.0f);
		lights.clear();
		world.GetTransientLights(1.0f, lights);
		CHECK(lights.empty());

		// A one-shot without an entity (an Effects::PlayAt muzzle flash): spawning for 0.25 s, its particles living 0.1 s, its
		// light fading out over 1 s after that. The instance stays, its time going on, until the light is dark, then goes.
		const Ref<ParticleSystemAsset> shot = CreateEffect(MakeSimpleContent(40.0f, 0.1f, false, 0.25f, nlohmann::json::array({ light })));
		ParticleWorld shots;
		ParticleInstanceSettings oneShot = Settings();
		oneShot.Entity = UUID(0);
		const EffectInstanceID flash = shots.Create(oneShot, ParticlePose(), true);
		uint64_t shotStep = 0;
		for (int index = 0; index < 30; index++) // 0.5 s: the particles are gone, the light half way out
			shots.Step(++shotStep, c_Step, ResolveOnly(c_Effect, shot));
		CHECK(shots.IsAlive(flash));
		const double time = shots.GetTime(flash);
		CHECK(shots.GetLightIntensity(flash, 0) > 0.0f);
		CHECK(shots.GetLightIntensity(flash, 0) < 400.0f);
		shots.Step(++shotStep, c_Step, ResolveOnly(c_Effect, shot));
		CHECK(shots.GetTime(flash) > time);
		for (int index = 0; index < 60; index++)
			shots.Step(++shotStep, c_Step, ResolveOnly(c_Effect, shot));
		CHECK_FALSE(shots.IsAlive(flash));
		lights.clear();
		shots.GetTransientLights(1.0f, lights);
		CHECK(lights.empty());
	}

	TEST_CASE("Lights without a Light module, from child emitters and from prewarmed loops")
	{
		// No module: no light.
		ParticleWorld world;
		const Ref<ParticleSystemAsset> plain = CreateEffect(MakeSimpleContent(10.0f, 1.0f));
		CHECK_FALSE(plain->GetEmitterLights()[0].Enabled);
		const EffectInstanceID instance = world.Create(Settings(), ParticlePose(), true);
		uint64_t step = 0;
		world.Step(++step, c_Step, ResolveOnly(c_Effect, plain));
		std::vector<TransientLight> lights;
		world.GetTransientLights(1.0f, lights);
		CHECK(lights.empty());
		CHECK(world.GetLightIntensity(instance, 0) == 0.0f);

		// A prewarmed loop burns at full intensity from its first step, as its particles do (no flicker: exactly the intensity).
		nlohmann::json content = MakeSimpleContent(10.0f, 1.0f, true, 2.0f,
			nlohmann::json::array({ { { "Type", "Light" }, { "Intensity", 250.0f }, { "Flicker", 0.0f }, { "FadeIn", 5.0f } } }));
		content["Emitters"][0]["Simulation"]["Prewarm"] = true;
		ParticleWorld prewarmed;
		const EffectInstanceID burning = prewarmed.Create(Settings(), ParticlePose(), true);
		prewarmed.Step(1, c_Step, ResolveOnly(c_Effect, CreateEffect(content)));
		CHECK(prewarmed.GetLightIntensity(burning, 0) == 250.0f);

		// A child emitter's module is not used (it has no cycle of its own), with a warning.
		nlohmann::json parent = MakeEveryModuleContent();
		parent["Emitters"][1]["Modules"].push_back({ { "Type", "Light" } });
		std::vector<std::string> warnings;
		const Ref<ParticleSystemAsset> asset = CreateEffect(parent, &warnings);
		CHECK_FALSE(asset->GetEmitterLights()[1].Enabled);
		CHECK(std::any_of(warnings.begin(), warnings.end(), [](const std::string& warning) { return warning.find("Light module is not used") != std::string::npos; }));
	}
}

TEST_SUITE("VFX.System")
{
	TEST_CASE("The Effects system keeps an instance per component, steps it at fixed steps and applies stop actions")
	{
		Ref<FakeAssetManager> manager = CreateRef<FakeAssetManager>();
		ActiveAssetManagerScope active(manager);
		manager->AddStored(static_cast<uint64_t>(c_Effect), AssetType::ParticleSystem, ToBytes(MakeDocument(MakeSimpleContent(60.0f, 0.25f, false, 0.25f))),
			"Effects/Puff.stparticles");
		REQUIRE(manager->LoadAssetSync(c_Effect));
		{
			Scene scene;
			Entity puff = scene.CreateEntity("Puff");
			ParticleSystemComponent& component = puff.AddComponent<ParticleSystemComponent>();
			component.Effect = c_Effect;
			component.StopAction = ParticleStopAction::Destroy;
			Entity fade = scene.CreateEntity("Fade");
			fade.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
			fade.GetComponent<ParticleSystemComponent>().StopAction = ParticleStopAction::Deactivate;
			Entity idle = scene.CreateEntity("Idle");
			idle.AddComponent<ParticleSystemComponent>().Effect = c_Effect;
			idle.GetComponent<ParticleSystemComponent>().PlayOnStart = false;
			idle.GetComponent<ParticleSystemComponent>().StopAction = ParticleStopAction::Destroy;

			scene.OnRuntimeStart(SceneRuntimeMode::Simulate);
			EffectsSystem* system = scene.GetSystem<EffectsSystem>();
			REQUIRE(system);
			const EffectInstanceID instance = system->FindInstance(puff);
			REQUIRE(instance != 0);
			CHECK(system->FindInstance(idle) != 0);
			ParticleWorld& world = system->GetWorld();
			CHECK(ParticleWorld::Find(scene) == &world);
			CHECK(world.GetInstanceSettings(instance)->Seed == 0);

			scene.OnUpdateRuntime(scene.GetFixedTimestep());
			const uint64_t step = scene.GetFixedStepCount();
			REQUIRE(step >= 1);
			CHECK(world.GetLatestStep() == step);
			CHECK(world.IsPlaying(instance));
			// A property change reaches the instance.
			puff.GetComponent<ParticleSystemComponent>().Brightness = 3.0f;
			puff.MarkModified<ParticleSystemComponent>();
			scene.OnUpdateRuntime(scene.GetFixedTimestep());
			CHECK(world.GetInstanceSettings(instance)->Brightness == 3.0f);
			// So does the cull distance renderers cull it by (0: the effect's own).
			CHECK(world.GetInstanceSettings(instance)->CullDistance == 0.0f);
			puff.GetComponent<ParticleSystemComponent>().CullDistance = 42.0f;
			puff.MarkModified<ParticleSystemComponent>();
			scene.OnUpdateRuntime(scene.GetFixedTimestep());
			CHECK(world.GetInstanceSettings(instance)->CullDistance == 42.0f);

			// Once finished, the played effect's entity is destroyed; the one that never played stays.
			const UUID puffID = puff.GetUUID();
			for (int frame = 0; frame < 60 && scene.GetEntityByUUID(puffID); frame++)
				scene.OnUpdateRuntime(scene.GetFixedTimestep());
			CHECK_FALSE(scene.GetEntityByUUID(puffID));
			CHECK_FALSE(world.Exists(instance));
			CHECK_FALSE(fade.IsActive());
			CHECK(scene.GetEntityByUUID(idle.GetUUID()));
			CHECK(idle.IsActive());

			// Removing the component removes the instance.
			const EffectInstanceID idleInstance = system->FindInstance(idle);
			idle.RemoveComponent<ParticleSystemComponent>();
			CHECK_FALSE(world.Exists(idleInstance));
			scene.OnRuntimeStop();
			CHECK(world.GetInstanceCount() == 0);
		}
	}

	TEST_CASE("The ParticleSystem component is registered with its properties")
	{
		const ComponentInfo* info = ComponentRegistry::Find("ParticleSystem");
		REQUIRE(info);
		CHECK(info->Category == "Effects");
		std::vector<std::string> names;
		for (const PropertyInfo& property : info->Properties)
			names.push_back(property.Name);
		CHECK(names == std::vector<std::string> { "Effect", "PlayOnStart", "Seed", "SimulationSpeed", "SpawnScale", "SizeScale", "Tint", "Brightness",
			"CullDistance", "StopAction" });
	}
}
