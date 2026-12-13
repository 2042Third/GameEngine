#pragma once

#include "StrataScript/Entity.h"
#include "StrataScript/Host.h"
#include "StrataScript/Value.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

namespace Strata
{

	// A hit of a physics ray (see Physics::Raycast).
	struct RaycastHit
	{
		Entity HitEntity;                   // The entity owning the body (its RigidBody entity, also for colliders on descendants)
		glm::vec3 Point = glm::vec3(0.0f);  // World space
		glm::vec3 Normal = glm::vec3(0.0f); // Surface normal at Point
		float Distance = 0.0f;              // From the ray's origin along its direction
	};

	// A contact passed to the collision and trigger callbacks of Script.
	struct Collision
	{
		// The entity on the other side. Entities destroyed during the frame stay valid until it ends; a contact that ended
		// because the other entity was destroyed names an entity that no longer exists.
		Entity Other;
		glm::vec3 Point = glm::vec3(0.0f);  // World space (the last known one when the contact ends)
		glm::vec3 Normal = glm::vec3(0.0f); // From this script's entity towards the other
	};

	// The physics body of an entity while the scene plays: an active entity with a RigidBody component and colliders.
	// Vectors are in world space, angular values in radians. Velocities can be read from every body, but only dynamic
	// bodies accept velocities, forces and impulses; calls on other bodies or on entities without a body fail (the engine
	// logs why). Forces and torques act during the next fixed step only (apply them in OnFixedUpdate for as long as they
	// should act); impulses change the velocity at once. Body settings (type, mass, friction, layer, ...) are properties
	// of the "RigidBody" component (Entity::GetProperty/SetProperty).
	class RigidBody
	{
	public:
		explicit RigidBody(Entity entity)
			: m_Entity(entity)
		{
		}

		Entity GetEntity() const { return m_Entity; }

		// Zero when the entity has no body.
		glm::vec3 GetLinearVelocity() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(GetLinearVelocity);
			return host ? Read(host->GetLinearVelocity) : glm::vec3(0.0f);
		}

		bool SetLinearVelocity(const glm::vec3& velocity)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(SetLinearVelocity);
			return host && Apply(host->SetLinearVelocity, velocity);
		}

		// Radians per second around each world axis; zero when the entity has no body.
		glm::vec3 GetAngularVelocity() const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(GetAngularVelocity);
			return host ? Read(host->GetAngularVelocity) : glm::vec3(0.0f);
		}

		bool SetAngularVelocity(const glm::vec3& velocity)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(SetAngularVelocity);
			return host && Apply(host->SetAngularVelocity, velocity);
		}

		bool AddForce(const glm::vec3& force)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AddForce);
			return host && Apply(host->AddForce, force);
		}

		// A force acting at a world space point (it also turns the body).
		bool AddForceAtPosition(const glm::vec3& force, const glm::vec3& worldPosition)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AddForceAtPosition);
			return host && ApplyAt(host->AddForceAtPosition, force, worldPosition);
		}

		bool AddImpulse(const glm::vec3& impulse)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AddImpulse);
			return host && Apply(host->AddImpulse, impulse);
		}

		bool AddImpulseAtPosition(const glm::vec3& impulse, const glm::vec3& worldPosition)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AddImpulseAtPosition);
			return host && ApplyAt(host->AddImpulseAtPosition, impulse, worldPosition);
		}

		bool AddTorque(const glm::vec3& torque)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AddTorque);
			return host && Apply(host->AddTorque, torque);
		}

		bool AddAngularImpulse(const glm::vec3& impulse)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(AddAngularImpulse);
			return host && Apply(host->AddAngularImpulse, impulse);
		}

		// Moves the body (of any type) and its entity to a world position and rotation at once, keeping its velocities;
		// queries see it there right away. Writing the entity's transform moves the body too, but only at the next fixed
		// step. Without a rotation the body keeps its world rotation.
		bool Teleport(const glm::vec3& position, const glm::quat& rotation)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(Teleport);
			if (!host || m_Entity.GetID() == 0)
				return false;
			float abiPosition[3];
			float abiRotation[4];
			Detail::ToABIVector3(position, abiPosition);
			Detail::ToABIQuat(rotation, abiRotation);
			return host->Teleport(Detail::GetContext(), m_Entity.GetID(), abiPosition, abiRotation);
		}

		bool Teleport(const glm::vec3& position) { return Teleport(position, m_Entity.GetTransform().GetWorldRotation()); }
	private:
		using GetFunction = bool (*)(StrataScriptContext*, StrataScriptEntityID, float*);
		using ApplyFunction = bool (*)(StrataScriptContext*, StrataScriptEntityID, const float*);
		using ApplyAtFunction = bool (*)(StrataScriptContext*, StrataScriptEntityID, const float*, const float*);

		glm::vec3 Read(GetFunction function) const
		{
			float value[3] = { 0.0f, 0.0f, 0.0f };
			if (m_Entity.GetID() == 0 || !function(Detail::GetContext(), m_Entity.GetID(), value))
				return glm::vec3(0.0f);
			return Detail::FromABIVector3(value);
		}

		bool Apply(ApplyFunction function, const glm::vec3& vector)
		{
			float value[3];
			Detail::ToABIVector3(vector, value);
			return m_Entity.GetID() != 0 && function(Detail::GetContext(), m_Entity.GetID(), value);
		}

		bool ApplyAt(ApplyAtFunction function, const glm::vec3& vector, const glm::vec3& position)
		{
			float value[3];
			float point[3];
			Detail::ToABIVector3(vector, value);
			Detail::ToABIVector3(position, point);
			return m_Entity.GetID() != 0 && function(Detail::GetContext(), m_Entity.GetID(), value, point);
		}
	private:
		Entity m_Entity;
	};

	// A dynamic body held by a point (Physics::Grab): a spring of 7.5 Hz, critically damped, pulls the point towards a target
	// the script moves, as an editor's mouse drags a body, within the grab's force. Picking up and carrying things, dragging a
	// door open. A grab ends with Release, and without a word when its body is destroyed, leaves the simulation or stops being
	// dynamic, when play stops and when the module is reloaded (scripts holding a grab then pick it up again, e.g. in
	// OnReload). A default Grab holds nothing.
	class Grab
	{
	public:
		Grab() = default;

		// Made by a successful Physics::Grab and not released through this handle (it may still have ended: see MoveTo).
		bool IsValid() const { return m_ID != 0; }

		// Moves the target to a world position: where the grabbed point is pulled. False once the grab has ended: drop it.
		bool MoveTo(const glm::vec3& position) const
		{
			return Move(position, nullptr);
		}

		// Also turns the target: a grab made with holdRotation turns its body towards the rotation (others ignore it). The rotation
		// is the body's world rotation, not a turn from where it was grabbed: to carry something as it was picked up, keep
		// inverse(holder rotation) * body rotation from the grab and pass holder rotation * that offset.
		bool MoveTo(const glm::vec3& position, const glm::quat& rotation) const
		{
			float abiRotation[4];
			Detail::ToABIQuat(rotation, abiRotation);
			return Move(position, abiRotation);
		}

		// Lets go: the body keeps its velocity (add an impulse to throw it). False when the grab had ended already.
		bool Release()
		{
			const uint64_t id = m_ID;
			m_ID = 0;
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(PhysicsReleaseGrab);
			return host && id != 0 && host->PhysicsReleaseGrab(Detail::GetContext(), id);
		}
	private:
		friend class Physics;

		explicit Grab(uint64_t id)
			: m_ID(id)
		{
		}

		bool Move(const glm::vec3& position, const float* rotation) const
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(PhysicsMoveGrab);
			if (!host || m_ID == 0)
				return false;
			float abiPosition[3];
			Detail::ToABIVector3(position, abiPosition);
			return host->PhysicsMoveGrab(Detail::GetContext(), m_ID, abiPosition, rotation);
		}
	private:
		uint64_t m_ID = 0;
	};

	// Physics queries against the bodies of the scene as of the last fixed step (or RigidBody::Teleport). A layer mask
	// selects RigidBody layers (bit n: layer n). Triggers are skipped unless includeTriggers is set. Results name the
	// entity owning each body (its RigidBody entity, also for colliders on descendants).
	class Physics
	{
	public:
		static constexpr uint32_t c_AllLayers = 0xFFFFFFFFu;

		// The closest hit of a ray. The direction need not be normalized; `ignore` is skipped (e.g. the caster's own body),
		// and a ray starting inside a convex collider does not hit it.
		static std::optional<RaycastHit> Raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance = std::numeric_limits<float>::infinity(),
			uint32_t layerMask = c_AllLayers, Entity ignore = Entity(), bool includeTriggers = false)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(Raycast);
			if (!host)
				return std::nullopt;
			float abiOrigin[3];
			float abiDirection[3];
			Detail::ToABIVector3(origin, abiOrigin);
			Detail::ToABIVector3(direction, abiDirection);
			StrataScriptRaycastHit hit = {};
			if (!host->Raycast(Detail::GetContext(), abiOrigin, abiDirection, maxDistance, layerMask, ignore.GetID(), includeTriggers, &hit))
				return std::nullopt;
			return ToHit(hit);
		}

		// The closest hit on every body along the ray, sorted by distance.
		static std::vector<RaycastHit> RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance = std::numeric_limits<float>::infinity(),
			uint32_t layerMask = c_AllLayers, Entity ignore = Entity(), bool includeTriggers = false)
		{
			std::vector<RaycastHit> hits;
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(RaycastAll);
			if (!host)
				return hits;
			float abiOrigin[3];
			float abiDirection[3];
			Detail::ToABIVector3(origin, abiOrigin);
			Detail::ToABIVector3(direction, abiDirection);
			const auto read = [&](StrataScriptRaycastHit* buffer, uint32_t capacity)
			{
				return host->RaycastAll(Detail::GetContext(), abiOrigin, abiDirection, maxDistance, layerMask, ignore.GetID(), includeTriggers, buffer, capacity);
			};

			StrataScriptRaycastHit stackBuffer[16];
			constexpr uint32_t c_StackCapacity = static_cast<uint32_t>(sizeof(stackBuffer) / sizeof(stackBuffer[0]));
			uint32_t count = read(stackBuffer, c_StackCapacity);
			const StrataScriptRaycastHit* results = stackBuffer;
			std::vector<StrataScriptRaycastHit> largeBuffer;
			if (count > c_StackCapacity)
			{
				largeBuffer.resize(count);
				const uint32_t secondCount = read(largeBuffer.data(), count);
				count = secondCount < count ? secondCount : count;
				results = largeBuffer.data();
			}
			hits.reserve(count);
			for (uint32_t index = 0; index < count; index++)
				hits.push_back(ToHit(results[index]));
			return hits;
		}

		// The entities whose bodies overlap a sphere or an oriented box, in a deterministic order.
		static std::vector<Entity> OverlapSphere(const glm::vec3& center, float radius, uint32_t layerMask = c_AllLayers, bool includeTriggers = false)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(OverlapSphere);
			if (!host)
				return {};
			float abiCenter[3];
			Detail::ToABIVector3(center, abiCenter);
			return ToEntities(Detail::ReadHostIDs([&](uint64_t* buffer, uint32_t capacity)
			{
				return host->OverlapSphere(Detail::GetContext(), abiCenter, radius, layerMask, includeTriggers, buffer, capacity);
			}));
		}

		static std::vector<Entity> OverlapBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
			uint32_t layerMask = c_AllLayers, bool includeTriggers = false)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(OverlapBox);
			if (!host)
				return {};
			float abiCenter[3];
			float abiHalfExtents[3];
			float abiRotation[4];
			Detail::ToABIVector3(center, abiCenter);
			Detail::ToABIVector3(halfExtents, abiHalfExtents);
			Detail::ToABIQuat(rotation, abiRotation);
			return ToEntities(Detail::ReadHostIDs([&](uint64_t* buffer, uint32_t capacity)
			{
				return host->OverlapBox(Detail::GetContext(), abiCenter, abiHalfExtents, abiRotation, layerMask, includeTriggers, buffer, capacity);
			}));
		}

		// Collision layers: RigidBody and CharacterController layers (0 to 31) collide only when the scene's copy of the
		// project's layer matrix lets them. SetLayersCollide changes the playing scene's matrix until the next scene starts
		// (both ways; physics applies it before its next step and wakes resting bodies) and returns false for layers outside 0
		// to 31. GetLayerIndex finds a layer by the name the project gives it (ignoring case; "Layer 5" for a layer without a
		// name): its index, or -1. A mask of a layer for the
		// queries above: 1u << layer.
		static bool SetLayersCollide(uint32_t layerA, uint32_t layerB, bool collide)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(PhysicsSetLayersCollide);
			return host && host->PhysicsSetLayersCollide(Detail::GetContext(), layerA, layerB, collide);
		}

		static bool GetLayersCollide(uint32_t layerA, uint32_t layerB)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(PhysicsGetLayersCollide);
			return host && host->PhysicsGetLayersCollide(Detail::GetContext(), layerA, layerB);
		}

		static int32_t GetLayerIndex(std::string_view name)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(PhysicsGetLayerIndex);
			return host ? host->PhysicsGetLayerIndex(Detail::GetContext(), Detail::ToABIString(name)) : -1;
		}

		// Holds the dynamic body of `body` (or the body a collider child stands for) by a world point, pulling it with at most
		// maxForce newtons (0: a hundred times its weight); with holdRotation it also turns with the target's rotation
		// (Grab::MoveTo). The target starts at the point and the body's rotation. An invalid Grab, without a log, when the entity
		// owns no dynamic body in the simulation (a wall, the floor, a kinematic platform: an answer, as a raycast's miss is); the
		// engine logs a bad point or force.
		static Strata::Grab Grab(Entity body, const glm::vec3& worldPoint, float maxForce = 0.0f, bool holdRotation = false)
		{
			const StrataScriptHostAPI* host = ST_SCRIPT_DETAIL_HOST_WITH(PhysicsGrab);
			if (!host || body.GetID() == 0)
				return Strata::Grab();
			float abiPoint[3];
			Detail::ToABIVector3(worldPoint, abiPoint);
			return Strata::Grab(host->PhysicsGrab(Detail::GetContext(), body.GetID(), abiPoint, maxForce, holdRotation));
		}
	private:
		static RaycastHit ToHit(const StrataScriptRaycastHit& hit)
		{
			RaycastHit result;
			result.HitEntity = Entity(hit.Entity);
			result.Point = Detail::FromABIVector3(hit.Point);
			result.Normal = Detail::FromABIVector3(hit.Normal);
			result.Distance = hit.Distance;
			return result;
		}

		static std::vector<Entity> ToEntities(const std::vector<uint64_t>& ids)
		{
			std::vector<Entity> entities;
			entities.reserve(ids.size());
			for (uint64_t id : ids)
				entities.emplace_back(id);
			return entities;
		}
	};

	inline RigidBody Entity::GetRigidBody() const
	{
		return RigidBody(*this);
	}

}
