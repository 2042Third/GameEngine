#pragma once

#include "Editor/EditorCommands.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/VFX/ParticleSystemAsset.h>

#include <glm/glm.hpp>

#include <nlohmann/json.hpp>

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

	class EditorContext;

	// Edits of particle effect documents (".stparticles", ParticleSystemAsset) with undo, as AssetEdit edits materials: an edit
	// is validated and baked (ParticleSystemAsset::Create, the module registry's ranges and types), published as the loaded
	// effect at once (instances in every scene follow it, ParticleWorld rebinds them) and saved in the background through the
	// editor's DocumentSaver (AssetEdit::SaveDocument), never in the frame; one AssetDocumentAction per saved edit (merged by
	// key for drags). A preview only publishes the document (a value being dragged), until the next saved edit, undo or
	// reload. Effects are created through a reserved path written by the saver too (vfx.create). Main thread only.
	namespace ParticleSystemEdit
	{

		// The built-in starting points of effects (vfx.create {preset}, the Scene view's Shift+A > Effects): "Fire", "Smoke",
		// "Sparks", "Dust" and "Empty". Empty (one emitter with a spawn rate, a shape and its initial values) is made in code.
		// The others are documents in the presets directory's VFX/ (the repository's Presets/VFX, beside the editor once built
		// or installed: EditorContext::GetPresetsDirectory), whose flipbooks lie in VFX/Flipbooks with .meta files holding the
		// handles the documents reference: vfx.create and vfx.addPreset copy the flipbooks a project lacks into it with their
		// handles (PresetFlipbook), then write the effect.
		std::span<const std::string_view> GetPresetNames();
		// The preset's own name for a name in any case ("fire": "Fire"), or empty when no preset has it.
		std::string FindPresetName(std::string_view preset);
		// The document of a preset made from a file (`presetsDirectory`/VFX/<Name>.stparticles); empty for Empty and unknown names.
		std::filesystem::path GetPresetFile(const std::filesystem::path& presetsDirectory, std::string_view preset);
		// The content of a preset (its "ParticleSystem" object, in the canonical form ReadContent gives), or nullopt with the
		// reason for a name no preset has (case ignored) and a preset file that is missing or does not read. Reads the preset's
		// file (a few KiB): the commands keep what they read.
		std::optional<nlohmann::json> MakePresetContent(const std::filesystem::path& presetsDirectory, std::string_view preset, std::string* outError = nullptr);

		// The light a preset's entity gets as a child when it is placed (vfx.addPreset, Shift+A > Effects): flames light what
		// is around them, and particles light nothing, so Fire comes with a warm, shadowed point light (the Showcase fire pit's,
		// brighter) 1.2 m above its origin. Null for the presets without one.
		struct PresetLight
		{
			std::string_view Name;
			glm::vec3 Translation = glm::vec3(0.0f);
			PointLightComponent Light;
		};
		const PresetLight* FindPresetLight(std::string_view preset);
		// "Fire, Smoke, Sparks, Dust, Empty": the preset names, for messages and schemas.
		std::string ListPresets();

		// A flipbook a preset draws: the handle its content references and the file (with a .meta holding that handle) in the
		// presets directory's VFX/Flipbooks.
		struct PresetFlipbook
		{
			AssetHandle Handle = UUID::Null();
			std::filesystem::path File;
		};
		// The flipbooks content draws, one per referenced texture, found by their .meta files' handles in
		// `presetsDirectory`/VFX/Flipbooks. Fails, naming it, for a referenced handle no flipbook there has.
		std::optional<std::vector<PresetFlipbook>> FindPresetFlipbooks(const std::filesystem::path& presetsDirectory, const nlohmann::json& content,
			std::string* outError = nullptr);

		// Validates content (the document's "ParticleSystem" object) strictly (unknown members, fields and module types are
		// errors, as commands read them), bakes it and returns the canonical document (the header, tabs, a final newline).
		// `outWarnings` gets the bake's warnings (a capacity below the derived one...).
		std::optional<std::string> BuildDocument(const nlohmann::json& content, std::string* outError = nullptr, std::vector<std::string>* outWarnings = nullptr);
		// The same for data built in code (the effect editor).
		std::optional<std::string> BuildDocument(const ParticleSystemData& data, std::string* outError = nullptr, std::vector<std::string>* outWarnings = nullptr);

		// The content object of an effect of the project as it is being saved (AssetEdit::ReadDocument with the context: a save
		// in flight's bytes, else the file), in the canonical form. Fails for assets that are not effects of the project and
		// unreadable documents. Members and fields this engine does not know (a newer engine's) are not in it: `outDropped`
		// gets one line each, which a saved edit drops.
		std::optional<nlohmann::json> ReadContent(EditorContext& context, AssetHandle effect, std::string* outError = nullptr,
			EditorCommandError* outErrorKind = nullptr, std::vector<std::string>* outDropped = nullptr);
		// Whether an effect of the project holds a preset's content as it was made (vfx.addPreset reuses only such an asset):
		// `presetContent` is MakePresetContent's.
		bool MatchesPresetContent(EditorContext& context, AssetHandle effect, const nlohmann::json& presetContent);

		// How WriteContent applies a change.
		struct Edit
		{
			std::string Name = "Edit Particle Effect"; // The undo step's name
			// Only the loaded effect changes (a value being dragged): no file is written and no undo step recorded.
			bool Preview = false;
			// A saved edit merges into the previous undo step with the same key until UndoStack::BreakMerge (a drag that saves
			// once it ends is one step either way). Empty: never merges.
			std::string MergeKey;
		};

		// Replaces an effect's content: validated and baked (BuildDocument), then previewed or saved with one undo step (none
		// when the document does not change). Fails, changing nothing, without a project (Failed), for assets that are not
		// effects of the project (InvalidParameters) and for content the bake refuses (InvalidParameters, with the reason).
		bool WriteContent(EditorContext& context, AssetHandle effect, const nlohmann::json& content, const Edit& edit, std::string* outError = nullptr,
			EditorCommandError* outErrorKind = nullptr, std::vector<std::string>* outWarnings = nullptr);
		bool WriteData(EditorContext& context, AssetHandle effect, const ParticleSystemData& data, const Edit& edit, std::string* outError = nullptr,
			EditorCommandError* outErrorKind = nullptr);

		// Whether the loaded effect shows what is saved (false while a preview is not saved): an unloaded effect is what its
		// document holds. `saved`: the document's content when the caller has read it (ReadContent), else it is read here.
		bool IsSaved(EditorContext& context, AssetHandle effect, const nlohmann::json* saved = nullptr);

		//////////////////////////////////////////////////////////////////////////
		// Changes of content (the vfx.* commands): each changes `content` in place, or fails with the reason (an
		// InvalidParameters error: the request names what the effect lacks or gives what a field does not take) and leaves it
		// as it was. Emitters are named by their name or their index ("0").
		//////////////////////////////////////////////////////////////////////////

		// The index of an emitter by name or index, or nullopt (with the emitters' names in the reason).
		std::optional<size_t> FindEmitter(const nlohmann::json& content, std::string_view emitter, std::string* outError = nullptr);

		// Sets values in `content`: with no emitter, the effect's own (Seed, Bounds {Center, Extents}, LODDistance,
		// CullDistance); with an emitter and no module, the emitter's (Name, Enabled, Capacity); with a module, its fields and
		// Enabled ("Simulation" and "Renderer" are the sections every emitter has; other modules must be in the emitter:
		// vfx.addModule). Asset fields take a handle, or a path resolved by `resolveAsset` (null: handles only). Values are read as
		// documents read them (clamped to their ranges); renaming an emitter renames its uses in sub-emitters.
		using AssetResolver = std::function<std::optional<AssetHandle>(std::string_view reference, AssetType type, std::string* outError)>;
		bool SetValues(nlohmann::json& content, std::string_view emitter, std::string_view module, const nlohmann::json& values, const AssetResolver& resolveAsset,
			std::string* outError = nullptr);

		// Adds an emitter named `name` (unique; empty: "Emitter 2"...) at the end: a copy of the emitter `copyOf` names, else of
		// the Empty preset's emitter. Returns its name.
		std::optional<std::string> AddEmitter(nlohmann::json& content, std::string_view name, std::string_view copyOf, std::string* outError = nullptr);
		// Removes an emitter and the sub-emitter entries that spawn it (an effect keeps at least one emitter).
		bool RemoveEmitter(nlohmann::json& content, std::string_view emitter, std::string* outError = nullptr);
		// Adds a module of a registered type, at its default values, where the registry orders it; fails for sections, unknown
		// types and types the emitter has.
		bool AddModule(nlohmann::json& content, std::string_view emitter, std::string_view module, std::string* outError = nullptr);
		bool RemoveModule(nlohmann::json& content, std::string_view emitter, std::string_view module, std::string* outError = nullptr);
		// Adds or changes a user parameter: its type ("Float", "Vector3", "Color"; kept when empty, Float for a new one) and
		// default (a number, or [x, y, z(, w)]); `rename` renames it and its uses; `remove` removes it, failing while values
		// name it.
		struct ParameterChange
		{
			std::string Name;
			std::string Type;
			std::optional<nlohmann::json> Default;
			std::string Rename;
			bool Remove = false;
		};
		bool SetParameter(nlohmann::json& content, const ParameterChange& change, std::string* outError = nullptr);

		// The module types an emitter may add (those it lacks, sections left out), in the registry's order.
		std::vector<std::string> GetAddableModules(const ParticleEmitterData& emitter);

		// What vfx.get reports: {asset, path, saved, content, emitters: [{name, capacity, derivedCapacity, modules}], warnings,
		// modules: [{type, displayName, description, section, schema}]}.
		nlohmann::json Describe(EditorContext& context, AssetHandle effect, const nlohmann::json& content);

	}

}
