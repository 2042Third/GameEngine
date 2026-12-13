#include "Editor/AssetFileAction.h"
#include "Editor/CommandUtils.h"
#include "Editor/DocumentSaver.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ParticleSystemEdit.h"
#include "Editor/SceneEdit.h"
#include "Editor/VFXPreview.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/ParticleModules.h>
#include <Strata/VFX/ParticleWorld.h>
#include <Strata/VFX/VFXComponents.h>

#include <cmath>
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

		// A new effect document being written (vfx.create, vfx.addPreset): the saver's completion sets it.
		struct CreateState
		{
			AssetHandle Asset = UUID::Null();
			std::string Path; // Reserved for it, relative to the asset directory
			bool Finished = false;
			bool Written = false;
			std::string Error;
		};

		// Reserves `path` for a new effect and hands its document to the DocumentSaver, which writes it in the background and
		// never over a file: null with the reason when the path is taken or the saver refuses.
		Ref<CreateState> BeginCreate(EditorContext& context, EditorAssetManager& assets, const std::string& path, std::string document, std::string* outError)
		{
			const AssetHandle handle = assets.ReserveNativeAsset(path, UUID::Null(), outError);
			if (!handle.IsValid())
				return nullptr;
			const Ref<CreateState> state = CreateRef<CreateState>();
			state->Asset = handle;
			state->Path = assets.GetReservedPath(handle);
			DocumentSaveRequest request;
			DocumentSaveItem& item = request.Items.emplace_back();
			item.Asset = handle;
			item.NewPath = state->Path;
			item.Document = std::move(document);
			request.Label = state->Path;
			request.Kind = DocumentSaveKind::AssetEdit;
			std::string error;
			const uint64_t save = context.GetDocumentSaver().Submit(std::move(request), [state](const DocumentSaveStatus& status)
			{
				state->Finished = true;
				state->Written = status.State == DocumentSaveState::Done;
				state->Error = status.Error;
			}, &error);
			if (save == 0)
			{
				assets.ReleaseNativeAssetReservation(handle);
				if (outError)
					*outError = fmt::format("'{}' cannot be saved: {}", state->Path, error);
				return nullptr;
			}
			return state;
		}

		// A create's outcome once its document is written: nullopt while it is not, a failure, or Ok (null) with its undo step
		// (AssetCreateAction) recorded.
		std::optional<EditorCommandResult> FinishCreate(EditorContext& context, const CreateState& state)
		{
			if (!state.Finished)
				return std::nullopt;
			if (!state.Written)
				return EditorCommandResult::Fail(fmt::format("'{}' could not be written: {}", state.Path, state.Error));
			EditorAssetManager* assets = context.GetAssetManager();
			// The project was closed (or another opened) since: its history is gone, so no step is recorded.
			if (!assets || !assets->GetMetadata(state.Asset))
				return EditorCommandResult::Fail(fmt::format("The project was closed after '{}' was written", state.Path), EditorCommandError::Cancelled);
			context.GetUndoStack().Record(CreateScope<AssetCreateAction>(*assets, fmt::format("Create {}", state.Path), state.Asset, state.Path));
			return EditorCommandResult::Ok();
		}

		// An entity playing `effect` at `translation` (under `parent`, when valid), one undo step: vfx.addPreset's.
		EditorCommandResult AddEffectEntity(EditorContext& context, Scene& scene, AssetHandle effect, const std::string& name, const glm::vec3& translation,
			UUID parentId, nlohmann::json result)
		{
			std::string error;
			if (!context.CheckSceneEditable(&error))
				return EditorCommandResult::Fail(error);
			Entity parent;
			if (parentId.IsValid())
			{
				parent = scene.GetEntityByUUID(parentId);
				if (!parent)
					return EditorCommandResult::Fail("The parent was deleted before the effect was ready: no entity was added");
			}
			SceneEditTransaction transaction(scene, fmt::format("Add {}", name), {});
			Entity entity = parent ? scene.CreateChildEntity(parent, name) : scene.CreateEntity(name);
			if (!entity)
				return RollBackEdit(transaction, fmt::format("The scene is full: it holds at most {} entities", Scene::c_MaxEntities), EditorCommandError::Failed);
			transaction.TrackCreated(entity.GetUUID());
			// Added directly: the component is hidden from the component commands until the effect editor and its pass land (VFX
			// integration).
			entity.AddComponent<ParticleSystemComponent>().Effect = effect;
			TransformComponent& transform = entity.GetComponent<TransformComponent>();
			transform.Translation = translation;
			entity.MarkModified<TransformComponent>();
			SceneEdit::MakeNameUnique(scene, entity);
			result["id"] = UUIDToJson(entity.GetUUID());
			return FinishEdit(context, transaction, std::move(result));
		}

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

		const char* InstanceStateToString(ParticleInstanceState state)
		{
			switch (state)
			{
				case ParticleInstanceState::Stopped: return "Stopped";
				case ParticleInstanceState::Playing: return "Playing";
				case ParticleInstanceState::Paused: return "Paused";
			}
			return "Stopped";
		}

		const char* PreviewStateToString(VFXPreview::State state)
		{
			switch (state)
			{
				case VFXPreview::State::Playing: return "Playing";
				case VFXPreview::State::Paused: return "Paused";
				case VFXPreview::State::Stopped: return "Stopped";
			}
			return "Playing";
		}

		nlohmann::json DescribeSpawnCounts(const std::vector<uint64_t>& counts)
		{
			nlohmann::json spawned = nlohmann::json::array();
			for (const uint64_t count : counts)
				spawned.push_back(count);
			return spawned;
		}

		// What vfx.preview answers: the preview's state and its effects.
		nlohmann::json DescribePreview(const VFXPreview& preview)
		{
			nlohmann::json pinned = nlohmann::json::array();
			for (const UUID entity : preview.GetPinned())
				pinned.push_back(UUIDToJson(entity));
			nlohmann::json effects = nlohmann::json::array();
			for (const VFXPreview::EffectStatus& status : preview.GetStatus())
			{
				effects.push_back({ { "entity", UUIDToJson(status.Entity) }, { "effect", UUIDToJson(status.Effect) }, { "time", status.Time },
					{ "state", InstanceStateToString(status.InstanceState) }, { "loaded", status.Loaded }, { "alive", status.Alive },
					{ "capacity", status.Capacity }, { "spawned", DescribeSpawnCounts(status.SpawnCounts) }, { "refused", status.Instance == 0 } });
			}
			return { { "state", PreviewStateToString(preview.GetState()) }, { "speed", preview.GetSpeed() }, { "all", preview.GetPlayAll() },
				{ "bounds", preview.GetShowBounds() }, { "pinned", std::move(pinned) }, { "effects", std::move(effects) } };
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

				const Ref<CreateState> state = BeginCreate(context, *assets, path, *document, &error);
				if (!state)
					return EditorCommandResult::Fail(error);
				return EditorCommandResult::Defer([state, warnings](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					std::optional<EditorCommandResult> finished = FinishCreate(context, *state);
					if (finished && finished->Success)
						finished->Value = { { "asset", UUIDToJson(state->Asset) }, { "path", state->Path }, { "warnings", warnings } };
					return finished;
				});
			} }));

		registry.Register(MayDefer({ "vfx.addPreset",
			"Adds an entity playing a preset particle effect (the Scene view's Shift+A > Effects): the project's Effects/<Preset>.stparticles, made "
			"from the preset the first time (in the background, its own undo step) and reused afterwards, even when it was changed since. The "
			"entity's origin goes at translation (an effect plays around its origin). One undo step for the entity. Presets: "
			+ ParticleSystemEdit::ListPresets() + ". Returns {id, asset, path, created}.",
			ObjectSchema({
				{ "preset", StringSchema("The preset: " + ParticleSystemEdit::ListPresets()) },
				{ "translation", Vec3Schema("Where its origin goes, in world space (or under parent; default [0, 0, 0])") },
				{ "parent", OptionalEntitySchema("Parent of the new entity; null or omitted for the top level") } }, { "preset" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				const Ref<Scene> scene = context.GetActiveScene();
				CommandArguments arguments(parameters);
				const std::string preset = arguments.GetString("preset");
				const Entity parent = arguments.FindEntity(*scene, "parent");
				glm::vec3 translation(0.0f);
				if (arguments.Has("translation"))
				{
					const std::optional<glm::vec3> given = ReadVec3(parameters["translation"]);
					if (!given)
						arguments.SetError("Parameter 'translation' must be three finite numbers");
					else
						translation = *given;
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				std::string name;
				for (const std::string_view known : ParticleSystemEdit::GetPresetNames())
				{
					if (StringUtils::ToLower(std::string(known)) == StringUtils::ToLower(preset))
						name = known;
				}
				if (name.empty())
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'preset': there is no preset \"{}\" ({})", preset, ParticleSystemEdit::ListPresets()));
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(error);

				const std::string path = fmt::format("Effects/{}.stparticles", name);
				const UUID parentId = parent ? parent.GetUUID() : UUID::Null();
				if (const std::optional<FoundAsset> found = FindAsset(path))
				{
					if (found->Type != AssetType::ParticleSystem)
						return EditorCommandResult::Fail(fmt::format("'{}' is a {}, not the preset's particle effect", path, AssetTypeToString(found->Type)));
					return AddEffectEntity(context, *scene, found->Handle, name, translation, parentId,
						{ { "asset", UUIDToJson(found->Handle) }, { "path", path }, { "created", false } });
				}
				const std::optional<std::string> document = ParticleSystemEdit::BuildDocument(*ParticleSystemEdit::MakePresetContent(name), &error);
				if (!document)
					return EditorCommandResult::Fail(fmt::format("The {} preset does not bake: {}", name, error));
				const Ref<CreateState> state = BeginCreate(context, *assets, path, *document, &error);
				if (!state)
					return EditorCommandResult::Fail(error);
				const std::weak_ptr<Scene> target = scene;
				return EditorCommandResult::Defer([state, target, name, translation, parentId](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					std::optional<EditorCommandResult> finished = FinishCreate(context, *state);
					if (!finished || !finished->Success)
						return finished;
					const Ref<Scene> scene = target.lock();
					if (!scene || scene != context.GetActiveScene())
					{
						return EditorCommandResult::Fail(fmt::format("'{}' was made, but the active scene changed (play started or stopped, or another scene "
							"opened) before the entity was added", state->Path));
					}
					return AddEffectEntity(context, *scene, state->Asset, name, translation, parentId,
						{ { "asset", UUIDToJson(state->Asset) }, { "path", state->Path }, { "created", true } });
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

		registry.Register(MayDefer({ "vfx.preview",
			"Plays particle effects in the Scene views while the scene is edited, without changing it (in Play and Simulate effects play by "
			"themselves): the selection's effects, the entities given here (pinned: they play whatever is selected; [] clears them) and with "
			"all: true every effect of the scene. action: play, pause, stop (removes the particles), restart, or seek (re-simulates from the "
			"start to time in the scene's fixed steps and pauses there, so viewport.capture shows the same image every run; waits for the "
			"effects' assets). speed multiplies their time; bounds draws their bounds. Returns the preview's state and each previewed effect: "
			"its time, state, capacity and spawns per emitter.",
			ObjectSchema({
				{ "entities", EntityArraySchema("Entities with a ParticleSystem component to preview whatever is selected; [] clears them") },
				{ "all", BoolSchema("Preview every effect of the scene (the Scene view's option)") },
				{ "action", StringSchema("play, pause, stop, restart or seek (none: only the other options change)") },
				{ "time", NumberRangeSchema("seek: seconds of preview time from the start", 0.0, VFXPreview::c_MaxSeekSeconds) },
				{ "speed", NumberRangeSchema("Multiplies the effects' time", 0.0, ParticleWorld::c_MaxSpeed) },
				{ "bounds", BoolSchema("Draw the previewed effects' bounds") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const std::string action = arguments.GetString("action", "");
				const bool hasAll = arguments.Has("all");
				const bool all = arguments.GetBool("all", false);
				const bool hasBounds = arguments.Has("bounds");
				const bool bounds = arguments.GetBool("bounds", false);
				std::optional<double> time;
				std::optional<float> speed;
				for (const char* name : { "time", "speed" })
				{
					const auto value = parameters.find(name);
					if (value == parameters.end())
						continue;
					if (!value->is_number() || !std::isfinite(value->get<double>()))
					{
						arguments.SetError(fmt::format("Parameter '{}' must be a number", name));
						continue;
					}
					if (std::string_view(name) == "time")
						time = value->get<double>();
					else
						speed = value->get<float>();
				}
				std::optional<std::vector<UUID>> pinned;
				if (const auto value = parameters.find("entities"); value != parameters.end())
				{
					pinned.emplace();
					if (!value->is_array())
						arguments.SetError("Parameter 'entities' must be an array of entity UUIDs");
					else
					{
						for (const nlohmann::json& item : *value)
						{
							const std::optional<UUID> id = UUIDFromJson(item);
							const Entity entity = id ? context.GetEditScene()->GetEntityByUUID(*id) : Entity();
							if (!entity)
							{
								arguments.SetError(fmt::format("Parameter 'entities': {} is no entity of the edited scene", item.dump()));
								break;
							}
							if (!entity.HasComponent<ParticleSystemComponent>())
							{
								arguments.SetError(fmt::format("Parameter 'entities': '{}' has no ParticleSystem component", entity.GetName()));
								break;
							}
							pinned->push_back(*id);
						}
					}
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!action.empty() && action != "play" && action != "pause" && action != "stop" && action != "restart" && action != "seek")
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'action': \"{}\" is none of play, pause, stop, restart, seek", action));
				if (action == "seek" && !time)
					return EditorCommandResult::InvalidParameters("seek needs time");
				if (time && action != "seek")
					return EditorCommandResult::InvalidParameters("time is for action seek");
				if (time && (*time < 0.0 || *time > VFXPreview::c_MaxSeekSeconds))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'time' must be between 0 and {}", VFXPreview::c_MaxSeekSeconds));
				if (speed && (*speed < 0.0f || *speed > ParticleWorld::c_MaxSpeed))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'speed' must be between 0 and {}", ParticleWorld::c_MaxSpeed));
				VFXPreview* preview = context.FindVFXPreview();
				if (!preview || context.IsPlaying())
					return EditorCommandResult::Fail("The preview plays while the scene is edited: in Play and Simulate effects play by themselves (vfx.stats)");

				if (pinned)
					preview->SetPinned(std::move(*pinned));
				if (hasAll)
					preview->SetPlayAll(all);
				if (hasBounds)
					preview->SetShowBounds(bounds);
				if (speed)
					preview->SetSpeed(*speed);
				// The previewed set as of now, so that the action reaches effects named in this call.
				preview->Update(0.0f, context.GetSelection());
				if (action == "play")
					preview->Play();
				else if (action == "pause")
					preview->Pause();
				else if (action == "stop")
					preview->Stop();
				else if (action == "restart")
					preview->Restart();
				if (action != "seek")
					return EditorCommandResult::Ok(DescribePreview(*preview));
				const double seconds = *time;
				return EditorCommandResult::Defer([seconds](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					VFXPreview* preview = context.FindVFXPreview();
					if (!preview || context.IsPlaying())
						return EditorCommandResult::Fail("The preview ended before the effects loaded (the edited scene changed, or Play started)");
					std::string error;
					switch (preview->Seek(seconds, &error))
					{
						case VFXPreview::SeekResult::Done:
							return EditorCommandResult::Ok(DescribePreview(*preview));
						case VFXPreview::SeekResult::Failed:
							return EditorCommandResult::Fail(error);
						case VFXPreview::SeekResult::Waiting:
							break;
					}
					return std::nullopt;
				});
			}, EditorCommandKind::Session }));

		registry.Register({ "vfx.stats",
			"The particle effects of the scene in view (the running copy in Play and Simulate, else the edited scene's preview): instances, those "
			"waiting for their assets, pool slots allocated and the pool's size, instances refused for want of room, and each instance's entity, "
			"effect, time, state and spawns per emitter. Particles alive need the GPU simulation: this counts what was spawned.",
			ObjectSchema({}),
			[](EditorContext& context, const nlohmann::json&)
			{
				const Ref<Scene>& scene = context.GetActiveScene();
				const ParticleWorld* world = scene ? ParticleWorld::Find(*scene) : nullptr;
				nlohmann::json result = { { "mode", context.IsPlaying() ? "play" : "edit" }, { "instances", 0 }, { "pending", 0 }, { "allocatedParticles", 0 },
					{ "poolSize", 0 }, { "refused", 0 }, { "effects", nlohmann::json::array() } };
				if (!world)
					return EditorCommandResult::Ok(std::move(result));
				result["instances"] = world->GetInstanceCount();
				result["pending"] = world->GetPendingCount();
				result["allocatedParticles"] = world->GetAllocatedParticles();
				result["poolSize"] = world->GetPoolSize();
				result["refused"] = world->GetRefusedCount();
				nlohmann::json& effects = result["effects"];
				AssetManagerBase* assets = scene->GetAssetManager();
				for (const EffectInstanceID instance : world->GetInstances())
				{
					const ParticleInstanceSettings* settings = world->GetInstanceSettings(instance);
					if (!settings)
						continue;
					std::vector<uint64_t> spawned;
					if (const Ref<ParticleSystemAsset> asset = assets ? assets->PeekLoadedAsset<ParticleSystemAsset>(settings->Effect) : nullptr)
					{
						for (uint32_t emitter = 0; emitter < asset->GetData().Emitters.size(); emitter++)
							spawned.push_back(world->GetSpawnCount(instance, emitter));
					}
					effects.push_back({ { "entity", settings->Entity.IsValid() ? UUIDToJson(settings->Entity) : nlohmann::json(nullptr) },
						{ "effect", UUIDToJson(settings->Effect) }, { "time", world->GetTime(instance) }, { "state", InstanceStateToString(world->GetState(instance)) },
						{ "loaded", world->IsLoaded(instance) }, { "alive", world->IsAlive(instance) }, { "spawned", DescribeSpawnCounts(spawned) } });
				}
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Query, EditorCommandResults::Session });
	}

}
