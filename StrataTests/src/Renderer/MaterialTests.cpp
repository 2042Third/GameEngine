#include <doctest/doctest.h>

#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyBuilder.h"
#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/MaterialData.h"
#include "Strata/Renderer/SceneDrawKey.h"
#include "Strata/Renderer/TextureTable.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace Strata;

TEST_SUITE("Renderer.Material")
{
	TEST_CASE("Materials round trip through JSON")
	{
		MaterialProperties properties;
		properties.BaseColor = { 0.25f, 0.5f, 0.75f, 0.5f };
		properties.Metallic = 1.0f;
		properties.Roughness = 0.125f;
		properties.EmissiveColor = { 1.0f, 0.5f, 0.0f };
		properties.EmissiveIntensity = 4.0f;
		properties.NormalScale = 0.5f;
		properties.OcclusionStrength = 0.75f;
		properties.AlphaMode = MaterialAlphaMode::Mask;
		properties.AlphaCutoff = 0.3f;
		properties.DoubleSided = true;
		properties.Unlit = true;
		properties.UVProjection = MaterialUVProjection::BoxWorld;
		properties.UVTiling = { 2.0f, 3.0f };
		properties.UVOffset = { 0.5f, 0.25f };
		properties.BaseColorMap = UUID(0x1001);
		properties.RoughnessMap = UUID(0x1002);
		properties.RoughnessChannel = MaterialChannel::R;
		properties.MetallicMap = UUID(0x100A);
		properties.MetallicChannel = MaterialChannel::A;
		properties.NormalMap = UUID(0x1003);
		properties.OcclusionMap = UUID(0x1004);
		properties.OcclusionChannel = MaterialChannel::G;
		properties.EmissiveMap = UUID(0x1005);
		properties.Clearcoat = 0.75f;
		properties.ClearcoatRoughness = 0.125f;
		properties.ClearcoatMap = UUID(0x1006);
		properties.ClearcoatRoughnessMap = UUID(0x1007);
		properties.ClearcoatNormalMap = UUID(0x1008);
		properties.Transmission = 0.5f;
		properties.TransmissionMap = UUID(0x1009);
		properties.IOR = 1.33f;
		properties.Thickness = 0.25f;
		properties.AttenuationColor = { 0.5f, 0.75f, 1.0f };
		properties.AttenuationDistance = 2.0f;
		properties.Ripples = 0.25f;
		properties.RippleSize = 3.0f;
		properties.RippleSpeed = 0.5f;
		properties.RippleDirection = -45.0f;

		Ref<Material> source = Material::Create(properties);
		const std::string text = JsonUtils::Dump(source->Serialize(), 1, '\t');

		std::string error;
		Ref<Material> loaded = Material::Deserialize(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()), &error);
		REQUIRE_MESSAGE(loaded, error);
		const MaterialProperties& result = loaded->GetProperties();
		CHECK(result.BaseColor == properties.BaseColor);
		CHECK(result.Metallic == properties.Metallic);
		CHECK(result.Roughness == properties.Roughness);
		CHECK(result.EmissiveColor == properties.EmissiveColor);
		CHECK(result.EmissiveIntensity == properties.EmissiveIntensity);
		CHECK(result.NormalScale == properties.NormalScale);
		CHECK(result.OcclusionStrength == properties.OcclusionStrength);
		CHECK(result.AlphaMode == properties.AlphaMode);
		CHECK(result.AlphaCutoff == properties.AlphaCutoff);
		CHECK(result.DoubleSided == properties.DoubleSided);
		CHECK(result.Unlit == properties.Unlit);
		CHECK(result.UVProjection == MaterialUVProjection::BoxWorld);
		CHECK(result.UVTiling == properties.UVTiling);
		CHECK(result.UVOffset == properties.UVOffset);
		CHECK(result.Clearcoat == properties.Clearcoat);
		CHECK(result.ClearcoatRoughness == properties.ClearcoatRoughness);
		CHECK(result.Transmission == properties.Transmission);
		CHECK(result.IOR == properties.IOR);
		CHECK(result.Thickness == properties.Thickness);
		CHECK(result.AttenuationColor == properties.AttenuationColor);
		CHECK(result.AttenuationDistance == properties.AttenuationDistance);
		CHECK(result.Ripples == properties.Ripples);
		CHECK(result.RippleSize == properties.RippleSize);
		CHECK(result.RippleSpeed == properties.RippleSpeed);
		CHECK(result.RippleDirection == properties.RippleDirection);
		CHECK(result.RoughnessChannel == MaterialChannel::R);
		CHECK(result.MetallicChannel == MaterialChannel::A);
		CHECK(result.OcclusionChannel == MaterialChannel::G);
		CHECK(loaded->GetTextureHandles() == std::vector<AssetHandle> { UUID(0x1001), UUID(0x1002), UUID(0x100A), UUID(0x1003), UUID(0x1004), UUID(0x1005),
			UUID(0x1006), UUID(0x1007), UUID(0x1008), UUID(0x1009) });
		CHECK(MaterialGPU::GetTextureMaps(result) == std::array<AssetHandle, MaterialGPU::c_TextureMapCount> { UUID(0x1001), UUID(0x1002), UUID(0x100A),
			UUID(0x1003), UUID(0x1004), UUID(0x1005), UUID(0x1006), UUID(0x1007), UUID(0x1008), UUID(0x1009) });
		CHECK(loaded->Serialize() == source->Serialize());
	}

	TEST_CASE("Material documents are validated")
	{
		std::string error;
		CHECK_FALSE(Material::FromJson(nlohmann::json::object(), &error));
		CHECK_FALSE(error.empty());

		const nlohmann::json wrongFormat = { { "Strata", { { "Format", "Prefab" }, { "Version", 1 } } }, { "Material", nlohmann::json::object() } };
		CHECK_FALSE(Material::FromJson(wrongFormat, &error));
		const nlohmann::json futureVersion = { { "Strata", { { "Format", "Material" }, { "Version", 99 } } }, { "Material", nlohmann::json::object() } };
		CHECK_FALSE(Material::FromJson(futureVersion, &error));
		const nlohmann::json noBody = { { "Strata", { { "Format", "Material" }, { "Version", 1 } } } };
		CHECK_FALSE(Material::FromJson(noBody, &error));

		const std::string notJson = "{ \"Strata\": ";
		CHECK_FALSE(Material::Deserialize(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(notJson.data()), notJson.size()), &error));
	}

	TEST_CASE("Invalid material properties produce warnings and keep defaults")
	{
		const nlohmann::json document = {
			{ "Strata", { { "Format", "Material" }, { "Version", 1 } } },
			{ "Material", {
				{ "Roughness", 4.0f },
				{ "Metallic", "shiny" },
				{ "AlphaMode", "Blend" },
				{ "Sparkle", 1.0f },
				{ "BaseColor", { 1.0f, 0.0f } }
			} }
		};

		std::string error;
		std::vector<std::string> warnings;
		Ref<Material> material = Material::FromJson(document, &error, &warnings);
		REQUIRE(material);
		const MaterialProperties defaults;
		CHECK(material->GetProperties().Roughness == 1.0f); // Clamped to the property range
		CHECK(material->GetProperties().Metallic == defaults.Metallic);
		CHECK(material->GetProperties().AlphaMode == MaterialAlphaMode::Blend);
		CHECK(material->GetProperties().BaseColor == defaults.BaseColor);
		CHECK(warnings.size() == 3);
	}

	TEST_CASE("Materials of 0.5.0 load with the clear coat and transmission defaults")
	{
		// A material as 0.5.0 wrote it: every property it had, none of those added since.
		const char* noMap = "0000000000000000";
		const nlohmann::json document = {
			{ "Strata", { { "Format", "Material" }, { "Version", 1 } } },
			{ "Material", {
				{ "BaseColor", { 0.8f, 0.2f, 0.2f, 1.0f } }, { "Metallic", 0.0f }, { "Roughness", 0.4f }, { "EmissiveColor", { 0.0f, 0.0f, 0.0f } },
				{ "EmissiveIntensity", 1.0f }, { "NormalScale", 1.0f }, { "OcclusionStrength", 1.0f }, { "AlphaMode", "Opaque" }, { "AlphaCutoff", 0.5f },
				{ "DoubleSided", false }, { "Unlit", false }, { "UVTiling", { 1.0f, 1.0f } }, { "UVOffset", { 0.0f, 0.0f } },
				{ "BaseColorMap", noMap }, { "MetallicRoughnessMap", noMap }, { "NormalMap", noMap }, { "OcclusionMap", noMap }, { "EmissiveMap", noMap }
			} }
		};
		std::string error;
		std::vector<std::string> warnings;
		Ref<Material> material = Material::FromJson(document, &error, &warnings);
		REQUIRE_MESSAGE(material, error);
		CHECK(warnings.empty());
		const MaterialProperties& loaded = material->GetProperties();
		const MaterialProperties defaults;
		CHECK(loaded.Roughness == 0.4f);
		CHECK(loaded.Clearcoat == 0.0f);
		CHECK(loaded.ClearcoatRoughness == 0.0f);
		CHECK_FALSE(loaded.ClearcoatMap.IsValid());
		CHECK_FALSE(loaded.ClearcoatRoughnessMap.IsValid());
		CHECK_FALSE(loaded.ClearcoatNormalMap.IsValid());
		CHECK(loaded.Transmission == 0.0f);
		CHECK_FALSE(loaded.TransmissionMap.IsValid());
		CHECK(loaded.IOR == 1.5f);
		CHECK(loaded.Thickness == 0.0f);
		CHECK(loaded.AttenuationColor == glm::vec3(1.0f));
		CHECK(loaded.AttenuationDistance == 0.0f);
		CHECK(loaded.Specular == 1.0f); // Documents from before it reflect as the IOR says
		CHECK(defaults.IOR == 1.5f);

		// Drawn as before: no coat, no glass, nothing absorbed.
		const RenderData::MaterialData data = MaterialGPU::Build(*material, [](AssetHandle, uint32_t missingIndex, uint32_t) { return missingIndex; });
		CHECK(data.Flags == 0u);
		CHECK(data.Clearcoat == 0.0f);
		CHECK(data.Transmission == 0.0f);
		CHECK(glm::vec3(data.Absorption) == glm::vec3(0.0f));
		CHECK(data.Absorption.w == 0.04f); // Glass's F0, as every dielectric reflected before IOR set it
		CHECK((MaterialGPU::GetFlags(loaded) & RenderData::c_CullMaterialTransparent) == 0u);
	}

	TEST_CASE("Version 1's packed metallic-roughness map reads as the same texture in both maps")
	{
		const nlohmann::json document = {
			{ "Strata", { { "Format", "Material" }, { "Version", 1 } } },
			{ "Material", { { "MetallicRoughnessMap", "0000000000002001" }, { "OcclusionMap", "0000000000002001" }, { "Roughness", 0.75f } } }
		};
		std::vector<std::string> warnings;
		Ref<Material> material = Material::FromJson(document, nullptr, &warnings);
		REQUIRE(material);
		CHECK(warnings.empty());
		const MaterialProperties& loaded = material->GetProperties();
		CHECK(loaded.RoughnessMap == UUID(0x2001));
		CHECK(loaded.MetallicMap == UUID(0x2001));
		CHECK(loaded.OcclusionMap == UUID(0x2001));
		// glTF's packing: roughness in green, metallic in blue, occlusion in red.
		CHECK(loaded.RoughnessChannel == MaterialChannel::G);
		CHECK(loaded.MetallicChannel == MaterialChannel::B);
		CHECK(loaded.OcclusionChannel == MaterialChannel::R);
		CHECK(loaded.Roughness == 0.75f);
		// The texture is listed once, and what is saved now is version 2 without the packed slot.
		CHECK(material->GetTextureHandles() == std::vector<AssetHandle> { UUID(0x2001) });
		const nlohmann::json saved = material->Serialize();
		CHECK(saved["Strata"]["Version"] == Material::c_FormatVersion);
		CHECK_FALSE(saved["Material"].contains("MetallicRoughnessMap"));
		CHECK(saved["Material"]["RoughnessChannel"] == "G");

		// Version 2 has no packed slot: the name is an unknown property there.
		nlohmann::json current = document;
		current["Strata"]["Version"] = 2;
		warnings.clear();
		Ref<Material> unknown = Material::FromJson(current, nullptr, &warnings);
		REQUIRE(unknown);
		CHECK(warnings.size() == 1);
		CHECK_FALSE(unknown->GetProperties().RoughnessMap.IsValid());

		// A packed slot that names no texture leaves both maps empty; one that is not a handle is a warning.
		nlohmann::json empty = document;
		empty["Material"]["MetallicRoughnessMap"] = "0000000000000000";
		warnings.clear();
		Ref<Material> none = Material::FromJson(empty, nullptr, &warnings);
		REQUIRE(none);
		CHECK(warnings.empty());
		CHECK_FALSE(none->GetProperties().RoughnessMap.IsValid());
		CHECK_FALSE(none->GetProperties().MetallicMap.IsValid());
		empty["Material"]["MetallicRoughnessMap"] = nullptr;
		Ref<Material> null = Material::FromJson(empty, nullptr, &warnings);
		REQUIRE(null);
		CHECK(warnings.empty());
		CHECK_FALSE(null->GetProperties().RoughnessMap.IsValid());
		CHECK_FALSE(null->GetProperties().MetallicMap.IsValid());
		nlohmann::json broken = document;
		broken["Material"]["MetallicRoughnessMap"] = { 1, 2 };
		warnings.clear();
		Ref<Material> brokenMaterial = Material::FromJson(broken, nullptr, &warnings);
		REQUIRE(brokenMaterial);
		CHECK(warnings.size() == 1);
		CHECK_FALSE(brokenMaterial->GetProperties().RoughnessMap.IsValid());
	}

	TEST_CASE("The GPU data names each map and its channel")
	{
		MaterialProperties properties;
		properties.RoughnessMap = UUID(0x3001);
		properties.RoughnessChannel = MaterialChannel::R;
		properties.MetallicMap = UUID(0x3002);
		properties.MetallicChannel = MaterialChannel::A;
		properties.OcclusionChannel = MaterialChannel::B;
		Ref<Material> material = Material::Create(properties);
		const RenderData::MaterialData data = MaterialGPU::Build(*material, [](AssetHandle handle, uint32_t missingIndex, uint32_t)
		{
			return handle.IsValid() ? static_cast<uint32_t>(static_cast<uint64_t>(handle) & 0xFFFFu) : missingIndex;
		});
		CHECK(data.RoughnessMap == 0x3001u);
		CHECK(data.MetallicMap == 0x3002u);
		CHECK(data.OcclusionMap == TextureTable::c_White);
		CHECK(((data.MapChannels >> RenderData::c_MaterialRoughnessChannelShift) & 3u) == 0u);
		CHECK(((data.MapChannels >> RenderData::c_MaterialMetallicChannelShift) & 3u) == 3u);
		CHECK(((data.MapChannels >> RenderData::c_MaterialOcclusionChannelShift) & 3u) == 2u);

		// Without maps every slot is the white texture (sampled once) and the channels are glTF's.
		const RenderData::MaterialData plain = MaterialGPU::Build(*Material::Create(), [](AssetHandle, uint32_t missingIndex, uint32_t) { return missingIndex; });
		CHECK(plain.RoughnessMap == TextureTable::c_White);
		CHECK(plain.MetallicMap == TextureTable::c_White);
		CHECK(plain.OcclusionMap == TextureTable::c_White);
		CHECK(plain.MapChannels == ((1u << RenderData::c_MaterialRoughnessChannelShift) | (2u << RenderData::c_MaterialMetallicChannelShift)));
	}

	TEST_CASE("The clear coat and transmission keep to their ranges")
	{
		const nlohmann::json document = {
			{ "Strata", { { "Format", "Material" }, { "Version", 1 } } },
			{ "Material", {
				{ "Clearcoat", 2.0f }, { "ClearcoatRoughness", -1.0f }, { "Transmission", 1.5f }, { "IOR", 0.5f }, { "Thickness", -2.0f },
				{ "AttenuationDistance", -1.0f }, { "Specular", -1.0f }, { "Ripples", 2.0f }, { "RippleSize", 0.0f }, { "RippleSpeed", -1.0f }
			} }
		};
		std::vector<std::string> warnings;
		Ref<Material> material = Material::FromJson(document, nullptr, &warnings);
		REQUIRE(material);
		CHECK(warnings.empty());
		const MaterialProperties& loaded = material->GetProperties();
		CHECK(loaded.Clearcoat == 1.0f);
		CHECK(loaded.ClearcoatRoughness == 0.0f);
		CHECK(loaded.Transmission == 1.0f);
		CHECK(loaded.IOR == 1.0f);
		CHECK(loaded.Thickness == 0.0f);
		CHECK(loaded.AttenuationDistance == 0.0f);
		CHECK(loaded.Specular == 0.0f);
		CHECK(loaded.Ripples == 1.0f);
		CHECK(loaded.RippleSize > 0.0f);
		CHECK(loaded.RippleSpeed == 0.0f);

		// Values set in code (an importer, a test) are bounded where the GPU data is built.
		MaterialProperties outside;
		outside.Clearcoat = 3.0f;
		outside.Transmission = 2.0f;
		outside.IOR = 0.25f;
		outside.Thickness = -1.0f;
		const RenderData::MaterialData data = MaterialGPU::Build(*Material::Create(outside), [](AssetHandle, uint32_t missingIndex, uint32_t) { return missingIndex; });
		CHECK(data.Clearcoat == 1.0f);
		CHECK(data.Transmission == 1.0f);
		CHECK(data.IOR == 1.0f);
		CHECK(data.Thickness == 0.0f);
	}

	TEST_CASE("The GPU data of a clear coat and of glass")
	{
		const auto missing = [](AssetHandle, uint32_t missingIndex, uint32_t) { return missingIndex; };
		MaterialProperties coated;
		coated.Clearcoat = 0.5f;
		coated.ClearcoatRoughness = 0.25f;
		RenderData::MaterialData data = MaterialGPU::Build(*Material::Create(coated), missing);
		CHECK(data.Flags == RenderData::c_MaterialClearcoat);
		CHECK(data.Clearcoat == 0.5f);
		CHECK(data.ClearcoatRoughness == 0.25f);
		CHECK(data.ClearcoatMap == TextureTable::c_White);
		CHECK(data.ClearcoatRoughnessMap == TextureTable::c_White);
		CHECK(data.ClearcoatNormalMap == TextureTable::c_FlatNormal);
		CHECK(data.TransmissionMap == TextureTable::c_White);

		MaterialProperties glass;
		glass.Transmission = 1.0f;
		glass.IOR = 1.33f;
		glass.Thickness = 0.5f;
		glass.AttenuationColor = { 0.5f, 0.25f, 1.0f };
		glass.AttenuationDistance = 2.0f;
		data = MaterialGPU::Build(*Material::Create(glass), missing);
		CHECK(data.Flags == RenderData::c_MaterialTransmissive);
		CHECK(data.Transmission == 1.0f);
		CHECK(data.IOR == doctest::Approx(1.33f));
		CHECK(data.Thickness == 0.5f);
		// Beer's law: what is left after the distance is the attenuation color.
		for (int channel = 0; channel < 3; channel++)
			CHECK(std::exp(-data.Absorption[channel] * glass.AttenuationDistance) == doctest::Approx(glass.AttenuationColor[channel]));
		CHECK(data.Absorption.w == doctest::Approx(0.02006f).epsilon(0.001)); // Water's F0 from its IOR

		// A channel the color removes entirely still absorbs a finite amount.
		glass.AttenuationColor = { 0.0f, 1.0f, 1.0f };
		CHECK(std::isfinite(MaterialGPU::GetAbsorption(glass).x));
		CHECK(MaterialGPU::GetAbsorption(glass).x > 0.0f);
		glass.AttenuationDistance = 0.0f;
		CHECK(MaterialGPU::GetAbsorption(glass) == glm::vec3(0.0f));

		// Unlit materials have neither, and neither does a material at 0.
		glass.Unlit = true;
		glass.Clearcoat = 1.0f;
		CHECK(MaterialGPU::Build(*Material::Create(glass), missing).Flags == RenderData::c_MaterialUnlit);
		CHECK_FALSE(MaterialGPU::IsTransmissive(glass));
		CHECK_FALSE(MaterialGPU::HasClearcoat(glass));
		CHECK_FALSE(MaterialGPU::IsTransmissive(MaterialProperties {}));
		CHECK_FALSE(MaterialGPU::HasClearcoat(MaterialProperties {}));
		// The culling flag that gives a coated material's draws the pipelines with the coat's code.
		CHECK((MaterialGPU::GetFlags(coated) & RenderData::c_CullMaterialCoated) != 0u);
		CHECK((RenderData::c_CullMaterialViewSpecialized & RenderData::c_CullMaterialCoated) != 0u);
		CHECK((MaterialGPU::GetFlags(coated) & RenderData::c_CullMaterialBoxProjected) == 0u);
		CHECK((MaterialGPU::GetFlags(glass) & RenderData::c_CullMaterialCoated) == 0u);
		CHECK((MaterialGPU::GetFlags(MaterialProperties {}) & RenderData::c_CullMaterialCoated) == 0u);
	}

	TEST_CASE("The dielectric F0 comes from the IOR, 1.5 exactly 0.04")
	{
		// ((n - 1) / (n + 1))^2 with n within [1, 3]; the default 1.5 is the literal 0.04 (the formula's 0.040000003 would move
		// every default material's highlight by a rounding), and values that are not finite fall back to it.
		const auto f0 = [](float ior)
		{
			MaterialProperties properties;
			properties.IOR = ior;
			return MaterialGPU::GetDielectricF0(properties);
		};
		CHECK(MaterialProperties().IOR == 1.5f);
		CHECK(f0(1.5f) == 0.04f);
		CHECK(f0(1.33f) == doctest::Approx(0.02006f).epsilon(1e-5 / 0.02006));
		CHECK(f0(1.0f) == 0.0f);
		CHECK(f0(2.0f) == doctest::Approx(1.0f / 9.0f));
		CHECK(f0(3.0f) == doctest::Approx(0.25f));
		CHECK(f0(5.0f) == doctest::Approx(0.25f)); // Clamped to 3
		CHECK(f0(0.5f) == 0.0f);                   // Clamped to 1
		CHECK(f0(std::numeric_limits<float>::quiet_NaN()) == 0.04f);
		CHECK(f0(std::numeric_limits<float>::infinity()) == 0.04f);
		CHECK(f0(-std::numeric_limits<float>::infinity()) == 0.04f);

		// Build writes it into Absorption.w, which shaders read as the dielectric's F0.
		const MaterialGPU::TextureIndexResolver missing = [](AssetHandle, uint32_t missingIndex, uint32_t) { return missingIndex; };
		MaterialProperties water;
		water.IOR = 1.33f;
		CHECK(MaterialGPU::Build(*Material::Create(water), missing).Absorption.w == f0(1.33f));
		CHECK(MaterialGPU::Build(*Material::Create(MaterialProperties()), missing).Absorption.w == 0.04f);

		// Specular scales it (KHR_materials_specular), at most to 1; the default leaves it bit for bit.
		const auto scaled = [](float ior, float specular)
		{
			MaterialProperties properties;
			properties.IOR = ior;
			properties.Specular = specular;
			return MaterialGPU::GetDielectricF0(properties);
		};
		CHECK(MaterialProperties().Specular == 1.0f);
		CHECK(scaled(1.5f, 1.0f) == 0.04f);
		CHECK(scaled(1.5f, 0.5f) == doctest::Approx(0.02f));
		CHECK(scaled(1.5f, 0.0f) == 0.0f);
		CHECK(scaled(1.33f, 2.0f) == doctest::Approx(2.0f * f0(1.33f)));
		CHECK(scaled(3.0f, 25.0f) == 1.0f);
		CHECK(scaled(1.5f, -1.0f) == 0.0f);
		CHECK(scaled(1.5f, std::numeric_limits<float>::quiet_NaN()) == 0.04f);
		MaterialProperties dull;
		dull.Specular = 0.25f;
		CHECK(MaterialGPU::Build(*Material::Create(dull), missing).Absorption.w == doctest::Approx(0.01f));
		// Stored and read back.
		const Ref<Material> loaded = Material::FromJson(Material::Create(dull)->Serialize());
		REQUIRE(loaded);
		CHECK(loaded->GetProperties().Specular == 0.25f);
	}

	TEST_CASE("The UV projection is stored by name; older documents and unknown names read as Mesh")
	{
		CHECK(Material::c_FormatVersion == 3);
		MaterialProperties properties;
		properties.UVProjection = MaterialUVProjection::BoxObject;
		const nlohmann::json stored = Material::Create(properties)->Serialize();
		CHECK(stored["Strata"]["Version"] == 3);
		CHECK(stored["Material"]["UVProjection"] == "BoxObject");
		CHECK(Material::Create()->Serialize()["Material"]["UVProjection"] == "Mesh");

		// Version 2 had no projection: its documents read as Mesh, without a warning.
		const nlohmann::json version2 = { { "Strata", { { "Format", "Material" }, { "Version", 2 } } }, { "Material", { { "UVTiling", { 4.0f, 4.0f } } } } };
		std::vector<std::string> warnings;
		Ref<Material> old = Material::FromJson(version2, nullptr, &warnings);
		REQUIRE(old);
		CHECK(old->GetProperties().UVProjection == MaterialUVProjection::Mesh);
		CHECK(warnings.empty());

		const nlohmann::json unknown = { { "Strata", { { "Format", "Material" }, { "Version", 3 } } }, { "Material", { { "UVProjection", "Cylinder" } } } };
		Ref<Material> fallback = Material::FromJson(unknown, nullptr, &warnings);
		REQUIRE(fallback);
		CHECK(fallback->GetProperties().UVProjection == MaterialUVProjection::Mesh);
		CHECK(warnings.size() == 1);

		const PropertyInfo* projection = FindProperty(Material::GetPropertyInfos(), "UVProjection");
		REQUIRE(projection);
		CHECK(projection->Type == PropertyType::Enum);
		REQUIRE(projection->EnumValues.size() == 3);
		CHECK(projection->EnumValues[1].GetDisplayName() == "Box (Object)");
		CHECK(projection->EnumValues[2].Name == "BoxWorld");
		CHECK_FALSE(projection->Tooltip.empty());
	}

	TEST_CASE("The GPU data and the culling flags mark the box projections")
	{
		const auto build = [](MaterialUVProjection projection)
		{
			MaterialProperties properties;
			properties.UVProjection = projection;
			return MaterialGPU::Build(*Material::Create(properties), [](AssetHandle, uint32_t missingIndex, uint32_t) { return missingIndex; });
		};
		const uint32_t boxBits = RenderData::c_MaterialBoxObject | RenderData::c_MaterialBoxWorld;
		CHECK((build(MaterialUVProjection::Mesh).Flags & boxBits) == 0u);
		CHECK((build(MaterialUVProjection::BoxObject).Flags & boxBits) == RenderData::c_MaterialBoxObject);
		CHECK((build(MaterialUVProjection::BoxWorld).Flags & boxBits) == RenderData::c_MaterialBoxWorld);

		MaterialProperties properties;
		CHECK((MaterialGPU::GetFlags(properties) & RenderData::c_CullMaterialBoxProjected) == 0u);
		properties.UVProjection = MaterialUVProjection::BoxObject;
		CHECK((MaterialGPU::GetFlags(properties) & RenderData::c_CullMaterialBoxProjected) != 0u);
		properties.UVProjection = MaterialUVProjection::BoxWorld;
		CHECK((MaterialGPU::GetFlags(properties) & RenderData::c_CullMaterialBoxProjected) != 0u);
	}

	TEST_CASE("Box world's camera offset keeps a texel's thousandth 20 kilometers from the origin")
	{
		// The shader's sum (Include/MaterialTextures.slang, GetMaterialUV) in float: the camera-relative position's tiles plus
		// the camera's offset into its tiles, against the point's world position in tiles in double. Within 3 m of a camera near
		// the origin and 20 km from it, at up to 2 tiles per meter of a 1024-texel texture (2048 texels per meter), it lands
		// within a thousandth of a texel, for each of the offset's four parts (the camera's X at the tiling's u, its Y at v, its Z
		// at u and at v); the camera's tiles added in float miss by texels.
		constexpr double c_Texels = 1024.0;
		const auto wrap = [](double difference) { return difference - std::round(difference); };
		struct Part
		{
			int Axis;      // The camera's axis
			int Tiling;    // The tiling's component (0: u, 1: v)
			int Component; // Of the offset
		};
		constexpr std::array<Part, 4> c_Parts = { { { 0, 0, 0 }, { 1, 1, 1 }, { 2, 0, 2 }, { 2, 1, 3 } } };
		const auto worstError = [&](const Part& part, float cameraBase, bool naive)
		{
			double worst = 0.0;
			for (const float tiling : { 0.25f, 1.0f, 1.7f, 2.0f })
			{
				for (const float cameraStep : { 0.375f, -2.125f, 7.5f })
				{
					const float camera = cameraBase + cameraStep;
					glm::vec3 position(0.0f);
					position[part.Axis] = camera;
					glm::vec2 tilings(0.5f, 0.75f);
					tilings[part.Tiling] = tiling;
					const float cameraOffset = MaterialGPU::GetBoxWorldOffset(position, tilings)[part.Component];
					for (float relative = -3.0f; relative <= 3.0f; relative += 0.0625f + 1.0f / 1024.0f)
					{
						const float u = naive ? (relative + camera) * tiling + 0.25f : (relative * tiling + 0.25f) + cameraOffset;
						const double exact = (static_cast<double>(camera) + static_cast<double>(relative)) * static_cast<double>(tiling) + 0.25;
						worst = std::max(worst, std::abs(wrap(static_cast<double>(u) - exact)) * c_Texels);
					}
				}
			}
			return worst;
		};
		for (const Part& part : c_Parts)
		{
			CAPTURE(part.Component);
			const double origin = worstError(part, 0.0f, false);
			const double far = worstError(part, 20'000.0f, false);
			const double farBelow = worstError(part, -20'000.0f, false);
			const double naive = worstError(part, 20'000.0f, true);
			MESSAGE("Offset part ", part.Component, ": worst error near the origin ", origin, " texels; 20 km away ", far, " and ", farBelow,
				"; in float without the offset ", naive);
			CHECK(origin <= 1e-3);
			CHECK(far <= 1e-3);
			CHECK(farBelow <= 1e-3);
			CHECK(naive > 0.1);
		}

		// A fraction always in [0, 1), and 0 for what is not finite.
		const RenderData::BoxWorldOffset offset = MaterialGPU::GetBoxWorldOffset(glm::vec3(-19'999.875f, 3.5f, 12'345.5f), glm::vec2(0.3f, 2.0f));
		for (int component = 0; component < 4; component++)
		{
			CHECK(offset[component] >= 0.0f);
			CHECK(offset[component] < 1.0f);
		}
		CHECK(offset.y == 0.0f);
		CHECK(offset.w == 0.0f);
		const RenderData::BoxWorldOffset infinite = MaterialGPU::GetBoxWorldOffset(glm::vec3(std::numeric_limits<float>::infinity()), glm::vec2(1.0f));
		CHECK(infinite == RenderData::BoxWorldOffset(0.0f));
	}

	TEST_CASE("Material reflection describes every property")
	{
		const std::vector<PropertyInfo>& properties = Material::GetPropertyInfos();
		CHECK(properties.size() == 39);
		for (const char* name : { "RoughnessMap", "MetallicMap", "ClearcoatMap", "ClearcoatRoughnessMap", "ClearcoatNormalMap", "TransmissionMap" })
		{
			const PropertyInfo* map = FindProperty(properties, name);
			REQUIRE(map);
			CHECK(map->Type == PropertyType::Asset);
			CHECK(map->AssetFilter == AssetType::Texture);
		}
		for (const char* name : { "Clearcoat", "ClearcoatRoughness", "Transmission", "IOR", "Specular", "Thickness", "AttenuationColor",
			"AttenuationDistance", "Ripples", "RippleSize", "RippleSpeed", "RippleDirection" })
		{
			const PropertyInfo* property = FindProperty(properties, name);
			REQUIRE(property);
			CHECK_FALSE(property->Tooltip.empty());
		}
		const PropertyInfo* normalMap = FindProperty(properties, "NormalMap");
		REQUIRE(normalMap);
		CHECK(normalMap->Type == PropertyType::Asset);
		CHECK(normalMap->AssetFilter == AssetType::Texture);
		CHECK(FindProperty(properties, "Missing") == nullptr);
		CHECK(FindProperty(properties, "MetallicRoughnessMap") == nullptr);

		// Each map's channel: R, G, B or A, inactive without its map.
		MaterialProperties values;
		for (const auto& [channel, map] : { std::pair<const char*, AssetHandle MaterialProperties::*> { "RoughnessChannel", &MaterialProperties::RoughnessMap },
			{ "MetallicChannel", &MaterialProperties::MetallicMap }, { "OcclusionChannel", &MaterialProperties::OcclusionMap } })
		{
			CAPTURE(channel);
			const PropertyInfo* property = FindProperty(properties, channel);
			REQUIRE(property);
			CHECK(property->Type == PropertyType::Enum);
			REQUIRE(property->EnumValues.size() == 4);
			CHECK(property->EnumValues[3].Name == "A");
			CHECK_FALSE(property->Tooltip.empty());
			values.*map = UUID::Null();
			CHECK_FALSE(property->GetInactiveReason(&values).empty());
			values.*map = UUID(0x4001);
			CHECK(property->GetInactiveReason(&values).empty());
		}

		// Specular scales the dielectric's reflection: nothing to scale on an unlit or an all-metal surface.
		const PropertyInfo* specular = FindProperty(properties, "Specular");
		REQUIRE(specular);
		MaterialProperties surface;
		CHECK(specular->GetInactiveReason(&surface).empty());
		surface.Metallic = 1.0f;
		CHECK_FALSE(specular->GetInactiveReason(&surface).empty());
		surface.MetallicMap = UUID(0x4002);
		CHECK(specular->GetInactiveReason(&surface).empty());
		surface.Unlit = true;
		CHECK_FALSE(specular->GetInactiveReason(&surface).empty());

		// An unlit surface shows no ripples, and without ripples their size, speed and direction do nothing.
		const PropertyInfo* ripples = FindProperty(properties, "Ripples");
		REQUIRE(ripples);
		CHECK_FALSE(ripples->GetInactiveReason(&surface).empty());
		surface.Unlit = false;
		CHECK(ripples->GetInactiveReason(&surface).empty());
		for (const char* name : { "RippleSize", "RippleSpeed", "RippleDirection" })
		{
			CAPTURE(name);
			const PropertyInfo* property = FindProperty(properties, name);
			REQUIRE(property);
			surface.Ripples = 0.0f;
			CHECK_FALSE(property->GetInactiveReason(&surface).empty());
			surface.Ripples = 0.5f;
			CHECK(property->GetInactiveReason(&surface).empty());
		}
	}

	TEST_CASE("The CPU sort key orders the box projection with the pipeline state, above the mesh")
	{
		// Draws sorted by key: every mesh's mesh-projected draws come before any box-projected one, so the CPU path binds the
		// box pipelines once per pass however box and mesh materials mix over meshes.
		std::vector<uint64_t> keys;
		for (uint32_t mesh = 0; mesh < 4; mesh++)
			for (const bool box : { false, true })
				keys.push_back(SceneDrawKey::Make(0, false, false, false, false, box, mesh, 0, 0, mesh));
		std::sort(keys.begin(), keys.end());
		const auto isBox = [](uint64_t key) { return ((key >> SceneDrawKey::c_BoxProjectedShift) & 1u) != 0; };
		CHECK(std::is_partitioned(keys.begin(), keys.end(), [&](uint64_t key) { return !isBox(key); }));
		// The rest of the pipeline state still outranks it, and every field keeps its own value.
		CHECK(SceneDrawKey::Make(0, false, false, false, true, false, 0, 0, 0, 0) > SceneDrawKey::Make(0, false, false, false, false, true, 0, 0, 0, 0));
		const uint64_t key = SceneDrawKey::Make(5, true, true, true, true, true, (1u << SceneDrawKey::c_MeshBits) - 1, SceneDrawKey::c_MaxSubmeshes - 1,
			SceneDrawKey::c_MaxLODs - 1, 0xFFFFu);
		CHECK((key >> SceneDrawKey::c_CascadeShift) == 5u);
		CHECK(isBox(key));
		CHECK(((key >> SceneDrawKey::c_MeshShift) & ((1ull << SceneDrawKey::c_MeshBits) - 1)) == (1u << SceneDrawKey::c_MeshBits) - 1);
		CHECK(((key >> SceneDrawKey::c_SubmeshShift) & ((1ull << SceneDrawKey::c_SubmeshBits) - 1)) == SceneDrawKey::c_MaxSubmeshes - 1);
		CHECK(((key >> SceneDrawKey::c_LODShift) & ((1ull << SceneDrawKey::c_LODBits) - 1)) == SceneDrawKey::c_MaxLODs - 1);
		CHECK((key & 0xFFFFu) == 0xFFFFu);
	}
}
