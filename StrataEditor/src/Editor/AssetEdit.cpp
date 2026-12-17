#include "Editor/AssetEdit.h"

#include "Editor/CommandUtils.h"
#include "Editor/DocumentSaver.h"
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
#include <tuple>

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

		// A reason as a sentence of a message: with its final period.
		std::string EndSentence(std::string text)
		{
			while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r'))
				text.pop_back();
			if (!text.empty() && text.back() != '.' && text.back() != '!' && text.back() != '?')
				text += '.';
			return text;
		}

		// What a background save of an edit (AssetEdit::SaveDocument) keeps until its file is written.
		struct PublishedDocument
		{
			// The object published for the document: held, so that residency never evicts it before the file holds the document
			// (a load meanwhile would read the older file). Null when it could not be published.
			Ref<Asset> Object;
			// The asset's source revision once it was published: a reload since (a reimport, the file watcher) read the older file.
			uint64_t SourceRevision = 0;
		};

		// A background save of an edit ended (main thread).
		void OnDocumentSaved(EditorContext& context, const std::weak_ptr<AssetManagerBase>& manager, AssetHandle handle, const PublishedDocument& published,
			const DocumentSaveStatus& status)
		{
			// Requests a newer one replaced while they waited end with it: only the written one acts, so that a failed write
			// reloads and notifies once.
			if (status.ID != status.WrittenID)
				return;
			// Saves end before their project goes (EditorContext::ReleaseProject), so the manager is the project's.
			const Ref<AssetManagerBase> assets = manager.lock();
			if (!assets)
				return;
			// A newer save of the asset is on its way: it decides what the file holds (an edit starts from what is being saved,
			// so it holds this one too), and its own completion what is loaded. A failure is in the log (DocumentSaver).
			if (context.GetDocumentSaver().IsSaving(handle))
				return;
			if (status.State == DocumentSaveState::Done)
			{
				// The loaded copy takes the written file when it is not the published object: that could not be published, or
				// something read the older file meanwhile.
				if (!published.Object || assets->GetSourceRevisions(handle).Current != published.SourceRevision)
					assets->ReloadAsset(handle);
				return;
			}
			// The file holds what it held: what is loaded follows it again, and the person hears what became of the change.
			assets->ReloadAsset(handle);
			const std::string reason = status.Items.size() == 1 && !status.Items.front().Error.empty() ? status.Items.front().Error : status.Error;
			// What became of the change and what to do come first: a toast shows the first lines, the console the rest.
			context.NotifySaveFailed(status.Label, fmt::format("The change was taken back in the editor: its file could not be written. Make the file "
				"writable (or close the program using it), then make the change again. Reason: {}", EndSentence(reason)), handle);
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

		bool ReadDocument(const EditorContext& context, AssetHandle handle, std::vector<uint8_t>& outDocument, std::string* outError)
		{
			const EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
			{
				if (outError)
					*outError = "No project is open (project.open or project.create)";
				return false;
			}
			const DocumentSaver& saver = context.GetDocumentSaver();
			if (const std::string* pending = saver.FindPendingDocument(handle))
			{
				outDocument.assign(pending->begin(), pending->end());
				return true;
			}
			if (saver.IsSaving(handle))
			{
				if (outError)
				{
					const std::optional<AssetMetadata> metadata = assets->GetMetadata(handle);
					*outError = fmt::format("'{}' is being saved with the edited scene: try again once the save has finished (the status bar's Saving "
						"pill, or editor.status's saving)", metadata ? metadata->Path : handle.ToString());
				}
				return false;
			}
			return ReadDocument(*assets, handle, outDocument, outError);
		}

		bool SaveDocument(EditorContext& context, AssetHandle handle, std::span<const uint8_t> document, std::string* outError, uint64_t* outSave)
		{
			auto fail = [outError](std::string message)
			{
				if (outError)
					*outError = std::move(message);
				return false;
			};

			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return fail("No project is open (project.open or project.create)");
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(handle);
			if (!metadata)
				return fail(fmt::format("Unknown asset {}", handle.ToString()));
			if (metadata->IsBuiltin() || metadata->IsSubAsset() || GetNativeAssetExtension(metadata->Type).empty())
				return fail(fmt::format("'{}' is not a document of the project (a material, prefab, scene or animation controller file)", metadata->Name));
			// The object first: a document the loader rejects changes neither the file nor what is loaded.
			Ref<Asset> asset = LoadDocument(*assets, handle, document, outError);
			if (!asset)
				return false;
			return SaveObject(context, handle, std::move(asset), std::string(reinterpret_cast<const char*>(document.data()), document.size()), outError,
				outSave);
		}

		bool SaveObject(EditorContext& context, AssetHandle handle, Ref<Asset> asset, std::string document, std::string* outError, uint64_t* outSave)
		{
			auto fail = [outError](std::string message)
			{
				if (outError)
					*outError = std::move(message);
				return false;
			};

			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return fail("No project is open (project.open or project.create)");
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(handle);
			if (!metadata)
				return fail(fmt::format("Unknown asset {}", handle.ToString()));
			if (metadata->IsBuiltin() || metadata->IsSubAsset() || GetNativeAssetExtension(metadata->Type).empty())
				return fail(fmt::format("'{}' is not a document of the project (a material, prefab, scene or animation controller file)", metadata->Name));
			if (!asset || asset->GetType() != metadata->Type)
				return fail(fmt::format("'{}' cannot be saved from an object of another type", metadata->Path));

			DocumentSaveRequest request;
			DocumentSaveItem& item = request.Items.emplace_back();
			item.Asset = handle;
			item.Document = std::move(document);
			request.Label = metadata->Path;
			request.Kind = DocumentSaveKind::AssetEdit;
			// No save point of the scene's history (its generation is 0, which no history of an open project has, since opening
			// one clears it): EditorContext::FindSaveOfCurrentState never takes an asset's save for the scene's.
			const Ref<PublishedDocument> published = CreateRef<PublishedDocument>();
			published->Object = asset;
			const std::weak_ptr<AssetManagerBase> manager = assets->weak_from_this();
			std::string error;
			const uint64_t save = context.GetDocumentSaver().Submit(std::move(request),
				[&context, manager, handle, published](const DocumentSaveStatus& status) { OnDocumentSaved(context, manager, handle, *published, status); }, &error);
			if (save == 0)
				return fail(fmt::format("'{}' cannot be saved: {}", metadata->Path, error));
			if (!assets->ReplaceLoadedAsset(handle, asset, &error))
			{
				// The save holds the change: the loaded copy follows it once the file is written.
				ST_WARN("'{}' is being saved, but could not be updated at once ({}); it is reloaded once written", metadata->Path, error);
				published->Object = nullptr;
			}
			published->SourceRevision = assets->GetSourceRevisions(handle).Current;
			if (outSave)
				*outSave = save;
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
				// glTF's packed map, as version 1 documents had it: roughness in green, metallic in blue. It sets the maps and their
				// channels only, and leaves the factors as version 1 did (a grayscale map given to it keeps Metallic at its value).
				nlohmann::json values = *properties;
				bool packedForm = false;
				if (const auto packed = values.find("MetallicRoughnessMap"); packed != values.end())
				{
					if (values.contains("RoughnessMap") || values.contains("MetallicMap"))
						return fail("MetallicRoughnessMap sets RoughnessMap and MetallicMap: give either it or them");
					if (values.contains("RoughnessChannel") || values.contains("MetallicChannel"))
						return fail("MetallicRoughnessMap reads roughness from G and metallic from B: give RoughnessMap and MetallicMap to choose the channels");
					const nlohmann::json map = *packed;
					values.erase(packed);
					values["RoughnessMap"] = map;
					values["MetallicMap"] = map;
					values["RoughnessChannel"] = "G";
					values["MetallicChannel"] = "B";
					packedForm = true;
				}
				// A roughness or metallic map given to a material without one sets its factor to 1 (unless the factor is given too):
				// a texture library's map then reads as it is, as a texture linked to an input does in Blender. Clearing the map puts
				// a factor of 1 back to the default (Roughness 0.5, Metallic 0), as unlinking the texture does there; a factor set to
				// another value stays.
				if (!packedForm)
				{
					const MaterialProperties defaults;
					const nlohmann::json* before = JsonUtils::Find(base, "Material");
					const std::tuple<const char*, const char*, float> factors[] = { { "RoughnessMap", "Roughness", defaults.Roughness },
						{ "MetallicMap", "Metallic", defaults.Metallic } };
					for (const auto& [map, factor, defaultValue] : factors)
					{
						const auto given = values.find(map);
						if (given == values.end() || values.contains(factor))
							continue;
						// A path names a texture as a handle does; the null handle (or null) clears the map.
						const std::optional<UUID> givenHandle = UUIDFromJson(*given);
						const bool clears = givenHandle && !givenHandle->IsValid();
						const nlohmann::json* previous = before ? JsonUtils::Find(*before, map) : nullptr;
						const std::optional<UUID> previousHandle = previous ? UUIDFromJson(*previous) : std::nullopt;
						const bool hadMap = previousHandle && previousHandle->IsValid();
						if (!clears && !hadMap)
							values[factor] = 1.0f;
						else if (clears && hadMap && JsonUtils::GetFloat(*before, factor, defaultValue) == 1.0f)
							values[factor] = defaultValue;
					}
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
			if (!ReadDocument(context, material, before, &error))
				return fail(error, EditorCommandError::Failed);
			std::vector<uint8_t> after(document->begin(), document->end());
			// Unchanged: nothing to save, but a preview that returned to the saved values is replaced by the saved material.
			if (before == after)
			{
				if (!PreviewDocument(*assets, material, after, &error))
					return fail(error, EditorCommandError::Failed);
				return true;
			}
			if (!SaveDocument(context, material, after, &error))
				return fail(error, EditorCommandError::Failed);

			std::string name = fmt::format("Edit Material {}", metadata->Name);
			if (properties.size() == 1)
			{
				if (const PropertyInfo* property = FindMaterialProperty(properties.begin().key()))
					name = fmt::format("Edit {} {}", metadata->Name, property->DisplayName);
			}
			context.GetUndoStack().Record(CreateScope<AssetDocumentAction>(context, material, std::move(name), std::move(before), std::move(after), edit.MergeKey));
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

		bool IsMaterialSaved(EditorContext& context, AssetHandle material)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			std::vector<uint8_t> document;
			if (!assets || assets->GetAssetState(material) != AssetState::Ready || !ReadDocument(context, material, document))
				return true; // Nothing loaded differs from the file, or there is no file to differ from
			const std::optional<nlohmann::json> json = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(document.data()), document.size()));
			Ref<Material> saved = json ? Material::FromJson(*json) : nullptr;
			Ref<Asset> loaded = assets->GetAsset(material);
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
			// An unlit material reads none of these maps.
			if (properties.Unlit)
				return check;
			// Only maps whose factor lets them show count: with Metallic 0 a metallic map reads as nothing, whatever it holds.
			struct Slot
			{
				const char* Name;
				AssetHandle Texture;
			};
			const Slot maps[] = { { "RoughnessMap", properties.Roughness > 0.0f ? properties.RoughnessMap : UUID::Null() },
				{ "MetallicMap", properties.Metallic > 0.0f ? properties.MetallicMap : UUID::Null() },
				{ "OcclusionMap", properties.OcclusionStrength > 0.0f ? properties.OcclusionMap : UUID::Null() } };
			for (size_t index = 0; index < std::size(maps); index++)
			{
				const AssetHandle texture = maps[index].Texture;
				// Each texture once, from the first map that names it.
				if (!texture.IsValid() || std::any_of(maps, maps + index, [texture](const Slot& earlier) { return earlier.Texture == texture; }))
					continue;
				GrayscaleSharedMap shared;
				shared.Texture = texture;
				for (size_t other = index; other < std::size(maps); other++)
				{
					if (maps[other].Texture == texture)
						shared.Properties.push_back(maps[other].Name);
				}
				if (shared.Properties.size() < 2)
					continue;
				// Only textures of the project can load: a handle it does not know (a texture deleted outside the editor) is never
				// pending.
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(texture);
				if (!metadata || metadata->Type != AssetType::Texture)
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
				// The map its name says it is for: texture libraries end a single map's name with what it holds
				// ("metal_plate_rough_1k" is a roughness map), so the last token that names a map wins.
				shared.Keep = shared.Properties.front();
				const std::vector<std::string> tokens = TextureImportSettings::GetNameTokens(FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).stem()));
				auto mapOf = [](std::string_view token) -> const char*
				{
					auto any = [token](std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), token) != names.end(); };
					return any({ "rough", "roughness", "rgh" }) ? "RoughnessMap"
						: any({ "metal", "metallic", "metalness", "met" }) ? "MetallicMap"
						: any({ "ao", "occlusion", "ambientocclusion", "occ" }) ? "OcclusionMap" : nullptr;
				};
				for (auto token = tokens.rbegin(); token != tokens.rend(); ++token)
				{
					const char* hinted = mapOf(*token);
					if (!hinted)
						continue;
					if (std::find(shared.Properties.begin(), shared.Properties.end(), hinted) != shared.Properties.end())
						shared.Keep = hinted;
					break;
				}
				// The fix clears the others; a factor of 1 that the map's own value stood behind goes back to its default.
				const MaterialProperties defaults;
				for (const std::string& property : shared.Properties)
				{
					if (property == shared.Keep)
						continue;
					if (property == "RoughnessMap" && properties.Roughness == 1.0f)
						shared.Resets.emplace_back("Roughness", defaults.Roughness);
					else if (property == "MetallicMap" && properties.Metallic == 1.0f)
						shared.Resets.emplace_back("Metallic", defaults.Metallic);
				}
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
			auto join = [](const std::vector<std::string>& parts, const char* last)
			{
				std::string joined;
				for (size_t index = 0; index < parts.size(); index++)
					joined += (index == 0 ? "" : index + 1 == parts.size() ? last : ", ") + parts[index];
				return joined;
			};
			std::vector<std::string> slots;
			std::vector<std::string> effects; // What the maps it should leave make of it, as one sees it
			for (const std::string& property : map.Properties)
			{
				slots.push_back(displayName(property));
				if (property == map.Keep)
					continue;
				if (property == "MetallicMap")
					effects.push_back("its bright areas look like metal");
				else if (property == "OcclusionMap")
					effects.push_back("its dark areas look shadowed");
				else
					effects.push_back("it changes how rough the surface looks");
			}
			std::vector<std::string> resets;
			for (const auto& [factor, value] : map.Resets)
				resets.push_back(fmt::format("{} goes back to {}", factor, value));
			return fmt::format("{} is one grayscale map in {}, so {}. Keep it only in {}{}", name, join(slots, " and "), join(effects, " and "),
				displayName(map.Keep), resets.empty() ? std::string() : " (" + join(resets, " and ") + ")");
		}

		nlohmann::json MakeGrayscaleSharedFix(AssetHandle material, const GrayscaleSharedMap& map)
		{
			nlohmann::json properties = nlohmann::json::object();
			for (const std::string& property : map.Properties)
			{
				if (property != map.Keep)
					properties[property] = nullptr;
			}
			for (const auto& [factor, value] : map.Resets)
				properties[factor] = value;
			return { { "material", UUIDToJson(material) }, { "properties", std::move(properties) } };
		}

		nlohmann::json DescribeGrayscaleSharedMaps(EditorContext& context, AssetHandle material, const std::vector<GrayscaleSharedMap>& maps)
		{
			nlohmann::json warnings = nlohmann::json::array();
			for (const GrayscaleSharedMap& map : maps)
			{
				const auto first = std::find_if(map.Properties.begin(), map.Properties.end(), [&map](const std::string& property) { return property != map.Keep; });
				warnings.push_back({
					{ "kind", "grayscaleShared" },
					{ "property", first != map.Properties.end() ? *first : map.Keep },
					{ "properties", map.Properties },
					{ "texture", UUIDToJson(map.Texture) },
					{ "keep", map.Keep },
					{ "message", DescribeGrayscaleSharedMap(context, map) },
					{ "fix", { { "command", "material.set" }, { "parameters", MakeGrayscaleSharedFix(material, map) } } } });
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
			if (!ReadDocument(context, controller, before, &error))
				return fail(error, EditorCommandError::Failed);
			if (before != after && !SaveDocument(context, controller, after, &error))
				return fail(error, EditorCommandError::Failed);
			return CreateScope<AssetDocumentAction>(context, controller, name, std::move(before), std::move(after), mergeKey);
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
			if (!ReadDocument(context, controller, before, &error))
				return fail(error, EditorCommandError::Failed);
			std::vector<uint8_t> after(document->begin(), document->end());
			if (before == after)
				return true;
			if (!SaveDocument(context, controller, after, &error))
				return fail(error, EditorCommandError::Failed);
			context.GetUndoStack().Record(CreateScope<AssetDocumentAction>(context, controller, name, std::move(before), std::move(after)));
			return true;
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// AssetDocumentAction
	////////////////////////////////////////////////////////////////////////////////

	AssetDocumentAction::AssetDocumentAction(EditorContext& context, AssetHandle handle, std::string name, std::vector<uint8_t> before,
		std::vector<uint8_t> after, std::string mergeKey)
		: m_Context(context), m_Handle(handle), m_Name(std::move(name)), m_Before(std::move(before)), m_After(std::move(after)), m_MergeKey(std::move(mergeKey))
	{
		if (EditorAssetManager* assets = context.GetAssetManager())
		{
			m_Assets = assets->weak_from_this();
			if (const std::optional<AssetMetadata> metadata = assets->GetMetadata(handle))
				m_Type = metadata->Type;
		}
	}

	bool AssetDocumentAction::AppliesWhilePlaying() const
	{
		// What the running game reads from the loaded asset as it plays, so the step shows there at once. A world's document
		// (its cooked cell index) is read by the game's streaming when play starts, and a prefab's goes with its instances in
		// the edited scene: those wait until play stops, as scene steps do.
		switch (m_Type)
		{
			case AssetType::Material:
			case AssetType::ParticleSystem:
			case AssetType::AnimationController:
			case AssetType::AnimationClipSetup:
				return true;
			default:
				return false;
		}
	}

	bool AssetDocumentAction::Apply(const std::vector<uint8_t>& document, std::string* outError)
	{
		// The project this edit belongs to is still the context's.
		const Ref<AssetManagerBase> manager = m_Assets.lock();
		EditorAssetManager* assets = m_Context.GetAssetManager();
		if (!manager || manager.get() != assets)
		{
			if (outError)
				*outError = "the project this edit belongs to is closed";
			return false;
		}
		// The file holds the document and no save of it is on its way (the undo of an edit whose write failed, which put the
		// file's document back): nothing to write, it is only published.
		if (!m_Context.GetDocumentSaver().IsSaving(m_Handle))
		{
			std::vector<uint8_t> stored;
			if (AssetEdit::ReadDocument(*assets, m_Handle, stored) && stored == document)
				return AssetEdit::PreviewDocument(*assets, m_Handle, document, outError);
		}
		return AssetEdit::SaveDocument(m_Context, m_Handle, document, outError);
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
