#include "stpch.h"
#include "Strata/Physics/PhysicsJointGizmos.h"

#include "Strata/Math/Math.h"
#include "Strata/Physics/PhysicsComponents.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Physics/PhysicsSystem.h"
#include "Strata/Scene/Components.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

namespace Strata
{

	namespace
	{

		constexpr float c_MinGizmoSize = 0.15f; // Meters: the arcs and axes of joints between small bodies
		constexpr float c_MaxGizmoSize = 1.0f;
		constexpr float c_DefaultGizmoSize = 0.5f; // Without body B
		constexpr float c_MinAxisLength = 0.25f;   // Meters each way: a main axis stays findable beside the move gizmo

		// How a joint's gizmo looks: in its colors; muted (disabled, or waiting for its bodies while physics runs); in the
		// warning color (set up so that physics cannot simulate it); or broken (the warning color and a cross at its anchor).
		enum class JointLook : uint8_t
		{
			Normal,
			Muted,
			Warning,
			Broken
		};

		// Where a joint is: its two frames (as PhysicsJointFrames) and its bodies, live while the scene's physics simulates it
		// (Live), from the scene's transforms otherwise; whether its whole gizmo shows, and how it looks.
		struct JointPose
		{
			glm::vec3 PositionA = glm::vec3(0.0f);
			glm::quat RotationA = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			glm::vec3 PositionB = glm::vec3(0.0f);
			glm::quat RotationB = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			entt::entity BodyA = entt::null;
			entt::entity BodyB = entt::null;
			bool Live = false;
			bool Detailed = false;
			JointLook Look = JointLook::Normal;
		};

		bool IsFiniteVector(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool HasCollider(const entt::registry& registry, entt::entity entity)
		{
			return registry.any_of<BoxColliderComponent, SphereColliderComponent, CapsuleColliderComponent, MeshColliderComponent>(entity);
		}

		entt::entity GetParent(const ComponentGizmoContext& context, entt::entity entity)
		{
			const RelationshipComponent* relationship = context.Registry.try_get<RelationshipComponent>(entity);
			return relationship ? context.Scene.FindEntity(relationship->Parent) : entt::entity(entt::null);
		}

		// The entity owning the body an entity stands for (PhysicsWorld's FindBodyOwner): itself with a rigid body, the
		// nearest rigid body above a collider, or the collider itself; null for an entity without either.
		entt::entity FindBodyOwner(const ComponentGizmoContext& context, entt::entity entity)
		{
			if (entity == entt::null || !context.Registry.valid(entity))
				return entt::null;
			if (context.Registry.all_of<RigidBodyComponent>(entity))
				return entity;
			if (!HasCollider(context.Registry, entity))
				return entt::null;
			for (entt::entity parent = GetParent(context, entity); parent != entt::null; parent = GetParent(context, parent))
			{
				if (context.Registry.all_of<RigidBodyComponent>(parent))
					return parent;
			}
			return entity;
		}

		// A body reference as physics resolves it: the referenced entity's body, or (body B, empty) the nearest body at or
		// above the joint entity.
		entt::entity ResolveBody(const ComponentGizmoContext& context, UUID reference, bool nearestWhenEmpty)
		{
			if (reference.IsValid())
				return FindBodyOwner(context, context.Scene.FindEntity(reference));
			if (!nearestWhenEmpty)
				return entt::null;
			for (entt::entity entity = context.Entity; entity != entt::null; entity = GetParent(context, entity))
			{
				if (const entt::entity owner = FindBodyOwner(context, entity); owner != entt::null)
					return owner;
			}
			return entt::null;
		}

		// A body's center of mass as the scene places it: its origin moved by a dynamic body's CenterOfMassOffset (the
		// colliders' own center is the body's simulation, not the scene's).
		std::optional<glm::vec3> GetBodyCenter(const entt::registry& registry, entt::entity body)
		{
			const WorldTransformComponent* world = body != entt::null ? registry.try_get<WorldTransformComponent>(body) : nullptr;
			if (!world)
				return std::nullopt;
			glm::vec3 translation(0.0f);
			glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
			glm::vec3 scale(1.0f);
			if (!Math::DecomposeTransform(world->Matrix, translation, rotation, scale))
				return std::nullopt;
			const RigidBodyComponent* rigidBody = registry.try_get<RigidBodyComponent>(body);
			if (rigidBody && rigidBody->Type == RigidBodyType::Dynamic && IsFiniteVector(rigidBody->CenterOfMassOffset))
				translation += rotation * rigidBody->CenterOfMassOffset;
			return translation;
		}

		bool IsDynamicBody(const entt::registry& registry, entt::entity body)
		{
			const RigidBodyComponent* rigidBody = body != entt::null ? registry.try_get<RigidBodyComponent>(body) : nullptr;
			return rigidBody && rigidBody->Type == RigidBodyType::Dynamic;
		}

		// Whether physics would refuse the joint as it is set up (PhysicsWorld reports these): a reference to a missing entity or
		// to one without a body, no Body B, the same body twice, or no dynamic body. Seen in the editor before anything runs.
		template<typename T>
		bool HasSetupProblem(const ComponentGizmoContext& context, const T& joint, entt::entity ownerA, entt::entity ownerB)
		{
			if (joint.BodyA.IsValid() && ownerA == entt::null)
				return true;
			if (ownerB == entt::null || ownerA == ownerB)
				return true;
			return !IsDynamicBody(context.Registry, ownerA) && !IsDynamicBody(context.Registry, ownerB);
		}

		// The joint's pose: live frames from the scene's physics when it simulates the joint, else the joint entity's pose
		// (both frames, its scale left out) and the bodies its references name. False when nothing shows: a degenerate
		// transform, or a joint that would show only its marker out of the view (so the many joints of a large scene cost the
		// view's, not every joint's live reads).
		template<typename T>
		bool GetJointPose(const ComponentGizmoContext& context, const T& joint, JointPose& outPose)
		{
			glm::vec3 scale(1.0f);
			if (!Math::DecomposeTransform(context.World, outPose.PositionA, outPose.RotationA, scale))
				return false;
			outPose.PositionB = outPose.PositionA;
			outPose.RotationB = outPose.RotationA;
			outPose.BodyA = ResolveBody(context, joint.BodyA, false);
			outPose.BodyB = ResolveBody(context, joint.BodyB, true);
			const ComponentGizmoScene& scene = context.Scene;
			outPose.Detailed = scene.IsDetailed(context.Entity) || scene.IsDetailed(outPose.BodyA) || scene.IsDetailed(outPose.BodyB);
			if (!outPose.Detailed && !scene.IsInView(outPose.PositionA, c_MaxGizmoSize))
				return false;
			outPose.Look = !joint.Enabled ? JointLook::Muted
				: HasSetupProblem(context, joint, outPose.BodyA, outPose.BodyB) ? JointLook::Warning : JointLook::Normal;

			const PhysicsJointGizmoSource* source = context.Registry.ctx().find<PhysicsJointGizmoSource>();
			if (!source || !source->System)
				return true;
			const std::optional<PhysicsJointReading> reading = source->System->PeekJointState(context.Entity);
			if (!reading)
				return true;
			if (reading->State == PhysicsJointState::Broken)
				outPose.Look = JointLook::Broken;
			else if ((reading->State == PhysicsJointState::Pending || reading->State == PhysicsJointState::Disabled) && outPose.Look == JointLook::Normal)
				outPose.Look = JointLook::Muted; // Waiting for its bodies, or out of the simulation
			if (const std::optional<PhysicsJointFrames> frames = source->System->PeekJointFrames(context.Entity))
			{
				outPose.Live = true;
				outPose.PositionA = frames->PositionA;
				outPose.RotationA = frames->RotationA;
				outPose.PositionB = frames->PositionB;
				outPose.RotationB = frames->RotationB;
				outPose.BodyA = reading->BodyA ? reading->BodyA.GetHandle() : entt::entity(entt::null);
				outPose.BodyB = reading->BodyB ? reading->BodyB.GetHandle() : entt::entity(entt::null);
			}
			return true;
		}

		// A frame at a position with a rotation's axes (an Arc's or a Cone's Transform).
		glm::mat4 MakeFrame(const glm::vec3& position, const glm::quat& rotation)
		{
			return glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation);
		}

		// Adds shapes of a joint's gizmo in its shades, or all in the look's (muted, warning).
		class JointShapes
		{
		public:
			JointShapes(ComponentGizmoShapes& shapes, JointLook look)
				: m_Shapes(shapes), m_Look(look)
			{
			}

			void Segment(const glm::vec3& start, const glm::vec3& end, ComponentGizmoShape::Shade shade = ComponentGizmoShape::Shade::Primary)
			{
				if (ComponentGizmoShape* shape = Add(ComponentGizmoShape::Kind::Segment, shade))
				{
					shape->Start = start;
					shape->End = end;
				}
			}

			// The anchor: an icon-sized diamond in a view. A joint whose whole gizmo is not asked for shows only this, muted.
			void Marker(const glm::vec3& position, float size, ComponentGizmoShape::Shade shade)
			{
				if (ComponentGizmoShape* shape = Add(ComponentGizmoShape::Kind::Marker, shade))
				{
					shape->Transform = glm::translate(glm::mat4(1.0f), position);
					shape->Radius = size;
				}
			}

			// A broken joint's cross in the plane of frame A's X and Z, so that the break does not rest on color alone.
			void Cross(const glm::vec3& center, const glm::quat& frame, float size)
			{
				const glm::vec3 u = frame * glm::vec3(size, 0.0f, size);
				const glm::vec3 v = frame * glm::vec3(size, 0.0f, -size);
				Segment(center - u, center + u);
				Segment(center - v, center + v);
			}

			void Arrow(const glm::vec3& start, const glm::vec3& end)
			{
				if (ComponentGizmoShape* shape = Add(ComponentGizmoShape::Kind::Arrow, ComponentGizmoShape::Shade::Primary))
				{
					shape->Start = start;
					shape->End = end;
				}
			}

			// An arc about the frame's Y from its X axis, between two angles in degrees.
			void Arc(const glm::vec3& center, const glm::quat& frame, float radius, float lowerDegrees, float upperDegrees)
			{
				if (ComponentGizmoShape* shape = Add(ComponentGizmoShape::Kind::Arc, ComponentGizmoShape::Shade::Primary))
				{
					shape->Transform = MakeFrame(center, frame);
					shape->Radius = radius;
					shape->StartAngle = glm::radians(lowerDegrees);
					shape->EndAngle = glm::radians(upperDegrees);
				}
			}

			void Cone(const glm::vec3& apex, const glm::quat& frame, float length, float halfAngleDegrees)
			{
				if (ComponentGizmoShape* shape = Add(ComponentGizmoShape::Kind::Cone, ComponentGizmoShape::Shade::Primary))
				{
					shape->Transform = MakeFrame(apex, frame);
					shape->Radius = length;
					shape->HalfAngle = glm::radians(halfAngleDegrees);
				}
			}

			void Point(const glm::vec3& position, float size)
			{
				if (ComponentGizmoShape* shape = Add(ComponentGizmoShape::Kind::Point, ComponentGizmoShape::Shade::Primary))
				{
					shape->Transform = glm::translate(glm::mat4(1.0f), position);
					shape->Radius = size;
				}
			}
		private:
			ComponentGizmoShape* Add(ComponentGizmoShape::Kind kind, ComponentGizmoShape::Shade shade)
			{
				ComponentGizmoShape* shape = m_Shapes.Add(kind);
				if (!shape)
					return nullptr;
				if (m_Look == JointLook::Warning || m_Look == JointLook::Broken)
					shape->Color = ComponentGizmoShape::Shade::Warning;
				else if (m_Look == JointLook::Muted)
					shape->Color = ComponentGizmoShape::Shade::Muted;
				else
					shape->Color = shade;
				return shape;
			}
		private:
			ComponentGizmoShapes& m_Shapes;
			JointLook m_Look = JointLook::Normal;
		};

		// Finite values within a range for drawing (the component's values may be anything the user typed).
		float Clamped(float value, float minimum, float maximum)
		{
			return std::isfinite(value) ? std::clamp(value, minimum, maximum) : 0.0f;
		}

		// A limit pair as drawn: ordered, within the range.
		void Limits(float lower, float upper, float minimum, float maximum, float& outLower, float& outUpper)
		{
			outLower = Clamped(std::min(lower, upper), minimum, maximum);
			outUpper = Clamped(std::max(lower, upper), minimum, maximum);
		}

		// What each type draws besides its marker and body lines (frame A's axes: X, Y the main axis, Z).
		struct TypeShapes
		{
			const JointPose& Pose;
			glm::vec3 AxisX;
			glm::vec3 AxisY;
			glm::vec3 AxisZ;
			float Size;
		};

		void AddTypeShapes(const FixedJointComponent&, const TypeShapes&, JointShapes&)
		{
		}

		void AddTypeShapes(const HingeJointComponent& joint, const TypeShapes& type, JointShapes& shapes)
		{
			// The axis through the anchor both ways, long enough to find beside the move gizmo.
			const glm::vec3& anchor = type.Pose.PositionA;
			const float axis = std::max(type.Size, c_MinAxisLength);
			shapes.Arrow(anchor - type.AxisY * axis, anchor + type.AxisY * axis);
			float lower = 0.0f;
			float upper = 360.0f;
			if (joint.UseLimits)
				Limits(joint.LowerAngle, joint.UpperAngle, -178.0f, 178.0f, lower, upper);
			shapes.Arc(anchor, type.Pose.RotationA, type.Size * 0.75f, lower, upper);
			// The needle: frame B's X, which turns with body B.
			shapes.Segment(anchor, anchor + type.Pose.RotationB * glm::vec3(type.Size * 0.75f, 0.0f, 0.0f), ComponentGizmoShape::Shade::Secondary);
		}

		void AddTypeShapes(const SliderJointComponent& joint, const TypeShapes& type, JointShapes& shapes)
		{
			const glm::vec3& anchor = type.Pose.PositionA;
			if (!joint.UseLimits)
			{
				const float axis = std::max(type.Size, c_MinAxisLength);
				shapes.Arrow(anchor - type.AxisY * axis, anchor + type.AxisY * axis);
				return;
			}
			float lower = 0.0f;
			float upper = 0.0f;
			Limits(joint.Lower, joint.Upper, -1.0e4f, 1.0e4f, lower, upper);
			const glm::vec3 start = anchor + type.AxisY * lower;
			const glm::vec3 end = anchor + type.AxisY * upper;
			const glm::vec3 tick = type.AxisX * (type.Size * 0.15f);
			shapes.Segment(start, end);
			shapes.Segment(start - tick, start + tick);
			shapes.Segment(end - tick, end + tick);
		}

		void AddTypeShapes(const BallJointComponent& joint, const TypeShapes& type, JointShapes& shapes)
		{
			const glm::vec3& anchor = type.Pose.PositionA;
			if (joint.UseConeLimit)
				shapes.Cone(anchor, type.Pose.RotationA, type.Size, Clamped(joint.ConeAngle, 0.0f, 90.0f)); // Physics holds it within a quarter turn
			else
				shapes.Arrow(anchor, anchor + type.AxisY * type.Size);
			if (joint.UseTwistLimit)
			{
				float lower = 0.0f;
				float upper = 0.0f;
				Limits(joint.LowerTwist, joint.UpperTwist, -178.0f, 178.0f, lower, upper);
				shapes.Arc(anchor, type.Pose.RotationA, type.Size * 0.5f, lower, upper);
			}
			// Frame B's Y: where body B points now.
			shapes.Segment(anchor, anchor + type.Pose.RotationB * glm::vec3(0.0f, type.Size, 0.0f), ComponentGizmoShape::Shade::Secondary);
		}

		void AddTypeShapes(const WheelJointComponent& joint, const TypeShapes& type, JointShapes& shapes)
		{
			const glm::vec3& anchor = type.Pose.PositionA;
			float lower = -type.Size * 0.5f;
			float upper = type.Size * 0.5f;
			if (joint.UseSuspensionLimits)
				Limits(joint.Lower, joint.Upper, -1.0e4f, 1.0e4f, lower, upper);
			shapes.Segment(anchor + type.AxisY * lower, anchor + type.AxisY * upper);
			if (joint.UseSteering && joint.UseSteeringLimits)
			{
				float lowerSteering = 0.0f;
				float upperSteering = 0.0f;
				Limits(joint.LowerSteering, joint.UpperSteering, -178.0f, 178.0f, lowerSteering, upperSteering);
				shapes.Arc(anchor, type.Pose.RotationA, type.Size * 0.75f, lowerSteering, upperSteering);
			}
			// The axle, through the wheel's frame: it turns with the steering.
			const glm::vec3 axle = type.Pose.RotationB * glm::vec3(std::max(type.Size * 0.5f, c_MinAxisLength), 0.0f, 0.0f);
			shapes.Segment(type.Pose.PositionB - axle, type.Pose.PositionB + axle, ComponentGizmoShape::Shade::Secondary);
		}

		void AddTypeShapes(const MotorJointComponent&, const TypeShapes& type, JointShapes& shapes)
		{
			// The target frame (where body B is driven to): its three axes.
			const glm::vec3& anchor = type.Pose.PositionA;
			const float length = type.Size * 0.5f;
			shapes.Segment(anchor, anchor + type.AxisX * length);
			shapes.Arrow(anchor, anchor + type.AxisY * length);
			shapes.Segment(anchor, anchor + type.AxisZ * length);
		}

		// The marker at the anchor (a cross too for a broken joint): all that shows of a joint whose whole gizmo is not asked for.
		void AddMarker(const JointPose& pose, float size, JointShapes& shapes)
		{
			shapes.Marker(pose.PositionA, size * 0.2f, pose.Detailed ? ComponentGizmoShape::Shade::Primary : ComponentGizmoShape::Shade::Muted);
			if (pose.Look == JointLook::Broken)
				shapes.Cross(pose.PositionA, pose.RotationA, size * 0.3f);
		}

		template<typename T>
		bool JointGizmo(const ComponentGizmoContext& context, ComponentGizmoShapes& outShapes)
		{
			const T& joint = *static_cast<const T*>(context.Component);
			JointPose pose;
			if (!GetJointPose(context, joint, pose))
				return false;
			JointShapes shapes(outShapes, pose.Look);
			const std::optional<glm::vec3> centerB = GetBodyCenter(context.Registry, pose.BodyB);
			const float size = centerB ? std::clamp(glm::length(*centerB - pose.PositionA) * 0.5f, c_MinGizmoSize, c_MaxGizmoSize) : c_DefaultGizmoSize;
			AddMarker(pose, size, shapes);
			if (!pose.Detailed)
				return true;

			// What it connects: a line to each body's center of mass, body B's in the second shade.
			if (const std::optional<glm::vec3> centerA = GetBodyCenter(context.Registry, pose.BodyA))
				shapes.Segment(pose.PositionA, *centerA);
			if (centerB)
				shapes.Segment(pose.PositionB, *centerB, ComponentGizmoShape::Shade::Secondary);
			const TypeShapes type { pose, pose.RotationA * glm::vec3(1.0f, 0.0f, 0.0f), pose.RotationA * glm::vec3(0.0f, 1.0f, 0.0f),
				pose.RotationA * glm::vec3(0.0f, 0.0f, 1.0f), size };
			AddTypeShapes(joint, type, shapes);
			return true;
		}

		// A distance joint holds two anchors apart: the segment between them, with marks where its length may go.
		bool DistanceJointGizmo(const ComponentGizmoContext& context, ComponentGizmoShapes& outShapes)
		{
			const DistanceJointComponent& joint = *static_cast<const DistanceJointComponent*>(context.Component);
			JointPose pose;
			if (!GetJointPose(context, joint, pose))
				return false;
			// Without live frames, anchor B is AnchorB on body B as the scene places it (unscaled, as physics reads it).
			if (!pose.Live && pose.BodyB != entt::null)
			{
				if (const WorldTransformComponent* world = context.Registry.try_get<WorldTransformComponent>(pose.BodyB))
				{
					glm::vec3 translation(0.0f);
					glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
					glm::vec3 scale(1.0f);
					if (Math::DecomposeTransform(world->Matrix, translation, rotation, scale) && IsFiniteVector(joint.AnchorB))
						pose.PositionB = translation + rotation * joint.AnchorB;
				}
			}
			JointShapes shapes(outShapes, pose.Look);
			const float distance = glm::length(pose.PositionB - pose.PositionA);
			const float size = std::clamp(distance * 0.5f, c_MinGizmoSize, c_MaxGizmoSize);
			AddMarker(pose, size, shapes);
			if (!pose.Detailed)
				return true;
			if (const std::optional<glm::vec3> centerA = GetBodyCenter(context.Registry, pose.BodyA))
				shapes.Segment(pose.PositionA, *centerA);
			if (const std::optional<glm::vec3> centerB = GetBodyCenter(context.Registry, pose.BodyB))
				shapes.Segment(pose.PositionB, *centerB, ComponentGizmoShape::Shade::Secondary);
			shapes.Segment(pose.PositionA, pose.PositionB);
			if (!(distance > 1e-5f))
				return true;
			const glm::vec3 direction = (pose.PositionB - pose.PositionA) / distance;
			const float mark = size * 0.15f;
			if (joint.Mode == DistanceJointMode::Spring && joint.UseLimits)
			{
				float lower = 0.0f;
				float upper = 0.0f;
				Limits(joint.MinLength, joint.MaxLength, 0.0f, 1.0e4f, lower, upper);
				shapes.Point(pose.PositionA + direction * lower, mark);
				shapes.Point(pose.PositionA + direction * upper, mark);
			}
			else if (joint.Length > 0.0f && std::isfinite(joint.Length))
			{
				// A rod's or rope's length (a spring's rest length).
				shapes.Point(pose.PositionA + direction * std::min(joint.Length, 1.0e4f), mark);
			}
			return true;
		}

	}

	ComponentGizmoFunction GetJointGizmo(PhysicsJointType type)
	{
		switch (type)
		{
			case PhysicsJointType::Fixed: return &JointGizmo<FixedJointComponent>;
			case PhysicsJointType::Hinge: return &JointGizmo<HingeJointComponent>;
			case PhysicsJointType::Slider: return &JointGizmo<SliderJointComponent>;
			case PhysicsJointType::Ball: return &JointGizmo<BallJointComponent>;
			case PhysicsJointType::Distance: return &DistanceJointGizmo;
			case PhysicsJointType::Wheel: return &JointGizmo<WheelJointComponent>;
			case PhysicsJointType::Motor: return &JointGizmo<MotorJointComponent>;
		}
		return nullptr;
	}

}
