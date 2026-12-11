#include "Editor/AssetEdit.h"

#include "Editor/CommandUtils.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Texture.h>

#include <algorithm>

namespace Strata
{

	namespace
	{

		std::span<const uint8_t> AsBytes(const std::string& text)
		{
			return { reinterpret_cast<const uint8_t*>(text.data()), text.size() };
		}

		// The document read as the asset's type loader reads it: the object the manager would publish.
		Ref<Asset> LoadDocument(const EditorAssetManager& assets, AssetHandle handle, std::span<const uint8_t> document, std::string* outError)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(handle);
			if (!metadata)
			{
				if (outError)
					*outError = fmt::format("Unknown asset {}", handle.ToString());
				return nullptr;
			}
			const AssetLoadFunction* loader = AssetLoaderRegistry::Find(metadata->Type);
			if (!loader)
			{
				if (outError)
					*outError = fmt::format("No loader for asset type {}", AssetTypeToString(metadata->Type));
				return nullptr;
			}
			AssetLoadData data(document);
			std::string error;
			Ref<Asset> asset = (*loader)(*metadata, data, &error);
			if (!asset && outError)
				*outError = fmt::format("Invalid {} data: {}", AssetTypeToString(metadata->Type), error.empty() ? std::string("the loader returned nothing") : error);
			return asset;
		}

		const PropertyInfo* FindMaterialProperty(std::string_view name)
		{
			const std::vector<PropertyInfo>& properties = Material::GetPropertyInfos();
			const auto it = std::find_if(properties.begin(), properties.end(), [name](const PropertyInfo& property) { return property.Name == name; });
			return it != properties.end() ? &*it : nullptr;
		}

	}

	namespace AssetEdit
	{

		bool ReadDocument(const EditorAssetManager& assets, AssetHandle handle, std::vector<uint8_t>& outDocument, std::string* outError)
		{
			auto fail = [outError](std::string message)
			{
				if (outError)
					*outError = std::move(message);
				return false;
			};

			const std::optional<AssetMetadata> metadata = assets.GetMetadata(handle);
			if (!metadata)
				return fail(fmt::format("Unknown asset {}", handle.ToString()));
			if (metadata->IsBuiltin() || metadata->IsSubAsset() || GetNativeAssetExtension(metadata->Type).empty())
				return fail(fmt::format("'{}' is not a document of the project (a material, prefab, scene or animation controller file)", metadata->Name));
			const std::filesystem::path path = assets.GetAbsolutePath(handle);
			if (path.empty())
				return fail(fmt::format("'{}' has no file in the project", metadata->Name));
			std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(path);
			if (!bytes)
				return fail(fmt::format("Could not read '{}'", FileSystem::ToUTF8(path)));
			outDocument = std::move(*bytes);
			return true;
		}

		bool ApplyDocument(EditorAssetManager& assets, AssetHandle handle, std::span<const uint8_t> document, std::string* outError)
		{
			// The object first: a document the loader rejects changes neither the file nor what is loaded.
			Ref<Asset> asset = LoadDocument(assets, handle, document, outError);
			if (!asset)
				return false;
			if (!assets.SaveNativeAsset(handle, document, false, outError))
				return false;
			// An unloaded asset reads the new file when it is next requested.
			if (assets.GetAssetState(handle) == AssetState::Unloaded)
				return true;
			std::string error;
			if (!assets.ReplaceLoadedAsset(handle, asset, &error))
			{
				// The file holds the change: the loaded copy follows it through a reload.
				ST_WARN("Asset {} was saved, but could not be updated at once ({}); it is reloaded", handle.ToString(), error);
				assets.ReloadAsset(handle);
			}
			return true;
		}

		bool PreviewDocument(EditorAssetManager& assets, AssetHandle handle, std::span<const uint8_t> document, std::string* outError)
		{
			Ref<Asset> asset = LoadDocument(assets, handle, document, outError);
			return asset && assets.ReplaceLoadedAsset(handle, asset, outError);
		}

		std::string ListMaterialProperties()
		{
			std::string names;
			for (const PropertyInfo& property : Material::GetPropertyInfos())
				names += (names.empty() ? "" : ", ") + property.Name;
			return names;
		}

		std::optional<std::string> BuildMaterialDocument(const nlohmann::json& base, const nlohmann::json* properties, std::string* outError,
			EditorCommandError* outErrorKind)
		{
			auto fail = [outError, outErrorKind](std::string message) -> std::optional<std::string>
			{
				if (outError)
					*outError = std::move(message);
				if (outErrorKind)
					*outErrorKind = EditorCommandError::InvalidParameters;
				return std::nullopt;
			};

			nlohmann::json document = base;
			if (properties)
			{
				if (!properties->is_object())
					return fail("Material properties must be an object of the form {\"PropertyName\": value}");
				// glTF's packed map, as version 1 documents had it: roughness in green, metallic in blue.
				nlohmann::json values = *properties;
				if (const auto packed = values.find("MetallicRoughnessMap"); packed != values.end())
				{
					if (values.contains("RoughnessMap") || values.contains("MetallicMap"))
						return fail("MetallicRoughnessMap sets RoughnessMap and MetallicMap: give either it or them");
					const nlohmann::json map = *packed;
					values.erase(packed);
					values["RoughnessMap"] = map;
					values["MetallicMap"] = map;
					values["RoughnessChannel"] = "G";
					values["MetallicChannel"] = "B";
				}
				// A map given to a material without one sets its factor to 1 (unless the factor is given too): a texture
				// library's map then reads as it is, as a texture linked to an input does in Blender.
				const nlohmann::json* before = JsonUtils::Find(base, "Material");
				for (const auto& [map, factor] : { std::pair<const char*, const char*> { "RoughnessMap", "Roughness" }, { "MetallicMap", "Metallic" } })
				{
					const auto given = values.find(map);
					if (given == values.end() || values.contains(factor))
						continue;
					// A path names a texture as a handle does; the null handle (or null) clears the map.
					const std::optional<UUID> givenHandle = UUIDFromJson(*given);
					const nlohmann::json* previous = before ? JsonUtils::Find(*before, map) : nullptr;
					const std::optional<UUID> previousHandle = previous ? UUIDFromJson(*previous) : std::nullopt;
					if ((givenHandle && !givenHandle->IsValid()) || (previousHandle && previousHandle->IsValid()))
						continue;
					values[factor] = 1.0f;
				}
				for (const auto& [name, value] : values.items())
				{
					const PropertyInfo* property = FindMaterialProperty(name);
					if (!property)
						return fail(fmt::format("Unknown material property '{}' (properties: {}; material.get describes them)", name, ListMaterialProperties()));
					// Texture maps take an asset by handle or path, as component asset properties do, and must name one of their
					// type; null (or the null handle) clears them.
					const std::optional<UUID> reference = value.is_null() ? std::optional<UUID>(UUID::Null()) : UUIDFromJson(value);
					if (property->Type == PropertyType::Asset && !(reference && !reference->IsValid()))
					{
						const std::optional<CommandUtils::FoundAsset> asset = value.is_string() ? CommandUtils::FindAsset(value.get<std::string>())
							: (reference ? CommandUtils::FindAsset(reference->ToString()) : std::nullopt);
						if (!asset)
							return fail(fmt::format("{}: no asset {}", name, value.dump()));
						if (property->AssetFilter != AssetType::None && asset->Type != property->AssetFilter)
						{
							return fail(fmt::format("{}: {} is a {}, not a {}", name, value.dump(), AssetTypeToString(asset->Type),
								AssetTypeToString(property->AssetFilter)));
						}
						document["Material"][name] = UUIDToJson(asset->Handle);
						continue;
					}
					// Out of the property's range: refused, not clamped (the material editor clamps as it drags).
					std::string rangeError;
					if (const std::optional<PropertyValue> parsed = PropertyValueFromJson(*property, value); parsed && !property->IsInRange(*parsed, &rangeError))
						return fail(fmt::format("{} {}", name, rangeError));
					document["Material"][name] = value;
				}
			}
			std::string error;
			std::vector<std::string> warnings;
			Ref<Material> material = Material::FromJson(document, &error, &warnings);
			if (!material)
				return fail(error);
			// The loader skips invalid values with a warning; an edit that would lose a value is refused instead.
			if (!warnings.empty())
				return fail(warnings.front());
			return JsonUtils::Dump(material->Serialize(), 1, '\t') + "\n";
		}

		bool SetMaterialProperties(EditorContext& context, AssetHandle material, const nlohmann::json& properties, const MaterialEdit& edit,
			std::string* outError, EditorCommandError* outErrorKind)
		{
			auto fail = [outError, outErrorKind](std::string message, EditorCommandError kind)
			{
				if (outError)
					*outError = std::move(message);
				if (outErrorKind)
					*outErrorKind = kind;
				return false;
			};

			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return fail("No project is open (project.open or project.create)", EditorCommandError::Failed);
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(material);
			if (!metadata || metadata->Type != AssetType::Material)
				return fail(fmt::format("{} is not a material of the project", material.ToString()), EditorCommandError::InvalidParameters);
			if (metadata->IsBuiltin())
			{
				return fail(fmt::format("'{}' is built in and cannot be changed; make a material of the project (material.create) instead", metadata->Name),
					EditorCommandError::Failed);
			}
			if (metadata->IsSubAsset())
			{
				return fail(fmt::format("'{}' is imported with its model and cannot be changed; make a material of the project (material.create) instead",
					metadata->Name), EditorCommandError::Failed);
			}

			// The loaded material, with what earlier previews changed.
			Ref<Asset> loaded = assets->LoadAssetSync(material);
			if (!loaded || loaded->GetType() != AssetType::Material)
				return fail(fmt::format("Loading the material failed: {}", assets->GetAssetError(material)), EditorCommandError::Failed);
			std::string error;
			EditorCommandError kind = EditorCommandError::Failed;
			const std::optional<std::string> document = BuildMaterialDocument(std::static_pointer_cast<Material>(loaded)->Serialize(), &properties, &error, &kind);
			if (!document)
				return fail(error, kind);

			if (edit.Preview)
			{
				if (!PreviewDocument(*assets, material, AsBytes(*document), &error))
					return fail(error, EditorCommandError::Failed);
				return true;
			}

			std::vector<uint8_t> before;
			if (!ReadDocument(*assets, material, before, &error))
				return fail(error, EditorCommandError::Failed);
			std::vector<uint8_t> after(document->begin(), document->end());
			// Also when the document is unchanged: a preview that returned to the saved values is replaced by the saved material.
			if (!ApplyDocument(*assets, material, after, &error))
				return fail(error, EditorCommandError::Failed);
			if (before == after)
				return true;

			std::string name = fmt::format("Edit Material {}", metadata->Name);
			if (properties.size() == 1)
			{
				if (const PropertyInfo* property = FindMaterialProperty(properties.begin().key()))
					name = fmt::format("Edit {} {}", metadata->Name, property->DisplayName);
			}
			context.GetUndoStack().Record(CreateScope<AssetDocumentAction>(*assets, material, std::move(name), std::move(before), std::move(after), edit.MergeKey));
			return true;
		}

		bool SetMaterialProperty(EditorContext& context, AssetHandle material, const PropertyInfo& property, const PropertyValue& value, bool preview,
			std::string* outError)
		{
			MaterialEdit edit;
			edit.Preview = preview;
			if (!preview)
				edit.MergeKey = fmt::format("Material/{}/{}", material.ToString(), property.Name);
			const nlohmann::json properties = { { property.Name, PropertyValueToJson(property, value) } };
			return SetMaterialProperties(context, material, properties, edit, outError);
		}

		bool IsMaterialSaved(EditorAssetManager& assets, AssetHandle material)
		{
			std::vector<uint8_t> document;
			if (assets.GetAssetState(material) != AssetState::Ready || !ReadDocument(assets, material, document))
				return true; // Nothing loaded differs from the file, or there is no file to differ from
			const std::optional<nlohmann::json> json = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(document.data()), document.size()));
			Ref<Material> saved = json ? Material::FromJson(*json) : nullptr;
			Ref<Asset> loaded = assets.GetAsset(material);
			if (!saved || !loaded || loaded->GetType() != AssetType::Material)
				return true;
			return std::static_pointer_cast<Material>(loaded)->Serialize() == saved->Serialize();
		}

		std::vector<TextureUsageMismatch> FindTextureUsageMismatches(EditorContext& context, const MaterialProperties& properties)
		{
			std::vector<TextureUsageMismatch> mismatches;
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return mismatches;
			const struct
			{
				const char* Property;
				AssetHandle Texture;
				TextureUsage Expected;
				bool ColorSlot; // Reads color: only normal maps and data there are mistakes
			} slots[] = {
				{ "BaseColorMap", properties.BaseColorMap, TextureUsage::Color, true },
				{ "RoughnessMap", properties.RoughnessMap, TextureUsage::Data, false },
				{ "MetallicMap", properties.MetallicMap, TextureUsage::Data, false },
				{ "NormalMap", properties.NormalMap, TextureUsage::NormalMap, false },
				{ "OcclusionMap", properties.OcclusionMap, TextureUsage::Data, false },
				{ "EmissiveMap", properties.EmissiveMap, TextureUsage::Color, true },
				{ "ClearcoatMap", properties.ClearcoatMap, TextureUsage::Data, false },
				{ "ClearcoatRoughnessMap", properties.ClearcoatRoughnessMap, TextureUsage::Data, false },
				{ "ClearcoatNormalMap", properties.ClearcoatNormalMap, TextureUsage::NormalMap, false },
				{ "TransmissionMap", properties.TransmissionMap, TextureUsage::Data, false } };
			for (const auto& slot : slots)
			{
				if (!slot.Texture.IsValid())
					continue;
				// Textures a model's import made got their usage from the slot their material uses them in.
				const std::optional<AssetMetadata> metadata = assets->GetMetadata(slot.Texture);
				if (!metadata || metadata->Type != AssetType::Texture || metadata->IsSubAsset() || metadata->IsBuiltin())
					continue;
				const nlohmann::json settings = assets->GetImportSettings(slot.Texture);
				const TextureUsage usage = TextureImportSettings::FromJson(settings).Usage;
				const bool mismatch = slot.ColorSlot ? usage == TextureUsage::NormalMap || usage == TextureUsage::Data : usage != slot.Expected;
				if (mismatch)
					mismatches.push_back(TextureUsageMismatch { slot.Property, slot.Texture, usage, slot.Expected });
			}
			return mismatches;
		}

		std::string DescribeTextureUsageMismatch(EditorContext& context, const TextureUsageMismatch& mismatch)
		{
			const EditorAssetManager* assets = context.GetAssetManager();
			const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(mismatch.Texture) : std::nullopt;
			const std::string name = metadata ? FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).stem()) : mismatch.Texture.ToString();
			const char* consequence = "it will be read wrongly";
			if (mismatch.Expected == TextureUsage::NormalMap)
				consequence = "its normals will be wrong";
			else if (mismatch.Expected == TextureUsage::Data)
				consequence = "its values will be sRGB-decoded";
			else if (mismatch.Usage == TextureUsage::NormalMap)
				consequence = "its colors will be wrong";
			return fmt::format("{} is imported as {}: {}", name, TextureUsageToString(mismatch.Usage), consequence);
		}

		nlohmann::json DescribeTextureUsageMismatches(EditorContext& context, const std::vector<TextureUsageMismatch>& mismatches)
		{
			nlohmann::json warnings = nlohmann::json::array();
			for (const TextureUsageMismatch& mismatch : mismatches)
			{
				warnings.push_back({
					{ "kind", "usage" },
					{ "property", mismatch.Property },
					{ "texture", UUIDToJson(mismatch.Texture) },
					{ "usage", TextureUsageToString(mismatch.Usage) },
					{ "expected", TextureUsageToString(mismatch.Expected) },
					{ "message", DescribeTextureUsageMismatch(context, mismatch) },
					{ "fix", { { "command", "asset.setImportSettings" },
						{ "parameters", { { "asset", UUIDToJson(mismatch.Texture) }, { "settings", { { "Usage", TextureUsageToString(mismatch.Expected) } } } } } } } });
			}
			return warnings;
		}

		GrayscaleSharedMapCheck FindGrayscaleSharedMaps(AssetManagerBase& assets, const MaterialProperties& properties)
		{
			GrayscaleSharedMapCheck check;
			const std::pair<const char*, AssetHandle> maps[] = { { "RoughnessMap", properties.RoughnessMap }, { "MetallicMap", properties.MetallicMap },
				{ "OcclusionMap", properties.OcclusionMap } };
			for (size_t index = 0; index < std::size(maps); index++)
			{
				const AssetHandle texture = maps[index].second;
				// Each texture once, from the first map that names it.
				if (!texture.IsValid() || std::any_of(maps, maps + index, [texture](const auto& earlier) { return earlier.second == texture; }))
					continue;
				GrayscaleSharedMap shared;
				shared.Texture = texture;
				for (size_t other = index; other < std::size(maps); other++)
				{
					if (maps[other].second == texture)
						shared.Properties.push_back(maps[other].first);
				}
				if (shared.Properties.size() < 2)
					continue;
				const AssetState state = assets.GetAssetState(texture);
				if (state == AssetState::Failed)
					continue;
				const Ref<Texture> loaded = state == AssetState::Ready ? assets.PeekLoadedAsset<Texture>(texture) : nullptr;
				if (!loaded)
				{
					assets.RequestLoad(texture, AssetPriority::Normal);
					check.Pending.push_back(texture);
					continue;
				}
				if (!loaded->GetSpecification().Grayscale)
					continue;
				// The map its name says it is for (texture libraries name single maps "_rough", "_metal", "_ao"...).
				shared.Keep = shared.Properties.front();
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(texture);
				const std::vector<std::string> tokens = metadata ? TextureImportSettings::GetNameTokens(FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).stem()))
					: std::vector<std::string> {};
				auto named = [&tokens](std::initializer_list<std::string_view> names)
				{
					return std::any_of(tokens.begin(), tokens.end(), [names](const std::string& token)
					{
						return std::find(names.begin(), names.end(), std::string_view(token)) != names.end();
					});
				};
				const char* hinted = named({ "metal", "metallic", "metalness", "met" }) ? "MetallicMap"
					: named({ "ao", "occlusion", "ambientocclusion", "occ" }) ? "OcclusionMap"
					: named({ "rough", "roughness", "rgh" }) ? "RoughnessMap" : nullptr;
				if (hinted && std::find(shared.Properties.begin(), shared.Properties.end(), hinted) != shared.Properties.end())
					shared.Keep = hinted;
				check.Maps.push_back(std::move(shared));
			}
			return check;
		}

		std::string DescribeGrayscaleSharedMap(EditorContext& context, const GrayscaleSharedMap& map)
		{
			const EditorAssetManager* assets = context.GetAssetManager();
			const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(map.Texture) : std::nullopt;
			const std::string name = metadata ? FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).stem()) : map.Texture.ToString();
			auto displayName = [](const std::string& property)
			{
				const PropertyInfo* info = FindMaterialProperty(property);
				return info ? info->DisplayName : property;
			};
			std::string slots;
			for (size_t index = 0; index < map.Properties.size(); index++)
				slots += (index == 0 ? "" : index + 1 == map.Properties.size() ? " and " : ", ") + displayName(map.Properties[index]);
			const bool metallic = std::find(map.Properties.begin(), map.Properties.end(), "MetallicMap") != map.Properties.end();
			const std::string consequence = metallic && map.Keep != "MetallicMap" ? " (its values read as metalness too)" : "";
			return fmt::format("{} is a grayscale image in {}: each reads the same values, as if it were a packed map{}; keep it only in {}", name, slots,
				consequence, displayName(map.Keep));
		}

		nlohmann::json DescribeGrayscaleSharedMaps(EditorContext& context, AssetHandle material, const std::vector<GrayscaleSharedMap>& maps)
		{
			nlohmann::json warnings = nlohmann::json::array();
			for (const GrayscaleSharedMap& map : maps)
			{
				nlohmann::json cleared = nlohmann::json::object();
				std::string first;
				for (const std::string& property : map.Properties)
				{
					if (property == map.Keep)
						continue;
					cleared[property] = nullptr;
					if (first.empty())
						first = property;
				}
				warnings.push_back({
					{ "kind", "grayscaleShared" },
					{ "property", first },
					{ "properties", map.Properties },
					{ "texture", UUIDToJson(map.Texture) },
					{ "keep", map.Keep },
					{ "message", DescribeGrayscaleSharedMap(context, map) },
					{ "fix", { { "command", "material.set" }, { "parameters", { { "material", UUIDToJson(material) }, { "properties", std::move(cleared) } } } } } });
			}
			return warnings;
		}

		std::optional<std::string> BuildControllerDocument(const AnimationControllerData& data, std::string* outError)
		{
			Ref<AnimationController> controller = AnimationController::Create(data, outError);
			if (!controller)
				return std::nullopt;
			return JsonUtils::Dump(controller->Serialize(), 1, '\t') + "\n";
		}

		bool SetControllerData(EditorContext& context, AssetHandle controller, const AnimationControllerData& data, const std::string& name,
			const std::string& mergeKey, std::string* outError, EditorCommandError* outErrorKind)
		{
			auto fail = [outError, outErrorKind](std::string message, EditorCommandError kind)
			{
				if (outError)
					*outError = std::move(message);
				if (outErrorKind)
					*outErrorKind = kind;
				return false;
			};

			std::string error;
			const std::optional<std::string> document = BuildControllerDocument(data, &error);
			if (!document)
				return fail(fmt::format("Invalid animation controller: {}", error), EditorCommandError::InvalidParameters);
			Scope<AssetDocumentAction> step = WriteControllerDocument(context, controller, *document, name, mergeKey, outError, outErrorKind);
			if (!step)
				return false;
			if (!step->IsNoOp())
				context.GetUndoStack().Record(std::move(step));
			return true;
		}

		Scope<AssetDocumentAction> WriteControllerDocument(EditorContext& context, AssetHandle controller, std::string_view document, const std::string& name,
			const std::string& mergeKey, std::string* outError, EditorCommandError* outErrorKind)
		{
			auto fail = [outError, outErrorKind](std::string message, EditorCommandError kind) -> Scope<AssetDocumentAction>
			{
				if (outError)
					*outError = std::move(message);
				if (outErrorKind)
					*outErrorKind = kind;
				return nullptr;
			};

			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return fail("No project is open (project.open or project.create)", EditorCommandError::Failed);
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(controller);
			if (!metadata || metadata->Type != AssetType::AnimationController)
				return fail(fmt::format("{} is not an animation controller of the project", controller.ToString()), EditorCommandError::InvalidParameters);

			std::vector<uint8_t> after(document.begin(), document.end());
			std::string error;
			if (!AnimationController::Deserialize(after, &error))
				return fail(fmt::format("Invalid animation controller: {}", error), EditorCommandError::InvalidParameters);
			std::vector<uint8_t> before;
			if (!ReadDocument(*assets, controller, before, &error))
				return fail(error, EditorCommandError::Failed);
			if (before != after && !ApplyDocument(*assets, controller, after, &error))
				return fail(error, EditorCommandError::Failed);
			return CreateScope<AssetDocumentAction>(*assets, controller, name, std::move(before), std::move(after), mergeKey);
		}

		std::optional<std::string> BuildGraphDocument(const AnimationGraphData& data, const AnimationNodeRegistry& registry, std::string* outError)
		{
			Ref<AnimationController> controller = AnimationController::CreateGraph(data, registry, outError);
			if (!controller)
				return std::nullopt;
			return JsonUtils::Dump(controller->Serialize(), 1, '\t') + "\n";
		}

		bool SetControllerGraph(EditorContext& context, AssetHandle controller, const AnimationGraphData& data, const AnimationNodeRegistry& registry,
			const std::string& name, std::string* outError, EditorCommandError* outErrorKind)
		{
			auto fail = [outError, outErrorKind](std::string message, EditorCommandError kind)
			{
				if (outError)
					*outError = std::move(message);
				if (outErrorKind)
					*outErrorKind = kind;
				return false;
			};

			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return fail("No project is open (project.open or project.create)", EditorCommandError::Failed);
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(controller);
			if (!metadata || metadata->Type != AssetType::AnimationController)
				return fail(fmt::format("{} is not an animation controller of the project", controller.ToString()), EditorCommandError::InvalidParameters);

			std::string error;
			const std::optional<std::string> document = BuildGraphDocument(data, registry, &error);
			if (!document)
				return fail(fmt::format("Invalid animation graph: {}", error), EditorCommandError::InvalidParameters);
			std::vector<uint8_t> before;
			if (!ReadDocument(*assets, controller, before, &error))
				return fail(error, EditorCommandError::Failed);
			std::vector<uint8_t> after(document->begin(), document->end());
			if (before == after)
				return true;
			if (!ApplyDocument(*assets, controller, after, &error))
				return fail(error, EditorCommandError::Failed);
			context.GetUndoStack().Record(CreateScope<AssetDocumentAction>(*assets, controller, name, std::move(before), std::move(after)));
			return true;
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// AssetDocumentAction
	////////////////////////////////////////////////////////////////////////////////

	AssetDocumentAction::AssetDocumentAction(EditorAssetManager& assets, AssetHandle handle, std::string name, std::vector<uint8_t> before,
		std::vector<uint8_t> after, std::string mergeKey)
		: m_Assets(assets.weak_from_this()), m_Handle(handle), m_Name(std::move(name)), m_Before(std::move(before)), m_After(std::move(after)),
		  m_MergeKey(std::move(mergeKey))
	{
	}

	bool AssetDocumentAction::Apply(const std::vector<uint8_t>& document, std::string* outError)
	{
		const Ref<AssetManagerBase> manager = m_Assets.lock();
		if (!manager)
		{
			if (outError)
				*outError = "the project this edit belongs to is closed";
			return false;
		}
		// Made from an EditorAssetManager (the constructor's argument).
		return AssetEdit::ApplyDocument(static_cast<EditorAssetManager&>(*manager), m_Handle, document, outError);
	}

	bool AssetDocumentAction::Execute(std::string* outError)
	{
		return Apply(m_After, outError);
	}

	bool AssetDocumentAction::Undo(std::string* outError)
	{
		return Apply(m_Before, outError);
	}

	bool AssetDocumentAction::MergeWith(const EditorAction& next)
	{
		const auto* edit = dynamic_cast<const AssetDocumentAction*>(&next);
		if (!edit || m_MergeKey.empty() || edit->m_MergeKey != m_MergeKey || edit->m_Handle != m_Handle)
			return false;
		// Steps of another project's manager (one that replaced it at the same address) never merge.
		if (m_Assets.owner_before(edit->m_Assets) || edit->m_Assets.owner_before(m_Assets))
			return false;
		m_After = edit->m_After;
		return true;
	}

}
