// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_ValueTypes.h
#pragma once

#include "Strata/Animation/AnimationTypes.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

namespace Strata
{

	// A node's index in its compiled definition (Esoterica's limit of 32k nodes per graph).
	using GraphNodeIndex = int16_t;
	constexpr GraphNodeIndex c_NoGraphNode = -1;

	// The type of a graph node's output and of the pins links connect: what a value node computes, or a pose.
	enum class GraphValueType : uint8_t
	{
		Unknown = 0,
		Bool,
		ID,       // AnimationID (a hashed name)
		Float,
		Vector,   // glm::vec3
		Target,   // AnimationTarget
		BoneMask, // const BoneMaskTaskList* (the bone mask nodes' command list)
		Layer,    // A layer of a layer blend node (LayerNode: a pose and how it is laid over the base)
		Pose
	};

	const char* GraphValueTypeToString(GraphValueType type);
	std::optional<GraphValueType> GraphValueTypeFromString(std::string_view text);

	// The types of a graph's parameters (the values games set: IAnimatorControl, scripts). A trigger is a bool that the
	// transition reading it consumes (resets) when it fires.
	enum class GraphParameterType : uint8_t
	{
		Float = 0,
		Bool,
		Trigger,
		ID,
		Vector,
		Target
	};

	const char* GraphParameterTypeToString(GraphParameterType type);
	std::optional<GraphParameterType> GraphParameterTypeFromString(std::string_view text);
	// The value type parameter nodes of the type output (Trigger: Bool).
	GraphValueType GetGraphParameterValueType(GraphParameterType type);
	// A bit per parameter type, for property descriptors that name parameters of some types only.
	constexpr uint32_t GraphParameterTypeBit(GraphParameterType type) { return 1u << static_cast<uint32_t>(type); }
	constexpr uint32_t c_AnyGraphParameterType = 0x3F;

	// A rigid transform without scale: root motion deltas and world transforms of the graph.
	struct AnimationTransform
	{
		glm::vec3 Translation = glm::vec3(0.0f);
		glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

		glm::vec3 TransformPoint(const glm::vec3& point) const { return Translation + Rotation * point; }
		glm::vec3 TransformDirection(const glm::vec3& direction) const { return Rotation * direction; }
		// The transform that undoes this one (world to character space for a world transform).
		AnimationTransform GetInverse() const
		{
			const glm::quat inverse = glm::conjugate(Rotation);
			return AnimationTransform { inverse * -Translation, inverse };
		}
		// This transform applied after `inner` (a child's transform relative to this one, made absolute).
		AnimationTransform Compose(const AnimationTransform& inner) const { return AnimationTransform { TransformPoint(inner.Translation), Rotation * inner.Rotation }; }

		bool operator==(const AnimationTransform&) const = default;
	};

	// How a layer is laid over the pose below it (Esoterica's PoseBlendMode for layers).
	enum class LayerBlendMode : uint8_t
	{
		Overlay = 0, // Blends towards the layer by its weight and mask, in parent space
		Additive,    // Adds the layer (an additive pose) scaled by its weight and mask
		ModelSpace   // Blends towards the layer in model space (keeps world orientations of masked chains)
	};

	// Where IK and warps aim: a transform (in world or character space, as the node reading it says) or a joint of the
	// animator's skeleton, optionally offset from it.
	struct AnimationTarget
	{
		enum class Kind : uint8_t
		{
			Unset = 0,
			Transform,
			Joint
		};

		Kind TargetKind = Kind::Unset;
		AnimationTransform Transform;              // Kind Transform: the target; Kind Joint: the offset from the joint
		AnimationID Joint = c_NoAnimationID;       // Kind Joint: the joint's name
		bool UseJointOffset = false;               // Kind Joint: whether Transform offsets the joint
		bool IsOffsetRelativeToJoint = true;       // Kind Joint: the offset in the joint's space (else character space)

		bool IsSet() const { return TargetKind != Kind::Unset; }
		bool operator==(const AnimationTarget&) const = default;
	};

	// The runtime form of a bone mask value (built by the bone mask nodes).
	struct BoneMaskTaskList;

}
