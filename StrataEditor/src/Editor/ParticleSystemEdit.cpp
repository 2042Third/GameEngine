#include "Editor/ParticleSystemEdit.h"

#include "Editor/AssetEdit.h"
#include "Editor/EditorContext.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/VFX/ParticleModules.h>

#include <algorithm>
#include <array>
#include <utility>

namespace Strata
{

	namespace
	{

		// The presets' contents. Starting values from the study's look-dev notes (research/vfx.md, 4.8): flames of the order
		// of 10^4 nits, sparks 5 * 10^4, lit smoke and dust with the albedos of wood smoke and dry soil. No textures: flames,
		// smoke and dust draw the renderer's puff (Shape), whose ragged edge and uneven inside keep them from reading as balls.
		// The flames' color is a blackbody's path from 2100 K down to 1200 K with its brightness falling as it cools (a real
		// flame's tips are far dimmer than its base), so that the body stays orange under the tone mapper's shoulder at dusk
		// instead of washing out; they grow about twice as tall as wide, as tongues of flame do. Sparks bounce on a plane through the effect's origin (where placement puts it on a surface).
		// Smoke and fire smoke stop at colliders (a room's ceiling) and fade near the camera. Judged in the showcase at golden
		// hour and at twilight and in the basic 3D template at noon, with and without TAA.
		constexpr std::string_view c_FirePreset = R"({
			"Bounds": { "Center": [0, 1.4, 0], "Extents": [1, 1.6, 1] },
			"Emitters": [
				{ "Name": "Flames", "Simulation": { "Duration": 2, "Looping": true, "Prewarm": true },
					"Modules": [
						{ "Type": "Spawn", "Rate": 70 },
						{ "Type": "Shape", "Shape": "Cone", "EmitFrom": "Base", "Radius": 0.22, "Angle": 10 },
						{ "Type": "Initial", "Lifetime": { "Range": [0.45, 0.8] }, "Speed": { "Range": [0.4, 0.9] }, "Size": { "Range": [0.25, 0.4] },
							"Rotation": { "Range": [0, 360] }, "AngularVelocity": { "Range": [-60, 60] } },
						{ "Type": "Forces", "Gravity": -0.4, "Drag": 1.5 },
						{ "Type": "Noise", "Strength": 0.6, "Frequency": 1.5, "ScrollSpeed": 0.8 },
						{ "Type": "ColorOverLife", "Color": { "Gradient": { "Colors": [[0, 0.616, 0.178, 0.011], [0.25, 0.96, 0.233, 0], [0.55, 0.378, 0.069, 0],
							[0.8, 0.124, 0.015, 0], [1, 0.042, 0.003, 0]] } }, "Alpha": { "Curve": [[0, 0], [0.15, 1], [1, 0]] } },
						{ "Type": "SizeOverLife", "Size": { "Curve": [[0, 0.6], [0.4, 1], [1, 0.4]] }, "SeparateAxes": true,
							"SizeY": { "Curve": [[0, 0.9], [0.4, 1.8], [1, 0.8]] } },
						{ "Type": "SubEmitters", "Entries": [ { "Trigger": "Death", "Emitter": "Embers", "Count": 1, "Probability": 0.2, "InheritVelocity": 0.5 } ] }
					],
					"Renderer": { "Mode": "Billboard", "Shape": "Puff", "Blend": 0.5, "Emission": 16000, "SoftDistance": 0.3 } },
				{ "Name": "Embers", "Simulation": { "Duration": 2, "Looping": true },
					"Modules": [
						{ "Type": "Initial", "Lifetime": { "Range": [1, 2] }, "Speed": { "Range": [0.3, 1] }, "Size": 0.015,
							"Color": { "Temperature": { "Range": [1400, 1900] } } },
						{ "Type": "Forces", "Gravity": -0.15, "Drag": 0.5 },
						{ "Type": "Noise", "Strength": 2, "Frequency": 2, "ScrollSpeed": 0.5 },
						{ "Type": "ColorOverLife", "Alpha": { "Curve": [[0, 1], [0.7, 1], [1, 0]] } }
					],
					"Renderer": { "Mode": "Stretched", "Blend": 1, "Emission": 30000, "SoftDistance": 0.05 } },
				{ "Name": "Smoke", "Simulation": { "Duration": 4, "Looping": true, "Prewarm": true },
					"Modules": [
						{ "Type": "Spawn", "Rate": 10 },
						{ "Type": "Shape", "Shape": "Cone", "EmitFrom": "Base", "Radius": 0.3, "Angle": 15, "Position": [0, 0.9, 0] },
						{ "Type": "Initial", "Lifetime": { "Range": [3, 4] }, "Speed": { "Range": [0.3, 0.6] }, "Size": { "Range": [0.3, 0.5] },
							"Rotation": { "Range": [0, 360] }, "AngularVelocity": { "Range": [-20, 20] }, "Color": [1, 1, 1, 0.4] },
						{ "Type": "Forces", "Gravity": -0.08, "Drag": 0.4 },
						{ "Type": "Noise", "Strength": 0.4, "Frequency": 0.8, "ScrollSpeed": 0.3 },
						{ "Type": "Collision", "Colliders": true, "RadiusScale": 0.3, "Bounce": 0, "Friction": 0.3 },
						{ "Type": "ColorOverLife", "Alpha": { "Curve": [[0, 0], [0.2, 1], [1, 0]] } },
						{ "Type": "SizeOverLife", "Size": { "Curve": [[0, 0.6], [1, 3]] } }
					],
					"Renderer": { "Mode": "Billboard", "Shape": "Puff", "Lighting": "Lit", "Albedo": [0.5, 0.5, 0.5], "Emission": 0, "SoftDistance": 0.5,
						"Curvature": 0.3, "CameraFade": [0.5, 1.5] } }
			] })";

		constexpr std::string_view c_SmokePreset = R"({
			"Bounds": { "Center": [0, 2.5, 0], "Extents": [2, 2.5, 2] },
			"Emitters": [
				{ "Name": "Smoke", "Simulation": { "Duration": 5, "Looping": true, "Prewarm": true },
					"Modules": [
						{ "Type": "Spawn", "Rate": 20 },
						{ "Type": "Shape", "Shape": "Cone", "EmitFrom": "Base", "Radius": 0.35, "Angle": 12 },
						{ "Type": "Initial", "Lifetime": { "Range": [4, 5] }, "Speed": { "Range": [0.4, 0.8] }, "Size": { "Range": [0.3, 0.5] },
							"Rotation": { "Range": [0, 360] }, "AngularVelocity": { "Range": [-15, 15] }, "Color": [1, 1, 1, 0.45] },
						{ "Type": "Forces", "Gravity": -0.05, "Drag": 0.3 },
						{ "Type": "Noise", "Strength": 0.3, "Frequency": 0.6, "ScrollSpeed": 0.2 },
						{ "Type": "Collision", "Colliders": true, "RadiusScale": 0.3, "Bounce": 0, "Friction": 0.3 },
						{ "Type": "ColorOverLife", "Alpha": { "Curve": [[0, 0], [0.15, 1], [1, 0]] } },
						{ "Type": "SizeOverLife", "Size": { "Curve": [[0, 0.6], [1, 3.5]] } }
					],
					"Renderer": { "Mode": "Billboard", "Shape": "Puff", "Lighting": "Lit", "Albedo": [0.6, 0.6, 0.6], "Emission": 0, "SoftDistance": 0.6,
						"Curvature": 0.3, "CameraFade": [0.5, 1.5] } }
			] })";

		constexpr std::string_view c_SparksPreset = R"({
			"Bounds": { "Center": [0, 1, 0], "Extents": [2.5, 2, 2.5] },
			"Emitters": [
				{ "Name": "Sparks", "Simulation": { "Duration": 1, "Looping": true },
					"Modules": [
						{ "Type": "Spawn", "Rate": 20, "Bursts": [ { "Time": 0, "Count": { "Range": [20, 40] } } ] },
						{ "Type": "Shape", "Shape": "Cone", "EmitFrom": "Base", "Radius": 0.05, "Angle": 35 },
						{ "Type": "Initial", "Lifetime": { "Range": [0.6, 1.4] }, "Speed": { "Range": [3, 6] }, "Size": 0.01 },
						{ "Type": "Forces", "Gravity": 1, "Drag": 0.3 },
						{ "Type": "Collision", "Planes": [ { "Normal": [0, 1, 0], "Height": 0, "Space": "Local" } ], "Bounce": { "Range": [0.3, 0.5] },
							"Friction": 0.2, "LifetimeLoss": 0.2 },
						{ "Type": "ColorOverLife", "Color": { "Temperature": { "Curve": [[0, 2200], [1, 900]] } }, "Alpha": { "Curve": [[0, 1], [0.8, 1], [1, 0]] } }
					],
					"Renderer": { "Mode": "Stretched", "Blend": 1, "Emission": 50000, "SoftDistance": 0.02, "StretchSeconds": 0.02 } }
			] })";

		constexpr std::string_view c_DustPreset = R"({
			"Bounds": { "Center": [0, 0.4, 0], "Extents": [1.5, 0.6, 1.5] },
			"Emitters": [
				{ "Name": "Dust", "Simulation": { "Duration": 2, "Looping": true },
					"Modules": [
						{ "Type": "Spawn", "Rate": 4, "Bursts": [ { "Time": 0, "Count": { "Range": [10, 16] } } ] },
						{ "Type": "Shape", "Shape": "Box", "Scale": [0.6, 0.05, 0.6], "Position": [0, 0.05, 0], "Spherize": 1 },
						{ "Type": "Initial", "Lifetime": { "Range": [1.5, 2.5] }, "Speed": { "Range": [0.3, 0.8] }, "Size": { "Range": [0.25, 0.45] },
							"Rotation": { "Range": [0, 360] }, "AngularVelocity": { "Range": [-10, 10] }, "Color": [1, 1, 1, 0.8] },
						{ "Type": "Forces", "Gravity": 0.02, "Drag": 2 },
						{ "Type": "ColorOverLife", "Alpha": { "Curve": [[0, 0], [0.1, 1], [1, 0]] } },
						{ "Type": "SizeOverLife", "Size": { "Curve": [[0, 0.5], [1, 2]] } }
					],
					"Renderer": { "Mode": "Billboard", "Shape": "Puff", "Lighting": "Lit", "Albedo": [0.62, 0.55, 0.45], "Emission": 0, "SoftDistance": 0.3,
						"Curvature": 0.3, "CameraFade": [0.5, 1.5] } }
			] })";

		constexpr std::string_view c_EmptyPreset = R"({
			"Emitters": [
				{ "Name": "Emitter", "Simulation": {},
					"Modules": [ { "Type": "Spawn", "Rate": 10 }, { "Type": "Shape" }, { "Type": "Initial" } ],
					"Renderer": {} }
			] })";

		constexpr std::array<std::string_view, 5> c_PresetNames = { "Fire", "Smoke", "Sparks", "Dust", "Empty" };
		constexpr std::array<std::string_view, 5> c_PresetContents = { c_FirePreset, c_SmokePreset, c_SparksPreset, c_DustPreset, c_EmptyPreset };

		bool Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		}

		const ParticleModuleRegistry& GetRegistry()
		{
			return ParticleModuleRegistry::GetProcessRegistry();
		}

		std::span<const uint8_t> AsBytes(const std::string& text)
		{
			return { reinterpret_cast<const uint8_t*>(text.data()), text.size() };
		}

		// The content of a document, read leniently (what a newer engine wrote loads with warnings) and written back in the
		// canonical form, so edits start from every member and field at hand.
		std::optional<nlohmann::json> CanonicalContent(const nlohmann::json& document, std::string* outError, std::vector<std::string>* outDropped)
		{
			const nlohmann::json* content = document.is_object() ? JsonUtils::Find(document, "ParticleSystem") : nullptr;
			if (!content || !content->is_object())
			{
				Fail(outError, "The document has no \"ParticleSystem\" object");
				return std::nullopt;
			}
			std::vector<std::string> warnings;
			const std::optional<ParticleSystemData> data = ParticleSystemAsset::DataFromJson(*content, GetRegistry(), &warnings, outError);
			if (!data)
				return std::nullopt;
			// What this engine does not know is not in the canonical form: a saved edit drops it, and says so.
			if (outDropped)
			{
				for (std::string& warning : warnings)
					outDropped->push_back(fmt::format("Not kept by a saved edit (this engine does not know it): {}", warning));
			}
			return ParticleSystemAsset::DataToJson(*data, GetRegistry());
		}

		nlohmann::json& GetEmitters(nlohmann::json& content)
		{
			nlohmann::json& emitters = content["Emitters"];
			if (!emitters.is_array())
				emitters = nlohmann::json::array();
			return emitters;
		}

		std::string ListEmitterNames(const nlohmann::json& content)
		{
			std::string names;
			const nlohmann::json* emitters = JsonUtils::Find(content, "Emitters");
			if (!emitters || !emitters->is_array())
				return names;
			for (const nlohmann::json& emitter : *emitters)
			{
				const nlohmann::json* name = emitter.is_object() ? JsonUtils::Find(emitter, "Name") : nullptr;
				names += fmt::format("{}\"{}\"", names.empty() ? "" : ", ", name && name->is_string() ? name->get<std::string>() : std::string());
			}
			return names;
		}

		bool HasEmitterNamed(const nlohmann::json& content, std::string_view name)
		{
			const nlohmann::json* emitters = JsonUtils::Find(content, "Emitters");
			if (!emitters || !emitters->is_array())
				return false;
			return std::any_of(emitters->begin(), emitters->end(), [name](const nlohmann::json& emitter)
			{
				const nlohmann::json* found = emitter.is_object() ? JsonUtils::Find(emitter, "Name") : nullptr;
				return found && found->is_string() && found->get_ref<const std::string&>() == name;
			});
		}

		// The sub-emitter entries of every emitter (their "Emitter" members name the child), for renames and removals.
		template<typename Function>
		void ForEachSubEmitterEntry(nlohmann::json& content, Function&& function)
		{
			for (nlohmann::json& emitter : GetEmitters(content))
			{
				nlohmann::json* modules = emitter.is_object() ? &emitter["Modules"] : nullptr;
				if (!modules || !modules->is_array())
					continue;
				for (nlohmann::json& module : *modules)
				{
					if (!module.is_object() || JsonUtils::GetString(module, "Type") != "SubEmitters")
						continue;
					nlohmann::json& entries = module["Entries"];
					if (entries.is_array())
						function(entries);
				}
			}
		}

		// Counts the values naming a parameter ("Parameter": name) in the emitters, renaming them when `rename` is given.
		uint32_t VisitParameterUses(nlohmann::json& json, std::string_view name, const std::string* rename)
		{
			uint32_t uses = 0;
			if (json.is_object())
			{
				for (auto& [key, value] : json.items())
				{
					if (key == "Parameter" && value.is_string() && value.get_ref<const std::string&>() == name)
					{
						uses++;
						if (rename)
							value = *rename;
					}
					else
						uses += VisitParameterUses(value, name, rename);
				}
			}
			else if (json.is_array())
			{
				for (nlohmann::json& value : json)
					uses += VisitParameterUses(value, name, rename);
			}
			return uses;
		}

		nlohmann::json* FindParameterEntry(nlohmann::json& content, std::string_view name)
		{
			nlohmann::json& parameters = content["Parameters"];
			if (!parameters.is_array())
				parameters = nlohmann::json::array();
			for (nlohmann::json& parameter : parameters)
			{
				if (parameter.is_object() && JsonUtils::GetString(parameter, "Name") == name)
					return &parameter;
			}
			return nullptr;
		}

		std::string ListFieldNames(const ParticleModuleDescriptor& descriptor, bool withEnabled)
		{
			std::string names = withEnabled ? "Enabled" : "";
			for (const ParticleFieldDescriptor& field : descriptor.Fields)
				names += (names.empty() ? "" : ", ") + field.Name;
			return names;
		}

		// A module's object of an emitter: a section, or the module of the type in its "Modules"; null with the reason.
		nlohmann::json* FindModuleObject(nlohmann::json& emitter, std::string_view module, std::string* outError)
		{
			const ParticleModuleDescriptor* descriptor = GetRegistry().Find(module);
			if (!descriptor)
			{
				std::string types;
				for (const ParticleModuleDescriptor* known : GetRegistry().GetAll())
					types += (types.empty() ? "" : ", ") + known->Type;
				Fail(outError, fmt::format("There is no module type \"{}\" (module types: {})", module, types));
				return nullptr;
			}
			if (descriptor->Section)
			{
				nlohmann::json& section = emitter[descriptor->Type];
				if (!section.is_object())
					section = nlohmann::json::object();
				return &section;
			}
			nlohmann::json& modules = emitter["Modules"];
			if (modules.is_array())
			{
				for (nlohmann::json& object : modules)
				{
					if (object.is_object() && JsonUtils::GetString(object, "Type") == module)
						return &object;
				}
			}
			Fail(outError, fmt::format("The emitter \"{}\" has no {} module (vfx.addModule adds it)", JsonUtils::GetString(emitter, "Name"), module));
			return nullptr;
		}

	}

	namespace ParticleSystemEdit
	{

		std::span<const std::string_view> GetPresetNames()
		{
			return c_PresetNames;
		}

		std::optional<nlohmann::json> MakePresetContent(std::string_view preset)
		{
			for (size_t index = 0; index < c_PresetNames.size(); index++)
			{
				if (StringUtils::ToLower(std::string(c_PresetNames[index])) != StringUtils::ToLower(std::string(preset)))
					continue;
				std::optional<nlohmann::json> content = JsonUtils::Parse(c_PresetContents[index]);
				ST_CORE_ASSERT(content, "The {} preset's content is valid JSON", c_PresetNames[index]);
				return content;
			}
			return std::nullopt;
		}

		std::string ListPresets()
		{
			std::string names;
			for (const std::string_view name : c_PresetNames)
				names += fmt::format("{}{}", names.empty() ? "" : ", ", name);
			return names;
		}

		std::optional<std::string> BuildDocument(const nlohmann::json& content, std::string* outError, std::vector<std::string>* outWarnings)
		{
			std::string error;
			const std::optional<ParticleSystemData> data = ParticleSystemAsset::DataFromJson(content, GetRegistry(), nullptr, &error);
			if (!data)
			{
				Fail(outError, error);
				return std::nullopt;
			}
			return BuildDocument(*data, outError, outWarnings);
		}

		std::optional<std::string> BuildDocument(const ParticleSystemData& data, std::string* outError, std::vector<std::string>* outWarnings)
		{
			const Ref<ParticleSystemAsset> asset = ParticleSystemAsset::Create(data, GetRegistry(), outError, outWarnings);
			if (!asset)
				return std::nullopt;
			return JsonUtils::Dump(asset->Serialize(), 1, '\t') + "\n";
		}

		std::optional<nlohmann::json> ReadContent(EditorContext& context, AssetHandle effect, std::string* outError, EditorCommandError* outErrorKind,
			std::vector<std::string>* outDropped)
		{
			auto fail = [outError, outErrorKind](std::string message, EditorCommandError kind) -> std::optional<nlohmann::json>
			{
				Fail(outError, std::move(message));
				if (outErrorKind)
					*outErrorKind = kind;
				return std::nullopt;
			};

			const EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return fail("No project is open (project.open or project.create)", EditorCommandError::Failed);
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(effect);
			if (!metadata || metadata->Type != AssetType::ParticleSystem)
				return fail(fmt::format("{} is not a particle effect of the project", effect.ToString()), EditorCommandError::InvalidParameters);
			std::vector<uint8_t> bytes;
			std::string error;
			if (!AssetEdit::ReadDocument(context, effect, bytes, &error))
				return fail(error, EditorCommandError::Failed);
			const std::optional<nlohmann::json> document = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), &error);
			if (!document)
				return fail(fmt::format("'{}' is not valid JSON: {}", metadata->Path, error), EditorCommandError::Failed);
			std::optional<nlohmann::json> content = CanonicalContent(*document, &error, outDropped);
			if (!content)
				return fail(fmt::format("'{}' cannot be read: {}", metadata->Path, error), EditorCommandError::Failed);
			return content;
		}

		bool MatchesPreset(EditorContext& context, AssetHandle effect, std::string_view preset)
		{
			const std::optional<nlohmann::json> content = ReadContent(context, effect);
			const std::optional<nlohmann::json> made = MakePresetContent(preset);
			if (!content || !made)
				return false;
			std::vector<std::string> warnings;
			const std::optional<ParticleSystemData> data = ParticleSystemAsset::DataFromJson(*made, GetRegistry(), &warnings);
			return data && *content == ParticleSystemAsset::DataToJson(*data, GetRegistry());
		}

		bool WriteContent(EditorContext& context, AssetHandle effect, const nlohmann::json& content, const Edit& edit, std::string* outError,
			EditorCommandError* outErrorKind, std::vector<std::string>* outWarnings)
		{
			auto fail = [outError, outErrorKind](std::string message, EditorCommandError kind)
			{
				if (outErrorKind)
					*outErrorKind = kind;
				return Fail(outError, std::move(message));
			};

			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return fail("No project is open (project.open or project.create)", EditorCommandError::Failed);
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(effect);
			if (!metadata || metadata->Type != AssetType::ParticleSystem)
				return fail(fmt::format("{} is not a particle effect of the project", effect.ToString()), EditorCommandError::InvalidParameters);
			std::string error;
			const std::optional<std::string> document = BuildDocument(content, &error, outWarnings);
			if (!document)
				return fail(fmt::format("Invalid particle effect: {}", error), EditorCommandError::InvalidParameters);
			const std::span<const uint8_t> after = AsBytes(*document);
			if (edit.Preview)
			{
				if (!AssetEdit::PreviewDocument(*assets, effect, after, &error))
					return fail(error, EditorCommandError::Failed);
				return true;
			}
			std::vector<uint8_t> before;
			if (!AssetEdit::ReadDocument(context, effect, before, &error))
				return fail(error, EditorCommandError::Failed);
			if (std::equal(before.begin(), before.end(), after.begin(), after.end()))
			{
				// Nothing to save, but a preview may have changed the loaded effect: it shows the document again.
				if (!IsSaved(context, effect, &content) && !AssetEdit::PreviewDocument(*assets, effect, after, &error))
					return fail(error, EditorCommandError::Failed);
				return true;
			}
			if (!AssetEdit::SaveDocument(context, effect, after, &error))
				return fail(error, EditorCommandError::Failed);
			context.GetUndoStack().Record(CreateScope<AssetDocumentAction>(context, effect, edit.Name, std::move(before),
				std::vector<uint8_t>(after.begin(), after.end()), edit.MergeKey));
			return true;
		}

		bool WriteData(EditorContext& context, AssetHandle effect, const ParticleSystemData& data, const Edit& edit, std::string* outError,
			EditorCommandError* outErrorKind)
		{
			return WriteContent(context, effect, ParticleSystemAsset::DataToJson(data, GetRegistry()), edit, outError, outErrorKind);
		}

		bool IsSaved(EditorContext& context, AssetHandle effect, const nlohmann::json* saved)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets || assets->GetAssetState(effect) != AssetState::Ready)
				return true; // Nothing loaded differs from the document
			const Ref<Asset> loaded = assets->PeekLoadedAsset(effect);
			if (!loaded || loaded->GetType() != AssetType::ParticleSystem)
				return true;
			std::optional<nlohmann::json> read;
			if (!saved)
			{
				read = ReadContent(context, effect);
				if (!read)
					return true;
				saved = &*read;
			}
			const std::optional<ParticleSystemData> data = ParticleSystemAsset::DataFromJson(*saved, GetRegistry(), nullptr);
			return !data || *data == std::static_pointer_cast<ParticleSystemAsset>(loaded)->GetData();
		}

		std::optional<size_t> FindEmitter(const nlohmann::json& content, std::string_view emitter, std::string* outError)
		{
			const nlohmann::json* emitters = JsonUtils::Find(content, "Emitters");
			const size_t count = emitters && emitters->is_array() ? emitters->size() : 0;
			for (size_t index = 0; index < count; index++)
			{
				const nlohmann::json& entry = (*emitters)[index];
				if (entry.is_object() && JsonUtils::GetString(entry, "Name") == emitter)
					return index;
			}
			// An index, when no emitter has that name.
			if (!emitter.empty() && std::all_of(emitter.begin(), emitter.end(), [](char character) { return character >= '0' && character <= '9'; })
				&& emitter.size() < 6)
			{
				const size_t index = static_cast<size_t>(std::stoul(std::string(emitter)));
				if (index < count)
					return index;
			}
			Fail(outError, fmt::format("The effect has no emitter \"{}\" (its emitters: {})", emitter, ListEmitterNames(content)));
			return std::nullopt;
		}

		bool SetValues(nlohmann::json& content, std::string_view emitter, std::string_view module, const nlohmann::json& values, const AssetResolver& resolveAsset,
			std::string* outError)
		{
			if (!values.is_object() || values.empty())
				return Fail(outError, "The values must be an object with at least one member");
			nlohmann::json changed = content;

			if (emitter.empty())
			{
				if (!module.empty())
					return Fail(outError, "A module belongs to an emitter: name the emitter too");
				for (const auto& [key, value] : values.items())
				{
					if (key == "Seed" || key == "LODDistance" || key == "CullDistance")
						changed[key] = value;
					else if (key == "Bounds")
					{
						if (!value.is_object())
							return Fail(outError, "\"Bounds\" must be an object {Center, Extents}");
						for (const auto& [member, vector] : value.items())
						{
							if (member != "Center" && member != "Extents")
								return Fail(outError, fmt::format("\"Bounds\" has no member \"{}\" (Center, Extents)", member));
							changed["Bounds"][member] = vector;
						}
					}
					else
						return Fail(outError, fmt::format("An effect has no value \"{}\" (Seed, Bounds, LODDistance, CullDistance; an emitter's values need emitter)", key));
				}
				content = std::move(changed);
				return true;
			}

			const std::optional<size_t> index = FindEmitter(changed, emitter, outError);
			if (!index)
				return false;
			nlohmann::json& target = GetEmitters(changed)[*index];
			if (module.empty())
			{
				for (const auto& [key, value] : values.items())
				{
					if (key == "Enabled" || key == "Capacity")
						target[key] = value;
					else if (key == "Name")
					{
						if (!value.is_string() || value.get_ref<const std::string&>().empty())
							return Fail(outError, "\"Name\" must be a non-empty string");
						const std::string oldName = JsonUtils::GetString(target, "Name");
						const std::string& newName = value.get_ref<const std::string&>();
						if (newName != oldName && HasEmitterNamed(changed, newName))
							return Fail(outError, fmt::format("An emitter is named \"{}\" already", newName));
						target["Name"] = newName;
						// Sub-emitters name their children: they follow the rename.
						ForEachSubEmitterEntry(changed, [&](nlohmann::json& entries)
						{
							for (nlohmann::json& entry : entries)
							{
								if (entry.is_object() && JsonUtils::GetString(entry, "Emitter") == oldName)
									entry["Emitter"] = newName;
							}
						});
					}
					else
						return Fail(outError, fmt::format("An emitter has no value \"{}\" (Name, Enabled, Capacity; a module's values need module)", key));
				}
				content = std::move(changed);
				return true;
			}

			nlohmann::json* object = FindModuleObject(target, module, outError);
			if (!object)
				return false;
			const ParticleModuleDescriptor& descriptor = *GetRegistry().Find(module);
			for (const auto& [key, value] : values.items())
			{
				if (key == "Enabled" && !descriptor.Section)
				{
					if (!value.is_boolean())
						return Fail(outError, "\"Enabled\" must be true or false");
					(*object)["Enabled"] = value;
					continue;
				}
				const int32_t fieldIndex = descriptor.FindField(key);
				if (fieldIndex < 0)
				{
					return Fail(outError, fmt::format("The {} module has no field \"{}\" (its fields: {})", descriptor.Type, key,
						ListFieldNames(descriptor, !descriptor.Section)));
				}
				const ParticleFieldDescriptor& field = descriptor.Fields[static_cast<size_t>(fieldIndex)];
				nlohmann::json given = value;
				if (field.Type == ParticleFieldType::Asset && !value.is_null() && !(value.is_string() && UUIDFromJson(value)))
				{
					// A path (or a handle the resolver knows) of an asset of the field's type.
					if (!value.is_string())
						return Fail(outError, fmt::format("{}.{} takes an asset handle or path, or null", descriptor.Type, key));
					if (!resolveAsset)
						return Fail(outError, fmt::format("{}.{} takes an asset handle", descriptor.Type, key));
					std::string error;
					const std::optional<AssetHandle> handle = resolveAsset(value.get_ref<const std::string&>(), field.AssetFilter, &error);
					if (!handle)
						return Fail(outError, fmt::format("{}.{}: {}", descriptor.Type, key, error));
					given = UUIDToJson(*handle);
				}
				else if (field.Type == ParticleFieldType::Asset && value.is_null())
					given = UUIDToJson(UUID::Null());
				std::string error;
				const std::optional<ParticleFieldValue> read = ParticleModuleRegistry::FieldFromJson(field, given, &error);
				if (!read)
					return Fail(outError, fmt::format("{}.{}: {}", descriptor.Type, key, error));
				// Stored as documents write it, clamped to the field's range.
				(*object)[key] = ParticleModuleRegistry::FieldToJson(field, *read);
			}
			content = std::move(changed);
			return true;
		}

		std::optional<std::string> AddEmitter(nlohmann::json& content, std::string_view name, std::string_view copyOf, std::string* outError)
		{
			nlohmann::json emitter;
			if (!copyOf.empty())
			{
				const std::optional<size_t> source = FindEmitter(content, copyOf, outError);
				if (!source)
					return std::nullopt;
				emitter = GetEmitters(content)[*source];
			}
			else
				emitter = (*MakePresetContent("Empty"))["Emitters"][0];
			if (GetEmitters(content).size() >= ParticleGPU::c_MaxEmitters)
			{
				Fail(outError, fmt::format("An effect has at most {} emitters", ParticleGPU::c_MaxEmitters));
				return std::nullopt;
			}
			std::string chosen(name);
			if (chosen.empty())
			{
				const std::string base = copyOf.empty() ? std::string("Emitter") : JsonUtils::GetString(emitter, "Name");
				chosen = base;
				for (uint32_t number = 2; HasEmitterNamed(content, chosen); number++)
					chosen = fmt::format("{} {}", base, number);
			}
			else if (HasEmitterNamed(content, chosen))
			{
				Fail(outError, fmt::format("An emitter is named \"{}\" already", chosen));
				return std::nullopt;
			}
			emitter["Name"] = chosen;
			GetEmitters(content).push_back(std::move(emitter));
			return chosen;
		}

		bool RemoveEmitter(nlohmann::json& content, std::string_view emitter, std::string* outError)
		{
			const std::optional<size_t> index = FindEmitter(content, emitter, outError);
			if (!index)
				return false;
			nlohmann::json& emitters = GetEmitters(content);
			if (emitters.size() <= 1)
				return Fail(outError, "An effect keeps at least one emitter");
			const std::string name = JsonUtils::GetString(emitters[*index], "Name");
			emitters.erase(emitters.begin() + static_cast<std::ptrdiff_t>(*index));
			// Sub-emitters that spawned it have nothing left to spawn.
			ForEachSubEmitterEntry(content, [&name](nlohmann::json& entries)
			{
				entries.erase(std::remove_if(entries.begin(), entries.end(), [&name](const nlohmann::json& entry)
				{
					return entry.is_object() && JsonUtils::GetString(entry, "Emitter") == name;
				}), entries.end());
			});
			return true;
		}

		bool AddModule(nlohmann::json& content, std::string_view emitter, std::string_view module, std::string* outError)
		{
			const std::optional<size_t> index = FindEmitter(content, emitter, outError);
			if (!index)
				return false;
			const ParticleModuleRegistry& registry = GetRegistry();
			const ParticleModuleDescriptor* descriptor = registry.Find(module);
			if (!descriptor || descriptor->Section)
			{
				std::string types;
				for (const ParticleModuleDescriptor* known : registry.GetAll())
				{
					if (!known->Section)
						types += (types.empty() ? "" : ", ") + known->Type;
				}
				return Fail(outError, fmt::format("\"{}\" is not a module type an emitter adds (module types: {})", module, types));
			}
			nlohmann::json& target = GetEmitters(content)[*index];
			nlohmann::json& modules = target["Modules"];
			if (!modules.is_array())
				modules = nlohmann::json::array();
			const int32_t order = registry.GetOrder(module);
			auto position = modules.end();
			for (auto it = modules.begin(); it != modules.end(); ++it)
			{
				const std::string type = it->is_object() ? JsonUtils::GetString(*it, "Type") : std::string();
				if (type == module)
					return Fail(outError, fmt::format("The emitter \"{}\" has a {} module already", JsonUtils::GetString(target, "Name"), module));
				if (position == modules.end() && registry.GetOrder(type) > order)
					position = it;
			}
			const std::optional<ParticleModuleData> made = registry.MakeDefault(module);
			ST_CORE_ASSERT(made, "A registered module type makes its default");
			modules.insert(position, registry.ModuleToJson(*made));
			return true;
		}

		bool RemoveModule(nlohmann::json& content, std::string_view emitter, std::string_view module, std::string* outError)
		{
			const std::optional<size_t> index = FindEmitter(content, emitter, outError);
			if (!index)
				return false;
			const ParticleModuleDescriptor* descriptor = GetRegistry().Find(module);
			if (descriptor && descriptor->Section)
				return Fail(outError, fmt::format("Every emitter has its {} section: it cannot be removed", module));
			nlohmann::json& target = GetEmitters(content)[*index];
			nlohmann::json& modules = target["Modules"];
			if (modules.is_array())
			{
				for (auto it = modules.begin(); it != modules.end(); ++it)
				{
					if (it->is_object() && JsonUtils::GetString(*it, "Type") == module)
					{
						modules.erase(it);
						return true;
					}
				}
			}
			return Fail(outError, fmt::format("The emitter \"{}\" has no {} module", JsonUtils::GetString(target, "Name"), module));
		}

		bool SetParameter(nlohmann::json& content, const ParameterChange& change, std::string* outError)
		{
			if (change.Name.empty())
				return Fail(outError, "A parameter needs a name");
			nlohmann::json changed = content;
			nlohmann::json* entry = FindParameterEntry(changed, change.Name);
			if (change.Remove)
			{
				if (!entry)
					return Fail(outError, fmt::format("The effect has no parameter \"{}\"", change.Name));
				const uint32_t uses = VisitParameterUses(changed["Emitters"], change.Name, nullptr);
				if (uses > 0)
				{
					return Fail(outError, fmt::format("{} value{} of the emitters name \"{}\": change them first (vfx.set), or rename the parameter",
						uses, uses == 1 ? "" : "s", change.Name));
				}
				nlohmann::json& parameters = changed["Parameters"];
				parameters.erase(std::remove_if(parameters.begin(), parameters.end(), [&change](const nlohmann::json& parameter)
				{
					return parameter.is_object() && JsonUtils::GetString(parameter, "Name") == change.Name;
				}), parameters.end());
				content = std::move(changed);
				return true;
			}
			if (!entry)
			{
				if (changed["Parameters"].size() >= ParticleGPU::c_MaxParameters)
					return Fail(outError, fmt::format("An effect has at most {} parameters", ParticleGPU::c_MaxParameters));
				changed["Parameters"].push_back({ { "Name", change.Name }, { "Type", change.Type.empty() ? std::string("Float") : change.Type } });
				entry = &changed["Parameters"].back();
			}
			if (!change.Type.empty())
			{
				if (!ParticleParameterTypeFromString(change.Type))
					return Fail(outError, fmt::format("\"{}\" is not a parameter type (Float, Vector3, Color)", change.Type));
				(*entry)["Type"] = change.Type;
			}
			if (change.Default)
				(*entry)["Default"] = *change.Default;
			if (!change.Rename.empty() && change.Rename != change.Name)
			{
				if (FindParameterEntry(changed, change.Rename))
					return Fail(outError, fmt::format("A parameter is named \"{}\" already", change.Rename));
				(*entry)["Name"] = change.Rename;
				VisitParameterUses(changed["Emitters"], change.Name, &change.Rename);
			}
			content = std::move(changed);
			return true;
		}

		std::vector<std::string> GetAddableModules(const ParticleEmitterData& emitter)
		{
			std::vector<std::string> types;
			for (const ParticleModuleDescriptor* descriptor : GetRegistry().GetAll())
			{
				if (!descriptor->Section && !emitter.FindModule(descriptor->Type))
					types.push_back(descriptor->Type);
			}
			return types;
		}

		nlohmann::json Describe(EditorContext& context, AssetHandle effect, const nlohmann::json& content)
		{
			const EditorAssetManager* assets = context.GetAssetManager();
			const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(effect) : std::nullopt;
			nlohmann::json result = {
				{ "asset", UUIDToJson(effect) },
				{ "path", metadata ? nlohmann::json(metadata->Path) : nlohmann::json(nullptr) },
				{ "saved", IsSaved(context, effect) }, // content may be a preview: the document is read
				{ "content", content } };

			std::vector<std::string> warnings;
			std::string error;
			const std::optional<ParticleSystemData> data = ParticleSystemAsset::DataFromJson(content, GetRegistry(), &warnings, &error);
			const Ref<ParticleSystemAsset> baked = data ? ParticleSystemAsset::Create(*data, GetRegistry(), &error, &warnings) : nullptr;
			nlohmann::json emitters = nlohmann::json::array();
			if (baked)
			{
				const std::vector<ParticleEmitterSpawn>& spawns = baked->GetEmitterSpawns();
				for (size_t index = 0; index < baked->GetData().Emitters.size(); index++)
				{
					const ParticleEmitterData& emitter = baked->GetData().Emitters[index];
					nlohmann::json modules = nlohmann::json::array();
					for (const ParticleModuleData& module : emitter.Modules)
						modules.push_back(module.Type);
					emitters.push_back({ { "name", emitter.Name }, { "enabled", emitter.Enabled }, { "capacity", spawns[index].Capacity },
						{ "derivedCapacity", spawns[index].DerivedCapacity }, { "modules", std::move(modules) },
						{ "addableModules", GetAddableModules(emitter) } });
				}
				result["totalCapacity"] = baked->GetTotalCapacity();
				result["maxLifetime"] = baked->GetMaxLifetime();
			}
			else
				warnings.push_back(fmt::format("The effect does not bake: {}", error));
			result["emitters"] = std::move(emitters);
			result["warnings"] = warnings;
			return result;
		}

	}

}
