#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/UUID.h"
#include "Strata/Math/AABB.h"
#include "Strata/Scene/AudioGroup.h"
#include "Strata/Scene/Entity.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Scene services: the interfaces through which the systems of a running scene use each other.
//
// A system that offers a service registers it with its scene for as long as it exists (Scene::RegisterService, in its
// constructor; Scene::UnregisterService in its destructor), so it is available from the first OnRuntimeStart of any
// system to the last OnRuntimeStop. Other systems look it up when they need it (Scene::GetService<T>) and get null when
// no running system offers it: the module is not part of the build, or its system does not run in the scene's mode
// (Simulate has no audio). So the Scripting and Audio modules use physics and audio through the Scene layer and never
// include each other's headers (the layers of StrataTests/Architecture/Layers.json).
//
// The built-in providers: PhysicsSystem offers ICollisionEventSource, IBodyMotionQuery, IBodyControl, IPhysicsQueries,
// ICharacterControl and IPhysicsCapacity; AudioSystem offers IAudioPlayback; the World module's system offers
// IWorldStreaming; the Animation module's system offers ISkinningPoses, IAnimatorControl and IAnimationEventSource (the
// editor's pose preview provides ISkinningPoses for edited scenes, where no system runs); the GameUI module's system offers
// IUIEvents and IUIControl; the VFX module's system offers IParticleControl, and PhysicsSystem ICollisionShapes (only
// while the scene runs: edited scenes have none, and their effects collide with nothing); PhysicsSystem also offers
// IJointControl; the Navigation module's system offers INavigationQueries and INavAgentControl. All services are main
// thread only, like the scene. IAudioOutput, defined here too, is an engine service
// (Core/EngineServices.h): it belongs to the process, not to a scene.
namespace Strata
{

	//////////////////////////////////////////////////////////////////////////
	// Contacts
	//////////////////////////////////////////////////////////////////////////

	enum class CollisionEventType : uint8_t
	{
		Begin = 0, // Two bodies started touching (or a body entered a trigger)
		End        // They stopped touching, or one of them was removed from the simulation while touching
	};

	// A change in the contact state of two entities (those owning the bodies). Every Begin is eventually followed by exactly
	// one End for the same pair, except when the scene stops running (the simulation is torn down without events).
	struct CollisionEvent
	{
		CollisionEventType Type = CollisionEventType::Begin;
		bool IsTrigger = false; // At least one of the bodies is a trigger (no collision response)

		// The entities involved. A handle is invalid when its entity was destroyed before the event was dispatched
		// (typical for End events caused by destruction); AID and BID always identify the entities.
		Entity A;
		Entity B;
		UUID AID = UUID::Null();
		UUID BID = UUID::Null();

		glm::vec3 Point = glm::vec3(0.0f);  // World space contact point (the last known one for End events)
		glm::vec3 Normal = glm::vec3(0.0f); // World space contact normal pointing from A towards B

		bool Involves(UUID id) const { return AID == id || BID == id; }
		// The entity on the other side of the contact from `id` (null if `id` is not involved).
		UUID GetOther(UUID id) const { return AID == id ? BID : (BID == id ? AID : UUID::Null()); }
	};

	using CollisionCallback = std::function<void(const CollisionEvent&)>;
	using CollisionListenerID = uint64_t;
	constexpr CollisionListenerID c_InvalidCollisionListener = 0;

	// Which contacts a collision listener wants.
	enum class CollisionListenerScope : uint8_t
	{
		AllEntities = 0, // Every contact of the scene (tools, tests, gameplay that watches everything)
		WatchedEntities  // Only contacts of entities someone watches (ICollisionEventSource::WatchCollisions)
	};

	// Contact events of the running simulation (PhysicsSystem).
	//
	// Keeping track of contacts costs per touching pair, so it is done only for pairs someone wants: while a listener with
	// the AllEntities scope is registered every pair is tracked, otherwise only pairs where at least one entity is watched.
	// A pair is tracked from the first step that reports it after it became wanted (so a listener added while bodies rest
	// on each other gets Begin events for those contacts once they are awake) until it ends; a pair nobody wants any more
	// ends at the next step that would have reported it.
	class ICollisionEventSource
	{
	public:
		virtual ~ICollisionEventSource() = default;

		// Events are dispatched after each simulation step, on the main thread, to the listeners in registration order;
		// listeners of the WatchedEntities scope only get the events of pairs with a watched entity (watched by anyone).
		// A listener added while events are being dispatched receives events from the next dispatch on; a removed listener
		// is not called again, even for the rest of the current dispatch. Listeners may use the whole scene and the other
		// services, including destroying entities.
		virtual CollisionListenerID AddCollisionListener(CollisionCallback callback, CollisionListenerScope scope) = 0;
		virtual bool RemoveCollisionListener(CollisionListenerID id) = 0;

		// Asks for the contacts of an entity (the one owning a body) to be tracked, for listeners of the WatchedEntities
		// scope. Watches add up: the entity is watched until each WatchCollisions has had its UnwatchCollisions. Entities
		// are named by UUID, which is never reused; watching one that has no body yet is fine (it applies once it has one).
		virtual void WatchCollisions(UUID entity) = 0;
		virtual void UnwatchCollisions(UUID entity) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Rigid bodies
	//////////////////////////////////////////////////////////////////////////

	// Reading the motion of the simulated bodies (PhysicsSystem). Entities that do not own a body in the simulation get
	// false, zero or nothing.
	class IBodyMotionQuery
	{
	public:
		virtual ~IBodyMotionQuery() = default;

		// True if the entity owns a body that is part of the simulation (an active entity with a RigidBody and colliders,
		// or a collider entity without a rigid body ancestor).
		virtual bool HasBody(Entity entity) = 0;
		virtual glm::vec3 GetLinearVelocity(Entity entity) = 0;
		virtual glm::vec3 GetAngularVelocity(Entity entity) = 0;  // Radians per second
		// The velocity of the point `worldPoint` moving with the entity's body: its linear velocity plus its angular velocity
		// about the entity's origin, crossed with the point's offset from it; nothing if the entity owns no body.
		virtual std::optional<glm::vec3> GetPointVelocity(Entity entity, const glm::vec3& worldPoint) = 0;
		virtual bool IsSleeping(Entity entity) = 0; // False for static bodies and entities without a body
		// The entity whose body moves this one: itself or its nearest ancestor with a RigidBody component; an invalid entity
		// when none has one (what moves it is not simulated).
		virtual Entity GetSimulatingBody(Entity entity) = 0;
		// Whether the entity's RigidBody is dynamic: only dynamic bodies have velocities, forces and impulses applied to them
		// (false without a RigidBody: colliders alone are static bodies).
		virtual bool IsDynamicBody(Entity entity) = 0;
	};

	// Changing the motion of the simulated bodies (PhysicsSystem). Velocities, forces and impulses act on dynamic bodies
	// only; functions return false for entities without such a body and for non-finite values.
	class IBodyControl
	{
	public:
		virtual ~IBodyControl() = default;

		virtual bool SetLinearVelocity(Entity entity, const glm::vec3& velocity) = 0;
		virtual bool SetAngularVelocity(Entity entity, const glm::vec3& velocity) = 0;
		// Forces and torques act during the next step only; impulses (linear and angular) change the velocity immediately.
		virtual bool AddForce(Entity entity, const glm::vec3& force) = 0;
		virtual bool AddForceAtPosition(Entity entity, const glm::vec3& force, const glm::vec3& worldPosition) = 0;
		virtual bool AddImpulse(Entity entity, const glm::vec3& impulse) = 0;
		virtual bool AddImpulseAtPosition(Entity entity, const glm::vec3& impulse, const glm::vec3& worldPosition) = 0;
		virtual bool AddTorque(Entity entity, const glm::vec3& torque) = 0;
		virtual bool AddAngularImpulse(Entity entity, const glm::vec3& impulse) = 0;
		// Updates the body and the entity's RigidBodyComponent::GravityScale (any simulated body).
		virtual bool SetGravityScale(Entity entity, float gravityScale) = 0;
		virtual bool WakeUp(Entity entity) = 0;
		// Moves the body and its entity instantly (any simulated body; keeping velocities and the entity's world scale).
		// False also when the entity's parent is scaled to (nearly) zero, so the pose cannot be written.
		virtual bool Teleport(Entity entity, const glm::vec3& position, const glm::quat& rotation) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Queries
	//////////////////////////////////////////////////////////////////////////

	struct RaycastHit
	{
		Entity HitEntity;
		UUID EntityID = UUID::Null();
		glm::vec3 Point = glm::vec3(0.0f);  // World space hit position
		glm::vec3 Normal = glm::vec3(0.0f); // World space surface normal at the hit
		float Distance = 0.0f;              // Distance from the ray origin along the ray direction
	};

	// Spatial queries against the simulated bodies (PhysicsSystem), as of the last step or change. Bit i of `layerMask`
	// accepts collision layer i (RigidBodyComponent::Layer); triggers are skipped unless includeTriggers is set; entities
	// pending destruction are never reported. Hits report the entity owning the body.
	class IPhysicsQueries
	{
	public:
		virtual ~IPhysicsQueries() = default;

		// The closest hit of the ray (direction need not be normalized). Rays starting inside a convex collider do not hit it.
		virtual std::optional<RaycastHit> Raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance, uint32_t layerMask,
			Entity ignoreEntity, bool includeTriggers) = 0;
		// Every body the ray hits (its closest hit), sorted by distance.
		virtual std::vector<RaycastHit> RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance, uint32_t layerMask,
			Entity ignoreEntity, bool includeTriggers) = 0;
		// The entities whose bodies overlap the sphere / oriented box, in a deterministic order.
		virtual std::vector<Entity> OverlapSphere(const glm::vec3& center, float radius, uint32_t layerMask, bool includeTriggers) = 0;
		virtual std::vector<Entity> OverlapBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation, uint32_t layerMask,
			bool includeTriggers) = 0;
		// How far `point` is across the ground (in X and Z) from the entity's solid collision, in meters (0 within it): its
		// simulated Character Controller's capsule, else the box, sphere and capsule colliders of its body (its own, and with a
		// Rigid Body those of the descendants that join it), placed as their world transforms scale and offset them and taken
		// upright. Nothing when it has none: no Character Controller and no such collider, or its body is a trigger; mesh
		// colliders are not counted. Navigation agents following a Target arrive by where they touch it
		// (NavAgentComponent::Target).
		virtual std::optional<float> FindFootprintDistance(Entity entity, const glm::vec3& point) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Character controllers
	//////////////////////////////////////////////////////////////////////////

	// Where a character controller stands, as of its last fixed step.
	enum class CharacterGroundState : uint8_t
	{
		OnGround = 0,  // On walkable ground (not steeper than its MaxSlopeDegrees)
		OnSteepGround, // Touching ground too steep to walk on: it slides down
		NotSupported,  // Touching something, but nothing below holds it (e.g. pressed against a wall)
		InAir          // Touching nothing
	};

	struct CharacterState
	{
		CharacterGroundState Ground = CharacterGroundState::InAir;
		glm::vec3 GroundNormal = glm::vec3(0.0f);   // The surface normal of what it stands on (zero in the air)
		glm::vec3 GroundVelocity = glm::vec3(0.0f); // The velocity of what it stands on (a moving platform)
		glm::vec3 Velocity = glm::vec3(0.0f);       // How fast it moved in its last fixed step, after collisions
		Entity GroundEntity;                        // The entity owning what it stands on (invalid in the air)
	};

	// The character controllers of the running simulation (PhysicsSystem): entities with an active, enabled
	// CharacterControllerComponent and no RigidBodyComponent. Functions fail (false, nothing) for other entities and for
	// non-finite values. What they set takes effect at the next fixed step.
	class ICharacterControl
	{
	public:
		virtual ~ICharacterControl() = default;

		virtual bool HasCharacterController(Entity entity) = 0;
		// The velocity (meters per second, world space) the character walks with from now on, until the next call: the
		// horizontal part moves it along the ground; the vertical part is used only while its GravityScale is 0 (flying,
		// swimming), otherwise gravity, jumps and the ground decide how it moves up and down.
		virtual bool MoveCharacter(Entity entity, const glm::vec3& velocity) = 0;
		// Makes it move up at `speed` (meters per second) at its next fixed step, on the ground or not.
		virtual bool JumpCharacter(Entity entity, float speed) = 0;
		// Moves it (and its entity) to a world position at once, keeping how it walks and dropping its vertical velocity.
		virtual bool TeleportCharacter(Entity entity, const glm::vec3& position) = 0;
		// A displacement (world space) added to its next fixed step's movement, colliding like walking: how animation root
		// motion moves a character. Displacements add up until that step.
		virtual bool AddCharacterMotion(Entity entity, const glm::vec3& displacement) = 0;
		virtual std::optional<CharacterState> GetCharacterState(Entity entity) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Audio
	//////////////////////////////////////////////////////////////////////////

	// The sounds of a playing scene (AudioSystem; Play mode only): entities with an AudioSourceComponent and one-shots.
	class IAudioPlayback
	{
	public:
		virtual ~IAudioPlayback() = default;

		// Starts or resumes the entity's source; a clip that is still loading plays once it is ready. False without an
		// active AudioSourceComponent, without a playable clip, or without audio output.
		virtual bool Play(Entity entity) = 0;
		virtual bool Pause(Entity entity) = 0;            // Keeps the position (Play resumes)
		virtual bool Stop(Entity entity) = 0;             // Rewinds
		virtual bool IsPlaying(Entity entity) = 0;        // Playing, or about to (clip still loading, scene paused)
		virtual bool Seek(Entity entity, float seconds) = 0;
		virtual float GetPlaybackPosition(Entity entity) = 0; // Seconds into the clip

		// Fire-and-forget sounds owned by the scene, without spatialization or at a world position. False for an unknown or
		// unusable clip, invalid parameters (volume >= 0 and pitch > 0, finite) or without audio output.
		virtual bool PlayOneShot(AssetHandle clip, float volume, float pitch, AudioGroup group = AudioGroup::Effects) = 0;
		virtual bool PlayOneShotAt(AssetHandle clip, const glm::vec3& position, float volume, float pitch, AudioGroup group = AudioGroup::Effects) = 0;

		// Whether the entity has an AudioSourceComponent (whether or not it is active).
		virtual bool HasSource(Entity entity) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Animation
	//////////////////////////////////////////////////////////////////////////

	// The pose of an animator's skeleton: per joint its transform relative to the animator's entity (model space).
	struct SkeletonPose
	{
		std::span<const glm::mat4> Joints; // Valid until the provider changes the pose (the next animation update)
		uint64_t Version = 0;              // Changes whenever the joints or the reach change
		// For an animator that does not compute its pose every update (WhenVisible): where what it plays takes the joints'
		// origins (model space, like the joints), and the largest scale of a joint's transform there. Renderers bound its
		// meshes with it as well as with the pose, so they find it wherever its clips take it, also while it shows an older
		// pose. Invalid (empty) for poses that are computed every update.
		AABB Reach;
		float ReachScale = 0.0f;
	};

	// An entity drawn at another world transform than the scene has (ISkinningPoses::GetRenderTransforms).
	struct RenderTransform
	{
		entt::entity Entity = entt::null;
		glm::mat4 World = glm::mat4(1.0f);
	};

	// The poses animators publish (the Animation module's system in Play mode; the editor's pose preview), which renderers
	// skin meshes with (SkinComponent): the renderer never includes the Animation module. Renderers read them in
	// RenderScene::Sync and report which animators' meshes they drew, so animators that only animate while seen
	// (AnimatorComponent::CullingMode WhenVisible) know.
	class ISkinningPoses
	{
	public:
		virtual ~ISkinningPoses() = default;

		// The current pose of the animator on `animator` (an entity with an AnimatorComponent); false while it has none (no
		// skeleton loaded yet, not evaluated yet, inactive).
		virtual bool GetPose(entt::entity animator, SkeletonPose& outPose) const = 0;
		// Changes whenever any pose changes: a renderer that saw this version has seen every pose.
		virtual uint64_t GetPosesVersion() const = 0;
		// A renderer drew (in its view or its shadows) a mesh this animator poses, or would have, had it been posed. Returns
		// whether the pose it drew is older than the animator's time (a WhenVisible animator that skipped its poses while
		// unseen): the provider poses it for the next frame, also while the scene is paused, so a renderer that must show the
		// pose of the moment (a capture) renders again then.
		virtual bool ReportVisible(entt::entity animator) = 0;

		// Entities renderers draw at other world transforms than the scene's: a provider that may not change the scene (the
		// editor's pose preview of a scene that does not play) places attachments (AttachToJointComponent), and the meshes
		// under them, at their joints this way. Valid until the provider changes them; the version changes whenever they do.
		// None by default: the animation system of a playing scene moves attachments in the scene.
		virtual std::span<const RenderTransform> GetRenderTransforms() const { return {}; }
		virtual uint64_t GetRenderTransformsVersion() const { return 0; }
	};

	// Commands and queries of the animators of a playing scene (the Animation module's system), for code that may not
	// include the module (the script host). Every function takes the entity with the AnimatorComponent and fails (false,
	// nothing, 0) for entities without one, unknown states or parameters, and wrong values; the system logs nothing, the
	// callers report misuse their way.
	class IAnimatorControl
	{
	public:
		virtual ~IAnimatorControl() = default;

		// Jumps to a state of the animator's controller (or, PlayClip, plays a clip without the controller's transitions until
		// a state is played again); CrossFade blends to the state over `seconds`. On an animation graph (a version 2
		// controller) they force a state of its state machines by name ("<machine id>/<state>" for a name several machines
		// have), from the graph's next update on; a state that plays restarts and fades in from the pose it had, and PlayClip
		// fails.
		virtual bool Play(Entity animator, std::string_view state) = 0;
		virtual bool PlayClip(Entity animator, AssetHandle clip) = 0;
		virtual bool CrossFade(Entity animator, std::string_view state, float seconds) = 0;
		// Parameters of the controller by name and type; a trigger stays set until a transition consumes it or it is reset.
		virtual bool SetFloat(Entity animator, std::string_view parameter, float value) = 0;
		virtual bool SetBool(Entity animator, std::string_view parameter, bool value) = 0;
		virtual bool SetTrigger(Entity animator, std::string_view parameter) = 0;
		virtual bool ResetTrigger(Entity animator, std::string_view parameter) = 0;
		// The parameter types only animation graphs (version 2 controllers) have; version 1 controllers refuse them (values
		// given while the controller loads wait for it, as the others do). A Vector must be finite; an ID is given by its name
		// (empty: no id). A Target is a transform (a position and a rotation in the space the node reading it takes:
		// TwoBoneIK's TargetSpace: Character or World) or, SetJointTarget, a joint of the animator's skeleton moved by an
		// offset in the joint's space; ClearTarget unsets it (nodes then fall back as they do for an unset target). Values
		// must be finite and rotations not of zero length (they are normalized); a joint the skeleton does not have is refused
		// once the skeleton is in.
		virtual bool SetVector(Entity animator, std::string_view parameter, const glm::vec3& value) = 0;
		virtual bool SetID(Entity animator, std::string_view parameter, std::string_view id) = 0;
		virtual bool SetTarget(Entity animator, std::string_view parameter, const glm::vec3& position, const glm::quat& rotation) = 0;
		virtual bool SetJointTarget(Entity animator, std::string_view parameter, std::string_view joint, const glm::vec3& offsetPosition,
			const glm::quat& offsetRotation) = 0;
		virtual bool ClearTarget(Entity animator, std::string_view parameter) = 0;
		// The animator's speed (AnimatorComponent::Speed, which the call writes).
		virtual bool SetSpeed(Entity animator, float speed) = 0;

		// The state the animator is in: the target of the latest transition or command, also one waiting for the controller to
		// load (an empty name while it plays a clip directly, or before it plays); nothing for entities without an animator.
		virtual std::optional<std::string> GetCurrentState(Entity animator) = 0;
		// How far the state is: its time over its clip's duration, counting loops.
		virtual float GetNormalizedTime(Entity animator) = 0;
		virtual bool IsInTransition(Entity animator) = 0;
		// A joint's world transform in the animator's current pose (attach things to a hand); nothing without a pose or for a
		// joint the skeleton does not have.
		virtual std::optional<glm::mat4> GetJointTransform(Entity animator, std::string_view joint) = 0;

		// Whether the entity has an AnimatorComponent.
		virtual bool HasAnimator(Entity entity) = 0;
	};

	// An event of an animation controller's state that the playhead passed (AnimationEvent): dispatched on the main thread
	// after the animators were evaluated, animator by animator, each animator's in the order they happened.
	struct AnimationEventInfo
	{
		Entity Animator;
		UUID AnimatorID = UUID::Null();
		std::string_view Name;  // Valid during the call
		std::string_view State;
		float Time = 0.0f;      // The event's time in its clip
	};

	using AnimationEventCallback = std::function<void(const AnimationEventInfo&)>;
	using AnimationEventListenerID = uint64_t;

	// The animation events of a playing scene (the Animation module's system). Listeners added while events are dispatched
	// receive the next update's; a removed one is not called again. Listeners may use the whole scene and the other services.
	class IAnimationEventSource
	{
	public:
		virtual ~IAnimationEventSource() = default;

		virtual AnimationEventListenerID AddAnimationEventListener(AnimationEventCallback callback) = 0;
		virtual bool RemoveAnimationEventListener(AnimationEventListenerID id) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Physics capacity
	//////////////////////////////////////////////////////////////////////////

	// What a running scene's physics world holds and has room for (IPhysicsCapacity). Bodies count the body slots in use:
	// every body of the world, also those of inactive entities, and character controllers' presence bodies.
	struct PhysicsCapacityInfo
	{
		uint32_t Bodies = 0;
		uint32_t MaxBodies = 0;          // The room now (it grows, see PhysicsWorld); 0 while the scene has no physics world
		uint32_t GrowthLimit = 0;        // The most bodies the world may hold; beyond it entities wait
		uint32_t WaitingForSlot = 0;     // Entities waiting for a body at the world's growth limit
		uint32_t PendingOther = 0;       // Entities waiting for a body for other reasons (a mesh loading, a degenerate transform)
		uint32_t AddedLastUpdate = 0;    // Bodies built (or rebuilt) during the scene's last update
		uint32_t RemovedLastUpdate = 0;  // Bodies destroyed during it
		uint32_t GrowthCount = 0;        // Growths of the world since it was created
		float LastGrowthMs = 0.0f;
		uint64_t ReservedBytes = 0;      // What the world's room takes (PhysicsWorld::EstimateReservedBytes)
	};

	// The capacity of a running scene's physics world (PhysicsSystem), for code that may not include the Physics module: the
	// world streamer reserves room for the cells it is about to load, the editor shows it and games log it. Cheap: no work
	// grows with the bodies.
	class IPhysicsCapacity
	{
	public:
		virtual ~IPhysicsCapacity() = default;

		virtual PhysicsCapacityInfo GetCapacityInfo() const = 0;
		// Asks for room for `bodies` bodies in all: a world with less grows its room before its next step (see
		// PhysicsWorld::Reserve).
		// The latest call counts; 0 reserves nothing.
		virtual void Reserve(uint32_t bodies) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Physics diagnostics
	//////////////////////////////////////////////////////////////////////////

	// What a running scene's physics world did in its last fixed step (IPhysicsDiagnostics): the instruments of PhysicsStats
	// that need no walk of the bodies (see there and DeveloperGuide "Physics instruments"). All zero, HasWorld false, while
	// the scene has no physics world.
	struct PhysicsStepInfo
	{
		bool HasWorld = false;
		// The step read box3d's counters (islands, contacts): detailed statistics were on for it. Otherwise they are 0, also
		// right after detailed statistics were turned on, until a step ran with them.
		bool DetailedStats = false;
		float StepMs = 0.0f;            // The last step's wall time
		float LibraryMs = 0.0f;         // box3d's own part of it
		float StrataMs = 0.0f;          // Strata's part (StepMs - LibraryMs)
		uint32_t Bodies = 0;            // Body slots in use (as IPhysicsCapacity counts them)
		uint32_t AwakeBodies = 0;
		uint32_t SleepingBodies = 0;    // Moving bodies (dynamic, kinematic, presence bodies) asleep
		uint32_t Islands = 0;
		uint32_t Contacts = 0;          // box3d's contacts, touching or not
		uint32_t AwakeContacts = 0;
		uint32_t RecycledContacts = 0;
		float MaxBodySpeed = 0.0f;      // m/s, of the dynamic bodies the step wrote back
		uint32_t SettlingBodies = 0;    // Of those, the ones faster than their sleep threshold
		float RestingJitterMm = 0.0f;   // RMS displacement of the others in the step
		uint64_t Steps = 0;
		double TotalStepMs = 0.0;       // Since the world was created
		double TotalLibraryMs = 0.0;
	};

	// The physics of a running scene as numbers, for code that may not include the Physics module (the runtime's perf log,
	// the editor's status and panels). Every call takes constant time: it reads what the world keeps as it steps.
	class IPhysicsDiagnostics
	{
	public:
		virtual ~IPhysicsDiagnostics() = default;

		virtual PhysicsStepInfo GetStepInfo() const = 0;
		// Whether box3d's counters (islands, contacts touching and recycled) are read after every step: off by default, since
		// box3d counts them together with its memory, walking every island (see PhysicsWorld::SetDetailedStats). Main thread;
		// applies from the next step, also to a world created later for the scene.
		virtual void SetDetailedStats(bool detailed) = 0;
		// Whether detailed statistics are asked for (SetDetailedStats), whether or not a step read them yet.
		virtual bool IsDetailedStats() const = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// World streaming
	//////////////////////////////////////////////////////////////////////////

	// What a world's streaming does (WorldStreamer::GetStats, IWorldStreaming): cells by state, the loads and unloads it
	// started, and the entities the cells' slices created and destroyed in the scene's last update.
	struct WorldStreamingStats
	{
		uint32_t CellsWanted = 0;    // Cells within a source's radius (or pinned)
		uint32_t CellsLoading = 0;   // Cells whose scene loads or whose entities are being created
		uint32_t CellsLoaded = 0;
		uint32_t CellsUnloading = 0;
		uint32_t CellsPinned = 0;
		uint32_t CellsFailed = 0;    // Cells whose load failed, not retried until their scene changes
		uint64_t LoadsStarted = 0;   // Since streaming started
		uint64_t UnloadsStarted = 0;
		uint32_t EntitiesCreatedLastUpdate = 0;
		uint32_t EntitiesDestroyedLastUpdate = 0;
		uint32_t EvaluatedCells = 0; // Cells the last update looked at: 0 while nothing moved or changed
		uint64_t StateVersion = 0;   // Changes whenever a cell's state does (a cell map rebuilds when it changed)
	};

	// The streaming of the world a running scene is the persistent scene of (the World module's system), for code that may
	// not include the World module: scripts prefetch cells before a teleport, games toggle layers, the editor and the perf
	// log show the streaming. Main thread.
	class IWorldStreaming
	{
	public:
		virtual ~IWorldStreaming() = default;

		// Streams the cells within `radius` of `position` on every enabled layer, at priority 100 (before the sources'), until
		// released or the scene stops: a request ID, 0 when the position or radius is no finite number (radius >= 0).
		virtual uint64_t RequestCellsAround(const glm::vec3& position, float radius) = 0;
		// False for an unknown or released request.
		virtual bool ReleaseCells(uint64_t request) = 0;
		// Whether every existing cell of every enabled layer within `radius` of `position` is loaded.
		virtual bool IsLoadedAround(const glm::vec3& position, float radius) const = 0;
		// Layers by name (WorldLayer::Name), starting from their EnabledByDefault: a disabled layer's cells unload. False, and
		// nullopt, for a name the world does not have.
		virtual bool SetLayerEnabled(std::string_view layer, bool enabled) = 0;
		virtual std::optional<bool> IsLayerEnabled(std::string_view layer) const = 0;
		virtual WorldStreamingStats GetStats() const = 0;
		// Whether the scene streams a world: its first active World component names a World asset. The service exists in every
		// running scene of an engine with the World module; the calls above fail in one that streams none.
		virtual bool IsStreaming() const = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Game UI
	//////////////////////////////////////////////////////////////////////////

	enum class UIEventType : uint8_t
	{
		Click = 0,    // A button was clicked (released over it after a press on it, or Submit while it has the focus)
		ValueChanged, // A slider's value or a toggle's state changed through input (not through code)
		FocusChanged, // A selectable gained or lost the focus
		Submit        // An input field's text was submitted (Enter, or a gamepad's Submit, while it was being edited)
	};

	// An event of a widget of the game UI (the GameUI module's system).
	struct UIEventInfo
	{
		UIEventType Type = UIEventType::Click;
		Entity Widget;
		UUID WidgetID = UUID::Null();
		Entity Target;        // The widget's EventTarget: invalid without one, or when it is the widget itself
		float Value = 0.0f;   // ValueChanged: the slider's value, or a toggle's 0 or 1
		bool Focused = false; // FocusChanged: whether the widget gained the focus
	};

	using UIEventCallback = std::function<void(const UIEventInfo&)>;
	using UIEventListenerID = uint64_t;

	// The events of the game UI's widgets while the scene plays (the GameUI module's "UI" system, which runs before the
	// scripts). Events are dispatched on the main thread during the system's update, so they arrive before the scripts'
	// OnUpdate of that frame, in the order their inputs happened: pointer, then navigation, then submit. Listeners added
	// while events are dispatched receive the next ones; a removed one is not called again. Listeners may use the whole
	// scene and the other services.
	class IUIEvents
	{
	public:
		virtual ~IUIEvents() = default;

		virtual UIEventListenerID AddUIEventListener(UIEventCallback callback) = 0;
		virtual bool RemoveUIEventListener(UIEventListenerID id) = 0;
	};

	// The game UI's elements for gameplay code (the script host), offered by the GameUI module's system while the scene plays.
	// Element functions fail (false, with the reason in outError when given) for an invalid entity or one without the
	// component they need: text needs a UIInputField (its text, cut to its character limit) or a UIText, the image a UIImage, the color either (the image's tint first), interactable
	// a UISelectable, the value a UISlider (its value, clamped and snapped like input) or a UIToggle (0 or 1; switching one on
	// switches the others of its group off). Values set here raise no UI events: events report the player's input.
	class IUIControl
	{
	public:
		virtual ~IUIControl() = default;

		virtual bool GetText(Entity element, std::string& outText, std::string* outError = nullptr) = 0;
		virtual bool SetText(Entity element, std::string_view text, std::string* outError = nullptr) = 0;
		virtual bool GetImage(Entity element, AssetHandle& outTexture, std::string* outError = nullptr) = 0;
		// A null handle draws the image's color alone; other handles must be textures.
		virtual bool SetImage(Entity element, AssetHandle texture, std::string* outError = nullptr) = 0;
		virtual bool GetColor(Entity element, glm::vec4& outColor, std::string* outError = nullptr) = 0;
		virtual bool SetColor(Entity element, const glm::vec4& color, std::string* outError = nullptr) = 0;
		virtual bool IsInteractable(Entity element, bool& outInteractable, std::string* outError = nullptr) = 0;
		virtual bool SetInteractable(Entity element, bool interactable, std::string* outError = nullptr) = 0;
		virtual bool GetValue(Entity element, float& outValue, std::string* outError = nullptr) = 0;
		virtual bool SetValue(Entity element, float value, std::string* outError = nullptr) = 0;

		// The selectable with the keyboard and gamepad focus, or an invalid entity.
		virtual Entity GetFocus() = 0;
		// Focuses an interactable selectable shown on a canvas that receives input (FocusChanged events follow), or clears the
		// focus with an invalid entity.
		virtual bool SetFocus(Entity selectable, std::string* outError = nullptr) = 0;
		// Whether the pointer is over a raycast target of a canvas that receives input (as of the UI's latest update).
		virtual bool IsPointerOverUI() = 0;
		// The UI actions (Input/UIActions.h, by index: Submit, Cancel, Up, Down, Left, Right) as of the UI's latest update;
		// false for other indices.
		virtual bool IsActionPressed(uint32_t action) = 0;
		virtual bool IsActionDown(uint32_t action) = 0;
	};

	// The engine's audio output (AudioEngine), which outlives every scene: an engine service (Core/EngineServices.h) the
	// Audio module registers, not a scene service, so it works whether or not a scene plays audio.
	class IAudioOutput
	{
	public:
		virtual ~IAudioOutput() = default;

		// The master volume, like a game's sound option: 0 silences, 1 is full volume (see AudioEngine::SetMasterVolume).
		virtual void SetMasterVolume(float volume) = 0;
		virtual float GetMasterVolume() = 0;
		// The volume of a group of sounds (their music, everything else), applied besides the master volume.
		virtual void SetGroupVolume(AudioGroup group, float volume) = 0;
		virtual float GetGroupVolume(AudioGroup group) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Particle effects
	//////////////////////////////////////////////////////////////////////////

	// An effect played without an entity (IParticleControl::PlayAt): impacts, muzzle flashes. 0 is none.
	using EffectInstanceID = uint64_t;

	// The particle effects of a running scene for gameplay code (the script host), offered by the VFX module's "Effects"
	// system. The entity functions act on an entity's ParticleSystem component and fail (false, with the reason in outError
	// when given) for an invalid entity or one without the component. Whether an effect plays and lives is answered from the
	// CPU's timings (durations, the longest lifetimes), never from the GPU, so it is exact headless too. What a call changes
	// takes effect at the next fixed step.
	class IParticleControl
	{
	public:
		virtual ~IParticleControl() = default;

		// Starts the effect, or resumes it after Pause; an effect whose asset is still loading starts once it is in.
		virtual bool Play(Entity entity, std::string* outError = nullptr) = 0;
		// Stops spawning; the particles live out their lives, or vanish at once with `clear`.
		virtual bool Stop(Entity entity, bool clear, std::string* outError = nullptr) = 0;
		// Freezes the effect's time and particles until Play.
		virtual bool Pause(Entity entity, std::string* outError = nullptr) = 0;
		// Clears the particles and plays from the start (with the start delay and prewarm).
		virtual bool Restart(Entity entity, std::string* outError = nullptr) = 0;
		// Spawns `count` particles now from the emitter of that index (-1: from every emitter), playing or not.
		virtual bool Emit(Entity entity, uint32_t count, int32_t emitter, std::string* outError = nullptr) = 0;
		// Spawning, or about to (its start delay running, its asset loading). False with the reason in outError for an invalid
		// entity or one without the component (an effect that does not play leaves outError empty).
		virtual bool IsPlaying(Entity entity, std::string* outError = nullptr) = 0;
		// Spawning, or particles still alive (outError as for IsPlaying).
		virtual bool IsAlive(Entity entity, std::string* outError = nullptr) = 0;
		// A user parameter of the effect's asset by name (Float: x; Vector3: xyz; Color: rgba).
		virtual bool SetParameter(Entity entity, std::string_view name, const glm::vec4& value, std::string* outError = nullptr) = 0;
		// Times the effect's time (and the component's SimulationSpeed); at least 0.
		virtual bool SetSimulationSpeed(Entity entity, float speed, std::string* outError = nullptr) = 0;

		// Plays a ParticleSystem asset at a world pose without an entity, once (looping effects play until stopped); 0 when it
		// cannot (not a particle system, the scene's instance limit). Its seed comes from the scene's play-at count, so a
		// play-through repeats.
		virtual EffectInstanceID PlayAt(AssetHandle effect, const glm::vec3& position, const glm::quat& rotation, float scale,
			std::string* outError = nullptr) = 0;
		// Stops a PlayAt effect as Stop does an entity's; false (with the reason) once it has ended, and for the instance of an
		// entity's component.
		virtual bool StopInstance(EffectInstanceID instance, bool clear, std::string* outError = nullptr) = 0;
		// A PlayAt effect still spawning or with particles alive (one-shots end, and their ids with them, once nothing lives).
		virtual bool IsInstanceAlive(EffectInstanceID instance) = 0;

		// Transient decals (bullet holes, footprints): a ring per scene, the oldest replaced, fading out over their last
		// fadeSeconds of `lifetime` seconds. A material asset projected along the rotation's -Y over `size` meters. A
		// provider whose renderer keeps no transient decals fails these.
		virtual bool SpawnDecal(AssetHandle material, const glm::vec3& position, const glm::quat& rotation, const glm::vec3& size, float lifetime,
			float fadeSeconds, std::string* outError = nullptr) = 0;
		virtual void ClearDecals() = 0;
	};

	enum class CollisionShapeKind : uint8_t
	{
		Sphere = 0,
		Capsule, // Along its local Y axis
		Box
	};

	// A collider's shape as particles collide with it (ICollisionShapes), in world space.
	struct CollisionShape
	{
		CollisionShapeKind Kind = CollisionShapeKind::Sphere;
		glm::vec3 Center = glm::vec3(0.0f);
		glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 HalfExtents = glm::vec3(0.0f); // Box
		float Radius = 0.0f;                     // Sphere, capsule
		float HalfHeight = 0.0f;                 // Capsule: from its center to each cap's center
		uint32_t Layer = 0;                      // Collision layer (RigidBodyComponent::Layer)
		UUID EntityID = UUID::Null();            // The entity owning the collider
		// A convex hull given as its oriented bounding box: particles collide with the box. Mesh colliders are never given
		// (the depth buffer stands in for them).
		bool Approximate = false;
		// The collider's body moves (dynamic and kinematic bodies).
		bool Moving = false;

		bool operator==(const CollisionShape&) const = default;
	};

	// The collider shapes near a region, for particle collision on the GPU: PhysicsSystem's in Play and Simulate (edited
	// scenes have no provider). Particles never push bodies.
	class ICollisionShapes
	{
	public:
		virtual ~ICollisionShapes() = default;

		// Appends to outShapes at most maxShapes shapes of the colliders on a layer `layerMask` accepts (bit i: layer i) that
		// overlap the world-space box, those whose bounds come nearest to its center first (ties by entity, then by shape: the
		// same scene gives the same list), and returns how many it appended. Triggers are left out. Called every step for
		// every colliding effect: providers keep what does not change between calls.
		virtual uint32_t GatherShapes(const glm::vec3& center, const glm::vec3& halfExtents, uint32_t layerMask, uint32_t maxShapes,
			std::vector<CollisionShape>& outShapes) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Physics joints
	//////////////////////////////////////////////////////////////////////////

	// The kinds of physics joint: one joint component of the Physics module each (Physics/PhysicsJointComponents.h).
	enum class PhysicsJointType : uint8_t
	{
		Fixed = 0, // Welds its bodies together (softly with stiffness)
		Hinge,     // Turns about the joint's local Y axis
		Slider,    // Slides along the joint's local Y axis without turning
		Ball,      // Turns about the joint's point, within a cone around local Y and a twist about it
		Distance,  // Keeps the anchors at a length: a rod, a rope or a spring
		Wheel,     // Spins about local X, with suspension (and steering) along local Y
		Motor      // Drives body B to the joint's pose and velocities on body A
	};

	// Where a physics joint is in its life.
	enum class PhysicsJointState : uint8_t
	{
		Pending = 0, // Not simulated: its bodies are not built yet, or it is invalid (physics reports the problem once)
		Active,      // Simulated
		Broken,      // Broke (or was broken) and stays broken until it is repaired, its component is edited or it is reactivated
		Disabled     // Its component is not Enabled, or its entity is inactive
	};

	// A joint as it is now (IJointControl::GetJointState). Readings come from the last step.
	struct PhysicsJointReading
	{
		PhysicsJointType Type = PhysicsJointType::Fixed;
		PhysicsJointState State = PhysicsJointState::Pending;
		Entity BodyA; // The entities owning the joint's bodies, as resolved; an invalid BodyA is the world
		Entity BodyB;
		// Its coordinate along its main axis: a hinge's angle and a ball's twist in degrees, a slider's position and a distance
		// joint's length in meters, a wheel's steering angle in degrees; 0 for fixed and motor joints.
		float Value = 0.0f;
		// How fast that coordinate changes, per second (a wheel: how fast it spins, in degrees per second).
		float Speed = 0.0f;
		glm::vec3 Force = glm::vec3(0.0f);  // The constraint's force in newtons, in world space
		glm::vec3 Torque = glm::vec3(0.0f); // The constraint's torque in newton-meters, in world space
	};

	// What drives an Active hinge or slider and what is in the drive's way (IJointControl::GetJointDrive), from the last step.
	struct PhysicsJointDrive
	{
		// Where the drive takes the coordinate, in PhysicsJointReading::Value's unit and within the joint's limits: its spring's
		// target, else the limit its motor turns it to. Empty without a drive, and for a motor without limits.
		std::optional<float> Target;
		// The entity whose collider keeps the joint at rest short of that (a wall a door stands against, the floor its edge drags
		// on): of what touches the joint's dynamic bodies, the one acting hardest against the drive, what presses before what
		// only drags. Invalid while it moves, has arrived or nothing it touches is in its way.
		Entity HeldBy;
	};

	// A joint's two frames in world space as of now: frame A moves with body A (with the world: where the joint was placed) and
	// frame B with body B; they coincide where the joint holds. Gizmos draw limits from frame A and the joint's pose from frame B.
	struct PhysicsJointFrames
	{
		glm::vec3 PositionA = glm::vec3(0.0f);
		glm::quat RotationA = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 PositionB = glm::vec3(0.0f);
		glm::quat RotationB = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	};

	// A joint broke: the reaction it had to hold went past its BreakForce or BreakTorque (or IJointControl::BreakJoint broke
	// it). Handles are invalid for entities destroyed before the dispatch; the IDs always name them.
	struct JointBreakEvent
	{
		Entity Joint;
		Entity BodyA; // Invalid for the world
		Entity BodyB;
		UUID JointID = UUID::Null();
		UUID BodyAID = UUID::Null();
		UUID BodyBID = UUID::Null();
		glm::vec3 Force = glm::vec3(0.0f);  // The constraint's force when it broke, newtons, world space
		glm::vec3 Torque = glm::vec3(0.0f); // Its torque, newton-meters
	};

	using JointBreakCallback = std::function<void(const JointBreakEvent&)>;
	using JointBreakListenerID = uint64_t;
	constexpr JointBreakListenerID c_InvalidJointBreakListener = 0;

	// A body held by IJointControl::Grab; 0 is none.
	using PhysicsGrabID = uint64_t;

	// The physics joints of the running simulation (PhysicsSystem), and grabbing bodies. Joints are entities with a joint
	// component, which physics never writes: what happens to a joint while the scene runs (it breaks, it is repaired) is the
	// simulation's state, read here. Functions fail (false, nothing) for entities without a joint component and while there is
	// no simulation.
	class IJointControl
	{
	public:
		virtual ~IJointControl() = default;

		virtual std::optional<PhysicsJointReading> GetJointState(Entity joint) = 0;
		// For a person or a tool that looks at one joint: while the joint is held it reads every contact of the joint's bodies.
		// Empty for joints without a drive.
		virtual PhysicsJointDrive GetJointDrive(Entity joint) = 0;
		// The frames of a joint that is Active or Broken (a broken joint keeps the frames it broke at).
		virtual std::optional<PhysicsJointFrames> GetJointFrames(Entity joint) = 0;
		// Breaks an Active joint as if its threshold had been passed (its JointBreakEvent follows, after the next update).
		virtual bool BreakJoint(Entity joint) = 0;
		// Creates a Broken joint again, at the joint entity's pose now; false for a joint that is not broken.
		virtual bool RepairJoint(Entity joint) = 0;

		// Break events are dispatched after each step on the main thread, in joint order, to the listeners in registration
		// order. Listeners may use the whole scene, including destroying entities.
		virtual JointBreakListenerID AddJointBreakListener(JointBreakCallback callback) = 0;
		virtual bool RemoveJointBreakListener(JointBreakListenerID id) = 0;

		// Pulls a dynamic body by the point `worldPoint` towards a target (MoveGrab), with a spring of 7.5 Hz, critically
		// damped, of at most `maxForce` newtons (0: a hundred times the body's weight) and some angular friction: box3d's way
		// to drag a body with the mouse. With holdRotation the body also turns with the target's rotation. 0 when the entity
		// owns no dynamic body in the simulation. A grab ends with ReleaseGrab, or when its body leaves the simulation.
		virtual PhysicsGrabID Grab(Entity body, const glm::vec3& worldPoint, float maxForce, bool holdRotation) = 0;
		// Moves the target (the grabbed point's place and, with holdRotation, the body's rotation) for the next step.
		virtual bool MoveGrab(PhysicsGrabID grab, const glm::vec3& position, const glm::quat& rotation) = 0;
		virtual bool ReleaseGrab(PhysicsGrabID grab) = 0;
		// Whether a grab still holds its body.
		virtual bool IsGrabbing(PhysicsGrabID grab) = 0;
	};

	//////////////////////////////////////////////////////////////////////////
	// Navigation
	//////////////////////////////////////////////////////////////////////////

	// How a path search ended.
	enum class NavPathStatus : uint8_t
	{
		Complete = 0, // The path reaches the goal
		Partial,      // The goal cannot be reached: the path ends at the reachable point nearest to it
		NoPath,       // The start or the goal is not on the navigation mesh (within the search box around it)
		NotReady,     // No navigation mesh yet (none baked, or still loading)
		Invalid       // Non-finite points
	};

	// Where a walk along the navigation mesh stopped short of its end.
	struct NavRaycastHit
	{
		glm::vec3 Position = glm::vec3(0.0f); // On the navigation mesh, where it met the edge
		glm::vec3 Normal = glm::vec3(0.0f);   // Horizontal normal of the edge it met (zero when the start is off the mesh)
		float Fraction = 0.0f;                // How far along from the start toward the end (0-1)
	};

	// Queries on the scene's navigation mesh (the NavMeshSurface's baked NavMesh asset), as running scenes see it. Points
	// snap to the mesh within a search box of 2 m across and 4 m up and down. Bit i of `areaMask` accepts area i up to 14
	// (every surface of a bake is area 0). Main thread only, like the scene.
	class INavigationQueries
	{
	public:
		virtual ~INavigationQueries() = default;

		// The corners of the shortest path along the navigation mesh (the funnel's straight path, both ends included), at most
		// c_MaxPathPoints (a longer path is cut there and is Partial). The search visits at most 2,048 polygons. A shut door (a
		// NavDoor whose Open is off) is no part of the mesh: paths go round it; when there is no other way, the path is Partial,
		// ends in front of the first shut door and outDoor, when given, receives its entity (null otherwise).
		virtual NavPathStatus FindPath(const glm::vec3& from, const glm::vec3& to, std::vector<glm::vec3>& outPoints, uint32_t areaMask = ~0u, UUID* outDoor = nullptr) = 0;
		// The point of the navigation mesh nearest to `position`, if one is within maxDistance of it (straight-line distance).
		// Any distance is cheap: the search never reaches beyond the mesh's bounds.
		virtual std::optional<glm::vec3> FindClosestPoint(const glm::vec3& position, float maxDistance) = 0;
		// Walks the navigation mesh in a straight line from `from` (snapped to it) toward `to`: where it met the mesh's edge,
		// or nothing when it got there. A start off the mesh is a hit at the start.
		virtual std::optional<NavRaycastHit> Raycast(const glm::vec3& from, const glm::vec3& to) = 0;
		// A random point of the navigation mesh reachable from `center` and within `radius` of it horizontally (the center
		// itself when the mesh around it is too small to draw one); the same seed gives the same point.
		virtual std::optional<glm::vec3> GetRandomPoint(const glm::vec3& center, float radius, uint32_t seed) = 0;
		// Whether the navigation mesh around the point is there to be queried: loaded, with a tile overlapping the circle.
		virtual bool IsReadyAround(const glm::vec3& position, float radius) = 0;

		static constexpr uint32_t c_MaxPathPoints = 256;
	};

	// Where a NavAgent is on its way.
	enum class NavAgentStatus : uint8_t
	{
		Idle = 0, // No destination
		Pending,  // Planning, or waiting for the navigation mesh (not loaded yet, or the agent is off it)
		Moving,
		Arrived,  // Within its StoppingDistance of the destination; it holds there
		NoPath,   // The destination cannot be reached (it walked as near as it could), or it got stuck
		Stopped,  // Stop: it brakes and holds, keeping the destination until Resume
		Waiting   // In front of a shut door that is the only way (NavAgentState::Door); it walks on by itself once a way opens
	};

	struct NavAgentState
	{
		NavAgentStatus Status = NavAgentStatus::Idle;
		// m/s: the velocity the crowd steers it with (for Character Controller agents, what the controller is asked to walk; a
		// wall can hold the body back from it).
		glm::vec3 Velocity = glm::vec3(0.0f);
		glm::vec3 DesiredVelocity = glm::vec3(0.0f); // m/s: where its path leads at its speed, before avoidance and acceleration
		// m along the path to the destination (0 without one); following a Target with a body, to where the agent touches it
		float RemainingDistance = 0.0f;
		glm::vec3 Destination = glm::vec3(0.0f);     // The destination on the mesh (the given one until it is planned)
		bool HasDestination = false;
		// The shut door (its NavDoor entity) in its way: it walks up to it (Moving) and waits there (Waiting). Null without one.
		UUID Door = UUID::Null();
		bool OffMesh = false;                        // It stands too far from the mesh to be placed on it: it waits (Pending) until it is near
	};

	// The scene's navigation agents (entities with an active, enabled NavAgentComponent) while it plays: the "Navigation"
	// system steers them in its fixed steps. Main thread only; false for an entity that is no agent.
	class INavAgentControl
	{
	public:
		virtual ~INavAgentControl() = default;

		virtual bool HasAgent(Entity entity) = 0;
		// Walks to a world position (snapped to the mesh), planned within the next fixed step. A Target the agent follows
		// takes over again when it moves.
		virtual bool SetDestination(Entity entity, const glm::vec3& destination) = 0;
		// Brakes and holds, keeping the destination; Resume walks on.
		virtual bool Stop(Entity entity) = 0;
		virtual bool Resume(Entity entity) = 0;
		// Moves the agent and its entity to the point of the mesh nearest a world position at once (a teleport), planning anew
		// from there. False when no mesh is near the position.
		virtual bool Warp(Entity entity, const glm::vec3& position) = 0;
		virtual std::optional<NavAgentState> GetState(Entity entity) = 0;
		// The corners of the path ahead, from the agent's position to the destination or as far as it is planned.
		virtual bool GetPath(Entity entity, std::vector<glm::vec3>& outCorners) = 0;
	};

}
