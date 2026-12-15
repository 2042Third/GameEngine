#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/UUID.h"
#include "Strata/VFX/ParticleSceneGPU.h"
#include "Strata/VFX/ParticleValues.h"

#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace Strata
{

	// The kinds of fields modules have, and how documents write them.
	enum class ParticleFieldType : uint8_t
	{
		Bool = 0, // true | false
		Int,      // An integer
		Float,    // A number
		Vector2,  // [x, y]
		Vector3,  // [x, y, z]
		Enum,     // One of Options, by name
		Asset,    // An asset handle (AssetFilter's type), "0" for none
		Emitter,  // The name of an emitter of the same asset
		Value,    // A ParticleValue (ParticleValueJson)
		Color,    // A ParticleColorValue
		List      // [ { item fields }, ... ]: at most MaxItems items of the Items fields (one level)
	};

	const char* ParticleFieldTypeToString(ParticleFieldType type);

	struct ParticleListItem;

	// A field's value, the alternative of its type: Bool bool, Int int64_t, Float float, Vector2 glm::vec2, Vector3 glm::vec3,
	// Enum and Emitter std::string, Asset AssetHandle, Value ParticleValue, Color ParticleColorValue, List items.
	using ParticleFieldValue = std::variant<bool, int64_t, float, glm::vec2, glm::vec3, std::string, AssetHandle, ParticleValue,
		ParticleColorValue, std::vector<ParticleListItem>>;

	// An item of a List field: its fields' values in the order of the list's Items descriptors.
	struct ParticleListItem
	{
		std::vector<ParticleFieldValue> Fields;

		bool operator==(const ParticleListItem&) const = default;
	};

	// A field of a module, as documents, commands (vfx.set) and the editor's inspector take it.
	struct ParticleFieldDescriptor
	{
		std::string Name;        // The document's key (PascalCase)
		ParticleFieldType Type = ParticleFieldType::Float;
		std::string Description; // For agents and tooltips
		std::string Unit;        // "m", "s", "m/s", "deg", "nits", "kg", "1/s", "K"... (empty: a share or a count)
		// Int, Float, Vector*, Value: values are clamped to [Min, Max] when Max > Min (vectors per component).
		float Min = 0.0f;
		float Max = 0.0f;
		std::vector<std::string> Options;       // Enum: the names, in their value order
		AssetType AssetFilter = AssetType::None; // Asset: the type it takes
		uint32_t MaxItems = 0;                  // List
		std::vector<ParticleFieldDescriptor> Items; // List: the item fields (no lists)
		ParticleFieldValue Default;
	};

	// A module of an emitter as documents hold it: its type and its fields' values in its descriptor's order.
	struct ParticleModuleData
	{
		std::string Type;
		bool Enabled = true;
		std::vector<ParticleFieldValue> Fields;

		bool operator==(const ParticleModuleData&) const = default;
	};

	// What a module's bake reads beside its fields.
	struct ParticleModuleBakeContext
	{
		ParticleTableBuilder& Tables;
		// The emitters of the asset by name: Emitter fields resolve to their index (nullopt: no such emitter).
		std::function<std::optional<uint32_t>(std::string_view name)> FindEmitter;
	};

	// A module type: its fields and how it fills its block of an emitter's GPU parameters. Sections ("Simulation",
	// "Renderer") are described the same way: every emitter has each once, under its own key, never in "Modules".
	struct ParticleModuleDescriptor
	{
		std::string Type;        // PascalCase, unique
		std::string DisplayName;
		std::string Description; // For agents: what it does, when to use it
		bool Section = false;
		uint32_t GPUFlag = 0;    // ParticleGPU::c_Module* (0: none; Spawn is the CPU's alone)
		std::vector<ParticleFieldDescriptor> Fields;
		// Fills its part of `params` from `fields` (valid values in Fields' order) and sets GPUFlag; false with the reason.
		std::function<bool(const ParticleModuleBakeContext& context, std::span<const ParticleFieldValue> fields, ParticleGPU::GPUEmitterParams& params,
			std::string* outError)> Bake;

		// The index of a field by name, or -1.
		int32_t FindField(std::string_view name) const;
	};

	// The module types effect documents may use, in the order emitters keep them (an emitter has each type at most once). The
	// process registry is filled while the engine's modules register (RegisterVFXModule) and frozen afterwards, so loaders on
	// any thread read it without locks; tests build registries of their own. Descriptors keep their addresses.
	class ParticleModuleRegistry
	{
	public:
		static constexpr uint32_t c_MaxNameLength = 64;

		static ParticleModuleRegistry& GetProcessRegistry();

		ParticleModuleRegistry() = default;
		ParticleModuleRegistry(const ParticleModuleRegistry&) = delete;
		ParticleModuleRegistry& operator=(const ParticleModuleRegistry&) = delete;

		// Refused (false, with the reason, the registry unchanged) once frozen, for a type taken or not PascalCase, fields
		// without names or with names taken, defaults of the wrong type, enums without options and lists without items or
		// with lists in them, and modules without a bake function.
		bool Register(ParticleModuleDescriptor descriptor, std::string* outError = nullptr);
		void Freeze() { m_Frozen = true; }
		bool IsFrozen() const { return m_Frozen; }

		// Null for a type no module has.
		const ParticleModuleDescriptor* Find(std::string_view type) const;
		// In registration order (the order of modules in an emitter): sections and modules.
		const std::vector<const ParticleModuleDescriptor*>& GetAll() const { return m_Ordered; }
		// The position of a type in GetAll(), or -1.
		int32_t GetOrder(std::string_view type) const;

		// A module of the type with every field at its default.
		std::optional<ParticleModuleData> MakeDefault(std::string_view type) const;

		// The module's object as documents write it ({"Type", "Enabled", fields...}); sections write no "Type" or
		// "Enabled". Fields at their defaults are written too, so documents say every number they use.
		nlohmann::json ModuleToJson(const ParticleModuleData& module) const;
		// A module object of the type (sections: the type is the caller's; else its "Type"). Fields left out take their
		// defaults; unknown keys are warnings (appended to outWarnings), never errors, so documents of a newer engine load.
		std::optional<ParticleModuleData> ModuleFromJson(const nlohmann::json& object, std::string_view sectionType, std::vector<std::string>* outWarnings,
			std::string* outError) const;
		// Whether a module's fields fit its type's descriptor: one value per field, each of its type's alternative (floats and
		// vectors finite), list items within MaxItems with one value of the right alternative per item field. False with the
		// first mismatch (ranges are not checked here: ModuleFromJson clamps them). ModuleToJson and the typed reads need this
		// to hold.
		bool CheckFields(const ParticleModuleData& module, std::string* outError) const;
		// One field's value from its JSON form (vfx.set): clamped, nullopt with the reason for the wrong type.
		static std::optional<ParticleFieldValue> FieldFromJson(const ParticleFieldDescriptor& field, const nlohmann::json& json, std::string* outError);
		static nlohmann::json FieldToJson(const ParticleFieldDescriptor& field, const ParticleFieldValue& value);

		// The JSON Schema of a module's object (fields with their types, ranges, units and descriptions).
		nlohmann::json GetModuleSchema(const ParticleModuleDescriptor& descriptor) const;

	private:
		std::vector<std::unique_ptr<ParticleModuleDescriptor>> m_Descriptors;
		std::vector<const ParticleModuleDescriptor*> m_Ordered;
		std::unordered_map<std::string, const ParticleModuleDescriptor*> m_ByType;
		bool m_Frozen = false;
	};

	// Typed reads of a module's fields in a bake (the registry checked their types).
	namespace ParticleFields
	{

		bool GetBool(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		int64_t GetInt(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		float GetFloat(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		glm::vec2 GetVector2(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		glm::vec3 GetVector3(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		// Enum: the option's index.
		uint32_t GetEnum(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		const std::string& GetText(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		AssetHandle GetAsset(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		const ParticleValue& GetValue(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		const ParticleColorValue& GetColor(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);
		const std::vector<ParticleListItem>& GetList(std::span<const ParticleFieldValue> fields, const ParticleModuleDescriptor& descriptor, std::string_view name);

	}

	// The built-in module types and the two sections, in emitter order: Simulation, Spawn, Shape, Initial, Velocity, Forces,
	// Noise, Collision, ColorOverLife, SizeOverLife, RotationOverLife, Flipbook, SubEmitters, Light, Renderer.
	void RegisterBuiltinParticleModules(ParticleModuleRegistry& registry);

}
