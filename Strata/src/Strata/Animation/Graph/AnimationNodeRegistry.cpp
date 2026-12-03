#include "stpch.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"

#include "Strata/Core/Assert.h"
#include "Strata/Reflection/PropertyJson.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace Strata
{

	namespace
	{

		// Longest string property value: names of parameters, masks and joints, event ids, free text.
		constexpr size_t c_MaxStringPropertyLength = 256;

		bool IsValidTypeName(std::string_view name)
		{
			if (name.empty() || name.size() > AnimationNodeRegistry::c_MaxNameLength)
				return false;
			return std::all_of(name.begin(), name.end(), [](char character)
			{
				return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') || character == '_' || character == '.';
			});
		}

		bool IsValidPinName(std::string_view name)
		{
			return IsValidTypeName(name) && name.find('.') == std::string_view::npos;
		}

		bool IsPowerOfTwo(uint32_t value)
		{
			return value != 0 && (value & (value - 1)) == 0;
		}

		nlohmann::json NumberArraySchema(size_t count, std::string description)
		{
			return { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", count }, { "maxItems", count }, { "description", std::move(description) } };
		}

		std::string DescribeRole(const AnimationNodePropertyDescriptor& property)
		{
			switch (property.Role)
			{
				case AnimationPropertyRole::Value: return {};
				case AnimationPropertyRole::Parameter:
				{
					std::string types;
					for (uint32_t type = 0; type <= static_cast<uint32_t>(GraphParameterType::Target); type++)
					{
						if (property.ParameterTypes & (1u << type))
							types += (types.empty() ? "" : " or ") + std::string(GraphParameterTypeToString(static_cast<GraphParameterType>(type)));
					}
					return fmt::format("The name of a {} parameter of the graph{}", types, property.AllowEmpty ? " (\"\": none)" : "");
				}
				case AnimationPropertyRole::BoneMask: return fmt::format("The name of a bone mask of the graph{}", property.AllowEmpty ? " (\"\": none)" : "");
				case AnimationPropertyRole::Joint: return fmt::format("The name of a joint of the skeleton{}", property.AllowEmpty ? " (\"\": none)" : "");
				case AnimationPropertyRole::EventID: return "An event id (\"\": none)";
			}
			return {};
		}

		void AddProperties(nlohmann::json& outProperties, std::span<const AnimationNodePropertyDescriptor> properties, const AnimationNodeRegistry* registry)
		{
			for (const AnimationNodePropertyDescriptor& property : properties)
				outProperties[property.Info.Name] = GetAnimationPropertySchema(property, registry);
		}


		bool CheckPins(std::span<const AnimationPinDescriptor> pins, std::string_view what, std::unordered_set<std::string>& names, std::string& outError)
		{
			for (const AnimationPinDescriptor& pin : pins)
			{
				if (!IsValidPinName(pin.Name))
				{
					outError = fmt::format("{} '{}' needs a name of letters, digits and '_'", what, pin.Name);
					return false;
				}
				if (pin.Type == GraphValueType::Unknown)
				{
					outError = fmt::format("{} '{}' has no type", what, pin.Name);
					return false;
				}
				if (!names.insert(pin.Name).second)
				{
					outError = fmt::format("{} '{}' is declared twice", what, pin.Name);
					return false;
				}
			}
			return true;
		}

		bool CheckProperties(std::vector<AnimationNodePropertyDescriptor>& properties, std::string_view what, std::string& outError)
		{
			std::unordered_set<std::string> names;
			for (uint32_t index = 0; index < properties.size(); index++)
			{
				AnimationNodePropertyDescriptor& property = properties[index];
				PropertyInfo& info = property.Info;
				if (!IsValidPinName(info.Name))
				{
					outError = fmt::format("{} property '{}' needs a name of letters, digits and '_'", what, info.Name);
					return false;
				}
				if (!names.insert(info.Name).second)
				{
					outError = fmt::format("{} property '{}' is declared twice", what, info.Name);
					return false;
				}
				if (info.Type == PropertyType::Entity)
				{
					outError = fmt::format("{} property '{}': graphs reference no entities", what, info.Name);
					return false;
				}
				if (property.Role != AnimationPropertyRole::Value && info.Type != PropertyType::String)
				{
					outError = fmt::format("{} property '{}' names something and must be a string", what, info.Name);
					return false;
				}
				if (property.Role == AnimationPropertyRole::Parameter && (property.ParameterTypes == 0 || (property.ParameterTypes & ~c_AnyGraphParameterType) != 0))
				{
					outError = fmt::format("{} property '{}' accepts no parameter type", what, info.Name);
					return false;
				}
				std::string error;
				if (!CheckAnimationPropertyValue(property, property.Default, error))
				{
					outError = fmt::format("{} property '{}': its default {}", what, info.Name, error);
					return false;
				}
				if (property.Role != AnimationPropertyRole::Value && property.Role != AnimationPropertyRole::EventID
					&& !std::get<std::string>(property.Default).empty())
				{
					outError = fmt::format("{} property '{}' names something by default: references start empty", what, info.Name);
					return false;
				}
				if (info.DisplayName.empty())
					info.DisplayName = Utils::PascalCaseToDisplayName(info.Name);
				// Editors read and write a node's values through the property, as they do a component's.
				info.Getter = [index](const void* object) { return (*static_cast<const std::vector<PropertyValue>*>(object))[index]; };
				info.Setter = [index](void* object, const PropertyValue& value) { (*static_cast<std::vector<PropertyValue>*>(object))[index] = value; };
				if (property.InactiveReason)
				{
					info.InactiveReason = [reason = property.InactiveReason](const void* node)
					{
						return reason(*static_cast<const AnimationNodePropertyView*>(node));
					};
				}
			}
			return true;
		}

		// Lists: valid names that no property or other list of the same owner has, 1 to c_MaxItemsLimit items, valid fields.
		bool CheckLists(std::vector<AnimationNodeListDescriptor>& lists, const std::vector<AnimationNodePropertyDescriptor>& properties, std::string_view what,
			std::string& outError)
		{
			std::unordered_set<std::string> names;
			for (const AnimationNodePropertyDescriptor& property : properties)
				names.insert(property.Info.Name);
			for (AnimationNodeListDescriptor& list : lists)
			{
				if (!IsValidPinName(list.Name))
				{
					outError = fmt::format("{} list '{}' needs a name of letters, digits and '_'", what, list.Name);
					return false;
				}
				if (!names.insert(list.Name).second)
				{
					outError = fmt::format("{} list '{}' has the name of another property or list", what, list.Name);
					return false;
				}
				if (list.MaxItems == 0 || list.MaxItems > AnimationNodeListDescriptor::c_MaxItemsLimit)
				{
					outError = fmt::format("{} list '{}' holds 1 to {} items at most", what, list.Name, AnimationNodeListDescriptor::c_MaxItemsLimit);
					return false;
				}
				if (list.Fields.empty())
				{
					outError = fmt::format("{} list '{}' needs fields", what, list.Name);
					return false;
				}
				if (!CheckProperties(list.Fields, fmt::format("{} list '{}' field", what, list.Name), outError))
					return false;
				if (list.DisplayName.empty())
					list.DisplayName = Utils::PascalCaseToDisplayName(list.Name);
			}
			return true;
		}

		AnimationNodePropertyDescriptor MakeProperty(std::string name, PropertyType type, PropertyValue defaultValue, std::string tooltip)
		{
			AnimationNodePropertyDescriptor property;
			property.Info.Name = std::move(name);
			property.Info.Type = type;
			property.Info.Tooltip = std::move(tooltip);
			property.Default = std::move(defaultValue);
			return property;
		}

	}

	namespace AnimationNodeProperty
	{

		AnimationNodePropertyDescriptor Bool(std::string name, bool defaultValue, std::string tooltip)
		{
			return MakeProperty(std::move(name), PropertyType::Bool, defaultValue, std::move(tooltip));
		}

		AnimationNodePropertyDescriptor Int(std::string name, int32_t defaultValue, int32_t min, int32_t max, std::string tooltip)
		{
			AnimationNodePropertyDescriptor property = MakeProperty(std::move(name), PropertyType::Int, defaultValue, std::move(tooltip));
			property.Info.Min = static_cast<float>(min);
			property.Info.Max = static_cast<float>(max);
			return property;
		}

		AnimationNodePropertyDescriptor Float(std::string name, float defaultValue, float min, float max, std::string tooltip)
		{
			AnimationNodePropertyDescriptor property = MakeProperty(std::move(name), PropertyType::Float, defaultValue, std::move(tooltip));
			property.Info.Min = min;
			property.Info.Max = max;
			return property;
		}

		AnimationNodePropertyDescriptor Vector(std::string name, glm::vec3 defaultValue, std::string tooltip)
		{
			return MakeProperty(std::move(name), PropertyType::Vec3, defaultValue, std::move(tooltip));
		}

		AnimationNodePropertyDescriptor Enum(std::string name, std::vector<std::string> options, uint32_t defaultOption, std::string tooltip)
		{
			AnimationNodePropertyDescriptor property = MakeProperty(std::move(name), PropertyType::Enum, static_cast<int32_t>(defaultOption), std::move(tooltip));
			for (size_t index = 0; index < options.size(); index++)
				property.Info.EnumValues.push_back(EnumValue { std::move(options[index]), static_cast<int32_t>(index), {} });
			return property;
		}

		AnimationNodePropertyDescriptor Asset(std::string name, AssetType type, std::string tooltip)
		{
			return Asset(std::move(name), std::vector<AssetType> { type }, std::move(tooltip));
		}

		AnimationNodePropertyDescriptor Asset(std::string name, std::vector<AssetType> types, std::string tooltip)
		{
			ST_CORE_ASSERT(!types.empty(), "Asset property '{}' accepts no asset type", name);
			AnimationNodePropertyDescriptor property = MakeProperty(std::move(name), PropertyType::Asset, UUID::Null(), std::move(tooltip));
			property.Info.AssetFilter = types.empty() ? AssetType::None : types.front();
			property.AssetTypes = std::move(types);
			return property;
		}

		AnimationNodePropertyDescriptor String(std::string name, std::string defaultValue, std::string tooltip)
		{
			return MakeProperty(std::move(name), PropertyType::String, std::move(defaultValue), std::move(tooltip));
		}

		AnimationNodePropertyDescriptor Parameter(std::string name, uint32_t parameterTypes, bool allowEmpty, std::string tooltip)
		{
			AnimationNodePropertyDescriptor property = MakeProperty(std::move(name), PropertyType::String, std::string(), std::move(tooltip));
			property.Role = AnimationPropertyRole::Parameter;
			property.ParameterTypes = parameterTypes;
			property.AllowEmpty = allowEmpty;
			return property;
		}

		AnimationNodePropertyDescriptor BoneMask(std::string name, bool allowEmpty, std::string tooltip)
		{
			AnimationNodePropertyDescriptor property = MakeProperty(std::move(name), PropertyType::String, std::string(), std::move(tooltip));
			property.Role = AnimationPropertyRole::BoneMask;
			property.AllowEmpty = allowEmpty;
			return property;
		}

		AnimationNodePropertyDescriptor Joint(std::string name, bool allowEmpty, std::string tooltip)
		{
			AnimationNodePropertyDescriptor property = MakeProperty(std::move(name), PropertyType::String, std::string(), std::move(tooltip));
			property.Role = AnimationPropertyRole::Joint;
			property.AllowEmpty = allowEmpty;
			return property;
		}

		AnimationNodePropertyDescriptor EventID(std::string name, std::string tooltip)
		{
			AnimationNodePropertyDescriptor property = MakeProperty(std::move(name), PropertyType::String, std::string(), std::move(tooltip));
			property.Role = AnimationPropertyRole::EventID;
			property.AllowEmpty = true;
			return property;
		}

	}

	bool AnimationNodePropertyDescriptor::AcceptsAssetType(AssetType type) const
	{
		if (Info.Type != PropertyType::Asset || type == AssetType::None)
			return false;
		if (AssetTypes.empty())
			return Info.AssetFilter == AssetType::None || Info.AssetFilter == type;
		return std::find(AssetTypes.begin(), AssetTypes.end(), type) != AssetTypes.end();
	}

	const PropertyValue* AnimationNodePropertyView::Find(std::string_view name) const
	{
		for (size_t index = 0; index < Properties.size() && index < Values.size(); index++)
		{
			if (Properties[index].Info.Name == name)
				return &Values[index];
		}
		return nullptr;
	}

	int32_t AnimationNodeDescriptor::FindList(std::string_view name) const
	{
		for (size_t index = 0; index < Lists.size(); index++)
		{
			if (Lists[index].Name == name)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	int32_t AnimationNodeDescriptor::FindDynamicInputProperty(std::string_view name) const
	{
		if (!DynamicInputs)
			return -1;
		for (size_t index = 0; index < DynamicInputs->Properties.size(); index++)
		{
			if (DynamicInputs->Properties[index].Info.Name == name)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	int32_t AnimationNodeDescriptor::FindProperty(std::string_view name) const
	{
		for (size_t index = 0; index < Properties.size(); index++)
		{
			if (Properties[index].Info.Name == name)
				return static_cast<int32_t>(index);
		}
		return -1;
	}

	std::optional<AnimationNodeDescriptor::ResolvedPin> AnimationNodeDescriptor::FindInput(std::string_view pin, uint32_t dynamicInputs) const
	{
		for (size_t index = 0; index < Inputs.size(); index++)
		{
			if (Inputs[index].Name == pin)
				return ResolvedPin { static_cast<uint32_t>(index), Inputs[index].Type, Inputs[index].Required };
		}
		if (!DynamicInputs || pin.size() <= DynamicInputs->Prefix.size() || pin.substr(0, DynamicInputs->Prefix.size()) != DynamicInputs->Prefix)
			return std::nullopt;
		// The digits after the prefix, without leading zeros ("Source01" is no pin).
		const std::string_view digits = pin.substr(DynamicInputs->Prefix.size());
		if (digits.size() > 3 || (digits.size() > 1 && digits[0] == '0'))
			return std::nullopt;
		uint32_t number = 0;
		for (char character : digits)
		{
			if (character < '0' || character > '9')
				return std::nullopt;
			number = number * 10 + static_cast<uint32_t>(character - '0');
		}
		if (number >= dynamicInputs)
			return std::nullopt;
		return ResolvedPin { static_cast<uint32_t>(Inputs.size()) + number, DynamicInputs->Type, DynamicInputs->Required };
	}

	std::string AnimationNodeDescriptor::GetInputName(uint32_t index) const
	{
		if (index < Inputs.size())
			return Inputs[index].Name;
		return DynamicInputs ? DynamicInputs->GetPinName(index - static_cast<uint32_t>(Inputs.size())) : std::string();
	}

	AnimationNodeRegistry& AnimationNodeRegistry::GetProcessRegistry()
	{
		static AnimationNodeRegistry s_Registry;
		return s_Registry;
	}

	bool AnimationNodeRegistry::Register(AnimationNodeDescriptor descriptor, std::string* outError)
	{
		std::string error;
		auto fail = [&](std::string message)
		{
			if (outError)
				*outError = fmt::format("Animation node type '{}': {}", descriptor.Name, message);
			return false;
		};

		if (m_Frozen)
			return fail("the registry is frozen (node types register while the engine's modules register)");
		if (!IsValidTypeName(descriptor.Name))
			return fail(fmt::format("a type name has 1 to {} letters, digits, '_' and '.'", c_MaxNameLength));
		if (m_ByName.contains(descriptor.Name))
			return fail("the name is taken");
		if (descriptor.Category.empty())
			return fail("it needs a category");
		if (descriptor.Output == GraphValueType::Unknown)
			return fail("it needs an output type");
		if (!descriptor.Instantiate || descriptor.InstanceSize == 0)
			return fail("it needs an instantiate function and an instance size");
		if (!IsPowerOfTwo(descriptor.InstanceAlignment) || descriptor.InstanceAlignment > c_MaxInstanceAlignment)
			return fail(fmt::format("its instance alignment must be a power of two up to {}", c_MaxInstanceAlignment));
		if (descriptor.MaxTasksPerUpdate > c_MaxTasksPerNode)
			return fail(fmt::format("a node registers at most {} tasks per update", c_MaxTasksPerNode));
		if (descriptor.Output != GraphValueType::Pose && descriptor.MaxTasksPerUpdate > 0)
			return fail("only pose nodes register pose tasks");
		if (descriptor.MaxProbesPerUpdate > c_MaxProbesPerNode)
			return fail(fmt::format("a node requests at most {} probes per update", c_MaxProbesPerNode));
		if (descriptor.MaxCachedPoses > c_MaxCachedPosesPerNode)
			return fail(fmt::format("a node holds at most {} cached poses", c_MaxCachedPosesPerNode));
		if (descriptor.Output != GraphValueType::Pose && descriptor.MaxCachedPoses > 0)
			return fail("only pose nodes hold cached poses");

		std::unordered_set<std::string> pinNames;
		if (!CheckPins(descriptor.Inputs, "input", pinNames, error))
			return fail(error);
		if (descriptor.DynamicInputs)
		{
			const AnimationDynamicPins& dynamic = *descriptor.DynamicInputs;
			if (!IsValidPinName(dynamic.Prefix) || dynamic.Type == GraphValueType::Unknown)
				return fail("its dynamic inputs need a prefix of letters, digits and '_' and a type");
			if (dynamic.Min > dynamic.Max || dynamic.Max == 0 || dynamic.Max > c_MaxDynamicInputs)
				return fail(fmt::format("its dynamic inputs need 0 <= Min <= Max, 1 <= Max <= {}", c_MaxDynamicInputs));
			for (const AnimationPinDescriptor& pin : descriptor.Inputs)
			{
				if (pin.Name.starts_with(dynamic.Prefix))
					return fail(fmt::format("input '{}' starts with the dynamic inputs' prefix '{}'", pin.Name, dynamic.Prefix));
			}
			if (!CheckProperties(descriptor.DynamicInputs->Properties, "dynamic input", error))
				return fail(error);
		}
		if (!CheckProperties(descriptor.Properties, "node", error) || !CheckLists(descriptor.Lists, descriptor.Properties, "node", error))
			return fail(error);

		if (descriptor.IsStateMachine)
		{
			if (descriptor.Output != GraphValueType::Pose)
				return fail("a state machine outputs a pose");
			std::unordered_set<std::string> stateResults;
			std::unordered_set<std::string> transitionResults;
			if (!CheckPins(descriptor.StateResults, "state result", stateResults, error) || !CheckPins(descriptor.TransitionResults, "transition result", transitionResults, error))
				return fail(error);
			const bool statePose = std::any_of(descriptor.StateResults.begin(), descriptor.StateResults.end(),
				[](const AnimationPinDescriptor& pin) { return pin.Type == GraphValueType::Pose && pin.Required; });
			if (!statePose)
				return fail("a state's graph needs a required Pose result");
			if (!CheckProperties(descriptor.StateProperties, "state", error) || !CheckProperties(descriptor.TransitionProperties, "transition", error)
				|| !CheckLists(descriptor.StateLists, descriptor.StateProperties, "state", error)
				|| !CheckLists(descriptor.TransitionLists, descriptor.TransitionProperties, "transition", error))
				return fail(error);
		}
		else if (!descriptor.StateProperties.empty() || !descriptor.TransitionProperties.empty() || !descriptor.StateResults.empty() || !descriptor.TransitionResults.empty()
			|| !descriptor.StateLists.empty() || !descriptor.TransitionLists.empty())
		{
			return fail("only state machines have state and transition properties, lists or results");
		}

		if (descriptor.DisplayName.empty())
			descriptor.DisplayName = Utils::PascalCaseToDisplayName(descriptor.Name);

		BuildSchemas(descriptor);

		auto stored = std::make_unique<AnimationNodeDescriptor>(std::move(descriptor));
		const AnimationNodeDescriptor* pointer = stored.get();
		m_ByName.emplace(pointer->Name, pointer);
		m_Ordered.push_back(pointer);
		m_Descriptors.push_back(std::move(stored));
		return true;
	}

	void AnimationNodeRegistry::BuildSchemas(AnimationNodeDescriptor& descriptor) const
	{
		// The node object as documents and commands write it (AnimationGraphData's schema in the Developer Guide).
		descriptor.PropertiesSchema = GetAnimationPropertiesObjectSchema(descriptor.Properties, descriptor.Lists, "The node's properties and lists by name; those left out keep their defaults (lists: empty)", this);
		nlohmann::json properties = {
			{ "Id", { { "type", "string" }, { "minLength", 1 }, { "maxLength", c_MaxNameLength }, { "description", "Unique in the document: letters, digits, '_' and '-'" } } },
			{ "Type", { { "type", "string" }, { "enum", nlohmann::json::array({ descriptor.Name }) }, { "description", "The node type" } } },
			{ "Name", { { "type", "string" }, { "maxLength", c_MaxStringPropertyLength }, { "description", "What the graph editor shows (\"\": the type's name)" } } },
			{ "Position", NumberArraySchema(2, "Where the graph editor draws the node") },
			{ "Properties", descriptor.PropertiesSchema } };
		if (descriptor.DynamicInputs)
		{
			const AnimationDynamicPins& dynamic = *descriptor.DynamicInputs;
			nlohmann::json count = { { "type", "integer" }, { "minimum", dynamic.Min }, { "maximum", dynamic.Max },
				{ "description", fmt::format("The number of '{}<n>' inputs, each with the default properties", dynamic.Prefix) } };
			nlohmann::json perPin = { { "type", "array" }, { "minItems", dynamic.Min }, { "maxItems", dynamic.Max },
				{ "items", GetAnimationPropertiesObjectSchema(dynamic.Properties, {}, "One input's properties; those left out keep their defaults", this) },
				{ "description", fmt::format("The '{}<n>' inputs in order, each with its properties", dynamic.Prefix) } };
			properties["DynamicInputs"] = { { "description", dynamic.Description }, { "oneOf", nlohmann::json::array({ std::move(count), std::move(perPin) }) } };
		}
		if (descriptor.IsStateMachine)
		{
			nlohmann::json stateProperties = GetAnimationPropertiesObjectSchema(descriptor.StateProperties, descriptor.StateLists, "The state's properties and lists by name", this);
			nlohmann::json transitionProperties = GetAnimationPropertiesObjectSchema(descriptor.TransitionProperties, descriptor.TransitionLists,
				"The transition's properties and lists by name", this);
			nlohmann::json graph = { { "type", "object" }, { "description", "A graph: Nodes, Links, Comments, ResultPosition (Developer Guide, \"Animation graphs\")" } };
			nlohmann::json state = { { "type", "object" },
				{ "properties", { { "Id", { { "type", "string" } } }, { "Name", { { "type", "string" } } }, { "Position", NumberArraySchema(2, "Where the graph editor draws the state") },
					{ "Properties", std::move(stateProperties) }, { "Graph", graph } } },
				{ "required", nlohmann::json::array({ "Id", "Name" }) }, { "additionalProperties", false } };
			nlohmann::json transition = { { "type", "object" },
				{ "properties", { { "Id", { { "type", "string" } } }, { "From", { { "type", "string" } } }, { "AnyState", { { "type", "boolean" } } }, { "To", { { "type", "string" } } },
					{ "Properties", std::move(transitionProperties) }, { "Graph", graph } } },
				{ "required", nlohmann::json::array({ "Id", "To" }) }, { "additionalProperties", false } };
			properties["StateMachine"] = { { "type", "object" }, { "description", "The machine's states (each with its graph) and the transitions between them" },
				{ "properties", { { "EntryState", { { "type", "string" } } }, { "States", { { "type", "array" }, { "items", std::move(state) }, { "minItems", 1 } } },
					{ "Transitions", { { "type", "array" }, { "items", std::move(transition) } } } } },
				{ "required", nlohmann::json::array({ "EntryState", "States" }) }, { "additionalProperties", false } };
		}
		nlohmann::json required = nlohmann::json::array({ "Id", "Type" });
		if (descriptor.IsStateMachine)
			required.push_back("StateMachine");
		descriptor.Schema = { { "type", "object" }, { "title", descriptor.DisplayName }, { "description", descriptor.Description }, { "properties", std::move(properties) },
			{ "required", std::move(required) }, { "additionalProperties", false } };
	}

	bool AnimationNodeRegistry::AcceptAssetType(AssetType filter, AssetType type, std::string* outError)
	{
		auto fail = [&](std::string message)
		{
			if (outError)
				*outError = fmt::format("Animation asset properties of type {} accepting {}: {}", AssetTypeToString(filter), AssetTypeToString(type), message);
			return false;
		};
		if (m_Frozen)
			return fail("the registry is frozen (asset types are accepted while the engine's modules register)");
		if (filter == AssetType::None || type == AssetType::None)
			return fail("None is no asset type");
		if (AcceptsAssetType(filter, type))
			return fail("it is accepted already");
		m_AcceptedAssetTypes.emplace_back(filter, type);
		for (const std::unique_ptr<AnimationNodeDescriptor>& descriptor : m_Descriptors)
			BuildSchemas(*descriptor);
		return true;
	}

	bool AnimationNodeRegistry::AcceptsAssetType(AssetType filter, AssetType type) const
	{
		if (filter == AssetType::None || filter == type)
			return true;
		return std::find(m_AcceptedAssetTypes.begin(), m_AcceptedAssetTypes.end(), std::pair<AssetType, AssetType>(filter, type)) != m_AcceptedAssetTypes.end();
	}

	std::vector<AssetType> AnimationNodeRegistry::GetAcceptedAssetTypes(AssetType filter) const
	{
		std::vector<AssetType> types;
		if (filter == AssetType::None)
			return types;
		types.push_back(filter);
		for (const auto& [accepting, type] : m_AcceptedAssetTypes)
		{
			if (accepting == filter)
				types.push_back(type);
		}
		return types;
	}

	const AnimationNodeDescriptor* AnimationNodeRegistry::Find(std::string_view name) const
	{
		const auto found = m_ByName.find(std::string(name));
		return found != m_ByName.end() ? found->second : nullptr;
	}

	nlohmann::json AnimationNodeRegistry::GetNodeSchema() const
	{
		nlohmann::json options = nlohmann::json::array();
		for (const AnimationNodeDescriptor* descriptor : m_Ordered)
			options.push_back(descriptor->Schema);
		return { { "oneOf", std::move(options) } };
	}

	nlohmann::json GetAnimationPropertySchema(const AnimationNodePropertyDescriptor& property, const AnimationNodeRegistry* registry)
	{
		const PropertyInfo& info = property.Info;
		std::string description = info.Tooltip;
		const std::string role = DescribeRole(property);
		if (!role.empty())
			description += (description.empty() ? "" : ". ") + role;
		nlohmann::json schema;
		switch (info.Type)
		{
			case PropertyType::Bool: schema = { { "type", "boolean" } }; break;
			case PropertyType::Int:
			case PropertyType::UInt:
				schema = { { "type", "integer" } };
				if (info.HasRange())
				{
					schema["minimum"] = static_cast<int64_t>(info.Min);
					schema["maximum"] = static_cast<int64_t>(info.Max);
				}
				else if (info.Type == PropertyType::UInt)
				{
					schema["minimum"] = 0;
				}
				break;
			case PropertyType::Float:
				schema = { { "type", "number" } };
				if (info.HasRange())
				{
					schema["minimum"] = FloatToJson(info.Min);
					schema["maximum"] = FloatToJson(info.Max);
				}
				break;
			case PropertyType::Vec2: schema = NumberArraySchema(2, {}); break;
			case PropertyType::Vec3:
			case PropertyType::Color3: schema = NumberArraySchema(3, {}); break;
			case PropertyType::Vec4:
			case PropertyType::Color4:
			case PropertyType::Quat: schema = NumberArraySchema(4, {}); break;
			case PropertyType::String: schema = { { "type", "string" }, { "maxLength", c_MaxStringPropertyLength } }; break;
			case PropertyType::Enum:
			{
				nlohmann::json names = nlohmann::json::array();
				for (const EnumValue& value : info.EnumValues)
					names.push_back(value.Name);
				schema = { { "type", "string" }, { "enum", std::move(names) } };
				break;
			}
			case PropertyType::Asset:
			{
				schema = { { "type", nlohmann::json::array({ "string", "null" }) } };
				// The types the property lists itself (AnimationNodeProperty::Asset with several types), or its filter with the
				// types the registry accepts for it (AcceptAssetType): "an AnimationClip or AnimationClipSetup".
				std::vector<AssetType> accepted = property.AssetTypes;
				if (accepted.empty() && info.AssetFilter != AssetType::None)
					accepted.push_back(info.AssetFilter);
				if (registry && info.AssetFilter != AssetType::None)
				{
					for (const AssetType type : registry->GetAcceptedAssetTypes(info.AssetFilter))
					{
						if (std::find(accepted.begin(), accepted.end(), type) == accepted.end())
							accepted.push_back(type);
					}
				}
				std::string types;
				for (size_t index = 0; index < accepted.size(); index++)
					types += fmt::format("{}{}", index == 0 ? "" : index + 1 == accepted.size() ? " or " : ", ", AssetTypeToString(accepted[index]));
				if (types.empty())
					types = "any asset";
				else
				{
					const char first = types.front();
					const bool vowel = first == 'A' || first == 'E' || first == 'I' || first == 'O' || first == 'U';
					types = fmt::format("a{} {}", vowel ? "n" : "", types);
				}
				description += fmt::format("{}An asset handle (16 hexadecimal digits) of {}, or null", description.empty() ? "" : ". ", types);
				break;
			}
			case PropertyType::Entity: schema = { { "type", "null" } }; break;
		}
		schema["description"] = std::move(description);
		schema["default"] = PropertyValueToJson(info, property.Default);
		return schema;
	}

	nlohmann::json GetAnimationListSchema(const AnimationNodeListDescriptor& list, const AnimationNodeRegistry* registry)
	{
		nlohmann::json fields = nlohmann::json::object();
		AddProperties(fields, list.Fields, registry);
		nlohmann::json item = { { "type", "object" }, { "properties", std::move(fields) }, { "additionalProperties", false },
			{ "description", "One item; fields left out keep their defaults" } };
		return { { "type", "array" }, { "items", std::move(item) }, { "maxItems", list.MaxItems }, { "description", list.Description }, { "default", nlohmann::json::array() } };
	}

	nlohmann::json GetAnimationPropertiesObjectSchema(std::span<const AnimationNodePropertyDescriptor> properties, std::span<const AnimationNodeListDescriptor> lists,
		std::string description, const AnimationNodeRegistry* registry)
	{
		nlohmann::json schemaProperties = nlohmann::json::object();
		AddProperties(schemaProperties, properties, registry);
		for (const AnimationNodeListDescriptor& list : lists)
			schemaProperties[list.Name] = GetAnimationListSchema(list, registry);
		return { { "type", "object" }, { "description", std::move(description) }, { "properties", std::move(schemaProperties) }, { "additionalProperties", false } };
	}

	bool CheckAnimationPropertyValue(const AnimationNodePropertyDescriptor& property, const PropertyValue& value, std::string& outError)
	{
		const PropertyInfo& info = property.Info;
		if (value.index() != GetPropertyValueIndex(info.Type))
		{
			outError = fmt::format("must be a {}", PropertyTypeToString(info.Type));
			return false;
		}
		auto finite = [](float number) { return std::isfinite(number) && std::abs(number) <= 1.0e30f; };
		bool isFinite = true;
		if (const float* number = std::get_if<float>(&value))
			isFinite = finite(*number);
		else if (const glm::vec2* vector2 = std::get_if<glm::vec2>(&value))
			isFinite = finite(vector2->x) && finite(vector2->y);
		else if (const glm::vec3* vector3 = std::get_if<glm::vec3>(&value))
			isFinite = finite(vector3->x) && finite(vector3->y) && finite(vector3->z);
		else if (const glm::vec4* vector4 = std::get_if<glm::vec4>(&value))
			isFinite = finite(vector4->x) && finite(vector4->y) && finite(vector4->z) && finite(vector4->w);
		else if (const glm::quat* rotation = std::get_if<glm::quat>(&value))
			isFinite = finite(rotation->x) && finite(rotation->y) && finite(rotation->z) && finite(rotation->w);
		if (!isFinite)
		{
			outError = "must be finite";
			return false;
		}
		if (!info.IsInRange(value, &outError))
			return false;
		if (info.Type == PropertyType::Enum && !info.FindEnumValue(std::get<int32_t>(value)))
		{
			outError = "must be one of the type's options";
			return false;
		}
		if (const std::string* text = std::get_if<std::string>(&value))
		{
			if (text->size() > c_MaxStringPropertyLength)
			{
				outError = fmt::format("must have at most {} bytes", c_MaxStringPropertyLength);
				return false;
			}
			if (std::any_of(text->begin(), text->end(), [](char character) { return static_cast<unsigned char>(character) < 0x20; }))
			{
				outError = "must have no control characters";
				return false;
			}
		}
		return true;
	}

}
