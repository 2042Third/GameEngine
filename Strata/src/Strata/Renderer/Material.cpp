#include "stpch.h"
#include "Strata/Renderer/Material.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyBuilder.h"
#include "Strata/Reflection/PropertyJson.h"
#include "Strata/Reflection/PropertyOptions.h"
#include "Strata/Renderer/MaterialData.h"

#include <algorithm>

namespace Strata
{

	const std::vector<PropertyInfo>& Material::GetPropertyInfos()
	{
		static const std::vector<PropertyInfo> s_Properties = []()
		{
			std::vector<PropertyInfo> properties;
			auto range = [](float min, float max)
			{
				PropertyOptions options;
				options.Min = min;
				options.Max = max;
				options.Flags = PropertyFlags::Slider;
				return options;
			};
			PropertyOptions color;
			color.Color = true;
			const std::vector<EnumValue> channels = { { "R", 0 }, { "G", 1 }, { "B", 2 }, { "A", 3 } };

			PropertyListBuilder<MaterialProperties>(properties)
				.Property("BaseColor", &MaterialProperties::BaseColor, color)
				.Property("Metallic", &MaterialProperties::Metallic, range(0.0f, 1.0f))
				.Property("Roughness", &MaterialProperties::Roughness, range(0.0f, 1.0f))
				.Property("EmissiveColor", &MaterialProperties::EmissiveColor,
					PropertyOptions { .Tooltip = "Linear color of the emitted light: times Emissive Intensity (and the emissive map) it is luminance in "
						"nits (cd/m\xC2\xB2)", .Color = true })
				.Property("EmissiveIntensity", &MaterialProperties::EmissiveIntensity,
					PropertyOptions { .Tooltip = "Luminance in nits (cd/m\xC2\xB2) emitted where the emissive color is white: a monitor about 200, a lit "
						"sign about 1,000", .Min = 0.0f, .Max = 1.0e6f, .Speed = 0.1f })
				.Property("NormalScale", &MaterialProperties::NormalScale, PropertyOptions { .Min = 0.0f, .Max = 10.0f, .Speed = 0.01f })
				.Property("OcclusionStrength", &MaterialProperties::OcclusionStrength, range(0.0f, 1.0f))
				.EnumProperty("AlphaMode", &MaterialProperties::AlphaMode, { { "Opaque", 0 }, { "Mask", 1 }, { "Blend", 2 } })
				.Property("AlphaCutoff", &MaterialProperties::AlphaCutoff, range(0.0f, 1.0f))
				.Property("DoubleSided", &MaterialProperties::DoubleSided)
				.Property("Unlit", &MaterialProperties::Unlit)
				.EnumProperty("UVProjection", &MaterialProperties::UVProjection,
					{ { "Mesh", 0 }, { "BoxObject", 1, "Box (Object)" }, { "BoxWorld", 2, "Box (World)" } },
					{ .DisplayName = "UV Projection", .Tooltip = "How the textures lie on a surface. Mesh: the mesh's texture coordinates. Box (Object): in "
						"meters along the entity's own axes from its center, scaled with it, so a 10 m wall shows ten times the tiles of a 1 m cube and "
						"the texture moves and turns with the entity (pieces that move or turn). Box (World): in the world's meters along its axes, so "
						"static blocks side by side continue each other's texture and it stays put while a block is resized; on a turned wall it "
						"stretches. Box projections suit blocks, walls and floors; round shapes show where the axis changes, and slopes stretch "
						"the texture up to 1.4 times. Skinned meshes keep their texture coordinates" })
				.Property("UVTiling", &MaterialProperties::UVTiling,
					PropertyOptions { .Tooltip = "How often the textures repeat: across the mesh's texture coordinates (Mesh), or per meter (the Box "
						"projections): for a texture made to cover S meters, 1/S (a 2 m brick texture: 0.5). Switching the projection keeps the number, "
						"so set it again", .Speed = 0.01f })
				.Property("UVOffset", &MaterialProperties::UVOffset, PropertyOptions { .Tooltip = "Moves the textures, in tiles", .Speed = 0.01f })
				.AssetProperty("BaseColorMap", &MaterialProperties::BaseColorMap, AssetType::Texture)
				.AssetProperty("RoughnessMap", &MaterialProperties::RoughnessMap, AssetType::Texture,
					{ .Tooltip = "Roughness map (times Roughness), read from Roughness Channel: a grayscale roughness map as texture libraries ship "
						"it, or a packed map (glTF's metallic-roughness, ARM, ORM: roughness in green)" })
				.EnumProperty("RoughnessChannel", &MaterialProperties::RoughnessChannel, channels,
					{ .Tooltip = "The channel of the roughness map that holds roughness: green in packed maps; a grayscale map reads the same in every "
						"channel" })
				.AssetProperty("MetallicMap", &MaterialProperties::MetallicMap, AssetType::Texture,
					{ .Tooltip = "Metallic map (times Metallic), read from Metallic Channel: a grayscale metalness map, or a packed map (glTF's "
						"metallic-roughness, ARM, ORM: metallic in blue). Metallic stays 0 without a metallic map unless the Metallic value is raised" })
				.EnumProperty("MetallicChannel", &MaterialProperties::MetallicChannel, channels,
					{ .Tooltip = "The channel of the metallic map that holds metalness: blue in packed maps; a grayscale map reads the same in every "
						"channel" })
				.AssetProperty("NormalMap", &MaterialProperties::NormalMap, AssetType::Texture)
				.AssetProperty("OcclusionMap", &MaterialProperties::OcclusionMap, AssetType::Texture,
					{ .Tooltip = "Ambient occlusion map, read from Occlusion Channel: a grayscale AO map, or a packed map (ARM, ORM: occlusion in "
						"red)" })
				.EnumProperty("OcclusionChannel", &MaterialProperties::OcclusionChannel, channels,
					{ .Tooltip = "The channel of the occlusion map that holds occlusion: red in packed maps; a grayscale map reads the same in every "
						"channel" })
				.AssetProperty("EmissiveMap", &MaterialProperties::EmissiveMap, AssetType::Texture)
				.Property("Clearcoat", &MaterialProperties::Clearcoat,
					WithTooltip(range(0.0f, 1.0f), "Strength of a clear coat over the base: a second specular layer, as on car paint or varnished "
						"wood; the light it reflects no longer reaches the base"))
				.Property("ClearcoatRoughness", &MaterialProperties::ClearcoatRoughness,
					WithTooltip(range(0.0f, 1.0f), "Perceptual roughness of the clear coat"))
				.AssetProperty("ClearcoatMap", &MaterialProperties::ClearcoatMap, AssetType::Texture,
					{ .Tooltip = "Clear coat strength map: red = strength (times Clearcoat)" })
				.AssetProperty("ClearcoatRoughnessMap", &MaterialProperties::ClearcoatRoughnessMap, AssetType::Texture,
					{ .DisplayName = "Clearcoat Rough Map", .Tooltip = "Clear coat roughness map: green = roughness (times Clearcoat Roughness)" })
				.AssetProperty("ClearcoatNormalMap", &MaterialProperties::ClearcoatNormalMap, AssetType::Texture,
					{ .Tooltip = "Tangent-space normal map of the clear coat (without one the coat follows the mesh's own normal)" })
				.Property("Transmission", &MaterialProperties::Transmission,
					WithTooltip(range(0.0f, 1.0f), "Share of light passing through the surface (glass, water): a transmissive material is drawn "
						"as glass, which shows what lies behind it refracted and tinted by the base color"))
				.AssetProperty("TransmissionMap", &MaterialProperties::TransmissionMap, AssetType::Texture,
					{ .Tooltip = "Transmission map: red = transmission (times Transmission)" })
				.Property("IOR", &MaterialProperties::IOR,
					PropertyOptions { .DisplayName = "IOR", .Tooltip = "Index of refraction: how much light bends entering the surface, and how much "
						"a dielectric reflects head-on: water 1.33 reflects 2%, glass 1.5 4%, diamond 2.42 17%; 1 reflects nothing", .Min = 1.0f, .Max = 3.0f,
						.Speed = 0.01f })
				.Property("Specular", &MaterialProperties::Specular,
					PropertyOptions { .Tooltip = "Scales how much a dielectric reflects head-on, from what its IOR gives (1: the IOR's; 0: no "
						"head-on reflection; 2: twice); metals reflect their base color. Blender's Specular IOR Level times 2 (its 0.5 is 1 here); "
						"grazing angles keep their full reflection", .Min = 0.0f, .Max = 25.0f, .Speed = 0.01f })
				.Property("Thickness", &MaterialProperties::Thickness,
					PropertyOptions { .Tooltip = "Thickness of the volume behind a transmissive surface, in the mesh's units along its normal (1: "
						"a whole built-in cube, however scaled): how far what lies behind it is displaced and how much the volume absorbs (0: a thin "
						"wall)", .Min = 0.0f, .Max = 1000.0f, .Speed = 0.01f })
				.Property("AttenuationColor", &MaterialProperties::AttenuationColor,
					PropertyOptions { .Tooltip = "Color white light takes after traveling Attenuation Distance through a transmissive volume",
						.Color = true })
				.Property("AttenuationDistance", &MaterialProperties::AttenuationDistance,
					PropertyOptions { .Tooltip = "World units after which light in a transmissive volume has the attenuation color (0: the volume "
						"absorbs nothing)", .Min = 0.0f, .Max = c_Unbounded, .Speed = 0.01f })
				.Section("Ripples") // Water's own: the Inspector heads them
				.Property("Ripples", &MaterialProperties::Ripples,
					WithTooltip(range(0.0f, 1.0f), "Moving ripples, for water: how steep they are (0: none, 0.1 a pond, 0.2 a breeze, 0.5 a windy lake, 1 as steep as it goes). "
						"Light and reflections bend with them; the surface itself stays flat. They run while the game does, and stand still in the edited "
						"scene and while paused. They lie on the world's level plane, so steep surfaces show none"))
				.Property("RippleSize", &MaterialProperties::RippleSize,
					PropertyOptions { .Tooltip = "Length of the longest ripples in meters, whatever the entity's scale; shorter ones run among them, down to a "
						"sixteenth. A puddle 0.3, a pond 1, a lake 2 to 5", .Min = 0.01f, .Max = 100.0f, .Speed = 0.01f })
				.Property("RippleSpeed", &MaterialProperties::RippleSpeed,
					PropertyOptions { .Tooltip = "How fast they run, times real water's speed: 1 as waves of their length do (a 1 m wave 1.25 m/s, short ones "
						"slower), 0 stands still. Press Play to see them run", .Min = 0.0f, .Max = 10.0f, .Speed = 0.01f })
				.Property("RippleDirection", &MaterialProperties::RippleDirection,
					PropertyOptions { .Tooltip = "The way the wind drives them, in degrees about the up axis: 0 toward +X (red), 90 toward -Z", .Min = -360.0f,
						.Max = 360.0f, .Speed = 1.0f });

			// Specular scales the dielectric's reflection only: an unlit material reflects nothing, and a fully metallic one without
			// a metallic map is all metal.
			for (PropertyInfo& property : properties)
			{
				if (property.Name != "Specular")
					continue;
				property.InactiveReason = [](const void* material)
				{
					const MaterialProperties& values = *static_cast<const MaterialProperties*>(material);
					if (values.Unlit)
						return std::string("Unlit materials reflect no light");
					if (values.Metallic >= 1.0f && !values.MetallicMap.IsValid())
						return std::string("A fully metallic surface reflects its base color: Specular scales only what is not metal");
					return std::string();
				};
			}
			for (PropertyInfo& property : properties)
			{
				if (!property.Name.starts_with("Ripple"))
					continue;
				const bool amount = property.Name == "Ripples";
				property.InactiveReason = [amount](const void* material)
				{
					const MaterialProperties& values = *static_cast<const MaterialProperties*>(material);
					if (values.Unlit)
						return std::string("Unlit materials show no light, nor how ripples bend it");
					return amount || values.Ripples > 0.0f ? std::string() : std::string("Ripples is 0");
				};
			}
			// A channel has nothing to read without its map.
			const std::pair<const char*, AssetHandle MaterialProperties::*> channelMaps[] = { { "RoughnessChannel", &MaterialProperties::RoughnessMap },
				{ "MetallicChannel", &MaterialProperties::MetallicMap }, { "OcclusionChannel", &MaterialProperties::OcclusionMap } };
			for (const auto& [name, map] : channelMaps)
			{
				for (PropertyInfo& property : properties)
				{
					if (property.Name == name)
					{
						property.InactiveReason = [map](const void* material)
						{
							return (static_cast<const MaterialProperties*>(material)->*map).IsValid() ? std::string() : std::string("No map to read it from");
						};
					}
				}
			}
			return properties;
		}();
		return s_Properties;
	}

	Ref<Material> Material::Create(const MaterialProperties& properties)
	{
		Ref<Material> material(new Material());
		material->m_Properties = properties;
		return material;
	}

	nlohmann::json Material::Serialize() const
	{
		nlohmann::json properties = nlohmann::json::object();
		for (const PropertyInfo& property : GetPropertyInfos())
			properties[property.Name] = PropertyValueToJson(property, property.GetValue(&m_Properties));

		nlohmann::json json;
		json["Strata"] = { { "Format", "Material" }, { "Version", c_FormatVersion } };
		json["Material"] = properties;
		return json;
	}

	Ref<Material> Material::FromJson(const nlohmann::json& json, std::string* outError, std::vector<std::string>* outWarnings)
	{
		auto fail = [outError](const std::string& message) -> Ref<Material>
		{
			if (outError)
				*outError = message;
			return nullptr;
		};

		const nlohmann::json* header = JsonUtils::Find(json, "Strata");
		if (!header || JsonUtils::GetString(*header, "Format") != "Material")
			return fail("Not a Strata material document");
		const uint64_t version = JsonUtils::GetUInt(*header, "Version", 0);
		if (version == 0 || version > c_FormatVersion)
			return fail(fmt::format("Unsupported material version {}", version));

		const nlohmann::json* properties = JsonUtils::Find(json, "Material");
		if (!properties || !properties->is_object())
			return fail("Material document has no 'Material' object");

		Ref<Material> material = Create();
		for (const auto& [key, value] : properties->items())
		{
			// Version 1's packed map: roughness in its green channel, metallic in its blue one (the maps' default channels).
			if (version == 1 && key == "MetallicRoughnessMap")
			{
				const std::optional<UUID> packed = value.is_null() ? std::optional<UUID>(UUID::Null()) : UUIDFromJson(value);
				if (packed)
				{
					material->m_Properties.RoughnessMap = *packed;
					material->m_Properties.MetallicMap = *packed;
				}
				else if (outWarnings)
				{
					outWarnings->push_back(fmt::format("MetallicRoughnessMap: {} is not an asset handle", value.dump()));
				}
				continue;
			}
			const PropertyInfo* property = FindProperty(GetPropertyInfos(), key);
			std::string error;
			if (!property)
				error = fmt::format("Unknown material property '{}'", key);
			else if (std::optional<PropertyValue> parsed = PropertyValueFromJson(*property, value, &error); parsed && property->SetValue(&material->m_Properties, *parsed, &error))
				continue;

			if (outWarnings)
				outWarnings->push_back(error);
		}
		return material;
	}

	Ref<Material> Material::Deserialize(std::span<const uint8_t> data, std::string* outError)
	{
		std::optional<nlohmann::json> json = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), outError);
		if (!json)
			return nullptr;

		std::vector<std::string> warnings;
		Ref<Material> material = FromJson(*json, outError, &warnings);
		for (const std::string& warning : warnings)
			ST_CORE_WARN("Material: {}", warning);
		return material;
	}

	AssetFinalizeResult Material::FinalizeOnMainThread(const AssetFinalizeContext& context)
	{
		// Textures the manager prefetched with the material are on their way (AssetManagerBase::GetDependencies); a material
		// that was requested asks for the others itself: those of managers that know no dependencies (version 1 packs), and
		// those no prefetch started (the budgets had no room for them then, or they were dropped on arrival). A material that
		// arrives only prefetched asks for nothing: its textures would load outside the room its prefetch was allowed (and
		// requests make room by evicting), for a material nothing may ever use.
		if (context.Manager && !context.Prefetched)
		{
			for (AssetHandle texture : GetTextureHandles())
			{
				if (context.Manager->GetAssetState(texture) == AssetState::Unloaded)
					context.Manager->RequestLoad(texture, AssetPriority::Normal);
			}
		}
		return AssetFinalizeResult::Done;
	}

	std::vector<AssetHandle> Material::GetTextureHandles() const
	{
		std::vector<AssetHandle> textures;
		for (AssetHandle handle : MaterialGPU::GetTextureMaps(m_Properties))
		{
			if (handle.IsValid() && std::find(textures.begin(), textures.end(), handle) == textures.end())
				textures.push_back(handle);
		}
		return textures;
	}

}
