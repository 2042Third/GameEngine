#include "stpch.h"
#include "Strata/Physics/PhysicsWorld.h"

#include "Strata/Math/Math.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Physics/PhysicsWorldData.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <box3d/box3d.h>
#include <box3d/math_functions.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

// The physics joints of a PhysicsWorld (see Physics/PhysicsJointComponents.h, IJointControl and DeveloperGuide "Joints"):
// records per joint entity, made and refreshed in joint entity order after the bodies of a round of changes, re-created when
// one of their bodies is rebuilt, broken after the box3d step that went past their thresholds; and grabs.
namespace Strata
{

	using namespace PhysicsInternal;

	namespace
	{

		// box3d's limits of revolute and twist angles (0.99 pi), in degrees.
		constexpr float c_MaxJointAngle = 178.0f;
		// box3d's limit of a spherical joint's cone: a quarter turn (b3SphericalJoint_SetConeLimit asserts beyond it).
		constexpr float c_MaxConeAngle = 90.0f;
		// Grabs drag a body the way box3d's samples do with the mouse: a spring of 7.5 Hz, critically damped, of at most a
		// hundred times the body's weight.
		constexpr float c_GrabHertz = 7.5f;
		constexpr float c_GrabDampingRatio = 1.0f;
		constexpr float c_GrabWeights = 100.0f;
		constexpr float c_StandardGravity = 9.81f;
		// A driven hinge or slider counts as held (PhysicsJointDrive::HeldBy) at least this far from its drive's target
		// (degrees, meters) and at most this fast (per second, and at most c_HeldMotorShare of its motor's speed): what a spring
		// settling by itself or a drive under way, however slow, is not.
		constexpr float c_HeldAngle = 1.0f;
		constexpr float c_HeldDistance = 0.01f;
		constexpr float c_HeldMotorShare = 0.5f;
		// What presses against a drive names what holds it from this part of all that acts against it; below, friction does.
		constexpr float c_HeldPressShare = 0.01f;

		//////////////////////////////////////////////////////////////////////////
		// Descriptions
		//////////////////////////////////////////////////////////////////////////

		float Finite(float value, float fallback)
		{
			return std::isfinite(value) ? value : fallback;
		}

		float NonNegative(float value, float fallback)
		{
			return std::isfinite(value) ? std::max(value, 0.0f) : fallback;
		}

		glm::vec3 FiniteVector(const glm::vec3& value)
		{
			return IsFinite(value) ? value : glm::vec3(0.0f);
		}

		// Clamps a pair of limits into [minimum, maximum] and puts them in order (reversed ones are swapped and flagged).
		void DescribeRange(float lower, float upper, float minimum, float maximum, float& outLower, float& outUpper, bool& reversed)
		{
			outLower = std::clamp(Finite(lower, 0.0f), minimum, maximum);
			outUpper = std::clamp(Finite(upper, 0.0f), minimum, maximum);
			if (outLower > outUpper)
			{
				std::swap(outLower, outUpper);
				reversed = true;
			}
		}

		void DescribeAngles(float lower, float upper, float& outLower, float& outUpper, bool& reversed)
		{
			DescribeRange(lower, upper, -c_MaxJointAngle, c_MaxJointAngle, outLower, outUpper, reversed);
			outLower = glm::radians(outLower);
			outUpper = glm::radians(outUpper);
		}

		template<typename T>
		JointDescription DescribeCommon(const T& component, PhysicsJointType type)
		{
			JointDescription description;
			description.Type = type;
			description.BodyA = component.BodyA;
			description.BodyB = component.BodyB;
			description.CollideConnected = component.CollideConnected;
			description.Enabled = component.Enabled;
			description.ForceThreshold = component.Breakable ? NonNegative(component.BreakForce, FLT_MAX) : FLT_MAX;
			description.TorqueThreshold = component.Breakable ? NonNegative(component.BreakTorque, FLT_MAX) : FLT_MAX;
			return description;
		}

		JointDescription Describe(const FixedJointComponent& joint)
		{
			JointDescription description = DescribeCommon(joint, PhysicsJointType::Fixed);
			description.LinearHertz = NonNegative(joint.LinearStiffness, 0.0f);
			description.AngularHertz = NonNegative(joint.AngularStiffness, 0.0f);
			description.LinearDamping = NonNegative(joint.LinearDamping, 1.0f);
			description.AngularDamping = NonNegative(joint.AngularDamping, 1.0f);
			return description;
		}

		JointDescription Describe(const HingeJointComponent& joint)
		{
			JointDescription description = DescribeCommon(joint, PhysicsJointType::Hinge);
			description.EnableLimit = joint.UseLimits;
			DescribeAngles(joint.LowerAngle, joint.UpperAngle, description.Lower, description.Upper, description.ReversedLimits);
			description.EnableSpring = joint.UseSpring;
			description.Hertz = NonNegative(joint.SpringStiffness, 1.0f);
			description.Damping = NonNegative(joint.SpringDamping, 0.5f);
			description.Target = glm::radians(std::clamp(Finite(joint.TargetAngle, 0.0f), -c_MaxJointAngle, c_MaxJointAngle));
			// Friction is a motor at speed 0 whose torque is the friction (box3d's ragdolls do the same).
			const float friction = NonNegative(joint.Friction, 0.0f);
			description.EnableMotor = joint.UseMotor || friction > 0.0f;
			description.MotorSpeed = joint.UseMotor ? glm::radians(Finite(joint.MotorSpeed, 0.0f)) : 0.0f;
			description.MaxMotorForce = joint.UseMotor ? NonNegative(joint.MaxMotorTorque, 0.0f) : friction;
			return description;
		}

		JointDescription Describe(const SliderJointComponent& joint)
		{
			JointDescription description = DescribeCommon(joint, PhysicsJointType::Slider);
			description.EnableLimit = joint.UseLimits;
			DescribeRange(joint.Lower, joint.Upper, -1.0e5f, 1.0e5f, description.Lower, description.Upper, description.ReversedLimits);
			description.EnableSpring = joint.UseSpring;
			description.Hertz = NonNegative(joint.SpringStiffness, 1.0f);
			description.Damping = NonNegative(joint.SpringDamping, 0.5f);
			description.Target = std::clamp(Finite(joint.TargetPosition, 0.0f), -1.0e5f, 1.0e5f);
			const float friction = NonNegative(joint.Friction, 0.0f);
			description.EnableMotor = joint.UseMotor || friction > 0.0f;
			description.MotorSpeed = joint.UseMotor ? Finite(joint.MotorSpeed, 0.0f) : 0.0f;
			description.MaxMotorForce = joint.UseMotor ? NonNegative(joint.MaxMotorForce, 0.0f) : friction;
			return description;
		}

		JointDescription Describe(const BallJointComponent& joint)
		{
			JointDescription description = DescribeCommon(joint, PhysicsJointType::Ball);
			description.EnableCone = joint.UseConeLimit;
			// Held within box3d's quarter turn whether the limit is on or not: the cone is set either way.
			const float cone = std::max(Finite(joint.ConeAngle, 45.0f), 0.0f);
			description.ConeTooWide = joint.UseConeLimit && cone > c_MaxConeAngle;
			description.Cone = std::min(glm::radians(std::min(cone, c_MaxConeAngle)), 0.5f * B3_PI);
			description.EnableTwist = joint.UseTwistLimit;
			DescribeAngles(joint.LowerTwist, joint.UpperTwist, description.LowerTwist, description.UpperTwist, description.ReversedLimits);
			description.EnableSpring = joint.UseSpring;
			description.Hertz = NonNegative(joint.SpringStiffness, 1.0f);
			description.Damping = NonNegative(joint.SpringDamping, 0.5f);
			const float friction = NonNegative(joint.Friction, 0.0f);
			description.EnableMotor = friction > 0.0f;
			description.MaxMotorForce = friction;
			return description;
		}

		JointDescription Describe(const DistanceJointComponent& joint)
		{
			JointDescription description = DescribeCommon(joint, PhysicsJointType::Distance);
			description.Mode = joint.Mode == DistanceJointMode::Rope || joint.Mode == DistanceJointMode::Spring ? joint.Mode : DistanceJointMode::Rod;
			description.Length = std::clamp(Finite(joint.Length, 0.0f), 0.0f, 1.0e5f);
			description.AnchorB = FiniteVector(joint.AnchorB);
			description.Hertz = NonNegative(joint.SpringStiffness, 2.0f);
			description.Damping = NonNegative(joint.SpringDamping, 0.5f);
			description.EnableLimit = joint.UseLimits;
			DescribeRange(joint.MinLength, joint.MaxLength, 0.0f, 1.0e5f, description.Lower, description.Upper, description.ReversedLimits);
			return description;
		}

		JointDescription Describe(const WheelJointComponent& joint)
		{
			JointDescription description = DescribeCommon(joint, PhysicsJointType::Wheel);
			description.EnableSpring = joint.UseSuspension;
			description.Hertz = NonNegative(joint.SuspensionStiffness, 4.0f);
			description.Damping = NonNegative(joint.SuspensionDamping, 0.7f);
			description.EnableLimit = joint.UseSuspensionLimits;
			DescribeRange(joint.Lower, joint.Upper, -1.0e5f, 1.0e5f, description.Lower, description.Upper, description.ReversedLimits);
			description.EnableMotor = joint.UseMotor;
			description.MotorSpeed = glm::radians(Finite(joint.MotorSpeed, 0.0f));
			description.MaxMotorForce = NonNegative(joint.MaxMotorTorque, 0.0f);
			description.EnableSteering = joint.UseSteering;
			description.SteeringAngle = glm::radians(std::clamp(Finite(joint.SteeringAngle, 0.0f), -c_MaxJointAngle, c_MaxJointAngle));
			description.SteeringHertz = NonNegative(joint.SteeringStiffness, 10.0f);
			description.SteeringDamping = NonNegative(joint.SteeringDamping, 0.7f);
			description.MaxSteeringTorque = NonNegative(joint.MaxSteeringTorque, 0.0f);
			description.EnableSteeringLimit = joint.UseSteeringLimits;
			DescribeAngles(joint.LowerSteering, joint.UpperSteering, description.LowerSteering, description.UpperSteering, description.ReversedLimits);
			return description;
		}

		JointDescription Describe(const MotorJointComponent& joint)
		{
			JointDescription description = DescribeCommon(joint, PhysicsJointType::Motor);
			description.LinearHertz = NonNegative(joint.LinearStiffness, 0.0f);
			description.AngularHertz = NonNegative(joint.AngularStiffness, 0.0f);
			description.LinearDamping = NonNegative(joint.LinearDamping, 1.0f);
			description.AngularDamping = NonNegative(joint.AngularDamping, 1.0f);
			description.MaxForce = NonNegative(joint.MaxForce, 0.0f);
			description.MaxTorque = NonNegative(joint.MaxTorque, 0.0f);
			description.LinearVelocity = FiniteVector(joint.LinearVelocity);
			description.AngularVelocity = glm::radians(FiniteVector(joint.AngularVelocity));
			description.MaxVelocityForce = NonNegative(joint.MaxVelocityForce, 0.0f);
			description.MaxVelocityTorque = NonNegative(joint.MaxVelocityTorque, 0.0f);
			return description;
		}

		// The description of an entity's joint component (the first in type order when it has several: `outCount` says how many).
		bool DescribeJoint(const entt::registry& registry, entt::entity handle, JointDescription& outDescription, uint32_t& outCount)
		{
			outCount = 0;
			const auto take = [&]<typename T>(const T* component)
			{
				if (!component)
					return;
				if (outCount++ == 0)
					outDescription = Describe(*component);
			};
			take(registry.try_get<FixedJointComponent>(handle));
			take(registry.try_get<HingeJointComponent>(handle));
			take(registry.try_get<SliderJointComponent>(handle));
			take(registry.try_get<BallJointComponent>(handle));
			take(registry.try_get<DistanceJointComponent>(handle));
			take(registry.try_get<WheelJointComponent>(handle));
			take(registry.try_get<MotorJointComponent>(handle));
			return outCount > 0;
		}

		//////////////////////////////////////////////////////////////////////////
		// Frames
		//////////////////////////////////////////////////////////////////////////

		// The rotation from a joint entity's axes (its main axis is local Y) to box3d's joint frame: a revolute joint turns and a
		// spherical joint's cone and twist are centered on frame z, a prismatic joint slides along frame x, and a wheel joint
		// spins about frame z with its suspension along frame x (the axle is the entity's X).
		glm::quat GetJointAxes(PhysicsJointType type)
		{
			switch (type)
			{
				case PhysicsJointType::Hinge:
				case PhysicsJointType::Ball:
					return glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
				case PhysicsJointType::Slider:
					return glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));
				case PhysicsJointType::Wheel:
					return glm::normalize(glm::quat_cast(glm::mat3(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(1.0f, 0.0f, 0.0f))));
				case PhysicsJointType::Fixed:
				case PhysicsJointType::Distance:
				case PhysicsJointType::Motor:
					break;
			}
			return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		}

		// An entity's world position and rotation (scale left out: bodies have none).
		bool GetPose(const Scene& scene, Entity entity, glm::vec3& outPosition, glm::quat& outRotation)
		{
			glm::vec3 scale;
			return Math::DecomposeTransform(scene.GetWorldTransform(entity), outPosition, outRotation, scale) && IsFinite(outPosition) && IsFinite(outRotation);
		}

		b3Transform ToLocalFrame(const glm::vec3& bodyPosition, const glm::quat& bodyRotation, const glm::vec3& position, const glm::quat& rotation)
		{
			const glm::quat inverse = glm::conjugate(bodyRotation);
			return ToB3Transform(inverse * (position - bodyPosition), glm::normalize(inverse * rotation));
		}

		// The joint's frames in its bodies' spaces from the joint entity's pose now (a distance joint's frame B is AnchorB in
		// body B, and its placed length the anchors' distance). False for a degenerate transform.
		bool ComputeFrames(const Scene& scene, Entity joint, Entity ownerA, Entity ownerB, const JointDescription& description, JointRecord& record)
		{
			glm::vec3 jointPosition;
			glm::quat jointRotation;
			if (!GetPose(scene, joint, jointPosition, jointRotation))
				return false;
			glm::vec3 positionA(0.0f);
			glm::quat rotationA(1.0f, 0.0f, 0.0f, 0.0f);
			glm::vec3 positionB;
			glm::quat rotationB;
			if ((ownerA && !GetPose(scene, ownerA, positionA, rotationA)) || !GetPose(scene, ownerB, positionB, rotationB))
				return false;

			const glm::quat frameRotation = glm::normalize(jointRotation * GetJointAxes(description.Type));
			record.LocalFrameA = ToLocalFrame(positionA, rotationA, jointPosition, frameRotation);
			if (description.Type == PhysicsJointType::Distance)
			{
				record.LocalFrameB = ToB3Transform(description.AnchorB, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
				record.PlacedLength = glm::distance(jointPosition, positionB + rotationB * description.AnchorB);
			}
			else
			{
				record.LocalFrameB = ToLocalFrame(positionB, rotationB, jointPosition, frameRotation);
				record.PlacedLength = 0.0f;
			}
			return true;
		}

		//////////////////////////////////////////////////////////////////////////
		// Slots and box3d joints
		//////////////////////////////////////////////////////////////////////////

		void RegisterJointSlot(JointWorldData& joints, b3JointId joint, entt::entity owner, PhysicsGrabID grab)
		{
			const size_t index = static_cast<size_t>(joint.index1 - 1);
			if (index >= joints.Slots.size())
				joints.Slots.resize(std::max(index + 1, joints.Slots.size() * 2));
			joints.Slots[index] = JointSlot { joint.generation, true, owner, grab };
		}

		void UnregisterJointSlot(JointWorldData& joints, b3JointId joint)
		{
			const size_t index = static_cast<size_t>(joint.index1 - 1);
			if (index < joints.Slots.size() && joints.Slots[index].Used && joints.Slots[index].Generation == joint.generation)
				joints.Slots[index] = JointSlot();
		}

		const JointSlot* ResolveJointSlot(const JointWorldData& joints, b3JointId joint)
		{
			const int64_t index = static_cast<int64_t>(joint.index1) - 1;
			if (index < 0 || static_cast<size_t>(index) >= joints.Slots.size())
				return nullptr;
			const JointSlot& slot = joints.Slots[static_cast<size_t>(index)];
			return slot.Used && slot.Generation == joint.generation ? &slot : nullptr;
		}

		// The static body without shapes that joints to the world hang from (made when the first one needs it).
		b3BodyId GetWorldAnchor(PhysicsWorldData& data)
		{
			JointWorldData& joints = data.Joints;
			if (B3_IS_NULL(joints.WorldAnchor))
			{
				b3BodyDef definition = b3DefaultBodyDef();
				definition.type = b3_staticBody;
				joints.WorldAnchor = b3CreateBody(data.World, &definition);
			}
			return joints.WorldAnchor;
		}

		// Destroys a record's box3d joint (waking its bodies), if it has one.
		void DestroyJointObject(PhysicsWorldData& data, JointRecord& record)
		{
			if (B3_IS_NULL(record.JointID))
				return;
			UnregisterJointSlot(data.Joints, record.JointID);
			if (b3Joint_IsValid(record.JointID))
				b3DestroyJoint(record.JointID, true);
			if (record.AllowsFastRotation && b3Body_IsValid(record.BodyB))
				b3Body_AllowFastRotation(record.BodyB, false);
			record.AllowsFastRotation = false;
			record.JointID = b3_nullJointId;
		}

		// Sets what a box3d joint may change in place to the description: everything when it is made (`previous` null), else
		// only what differs from `previous` (what it was made or last edited with). Some of box3d's setters drop the joint's
		// warm-starting impulses whatever the value (a distance joint's length and range), so setting unchanged fields would
		// leave a rope or rod springy under a script that edits it every frame.
		void ApplyDrive(b3JointId joint, const JointDescription& description, const JointDescription* previous, float placedLength)
		{
			const auto changed = [&](auto member) { return !previous || !(previous->*member == description.*member); };
			const auto changedAny = [&](auto... members) { return (changed(members) || ...); };
			using D = JointDescription;
			if (changed(&D::ForceThreshold))
				b3Joint_SetForceThreshold(joint, description.ForceThreshold);
			if (changed(&D::TorqueThreshold))
				b3Joint_SetTorqueThreshold(joint, description.TorqueThreshold);
			switch (description.Type)
			{
				case PhysicsJointType::Fixed:
				{
					if (changed(&D::LinearHertz))
						b3WeldJoint_SetLinearHertz(joint, description.LinearHertz);
					if (changed(&D::AngularHertz))
						b3WeldJoint_SetAngularHertz(joint, description.AngularHertz);
					if (changed(&D::LinearDamping))
						b3WeldJoint_SetLinearDampingRatio(joint, description.LinearDamping);
					if (changed(&D::AngularDamping))
						b3WeldJoint_SetAngularDampingRatio(joint, description.AngularDamping);
					break;
				}
				case PhysicsJointType::Hinge:
				{
					if (changedAny(&D::Lower, &D::Upper))
						b3RevoluteJoint_SetLimits(joint, description.Lower, description.Upper);
					if (changed(&D::EnableLimit))
						b3RevoluteJoint_EnableLimit(joint, description.EnableLimit);
					if (changed(&D::Hertz))
						b3RevoluteJoint_SetSpringHertz(joint, description.Hertz);
					if (changed(&D::Damping))
						b3RevoluteJoint_SetSpringDampingRatio(joint, description.Damping);
					if (changed(&D::Target))
						b3RevoluteJoint_SetTargetAngle(joint, description.Target);
					if (changed(&D::EnableSpring))
						b3RevoluteJoint_EnableSpring(joint, description.EnableSpring);
					if (changed(&D::MotorSpeed))
						b3RevoluteJoint_SetMotorSpeed(joint, description.MotorSpeed);
					if (changed(&D::MaxMotorForce))
						b3RevoluteJoint_SetMaxMotorTorque(joint, description.MaxMotorForce);
					if (changed(&D::EnableMotor))
						b3RevoluteJoint_EnableMotor(joint, description.EnableMotor);
					break;
				}
				case PhysicsJointType::Slider:
				{
					if (changedAny(&D::Lower, &D::Upper))
						b3PrismaticJoint_SetLimits(joint, description.Lower, description.Upper);
					if (changed(&D::EnableLimit))
						b3PrismaticJoint_EnableLimit(joint, description.EnableLimit);
					if (changed(&D::Hertz))
						b3PrismaticJoint_SetSpringHertz(joint, description.Hertz);
					if (changed(&D::Damping))
						b3PrismaticJoint_SetSpringDampingRatio(joint, description.Damping);
					if (changed(&D::Target))
						b3PrismaticJoint_SetTargetTranslation(joint, description.Target);
					if (changed(&D::EnableSpring))
						b3PrismaticJoint_EnableSpring(joint, description.EnableSpring);
					if (changed(&D::MotorSpeed))
						b3PrismaticJoint_SetMotorSpeed(joint, description.MotorSpeed);
					if (changed(&D::MaxMotorForce))
						b3PrismaticJoint_SetMaxMotorForce(joint, description.MaxMotorForce);
					if (changed(&D::EnableMotor))
						b3PrismaticJoint_EnableMotor(joint, description.EnableMotor);
					break;
				}
				case PhysicsJointType::Ball:
				{
					if (changed(&D::Cone))
						b3SphericalJoint_SetConeLimit(joint, description.Cone);
					if (changed(&D::EnableCone))
						b3SphericalJoint_EnableConeLimit(joint, description.EnableCone);
					if (changedAny(&D::LowerTwist, &D::UpperTwist))
						b3SphericalJoint_SetTwistLimits(joint, description.LowerTwist, description.UpperTwist);
					if (changed(&D::EnableTwist))
						b3SphericalJoint_EnableTwistLimit(joint, description.EnableTwist);
					if (changed(&D::Hertz))
						b3SphericalJoint_SetSpringHertz(joint, description.Hertz);
					if (changed(&D::Damping))
						b3SphericalJoint_SetSpringDampingRatio(joint, description.Damping);
					if (changed(&D::EnableSpring))
						b3SphericalJoint_EnableSpring(joint, description.EnableSpring);
					if (!previous)
						b3SphericalJoint_SetMotorVelocity(joint, b3Vec3 { 0.0f, 0.0f, 0.0f });
					if (changed(&D::MaxMotorForce))
						b3SphericalJoint_SetMaxMotorTorque(joint, description.MaxMotorForce);
					if (changed(&D::EnableMotor))
						b3SphericalJoint_EnableMotor(joint, description.EnableMotor);
					break;
				}
				case PhysicsJointType::Distance:
				{
					// A new mode sets all of its fields; within a mode only the changed ones are set.
					const bool mode = changed(&D::Mode);
					const float length = description.Length > 0.0f ? description.Length : placedLength;
					if (changed(&D::Length))
						b3DistanceJoint_SetLength(joint, length);
					switch (description.Mode)
					{
						case DistanceJointMode::Rod:
							if (mode)
							{
								b3DistanceJoint_EnableSpring(joint, false);
								b3DistanceJoint_EnableLimit(joint, false);
							}
							break;
						case DistanceJointMode::Rope:
							// A spring without stiffness lets the anchors come closer; the limit keeps them within the length.
							if (mode)
							{
								b3DistanceJoint_EnableSpring(joint, true);
								b3DistanceJoint_SetSpringHertz(joint, 0.0f);
								b3DistanceJoint_SetSpringDampingRatio(joint, 0.0f);
								b3DistanceJoint_EnableLimit(joint, true);
							}
							if (mode || changed(&D::Length))
								b3DistanceJoint_SetLengthRange(joint, 0.0f, length);
							break;
						case DistanceJointMode::Spring:
							if (mode)
								b3DistanceJoint_EnableSpring(joint, true);
							if (mode || changed(&D::Hertz))
								b3DistanceJoint_SetSpringHertz(joint, description.Hertz);
							if (mode || changed(&D::Damping))
								b3DistanceJoint_SetSpringDampingRatio(joint, description.Damping);
							if (mode || changedAny(&D::Lower, &D::Upper))
								b3DistanceJoint_SetLengthRange(joint, description.Lower, description.Upper);
							if (mode || changed(&D::EnableLimit))
								b3DistanceJoint_EnableLimit(joint, description.EnableLimit);
							break;
					}
					break;
				}
				case PhysicsJointType::Wheel:
				{
					if (changed(&D::Hertz))
						b3WheelJoint_SetSuspensionHertz(joint, description.Hertz);
					if (changed(&D::Damping))
						b3WheelJoint_SetSuspensionDampingRatio(joint, description.Damping);
					if (changed(&D::EnableSpring))
						b3WheelJoint_EnableSuspension(joint, description.EnableSpring);
					if (changedAny(&D::Lower, &D::Upper))
						b3WheelJoint_SetSuspensionLimits(joint, description.Lower, description.Upper);
					if (changed(&D::EnableLimit))
						b3WheelJoint_EnableSuspensionLimit(joint, description.EnableLimit);
					if (changed(&D::MotorSpeed))
						b3WheelJoint_SetSpinMotorSpeed(joint, description.MotorSpeed);
					if (changed(&D::MaxMotorForce))
						b3WheelJoint_SetMaxSpinTorque(joint, description.MaxMotorForce);
					if (changed(&D::EnableMotor))
						b3WheelJoint_EnableSpinMotor(joint, description.EnableMotor);
					if (changed(&D::SteeringHertz))
						b3WheelJoint_SetSteeringHertz(joint, description.SteeringHertz);
					if (changed(&D::SteeringDamping))
						b3WheelJoint_SetSteeringDampingRatio(joint, description.SteeringDamping);
					if (changed(&D::MaxSteeringTorque))
						b3WheelJoint_SetMaxSteeringTorque(joint, description.MaxSteeringTorque);
					if (changed(&D::SteeringAngle))
						b3WheelJoint_SetTargetSteeringAngle(joint, description.SteeringAngle);
					if (changedAny(&D::LowerSteering, &D::UpperSteering))
						b3WheelJoint_SetSteeringLimits(joint, description.LowerSteering, description.UpperSteering);
					if (changed(&D::EnableSteeringLimit))
						b3WheelJoint_EnableSteeringLimit(joint, description.EnableSteeringLimit);
					if (changed(&D::EnableSteering))
						b3WheelJoint_EnableSteering(joint, description.EnableSteering);
					break;
				}
				case PhysicsJointType::Motor:
				{
					if (changed(&D::LinearHertz))
						b3MotorJoint_SetLinearHertz(joint, description.LinearHertz);
					if (changed(&D::LinearDamping))
						b3MotorJoint_SetLinearDampingRatio(joint, description.LinearDamping);
					if (changed(&D::MaxForce))
						b3MotorJoint_SetMaxSpringForce(joint, description.MaxForce);
					if (changed(&D::AngularHertz))
						b3MotorJoint_SetAngularHertz(joint, description.AngularHertz);
					if (changed(&D::AngularDamping))
						b3MotorJoint_SetAngularDampingRatio(joint, description.AngularDamping);
					if (changed(&D::MaxTorque))
						b3MotorJoint_SetMaxSpringTorque(joint, description.MaxTorque);
					if (changed(&D::LinearVelocity))
						b3MotorJoint_SetLinearVelocity(joint, ToB3(description.LinearVelocity));
					if (changed(&D::AngularVelocity))
						b3MotorJoint_SetAngularVelocity(joint, ToB3(description.AngularVelocity));
					if (changed(&D::MaxVelocityForce))
						b3MotorJoint_SetMaxVelocityForce(joint, description.MaxVelocityForce);
					if (changed(&D::MaxVelocityTorque))
						b3MotorJoint_SetMaxVelocityTorque(joint, description.MaxVelocityTorque);
					break;
				}
			}
			// A new threshold changes nothing the bodies feel: a sleeping stack stays asleep.
			bool wake = !previous;
			if (previous)
			{
				JointDescription withoutThresholds = *previous;
				withoutThresholds.ForceThreshold = description.ForceThreshold;
				withoutThresholds.TorqueThreshold = description.TorqueThreshold;
				wake = !(withoutThresholds == description);
			}
			if (wake)
				b3Joint_WakeBodies(joint);
		}

		// Whether a component edit changed at most what a script drives every frame (motor speeds and forces, targets,
		// steering, velocities, a distance joint's length): such an edit leaves a broken joint broken, any other makes it again.
		bool IsDriveEdit(const JointDescription& description, const JointDescription& applied)
		{
			JointDescription driven = applied;
			driven.EnableMotor = description.EnableMotor;
			driven.MotorSpeed = description.MotorSpeed;
			driven.MaxMotorForce = description.MaxMotorForce;
			driven.Target = description.Target;
			driven.SteeringAngle = description.SteeringAngle;
			driven.MaxSteeringTorque = description.MaxSteeringTorque;
			driven.LinearVelocity = description.LinearVelocity;
			driven.AngularVelocity = description.AngularVelocity;
			driven.MaxVelocityForce = description.MaxVelocityForce;
			driven.MaxVelocityTorque = description.MaxVelocityTorque;
			driven.Length = description.Length;
			return driven == description;
		}

		// Makes the box3d joint of a record from its bodies and frames, then sets the rest as an edit would.
		b3JointId CreateBox3DJoint(PhysicsWorldData& data, const JointRecord& record, const JointDescription& description)
		{
			const auto setBase = [&](b3JointDef& base)
			{
				base.bodyIdA = record.BodyA;
				base.bodyIdB = record.BodyB;
				base.localFrameA = record.LocalFrameA;
				base.localFrameB = record.LocalFrameB;
				base.collideConnected = description.CollideConnected;
				// The entity's UUID, for code that has only box3d's joint.
				base.userData = reinterpret_cast<void*>(static_cast<uintptr_t>(static_cast<uint64_t>(record.EntityID)));
			};

			b3JointId joint = b3_nullJointId;
			switch (description.Type)
			{
				case PhysicsJointType::Fixed:
				{
					b3WeldJointDef definition = b3DefaultWeldJointDef();
					setBase(definition.base);
					joint = b3CreateWeldJoint(data.World, &definition);
					break;
				}
				case PhysicsJointType::Hinge:
				{
					b3RevoluteJointDef definition = b3DefaultRevoluteJointDef();
					setBase(definition.base);
					joint = b3CreateRevoluteJoint(data.World, &definition);
					break;
				}
				case PhysicsJointType::Slider:
				{
					b3PrismaticJointDef definition = b3DefaultPrismaticJointDef();
					setBase(definition.base);
					joint = b3CreatePrismaticJoint(data.World, &definition);
					break;
				}
				case PhysicsJointType::Ball:
				{
					b3SphericalJointDef definition = b3DefaultSphericalJointDef();
					setBase(definition.base);
					joint = b3CreateSphericalJoint(data.World, &definition);
					break;
				}
				case PhysicsJointType::Distance:
				{
					b3DistanceJointDef definition = b3DefaultDistanceJointDef();
					setBase(definition.base);
					definition.length = std::max(description.Length > 0.0f ? description.Length : record.PlacedLength, B3_LINEAR_SLOP);
					joint = b3CreateDistanceJoint(data.World, &definition);
					break;
				}
				case PhysicsJointType::Wheel:
				{
					b3WheelJointDef definition = b3DefaultWheelJointDef();
					setBase(definition.base);
					joint = b3CreateWheelJoint(data.World, &definition);
					break;
				}
				case PhysicsJointType::Motor:
				{
					b3MotorJointDef definition = b3DefaultMotorJointDef();
					setBase(definition.base);
					joint = b3CreateMotorJoint(data.World, &definition);
					break;
				}
			}
			if (B3_IS_NON_NULL(joint))
				ApplyDrive(joint, description, nullptr, record.PlacedLength);
			return joint;
		}

		//////////////////////////////////////////////////////////////////////////
		// Records
		//////////////////////////////////////////////////////////////////////////

		// Problems are reported once per joint and kind; the kinds that keep a joint waiting are reported again after it was
		// simulated in between.
		void ReportProblem(JointRecord& record, const Entity& entity, JointProblem problem, std::string_view message)
		{
			const uint32_t bit = 1u << static_cast<uint32_t>(problem);
			if ((record.ReportedProblems & bit) != 0)
				return;
			record.ReportedProblems |= bit;
			ST_CORE_WARN("Physics: joint '{}' {}", entity.GetName(), message);
		}

		constexpr uint32_t c_StickyProblems = (1u << static_cast<uint32_t>(JointProblem::ReversedLimits)) | (1u << static_cast<uint32_t>(JointProblem::SeveralJoints))
			| (1u << static_cast<uint32_t>(JointProblem::ConeTooWide));

		// The joint waits (Pending) for its problem to be solved, or (JointProblem::None) for its bodies to be built.
		void Wait(PhysicsWorldData& data, JointRecord& record, const Entity& entity, JointProblem problem, std::string_view message)
		{
			DestroyJointObject(data, record);
			record.State = PhysicsJointState::Pending;
			if (problem != JointProblem::None)
				ReportProblem(record, entity, problem, message);
		}

		// Lists the joint under the entities whose bodies it names or uses, and nowhere else.
		void SetIndexedBodies(JointWorldData& joints, entt::entity handle, JointRecord& record, std::vector<UUID> bodies)
		{
			std::sort(bodies.begin(), bodies.end());
			bodies.erase(std::unique(bodies.begin(), bodies.end()), bodies.end());
			std::erase(bodies, UUID::Null());
			if (bodies == record.IndexedBodies)
				return;
			for (const UUID body : record.IndexedBodies)
			{
				auto it = joints.BodyJoints.find(body);
				if (it == joints.BodyJoints.end())
					continue;
				std::erase(it->second, handle);
				if (it->second.empty())
					joints.BodyJoints.erase(it);
			}
			for (const UUID body : bodies)
				joints.BodyJoints[body].push_back(handle);
			record.IndexedBodies = std::move(bodies);
		}

		void EraseJointRecord(PhysicsWorldData& data, std::map<entt::entity, JointRecord>::iterator it)
		{
			DestroyJointObject(data, it->second);
			SetIndexedBodies(data.Joints, it->first, it->second, {});
			data.Joints.Records.erase(it);
		}

		// The entity owning the body an entity reference stands for: the entity, or the rigid body its colliders belong to.
		Entity ResolveBody(const Scene& scene, UUID reference, bool& outMissing)
		{
			const Entity entity = scene.GetEntityByUUID(reference);
			outMissing = !entity.IsValid();
			return outMissing ? Entity() : FindBodyOwner(entity);
		}

		// Body B when the joint names none: the nearest body at or above the joint entity.
		Entity FindNearestBody(Entity joint)
		{
			for (Entity entity = joint; entity.IsValid(); entity = entity.GetParent())
			{
				if (const Entity owner = FindBodyOwner(entity))
					return owner;
			}
			return {};
		}

		// Brings a joint in line with its component, its entity and its bodies: makes, edits in place, re-creates or removes
		// its box3d joint (see JointDescription for what is edited in place).
		void RefreshJoint(PhysicsWorldData& data, entt::entity handle, bool edited)
		{
			Scene& scene = *data.OwnerScene;
			JointWorldData& joints = data.Joints;
			const Entity entity(handle, &scene);
			JointDescription description;
			uint32_t componentCount = 0;
			const bool hasJoint = entity.IsValid() && DescribeJoint(scene.GetRegistry(), handle, description, componentCount);
			auto it = joints.Records.find(handle);
			if (!hasJoint)
			{
				if (it != joints.Records.end())
					EraseJointRecord(data, it);
				return;
			}
			if (it == joints.Records.end())
			{
				it = joints.Records.try_emplace(handle).first;
				it->second.EntityID = entity.GetUUID();
				it->second.Type = description.Type;
			}

			JointRecord& record = it->second;
			if (componentCount > 1)
				ReportProblem(record, entity, JointProblem::SeveralJoints, "has several joint components; only the first (in the order Fixed, Hinge, Slider, Ball, "
					"Distance, Wheel, Motor) is simulated (move the others to entities of their own)");
			if (record.Type != description.Type)
			{
				DestroyJointObject(data, record);
				record.HasFrames = false;
				record.Broken = false;
				record.Type = description.Type;
			}
			// An edit beyond what scripts drive every frame repairs a broken joint as RepairJoint does, where the joint entity is
			// now; a drive edit (a car's controller steering a wheel that broke off) leaves it broken.
			if (edited && record.Broken && !IsDriveEdit(description, record.Applied))
			{
				record.Broken = false;
				record.Reanchor = true;
			}
			if (!IsSimulated(scene, entity) || !description.Enabled)
			{
				// Out of the simulation: made again (unbroken) when it comes back.
				DestroyJointObject(data, record);
				record.Broken = false;
				record.State = PhysicsJointState::Disabled;
				return;
			}
			if (record.Broken)
			{
				record.State = PhysicsJointState::Broken;
				return;
			}

			bool missingA = false;
			bool missingB = false;
			const Entity ownerA = description.BodyA.IsValid() ? ResolveBody(scene, description.BodyA, missingA) : Entity();
			const Entity ownerB = description.BodyB.IsValid() ? ResolveBody(scene, description.BodyB, missingB) : FindNearestBody(entity);
			std::vector<UUID> indexed = { description.BodyA, description.BodyB, ownerA ? ownerA.GetUUID() : UUID::Null(), ownerB ? ownerB.GetUUID() : UUID::Null() };
			// An implicit Body B is the nearest body at or above the joint entity: a body built there later (a rigid body added
			// while running) is the joint's new Body B, as it would be on a fresh start.
			if (!description.BodyB.IsValid())
			{
				for (Entity current = entity; current.IsValid(); current = current.GetParent())
					indexed.push_back(current.GetUUID());
			}
			SetIndexedBodies(joints, handle, record, std::move(indexed));
			// A body the joint was made with that is gone (a plank a script destroyed) is no authoring mistake: the joint waits
			// without a warning. A reference that never resolved is one.
			if (missingA)
			{
				const JointProblem problem = record.Applied.BodyA == description.BodyA ? JointProblem::None : JointProblem::MissingBodyA;
				return Wait(data, record, entity, problem, "names a Body A that does not exist; it is not simulated (name an entity of the scene, or clear Body A "
					"to hold the joint to the world)");
			}
			if (missingB)
			{
				const JointProblem problem = record.Applied.BodyB == description.BodyB ? JointProblem::None : JointProblem::MissingBodyB;
				return Wait(data, record, entity, problem, "names a Body B that does not exist; it is not simulated (name an entity of the scene, or clear Body B "
					"to hold the nearest body above the joint)");
			}
			if (description.BodyA.IsValid() && !ownerA)
			{
				const std::string name = scene.GetEntityByUUID(description.BodyA).GetName();
				return Wait(data, record, entity, JointProblem::BodyAWithoutBody, fmt::format("names a Body A without a rigid body or collider ('{}'); it is not "
					"simulated (add a Rigid Body or a collider to '{}')", name, name));
			}
			if (description.BodyB.IsValid() && !ownerB)
			{
				const std::string name = scene.GetEntityByUUID(description.BodyB).GetName();
				return Wait(data, record, entity, JointProblem::BodyBWithoutBody, fmt::format("names a Body B without a rigid body or collider ('{}'); it is not "
					"simulated (add a Rigid Body or a collider to '{}')", name, name));
			}
			if (!ownerB)
				return Wait(data, record, entity, JointProblem::NoBodyB, "has no Body B: neither it nor an entity above it owns a body; it is not simulated (put "
					"the joint under the body it holds, or set Body B)");
			if (ownerA == ownerB)
				return Wait(data, record, entity, JointProblem::SameBody, "connects a body to itself (Body A and Body B are the same body); it is not simulated "
					"(clear Body A to hold it to the world, or name another body)");

			const BodyRecord* recordA = ownerA ? FindRecord(data, ownerA.GetHandle()) : nullptr;
			const BodyRecord* recordB = FindRecord(data, ownerB.GetHandle());
			if ((ownerA && (!recordA || !recordA->HasBody())) || !recordB || !recordB->HasBody())
				return Wait(data, record, entity, JointProblem::None, {}); // Made once its bodies are (OnJointBodyBuilt)
			if ((!recordA || recordA->Type != RigidBodyType::Dynamic) && recordB->Type != RigidBodyType::Dynamic)
				return Wait(data, record, entity, JointProblem::NoDynamicBody, "connects no dynamic body (Body A and Body B are static or kinematic); it is not "
					"simulated (give one of them a Rigid Body of type Dynamic)");

			const b3BodyId bodyA = ownerA ? recordA->BodyID : GetWorldAnchor(data);
			const b3BodyId bodyB = recordB->BodyID;
			const UUID ownerAID = ownerA ? ownerA.GetUUID() : UUID::Null();
			const UUID ownerBID = ownerB.GetUUID();
			// A rebuilt body keeps the frames; other bodies, a move of the joint entity or a new anchor take them anew.
			const bool newFrames = !record.HasFrames || record.Reanchor || record.OwnerA != ownerAID || record.OwnerB != ownerBID
				|| (description.Type == PhysicsJointType::Distance && description.AnchorB != record.Applied.AnchorB);
			if (newFrames)
			{
				if (!ComputeFrames(scene, entity, ownerA, ownerB, description, record))
					return Wait(data, record, entity, JointProblem::DegenerateTransform, "or one of its bodies has a degenerate world transform (a scale of 0); it "
						"is simulated once the transform is valid");
				record.OwnerA = ownerAID;
				record.OwnerB = ownerBID;
				record.HasFrames = true;
				record.Reanchor = false;
			}
			if (description.ReversedLimits)
				ReportProblem(record, entity, JointProblem::ReversedLimits, "has a lower limit above its upper limit; they are swapped");
			if (description.ConeTooWide)
				ReportProblem(record, entity, JointProblem::ConeTooWide, "has a cone angle above 90 degrees; it is held at 90 (physics limits a ball's cone to a "
					"quarter turn)");
			record.ReportedProblems &= c_StickyProblems;

			const bool sameJoint = B3_IS_NON_NULL(record.JointID) && !newFrames && B3_ID_EQUALS(record.BodyA, bodyA) && B3_ID_EQUALS(record.BodyB, bodyB)
				&& description.Type == record.Applied.Type && description.CollideConnected == record.Applied.CollideConnected;
			if (sameJoint)
			{
				if (!(description == record.Applied))
				{
					ApplyDrive(record.JointID, description, &record.Applied, record.PlacedLength);
					record.Applied = description;
					joints.InPlaceEdits++;
				}
				record.State = PhysicsJointState::Active;
				return;
			}

			DestroyJointObject(data, record);
			record.BodyA = bodyA;
			record.BodyB = bodyB;
			const b3JointId joint = CreateBox3DJoint(data, record, description);
			if (B3_IS_NULL(joint))
				return Wait(data, record, entity, JointProblem::DegenerateTransform, "could not be made by the physics library; it is not simulated");
			record.JointID = joint;
			record.Applied = description;
			record.State = PhysicsJointState::Active;
			RegisterJointSlot(joints, joint, handle, 0);
			joints.Creations++;
			// A wheel's spin is not capped at a quarter turn per step (47 rad/s at 60 Hz, 59 km/h for a 0.35 m wheel).
			if (description.Type == PhysicsJointType::Wheel)
			{
				b3Body_AllowFastRotation(bodyB, true);
				record.AllowsFastRotation = true;
			}
		}

		//////////////////////////////////////////////////////////////////////////
		// Signals
		//////////////////////////////////////////////////////////////////////////

		void OnJointComponentChanged(PhysicsWorldData& data, entt::registry&, entt::entity handle)
		{
			data.Joints.Changes.Add(handle);
			data.Joints.Edits.Add(handle);
		}

		bool IsJointEntity(const entt::registry& registry, entt::entity handle)
		{
			return registry.valid(handle) && registry.any_of<FixedJointComponent, HingeJointComponent, SliderJointComponent, BallJointComponent,
				DistanceJointComponent, WheelJointComponent, MotorJointComponent>(handle);
		}

		// Only a signaled change of the joint entity's own transform moves its anchor (a body above it moving does not).
		void OnJointTransformChanged(PhysicsWorldData& data, entt::registry& registry, entt::entity handle)
		{
			JointWorldData& joints = data.Joints;
			// The storages answer in constant time for the many transform writes that are not of joints.
			if (joints.Records.empty() || !IsJointEntity(registry, handle))
				return;
			auto it = joints.Records.find(handle);
			if (it == joints.Records.end())
				return;
			// A joint on one of its own bodies keeps its frames: moving that entity moves the body, which the joint then pulls.
			JointRecord& record = it->second;
			if (record.HasFrames && (record.OwnerA == record.EntityID || record.OwnerB == record.EntityID))
				return;
			record.Reanchor = true;
			joints.Changes.Add(handle);
		}

		void OnJointScopeChanged(PhysicsWorldData& data, entt::registry&, entt::entity handle)
		{
			if (!data.Joints.Records.empty())
				data.Joints.ScopeChanges.Add(handle);
		}

		template<typename Component>
		void AddJointsOfType(PhysicsWorldData& data, const entt::registry& registry)
		{
			if (const auto* storage = registry.storage<Component>())
			{
				for (const entt::entity handle : static_cast<const entt::sparse_set&>(*storage))
					data.Joints.Changes.Add(handle);
			}
		}

		template<typename Component>
		void ConnectJointComponent(PhysicsWorldData& data, entt::registry& registry)
		{
			data.Connections.emplace_back(registry.on_construct<Component>().template connect<&OnJointComponentChanged>(data));
			data.Connections.emplace_back(registry.on_update<Component>().template connect<&OnJointComponentChanged>(data));
			data.Connections.emplace_back(registry.on_destroy<Component>().template connect<&OnJointComponentChanged>(data));
		}

		//////////////////////////////////////////////////////////////////////////
		// Grabs
		//////////////////////////////////////////////////////////////////////////

		void EndGrab(PhysicsWorldData& data, std::map<PhysicsGrabID, GrabRecord>::iterator it)
		{
			GrabRecord& grab = it->second;
			if (B3_IS_NON_NULL(grab.Joint))
			{
				UnregisterJointSlot(data.Joints, grab.Joint);
				if (b3Joint_IsValid(grab.Joint))
					b3DestroyJoint(grab.Joint, true);
			}
			if (b3Body_IsValid(grab.Holder))
				b3DestroyBody(grab.Holder);
			data.Joints.Grabs.erase(it);
		}

		// The motor joint of a grab from its holder to the grabbed point of `body`, sized by the body's mass now.
		b3JointId MakeGrabJoint(PhysicsWorldData& data, const GrabRecord& grab, b3BodyId body)
		{
			const b3MassData mass = b3Body_GetMassData(body);
			const float gravity = glm::length(ToGlm(b3World_GetGravity(data.World)));
			// Without gravity the cap still scales with the body: its weight at standard gravity.
			const float weight = mass.mass * (gravity > 0.0f ? gravity : c_StandardGravity);
			b3MotorJointDef definition = b3DefaultMotorJointDef();
			definition.base.bodyIdA = grab.Holder;
			definition.base.bodyIdB = body;
			definition.base.localFrameB.p = grab.LocalPoint;
			definition.linearHertz = c_GrabHertz;
			definition.linearDampingRatio = c_GrabDampingRatio;
			definition.maxSpringForce = grab.MaxForce > 0.0f ? grab.MaxForce : c_GrabWeights * weight;
			// Angular friction, as box3d's samples drag: the body's radius of gyration times half its weight.
			float lever = 0.0f;
			if (mass.mass > 0.0f)
			{
				const float trace = mass.inertia.cx.x + mass.inertia.cy.y + mass.inertia.cz.z;
				lever = std::sqrt(std::max(trace, 0.0f) / (3.0f * mass.mass));
				definition.maxVelocityTorque = 0.5f * lever * weight;
			}
			if (grab.HoldRotation)
			{
				definition.angularHertz = c_GrabHertz;
				definition.angularDampingRatio = c_GrabDampingRatio;
				definition.maxSpringTorque = definition.maxSpringForce * std::max(lever, 0.1f);
			}
			const b3JointId joint = b3CreateMotorJoint(data.World, &definition);
			b3Body_SetAwake(body, true);
			return joint;
		}

		// After a round of changes: grabs whose body was rebuilt hold the new body by the same point; those whose body is gone
		// (destroyed, out of the simulation, no longer dynamic) end.
		void ReattachGrabs(PhysicsWorldData& data)
		{
			JointWorldData& joints = data.Joints;
			joints.HasDetachedGrabs = false;
			for (auto it = joints.Grabs.begin(); it != joints.Grabs.end();)
			{
				GrabRecord& grab = it->second;
				if (!grab.Detached)
				{
					++it;
					continue;
				}
				const Entity owner = data.OwnerScene->GetEntityByUUID(grab.EntityID);
				const BodyRecord* record = owner ? FindRecord(data, owner.GetHandle()) : nullptr;
				if (!record || !record->HasBody() || !record->InSimulation || record->Type != RigidBodyType::Dynamic)
				{
					const auto next = std::next(it);
					EndGrab(data, it);
					it = next;
					continue;
				}
				grab.Target = record->BodyID;
				grab.Joint = MakeGrabJoint(data, grab, grab.Target);
				grab.Detached = false;
				RegisterJointSlot(joints, grab.Joint, entt::null, it->first);
				++it;
			}
		}

		// A joint's readings in Strata's units (see PhysicsJointReading).
		void ReadJoint(const JointRecord& record, PhysicsJointReading& reading)
		{
			const b3JointId joint = record.JointID;
			reading.Force = ToGlm(b3Joint_GetConstraintForce(joint));
			reading.Torque = ToGlm(b3Joint_GetConstraintTorque(joint));
			// The relative angular velocity about an axis of frame A or B, in degrees per second.
			const auto angularSpeed = [&](b3BodyId axisBody, const b3Transform& frame)
			{
				const glm::vec3 axis = ToGlm(b3Body_GetRotation(axisBody)) * (ToGlm(frame.q) * glm::vec3(0.0f, 0.0f, 1.0f));
				const glm::vec3 relative = ToGlm(b3Body_GetAngularVelocity(record.BodyB)) - ToGlm(b3Body_GetAngularVelocity(record.BodyA));
				return glm::degrees(glm::dot(relative, axis));
			};
			switch (record.Type)
			{
				case PhysicsJointType::Hinge:
					reading.Value = glm::degrees(b3RevoluteJoint_GetAngle(joint));
					reading.Speed = angularSpeed(record.BodyA, record.LocalFrameA);
					break;
				case PhysicsJointType::Slider:
					reading.Value = b3PrismaticJoint_GetTranslation(joint);
					reading.Speed = b3PrismaticJoint_GetSpeed(joint);
					break;
				case PhysicsJointType::Ball:
					reading.Value = glm::degrees(b3SphericalJoint_GetTwistAngle(joint));
					reading.Speed = angularSpeed(record.BodyB, record.LocalFrameB);
					break;
				case PhysicsJointType::Distance:
				{
					reading.Value = b3DistanceJoint_GetCurrentLength(joint);
					const b3Pos anchorA = b3Body_GetWorldPoint(record.BodyA, record.LocalFrameA.p);
					const b3Pos anchorB = b3Body_GetWorldPoint(record.BodyB, record.LocalFrameB.p);
					const glm::vec3 direction = ToGlm(anchorB) - ToGlm(anchorA);
					const float length = glm::length(direction);
					if (length > 1.0e-6f)
					{
						const glm::vec3 relative = ToGlm(b3Body_GetWorldPointVelocity(record.BodyB, anchorB)) - ToGlm(b3Body_GetWorldPointVelocity(record.BodyA, anchorA));
						reading.Speed = glm::dot(relative, direction / length);
					}
					break;
				}
				case PhysicsJointType::Wheel:
					reading.Value = glm::degrees(b3WheelJoint_GetSteeringAngle(joint));
					reading.Speed = glm::degrees(b3WheelJoint_GetSpinSpeed(joint));
					break;
				case PhysicsJointType::Fixed:
				case PhysicsJointType::Motor:
					break;
			}
		}

		// Where the drive takes a hinge's or slider's coordinate, in box3d's units (see PhysicsJointDrive::Target).
		std::optional<float> FindDriveTarget(const JointDescription& description)
		{
			if (description.EnableSpring && description.Hertz > 0.0f)
				return description.EnableLimit ? std::clamp(description.Target, description.Lower, description.Upper) : description.Target;
			if (description.EnableMotor && description.MotorSpeed != 0.0f && description.EnableLimit)
				return description.MotorSpeed > 0.0f ? description.Upper : description.Lower;
			return std::nullopt;
		}

		// What an entity's contacts do along a hinge's or slider's coordinate, as torque about the axis or force along it, in the
		// impulses of the last sub-step: the units compare only with each other.
		struct ContactEffort
		{
			UUID Entity;
			float Press = 0.0f; // By pressing against the body (a wall a door stands against)
			float Drag = 0.0f;  // By friction (a floor the door's edge drags on)
		};

		// Adds up what acts on `body` along the coordinate by the entity it touches. `side` is 1 for body B, whose motion the
		// coordinate measures, and -1 for body A. Nothing for a static or kinematic body: contacts do not move it, so what presses
		// on it (a crate on the building a lift hangs from) does nothing to the joint.
		void AddContactEfforts(PhysicsWorldData& data, const JointRecord& record, b3BodyId body, float side, const glm::vec3& anchor, const glm::vec3& axis,
			std::vector<ContactEffort>& efforts)
		{
			const int capacity = b3Body_GetType(body) == b3_dynamicBody ? b3Body_GetContactCapacity(body) : 0;
			if (capacity <= 0)
				return;
			std::vector<b3ContactData>& contacts = data.ContactScratch;
			contacts.resize(static_cast<size_t>(capacity));
			const int count = b3Body_GetContactData(body, contacts.data(), capacity);
			for (int index = 0; index < count; index++)
			{
				const b3ContactData& contact = contacts[static_cast<size_t>(index)];
				const b3BodyId bodyA = b3Shape_GetBody(contact.shapeIdA);
				const bool first = B3_ID_EQUALS(bodyA, body);
				const b3BodyId other = first ? b3Shape_GetBody(contact.shapeIdB) : bodyA;
				const ShapeSlot* slot = ResolveShape(data, first ? contact.shapeIdB : contact.shapeIdA);
				// The joint's other body is no obstacle: its limits say how far the two go.
				if (!slot || B3_ID_EQUALS(other, record.BodyA) || B3_ID_EQUALS(other, record.BodyB))
					continue;
				const glm::vec3 center = ToGlm(b3Body_GetWorldCenter(bodyA));
				// Along the coordinate of a force on this body at `arm` from the anchor; the contact has what shape A does to shape B.
				const float sign = first ? -side : side;
				const auto along = [&](const glm::vec3& arm, const glm::vec3& force)
				{
					return sign * glm::dot(axis, record.Type == PhysicsJointType::Hinge ? glm::cross(arm, force) : force);
				};
				float press = 0.0f;
				float drag = 0.0f;
				for (int manifoldIndex = 0; manifoldIndex < contact.manifoldCount; manifoldIndex++)
				{
					const b3Manifold& manifold = contact.manifolds[manifoldIndex];
					if (manifold.pointCount <= 0)
						continue;
					const glm::vec3 normal = ToGlm(manifold.normal);
					glm::vec3 middle(0.0f); // Where the friction acts
					for (int point = 0; point < manifold.pointCount; point++)
					{
						const glm::vec3 arm = center + ToGlm(manifold.points[point].anchorA) - anchor;
						press += along(arm, manifold.points[point].normalImpulse * normal);
						middle += arm / static_cast<float>(manifold.pointCount);
					}
					drag += along(middle, ToGlm(manifold.frictionImpulse));
					if (record.Type == PhysicsJointType::Hinge)
						drag += sign * manifold.twistImpulse * glm::dot(axis, normal);
				}
				auto known = std::find_if(efforts.begin(), efforts.end(), [slot](const ContactEffort& effort) { return effort.Entity == slot->Entity; });
				if (known == efforts.end())
					known = efforts.insert(efforts.end(), ContactEffort { slot->Entity });
				known->Press += press;
				known->Drag += drag;
			}
		}

		// The target of a hinge's or slider's drive and what keeps the joint at rest short of it.
		PhysicsJointDrive ReadDrive(PhysicsWorldData& data, const JointRecord& record)
		{
			PhysicsJointDrive drive;
			const bool hinge = record.Type == PhysicsJointType::Hinge;
			if (!hinge && record.Type != PhysicsJointType::Slider)
				return drive;
			const std::optional<float> target = FindDriveTarget(record.Applied);
			if (target)
				drive.Target = hinge ? glm::degrees(*target) : *target;
			// Which way the drive pushes the coordinate; a motor without limits pushes on forever.
			const float tolerance = hinge ? c_HeldAngle : c_HeldDistance;
			const bool motor = record.Applied.EnableMotor && record.Applied.MotorSpeed != 0.0f;
			if (!drive.Target && !motor)
				return drive;
			PhysicsJointReading reading;
			ReadJoint(record, reading);
			const float missing = drive.Target ? *drive.Target - reading.Value : std::copysign(FLT_MAX, record.Applied.MotorSpeed);
			float restSpeed = tolerance;
			if (motor)
				restSpeed = std::min(restSpeed, c_HeldMotorShare * std::abs(hinge ? glm::degrees(record.Applied.MotorSpeed) : record.Applied.MotorSpeed));
			if (std::abs(missing) < tolerance || std::abs(reading.Speed) > restSpeed)
				return drive;
			const glm::vec3 anchor = ToGlm(b3Body_GetWorldPoint(record.BodyA, record.LocalFrameA.p));
			const glm::vec3 axis = glm::normalize(ToGlm(b3Body_GetRotation(record.BodyA)) * ToGlm(record.LocalFrameA.q)
				* glm::conjugate(GetJointAxes(record.Type)) * glm::vec3(0.0f, 1.0f, 0.0f));
			std::vector<ContactEffort> efforts;
			AddContactEfforts(data, record, record.BodyB, 1.0f, anchor, axis, efforts);
			AddContactEfforts(data, record, record.BodyA, -1.0f, anchor, axis, efforts);
			// What presses hardest against the drive, unless friction holds nearly all of it: a door that reached a wall with its
			// edge on the floor is stopped by the wall, however the two share the drive's effort at rest.
			const float against = missing > 0.0f ? -1.0f : 1.0f;
			float held = 0.0f;
			const ContactEffort* pressing = nullptr;
			const ContactEffort* hardest = nullptr;
			for (const ContactEffort& effort : efforts)
			{
				const float press = against * effort.Press;
				const float whole = press + against * effort.Drag;
				held += std::max(whole, 0.0f);
				if (press > 0.0f && (!pressing || press > against * pressing->Press))
					pressing = &effort;
				if (whole > 0.0f && (!hardest || whole > against * (hardest->Press + hardest->Drag)))
					hardest = &effort;
			}
			const ContactEffort* holder = pressing && against * pressing->Press >= c_HeldPressShare * held ? pressing : hardest;
			if (holder)
				drive.HeldBy = data.OwnerScene->GetEntityByUUID(holder->Entity);
			return drive;
		}

		// Breaks an active joint: its box3d joint goes (its force and torque read first) and its event is queued.
		void BreakRecord(PhysicsWorldData& data, entt::entity handle, JointRecord& record)
		{
			JointBreakEvent event;
			event.JointID = record.EntityID;
			event.BodyAID = record.OwnerA;
			event.BodyBID = record.OwnerB;
			event.Force = ToGlm(b3Joint_GetConstraintForce(record.JointID));
			event.Torque = ToGlm(b3Joint_GetConstraintTorque(record.JointID));
			DestroyJointObject(data, record);
			record.Broken = true;
			record.State = PhysicsJointState::Broken;
			data.Joints.PendingBreaks.push_back(PendingJointBreak { handle, event });
		}

		const JointRecord* FindJointRecord(const PhysicsWorldData& data, Entity joint)
		{
			if (!joint.IsValid() || joint.GetScene() != data.OwnerScene)
				return nullptr;
			auto it = data.Joints.Records.find(joint.GetHandle());
			return it != data.Joints.Records.end() ? &it->second : nullptr;
		}

	}

	namespace PhysicsInternal
	{

		void ConnectJointSignals(PhysicsWorldData& data)
		{
			entt::registry& registry = data.OwnerScene->GetRegistry();
			ConnectJointComponent<FixedJointComponent>(data, registry);
			ConnectJointComponent<HingeJointComponent>(data, registry);
			ConnectJointComponent<SliderJointComponent>(data, registry);
			ConnectJointComponent<BallJointComponent>(data, registry);
			ConnectJointComponent<DistanceJointComponent>(data, registry);
			ConnectJointComponent<WheelJointComponent>(data, registry);
			ConnectJointComponent<MotorJointComponent>(data, registry);
			data.Connections.emplace_back(registry.on_update<TransformComponent>().connect<&OnJointTransformChanged>(data));
			data.Connections.emplace_back(registry.on_update<RelationshipComponent>().connect<&OnJointScopeChanged>(data));
			data.Connections.emplace_back(registry.on_construct<InactiveComponent>().connect<&OnJointScopeChanged>(data));
			data.Connections.emplace_back(registry.on_destroy<InactiveComponent>().connect<&OnJointScopeChanged>(data));
		}

		void RegisterSceneJoints(PhysicsWorldData& data)
		{
			const entt::registry& registry = data.OwnerScene->GetRegistry();
			AddJointsOfType<FixedJointComponent>(data, registry);
			AddJointsOfType<HingeJointComponent>(data, registry);
			AddJointsOfType<SliderJointComponent>(data, registry);
			AddJointsOfType<BallJointComponent>(data, registry);
			AddJointsOfType<DistanceJointComponent>(data, registry);
			AddJointsOfType<WheelJointComponent>(data, registry);
			AddJointsOfType<MotorJointComponent>(data, registry);
		}

		bool HasJointChanges(const PhysicsWorldData& data)
		{
			return !data.Joints.Changes.IsEmpty() || !data.Joints.ScopeChanges.IsEmpty() || data.Joints.HasDetachedGrabs;
		}

		void ApplyJointChanges(PhysicsWorldData& data)
		{
			JointWorldData& joints = data.Joints;
			if (!HasJointChanges(data))
				return;
			ST_PROFILE_FUNCTION();
			Scene& scene = *data.OwnerScene;
			if (joints.HasDetachedGrabs)
				ReattachGrabs(data);
			// A changed subtree (reparented, activated or deactivated) refreshes the joints in it. Small subtrees (a pickup
			// toggled, a prop spawned under a parent) are walked for joint entities; when they hold more entities than the joints'
			// ancestor chains are long, each joint looks for a changed root among its entity and its ancestors instead.
			if (!joints.ScopeChanges.IsEmpty())
			{
				joints.ScopeChanges.TakeInto(joints.ScopeScratch);
				std::vector<entt::entity>& roots = joints.ScopeScratch;
				const entt::registry& registry = scene.GetRegistry();
				const size_t budget = joints.Records.size() * 4;
				size_t visited = 0;
				std::vector<entt::entity>& stack = joints.ScopeStack;
				stack.clear();
				for (const entt::entity root : roots)
				{
					if (registry.valid(root))
						stack.push_back(root);
				}
				while (!stack.empty() && visited <= budget)
				{
					const entt::entity current = stack.back();
					stack.pop_back();
					visited++;
					if (IsJointEntity(registry, current))
						joints.Changes.Add(current);
					if (const RelationshipComponent* relationship = registry.try_get<RelationshipComponent>(current))
					{
						for (const UUID child : relationship->Children)
						{
							if (const Entity entity = scene.GetEntityByUUID(child))
								stack.push_back(entity.GetHandle());
						}
					}
				}
				if (!stack.empty())
				{
					std::sort(roots.begin(), roots.end());
					for (const auto& [handle, record] : joints.Records)
					{
						for (Entity current(handle, &scene); current.IsValid(); current = current.GetParent())
						{
							if (std::binary_search(roots.begin(), roots.end(), current.GetHandle()))
							{
								joints.Changes.Add(handle);
								break;
							}
						}
					}
				}
			}

			joints.Edits.TakeInto(joints.EditScratch);
			std::vector<entt::entity>& edits = joints.EditScratch;
			std::sort(edits.begin(), edits.end());
			joints.Changes.TakeInto(joints.Scratch);
			std::vector<entt::entity>& changes = joints.Scratch;
			// In joint entity order, so that what is made does not depend on the order of the changes.
			std::sort(changes.begin(), changes.end());
			changes.erase(std::unique(changes.begin(), changes.end()), changes.end());
			for (const entt::entity handle : changes)
				RefreshJoint(data, handle, std::binary_search(edits.begin(), edits.end(), handle));
		}

		void OnJointBodyBuilt(PhysicsWorldData& data, UUID bodyEntity)
		{
			JointWorldData& joints = data.Joints;
			if (joints.BodyJoints.empty())
				return;
			auto it = joints.BodyJoints.find(bodyEntity);
			if (it == joints.BodyJoints.end())
				return;
			for (const entt::entity joint : it->second)
				joints.Changes.Add(joint);
		}

		void DetachJointsOf(PhysicsWorldData& data, b3BodyId body)
		{
			JointWorldData& joints = data.Joints;
			if (joints.Slots.empty())
				return;
			const int count = b3Body_GetJointCount(body);
			if (count <= 0)
				return;
			std::vector<b3JointId>& attached = joints.JointScratch;
			attached.resize(static_cast<size_t>(count));
			attached.resize(static_cast<size_t>(std::max(b3Body_GetJoints(body, attached.data(), count), 0)));
			for (const b3JointId joint : attached)
			{
				const JointSlot* slot = ResolveJointSlot(joints, joint);
				if (!slot)
					continue;
				if (slot->Grab != 0)
				{
					// The grab holds the body again once it is rebuilt (ReattachGrabs), or ends with it.
					auto grab = joints.Grabs.find(slot->Grab);
					UnregisterJointSlot(joints, joint);
					if (grab != joints.Grabs.end())
					{
						grab->second.Joint = b3_nullJointId;
						grab->second.Target = b3_nullBodyId;
						grab->second.Detached = true;
						joints.HasDetachedGrabs = true;
					}
					continue;
				}
				auto it = joints.Records.find(slot->Joint);
				if (it == joints.Records.end())
					continue;
				// The body goes with its joints (b3DestroyBody): the joint is made again with its frames once the body is.
				DestroyJointObject(data, it->second);
				it->second.State = PhysicsJointState::Pending;
				joints.Changes.Add(it->first);
			}
		}

		void ProcessJointEvents(PhysicsWorldData& data)
		{
			JointWorldData& joints = data.Joints;
			if (joints.Records.empty())
				return;
			const b3JointEvents events = b3World_GetJointEvents(data.World);
			if (events.count <= 0)
				return;
			// box3d reports them in joint index order; Strata breaks them in joint entity order.
			std::vector<entt::entity>& broken = joints.BreakScratch;
			broken.clear();
			for (int index = 0; index < events.count; index++)
			{
				const JointSlot* slot = ResolveJointSlot(joints, events.jointEvents[index].jointId);
				if (slot && slot->Grab == 0)
					broken.push_back(slot->Joint);
			}
			std::sort(broken.begin(), broken.end());
			broken.erase(std::unique(broken.begin(), broken.end()), broken.end());
			for (const entt::entity handle : broken)
			{
				auto it = joints.Records.find(handle);
				if (it != joints.Records.end() && it->second.State == PhysicsJointState::Active && B3_IS_NON_NULL(it->second.JointID))
					BreakRecord(data, handle, it->second);
			}
		}

		void MoveGrabbedBodies(PhysicsWorldData& data, float timestep)
		{
			std::map<PhysicsGrabID, GrabRecord>& grabs = data.Joints.Grabs;
			for (auto it = grabs.begin(); it != grabs.end();)
			{
				const GrabRecord& grab = it->second;
				// A grab whose body is being rebuilt waits for ReattachGrabs.
				if (grab.Detached)
				{
					++it;
					continue;
				}
				// A body that left the simulation (its entity was deactivated) lets go; a destroyed one is ended by ReattachGrabs.
				if (!b3Body_IsValid(grab.Target) || !b3Body_IsEnabled(grab.Target))
				{
					const auto next = std::next(it);
					EndGrab(data, it);
					it = next;
					continue;
				}
				const b3WorldTransform target { ToB3(grab.TargetPosition), ToB3(grab.TargetRotation) };
				b3Body_SetTargetTransform(grab.Holder, target, timestep, true);
				++it;
			}
		}

		void FillJointStats(const PhysicsWorldData& data, PhysicsJointStats& stats)
		{
			const JointWorldData& joints = data.Joints;
			stats = PhysicsJointStats();
			stats.Joints = static_cast<uint32_t>(joints.Records.size());
			for (const auto& [handle, record] : joints.Records)
			{
				switch (record.State)
				{
					case PhysicsJointState::Pending: stats.Pending++; break;
					case PhysicsJointState::Active: stats.Active++; break;
					case PhysicsJointState::Broken: stats.Broken++; break;
					case PhysicsJointState::Disabled: stats.Disabled++; break;
				}
			}
			stats.Grabs = static_cast<uint32_t>(joints.Grabs.size());
			stats.Creations = joints.Creations;
			stats.InPlaceEdits = joints.InPlaceEdits;
		}

	}

	//////////////////////////////////////////////////////////////////////////
	// PhysicsWorld: joints and grabs
	//////////////////////////////////////////////////////////////////////////

	std::optional<PhysicsJointReading> PhysicsWorld::GetJointState(Entity joint, bool readings) const
	{
		const JointRecord* record = FindJointRecord(*m_Data, joint);
		if (!record)
			return std::nullopt;
		const Scene& scene = *m_Data->OwnerScene;
		PhysicsJointReading reading;
		reading.Type = record->Type;
		reading.State = record->State;
		if (record->HasFrames)
		{
			reading.BodyA = scene.GetEntityByUUID(record->OwnerA);
			reading.BodyB = scene.GetEntityByUUID(record->OwnerB);
		}
		if (readings && record->State == PhysicsJointState::Active && B3_IS_NON_NULL(record->JointID))
			ReadJoint(*record, reading);
		return reading;
	}

	PhysicsJointDrive PhysicsWorld::GetJointDrive(Entity joint) const
	{
		const JointRecord* record = FindJointRecord(*m_Data, joint);
		if (!record || record->State != PhysicsJointState::Active || B3_IS_NULL(record->JointID))
			return {};
		return ReadDrive(*m_Data, *record);
	}

	std::optional<PhysicsJointFrames> PhysicsWorld::GetJointFrames(Entity joint) const
	{
		const JointRecord* record = FindJointRecord(*m_Data, joint);
		if (!record || (record->State != PhysicsJointState::Active && record->State != PhysicsJointState::Broken) || !b3Body_IsValid(record->BodyA)
			|| !b3Body_IsValid(record->BodyB))
		{
			return std::nullopt;
		}
		// Back from box3d's axes to the joint entity's.
		const glm::quat toEntity = glm::conjugate(GetJointAxes(record->Type));
		const b3WorldTransform bodyA = b3Body_GetTransform(record->BodyA);
		const b3WorldTransform bodyB = b3Body_GetTransform(record->BodyB);
		PhysicsJointFrames frames;
		frames.PositionA = ToGlm(b3Body_GetWorldPoint(record->BodyA, record->LocalFrameA.p));
		frames.RotationA = glm::normalize(ToGlm(bodyA.q) * ToGlm(record->LocalFrameA.q) * toEntity);
		frames.PositionB = ToGlm(b3Body_GetWorldPoint(record->BodyB, record->LocalFrameB.p));
		// A distance joint's frame B is its anchor on body B, turned with it.
		frames.RotationB = record->Type == PhysicsJointType::Distance ? glm::normalize(ToGlm(bodyB.q))
			: glm::normalize(ToGlm(bodyB.q) * ToGlm(record->LocalFrameB.q) * toEntity);
		return frames;
	}

	bool PhysicsWorld::BreakJoint(Entity joint)
	{
		ApplyPendingChanges();
		if (!FindJointRecord(*m_Data, joint))
			return false;
		JointRecord& record = m_Data->Joints.Records.find(joint.GetHandle())->second;
		if (record.State != PhysicsJointState::Active || B3_IS_NULL(record.JointID))
			return false;
		BreakRecord(*m_Data, joint.GetHandle(), record);
		return true;
	}

	bool PhysicsWorld::RepairJoint(Entity joint)
	{
		ApplyPendingChanges();
		if (!FindJointRecord(*m_Data, joint))
			return false;
		JointRecord& record = m_Data->Joints.Records.find(joint.GetHandle())->second;
		if (record.State != PhysicsJointState::Broken)
			return false;
		// Made again where the joint entity is now.
		record.Broken = false;
		record.Reanchor = true;
		RefreshJoint(*m_Data, joint.GetHandle(), false);
		return true;
	}

	std::vector<JointBreakEvent> PhysicsWorld::TakeJointBreakEvents()
	{
		std::vector<PendingJointBreak>& pending = m_Data->Joints.PendingBreaks;
		if (pending.empty())
			return {};
		// In joint entity order: the steps' breaks already are, BreakJoint's come in call order (a joint broken twice keeps
		// its two events in order).
		std::stable_sort(pending.begin(), pending.end(), [](const PendingJointBreak& a, const PendingJointBreak& b) { return a.Joint < b.Joint; });
		std::vector<JointBreakEvent> events;
		events.reserve(pending.size());
		const Scene& scene = *m_Data->OwnerScene;
		for (const PendingJointBreak& entry : pending)
		{
			JointBreakEvent& event = events.emplace_back(entry.Event);
			event.Joint = scene.GetEntityByUUID(event.JointID);
			event.BodyA = event.BodyAID.IsValid() ? scene.GetEntityByUUID(event.BodyAID) : Entity();
			event.BodyB = scene.GetEntityByUUID(event.BodyBID);
		}
		pending.clear();
		return events;
	}

	PhysicsJointStats PhysicsWorld::GetJointStats() const
	{
		PhysicsJointStats stats;
		FillJointStats(*m_Data, stats);
		return stats;
	}

	PhysicsGrabID PhysicsWorld::Grab(Entity entity, const glm::vec3& worldPoint, float maxForce, bool holdRotation)
	{
		ApplyPendingChanges();
		PhysicsWorldData& data = *m_Data;
		if (!entity.IsValid() || entity.GetScene() != data.OwnerScene || !IsFinite(worldPoint) || !std::isfinite(maxForce) || maxForce < 0.0f)
			return 0;
		const Entity owner = FindBodyOwner(entity);
		const BodyRecord* record = owner ? FindRecord(data, owner.GetHandle()) : nullptr;
		if (!record || !record->InSimulation || record->Type != RigidBodyType::Dynamic)
			return 0;

		const b3BodyId body = record->BodyID;
		const glm::quat rotation = ToGlm(b3Body_GetRotation(body));
		b3BodyDef holderDefinition = b3DefaultBodyDef();
		holderDefinition.type = b3_kinematicBody;
		holderDefinition.position = ToB3(worldPoint);
		holderDefinition.rotation = ToB3(rotation);
		holderDefinition.enableSleep = false;

		GrabRecord grab;
		grab.EntityID = owner.GetUUID();
		grab.Holder = b3CreateBody(data.World, &holderDefinition);
		grab.Target = body;
		grab.TargetPosition = worldPoint;
		grab.TargetRotation = rotation;
		grab.LocalPoint = b3Body_GetLocalPoint(body, ToB3(worldPoint));
		grab.MaxForce = maxForce;
		grab.HoldRotation = holdRotation;
		grab.Joint = MakeGrabJoint(data, grab, body);

		const PhysicsGrabID id = data.Joints.NextGrab++;
		data.Joints.Grabs.emplace(id, grab);
		RegisterJointSlot(data.Joints, grab.Joint, entt::null, id);
		return id;
	}

	bool PhysicsWorld::MoveGrab(PhysicsGrabID grab, const glm::vec3& position, const glm::quat& rotation)
	{
		auto it = m_Data->Joints.Grabs.find(grab);
		if (it == m_Data->Joints.Grabs.end() || !IsFinite(position) || !IsFinite(rotation) || !(glm::length(rotation) > 1.0e-6f))
			return false;
		it->second.TargetPosition = position;
		it->second.TargetRotation = glm::normalize(rotation);
		return true;
	}

	bool PhysicsWorld::ReleaseGrab(PhysicsGrabID grab)
	{
		auto it = m_Data->Joints.Grabs.find(grab);
		if (it == m_Data->Joints.Grabs.end())
			return false;
		EndGrab(*m_Data, it);
		return true;
	}

	bool PhysicsWorld::IsGrabbing(PhysicsGrabID grab) const
	{
		return m_Data->Joints.Grabs.contains(grab);
	}

}
