// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_ValueTypes.h
#include "stpch.h"
#include "Strata/Animation/Graph/AnimationGraphTypes.h"

namespace Strata
{

	const char* GraphValueTypeToString(GraphValueType type)
	{
		switch (type)
		{
			case GraphValueType::Unknown:  return "Unknown";
			case GraphValueType::Bool:     return "Bool";
			case GraphValueType::ID:       return "ID";
			case GraphValueType::Float:    return "Float";
			case GraphValueType::Vector:   return "Vector";
			case GraphValueType::Target:   return "Target";
			case GraphValueType::BoneMask: return "BoneMask";
			case GraphValueType::Layer:    return "Layer";
			case GraphValueType::Pose:     return "Pose";
		}
		return "Unknown";
	}

	std::optional<GraphValueType> GraphValueTypeFromString(std::string_view text)
	{
		for (GraphValueType type : { GraphValueType::Bool, GraphValueType::ID, GraphValueType::Float, GraphValueType::Vector, GraphValueType::Target, GraphValueType::BoneMask,
			GraphValueType::Layer, GraphValueType::Pose })
		{
			if (text == GraphValueTypeToString(type))
				return type;
		}
		return std::nullopt;
	}

	const char* GraphParameterTypeToString(GraphParameterType type)
	{
		switch (type)
		{
			case GraphParameterType::Float:   return "Float";
			case GraphParameterType::Bool:    return "Bool";
			case GraphParameterType::Trigger: return "Trigger";
			case GraphParameterType::ID:      return "ID";
			case GraphParameterType::Vector:  return "Vector";
			case GraphParameterType::Target:  return "Target";
		}
		return "Float";
	}

	std::optional<GraphParameterType> GraphParameterTypeFromString(std::string_view text)
	{
		for (GraphParameterType type : { GraphParameterType::Float, GraphParameterType::Bool, GraphParameterType::Trigger, GraphParameterType::ID, GraphParameterType::Vector,
			GraphParameterType::Target })
		{
			if (text == GraphParameterTypeToString(type))
				return type;
		}
		return std::nullopt;
	}

	GraphValueType GetGraphParameterValueType(GraphParameterType type)
	{
		switch (type)
		{
			case GraphParameterType::Float:   return GraphValueType::Float;
			case GraphParameterType::Bool:
			case GraphParameterType::Trigger: return GraphValueType::Bool;
			case GraphParameterType::ID:      return GraphValueType::ID;
			case GraphParameterType::Vector:  return GraphValueType::Vector;
			case GraphParameterType::Target:  return GraphValueType::Target;
		}
		return GraphValueType::Unknown;
	}

}
