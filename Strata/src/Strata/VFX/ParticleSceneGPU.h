#pragma once

#include "Strata/Core/Base.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstddef>
#include <cstdint>
#include <vector>

// The GPU layouts of particle simulation and drawing: the contract between the CPU bookkeeping (ParticleWorld, the asset's
// bake), the simulation (ParticleSceneGPU.cpp, Strata/shaders/VFX/Spawn, Update, Events) and the renderer (ParticleRenderer,
// Compact, Sort, Light, Particle.vert/frag). The layouts are frozen: every struct is a multiple of 16 bytes laid out as a
// StructuredBuffer element of the shaders' mirror (Include/Particle*.slang), checked by VFX.Contract's offset tests. A
// change to one is a change to both sides and to those tests. Docs/DeveloperGuide.md, "VFX", has the whole contract.
//
// Units: meters, seconds, radians, linear RGB; emission in nits. Positions are relative to their effect instance's origin
// (GPUInstance::Origin), which the renderer offsets from the camera in double (camera-relative space).
namespace Strata::ParticleGPU
{

	// Samples of a baked curve or gradient row. Row i holds the curve at parameters i / (c_CurveSamples - 1), and a lookup
	// interpolates linearly between the two samples around its parameter (SampleCurveRow): the GPU and the CPU twin read alike.
	constexpr uint32_t c_CurveSamples = 128;
	// Pool ranges (an emitter's capacity) are multiples of this, and start at multiples of it.
	constexpr uint32_t c_PoolAlignment = 64;
	// The most emitters an effect asset has, user parameters it declares, sub-emitter entries an emitter has, collision
	// planes and bursts an emitter has, and collider primitives a step gives an instance.
	constexpr uint32_t c_MaxEmitters = 16;
	constexpr uint32_t c_MaxParameters = 8;
	constexpr uint32_t c_MaxSubEmitters = 4;
	constexpr uint32_t c_MaxCollisionPlanes = 8;
	constexpr uint32_t c_MaxBursts = 16;
	constexpr uint32_t c_MaxCollisionPrimitives = 32;
	// No parameter (GPUValue::Mode's parameter byte, GPUColorValue::Parameter).
	constexpr uint32_t c_NoParameter = 0xFFu;
	// No table row (GPUValue::Tables halves, GPUColorValue::Table).
	constexpr uint32_t c_NoRow = 0xFFFFu;

	//////////////////////////////////////////////////////////////////////////
	// Values
	//////////////////////////////////////////////////////////////////////////

	// How a GPUValue gives a number (ParticleValueMode).
	enum class ValueMode : uint32_t
	{
		Constant = 0, // A
		Range,        // Uniform between A and B, by the particle's (or the burst's) random number of the value's stream
		Curve,        // Curve row Tables & 0xFFFF at the value's parameter (the particle's normalized age, or the emitter's
		              // normalized cycle time for values taken at spawn)
		CurveRange    // Between rows Tables & 0xFFFF and Tables >> 16 at the parameter, by the random number
	};

	// A number of a module (16 bytes): Mode's low byte is the ValueMode, its second byte the user parameter that multiplies
	// it (c_NoParameter: none; Float parameters multiply by x). Curve rows are indices into the asset's rows
	// (GPUEmitter::CurveBase adds the scene's offset). Angles are radians, rates per second.
	struct GPUValue
	{
		uint32_t Mode = 0;
		float A = 0.0f;
		float B = 0.0f;
		uint32_t Tables = c_NoRow | (c_NoRow << 16);
	};

	// How a GPUColorValue gives a color.
	enum class ColorMode : uint32_t
	{
		Constant = 0,      // Color
		Gradient,          // Gradient row Table at the value's parameter, times Color
		RandomFromGradient // Gradient row Table at the particle's random number, times Color
	};

	// A color of a module (32 bytes): linear RGB and alpha. Temperature colors are baked into gradient rows (a curve in
	// kelvin becomes a Gradient, a range a RandomFromGradient). Parameter: a Color parameter that multiplies it
	// (c_NoParameter: none).
	struct GPUColorValue
	{
		uint32_t Mode = 0;
		uint32_t Table = c_NoRow;
		uint32_t Parameter = c_NoParameter;
		uint32_t Padding = 0;
		glm::vec4 Color = glm::vec4(1.0f);
	};

	//////////////////////////////////////////////////////////////////////////
	// Emitter parameters (per emitter of an asset, baked once: ParticleSystemAsset)
	//////////////////////////////////////////////////////////////////////////

	// GPUEmitterParams::ModuleFlags: the modules an emitter has (the uber-kernel's switches). Initial and the renderer are
	// always there; Spawn is the CPU's alone.
	constexpr uint32_t c_ModuleShape = 1u << 0;
	constexpr uint32_t c_ModuleVelocity = 1u << 1;
	constexpr uint32_t c_ModuleForces = 1u << 2;
	constexpr uint32_t c_ModuleNoise = 1u << 3;
	constexpr uint32_t c_ModuleCollision = 1u << 4;
	constexpr uint32_t c_ModuleColorOverLife = 1u << 5;
	constexpr uint32_t c_ModuleSizeOverLife = 1u << 6;
	constexpr uint32_t c_ModuleRotationOverLife = 1u << 7;
	constexpr uint32_t c_ModuleFlipbook = 1u << 8;
	constexpr uint32_t c_ModuleSubEmitters = 1u << 9;

	// Simulation space (GPUSimulation::Space).
	enum class SimulationSpace : uint32_t
	{
		World = 0, // Particles stay where they were spawned when the effect moves
		// Particles move with the effect: positions and velocities in its frame, relative to its position and before its rotation
		// and scale (a particle at 0 is at the effect's position). Renderers place them by the effect's drawn pose
		// (ParticleWorld::GetDrawnPose); GPUInstance carries the step's end rotation and scale for the simulation.
		Local
	};

	// GPUSimulation::Flags.
	constexpr uint32_t c_SimulationLooping = 1u << 0;
	constexpr uint32_t c_SimulationPrewarm = 1u << 1;
	constexpr uint32_t c_SimulationChild = 1u << 2; // Spawned only by a parent's sub-emitter events

	struct GPUSimulation
	{
		uint32_t Space = 0;
		uint32_t Flags = 0;
		float Duration = 1.0f; // Seconds of a cycle
		float Speed = 1.0f;    // Times the effect's time
	};

	// Shapes (GPUShape::Shape).
	enum class ShapeType : uint32_t
	{
		Point = 0,
		Sphere,
		Hemisphere, // The +Y half
		Cone,       // Along +Y: Radius at its base, Angle its half angle, Length its height (EmitFrom Volume)
		Box,        // Scale is its size
		Circle,     // In the XZ plane, Arc radians of it
		Edge        // Along X, Length long
	};

	// GPUShape::Flags.
	constexpr uint32_t c_ShapeFromSurface = 1u << 0; // Points on the surface (else in the volume)
	constexpr uint32_t c_ShapeConeFromBase = 1u << 1; // Cones emit from their base disc (else from their volume)

	struct GPUShape
	{
		glm::vec4 Rotation = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // Quaternion (x, y, z, w) in the effect's frame
		glm::vec3 Position = glm::vec3(0.0f);
		uint32_t Shape = 0;
		glm::vec3 Scale = glm::vec3(1.0f);
		uint32_t Flags = 0;
		float Radius = 0.0f;
		float Angle = 0.0f;     // Radians
		float Arc = 0.0f;       // Radians
		float Length = 0.0f;
		float RandomizeDirection = 0.0f; // 0: the shape's direction, 1: a random one
		float Spherize = 0.0f;           // 0: the shape's direction, 1: away from its center
		float RadiusThickness = 1.0f;    // Share of the radius spawned in, from the surface in (1: the whole volume)
		float Padding = 0.0f;
	};

	// GPUInitial::Flags.
	constexpr uint32_t c_InitialSeparateAxes = 1u << 0; // SizeY sizes Y (else Size both)

	// Taken when a particle spawns: values with curves read the emitter's normalized cycle time.
	struct GPUInitial
	{
		GPUValue Lifetime;        // Seconds
		GPUValue Speed;           // Meters per second along the shape's direction
		GPUValue Size;            // Meters
		GPUValue SizeY;
		GPUValue Rotation;        // Radians
		GPUValue AngularVelocity; // Radians per second
		GPUValue Mass;            // Kilograms (drag by size, inherited velocity)
		uint32_t Flags = 0;
		uint32_t Padding[3] = {};
		GPUColorValue Color;
	};

	// GPUVelocity::Flags.
	constexpr uint32_t c_VelocityLimit = 1u << 0;

	struct GPUVelocity
	{
		GPUValue LinearX;  // Meters per second over life, in Space
		GPUValue LinearY;
		GPUValue LinearZ;
		GPUValue OrbitalX; // Radians per second around the effect's axes
		GPUValue OrbitalY;
		GPUValue OrbitalZ;
		GPUValue Radial;   // Meters per second away from the effect's center
		GPUValue SpeedLimit;
		uint32_t Space = 0;           // SimulationSpace of the linear velocity
		float InheritVelocity = 0.0f; // Share of the emitter's velocity given at spawn
		float Dampen = 0.0f;          // Share of the speed over the limit removed per step
		uint32_t Flags = 0;
	};

	// GPUForces::Flags.
	constexpr uint32_t c_ForcesDragBySize = 1u << 0;

	struct GPUForces
	{
		GPUValue GravityMultiplier;          // Of the scene's gravity (GPUStep::Gravity)
		GPUValue Drag;                       // Per second
		glm::vec3 Force = glm::vec3(0.0f);   // Meters per second squared, in Space
		uint32_t Space = 0;
		uint32_t Flags = 0;
		uint32_t Padding[3] = {};
	};

	// Noise quality (GPUNoise::Quality).
	enum class NoiseQuality : uint32_t
	{
		Low = 0, // 2D noise per axis pair
		High     // Full 3D curl noise
	};

	struct GPUNoise
	{
		GPUValue Strength;        // Meters per second squared
		float Frequency = 1.0f;   // Per meter
		uint32_t Octaves = 1;
		float ScrollSpeed = 0.0f; // Of the noise field, per second of the effect's time
		float PositionAmount = 0.0f; // Share applied to the position directly (meters) rather than as a force
		uint32_t Quality = 0;
		uint32_t Padding[3] = {};
	};

	// GPUCollision::Flags.
	constexpr uint32_t c_CollisionPlanes = 1u << 0;
	constexpr uint32_t c_CollisionPrimitives = 1u << 1;
	constexpr uint32_t c_CollisionKill = 1u << 2; // Particles die on their first collision

	struct GPUCollision
	{
		uint32_t Flags = 0;
		uint32_t LayerMask = 0xFFFFFFFFu; // Collider primitives' layers it collides with
		uint32_t PlaneCount = 0;
		uint32_t PlaneWorldMask = 0;      // Bit i: plane i is in world space (else in the effect's frame)
		float RadiusScale = 1.0f;         // A particle's collision radius is its size times this, halved
		float Friction = 0.0f;            // Share of the tangential speed lost per collision
		float LifetimeLoss = 0.0f;        // Share of the lifetime lost per collision
		float KillBelowSpeed = 0.0f;      // Meters per second: slower particles die after colliding
		GPUValue Bounce;                  // Share of the normal speed kept
		glm::vec4 Planes[c_MaxCollisionPlanes] = {}; // Normal (xyz, unit) and offset (w): points p with dot(n, p) + w >= 0 are outside
	};

	struct GPUColorOverLife
	{
		GPUColorValue Color; // Over the normalized age, times the initial color
		GPUValue Alpha;      // Over the normalized age, times the color's alpha
	};

	// GPUSizeOverLife::Flags.
	constexpr uint32_t c_SizeSeparateAxes = 1u << 0;

	struct GPUSizeOverLife
	{
		GPUValue Size; // Over the normalized age, times the initial size
		GPUValue SizeY;
		uint32_t Flags = 0;
		uint32_t Padding[3] = {};
	};

	struct GPURotationOverLife
	{
		GPUValue AngularVelocity; // Radians per second over the normalized age, added to the initial one
	};

	// Flipbook frame selection (GPUFlipbook::Mode).
	enum class FlipbookMode : uint32_t
	{
		OverLife = 0,    // Cycles times through the frames over the particle's life
		FramesPerSecond, // At FramesPerSecond, looping
		BySpeed          // From the first frame at SpeedMin to the last at SpeedMax
	};

	// GPUFlipbook::Flags.
	constexpr uint32_t c_FlipbookBlend = 1u << 0; // Blends a frame into the next

	struct GPUFlipbook
	{
		uint32_t Columns = 1;
		uint32_t Rows = 1;
		uint32_t Mode = 0;
		uint32_t Flags = 0;
		float Cycles = 1.0f;
		float FramesPerSecond = 30.0f;
		float SpeedMin = 0.0f;
		float SpeedMax = 1.0f;
		GPUValue StartFrame; // Frame index (fractions blend) added at spawn
	};

	// When a sub-emitter entry spawns (GPUSubEmitter::Trigger).
	enum class SubEmitterTrigger : uint32_t
	{
		Birth = 0, // In the step the parent particle spawned
		Death      // In the step the parent particle died
	};

	// GPUSubEmitter::Flags: what children take from their parent particle.
	constexpr uint32_t c_InheritColor = 1u << 0;
	constexpr uint32_t c_InheritSize = 1u << 1;
	constexpr uint32_t c_InheritRotation = 1u << 2;

	struct GPUSubEmitter
	{
		uint32_t Trigger = 0;
		uint32_t Emitter = 0;   // The child: index of an emitter of the same asset
		uint32_t Count = 1;     // Children per event
		uint32_t Flags = 0;
		float Probability = 1.0f;
		float InheritVelocity = 0.0f; // Share of the parent's velocity
		uint32_t Padding[2] = {};
	};

	struct GPUSubEmitters
	{
		uint32_t Count = 0;
		uint32_t Padding[3] = {};
		GPUSubEmitter Entries[c_MaxSubEmitters];
	};

	// How quads are built (GPURenderer::Mode).
	enum class RenderMode : uint32_t
	{
		Billboard = 0, // Facing the camera
		Stretched,     // Along the screen-space velocity: speed times StretchSeconds long, at least the size
		Horizontal,    // In the XZ plane
		Vertical       // Upright, facing the camera around Y
	};

	// How particles are lit (GPURenderer::Lighting).
	enum class LightingMode : uint32_t
	{
		Unlit = 0, // Emission only
		Lit        // Albedo lit per particle (ambient, sun, local lights) plus emission
	};

	// GPURenderer::Flags.
	constexpr uint32_t c_RendererNormalMap = 1u << 0; // The emitter has a normal map
	constexpr uint32_t c_RendererPuff = 1u << 1;      // Without a texture it draws a puff, not a round dot (Renderer's Shape)

	struct GPURenderer
	{
		uint32_t Mode = 0;
		uint32_t Lighting = 0;
		uint32_t Flags = 0;
		int32_t SortBias = 0;                  // Higher draws later (in front) among equal depths
		glm::vec3 Albedo = glm::vec3(0.5f);    // Lit particles' diffuse reflectance (linear)
		float Blend = 0.0f;                    // 0: alpha blending, 1: additive (premultiplied)
		float Emission = 0.0f;                 // Nits times the particle's color and texture
		float AmbientScale = 1.0f;
		float SoftDistance = 0.3f;             // Meters of the fade against the scene depth (0: none)
		float Curvature = 0.5f;                // Of the sphere normal of lit quads (0: flat)
		glm::vec2 CameraFade = glm::vec2(0.3f, 1.0f); // Meters from the camera: invisible at x, whole from y
		glm::vec2 ScreenSize = glm::vec2(0.0f, 0.5f); // Smallest and largest size, shares of the viewport's height
		glm::vec2 Pivot = glm::vec2(0.0f);     // Of the quad's center, in sizes
		float StretchSeconds = 0.0f;           // Stretched quads' length per speed (0: the camera's shutter or 1/48 s)
		// Stops above the frame's middle gray where the emission starts to roll off (Particle.vert's RollOffEmission; the
		// Renderer module's EmissionHeadroom while RollOffEmission is on); 0: never.
		float EmissionHeadroom = 0.0f;
	};

	// One emitter's baked parameters (ParticleSystemAsset bakes them; the scene's table holds those of every loaded asset).
	struct GPUEmitterParams
	{
		uint32_t ModuleFlags = 0;
		uint32_t EmitterIndex = 0; // In its asset
		uint32_t Padding[2] = {};
		GPUSimulation Simulation;
		GPUShape Shape;
		GPUInitial Initial;
		GPUVelocity Velocity;
		GPUForces Forces;
		GPUNoise Noise;
		GPUCollision Collision;
		GPUColorOverLife ColorOverLife;
		GPUSizeOverLife SizeOverLife;
		GPURotationOverLife RotationOverLife;
		GPUFlipbook Flipbook;
		GPUSubEmitters SubEmitters;
		GPURenderer Renderer;
	};

	//////////////////////////////////////////////////////////////////////////
	// The scene's tables (ParticleWorld keeps them; the simulation uploads them)
	//////////////////////////////////////////////////////////////////////////

	// A particle of the scene's pool (80 bytes). Slot i of an emitter's range holds its spawn indices i, i + capacity, ...
	// A slot holds no particle while Lifetime is 0 or Age >= Lifetime.
	struct GPUParticle
	{
		glm::vec3 Position = glm::vec3(0.0f); // Relative to the instance origin (world space emitters), or in the effect's frame
		float Age = 0.0f;                     // Seconds
		glm::vec3 PreviousPosition = glm::vec3(0.0f); // Before the latest step: drawn at mix(PreviousPosition, Position, step alpha)
		float Lifetime = 0.0f;                // Seconds
		glm::vec3 Velocity = glm::vec3(0.0f); // Meters per second
		uint32_t SpawnIndex = 0;              // Its emitter's spawn count when it spawned (low 32 bits)
		// Its base size and color: what it spawned with (the Initial module's, or its parent's where a sub-emitter
		// inherits). The modules over life multiply them by the normalized age when they are read (ParticleMath's
		// GetParticleSize and GetParticleColor, Include/ParticleMath.slang's twins), so drawing at an interpolated age stays
		// smooth; SizeScale, Tint and Brightness of the instance apply when drawn.
		uint32_t Size = 0;                    // Half floats: x (low 16 bits), y (high), meters
		// Half floats: its angle now (radians in [0, 2 pi), ParticleMath::GetParticleAngle) and the angle it started with
		uint32_t Rotation = 0;
		uint32_t ColorRG = 0;                 // Half floats: linear red, green
		uint32_t ColorBA = 0;                 // Half floats: blue, alpha
		uint32_t Emitter = 0;                 // Low 16 bits: its GPUEmitter index; high 16 bits: c_Particle* flags
		uint32_t RibbonPrevious = 0;          // Ribbons (cut line A): the predecessor's slot
		uint32_t RibbonPreviousSpawn = 0;     // and its spawn index (the link holds while the slot still holds it)
		float RibbonDistance = 0.0f;          // Meters along the ribbon
	};

	// GPUParticle::Emitter's flags (bits 16 to 19) and the spawn's position in its emitter's cycle (bits 20 to 31, a fraction
	// of 4095: values with curves over the cycle read it again after the spawn, as the Initial module's Mass does).
	constexpr uint32_t c_ParticleCollided = 1u << 16; // Collided in the latest step
	constexpr uint32_t c_ParticleDied = 1u << 17;     // Died in the latest step (Death sub-emitter events)
	// Birth sub-emitter events fire in the step after their parent spawned (its first update), so that each step's events
	// come before its spawns, which may reuse the slots of particles that died in it.
	constexpr uint32_t c_ParticleBorn = 1u << 18;     // Spawned in the step before the latest (Birth sub-emitter events)
	constexpr uint32_t c_ParticleSpawned = 1u << 19;  // Spawned in the latest step
	constexpr uint32_t c_ParticleEmitterMask = 0xFFFFu;
	constexpr uint32_t c_ParticleFlagMask = 0xF0000u;
	constexpr uint32_t c_ParticleCycleShift = 20;
	constexpr uint32_t c_ParticleCycleMax = 0xFFFu;

	// GPUEmitter::Flags.
	constexpr uint32_t c_EmitterActive = 1u << 0; // The slot holds an emitter (else free)
	constexpr uint32_t c_EmitterChild = 1u << 1;  // Spawned by events: its spawn count lives on the GPU

	// An emitter of an effect instance (an entry of the scene's emitter table, ParticleWorld::GetEmitters).
	struct GPUEmitter
	{
		uint32_t FirstSlot = 0;    // Of its range in the pool
		uint32_t Capacity = 0;     // Slots (a multiple of c_PoolAlignment)
		uint32_t Params = 0;       // Its GPUEmitterParams in the scene's parameter table
		uint32_t Instance = 0;     // Its GPUInstance
		uint32_t CurveBase = 0;    // Row of its asset's first curve row in the scene's curve table
		uint32_t GradientBase = 0; // Row of its asset's first gradient row in the scene's gradient table
		uint32_t Seed = 0;         // ParticleHash's seed: the instance's seed hashed with the emitter's index
		uint32_t Flags = 0;
		uint32_t FirstChild = 0;   // Index of its asset's first emitter's GPUEmitter (sub-emitter targets are FirstChild + index)
		uint32_t Padding[3] = {};
	};

	// A pose of an emitter in its instance's frame of reference (spawn records' start and end).
	struct GPUPose
	{
		glm::vec3 Position = glm::vec3(0.0f); // Relative to the instance origin
		float Padding0 = 0.0f;
		glm::vec4 Rotation = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // Quaternion (x, y, z, w), world space
		glm::vec3 Scale = glm::vec3(1.0f);
		float Padding1 = 0.0f;
	};

	// GPUInstance::Flags.
	constexpr uint32_t c_InstanceLocalSpace = 1u << 0; // Some emitter simulates in local space
	constexpr uint32_t c_InstanceClear = 1u << 1;      // Its particles vanish at this step's start (Stop with clear, Restart)
	constexpr uint32_t c_InstancePaused = 1u << 2;     // Its particles keep still (StepSeconds is 0)

	// An effect instance as of a step (ParticleWorld records one per simulated instance per step).
	struct GPUInstance
	{
		glm::vec3 Origin = glm::vec3(0.0f);   // World position particles are relative to
		uint32_t Seed = 0;
		glm::vec4 Rotation = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // The effect's world rotation at the step's end (local space)
		glm::vec3 Scale = glm::vec3(1.0f);    // The effect's world scale at the step's end
		float SizeScale = 1.0f;               // ParticleSystemComponent::SizeScale
		glm::vec4 Tint = glm::vec4(1.0f);     // ParticleSystemComponent::Tint (linear)
		float Brightness = 1.0f;              // Times emission
		float Time = 0.0f;                    // The effect's time at the step's end, seconds
		float StepSeconds = 0.0f;             // This step's length in the effect's time (simulation speeds applied)
		uint32_t Flags = 0;
		glm::vec3 OriginShift = glm::vec3(0.0f); // Moved Origin by this in the step: world space particles subtract it
		uint32_t ParameterBase = 0;           // First of its c_MaxParameters entries in the step's parameter table
		glm::vec3 Velocity = glm::vec3(0.0f); // The effect's world velocity over the step (inherited velocity)
		uint32_t Index = 0;                   // Its slot in the scene's instance numbering (GPUEmitter::Instance)
	};

	// Spawns of one emitter in one step (a run of consecutive spawn indices). Spawn k of Count is at fraction
	// FirstOffset + k * OffsetStep of the step (1: its end), along the emitter's path from Start to End; fractions below 0
	// are spawns before the step (prewarm and catch-up), which the simulation ages by the time they missed.
	struct GPUSpawnRecord
	{
		uint32_t Emitter = 0;    // GPUEmitter index
		uint32_t FirstSpawn = 0; // Spawn index of the first (low 32 bits: random numbers, never slots)
		uint32_t Count = 0;
		uint32_t Burst = 0;      // 1 for a burst (every spawn at FirstOffset)
		float FirstOffset = 0.0f;
		float OffsetStep = 0.0f;
		// The first's slot within its emitter's range: its 64-bit spawn index modulo GPUEmitter::Capacity. Spawn k of the record
		// takes slot FirstSlot + (FirstRingSlot + k) % Capacity, so the ring keeps its order when 32-bit indices wrap.
		uint32_t FirstRingSlot = 0;
		// The emitter's time (seconds of its own, Simulation.Speed applied) of the first spawn since its cycles began: values
		// of the Initial module with curves read them at its position in the cycle. Spawn k is OffsetStep * k * the step's
		// length in the emitter's time later (bursts: all at once).
		float CycleTime = 0.0f;
		GPUPose Start;
		GPUPose End;
	};

	// The step's constants.
	struct GPUStep
	{
		uint64_t Index = 0;      // The scene's fixed step count after it (low and high words)
		float Seconds = 0.0f;    // The scene's fixed step
		uint32_t SpawnRecords = 0;
		glm::vec3 Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
		uint32_t Instances = 0;
	};

	// The kind of a collider primitive (GPUCollisionPrimitive::Kind), as ICollisionShapes gives them.
	enum class CollisionPrimitiveKind : uint32_t
	{
		Sphere = 0,
		Capsule, // Along its rotation's Y axis
		Box
	};

	// A collider near an effect instance as of a step (at most c_MaxCollisionPrimitives an instance): what the Collision
	// module's Colliders collide with. Positions relative to the instance's origin, world axes.
	struct GPUCollisionPrimitive
	{
		glm::vec3 Center = glm::vec3(0.0f);
		uint32_t Kind = 0;
		glm::vec4 Rotation = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f); // Quaternion (x, y, z, w)
		glm::vec3 HalfExtents = glm::vec3(0.0f);                 // Box
		float Radius = 0.0f;                                     // Sphere, capsule
		float HalfHeight = 0.0f;                                 // Capsule: from its center to each cap's center
		uint32_t Layer = 0;                                      // Collision layer (GPUCollision::LayerMask's bit)
		uint32_t Padding[2] = {};
	};

	// What a step gives an instance besides its GPUInstance (the simulation's, beside each frame entry of GPUInstance).
	struct GPUInstanceStep
	{
		// World space noise is sampled at a particle's position plus this: the instance's origin less its noise anchor, which
		// stays put in the world (ParticleWorld), so the field does not follow a moving effect.
		glm::vec3 NoiseOffset = glm::vec3(0.0f);
		uint32_t FirstPrimitive = 0; // Its colliders in the step's GPUCollisionPrimitive list
		uint32_t PrimitiveCount = 0;
		uint32_t Padding[3] = {};
	};

	//////////////////////////////////////////////////////////////////////////
	// Hashing: per-particle random numbers without state
	//////////////////////////////////////////////////////////////////////////

	// Random streams (the last argument of ParticleRandom): one per value a particle draws, so that adding a module never
	// changes another's numbers.
	enum class RandomStream : uint32_t
	{
		Lifetime = 0, Speed, Size, SizeY, Rotation, AngularVelocity, Mass, Color, ShapeA, ShapeB, ShapeC, ShapeDirectionA,
		ShapeDirectionB, VelocityX, VelocityY, VelocityZ, OrbitalX, OrbitalY, OrbitalZ, Radial, SpeedLimit, GravityMultiplier,
		Drag, NoiseStrength, Bounce, ColorOverLife, AlphaOverLife, SizeOverLife, SizeYOverLife, RotationOverLife, StartFrame,
		SubEmitter, BurstCount, BurstProbability, SpawnRate, LightIntensity, LightFlicker
	};

	// PCG's output permutation of one 32-bit word (O'Neill, "PCG: A Family of Simple Fast Space-Efficient Statistically Good
	// Algorithms for Random Number Generation", the RXS-M-XS variant as Jarzynski and Olano use it for GPU hashing).
	inline uint32_t PCGHash(uint32_t value)
	{
		const uint32_t state = value * 747796405u + 2891336453u;
		const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
		return (word >> 22u) ^ word;
	}

	// The random word of (seed, spawn index, stream): seed is GPUEmitter::Seed (or a burst's emitter seed).
	inline uint32_t ParticleHash(uint32_t seed, uint32_t spawnIndex, uint32_t stream)
	{
		return PCGHash(PCGHash(PCGHash(seed) ^ spawnIndex) ^ stream);
	}

	// In [0, 1): the hash's top 24 bits.
	inline float ParticleRandom(uint32_t seed, uint32_t spawnIndex, RandomStream stream)
	{
		return static_cast<float>(ParticleHash(seed, spawnIndex, static_cast<uint32_t>(stream)) >> 8u) * (1.0f / 16777216.0f);
	}

	// A baked row (c_CurveSamples floats) at `parameter` in [0, 1] (clamped), linearly between its two nearest samples.
	inline float SampleCurveRow(const float* row, float parameter)
	{
		const float clamped = parameter > 0.0f ? (parameter < 1.0f ? parameter : 1.0f) : 0.0f;
		const float position = clamped * static_cast<float>(c_CurveSamples - 1);
		const uint32_t first = static_cast<uint32_t>(position);
		const uint32_t second = first + 1 < c_CurveSamples ? first + 1 : first;
		const float t = position - static_cast<float>(first);
		return row[first] + (row[second] - row[first]) * t;
	}

	// A value at `parameter` (normalized age, or cycle time for values taken at spawn) for the random number `random` in
	// [0, 1): curve rows are `curves` (the scene's or an asset's rows, already offset), parameter values `parameters`
	// (c_MaxParameters of them; null: none). The shaders' EvaluateValue is this, line for line.
	inline float EvaluateValue(const GPUValue& value, float parameter, float random, const float* curves, const glm::vec4* parameters)
	{
		float result = value.A;
		const uint32_t first = value.Tables & 0xFFFFu;
		const uint32_t second = value.Tables >> 16u;
		switch (static_cast<ValueMode>(value.Mode & 0xFFu))
		{
			case ValueMode::Constant:
				break;
			case ValueMode::Range:
				result = value.A + (value.B - value.A) * random;
				break;
			case ValueMode::Curve:
				result = first != c_NoRow ? SampleCurveRow(curves + first * c_CurveSamples, parameter) : 0.0f;
				break;
			case ValueMode::CurveRange:
			{
				const float low = first != c_NoRow ? SampleCurveRow(curves + first * c_CurveSamples, parameter) : 0.0f;
				const float high = second != c_NoRow ? SampleCurveRow(curves + second * c_CurveSamples, parameter) : 0.0f;
				result = low + (high - low) * random;
				break;
			}
		}
		const uint32_t slot = (value.Mode >> 8u) & 0xFFu;
		if (parameters && slot < c_MaxParameters)
			result *= parameters[slot].x;
		return result;
	}

	// The buffers of a scene's particles, as the simulation keeps them for the renderer (V1's ParticleSceneGPU fills them; a
	// test fixture can too). Every buffer is a structured buffer of the element above; counts are elements.
	struct ParticleSceneBuffers
	{
		nvrhi::IBuffer* Particles = nullptr;  // GPUParticle[PoolCapacity]
		nvrhi::IBuffer* Emitters = nullptr;   // GPUEmitter[EmitterCount]
		nvrhi::IBuffer* Params = nullptr;     // GPUEmitterParams[ParamCount]
		// GPUInstance[InstanceCount] by instance slot (GPUEmitter::Instance), each as of the latest simulated step that recorded
		// it (ParameterBase is its slot times c_MaxParameters); slots never recorded hold GPUInstance's defaults.
		nvrhi::IBuffer* Instances = nullptr;
		nvrhi::IBuffer* Parameters = nullptr; // glm::vec4[InstanceCount * c_MaxParameters]
		nvrhi::IBuffer* Curves = nullptr;     // float[CurveRows * c_CurveSamples]
		nvrhi::IBuffer* Gradients = nullptr;  // glm::vec4[GradientRows * c_CurveSamples]
		uint32_t PoolCapacity = 0;
		uint32_t EmitterCount = 0;
		uint32_t ParamCount = 0;
		uint32_t InstanceCount = 0;
		uint32_t CurveRows = 0;
		uint32_t GradientRows = 0;
		uint64_t SimulatedStep = 0; // The scene's fixed step count the particles are at
	};

	static_assert(sizeof(GPUValue) == 16);
	static_assert(sizeof(GPUColorValue) == 32);
	static_assert(sizeof(GPUSimulation) == 16);
	static_assert(sizeof(GPUShape) == 80);
	static_assert(sizeof(GPUInitial) == 160);
	static_assert(sizeof(GPUVelocity) == 144);
	static_assert(sizeof(GPUForces) == 64);
	static_assert(sizeof(GPUNoise) == 48);
	static_assert(sizeof(GPUCollision) == 176);
	static_assert(sizeof(GPUColorOverLife) == 48);
	static_assert(sizeof(GPUSizeOverLife) == 48);
	static_assert(sizeof(GPURotationOverLife) == 16);
	static_assert(sizeof(GPUFlipbook) == 48);
	static_assert(sizeof(GPUSubEmitter) == 32);
	static_assert(sizeof(GPUSubEmitters) == 144);
	static_assert(sizeof(GPURenderer) == 80);
	static_assert(sizeof(GPUEmitterParams) == 1088);
	static_assert(sizeof(GPUParticle) == 80);
	static_assert(sizeof(GPUEmitter) == 48);
	static_assert(sizeof(GPUPose) == 48);
	static_assert(sizeof(GPUInstance) == 112);
	static_assert(sizeof(GPUSpawnRecord) == 128);
	static_assert(sizeof(GPUStep) == 32);
	static_assert(sizeof(GPUCollisionPrimitive) == 64);
	static_assert(sizeof(GPUInstanceStep) == 32);

}

namespace Strata
{

	class ParticleWorld;

	namespace ParticleSimulation
	{
		class Kernels;
		class Planner;
		struct FramePlan;
	}

	// The GPU state of a world's particles (the pool, the scene's tables, the step it is at), shared by every renderer of
	// the world: four views of one scene simulate once. The first renderer of a frame that finds it behind the world calls
	// Simulate, which runs the steps the world recorded since (ParticleSimulation plans them); the others find nothing to
	// do. Main thread only.
	class ParticleSceneGPU
	{
	public:
		// The world's GPU state on `device`, made by the first that asks and released with the last reference (renderers
		// hold one while they draw the world, and drop it before the device goes).
		static Ref<ParticleSceneGPU> Acquire(nvrhi::IDevice* device, const ParticleWorld& world);

		ParticleSceneGPU(nvrhi::IDevice* device, uint64_t worldID);
		~ParticleSceneGPU();
		ParticleSceneGPU(const ParticleSceneGPU&) = delete;
		ParticleSceneGPU& operator=(const ParticleSceneGPU&) = delete;

		// Records the simulation of every step `world` recorded after GetSimulatedStep() into `commandList` (open, compute
		// allowed), each step with the emitter table it had (the plan's writes go in between), uploading the scene's rows
		// when they changed. Steps that left the world's ring before this call are caught up by one long update that first
		// clears what they cleared (their spawns are lost). A world whose steps started again (GetTimeline) is simulated
		// afresh. False when there was nothing to simulate or the kernels are missing (logged once); the buffers are valid
		// either way.
		bool Simulate(nvrhi::ICommandList* commandList, const ParticleWorld& world);

		// The buffers as of the latest Simulate (handles change when the pool or a table grows: ask every frame).
		ParticleGPU::ParticleSceneBuffers GetBuffers() const;
		uint64_t GetSimulatedStep() const { return m_SimulatedStep; }
		uint64_t GetWorldID() const { return m_WorldID; }
		// Dispatches the latest Simulate recorded (statistics and tests).
		uint32_t GetLastDispatchCount() const { return m_LastDispatches; }
		// The plan of the latest Simulate that planned (tests replay it on the CPU twin).
		const ParticleSimulation::FramePlan& GetLastPlan() const;
		// The emitter table the GPU holds as of GetSimulatedStep().
		const std::vector<ParticleGPU::GPUEmitter>& GetEmitterTable() const;

	private:
		nvrhi::BufferHandle MakeBuffer(const char* name, uint32_t stride, uint64_t count, bool writable);
		// Grows `buffer` to at least `count` elements (doubling), keeping its contents when `keep` (new elements are zero).
		bool Reserve(nvrhi::ICommandList* commandList, nvrhi::BufferHandle& buffer, uint64_t& capacity, const char* name, uint32_t stride, uint64_t count,
			bool writable, bool keep);
		template<typename T>
		bool Upload(nvrhi::ICommandList* commandList, nvrhi::BufferHandle& buffer, uint64_t& capacity, const char* name, const std::vector<T>& data);
		bool UploadRows(nvrhi::ICommandList* commandList, const ParticleWorld& world);
		// Grows the emitter table's buffer to `count` entries, keeping what it holds.
		bool ReserveEmitters(nvrhi::ICommandList* commandList, size_t count);
		// The emitter table's writes before a step: the entries and their sub-emitter counters, which start from zero.
		void WriteEmitters(nvrhi::ICommandList* commandList, const ParticleSimulation::FramePlan& plan, uint32_t step);
		// Forgets the pool and the table (the world's steps started again).
		void StartAfresh(uint64_t timeline);
		void Dispatch(nvrhi::ICommandList* commandList, nvrhi::IComputePipeline* pipeline, const void* constants, uint32_t groups);
		void Barrier(nvrhi::ICommandList* commandList);

		nvrhi::DeviceHandle m_Device;
		uint64_t m_WorldID = 0;
		Scope<ParticleSimulation::Kernels> m_Kernels;
		Scope<ParticleSimulation::Planner> m_Planner;
		bool m_ReportedMissingKernels = false;
		uint64_t m_Timeline = 0;

		// The pool and the per-emitter counters of sub-emitter children (kept across frames).
		nvrhi::BufferHandle m_Particles;
		nvrhi::BufferHandle m_Counters;
		uint64_t m_ParticleCapacity = 0;
		uint64_t m_CounterCapacity = 0;
		// The scene's emitter table (as of the simulated step) and rows (as of m_RowsVersion).
		nvrhi::BufferHandle m_Emitters;
		nvrhi::BufferHandle m_Params;
		nvrhi::BufferHandle m_Curves;
		nvrhi::BufferHandle m_Gradients;
		uint64_t m_EmitterCapacity = 0;
		uint64_t m_ParamCapacity = 0;
		uint64_t m_CurveCapacity = 0;
		uint64_t m_GradientCapacity = 0;
		uint64_t m_RowsVersion = ~0ull;
		std::vector<ParticleGPU::GPUEmitter> m_EmitterScratch; // A grown table's first upload
		std::vector<glm::uvec4> m_ZeroCounters;
		uint32_t m_EmitterCount = 0;
		uint32_t m_ParamCount = 0;
		uint32_t m_CurveRows = 0;
		uint32_t m_GradientRows = 0;
		// Instances by slot as of their latest simulated step, for the renderer.
		nvrhi::BufferHandle m_Instances;
		nvrhi::BufferHandle m_Parameters;
		uint64_t m_InstanceCapacity = 0;
		uint64_t m_ParameterCapacity = 0;
		std::vector<ParticleGPU::GPUInstance> m_InstanceMirror;
		std::vector<glm::vec4> m_ParameterMirror;
		// The frame's packed steps (ParticleSimulation::FramePlan) and the event passes' scan.
		nvrhi::BufferHandle m_FrameInstances;
		nvrhi::BufferHandle m_FrameParameters;
		nvrhi::BufferHandle m_FrameInstanceSteps;
		nvrhi::BufferHandle m_FramePrimitives;
		nvrhi::BufferHandle m_FrameSpawns;
		nvrhi::BufferHandle m_FrameWork;
		nvrhi::BufferHandle m_Scan;
		uint64_t m_FrameInstanceCapacity = 0;
		uint64_t m_FrameParameterCapacity = 0;
		uint64_t m_FrameInstanceStepCapacity = 0;
		uint64_t m_FramePrimitiveCapacity = 0;
		uint64_t m_FrameSpawnCapacity = 0;
		uint64_t m_FrameWorkCapacity = 0;
		uint64_t m_ScanCapacity = 0;
		nvrhi::BindingSetHandle m_BindingSet;
		bool m_BindingsChanged = true;
		// An event pass's scan levels (Simulate's scratch).
		struct ScanLevel
		{
			uint32_t Offset = 0;
			uint32_t Count = 0;
			uint32_t SumOffset = 0;
		};
		std::vector<ScanLevel> m_ScanLevels;

		uint64_t m_SimulatedStep = 0;
		uint32_t m_LastDispatches = 0;
	};

}
