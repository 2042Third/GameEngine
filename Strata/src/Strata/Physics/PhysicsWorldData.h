#pragma once

// The state of a PhysicsWorld (PhysicsWorld.h) and its records, shared by the files that implement the world:
// PhysicsWorld.cpp (bodies, contacts, queries, steps) and its parts in files of their own. Internal to the Physics module:
// nothing outside Strata/Physics includes it.

#include "Strata/Core/Base.h"
#include "Strata/Core/ErrorThrottle.h"
#include "Strata/Core/Hash.h"
#include "Strata/Core/UUID.h"
#include "Strata/Physics/CharacterControllers.h"
#include "Strata/Physics/PhysicsJointComponents.h"
#include "Strata/Physics/PhysicsMeshShapes.h"
#include "Strata/Physics/PhysicsRuntime.h"
#include "Strata/Physics/PhysicsTaskSystem.h"
#include "Strata/Physics/PhysicsTypes.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/SceneServices.h"

#include <box3d/box3d.h>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Strata
{

	class Scene;

}

namespace Strata::PhysicsInternal
{

	// Why an entity that needs a body has none.
	enum class BuildFailure : uint8_t
	{
		None = 0,
		NoCollider,          // A rigid body without colliders; waits for a component change
		InvalidColliders,    // Every collider has invalid data; waits for a component change
		DegenerateTransform, // Retried when a transform change is signaled (on the entity or an ancestor); also beyond c_MaxBodyCoordinate
		MissingMesh,         // Retried when the mesh provider reports new data or a shape finished cooking
		WaitingForSlot,      // The world is at its growth limit: queued in PhysicsWorldData::SlotWaiters, retried when bodies go
		Count
	};

	//////////////////////////////////////////////////////////////////////////
	// Conversions
	//////////////////////////////////////////////////////////////////////////

	inline b3Vec3 ToB3(const glm::vec3& value)
	{
		return b3Vec3 { value.x, value.y, value.z };
	}

	inline b3Quat ToB3(const glm::quat& value)
	{
		return b3Quat { b3Vec3 { value.x, value.y, value.z }, value.w };
	}

	inline b3Transform ToB3Transform(const glm::vec3& position, const glm::quat& rotation)
	{
		return b3Transform { ToB3(position), ToB3(rotation) };
	}

	inline glm::vec3 ToGlm(const b3Vec3& value)
	{
		return glm::vec3(value.x, value.y, value.z);
	}

	inline glm::quat ToGlm(const b3Quat& value)
	{
		return glm::quat(value.s, value.v.x, value.v.y, value.v.z);
	}

	inline bool IsFinite(const glm::vec3& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
	}

	inline bool IsFinite(const glm::quat& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
	}

	// A body's ID without its world, as PhysicsWorld::GetBodyID reports it: the slot and its generation.
	inline uint64_t GetBodyKey(b3BodyId body)
	{
		return (static_cast<uint64_t>(body.generation) << 32) | static_cast<uint32_t>(body.index1);
	}

	//////////////////////////////////////////////////////////////////////////
	// Contact pairs
	//////////////////////////////////////////////////////////////////////////

	// Contacts are tracked per pair of entities (not bodies or shapes), so that rebuilding a body keeps its contacts.
	struct PairKey
	{
		uint64_t Low = 0;
		uint64_t High = 0;

		bool operator==(const PairKey& other) const { return Low == other.Low && High == other.High; }
		bool operator<(const PairKey& other) const { return Low != other.Low ? Low < other.Low : High < other.High; }
	};

	struct PairKeyHash
	{
		size_t operator()(const PairKey& key) const
		{
			return static_cast<size_t>(Hash::Combine(key.Low, key.High));
		}
	};

	inline PairKey MakePairKey(UUID a, UUID b)
	{
		const uint64_t first = static_cast<uint64_t>(a);
		const uint64_t second = static_cast<uint64_t>(b);
		return first < second ? PairKey { first, second } : PairKey { second, first };
	}

	// A pair of entities that touch, tracked while someone wants its contacts (see ICollisionEventSource). box3d reports a
	// contact per pair of shapes (and per child of a compound or mesh) and a sensor visit per pair of a sensor shape and a
	// visitor shape, so a pair counts them: it begins when its first contact begins and ends when its last one ends.
	struct TouchingPair
	{
		UUID A = UUID::Null();
		UUID B = UUID::Null();
		// Positions of the pair in the touching pairs of A and of B (PhysicsWorldData::EntityPairs), so that removing it
		// takes constant time.
		uint32_t IndexInA = 0;
		uint32_t IndexInB = 0;
		bool IsTrigger = false;
		// One of the entities' bodies was rebuilt since the pair began: its old shapes' contacts are gone, and the new shapes'
		// contacts of the next step confirm the pair, or it ends then (see ResolveRecheckedPairs).
		bool Unconfirmed = false;
		uint32_t ContactCount = 0;      // Shape contacts and sensor visits of the pair that touch now
		uint64_t CharacterStep = 0;     // Last step in which a character controller's move reported the pair
		uint64_t CheckStep = 0;         // Last step whose refresh visited the pair (see CollectCheckedPairs)
		uint64_t SortKey = 0;           // When the pair began (PhysicsWorldData::NextPairOrder): orders the ends of removals
		b3ContactId Contact = {};       // A contact of the pair, for the point of its End (null for triggers and characters)
		glm::vec3 Point = glm::vec3(0.0f);
		glm::vec3 Normal = glm::vec3(0.0f); // From A towards B
	};

	//////////////////////////////////////////////////////////////////////////
	// World state
	//////////////////////////////////////////////////////////////////////////

	// An entity whose colliders are part of a body's shape, with its transform relative to the body (position and rotation
	// of the body, without its scale) when the shape was built.
	struct ShapeMember
	{
		entt::entity Handle = entt::null;
		glm::mat4 PoseInBody = glm::mat4(1.0f);
	};

	// A mesh used by the colliders of a body, remembered to notice when its data changes, arrives or finishes cooking.
	struct MeshSource
	{
		AssetHandle Mesh = UUID::Null();
		bool Convex = true;
		std::weak_ptr<const PhysicsMeshData> Data; // The data the provider returned (empty if none)
		bool Waiting = false;                      // The data was not available, or its shape was still cooking
	};

	// A baked compound (box3d's form of a triangle mesh placed away from its body's origin), owned by the bodies using it.
	class CompoundData
	{
	public:
		explicit CompoundData(b3CompoundData* compound)
			: m_Compound(compound)
		{
		}
		~CompoundData()
		{
			if (m_Compound)
				b3DestroyCompound(m_Compound);
		}
		CompoundData(const CompoundData&) = delete;
		CompoundData& operator=(const CompoundData&) = delete;

		const b3CompoundData* Get() const { return m_Compound; }
	private:
		b3CompoundData* m_Compound = nullptr;
	};

	// BodyRecord::LeftSimulationAt of a body that never left the simulation.
	inline constexpr uint64_t c_NeverLeftSimulation = std::numeric_limits<uint64_t>::max();

	// An entity that owns a body (a rigid body, or a collider entity without a rigid body ancestor). The record exists as
	// long as the entity needs a body, also while the body cannot be built (see BuildFailure).
	struct BodyRecord
	{
		UUID EntityID = UUID::Null();
		b3BodyId BodyID = b3_nullBodyId;                // Null while the body cannot be built
		RigidBodyType Type = RigidBodyType::Static;
		BuildFailure Failure = BuildFailure::None;
		uint32_t Layer = 0;                             // Collision layer of its shapes
		bool InSimulation = false;                      // Its body is enabled in box3d (and not parked)
		bool Parked = false;                            // Out of the simulation, but box3d holds it until a later step (see ParkStaticBody)
		bool IsTrigger = false;                         // Its shapes are sensors
		bool Suspended = false;                         // Out of the simulation because the world transform is degenerate
		bool WaitsForParent = false;                    // Not built because the parent cannot be inverted (dynamic bodies)
		bool KinematicMoving = false;                   // A target transform gave the body a velocity for the last step
		bool TransformDirty = false;                    // A signaled transform change to apply at the next step
		bool Polled = false;                            // Listed in PhysicsWorldData::PolledBodies
		bool HasPendingForce = false;                   // PendingForce or PendingTorque are set
		bool CountedMoving = false;                     // Counted in PhysicsWorldData::MovingRecordBodies (see UpdateMovingCount)
		uint32_t PairCount = 0;                         // Touching pairs its entity lists in PhysicsWorldData::EntityPairs (see UpdatePairCount)
		uint64_t SlotTicket = 0;                        // Its entry in PhysicsWorldData::SlotWaiters while it waits for a slot
		uint64_t WriteBackPass = 0;                     // Last write-back pass that wrote this body
		uint64_t SyncPass = 0;                          // Last step whose synchronization handled this record
		uint64_t LeftSimulationAt = c_NeverLeftSimulation; // PhysicsWorldData::StepCount when the body last left the simulation
		glm::vec3 ShapeScale = glm::vec3(1.0f);         // World scale baked into the shape
		glm::vec3 WorldScale = glm::vec3(1.0f);         // Entity world scale at the last synchronization (ShapeScale within tolerance)
		glm::mat4 LastWorldTransform = glm::mat4(1.0f); // Entity world transform the body was last synchronized with
		glm::vec3 KinematicTargetPosition = glm::vec3(0.0f);
		glm::quat KinematicTargetRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		// Velocities of a dynamic body while it is out of the simulation, so that it resumes them.
		glm::vec3 SavedLinearVelocity = glm::vec3(0.0f);
		glm::vec3 SavedAngularVelocity = glm::vec3(0.0f);
		// Forces and torques for the next fixed step (box3d clears them after each of its steps, so they are applied before
		// every box3d step of the fixed step, see ApplyPendingForces).
		glm::vec3 PendingForce = glm::vec3(0.0f);
		glm::vec3 PendingTorque = glm::vec3(0.0f);
		std::vector<entt::entity> MergedEntities; // Collider descendants that belong to this body
		std::vector<ShapeMember> ShapeMembers;    // Entities whose colliders are part of the current shape
		std::vector<MeshSource> MeshSources;      // Meshes of the colliders considered by the last build
		std::vector<b3ShapeId> Shapes;            // The body's box3d shapes
		// What the body's shapes point to and must outlive them: cooked meshes and baked compounds.
		std::vector<Ref<const PhysicsCookedShape>> CookedShapes;
		std::vector<Ref<const CompoundData>> Compounds;

		bool HasBody() const { return B3_IS_NON_NULL(BodyID); }
	};

	// What a box3d body slot (its index) leads to: the generation of the body occupying it (to recognize a reused slot),
	// the entity owning it and that entity's record. Records live in a std::map, whose elements stay in place until they
	// are removed, which empties the slot first.
	struct BodySlot
	{
		uint16_t Generation = 0;
		bool Used = false;
		uint64_t AwakeStamp = 0; // PhysicsWorldData::AwakeStamp when the body was last listed awake
		entt::entity Entity = entt::null;
		BodyRecord* Record = nullptr;
	};

	// What a box3d shape slot leads to, for events and queries: the entity whose body (or character controller) the shape
	// belongs to. Kept from the shape's creation to its destruction; events naming a shape that is gone (or a slot reused
	// since, of another generation) resolve to nothing.
	struct ShapeSlot
	{
		uint16_t Generation = 0;
		bool Used = false;
		bool Sensor = false;
		bool Convex = true;                        // Not a triangle mesh (rays starting inside are not reported)
		RigidBodyType BodyType = RigidBodyType::Static;
		UUID Entity = UUID::Null();
		uint64_t BodyKey = 0;
	};

	// An entry of PhysicsWorldData::RecordIndex: the entity recorded at an index (its version included) and its record.
	struct RecordSlot
	{
		entt::entity Handle = entt::null;
		BodyRecord* Record = nullptr;
	};

	// A body box3d moved in the step, whose simulated pose is written to its entity if it is a dynamic body in the simulation
	// (see WriteBackDynamicBodies). Items are written in parallel; each touches only its own record and transform. Kept
	// small: the write-back walks the list several times, and a busy world moves tens of thousands of bodies a step.
	struct PoseWrite
	{
		BodyRecord* Record = nullptr;
		entt::entity Handle = entt::null;
		TransformComponent* Transform = nullptr;
		bool Skipped = false;   // Nothing to write here: not a dynamic body in the simulation, nested, or suspended
		bool HasParent = false;
		bool HasChildren = false;
		bool Deferred = false;  // Its parent's world transform is not current or not invertible: handled on the main thread
		bool Nested = false;    // Below a body written in this step: written after it, on the main thread
		// Outcome, handled on the main thread afterwards, in order
		bool Written = false;
		bool NonFinite = false;
		bool ScaleChanged = false;
	};

	// How the bodies a step wrote back settle (PhysicsStats::MaxBodySpeed, SettlingBodyCount and RestingJitter): the fastest
	// speed, the bodies faster than the sleep threshold, and the squared displacements of the others in units of
	// c_DisplacementUnit, summed as integers. Every part combines exactly in any order (a maximum, integer sums that
	// saturate), so the result does not depend on how the writes were split between threads.
	struct SettlingSums
	{
		static constexpr double c_DisplacementUnit = 1.0e-8; // 10 nm: far below what a body at rest moves in a step

		float MaxSpeed = 0.0f;
		uint32_t Settling = 0;
		uint32_t Resting = 0;
		uint64_t RestingSquares = 0;

		void Add(float displacement, float inverseTimestep, float sleepThreshold)
		{
			const float speed = displacement * inverseTimestep;
			MaxSpeed = std::max(MaxSpeed, speed);
			if (speed > sleepThreshold)
			{
				Settling++;
				return;
			}
			Resting++;
			// A resting body moves less than the threshold (at most 1 m/s) over a step, so its units fit 32 bits.
			const uint64_t units = static_cast<uint64_t>(std::min(static_cast<double>(displacement) / c_DisplacementUnit, 4.0e9));
			AddSquares(units * units);
		}

		void Merge(const SettlingSums& other)
		{
			MaxSpeed = std::max(MaxSpeed, other.MaxSpeed);
			Settling += other.Settling;
			Resting += other.Resting;
			AddSquares(other.RestingSquares);
		}

		// The RMS displacement of the resting bodies, in millimeters.
		float GetRestingJitterMm() const
		{
			if (Resting == 0)
				return 0.0f;
			return static_cast<float>(std::sqrt(static_cast<double>(RestingSquares) / static_cast<double>(Resting)) * c_DisplacementUnit * 1000.0);
		}
	private:
		void AddSquares(uint64_t squares)
		{
			RestingSquares = squares > std::numeric_limits<uint64_t>::max() - RestingSquares ? std::numeric_limits<uint64_t>::max() : RestingSquares + squares;
		}
	};

	// A box hull of these half extents and this placement in its body, by the bits of its values: box hulls are made once
	// per size and placement and shared by the bodies of a world (box3d keeps one copy per hull in its world too).
	struct BoxHullKey
	{
		std::array<uint32_t, 10> Bits = {};

		bool operator==(const BoxHullKey& other) const = default;
	};

	struct BoxHullKeyHash
	{
		size_t operator()(const BoxHullKey& key) const
		{
			uint64_t hash = 0;
			for (uint32_t bits : key.Bits)
				hash = Hash::Combine(hash, bits);
			return static_cast<size_t>(hash);
		}
	};

	inline BoxHullKey MakeBoxHullKey(const glm::vec3& halfExtents, const b3Transform& placement)
	{
		const auto bits = [](float value) { return std::bit_cast<uint32_t>(value); };
		return BoxHullKey { { bits(halfExtents.x), bits(halfExtents.y), bits(halfExtents.z), bits(placement.p.x), bits(placement.p.y), bits(placement.p.z),
			bits(placement.q.v.x), bits(placement.q.v.y), bits(placement.q.v.z), bits(placement.q.s) } };
	}

	// Distinct box hulls a world shares between its bodies; hulls beyond are made per body.
	inline constexpr size_t c_MaxSharedBoxHulls = 4096;

	// Entities whose changes are applied by the next ApplyPendingChanges, in the order they were recorded, each once.
	// Membership is a slot per entity index holding the entity recorded there (a cell's unload records tens of thousands
	// at once, where a hash set's inserts and clearing cost milliseconds); an index reused by a new entity in the same
	// batch takes the slot over, so both are recorded.
	class ChangeList
	{
	public:
		void Add(entt::entity handle)
		{
			if (handle == entt::null)
				return;
			const size_t index = static_cast<size_t>(entt::to_entity(handle));
			if (index >= m_Recorded.size())
				m_Recorded.resize(std::max(index + 1, m_Recorded.size() * 2), entt::null);
			if (m_Recorded[index] == handle)
				return;
			m_Recorded[index] = handle;
			m_List.push_back(handle);
		}

		bool IsEmpty() const { return m_List.empty(); }

		// Moves the recorded entities into `list` (discarding its contents); the list's buffer is reused for the next
		// changes, so applying changes does not allocate once the buffers have grown.
		const std::vector<entt::entity>& TakeInto(std::vector<entt::entity>& list)
		{
			ForgetRecorded();
			list.clear();
			m_List.swap(list);
			return list;
		}

		void Clear()
		{
			ForgetRecorded();
			m_List.clear();
		}
	private:
		void ForgetRecorded()
		{
			for (const entt::entity handle : m_List)
				m_Recorded[static_cast<size_t>(entt::to_entity(handle))] = entt::null;
		}

		std::vector<entt::entity> m_List;
		std::vector<entt::entity> m_Recorded; // By entity index: the entity recorded there, or null
	};

	//////////////////////////////////////////////////////////////////////////
	// Joints (PhysicsWorldJoints.cpp)
	//////////////////////////////////////////////////////////////////////////

	// What a joint component asks for, in box3d's units (radians, sanitized values in their ranges), so that a refresh compares
	// it with what the joint was made with: Type, the referenced bodies, CollideConnected and AnchorB make a new joint, the rest
	// is applied in place with box3d's setters. Fields mean what they mean for the type (JointDescription::Describe).
	struct JointDescription
	{
		PhysicsJointType Type = PhysicsJointType::Fixed;
		UUID BodyA = UUID::Null();
		UUID BodyB = UUID::Null();
		bool CollideConnected = false;
		bool Enabled = true;
		glm::vec3 AnchorB = glm::vec3(0.0f); // Distance joints: body B's anchor in its space
		float ForceThreshold = 0.0f;         // FLT_MAX unless breakable
		float TorqueThreshold = 0.0f;

		// Limits along the main axis (hinge, slider, wheel suspension, distance spring), the spring and the motor.
		bool EnableLimit = false;
		float Lower = 0.0f;
		float Upper = 0.0f;
		bool EnableSpring = false;
		float Hertz = 0.0f;
		float Damping = 0.0f;
		float Target = 0.0f;
		bool EnableMotor = false;
		float MotorSpeed = 0.0f;
		float MaxMotorForce = 0.0f; // Or torque; friction when the motor is off
		// Ball: cone and twist.
		bool EnableCone = false;
		float Cone = 0.0f;
		bool EnableTwist = false;
		float LowerTwist = 0.0f;
		float UpperTwist = 0.0f;
		// Fixed and motor joints.
		float LinearHertz = 0.0f;
		float AngularHertz = 0.0f;
		float LinearDamping = 0.0f;
		float AngularDamping = 0.0f;
		float MaxForce = 0.0f;
		float MaxTorque = 0.0f;
		glm::vec3 LinearVelocity = glm::vec3(0.0f);
		glm::vec3 AngularVelocity = glm::vec3(0.0f);
		float MaxVelocityForce = 0.0f;
		float MaxVelocityTorque = 0.0f;
		// Distance joints.
		DistanceJointMode Mode = DistanceJointMode::Rod;
		float Length = 0.0f; // 0: as placed
		// Wheel steering.
		bool EnableSteering = false;
		float SteeringAngle = 0.0f;
		float SteeringHertz = 0.0f;
		float SteeringDamping = 0.0f;
		float MaxSteeringTorque = 0.0f;
		bool EnableSteeringLimit = false;
		float LowerSteering = 0.0f;
		float UpperSteering = 0.0f;
		// A pair of limits was given reversed (they are swapped).
		bool ReversedLimits = false;
		// A ball's cone was asked wider than box3d's quarter turn (it is held at a quarter turn).
		bool ConeTooWide = false;

		bool operator==(const JointDescription& other) const = default;
	};

	// Why a joint is not simulated (reported once per joint and kind until it is simulated again).
	enum class JointProblem : uint8_t
	{
		None = 0,
		MissingBodyA,    // Body A names an entity that does not exist
		MissingBodyB,
		BodyAWithoutBody, // Body A names an entity that owns no body (and is no collider of one)
		BodyBWithoutBody,
		NoBodyB,         // Body B is empty and neither the joint entity nor an ancestor owns a body
		SameBody,        // A and B are the same body
		NoDynamicBody,   // Neither A nor B is a dynamic body
		DegenerateTransform,
		ReversedLimits,  // Not a reason to wait: the limits are swapped
		SeveralJoints,   // Not a reason to wait: only the first joint component is simulated
		ConeTooWide,     // Not a reason to wait: a ball's cone is held at a quarter turn
		Count
	};

	// An entity with a joint component, kept while it has one, in joint entity order (JointWorldData::Records).
	struct JointRecord
	{
		UUID EntityID = UUID::Null();
		PhysicsJointType Type = PhysicsJointType::Fixed;
		PhysicsJointState State = PhysicsJointState::Pending;
		b3JointId JointID = b3_nullJointId; // Null unless Active
		bool Broken = false;                // Stays broken until repaired, reactivated or edited beyond its drive (IsDriveEdit)
		bool Reanchor = true;               // The frames are taken from the joint entity's pose when it is made next
		bool HasFrames = false;
		// The entities owning the joint's bodies as resolved for the frames (null A: the world), the bodies the box3d joint
		// connects, and the frames in the bodies' spaces (box3d's axes: see GetJointAxes).
		UUID OwnerA = UUID::Null();
		UUID OwnerB = UUID::Null();
		b3BodyId BodyA = b3_nullBodyId;
		b3BodyId BodyB = b3_nullBodyId;
		b3Transform LocalFrameA = b3Transform_identity;
		b3Transform LocalFrameB = b3Transform_identity;
		float PlacedLength = 0.0f; // Distance joints: the anchors' distance when the frames were taken
		// The entities whose bodies it waits for or uses, as listed in JointWorldData::BodyJoints.
		std::vector<UUID> IndexedBodies;
		JointDescription Applied;      // What the box3d joint was made or last edited with
		uint32_t ReportedProblems = 0; // A bit per JointProblem reported since it was last simulated
		bool AllowsFastRotation = false; // A wheel joint let its body B turn fast (b3Body_AllowFastRotation)
	};

	// What a box3d joint slot (its index) leads to: the joint entity owning it, or a grab.
	struct JointSlot
	{
		uint16_t Generation = 0;
		bool Used = false;
		entt::entity Joint = entt::null;
		PhysicsGrabID Grab = 0;
	};

	// A dynamic body held by a grab (IJointControl::Grab): a kinematic body without shapes, which moves to the target every
	// step, and a motor joint from it to the grabbed point.
	struct GrabRecord
	{
		UUID EntityID = UUID::Null(); // The entity owning the grabbed body
		b3BodyId Holder = b3_nullBodyId;
		b3BodyId Target = b3_nullBodyId;
		b3JointId Joint = b3_nullJointId;
		glm::vec3 TargetPosition = glm::vec3(0.0f);
		glm::quat TargetRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		// What the grab was asked for, to hold the body again when it is rebuilt: the grabbed point in the body's space, the
		// force asked (0: from the body's weight) and whether it holds the rotation.
		b3Vec3 LocalPoint = { 0.0f, 0.0f, 0.0f };
		float MaxForce = 0.0f;
		bool HoldRotation = false;
		// Its body was destroyed (rebuilt or gone): it holds the body again after the round of changes, or ends.
		bool Detached = false;
	};

	// A break waiting for PhysicsWorld::TakeJointBreakEvents, with the joint entity it is sorted by.
	struct PendingJointBreak
	{
		entt::entity Joint = entt::null;
		JointBreakEvent Event;
	};

	// The joints of a world (PhysicsWorldData::Joints). Nothing here is touched by a step unless the world has joints or grabs.
	struct JointWorldData
	{
		std::map<entt::entity, JointRecord> Records;
		// The entities a joint names or resolved to as its bodies -> the joints: a body built or rebuilt there refreshes them.
		std::unordered_map<UUID, std::vector<entt::entity>> BodyJoints;
		std::vector<JointSlot> Slots; // Per box3d joint index
		ChangeList Changes;           // Joints to refresh (component changes, bodies built, re-anchors)
		ChangeList Edits;             // Joints whose component changed: a broken joint is made again
		ChangeList ScopeChanges;      // Hierarchy and activity changes: the joints in their subtrees are refreshed
		b3BodyId WorldAnchor = b3_nullBodyId; // A static body without shapes at the origin: body A of joints to the world
		std::map<PhysicsGrabID, GrabRecord> Grabs;
		PhysicsGrabID NextGrab = 1;
		bool HasDetachedGrabs = false; // Some grab's body was destroyed in this round of changes
		std::vector<PendingJointBreak> PendingBreaks; // Queued by the steps and BreakJoint, taken by PhysicsWorld::TakeJointBreakEvents
		uint64_t Creations = 0;  // box3d joints made since the world was created
		uint64_t InPlaceEdits = 0; // Component edits applied to a box3d joint without making it again
		std::vector<entt::entity> Scratch;
		std::vector<entt::entity> EditScratch;
		std::vector<entt::entity> ScopeScratch;
		std::vector<entt::entity> ScopeStack;
		std::vector<entt::entity> BreakScratch;
		std::vector<b3JointId> JointScratch;
	};

	struct PhysicsWorldData
	{
		PhysicsWorldData(Scene& scene, const PhysicsSettings& settings)
			: OwnerScene(&scene), Settings(settings), Tasks(&TaskCounters)
		{
		}

		PhysicsRuntimeReference Runtime; // First member: box3d's hooks are installed before anything else uses box3d
		Scene* OwnerScene = nullptr;
		PhysicsSettings Settings;
		PhysicsTaskCounters TaskCounters;
		PhysicsTaskSystem Tasks;  // Outlives the box3d world, which calls it during steps
		b3WorldId World = b3_nullWorldId;
		bool HasStepped = false;  // A box3d step ran: static shapes created from now on must find their pairs themselves
		std::unordered_map<BoxHullKey, Scope<b3BoxHull>, BoxHullKeyHash> BoxHulls; // See GetBoxHull
		Scope<CharacterControllerSet> Characters; // Destroyed (with its presence bodies) before the box3d world it uses
		std::vector<CharacterBodyChange> CharacterChanges;            // Scratch of ApplyCharacterChanges
		CharacterStepOutput CharacterStep;                            // Scratch of StepCharacters

		// Ordered: per-step processing is deterministic. Records are created only by EmplaceRecord and removed only by
		// EraseRecord (or cleared together with RecordIndex and RecordOverflow, as Clear does), never through the map itself:
		// the index below points into its nodes, so a direct erase would leave FindRecord a dangling record, and a direct
		// insert a record FindRecord does not find. Debug and Release builds check the counts (CheckRecordIndex).
		std::map<entt::entity, BodyRecord> Bodies;
		// The records by entity index, for lookups (FindRecord): the map's ordered search costs a cache miss per level, and a
		// cell that loads or unloads looks up tens of thousands of records in a frame. Its nodes keep their addresses. A new
		// entity can take the index of a destroyed one whose record the same changes have not removed yet: the newer record
		// then waits in the overflow (rare, and only until it is removed).
		std::vector<RecordSlot> RecordIndex;
		std::unordered_map<entt::entity, BodyRecord*> RecordOverflow;
		size_t IndexedRecords = 0; // Records RecordIndex holds; the others are in RecordOverflow
		std::unordered_map<entt::entity, entt::entity> MergedOwners;  // Collider entity -> rigid body entity owning its body
		// Records that need attention at the next step besides the awake bodies (see NeedsPolling). Entries are dropped
		// lazily, so the list may hold records that no longer need it (or no longer exist).
		std::vector<entt::entity> PolledBodies;
		std::vector<BodySlot> BodySlots;                              // Per box3d body index, see FindBodyRecord
		std::vector<ShapeSlot> ShapeSlots;                            // Per box3d shape index, see ResolveShape
		uint32_t LiveBodies = 0;                                      // box3d bodies of records and character controllers
		// The moving bodies in the simulation, counted where they enter and leave it: records' dynamic and kinematic bodies (see
		// UpdateMovingCount) and the character controllers' presence bodies (see ApplyCharacterChanges). With box3d's awake count
		// they give the sleeping bodies in constant time; GetStats checks them against its walk in Debug builds.
		uint32_t MovingRecordBodies = 0;
		uint32_t PresenceBodies = 0;
		// Static bodies out of the simulation that box3d still holds, colliding with nothing (see ParkStaticBody): the records'
		// entities and the step each was parked at, in that order. Entries of records that came back, went or were parked again
		// since are dropped as they are reached (see DisableParkedBodies). ParkedBodies counts the records parked now.
		std::deque<std::pair<entt::entity, uint64_t>> ParkedRecords;
		uint32_t ParkedBodies = 0;
		// The bodies that were awake after the last step, and those woken or created since (see MarkAwake): what the next step
		// synchronizes besides the polled records, by body index. Listed once per stamp.
		std::vector<int32_t> AwakeBodies;
		uint64_t AwakeStamp = 1;
		// Bodies created in the current round of changes, static and moving: rounds that created bodies (see AddBatchCount).
		bool RoundCreatedStatic = false;
		bool RoundCreatedMoving = false;
		uint64_t WakeQueryCount = 0;                                  // Tree queries that woke bodies since the world was created
		uint64_t AddBatchCount = 0;                                   // Rounds of changes (per motion kind) that created bodies
		std::unordered_map<PairKey, TouchingPair, PairKeyHash> TouchingPairs;
		std::unordered_map<UUID, std::vector<PairKey>> EntityPairs;   // Touching pairs of each entity (see AddTouchingPair)
		uint64_t PairIndexOperations = 0;                             // Entries of EntityPairs written since the world was created
		uint64_t NextPairOrder = 1;
		bool TrackAll = true;                                         // See SetTrackAllContacts
		std::unordered_set<UUID> ContactInterest;                     // Entities whose contacts are wanted (see SetContactInterest)
		std::vector<UUID> SeededEntities;                             // Wanted since the last step: their touching pairs are seeded after it
		bool SeedAll = false;                                         // Tracking all contacts started: every body's pairs are seeded
		std::vector<UUID> UnwantedEntities;                           // No longer wanted: their pairs nobody wants end after the next step
		bool CheckAllWanted = false;                                  // Tracking all contacts stopped: every pair nobody wants ends
		std::vector<UUID> RecheckedEntities;                          // Rebuilt since the last step: their unconfirmed pairs end unless confirmed
		std::vector<PairKey> CharacterPairs;                          // Pairs the character controllers reported in the last step
		std::set<entt::entity> TriggerBodies;                         // Records whose shapes are sensors (seeding finds what is inside them)
		std::set<entt::entity> MeshBodies;                            // Records with MeshSources (ordered: deterministic rebuilds)
		std::set<entt::entity> WaitingMeshBodies;                     // Records with a MeshSource that waits for data or cooking
		std::unordered_map<AssetHandle, std::vector<entt::entity>> MeshUsers; // Mesh -> records whose MeshSources use it
		// The mesh provider and cook state that the MeshSources of the records were last checked against.
		uint64_t SeenMeshProviderGeneration = 0;
		uint64_t SeenMeshProviderVersion = 0;
		uint64_t SeenCompletedCooks = 0;
		std::vector<CollisionEvent> PendingEvents;
		std::vector<entt::entity> ForcedBodies;                       // Records with forces for the next step (see ApplyPendingForces)
		std::unordered_set<uint64_t> IssuedWarnings;                  // Hash of (entity, PhysicsWarning)

		// Capacities (see PhysicsWorld, "Capacities"): whether the room was sized automatically, the room the world has now,
		// the records waiting at the growth limit (BuildFailure::WaitingForSlot), the first of them since the limit was last
		// reported, and what the world needed beyond the room it was created with.
		bool AutomaticMaxBodies = false;
		bool AutomaticMaxContactConstraints = false;
		uint32_t RoomBodies = 0;
		// What box3d reserved when the world was created: the room, up to PhysicsWorld::c_MaxBodiesReservedAtCreation and
		// c_MaxContactsReservedAtCreation (or the automatic room of the scene's bodies, when that is larger).
		uint32_t LibraryRoomBodies = 0;
		uint32_t LibraryRoomContacts = 0;
		uint32_t SlotWaiterCount = 0;
		std::array<uint32_t, static_cast<size_t>(BuildFailure::Count)> FailureCounts {}; // Records per BuildFailure (see SetFailure)
		entt::entity FirstSlotWaiter = entt::null;
		ErrorThrottle SlotWaiterErrors { "Physics" };                 // One aggregated error while bodies wait for a slot
		// The records waiting for a slot, in the order they started waiting, with the ticket each got then: an entry whose
		// record has another ticket (it stopped waiting, or waits again from a later place) or no longer exists is skipped.
		// Waiting records are never polled: bodies that go (see GiveSlotsToWaiters) hand their room to them from the front.
		std::deque<std::pair<entt::entity, uint64_t>> SlotWaiters;
		uint64_t NextSlotTicket = 1;
		PhysicsCapacityDemand Demand;
		uint32_t ReservedBodies = 0;   // See PhysicsWorld::Reserve
		// What updates of the scene built, destroyed and spent applying changes (see UpdateCounters): those of the update
		// Scene::GetFrameIndex was CounterFrame in, and of the one before it.
		struct UpdateCounters
		{
			uint32_t BodiesAdded = 0;
			uint32_t BodiesRemoved = 0;
			float ChangeTime = 0.0f;
		};
		uint64_t CounterFrame = 0;
		UpdateCounters CurrentUpdate;
		UpdateCounters PreviousUpdate;
		uint32_t GrowthCount = 0;
		float LastGrowthMs = 0.0f;
		uint32_t LastGrowthFrom = 0;
		uint32_t LastGrowthTo = 0;
		bool GrewThisRound = false;
		uint64_t StepCount = 0;
		uint64_t WriteBackPass = 0;
		uint64_t SyncPass = 0;
		float LastStepTime = 0.0f;
		float LastLibraryTime = 0.0f;   // The parts of LastStepTime (see PhysicsStats)
		float LastSyncTime = 0.0f;
		float LastWriteBackTime = 0.0f;
		float LastContactTime = 0.0f;
		// The instruments of the last step (see PhysicsStats and DeveloperGuide "Physics instruments").
		bool DetailedStats = false;                                   // See PhysicsWorld::SetDetailedStats
		float LastApplyTime = 0.0f;
		float LastCheckedPairTime = 0.0f;
		float LastEventTime = 0.0f;
		float LastInstrumentTime = 0.0f;
		double TotalStepMs = 0.0;
		double TotalLibraryMs = 0.0;
		PhysicsLibraryProfile LastProfile;
		PhysicsLibraryCounters LastCounters;                          // While DetailedStats; RecycledContacts summed over the fixed step
		bool LastCountersRead = false;                                // The last step read LastCounters (DetailedStats was on for it)
		uint32_t ContactRoomGrowths = 0;
		uint32_t NextContactRoom = 0;                                 // box3d's contact room until its next growth (see CountContactGrowth)
		float LastContactGrowthStepMs = 0.0f;
		float PreviousLibraryStepMs = 0.0f;                           // The library time of the last box3d step (see CountContactGrowth)
		SettlingSums LastSettling;
		uint32_t LastSyncedBodies = 0;
		uint32_t LastCheckedPairs = 0;
		uint32_t LastPairLookups = 0;                                 // Touching pair lists the last step looked up (see CollectCheckedPairs)
		uint32_t LastWrittenBodies = 0;
		uint32_t LastOrderedSlots = 0;
		uint64_t BuildCount = 0;
		uint64_t ParallelBuildCount = 0;                              // Rounds of changes that built their bodies on the job threads
		uint64_t MeshCheckCount = 0;
		// The start of the simulation waits for meshes (see HoldForMeshes).
		bool HasStarted = false;
		bool HeldLastStep = false;
		float HeldTime = 0.0f;
		uint64_t HeldStepCount = 0;

		// Scratch buffers reused by every step, so that steps allocate nothing once they have grown.
		std::vector<entt::entity> SyncCandidates;
		std::vector<entt::entity> SyncFollowers;                      // See MarkMovedDescendants
		std::vector<entt::entity> MeshChecks;                         // Scratch of RefreshMeshBodies and HoldForMeshes
		std::vector<AssetHandle> ChangedMeshes;
		std::vector<PairKey> CheckedPairs;
		std::vector<TouchingPair> EndedPairs;
		std::vector<TouchingPair> BegunPairs;
		std::vector<b3ContactData> ContactScratch;
		std::vector<b3ShapeId> ShapeScratch;
		std::vector<std::pair<uint32_t, entt::entity>> NestedWrites;  // Depth and entity of dynamic bodies below written ones
		std::vector<PoseWrite> PoseWrites;                            // See WriteBackDynamicBodies
		std::vector<entt::entity> WrittenEntities;
		std::vector<entt::entity> WrittenParents;                     // Written bodies with children (their descendants follow)
		// Ordering scratch of the write-back: a bit per body index (grown with the slots, all clear between steps) and the
		// words of it that bits were set in during this step.
		std::vector<uint64_t> MovedBodyBits;
		std::vector<uint32_t> MovedBodyWords;
		std::vector<std::pair<entt::entity, BodyRecord*>> AwakeRecords; // See SyncEntitiesToBodies
		std::vector<Entity> VisitStack;                               // See VisitSubtree
		std::vector<entt::entity> ChangeScratch;                      // See ChangeList::TakeInto
		std::unordered_set<entt::entity> VisitedOwners;

		// A Sliced world's entities with physics components, in hierarchy order, and how many BuildSlice has handed to the
		// rounds of changes so far (see PhysicsWorld::BuildSlice).
		std::vector<entt::entity> PendingBuild;
		size_t PendingBuildIndex = 0;
		uint32_t PreparedSlices = 0; // BuildSlice calls that built bodies
		bool Built = false;

		// Recorded by registry signals, applied by ApplyPendingChanges.
		ChangeList StructureChanges; // Components added, removed or modified; entity destroyed
		ChangeList SubtreeChanges;   // Hierarchy changed: re-evaluate every physics entity of the subtree
		ChangeList ActivityChanges;
		ChangeList TransformChanges;
		ChangeList OwnerRefreshes;   // Bodies to rebuild

		JointWorldData Joints;

		// Declared last: disconnected first, before anything the handlers use is destroyed.
		std::vector<entt::scoped_connection> Connections;
	};

	template<typename Data>
	auto FindRecord(Data& data, entt::entity handle) -> decltype(&data.Bodies.begin()->second)
	{
		if (handle == entt::null)
			return nullptr;
		const size_t index = static_cast<size_t>(entt::to_entity(handle));
		if (index >= data.RecordIndex.size())
			return nullptr;
		const RecordSlot& slot = data.RecordIndex[index];
		if (slot.Handle == handle)
			return slot.Record;
		if (data.RecordOverflow.empty())
			return nullptr;
		const auto overflow = data.RecordOverflow.find(handle);
		return overflow != data.RecordOverflow.end() ? overflow->second : nullptr;
	}

	// The entity a shape belongs to as of now, or nullptr for a shape the world does not know (any more): events may name
	// shapes destroyed since, whose slots may hold other shapes now.
	inline const ShapeSlot* ResolveShape(const PhysicsWorldData& data, b3ShapeId shape)
	{
		const int64_t index = static_cast<int64_t>(shape.index1) - 1;
		if (index < 0 || static_cast<size_t>(index) >= data.ShapeSlots.size())
			return nullptr;
		const ShapeSlot& slot = data.ShapeSlots[static_cast<size_t>(index)];
		return slot.Used && slot.Generation == shape.generation ? &slot : nullptr;
	}

	// PhysicsWorld.cpp: which entities take part in the simulation, and whose body holds an entity's colliders.
	bool HasCollider(const Entity& entity);
	bool HasPhysicsComponent(const Entity& entity);
	// The entity whose body holds this entity's colliders: the entity itself if it has a rigid body, else (if it has
	// colliders) its nearest ancestor with a rigid body, or the entity itself (a static body of its own). Invalid for
	// entities without physics components.
	Entity FindBodyOwner(Entity entity);
	bool IsPendingDestroyInHierarchy(const Scene& scene, Entity entity);
	// Active in the hierarchy and not about to be destroyed: such entities take part in the simulation.
	bool IsSimulated(const Scene& scene, Entity entity);

	// PhysicsWorldJoints.cpp: the world's hooks into the joints.
	void ConnectJointSignals(PhysicsWorldData& data);
	void RegisterSceneJoints(PhysicsWorldData& data); // Lists the scene's joints for the first round of changes
	bool HasJointChanges(const PhysicsWorldData& data);
	void ApplyJointChanges(PhysicsWorldData& data); // After the bodies of a round of changes
	void OnJointBodyBuilt(PhysicsWorldData& data, UUID bodyEntity);
	void DetachJointsOf(PhysicsWorldData& data, b3BodyId body); // Before box3d destroys a body (and its joints)
	void ProcessJointEvents(PhysicsWorldData& data);              // After each box3d step
	void MoveGrabbedBodies(PhysicsWorldData& data, float timestep); // Before each box3d step
	void FillJointStats(const PhysicsWorldData& data, PhysicsJointStats& stats);

}
