#pragma once

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstddef>
#include <cstdint>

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
		float Padding = 0.0f;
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
		uint32_t Size = 0;                    // Half floats: x (low 16 bits), y (high)
		uint32_t Rotation = 0;                // Half floats: angle (radians), angular velocity (radians per second)
		uint32_t ColorRG = 0;                 // Half floats: linear red, green
		uint32_t ColorBA = 0;                 // Half floats: blue, alpha
		uint32_t Emitter = 0;                 // Low 16 bits: its GPUEmitter index; high 16 bits: c_Particle* flags
		uint32_t RibbonPrevious = 0;          // Ribbons (cut line A): the predecessor's slot
		uint32_t RibbonPreviousSpawn = 0;     // and its spawn index (the link holds while the slot still holds it)
		float RibbonDistance = 0.0f;          // Meters along the ribbon
	};

	// GPUParticle::Emitter's flags (shifted into the high 16 bits).
	constexpr uint32_t c_ParticleCollided = 1u << 16; // Collided in the latest step
	constexpr uint32_t c_ParticleDied = 1u << 17;     // Died in the latest step (Death sub-emitter events)
	constexpr uint32_t c_ParticleEmitterMask = 0xFFFFu;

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
		uint32_t Padding = 0;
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
		SubEmitter, BurstCount, BurstProbability, SpawnRate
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
		// GPUInstance[InstanceCount] as of the latest simulated step, indexed by slot (GPUInstance::Index, which GPUEmitter::Instance
		// names): the step record's dense list scattered to its slots, InstanceCount the highest slot plus one; entries of slots
		// without a stepped instance are unused.
		nvrhi::IBuffer* Instances = nullptr;
		// glm::vec4[the step's instances * c_MaxParameters]: dense, in the step record's order (GPUInstance::ParameterBase).
		nvrhi::IBuffer* Parameters = nullptr;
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

}
