#pragma once

#include "Strata/Animation/Graph/AnimationGraphTypes.h"
#include "Strata/Core/Base.h"
#include "Strata/Reflection/Property.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	class ClipReferenceNode;
	class GraphNode;
	struct AnimationNodeInstantiation;
	struct AnimationNodePreparation;
	struct AnimationNodeDefinition;
	class Skeleton;

	// A pin of a node type: an input links connect a node's output to, or a result of a graph (a state's pose).
	struct AnimationPinDescriptor
	{
		std::string Name;
		GraphValueType Type = GraphValueType::Unknown;
		bool Required = true; // A compiled node needs a link here; optional inputs read as unconnected (null)
		std::string Description;
	};

	// What a string property names.
	enum class AnimationPropertyRole : uint8_t
	{
		Value = 0, // A value of its own (or no string at all)
		Parameter, // A parameter of the graph, of the types ParameterTypes allows
		BoneMask,  // A bone mask of the graph
		Joint,     // A joint of the skeleton the graph runs on (by name; checked when an instance binds)
		EventID    // An id events and sync markers carry (hashed with MakeAnimationID at runtime)
	};

	struct AnimationNodePropertyDescriptor;

	// A node's property values (one per property of its descriptor, in its order) with lookups by name.
	struct AnimationNodePropertyView
	{
		std::span<const AnimationNodePropertyDescriptor> Properties;
		std::span<const PropertyValue> Values;

		const PropertyValue* Find(std::string_view name) const;
		template<typename T>
		T Get(std::string_view name, T fallback) const
		{
			const PropertyValue* value = Find(name);
			if (const T* typed = value ? std::get_if<T>(value) : nullptr)
				return *typed;
			return fallback;
		}
	};

	// A property of a node type (or of a state machine's states or transitions). Info carries the name, type, range, enum
	// options, asset filter and tooltip editors and commands use, as for components (Info.Getter/Setter index the node's
	// values; Info.InactiveReason takes a const AnimationNodePropertyView*). Every property has a default, which documents
	// leave out when they set nothing.
	struct AnimationNodePropertyDescriptor
	{
		PropertyInfo Info;
		PropertyValue Default;
		AnimationPropertyRole Role = AnimationPropertyRole::Value;
		uint32_t ParameterTypes = c_AnyGraphParameterType; // Role Parameter: GraphParameterTypeBit of the accepted types
		bool AllowEmpty = false; // References (Parameter, BoneMask, Joint): whether "" (none) is valid
		// Why the property has no effect with the node's other values ("" when it has); null when it always has.
		std::function<std::string(const AnimationNodePropertyView& node)> InactiveReason;
	};

	// A family of inputs whose count each node sets ("DynamicInputs" in the document): pins named Prefix0, Prefix1, ...,
	// all of one type (Blend1D's sources, a selector's options, a layer blend's layers). They follow the fixed inputs.
	// Required pins need a link when the node is compiled; Properties are values every pin has of its own (a Blend1D
	// source's parameter value, a Blend2D source's point), stored per pin in the node.
	struct AnimationDynamicPins
	{
		std::string Prefix;
		GraphValueType Type = GraphValueType::Unknown;
		uint32_t Min = 0;
		uint32_t Max = 0;
		std::string Description;
		bool Required = true;
		std::vector<AnimationNodePropertyDescriptor> Properties;
		uint32_t Initial = 0; // How many a new node has; 0: Min

		uint32_t GetInitialCount() const { return Initial > 0 ? Initial : Min; }

		std::string GetPinName(uint32_t index) const { return Prefix + std::to_string(index); }
	};

	// A list property: any number (up to MaxItems) of items with the same fields (a state's entry events, its timed events
	// with an id and a time each). Lists sit in "Properties" beside the plain properties, as arrays of field objects, and
	// start empty.
	struct AnimationNodeListDescriptor
	{
		static constexpr uint32_t c_MaxItemsLimit = 256;

		std::string Name;
		std::string DisplayName; // Empty: the name split into words
		std::string Description;
		std::vector<AnimationNodePropertyDescriptor> Fields;
		uint32_t MaxItems = 32;
	};

	// Builders for the common property kinds (the tooltip is the description agents and editors show).
	namespace AnimationNodeProperty
	{

		AnimationNodePropertyDescriptor Bool(std::string name, bool defaultValue, std::string tooltip);
		AnimationNodePropertyDescriptor Int(std::string name, int32_t defaultValue, int32_t min, int32_t max, std::string tooltip);
		// min < max bounds the value; min == max leaves it unbounded (finite).
		AnimationNodePropertyDescriptor Float(std::string name, float defaultValue, float min, float max, std::string tooltip);
		AnimationNodePropertyDescriptor Vector(std::string name, glm::vec3 defaultValue, std::string tooltip);
		AnimationNodePropertyDescriptor Enum(std::string name, std::vector<std::string> options, uint32_t defaultOption, std::string tooltip);
		// An asset property naming an asset of `type` (its filter), or of a type the registry accepts for it
		// (AnimationNodeRegistry::AcceptAssetType).
		AnimationNodePropertyDescriptor Asset(std::string name, AssetType type, std::string tooltip);
		AnimationNodePropertyDescriptor String(std::string name, std::string defaultValue, std::string tooltip);
		AnimationNodePropertyDescriptor Parameter(std::string name, uint32_t parameterTypes, bool allowEmpty, std::string tooltip);
		AnimationNodePropertyDescriptor BoneMask(std::string name, bool allowEmpty, std::string tooltip);
		AnimationNodePropertyDescriptor Joint(std::string name, bool allowEmpty, std::string tooltip);
		AnimationNodePropertyDescriptor EventID(std::string name, std::string tooltip);

	}

	// Data a node type computes once per definition at load (a Blend2D's triangulation), shared by every instance.
	class AnimationNodeSharedData
	{
	public:
		virtual ~AnimationNodeSharedData() = default;
	};

	// Places the node's object in `memory` (InstanceSize bytes at InstanceAlignment) and returns it; null when it cannot
	// (the instance is then invalid). Inputs are constructed before the nodes that read them.
	using AnimationNodeInstantiateFunction = GraphNode* (*)(void* memory, const AnimationNodeInstantiation& instantiation);
	// Validates a compiled node beyond its descriptor's rules and computes its shared data (may leave it null); false with
	// the reason refuses the document.
	using AnimationNodePrepareFunction = bool (*)(const AnimationNodePreparation& preparation, Ref<const AnimationNodeSharedData>& outShared, std::string& outError);
	// How far a node may move joints beyond where the graph's clips take them (AnimationNodeDescriptor::ExtendReach).
	using AnimationNodeReachFunction = std::optional<float> (*)(const AnimationNodeDefinition& node, const Skeleton& skeleton);

	// A node type: what documents, commands, the graph editor, validation and the runtime know about it. Node families
	// register theirs in the process registry from RegisterAnimationModule; nothing else needs to name them.
	struct AnimationNodeDescriptor
	{
		std::string Name;        // Stable type name in documents and commands ("Clip"): letters, digits, '_' and '.'
		std::string DisplayName; // What editors show (empty: the name split into words)
		std::string Category;    // Where the editor's menu lists it ("Pose", "Values/Float")
		std::string Description; // For agents and tooltips
		GraphValueType Output = GraphValueType::Unknown; // Every node has one output (Pose outputs link once)
		std::vector<AnimationPinDescriptor> Inputs;
		std::optional<AnimationDynamicPins> DynamicInputs;
		std::vector<AnimationNodePropertyDescriptor> Properties;
		std::vector<AnimationNodeListDescriptor> Lists;

		// State machine nodes carry states (each with a graph whose results are StateResults) and transitions (each with a
		// graph whose results are TransitionResults), with the properties given here.
		bool IsStateMachine = false;
		std::vector<AnimationNodePropertyDescriptor> StateProperties;
		std::vector<AnimationNodePropertyDescriptor> TransitionProperties;
		std::vector<AnimationNodeListDescriptor> StateLists;
		std::vector<AnimationNodeListDescriptor> TransitionLists;
		std::vector<AnimationPinDescriptor> StateResults;
		std::vector<AnimationPinDescriptor> TransitionResults;

		// Initialized when the instance is made and shut down with it, whether the graph reaches it or not (parameters).
		bool Persistent = false;
		// Set by MakeAnimationNodeDescriptor for node classes deriving from ClipReferenceNode (they play one clip at a time):
		// nodes that need a clip behind an input (VelocityBasedSpeedScale, VelocityBlend, clip selectors) check it when the
		// graph compiles (PoseNodeHelpers::IsClipReference).
		bool IsClipReference = false;
		// For node types that may move joints beyond where the graph's clips take them (IK, additive and model-space layers):
		// how far a node of the type moves them at most, in the character's space, for its definition on the skeleton. The
		// graph's reach (the culling bound of a WhenVisible animator) grows by the largest; nothing (std::nullopt) when the
		// distance has no bound, which leaves the graph without a reach (never culled, as for a clip without one). Null for
		// types that move no joint beyond their inputs.
		AnimationNodeReachFunction ExtendReach = nullptr;
		// The pose tasks a node of the type registers per update at most (sizes the instance's task list), and the probes
		// it requests (GraphContext::RequestProbe; sizes the instance's probe buffer).
		uint32_t MaxTasksPerUpdate = 0;
		uint32_t MaxProbesPerUpdate = 0;
		// The cached poses a node of the type holds at once at most (CachedPoseStore; sizes the instance's store).
		uint32_t MaxCachedPoses = 0;

		uint32_t InstanceSize = 0;
		uint32_t InstanceAlignment = 0;
		AnimationNodeInstantiateFunction Instantiate = nullptr;
		AnimationNodePrepareFunction Prepare = nullptr;

		// Filled by the registry: the JSON Schema of a node object of this type in a document (and in commands that take
		// one), and of its "Properties" object alone.
		nlohmann::json Schema;
		nlohmann::json PropertiesSchema;

		// The index of a property (or list, or dynamic pin property) by name, or -1.
		int32_t FindProperty(std::string_view name) const;
		int32_t FindList(std::string_view name) const;
		int32_t FindDynamicInputProperty(std::string_view name) const;
		// The input pin with this name for a node with `dynamicInputs` dynamic pins: its index among the node's inputs
		// (fixed first) and its descriptor, or none.
		struct ResolvedPin
		{
			uint32_t Index = 0;
			GraphValueType Type = GraphValueType::Unknown;
			bool Required = true;
		};
		std::optional<ResolvedPin> FindInput(std::string_view pin, uint32_t dynamicInputs) const;
		uint32_t GetInputCount(uint32_t dynamicInputs) const { return static_cast<uint32_t>(Inputs.size()) + (DynamicInputs ? dynamicInputs : 0); }
		std::string GetInputName(uint32_t index) const;
	};

	// A descriptor for node class T (constructed from a const AnimationNodeInstantiation&): its size, alignment and
	// instantiate function.
	template<typename T>
	AnimationNodeDescriptor MakeAnimationNodeDescriptor(std::string name, std::string category, GraphValueType output, std::string description)
	{
		static_assert(std::is_base_of_v<GraphNode, T>, "Animation graph nodes derive from GraphNode");
		AnimationNodeDescriptor descriptor;
		descriptor.Name = std::move(name);
		descriptor.Category = std::move(category);
		descriptor.Output = output;
		descriptor.Description = std::move(description);
		descriptor.InstanceSize = static_cast<uint32_t>(sizeof(T));
		descriptor.InstanceAlignment = static_cast<uint32_t>(alignof(T));
		// ClipReferenceNode may be incomplete here; a class deriving from it is complete only where its base is.
		descriptor.IsClipReference = std::is_base_of_v<ClipReferenceNode, T>;
		descriptor.Instantiate = [](void* memory, const AnimationNodeInstantiation& instantiation) -> GraphNode* { return new (memory) T(instantiation); };
		return descriptor;
	}

	// The node types documents may use. The process registry is filled while the engine's modules register
	// (RegisterAnimationModule, games through ModuleRegistrationOptions::Extra) and frozen afterwards, so loaders on any
	// thread read it without locks; tests build registries of their own. Descriptors stay at their addresses for the
	// registry's life (compiled definitions point at them).
	class AnimationNodeRegistry
	{
	public:
		static constexpr uint32_t c_MaxNameLength = 64;
		static constexpr uint32_t c_MaxDynamicInputs = 64;
		static constexpr uint32_t c_MaxInstanceAlignment = 64;
		static constexpr uint32_t c_MaxTasksPerNode = 16;
		static constexpr uint32_t c_MaxProbesPerNode = 32;
		static constexpr uint32_t c_MaxCachedPosesPerNode = 4;

		static AnimationNodeRegistry& GetProcessRegistry();

		AnimationNodeRegistry() = default;
		AnimationNodeRegistry(const AnimationNodeRegistry&) = delete;
		AnimationNodeRegistry& operator=(const AnimationNodeRegistry&) = delete;

		// Adds a node type and builds its schemas. Refused (false, with the reason, the registry unchanged) once frozen, for
		// a name taken or invalid, and for an incomplete or contradictory descriptor (no output, no instantiate function,
		// pins without names or types, a default its own property refuses...).
		bool Register(AnimationNodeDescriptor descriptor, std::string* outError = nullptr);
		// Lets asset properties whose filter is `filter` also name assets of `type`: a clip document (AnimationClipSetup)
		// where an imported AnimationClip is asked for, both being AnimationClipSources. Registered node types' schemas are
		// rebuilt, so the order of registrations does not matter. Refused (false, with the reason) once frozen, for None, and
		// for a type the filter already accepts.
		bool AcceptAssetType(AssetType filter, AssetType type, std::string* outError = nullptr);
		// Whether a property filtering on `filter` accepts an asset of `type`: the filter itself, any type for None, and
		// the types AcceptAssetType added. Editors, commands and the code that loads a graph's resources ask this; never
		// compare with the filter alone.
		bool AcceptsAssetType(AssetType filter, AssetType type) const;
		// The filter (first) and the types it also accepts; empty for None (any type).
		std::vector<AssetType> GetAcceptedAssetTypes(AssetType filter) const;
		void Freeze() { m_Frozen = true; }
		bool IsFrozen() const { return m_Frozen; }

		// Null for a name no type has.
		const AnimationNodeDescriptor* Find(std::string_view name) const;
		// In registration order.
		const std::vector<const AnimationNodeDescriptor*>& GetAll() const { return m_Ordered; }
		// {"oneOf": [the node schemas]}: the JSON Schema of any node object.
		nlohmann::json GetNodeSchema() const;
	private:
		// The node object's schema and its "Properties" schema (asset properties naming the types they accept).
		void BuildSchemas(AnimationNodeDescriptor& descriptor) const;
	private:
		std::vector<std::unique_ptr<AnimationNodeDescriptor>> m_Descriptors;
		std::vector<std::pair<AssetType, AssetType>> m_AcceptedAssetTypes; // (filter, also accepted)
		std::vector<const AnimationNodeDescriptor*> m_Ordered;
		std::unordered_map<std::string, const AnimationNodeDescriptor*> m_ByName;
		bool m_Frozen = false;
	};

	// The JSON Schema of one property's value in documents and commands, and of a list's array. With a registry, asset
	// properties name every type it accepts for their filter (AcceptsAssetType); without one, the filter alone.
	nlohmann::json GetAnimationPropertySchema(const AnimationNodePropertyDescriptor& property, const AnimationNodeRegistry* registry = nullptr);
	nlohmann::json GetAnimationListSchema(const AnimationNodeListDescriptor& list, const AnimationNodeRegistry* registry = nullptr);
	// The JSON Schema of a "Properties" object holding these properties and lists.
	nlohmann::json GetAnimationPropertiesObjectSchema(std::span<const AnimationNodePropertyDescriptor> properties, std::span<const AnimationNodeListDescriptor> lists,
		std::string description, const AnimationNodeRegistry* registry = nullptr);
	// Checks a value for a property: its type, a finite number within the range, a known enum option, a string within
	// c_MaxNameLength-sized limits. References are checked against a document by AnimationGraphData::Validate.
	bool CheckAnimationPropertyValue(const AnimationNodePropertyDescriptor& property, const PropertyValue& value, std::string& outError);

}
