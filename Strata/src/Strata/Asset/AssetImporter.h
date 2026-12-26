#pragma once

#include "Strata/Asset/Asset.h"
#include "Strata/Math/AABB.h"
#include "Strata/Reflection/Property.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	struct ImportedSubAsset
	{
		std::string Key;  // Stable identifier within the parent asset ("Mesh/0"); determines the sub-asset handle
		std::string Name; // Display name
		AssetType Type = AssetType::None;
		std::vector<uint8_t> Data; // Stored (cooked) bytes
		// Assets the sub-asset references that its stored form does not show as a document (a mesh's default materials;
		// see AssetDependencies), and the local bounds of meshes: recorded with the import, known before the asset loads.
		std::vector<AssetHandle> References;
		std::optional<AABB> Bounds;
	};

	// A file an import read besides its source, with its state before reading. A change to the file, or its creation
	// when it was missing, redoes the import like a change to the source itself.
	struct ImportDependency
	{
		std::filesystem::path Path; // Absolute, inside the asset directory
		bool Exists = false;
		uint64_t Size = 0; // c_Unreadable when the file exists but could not be read
		int64_t Time = 0;
		uint64_t Hash = 0; // Of the bytes read
		// The extension after the source's name ("Robot.glb" + ".stkeys") of a file that belongs to the source and moves with it
		// (AssetImporter::GetCompanionExtensions); empty for other files.
		std::string Companion;

		static constexpr uint64_t c_Unreadable = UINT64_MAX;
	};

	struct ImportResult
	{
		std::vector<uint8_t> Data; // Stored (cooked) bytes of the asset itself
		std::vector<ImportedSubAsset> SubAssets;
		// Like ImportedSubAsset::References and Bounds, for the asset itself.
		std::vector<AssetHandle> References;
		std::optional<AABB> Bounds;
		std::vector<std::string> Warnings;
		std::vector<std::string> CompanionWarnings; // About what ImportCompanions makes: made anew by it, unlike Warnings
		// What the importer notes about them for the editor, kept in the import record (GltfImporter::FindOwnClips).
		nlohmann::json CompanionDetails = nlohmann::json::object();
		std::vector<ImportDependency> Dependencies; // Filled by ReadImportDependency
		// What the importer notes for the asset's next import (ImportContext::LastDetails), kept in the import record; not used of
		// ImportCompanions, whose import keeps the last one's.
		nlohmann::json Details;
		// Of importers that keep part numbers (AssetImporter::KeepsPartNumbers): the .meta's "PartNumbers" from now on; null: none.
		nlohmann::json PartNumbers;
	};

	// What an import's memory estimate reads (AssetImporter::EstimateImportMemory): the source's first bytes and size and,
	// where they do not tell, more of the source or the files it names (ReadEstimateBytes).
	struct ImportEstimateSource
	{
		std::span<const uint8_t> Head;        // The source's first bytes: 64 KiB (c_AssetPrefixHeadBytes), all of a smaller file
		uint64_t Size = 0;                    // Of the whole source
		std::filesystem::path Path;           // Absolute path of the source; empty: nothing beyond Head can be read
		std::filesystem::path AssetDirectory; // Project asset root: estimates read no file outside it
		// Reads at most `maxBytes` from `offset` of a file of the project; null reads it directly. The editor's asset manager
		// reads under its shared file lock.
		std::function<std::optional<std::vector<uint8_t>>(const std::filesystem::path& absolutePath, uint64_t offset, uint64_t maxBytes)> Read;
	};

	struct ImportContext
	{
		AssetHandle Handle = UUID::Null();    // The asset being imported; sub-asset handles derive from it
		std::filesystem::path SourcePath;     // Absolute path of the source file
		std::filesystem::path AssetDirectory; // Project asset root
		nlohmann::json Settings;              // Import settings (importer defaults merged with the asset's .meta)
		// Resolves another file of the project (e.g. a texture referenced by a model) to the handle of its registered
		// asset. Returns null for unregistered files, files outside the asset directory and unknown types.
		std::function<AssetHandle(const std::filesystem::path& absolutePath)> ResolveAsset;
		// Reads a file of the project (the source, a dependency); null reads it directly. The editor's asset manager reads
		// under its file lock, so that moving or deleting a file never fails because an import has it open. Importers read
		// through ReadImportSource and ReadImportDependency, which use it.
		std::function<std::optional<std::vector<uint8_t>>(const std::filesystem::path& absolutePath)> ReadFile;
		// Set once the import is no longer wanted (the project closes; the asset changes, moves, is deleted or imported
		// again): the importer stops at its next check (IsCancelled: per block of a compressed texture level, between a
		// texture's mip levels, a model's images, primitives and levels of detail) and fails. Its result is discarded and
		// nothing of it is stored. Null: the import cannot be cancelled.
		const std::atomic<bool>* Cancel = nullptr;
		// What the asset's last import on this machine that succeeded noted (ImportResult::Details): nothing when there was none, null
		// when it was by an importer that noted nothing.
		std::optional<nlohmann::json> LastDetails;
		// For importers that keep part numbers: the .meta's "PartNumbers", or the last import's where the .meta could not take them (null:
		// none). Pulled: they are others than the last import here left in the .meta; version control brought them, or took them away.
		nlohmann::json PartNumbers;
		bool PartNumbersPulled = false;
		// The stored form of a sub-asset of the last import, by its key, as long as this one has not replaced it; null without one
		// (or when it cannot be read). Null function: there is no last import.
		std::function<std::optional<std::vector<uint8_t>>(std::string_view key)> ReadLastSubAsset;
		// The import was asked for ("Reimport", asset.reimport) though the file is what the last import read.
		bool SameFileRequested = false;

		bool IsCancelled() const { return Cancel && Cancel->load(std::memory_order_relaxed); }
	};

	// Converts a source file into the stored form the asset loaders read. Importers run on background threads and must not
	// touch engine state other than through the ImportContext; long imports check ImportContext::IsCancelled.
	class AssetImporter
	{
	public:
		virtual ~AssetImporter() = default;

		virtual AssetType GetType() const = 0;
		// What tools call the importer (asset.types): its asset type's name unless it says otherwise ("glTF", "Native").
		virtual std::string GetName() const;
		virtual std::vector<std::string> GetExtensions() const = 0; // Lower case, with the dot (".png")
		// Increment whenever the output format changes; stale cached imports are then redone automatically.
		virtual uint32_t GetVersion() const = 0;
		// What a setting missing in a file's .meta reads as.
		virtual nlohmann::json GetDefaultSettings(const std::filesystem::path& sourcePath) const;
		// The settings a file without a .meta gets: the defaults, but for a setting that is on only for new files because it would change what
		// the assets of an existing project do.
		virtual nlohmann::json GetNewFileSettings(const std::filesystem::path& sourcePath) const { return GetDefaultSettings(sourcePath); }
		// The import settings the importer understands, in the order editors show them, as reflected properties of the
		// settings object (the JSON object of a .meta's "ImportSettings"): a property's getter reads its setting from a
		// `const nlohmann::json*` (the default when it is missing or invalid) and its setter writes it, so
		// PropertyInfo::SetValue validates, clamps and stores a value. Built with ImportSettingsBuilder; every key of
		// GetDefaultSettings has a property. Empty: the importer has no settings.
		virtual std::vector<PropertyInfo> GetSettingsProperties() const { return {}; }
		// What editors call a setting ("Max Size" for "MaxSize"); the name itself for one the importer does not describe.
		std::string GetSettingDisplayName(std::string_view setting) const;
		// Why a setting has no effect on an import with these settings (a settings object, as GetSettingsProperties reads
		// them), for people; empty when it has one. Editors show such a setting disabled, with the reason. Its value stays
		// valid and stored either way.
		virtual std::string GetInactiveReason(std::string_view setting, const nlohmann::json& settings) const;
		// True when the stored form is the source file itself (JSON assets): nothing is cached.
		virtual bool StoresSourceDirectly() const { return false; }

		// Whether files of this type can name other files their import reads (FindExternalFiles), so that copying one reads it.
		virtual bool ReadsExternalFiles() const { return false; }
		// The other files an import of this file reads (a glTF model's buffers and images), as the file names them: relative
		// paths with '/' separators, from the file's folder ("Quad.bin", "../Textures/Wood.png"), each once. Copying a file
		// into a project (EditorAssetManager::ImportExternal) brings them along, keeping their layout. `data` is the file's
		// contents. Fails, with the reason, for a file that names others in ways no copy can keep (an absolute path, a URL).
		// The default: none.
		virtual bool FindExternalFiles(std::span<const uint8_t> data, std::vector<std::string>& outRelativePaths, std::string* outError) const;

		virtual bool Import(const ImportContext& context, ImportResult& result, std::string* outError) const = 0;

		// Files that belong to a source of this type and are no assets, by what follows its whole file name (".stkeys":
		// "Robot.glb.stkeys"). They move, are copied, deleted and restored with it. An import reads them with ReadImportCompanion,
		// and only sub-assets for which IsFromCompanions is true may depend on them.
		virtual std::vector<std::string> GetCompanionExtensions() const { return {}; }
		// Whether a sub-asset can come from the companions: ImportCompanions makes all of those again.
		virtual bool IsFromCompanions(std::string_view) const { return false; }
		// Makes only the sub-assets of IsFromCompanions, exactly as Import makes them, with CompanionWarnings and the companions
		// among the dependencies: what an import does when nothing but a companion changed. The rest of the result is ignored.
		virtual bool ImportCompanions(const ImportContext& context, ImportResult& result, std::string* outError) const;
		// Whether imports keep the numbers of the source's parts in its .meta (PartNumbers): they read ImportContext::PartNumbers and
		// fill ImportResult::PartNumbers.
		virtual bool KeepsPartNumbers() const { return false; }
		// The contents of a companion whose source moves from one place to another (whole paths), where they name files relative to
		// the source; nothing: they stay as they are. `findMoved`: where a file is after the move, by its place before.
		virtual std::optional<std::vector<uint8_t>> MoveCompanion(std::string_view extension, std::span<const uint8_t> bytes, const std::filesystem::path& from,
			const std::filesystem::path& to, const std::function<std::filesystem::path(const std::filesystem::path&)>& findMoved) const;

		// About the memory an import of the source takes at its peak, in bytes, from its first bytes, its size and its
		// settings, and what else of it or of the files it names the estimate reads (ReadEstimateBytes; reading a file's
		// header is cheap, reading all of a large one is not): background imports start only while the estimates of those
		// that run fit the import memory budget (EditorAssetManager::SetImportMemoryBudget). The default: four times the
		// source's size.
		virtual uint64_t EstimateImportMemory(const ImportEstimateSource& source, const nlohmann::json& settings) const;
	};

	// Builds the properties of AssetImporter::GetSettingsProperties: one entry per setting (its type, the value it takes
	// when the settings object lacks it, and its range or choices), followed by modifiers of that entry:
	//   ImportSettingsBuilder(properties)
	//       .UInt("MaxSize", 0, 16384).Tooltip("Longest side in pixels")
	//       .Enum("Filter", { "Linear", "Nearest" }, "Linear").Tooltip("...");
	// Values are stored in the JSON form of PropertyValueToJson (enums by option name).
	class ImportSettingsBuilder
	{
	public:
		explicit ImportSettingsBuilder(std::vector<PropertyInfo>& properties);

		ImportSettingsBuilder& Bool(std::string name, bool defaultValue);
		// From 0 to `max`.
		ImportSettingsBuilder& UInt(std::string name, uint32_t defaultValue, uint32_t max);
		ImportSettingsBuilder& Float(std::string name, float defaultValue, float min, float max);
		// A choice among named options, stored by name.
		ImportSettingsBuilder& Enum(std::string name, const std::vector<std::string>& choices, std::string_view defaultValue);
		// Text.
		ImportSettingsBuilder& String(std::string name, std::string defaultValue);

		// Modifiers of the setting added last.
		ImportSettingsBuilder& DisplayName(std::string displayName);
		ImportSettingsBuilder& Tooltip(std::string tooltip);
		// Drag speed hint for editors.
		ImportSettingsBuilder& Speed(float speed);
		// An unsigned setting that is a size limit: editors offer "No limit" (0) and the powers of two up to its maximum.
		ImportSettingsBuilder& PowerOfTwoLimit();
	private:
		ImportSettingsBuilder& Add(std::string name, PropertyType type, PropertyValue defaultValue, float min, float max, std::vector<EnumValue> enumValues = {});
		PropertyInfo& GetLast();
	private:
		std::vector<PropertyInfo>& m_Properties;
	};

	// Checks settings an editor or tool wants to change against the importer's GetSettingsProperties and writes them in
	// canonical form into outSettings (the setting's exact name, enum option names). Fails, naming the importer's settings,
	// for unknown settings and invalid values, and with the range for numbers outside their setting's range (never clamped:
	// a tool asking for another value must learn it); an importer without settings accepts none.
	bool NormalizeImportSettings(const AssetImporter& importer, const nlohmann::json& settings, nlohmann::json& outSettings, std::string* outError = nullptr);

	// Importers by source file extension, part of the asset pipeline (tooling): RegisterAssetPipeline opens the registry and
	// registers the built-in importers when a program hands it to Engine::RegisterBuiltinModules; later registrations
	// override them. Programs without the asset pipeline (shipped games) never open it: using the registry before
	// BeginRegistration fails ST_CORE_VERIFY.
	class AssetImporterRegistry
	{
	public:
		static void BeginRegistration();
		static void Register(Scope<AssetImporter> importer);
		static const AssetImporter* FindByExtension(std::string_view extension); // Case-insensitive
		static std::vector<const AssetImporter*> GetAll();
	};

	// Opens the importer registry and registers the built-in importers (AssetImporters.cpp). The editor and tools pass it as
	// Engine::ModuleRegistrationOptions::AssetPipeline, and Engine::RegisterBuiltinModules calls it; nothing else does.
	void RegisterAssetPipeline();

	// Deterministic handle of a sub-asset: stable across re-imports and machines for the same parent and key.
	AssetHandle DeriveSubAssetHandle(AssetHandle parent, std::string_view key);

	// Reads the source file of an import (through ImportContext::ReadFile); null when it cannot be read.
	std::optional<std::vector<uint8_t>> ReadImportSource(const ImportContext& context);

	// For an import's memory estimate: at most `maxBytes` from `offset` of the source or a file it names (through
	// ImportEstimateSource::Read). Only regular files inside the asset directory, also after resolving symbolic links, are
	// read; null for anything else and when nothing can be read beyond the head.
	std::optional<std::vector<uint8_t>> ReadEstimateBytes(const ImportEstimateSource& source, const std::filesystem::path& path, uint64_t offset,
		uint64_t maxBytes);
	// The size of a file ReadEstimateBytes would read; null for any other.
	std::optional<uint64_t> GetEstimateFileSize(const ImportEstimateSource& source, const std::filesystem::path& path);

	// Reads a file an import uses besides its source (external buffers, images) and records it in the result's
	// dependencies, also when it is missing. Only regular files inside the asset directory, also after resolving
	// symbolic links, are read (through ImportContext::ReadFile); returns null for anything else.
	std::optional<std::vector<uint8_t>> ReadImportDependency(const ImportContext& context, ImportResult& result, const std::filesystem::path& path);
	// Reads a companion of the source (AssetImporter::GetCompanionExtensions) and records it like a dependency, also when it is
	// missing, as it mostly is.
	std::optional<std::vector<uint8_t>> ReadImportCompanion(const ImportContext& context, ImportResult& result, const std::string& extension);
	// "Robot.glb", ".stkeys" -> "Robot.glb.stkeys".
	std::filesystem::path GetCompanionPath(const std::filesystem::path& sourcePath, std::string_view extension);

}
