#include "stpch.h"
#include "Strata/VFX/ParticleSystemAsset.h"

#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <unordered_set>

namespace Strata
{

	namespace
	{

		constexpr std::string_view c_DocumentKey = "ParticleSystem";

		std::atomic<uint64_t> s_NextBakeID { 1 };

		void Fail(std::string* outError, std::string message)
		{
			if (outError)
				*outError = std::move(message);
		}

		// A whole number from 0 to `max` (JSON written by code may hold non-negative numbers as signed integers), or nullopt.
		std::optional<uint64_t> ReadCount(const nlohmann::json& value, uint64_t max)
		{
			if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<int64_t>() < 0))
				return std::nullopt;
			const uint64_t count = value.get<uint64_t>();
			if (count > max)
				return std::nullopt;
			return count;
		}

		// An unknown member: a warning when warnings are collected, else an error.
		bool Unknown(std::vector<std::string>* outWarnings, std::string* outError, std::string_view where, std::string_view key)
		{
			if (!outWarnings)
			{
				Fail(outError, fmt::format("{} has no member \"{}\"", where, key));
				return false;
			}
			outWarnings->push_back(fmt::format("{}: the member \"{}\" is unknown and was ignored", where, key));
			return true;
		}

		bool ReadVector3(const nlohmann::json& json, glm::vec3& outValue)
		{
			if (!json.is_array() || json.size() != 3)
				return false;
			for (size_t index = 0; index < 3; index++)
			{
				if (!json[index].is_number())
					return false;
				const double value = json[index].get<double>();
				if (!std::isfinite(value) || std::abs(value) > 1.0e7)
					return false;
				outValue[static_cast<glm::length_t>(index)] = static_cast<float>(value);
			}
			return true;
		}

		bool ReadFloat(const nlohmann::json& json, float min, float max, float& outValue)
		{
			if (!json.is_number())
				return false;
			const double value = json.get<double>();
			if (!std::isfinite(value))
				return false;
			outValue = static_cast<float>(std::clamp(value, double(min), double(max)));
			return true;
		}

		bool IsValidName(std::string_view name)
		{
			return !name.empty() && name.size() <= ParticleSystemAsset::c_MaxNameLength
				&& std::none_of(name.begin(), name.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; });
		}

		const nlohmann::json* ReadDocument(const nlohmann::json& json, std::string* outError)
		{
			const nlohmann::json* header = JsonUtils::Find(json, "Strata");
			if (!header || !header->is_object() || JsonUtils::GetString(*header, "Format") != c_DocumentKey)
			{
				Fail(outError, "Not a Strata particle system document");
				return nullptr;
			}
			const uint64_t version = JsonUtils::GetUInt(*header, "Version", 0);
			if (version == 0 || version > ParticleSystemAsset::c_FormatVersion)
			{
				Fail(outError, fmt::format("Unsupported particle system version {}", version));
				return nullptr;
			}
			const nlohmann::json* content = JsonUtils::Find(json, c_DocumentKey);
			if (!content || !content->is_object())
			{
				Fail(outError, "The document has no \"ParticleSystem\" object");
				return nullptr;
			}
			return content;
		}

		uint32_t RoundUpToPool(double count)
		{
			if (!(count > 0.0))
				return ParticleGPU::c_PoolAlignment;
			const double rounded = std::ceil(count / ParticleGPU::c_PoolAlignment) * ParticleGPU::c_PoolAlignment;
			return static_cast<uint32_t>(std::min(rounded, double(ParticleSystemAsset::c_MaxCapacity)));
		}

		// The largest a baked value gives (curves by their rows' samples), before its parameter.
		float GetLargest(const ParticleGPU::GPUValue& value, const std::vector<float>& rows)
		{
			auto rowMax = [&rows](uint32_t row)
			{
				if (row == ParticleGPU::c_NoRow || (row + 1) * ParticleGPU::c_CurveSamples > rows.size())
					return 0.0f;
				const auto begin = rows.begin() + row * ParticleGPU::c_CurveSamples;
				return *std::max_element(begin, begin + ParticleGPU::c_CurveSamples);
			};
			switch (static_cast<ParticleGPU::ValueMode>(value.Mode & 0xFFu))
			{
				case ParticleGPU::ValueMode::Constant:   return value.A;
				case ParticleGPU::ValueMode::Range:      return std::max(value.A, value.B);
				case ParticleGPU::ValueMode::Curve:      return rowMax(value.Tables & 0xFFFFu);
				case ParticleGPU::ValueMode::CurveRange: return std::max(rowMax(value.Tables & 0xFFFFu), rowMax(value.Tables >> 16u));
			}
			return value.A;
		}

		void AddAssetFields(std::span<const ParticleFieldDescriptor> descriptors, std::span<const ParticleFieldValue> values, std::vector<AssetHandle>& out)
		{
			for (size_t index = 0; index < descriptors.size() && index < values.size(); index++)
			{
				if (descriptors[index].Type == ParticleFieldType::Asset)
				{
					const AssetHandle handle = std::get<AssetHandle>(values[index]);
					if (static_cast<uint64_t>(handle) != 0)
						out.push_back(handle);
				}
				else if (descriptors[index].Type == ParticleFieldType::List)
				{
					for (const ParticleListItem& item : std::get<std::vector<ParticleListItem>>(values[index]))
						AddAssetFields(descriptors[index].Items, item.Fields, out);
				}
			}
		}

	}

	const char* ParticleParameterTypeToString(ParticleParameterType type)
	{
		switch (type)
		{
			case ParticleParameterType::Float:   return "Float";
			case ParticleParameterType::Vector3: return "Vector3";
			case ParticleParameterType::Color:   return "Color";
		}
		return "Float";
	}

	std::optional<ParticleParameterType> ParticleParameterTypeFromString(std::string_view text)
	{
		for (ParticleParameterType type : { ParticleParameterType::Float, ParticleParameterType::Vector3, ParticleParameterType::Color })
		{
			if (text == ParticleParameterTypeToString(type))
				return type;
		}
		return std::nullopt;
	}

	const ParticleModuleData* ParticleEmitterData::FindModule(std::string_view type) const
	{
		const auto found = std::find_if(Modules.begin(), Modules.end(), [type](const ParticleModuleData& module) { return module.Type == type; });
		return found != Modules.end() ? &*found : nullptr;
	}

	ParticleModuleData* ParticleEmitterData::FindModule(std::string_view type)
	{
		const auto found = std::find_if(Modules.begin(), Modules.end(), [type](const ParticleModuleData& module) { return module.Type == type; });
		return found != Modules.end() ? &*found : nullptr;
	}

	////////////////////////////////////////////////////////////////////////////////
	// JSON
	////////////////////////////////////////////////////////////////////////////////

	std::optional<ParticleSystemData> ParticleSystemAsset::DataFromJson(const nlohmann::json& content, const ParticleModuleRegistry& registry,
		std::vector<std::string>* outWarnings, std::string* outError)
	{
		if (!content.is_object())
		{
			Fail(outError, "A particle system must be an object");
			return std::nullopt;
		}
		ParticleSystemData data;
		for (const auto& [key, value] : content.items())
		{
			if (key == "Seed")
			{
				const std::optional<uint64_t> seed = ReadCount(value, 0xFFFFFFFFull);
				if (!seed)
				{
					Fail(outError, "\"Seed\" must be an integer from 0 to 4294967295");
					return std::nullopt;
				}
				data.Seed = static_cast<uint32_t>(*seed);
			}
			else if (key == "Bounds")
			{
				const nlohmann::json* center = value.is_object() ? JsonUtils::Find(value, "Center") : nullptr;
				const nlohmann::json* extents = value.is_object() ? JsonUtils::Find(value, "Extents") : nullptr;
				if (!center || !extents || !ReadVector3(*center, data.BoundsCenter) || !ReadVector3(*extents, data.BoundsExtents) || value.size() != 2)
				{
					Fail(outError, "\"Bounds\" must be {\"Center\": [x, y, z], \"Extents\": [x, y, z]} in meters");
					return std::nullopt;
				}
				data.BoundsExtents = glm::max(data.BoundsExtents, glm::vec3(0.0f));
			}
			else if (key == "LODDistance" || key == "CullDistance")
			{
				float& target = key == "LODDistance" ? data.LODDistance : data.CullDistance;
				if (!ReadFloat(value, 0.0f, 1.0e6f, target))
				{
					Fail(outError, fmt::format("\"{}\" must be a distance in meters", key));
					return std::nullopt;
				}
			}
			else if (key == "Parameters")
			{
				if (!value.is_array() || value.size() > ParticleGPU::c_MaxParameters)
				{
					Fail(outError, fmt::format("\"Parameters\" must be an array of at most {} parameters", ParticleGPU::c_MaxParameters));
					return std::nullopt;
				}
				for (const nlohmann::json& entry : value)
				{
					ParticleParameter parameter;
					const std::string where = fmt::format("Parameters[{}]", data.Parameters.size());
					if (!entry.is_object())
					{
						Fail(outError, fmt::format("{} must be an object", where));
						return std::nullopt;
					}
					bool typed = false;
					const nlohmann::json* defaultValue = nullptr;
					for (const auto& [member, field] : entry.items())
					{
						if (member == "Name" && field.is_string())
							parameter.Name = field.get<std::string>();
						else if (member == "Type" && field.is_string() && ParticleParameterTypeFromString(field.get_ref<const std::string&>()))
						{
							parameter.Type = *ParticleParameterTypeFromString(field.get_ref<const std::string&>());
							typed = true;
						}
						else if (member == "Default")
							defaultValue = &field;
						else if (member == "Name" || member == "Type")
						{
							Fail(outError, fmt::format("{}.{} must be a name{}", where, member, member == "Type" ? " (\"Float\", \"Vector3\" or \"Color\")" : ""));
							return std::nullopt;
						}
						else if (!Unknown(outWarnings, outError, where, member))
							return std::nullopt;
					}
					if (!typed)
					{
						Fail(outError, fmt::format("{} needs a \"Type\"", where));
						return std::nullopt;
					}
					if (defaultValue)
					{
						glm::vec4 read(0.0f, 0.0f, 0.0f, 1.0f);
						bool valid = false;
						if (defaultValue->is_number())
						{
							valid = ReadFloat(*defaultValue, -1.0e7f, 1.0e7f, read.x);
							read = glm::vec4(read.x, read.x, read.x, parameter.Type == ParticleParameterType::Color ? 1.0f : read.x);
						}
						else if (defaultValue->is_array() && defaultValue->size() >= 1 && defaultValue->size() <= 4)
						{
							valid = true;
							for (size_t index = 0; valid && index < defaultValue->size(); index++)
								valid = ReadFloat((*defaultValue)[index], -1.0e7f, 1.0e7f, read[static_cast<glm::length_t>(index)]);
						}
						if (!valid)
						{
							Fail(outError, fmt::format("{}.Default must be a number or [x, y, z, w]", where));
							return std::nullopt;
						}
						parameter.Default = read;
					}
					data.Parameters.push_back(std::move(parameter));
				}
			}
			else if (key == "Emitters")
			{
				if (!value.is_array() || value.size() > ParticleGPU::c_MaxEmitters)
				{
					Fail(outError, fmt::format("\"Emitters\" must be an array of at most {} emitters", ParticleGPU::c_MaxEmitters));
					return std::nullopt;
				}
				for (const nlohmann::json& entry : value)
				{
					// Errors name the emitter as the document does, once it has a name.
					const nlohmann::json* name = entry.is_object() ? JsonUtils::Find(entry, "Name") : nullptr;
					const std::string where = name && name->is_string()
						? fmt::format("Emitters[{}] (\"{}\")", data.Emitters.size(), name->get_ref<const std::string&>())
						: fmt::format("Emitters[{}]", data.Emitters.size());
					if (!entry.is_object())
					{
						Fail(outError, fmt::format("{} must be an object", where));
						return std::nullopt;
					}
					ParticleEmitterData emitter;
					std::optional<ParticleModuleData> simulation = registry.MakeDefault("Simulation");
					std::optional<ParticleModuleData> renderer = registry.MakeDefault("Renderer");
					if (!simulation || !renderer)
					{
						Fail(outError, "The particle module registry has no Simulation or Renderer section");
						return std::nullopt;
					}
					emitter.Simulation = std::move(*simulation);
					emitter.Renderer = std::move(*renderer);
					for (const auto& [member, field] : entry.items())
					{
						std::string error;
						if (member == "Name")
						{
							if (!field.is_string())
							{
								Fail(outError, fmt::format("{}.Name must be text", where));
								return std::nullopt;
							}
							emitter.Name = field.get<std::string>();
						}
						else if (member == "Enabled")
						{
							if (!field.is_boolean())
							{
								Fail(outError, fmt::format("{}.Enabled must be true or false", where));
								return std::nullopt;
							}
							emitter.Enabled = field.get<bool>();
						}
						else if (member == "Capacity")
						{
							const std::optional<uint64_t> capacity = ReadCount(field, c_MaxCapacity);
							if (!capacity)
							{
								Fail(outError, fmt::format("{}.Capacity must be an integer from 0 (derived) to {}", where, c_MaxCapacity));
								return std::nullopt;
							}
							emitter.Capacity = static_cast<uint32_t>(*capacity);
						}
						else if (member == "Simulation" || member == "Renderer")
						{
							std::vector<std::string> warnings;
							std::optional<ParticleModuleData> section = registry.ModuleFromJson(field, member, outWarnings ? &warnings : nullptr, &error);
							if (!section)
							{
								Fail(outError, fmt::format("{}.{}", where, error));
								return std::nullopt;
							}
							for (std::string& warning : warnings)
								outWarnings->push_back(fmt::format("{}.{}", where, warning));
							(member == "Simulation" ? emitter.Simulation : emitter.Renderer) = std::move(*section);
						}
						else if (member == "Modules")
						{
							if (!field.is_array())
							{
								Fail(outError, fmt::format("{}.Modules must be an array", where));
								return std::nullopt;
							}
							for (const nlohmann::json& object : field)
							{
								std::vector<std::string> warnings;
								std::optional<ParticleModuleData> module = registry.ModuleFromJson(object, {}, outWarnings ? &warnings : nullptr, &error);
								if (!module)
								{
									// A module type this engine does not know (a newer one's) is left out with a warning.
									const nlohmann::json* type = object.is_object() ? JsonUtils::Find(object, "Type") : nullptr;
									if (outWarnings && type && type->is_string() && !registry.Find(type->get_ref<const std::string&>()))
									{
										outWarnings->push_back(fmt::format("{}.Modules: the module type \"{}\" is unknown and was left out", where,
											type->get_ref<const std::string&>()));
										continue;
									}
									Fail(outError, fmt::format("{}.Modules: {}", where, error));
									return std::nullopt;
								}
								for (std::string& warning : warnings)
									outWarnings->push_back(fmt::format("{}.{}", where, warning));
								if (emitter.FindModule(module->Type))
								{
									Fail(outError, fmt::format("{}.Modules: the module {} is there twice", where, module->Type));
									return std::nullopt;
								}
								emitter.Modules.push_back(std::move(*module));
							}
						}
						else if (!Unknown(outWarnings, outError, where, member))
							return std::nullopt;
					}
					data.Emitters.push_back(std::move(emitter));
				}
			}
			else if (!Unknown(outWarnings, outError, "The particle system", key))
				return std::nullopt;
		}
		return data;
	}

	nlohmann::json ParticleSystemAsset::EmitterToJson(const ParticleEmitterData& emitter, const ParticleModuleRegistry& registry)
	{
		nlohmann::json modules = nlohmann::json::array();
		for (const ParticleModuleData& module : emitter.Modules)
			modules.push_back(registry.ModuleToJson(module));
		return { { "Name", emitter.Name }, { "Enabled", emitter.Enabled }, { "Capacity", emitter.Capacity },
			{ "Simulation", registry.ModuleToJson(emitter.Simulation) }, { "Modules", std::move(modules) }, { "Renderer", registry.ModuleToJson(emitter.Renderer) } };
	}

	nlohmann::json ParticleSystemAsset::DataToJson(const ParticleSystemData& data, const ParticleModuleRegistry& registry)
	{
		auto vector3 = [](const glm::vec3& value) { return nlohmann::json::array({ FloatToJson(value.x), FloatToJson(value.y), FloatToJson(value.z) }); };
		nlohmann::json parameters = nlohmann::json::array();
		for (const ParticleParameter& parameter : data.Parameters)
		{
			const glm::vec4& value = parameter.Default;
			parameters.push_back({ { "Name", parameter.Name }, { "Type", ParticleParameterTypeToString(parameter.Type) },
				{ "Default", nlohmann::json::array({ FloatToJson(value.x), FloatToJson(value.y), FloatToJson(value.z), FloatToJson(value.w) }) } });
		}
		nlohmann::json emitters = nlohmann::json::array();
		for (const ParticleEmitterData& emitter : data.Emitters)
			emitters.push_back(EmitterToJson(emitter, registry));
		return { { "Seed", data.Seed }, { "Bounds", { { "Center", vector3(data.BoundsCenter) }, { "Extents", vector3(data.BoundsExtents) } } },
			{ "LODDistance", FloatToJson(data.LODDistance) }, { "CullDistance", FloatToJson(data.CullDistance) }, { "Parameters", std::move(parameters) },
			{ "Emitters", std::move(emitters) } };
	}

	Ref<ParticleSystemAsset> ParticleSystemAsset::FromJson(const nlohmann::json& document, const ParticleModuleRegistry& registry, std::string* outError,
		std::vector<std::string>* outWarnings)
	{
		const nlohmann::json* content = ReadDocument(document, outError);
		if (!content)
			return nullptr;
		std::vector<std::string> warnings;
		std::optional<ParticleSystemData> data = DataFromJson(*content, registry, &warnings, outError);
		if (!data)
			return nullptr;
		// Read and clamped by the reader already: built without Create's second reading.
		Ref<ParticleSystemAsset> asset = Build(std::move(*data), registry, outError, &warnings);
		if (!asset)
			return nullptr;
		asset->m_Warnings = warnings;
		if (outWarnings)
			outWarnings->insert(outWarnings->end(), warnings.begin(), warnings.end());
		return asset;
	}

	Ref<ParticleSystemAsset> ParticleSystemAsset::Deserialize(std::span<const uint8_t> data, std::string* outError, std::vector<std::string>* outWarnings)
	{
		const std::optional<nlohmann::json> json = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), outError);
		if (!json)
			return nullptr;
		return FromJson(*json, ParticleModuleRegistry::GetProcessRegistry(), outError, outWarnings);
	}

	bool ParticleSystemAsset::CollectReferences(const nlohmann::json& document, std::vector<AssetHandle>& outReferences, std::string* outError)
	{
		const nlohmann::json* content = ReadDocument(document, outError);
		if (!content)
			return false;
		const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry();
		std::vector<std::string> warnings;
		const std::optional<ParticleSystemData> data = DataFromJson(*content, registry, &warnings, outError);
		if (!data)
			return false;
		for (const ParticleEmitterData& emitter : data->Emitters)
		{
			auto add = [&](const ParticleModuleData& module)
			{
				if (const ParticleModuleDescriptor* descriptor = registry.Find(module.Type))
					AddAssetFields(descriptor->Fields, module.Fields, outReferences);
			};
			add(emitter.Simulation);
			for (const ParticleModuleData& module : emitter.Modules)
				add(module);
			add(emitter.Renderer);
		}
		return true;
	}

	nlohmann::json ParticleSystemAsset::Serialize() const
	{
		nlohmann::json json;
		json["Strata"] = { { "Format", c_DocumentKey }, { "Version", c_FormatVersion } };
		json[std::string(c_DocumentKey)] = DataToJson(m_Data, ParticleModuleRegistry::GetProcessRegistry());
		return json;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Validation and baking
	////////////////////////////////////////////////////////////////////////////////

	Ref<ParticleSystemAsset> ParticleSystemAsset::Create(ParticleSystemData data, const ParticleModuleRegistry& registry, std::string* outError,
		std::vector<std::string>* outWarnings)
	{
		if (!CheckStructure(data, registry, outError))
			return nullptr;
		// Data built in code (commands, the editor, tests) is read as a document is: every field of its module's type (the
		// typed reads and the JSON form need it), then through its JSON form, read strictly, which refuses what is not finite
		// and clamps every range and count as a document's reader does.
		for (const ParticleEmitterData& emitter : data.Emitters)
		{
			for (const ParticleModuleData* module : { &emitter.Simulation, &emitter.Renderer })
			{
				std::string error;
				if (!registry.CheckFields(*module, &error))
				{
					Fail(outError, fmt::format("Emitter \"{}\": {}", emitter.Name, error));
					return nullptr;
				}
			}
			for (const ParticleModuleData& module : emitter.Modules)
			{
				std::string error;
				if (!registry.CheckFields(module, &error))
				{
					Fail(outError, fmt::format("Emitter \"{}\": {}", emitter.Name, error));
					return nullptr;
				}
			}
		}
		std::optional<ParticleSystemData> normalized = DataFromJson(DataToJson(data, registry), registry, nullptr, outError);
		if (!normalized)
			return nullptr;
		return Build(std::move(*normalized), registry, outError, outWarnings);
	}

	bool ParticleSystemAsset::CheckStructure(const ParticleSystemData& data, const ParticleModuleRegistry& registry, std::string* outError)
	{
		if (data.Parameters.size() > ParticleGPU::c_MaxParameters)
		{
			Fail(outError, fmt::format("A particle system has at most {} parameters", ParticleGPU::c_MaxParameters));
			return false;
		}
		if (data.Emitters.size() > ParticleGPU::c_MaxEmitters)
		{
			Fail(outError, fmt::format("A particle system has at most {} emitters", ParticleGPU::c_MaxEmitters));
			return false;
		}
		std::unordered_set<std::string> names;
		for (const ParticleParameter& parameter : data.Parameters)
		{
			if (!IsValidName(parameter.Name) || !names.insert(parameter.Name).second)
			{
				Fail(outError, fmt::format("The parameter name \"{}\" is empty, too long or taken", parameter.Name));
				return false;
			}
		}
		names.clear();
		for (const ParticleEmitterData& emitter : data.Emitters)
		{
			if (!IsValidName(emitter.Name) || !names.insert(emitter.Name).second)
			{
				Fail(outError, fmt::format("The emitter name \"{}\" is empty, too long or taken", emitter.Name));
				return false;
			}
			if (emitter.Capacity > c_MaxCapacity)
			{
				Fail(outError, fmt::format("Emitter \"{}\": the capacity is at most {}", emitter.Name, c_MaxCapacity));
				return false;
			}
			// Modules in the registry's order, each type once; every module of a type the registry has, with its fields.
			for (const ParticleModuleData* module : { &emitter.Simulation, &emitter.Renderer })
			{
				const ParticleModuleDescriptor* descriptor = registry.Find(module->Type);
				if (!descriptor || !descriptor->Section || module->Fields.size() != descriptor->Fields.size())
				{
					Fail(outError, fmt::format("Emitter \"{}\": its {} section does not match the registry", emitter.Name, module->Type));
					return false;
				}
			}
			if (emitter.Simulation.Type != "Simulation" || emitter.Renderer.Type != "Renderer")
			{
				Fail(outError, fmt::format("Emitter \"{}\": its sections are not Simulation and Renderer", emitter.Name));
				return false;
			}
			for (const ParticleModuleData& module : emitter.Modules)
			{
				const ParticleModuleDescriptor* descriptor = registry.Find(module.Type);
				if (!descriptor || descriptor->Section || module.Fields.size() != descriptor->Fields.size())
				{
					Fail(outError, fmt::format("Emitter \"{}\": the module \"{}\" is no module type of the registry", emitter.Name, module.Type));
					return false;
				}
				if (std::count_if(emitter.Modules.begin(), emitter.Modules.end(), [&module](const ParticleModuleData& other) { return other.Type == module.Type; }) > 1)
				{
					Fail(outError, fmt::format("Emitter \"{}\": the module {} is there twice", emitter.Name, module.Type));
					return false;
				}
			}
		}
		return true;
	}

	Ref<ParticleSystemAsset> ParticleSystemAsset::Build(ParticleSystemData data, const ParticleModuleRegistry& registry, std::string* outError,
		std::vector<std::string>* outWarnings)
	{
		if (!CheckStructure(data, registry, outError))
			return nullptr;
		for (ParticleEmitterData& emitter : data.Emitters)
		{
			std::stable_sort(emitter.Modules.begin(), emitter.Modules.end(),
				[&registry](const ParticleModuleData& a, const ParticleModuleData& b) { return registry.GetOrder(a.Type) < registry.GetOrder(b.Type); });
		}

		Ref<ParticleSystemAsset> asset = CreateRef<ParticleSystemAsset>();
		asset->m_Data = std::move(data);
		std::vector<std::string> warnings;
		if (!asset->Bake(registry, &warnings, outError))
			return nullptr;
		asset->m_Warnings = warnings;
		if (outWarnings)
			outWarnings->insert(outWarnings->end(), warnings.begin(), warnings.end());
		asset->m_BakeID = s_NextBakeID.fetch_add(1, std::memory_order_relaxed);
		return asset;
	}

	bool ParticleSystemAsset::Bake(const ParticleModuleRegistry& registry, std::vector<std::string>* outWarnings, std::string* outError)
	{
		const size_t emitterCount = m_Data.Emitters.size();

		// Sub-emitter targets: by name, never the emitter itself, and no cycles.
		std::vector<std::vector<uint32_t>> children(emitterCount);
		std::vector<bool> isChild(emitterCount, false);
		const ParticleModuleDescriptor* subEmitters = registry.Find("SubEmitters");
		for (size_t index = 0; index < emitterCount; index++)
		{
			const ParticleModuleData* module = m_Data.Emitters[index].FindModule("SubEmitters");
			if (!module || !module->Enabled || !subEmitters)
				continue;
			for (const ParticleListItem& item : ParticleFields::GetList(module->Fields, *subEmitters, "Entries"))
			{
				const std::string& name = std::get<std::string>(item.Fields[1]);
				const std::optional<uint32_t> target = FindEmitter(name);
				if (!target || *target == index)
				{
					Fail(outError, fmt::format("Emitter \"{}\": a sub-emitter names {} \"{}\"", m_Data.Emitters[index].Name, target ? "the emitter itself," : "no emitter", name));
					return false;
				}
				children[index].push_back(*target);
				isChild[*target] = true;
			}
		}
		// Parents before children (Kahn's order); what remains is a cycle.
		std::vector<uint32_t> order;
		{
			std::vector<uint32_t> parents(emitterCount, 0);
			for (const std::vector<uint32_t>& targets : children)
				for (uint32_t target : targets)
					parents[target]++;
			for (uint32_t index = 0; index < emitterCount; index++)
				if (parents[index] == 0)
					order.push_back(index);
			for (size_t next = 0; next < order.size(); next++)
			{
				for (uint32_t target : children[order[next]])
				{
					if (--parents[target] == 0)
						order.push_back(target);
				}
			}
			if (order.size() != emitterCount)
			{
				Fail(outError, "The sub-emitters form a cycle (an emitter spawns, through its children, itself)");
				return false;
			}
		}

		ParticleTableBuilder tables([this](std::string_view name, bool color, std::string* outError) -> std::optional<uint32_t>
		{
			const std::optional<uint32_t> slot = FindParameter(name);
			if (!slot)
			{
				Fail(outError, fmt::format("the parameter \"{}\" is not declared", name));
				return std::nullopt;
			}
			const ParticleParameterType type = m_Data.Parameters[*slot].Type;
			if ((color && type != ParticleParameterType::Color) || (!color && type != ParticleParameterType::Float))
			{
				Fail(outError, fmt::format("the parameter \"{}\" is a {} parameter: values take Float parameters, colors Color ones", name,
					ParticleParameterTypeToString(type)));
				return std::nullopt;
			}
			return slot;
		});
		const ParticleModuleBakeContext context { tables, [this](std::string_view name) { return FindEmitter(name); } };
		// Derived capacities take a value's parameter at its default (a larger value at run time replaces the oldest particles
		// early; instances scale their ranges by SpawnScale themselves).
		auto largestWithDefault = [this](const ParticleGPU::GPUValue& value, const std::vector<float>& rows)
		{
			const float largest = GetLargest(value, rows);
			const uint32_t slot = (value.Mode >> 8u) & 0xFFu;
			return slot < m_Data.Parameters.size() ? largest * std::max(0.0f, m_Data.Parameters[slot].Default.x) : largest;
		};

		m_Params.assign(emitterCount, ParticleGPU::GPUEmitterParams());
		m_Spawns.assign(emitterCount, ParticleEmitterSpawn());
		m_Lights.assign(emitterCount, ParticleEmitterLight());
		const ParticleModuleDescriptor* lightDescriptor = registry.Find("Light");
		const std::optional<ParticleModuleData> defaultInitial = registry.MakeDefault("Initial");
		const ParticleModuleDescriptor* spawnDescriptor = registry.Find("Spawn");
		const ParticleModuleDescriptor* simulationDescriptor = registry.Find("Simulation");
		const ParticleModuleDescriptor* rendererDescriptor = registry.Find("Renderer");
		if (!defaultInitial || !spawnDescriptor || !simulationDescriptor || !rendererDescriptor)
		{
			Fail(outError, "The particle module registry lacks a built-in module");
			return false;
		}
		for (size_t index = 0; index < emitterCount; index++)
		{
			const ParticleEmitterData& emitter = m_Data.Emitters[index];
			ParticleGPU::GPUEmitterParams& params = m_Params[index];
			params.EmitterIndex = static_cast<uint32_t>(index);
			auto bake = [&](const ParticleModuleData& module) -> bool
			{
				const ParticleModuleDescriptor* descriptor = registry.Find(module.Type);
				std::string error;
				if (!descriptor->Bake(context, module.Fields, params, &error))
				{
					Fail(outError, fmt::format("Emitter \"{}\": {}", emitter.Name, error));
					return false;
				}
				return true;
			};
			if (!bake(emitter.Simulation) || !bake(emitter.Renderer))
				return false;
			// Initial values are always read: an emitter without the module spawns with its defaults.
			const ParticleModuleData* initial = emitter.FindModule("Initial");
			if (!bake(initial && initial->Enabled ? *initial : *defaultInitial))
				return false;
			for (const ParticleModuleData& module : emitter.Modules)
			{
				if (module.Enabled && module.Type != "Initial" && !bake(module))
					return false;
			}
			if (isChild[index])
				params.Simulation.Flags |= ParticleGPU::c_SimulationChild;

			// The CPU's spawn settings.
			ParticleEmitterSpawn& spawn = m_Spawns[index];
			spawn.Enabled = emitter.Enabled;
			spawn.Child = isChild[index];
			spawn.Duration = ParticleFields::GetFloat(emitter.Simulation.Fields, *simulationDescriptor, "Duration");
			spawn.Looping = ParticleFields::GetBool(emitter.Simulation.Fields, *simulationDescriptor, "Looping");
			spawn.Prewarm = ParticleFields::GetBool(emitter.Simulation.Fields, *simulationDescriptor, "Prewarm");
			spawn.StartDelay = ParticleFields::GetFloat(emitter.Simulation.Fields, *simulationDescriptor, "StartDelay");
			spawn.Speed = ParticleFields::GetFloat(emitter.Simulation.Fields, *simulationDescriptor, "Speed");
			spawn.Local = params.Simulation.Space == static_cast<uint32_t>(ParticleGPU::SimulationSpace::Local);
			spawn.Texture = ParticleFields::GetAsset(emitter.Renderer.Fields, *rendererDescriptor, "Texture");
			spawn.NormalMap = ParticleFields::GetAsset(emitter.Renderer.Fields, *rendererDescriptor, "NormalMap");
			const ParticleModuleData* spawnModule = emitter.FindModule("Spawn");
			if (spawnModule && spawnModule->Enabled && spawn.Child && outWarnings)
				outWarnings->push_back(fmt::format("Emitter \"{}\" spawns only from sub-emitter events: its Spawn module is not used", emitter.Name));
			if (spawnModule && spawnModule->Enabled && !spawn.Child)
			{
				std::string error;
				const ParticleValue& rate = ParticleFields::GetValue(spawnModule->Fields, *spawnDescriptor, "Rate");
				const ParticleValue& distance = ParticleFields::GetValue(spawnModule->Fields, *spawnDescriptor, "RateOverDistance");
				bool valid = tables.BakeValue(rate, 1.0f, spawn.Rate, &error) && tables.BakeValue(distance, 1.0f, spawn.RateOverDistance, &error);
				for (const ParticleListItem& item : ParticleFields::GetList(spawnModule->Fields, *spawnDescriptor, "Bursts"))
				{
					if (!valid)
						break;
					ParticleBurst burst;
					burst.Time = std::get<float>(item.Fields[0]);
					valid = tables.BakeValue(std::get<ParticleValue>(item.Fields[1]), 1.0f, burst.Count, &error);
					burst.Cycles = static_cast<uint32_t>(std::get<int64_t>(item.Fields[2]));
					burst.Interval = std::get<float>(item.Fields[3]);
					burst.Probability = std::get<float>(item.Fields[4]);
					spawn.Bursts.push_back(burst);
				}
				if (!valid)
				{
					Fail(outError, fmt::format("Emitter \"{}\": Spawn: {}", emitter.Name, error));
					return false;
				}
			}
			spawn.MaxLifetime = std::max(largestWithDefault(params.Initial.Lifetime, tables.GetCurveRows()), 0.001f);

			// The CPU's light (registries without the module have none). A child emitter has no cycle of its own to light over.
			const ParticleModuleData* lightModule = lightDescriptor ? emitter.FindModule("Light") : nullptr;
			if (lightModule && lightModule->Enabled && spawn.Child && outWarnings)
				outWarnings->push_back(fmt::format("Emitter \"{}\" spawns only from sub-emitter events: its Light module is not used", emitter.Name));
			if (lightModule && lightModule->Enabled && !spawn.Child)
			{
				const std::span<const ParticleFieldValue> fields = lightModule->Fields;
				ParticleEmitterLight& light = m_Lights[index];
				std::string error;
				if (!tables.BakeValue(ParticleFields::GetValue(fields, *lightDescriptor, "Intensity"), 1.0f, light.Intensity, &error))
				{
					Fail(outError, fmt::format("Emitter \"{}\": Light: {}", emitter.Name, error));
					return false;
				}
				light.Enabled = emitter.Enabled;
				light.Color = ParticleFields::GetVector3(fields, *lightDescriptor, "Color");
				light.Range = ParticleFields::GetFloat(fields, *lightDescriptor, "Range");
				light.Offset = ParticleFields::GetVector3(fields, *lightDescriptor, "Offset");
				light.SourceRadius = ParticleFields::GetFloat(fields, *lightDescriptor, "SourceRadius");
				light.Flicker = ParticleFields::GetFloat(fields, *lightDescriptor, "Flicker");
				light.FlickerRate = ParticleFields::GetFloat(fields, *lightDescriptor, "FlickerRate");
				light.FadeIn = ParticleFields::GetFloat(fields, *lightDescriptor, "FadeIn");
				light.FadeOut = ParticleFields::GetFloat(fields, *lightDescriptor, "FadeOut");
				light.CastShadows = ParticleFields::GetBool(fields, *lightDescriptor, "CastShadows");
				light.ShadowBias = ParticleFields::GetFloat(fields, *lightDescriptor, "ShadowBias");
				light.ShadowNormalBias = ParticleFields::GetFloat(fields, *lightDescriptor, "ShadowNormalBias");
				light.ShadowFilterRadius = ParticleFields::GetFloat(fields, *lightDescriptor, "ShadowFilterRadius");
			}
		}

		// Derived capacities: the peak rate (the rate's largest value, and rate over distance at c_AssumedEmitterSpeed) times
		// the longest lifetime, plus what bursts keep alive at once; children take their parents' rates and bursts times their
		// counts. Parents come first in `order`.
		std::vector<double> peakRate(emitterCount, 0.0);
		std::vector<double> peakBurst(emitterCount, 0.0);
		for (uint32_t index : order)
		{
			ParticleEmitterSpawn& spawn = m_Spawns[index];
			const std::vector<float>& rows = tables.GetCurveRows();
			if (!spawn.Child)
			{
				peakRate[index] = std::max(0.0f, largestWithDefault(spawn.Rate, rows))
					+ std::max(0.0f, largestWithDefault(spawn.RateOverDistance, rows)) * c_AssumedEmitterSpeed;
				for (const ParticleBurst& burst : spawn.Bursts)
				{
					const double firesPerCycle = burst.Cycles > 0 ? burst.Cycles : std::ceil(spawn.Duration / burst.Interval);
					const double cyclesAlive = spawn.Looping ? std::floor(spawn.MaxLifetime / spawn.Duration) + 1.0 : 1.0;
					const double firesAlive = std::min(firesPerCycle * cyclesAlive, std::floor(spawn.MaxLifetime / burst.Interval) + 1.0);
					peakBurst[index] += std::max(0.0f, largestWithDefault(burst.Count, rows)) * firesAlive;
				}
			}
			const double alive = peakRate[index] * spawn.MaxLifetime + peakBurst[index];
			spawn.DerivedCapacity = RoundUpToPool(alive);
			const ParticleEmitterData& emitter = m_Data.Emitters[index];
			if (emitter.Capacity > 0)
			{
				spawn.Capacity = RoundUpToPool(emitter.Capacity);
				if (spawn.Capacity < spawn.DerivedCapacity && outWarnings)
					outWarnings->push_back(fmt::format("Emitter \"{}\": its capacity {} is below the {} its spawn settings can keep alive: the oldest particles "
						"are replaced early", emitter.Name, emitter.Capacity, spawn.DerivedCapacity));
			}
			else
				spawn.Capacity = spawn.DerivedCapacity;

			// What this emitter's particles start in their children: deaths per second never exceed births per second.
			const ParticleGPU::GPUSubEmitters& entries = m_Params[index].SubEmitters;
			for (uint32_t entry = 0; entry < entries.Count; entry++)
			{
				const uint32_t target = entries.Entries[entry].Emitter;
				const double count = static_cast<double>(entries.Entries[entry].Count) * entries.Entries[entry].Probability;
				peakRate[target] += (peakRate[index] + peakBurst[index] / std::max(spawn.MaxLifetime, 0.001f)) * count;
			}
		}

		// Children last after their parents: trailing times in reverse order (children before parents).
		for (auto index = order.rbegin(); index != order.rend(); ++index)
		{
			ParticleEmitterSpawn& spawn = m_Spawns[*index];
			float longestChild = 0.0f;
			for (uint32_t child : children[*index])
				longestChild = std::max(longestChild, m_Spawns[child].TrailingSeconds);
			spawn.TrailingSeconds = spawn.MaxLifetime / std::max(spawn.Speed, 1.0e-3f) + longestChild;
		}

		m_TotalCapacity = 0;
		m_MaxLifetime = 0.0f;
		for (const ParticleEmitterSpawn& spawn : m_Spawns)
		{
			if (!spawn.Enabled)
				continue;
			m_TotalCapacity += spawn.Capacity;
			m_MaxLifetime = std::max(m_MaxLifetime, spawn.TrailingSeconds);
		}
		m_CurveRows = tables.GetCurveRows();
		m_GradientRows = tables.GetGradientRows();
		return true;
	}

	std::optional<uint32_t> ParticleSystemAsset::FindParameter(std::string_view name) const
	{
		for (size_t index = 0; index < m_Data.Parameters.size(); index++)
		{
			if (m_Data.Parameters[index].Name == name)
				return static_cast<uint32_t>(index);
		}
		return std::nullopt;
	}

	std::optional<uint32_t> ParticleSystemAsset::FindEmitter(std::string_view name) const
	{
		for (size_t index = 0; index < m_Data.Emitters.size(); index++)
		{
			if (m_Data.Emitters[index].Name == name)
				return static_cast<uint32_t>(index);
		}
		return std::nullopt;
	}

	AssetMemoryUsage ParticleSystemAsset::GetMemoryUsage() const
	{
		uint64_t bytes = sizeof(ParticleSystemAsset) + m_Params.capacity() * sizeof(ParticleGPU::GPUEmitterParams)
			+ m_Spawns.capacity() * sizeof(ParticleEmitterSpawn) + m_Lights.capacity() * sizeof(ParticleEmitterLight)
			+ m_CurveRows.capacity() * sizeof(float) + m_GradientRows.capacity() * sizeof(glm::vec4)
			+ m_Data.Emitters.capacity() * sizeof(ParticleEmitterData) + m_Data.Parameters.capacity() * sizeof(ParticleParameter);
		for (const ParticleEmitterData& emitter : m_Data.Emitters)
		{
			bytes += emitter.Name.capacity() + emitter.Modules.capacity() * sizeof(ParticleModuleData)
				+ (emitter.Simulation.Fields.capacity() + emitter.Renderer.Fields.capacity()) * sizeof(ParticleFieldValue);
			for (const ParticleModuleData& module : emitter.Modules)
				bytes += module.Fields.capacity() * sizeof(ParticleFieldValue);
		}
		for (const ParticleEmitterSpawn& spawn : m_Spawns)
			bytes += spawn.Bursts.capacity() * sizeof(ParticleBurst);
		return AssetMemoryUsage { bytes };
	}

}
