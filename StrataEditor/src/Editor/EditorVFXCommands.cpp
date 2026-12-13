#include "Editor/AssetFileAction.h"
#include "Editor/CommandUtils.h"
#include "Editor/DocumentSaver.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ParticleSystemEdit.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/VFX/ParticleModules.h>

#include <functional>
#include <optional>
#include <string>
#include <utility>

// The vfx.* commands that make and change particle effects (".stparticles"): documents saved in the background through the
// DocumentSaver (ParticleSystemEdit), one undo step each, never marking the scene unsaved.

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// What a vfx.create waits on: the saver's completion sets it.
		struct CreateState
		{
			bool Finished = false;
			bool Written = false;
			std::string Error;
		};

		ParticleSystemEdit::AssetResolver MakeAssetResolver()
		{
			return [](std::string_view reference, AssetType type, std::string* outError) -> std::optional<AssetHandle>
			{
				const std::optional<FoundAsset> found = FindAsset(reference);
				if (!found)
				{
					if (outError)
						*outError = fmt::format("there is no asset '{}'", reference);
					return std::nullopt;
				}
				if (type != AssetType::None && found->Type != type)
				{
					if (outError)
						*outError = fmt::format("'{}' is a {}, not a {}", reference, AssetTypeToString(found->Type), AssetTypeToString(type));
					return std::nullopt;
				}
				return found->Handle;
			};
		}

		// Reads the effect's content, changes it and writes it with one undo step named `name`: the command's result, with the
		// effect's description (vfx.get's, without module schemas) and `extra` merged in.
		EditorCommandResult EditEffect(EditorContext& context, AssetHandle effect, const std::string& name, bool save,
			const std::function<bool(nlohmann::json& content, std::string* outError)>& change, nlohmann::json extra = nlohmann::json::object())
		{
			std::string error;
			EditorCommandError kind = EditorCommandError::Failed;
			std::optional<nlohmann::json> content = ParticleSystemEdit::ReadContent(context, effect, &error, &kind);
			if (!content)
				return EditorCommandResult::Fail(error, kind);
			if (!change(*content, &error))
				return EditorCommandResult::InvalidParameters(error);
			ParticleSystemEdit::Edit edit;
			edit.Name = name;
			edit.Preview = !save;
			if (!ParticleSystemEdit::WriteContent(context, effect, *content, edit, &error, &kind))
				return EditorCommandResult::Fail(error, kind);
			nlohmann::json result = ParticleSystemEdit::Describe(context, effect, *content);
			result.update(extra);
			return EditorCommandResult::Ok(std::move(result));
		}

		nlohmann::json DescribeModuleTypes(bool withSchemas)
		{
			const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry();
			nlohmann::json types = nlohmann::json::array();
			for (const ParticleModuleDescriptor* descriptor : registry.GetAll())
			{
				nlohmann::json type = { { "type", descriptor->Type }, { "displayName", descriptor->DisplayName }, { "description", descriptor->Description },
					{ "section", descriptor->Section } };
				if (withSchemas)
					type["schema"] = registry.GetModuleSchema(*descriptor);
				types.push_back(std::move(type));
			}
			return types;
		}

		nlohmann::json EmitterSchema(std::string description)
		{
			return StringSchema(std::move(description) + ": its name, or its index (\"0\" is the first)");
		}

		nlohmann::json ModuleSchema(std::string description)
		{
			std::string types;
			for (const ParticleModuleDescriptor* descriptor : ParticleModuleRegistry::GetProcessRegistry().GetAll())
				types += (types.empty() ? "" : ", ") + descriptor->Type;
			return StringSchema(fmt::format("{} ({})", description, types));
		}

	}

	void RegisterVFXCommands(EditorCommandRegistry& registry)
	{
		registry.Register(MayDefer({ "vfx.create",
			"Creates a particle effect asset (.stparticles) from a preset or given content; answers once its file is written (in the background, "
			"never overwriting a file). One undo step (edit.undo moves it to the trash). Presets: " + ParticleSystemEdit::ListPresets() + " (Empty: "
			"one emitter with a spawn rate, a shape and its initial values). Place it with asset.place; vfx.get describes it, vfx.set changes it. "
			"Returns {asset, path, warnings}.",
			ObjectSchema({
				{ "path", StringSchema("Path relative to the asset directory, e.g. \"Effects/Torch.stparticles\" (the extension is added when missing)") },
				{ "preset", StringSchema("The preset it starts from (default Empty): " + ParticleSystemEdit::ListPresets()) },
				{ "content", AnyObjectSchema("The effect's content instead of a preset: the \"ParticleSystem\" object of a document, as vfx.get's "
					"content shows it") } }, { "path" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				std::string path = arguments.GetString("path");
				const std::string preset = arguments.GetString("preset", "Empty");
				const nlohmann::json* given = arguments.FindObject("content");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (given && arguments.Has("preset"))
					return EditorCommandResult::InvalidParameters("Give a preset or content, not both");
				const std::string extension = StringUtils::ToLower(FileSystem::ToUTF8(FileSystem::FromUTF8(path).extension()));
				if (extension.empty())
					path += ".stparticles";
				else if (extension != ".stparticles")
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'path': '{}' is no particle effect file (.stparticles)", path));
				std::optional<nlohmann::json> content = given ? std::optional<nlohmann::json>(*given) : ParticleSystemEdit::MakePresetContent(preset);
				if (!content)
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'preset': there is no preset \"{}\" ({})", preset, ParticleSystemEdit::ListPresets()));
				std::string error;
				std::vector<std::string> warnings;
				const std::optional<std::string> document = ParticleSystemEdit::BuildDocument(*content, &error, &warnings);
				if (!document)
					return EditorCommandResult::InvalidParameters(fmt::format("Invalid particle effect: {}", error));

				const AssetHandle handle = assets->ReserveNativeAsset(path, UUID::Null(), &error);
				if (!handle.IsValid())
					return EditorCommandResult::Fail(error);
				const std::string reserved = assets->GetReservedPath(handle);
				DocumentSaveRequest request;
				DocumentSaveItem& item = request.Items.emplace_back();
				item.Asset = handle;
				item.NewPath = reserved;
				item.Document = *document;
				request.Label = reserved;
				request.Kind = DocumentSaveKind::AssetEdit;
				const Ref<CreateState> state = CreateRef<CreateState>();
				const uint64_t save = context.GetDocumentSaver().Submit(std::move(request), [state](const DocumentSaveStatus& status)
				{
					state->Finished = true;
					state->Written = status.State == DocumentSaveState::Done;
					state->Error = status.Error;
				}, &error);
				if (save == 0)
				{
					assets->ReleaseNativeAssetReservation(handle);
					return EditorCommandResult::Fail(fmt::format("'{}' cannot be saved: {}", reserved, error));
				}
				return EditorCommandResult::Defer([state, handle, reserved, warnings](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					if (!state->Finished)
						return std::nullopt;
					if (!state->Written)
						return EditorCommandResult::Fail(fmt::format("'{}' could not be written: {}", reserved, state->Error));
					EditorAssetManager* assets = context.GetAssetManager();
					// The project was closed (or another opened) since: its history is gone, so no step is recorded.
					if (!assets || !assets->GetMetadata(handle))
						return EditorCommandResult::Fail(fmt::format("The project was closed after '{}' was written", reserved), EditorCommandError::Cancelled);
					context.GetUndoStack().Record(CreateScope<AssetCreateAction>(*assets, fmt::format("Create {}", reserved), handle, reserved));
					return EditorCommandResult::Ok({ { "asset", UUIDToJson(handle) }, { "path", reserved }, { "warnings", warnings } });
				});
			} }));

		registry.Register({ "vfx.get",
			"A particle effect asset: its content (the \"ParticleSystem\" object: Seed, Bounds, LODDistance, CullDistance, Parameters, Emitters with "
			"their Simulation, Modules and Renderer), each emitter's capacity (derived from its spawn settings, or its override) and modules, the "
			"modules it may add, warnings, and whether the loaded effect is saved (false while values previewed with vfx.set {save: false} are not). "
			"moduleTypes lists every module type with its description; modules: true adds each one's fields (types, ranges, units, descriptions).",
			ObjectSchema({
				{ "asset", AssetSchema("Particle effect: handle or path") },
				{ "modules", BoolSchema("Add every module type's field schemas to moduleTypes (default false)") } }, { "asset" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const bool schemas = arguments.GetBool("modules", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string error;
				EditorCommandError kind = EditorCommandError::Failed;
				const std::optional<nlohmann::json> content = ParticleSystemEdit::ReadContent(context, handle, &error, &kind);
				if (!content)
					return EditorCommandResult::Fail(error, kind);
				nlohmann::json result = ParticleSystemEdit::Describe(context, handle, *content);
				result["moduleTypes"] = DescribeModuleTypes(schemas);
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Query, EditorCommandResults::Content, true });

		registry.Register({ "vfx.set",
			"Changes values of a particle effect asset; effects playing it follow in the same frame. Without emitter: the effect's Seed, Bounds "
			"{Center, Extents}, LODDistance, CullDistance. With emitter and no module: its Name (sub-emitters follow), Enabled, Capacity (0: derived). "
			"With module: that module's fields and Enabled (Simulation and Renderer are sections every emitter has; add other modules with "
			"vfx.addModule). Values are read as documents read them: numbers clamped to their field's range; values take a number, {\"Range\": [a, b]}, "
			"{\"Curve\": [[t, v], ...]} or {\"CurveRange\": [curve, curve]}, with \"Parameter\": name; colors [r, g, b, a] or {\"Gradient\" | "
			"\"RandomFromGradient\": {\"Colors\": [[t, r, g, b]], \"Alphas\": [[t, a]]}} or {\"Temperature\": value in kelvin}; textures a handle or "
			"path. By default it saves (in the background; one undo step); save: false only previews the values in the loaded effect. Returns the "
			"effect as vfx.get describes it.",
			ObjectSchema({
				{ "asset", AssetSchema("Particle effect") },
				{ "emitter", EmitterSchema("The emitter whose values change (none: the effect's own)") },
				{ "module", ModuleSchema("The emitter's module whose fields change") },
				{ "properties", AnyObjectSchema("The values, by name, e.g. {\"Rate\": 40} for Spawn or {\"Emission\": 15000, \"Blend\": 1} for Renderer") },
				{ "save", BoolSchema("Save the effect and record an undo step (default true); false previews the values without saving") } },
				{ "asset", "properties" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string emitter = arguments.GetString("emitter", "");
				const std::string module = arguments.GetString("module", "");
				const nlohmann::json& properties = arguments.GetObject("properties");
				const bool save = arguments.GetBool("save", true);
				if (!arguments.IsValid())
					return arguments.Fail();
				const ParticleSystemEdit::AssetResolver resolver = MakeAssetResolver();
				const std::string name = module.empty() ? (emitter.empty() ? "Edit Particle Effect" : fmt::format("Edit Emitter {}", emitter))
					: fmt::format("Edit {}", module);
				return EditEffect(context, handle, name, save, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::SetValues(content, emitter, module, properties, resolver, outError);
				});
			} });

		registry.Register({ "vfx.addEmitter",
			"Adds an emitter to a particle effect: a copy of the emitter copyOf names, else a plain one (a spawn rate, a shape and initial values). "
			"One undo step. Returns the effect as vfx.get describes it, with emitter: the new emitter's name.",
			ObjectSchema({
				{ "asset", AssetSchema("Particle effect") },
				{ "name", StringSchema("Its name, unique in the effect (default: \"Emitter\" or the copied one's, numbered)") },
				{ "copyOf", EmitterSchema("An emitter to copy") } }, { "asset" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string name = arguments.GetString("name", "");
				const std::string copyOf = arguments.GetString("copyOf", "");
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string added;
				EditorCommandResult result = EditEffect(context, handle, "Add Emitter", true, [&](nlohmann::json& content, std::string* outError)
				{
					const std::optional<std::string> made = ParticleSystemEdit::AddEmitter(content, name, copyOf, outError);
					if (made)
						added = *made;
					return made.has_value();
				});
				if (result.Success)
					result.Value["emitter"] = added;
				return result;
			} });

		registry.Register({ "vfx.removeEmitter",
			"Removes an emitter from a particle effect, with the sub-emitter entries that spawned it (an effect keeps one emitter). One undo step. "
			"Returns the effect as vfx.get describes it.",
			ObjectSchema({ { "asset", AssetSchema("Particle effect") }, { "emitter", EmitterSchema("The emitter") } }, { "asset", "emitter" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string emitter = arguments.GetString("emitter");
				if (!arguments.IsValid())
					return arguments.Fail();
				return EditEffect(context, handle, fmt::format("Remove Emitter {}", emitter), true, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::RemoveEmitter(content, emitter, outError);
				});
			} });

		registry.Register({ "vfx.addModule",
			"Adds a module to an emitter of a particle effect, at its default values, where modules are ordered (an emitter has each type once; "
			"vfx.get lists the modules it may add). One undo step. Returns the effect as vfx.get describes it.",
			ObjectSchema({ { "asset", AssetSchema("Particle effect") }, { "emitter", EmitterSchema("The emitter") },
				{ "module", ModuleSchema("The module type") } }, { "asset", "emitter", "module" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string emitter = arguments.GetString("emitter");
				const std::string module = arguments.GetString("module");
				if (!arguments.IsValid())
					return arguments.Fail();
				return EditEffect(context, handle, fmt::format("Add {}", module), true, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::AddModule(content, emitter, module, outError);
				});
			} });

		registry.Register({ "vfx.removeModule",
			"Removes a module from an emitter of a particle effect (the Simulation and Renderer sections stay). One undo step. Returns the effect as "
			"vfx.get describes it.",
			ObjectSchema({ { "asset", AssetSchema("Particle effect") }, { "emitter", EmitterSchema("The emitter") },
				{ "module", ModuleSchema("The module type") } }, { "asset", "emitter", "module" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				const std::string emitter = arguments.GetString("emitter");
				const std::string module = arguments.GetString("module");
				if (!arguments.IsValid())
					return arguments.Fail();
				return EditEffect(context, handle, fmt::format("Remove {}", module), true, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::RemoveModule(content, emitter, module, outError);
				});
			} });

		registry.Register({ "vfx.setParameter",
			"Adds or changes a user parameter of a particle effect (what scripts set while it plays, ParticleSystem.SetParameter): a Float multiplies "
			"the values that name it (\"Parameter\": name), a Color the colors. rename renames it and its uses; remove removes it (refused while values "
			"name it). One undo step. Returns the effect as vfx.get describes it.",
			ObjectSchema({
				{ "asset", AssetSchema("Particle effect") },
				{ "name", StringSchema("The parameter's name") },
				{ "type", StringSchema("Float, Vector3 or Color (a new parameter: Float)") },
				{ "default", nlohmann::json { { "description", "Its default: a number, or [x, y, z, w]" } } },
				{ "rename", StringSchema("A new name for it and its uses") },
				{ "remove", BoolSchema("Remove it (default false)") } }, { "asset", "name" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "asset", AssetType::ParticleSystem);
				ParticleSystemEdit::ParameterChange change;
				change.Name = arguments.GetString("name");
				change.Type = arguments.GetString("type", "");
				change.Rename = arguments.GetString("rename", "");
				change.Remove = arguments.GetBool("remove", false);
				if (arguments.Has("default"))
					change.Default = parameters["default"];
				if (!arguments.IsValid())
					return arguments.Fail();
				if (change.Remove && (!change.Type.empty() || change.Default || !change.Rename.empty()))
					return EditorCommandResult::InvalidParameters("remove takes no type, default or rename");
				const std::string name = change.Remove ? fmt::format("Remove Parameter {}", change.Name) : fmt::format("Set Parameter {}", change.Name);
				return EditEffect(context, handle, name, true, [&](nlohmann::json& content, std::string* outError)
				{
					return ParticleSystemEdit::SetParameter(content, change, outError);
				});
			} });
	}

}
