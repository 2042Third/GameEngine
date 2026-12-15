#ifndef STRATA_PARTICLE_LAYOUTS_SLANG
#define STRATA_PARTICLE_LAYOUTS_SLANG

// The particle buffers' layouts (Strata/VFX/ParticleSceneGPU.h, namespace ParticleGPU), as structured buffer elements:
// std430, every struct a multiple of 16 bytes, three-component vectors at 16-byte offsets followed by a scalar. The C++
// side is frozen and checked by static_asserts and VFX.Contract; a change to one is a change to both. Also the hash and the
// value evaluation the simulation and the renderer share with the CPU twin (ParticleGPU::ParticleHash, EvaluateValue).

#include "Include/Common.slang"

#define ST_PARTICLE_CURVE_SAMPLES 128u
#define ST_PARTICLE_MAX_PARAMETERS 8u
#define ST_PARTICLE_MAX_SUB_EMITTERS 4u
#define ST_PARTICLE_MAX_COLLISION_PLANES 8u
#define ST_PARTICLE_NO_PARAMETER 0xFFu
#define ST_PARTICLE_NO_ROW 0xFFFFu

// ValueMode
#define ST_PARTICLE_VALUE_CONSTANT    0u
#define ST_PARTICLE_VALUE_RANGE       1u
#define ST_PARTICLE_VALUE_CURVE       2u
#define ST_PARTICLE_VALUE_CURVE_RANGE 3u

// ColorMode
#define ST_PARTICLE_COLOR_CONSTANT             0u
#define ST_PARTICLE_COLOR_GRADIENT             1u
#define ST_PARTICLE_COLOR_RANDOM_FROM_GRADIENT 2u

// SimulationSpace
#define ST_PARTICLE_SPACE_WORLD 0u
#define ST_PARTICLE_SPACE_LOCAL 1u

// RenderMode
#define ST_PARTICLE_RENDER_BILLBOARD  0u
#define ST_PARTICLE_RENDER_STRETCHED  1u
#define ST_PARTICLE_RENDER_HORIZONTAL 2u
#define ST_PARTICLE_RENDER_VERTICAL   3u

// LightingMode
#define ST_PARTICLE_UNLIT 0u
#define ST_PARTICLE_LIT   1u

// GPUEmitterParams::ModuleFlags
#define ST_PARTICLE_MODULE_COLOR_OVER_LIFE (1u << 5)
#define ST_PARTICLE_MODULE_SIZE_OVER_LIFE  (1u << 6)
#define ST_PARTICLE_MODULE_FLIPBOOK        (1u << 8)

// GPUSizeOverLife::Flags
#define ST_PARTICLE_SIZE_SEPARATE_AXES 1u

// FlipbookMode and GPUFlipbook::Flags
#define ST_PARTICLE_FLIPBOOK_OVER_LIFE         0u
#define ST_PARTICLE_FLIPBOOK_FRAMES_PER_SECOND 1u
#define ST_PARTICLE_FLIPBOOK_BY_SPEED          2u
#define ST_PARTICLE_FLIPBOOK_BLEND             1u

// GPUParticle::Emitter's flags and mask; GPUEmitter::Flags
#define ST_PARTICLE_EMITTER_MASK 0xFFFFu
#define ST_PARTICLE_EMITTER_ACTIVE 1u

// RandomStream values the renderer draws
#define ST_PARTICLE_STREAM_COLOR_OVER_LIFE  25u
#define ST_PARTICLE_STREAM_ALPHA_OVER_LIFE  26u
#define ST_PARTICLE_STREAM_SIZE_OVER_LIFE   27u
#define ST_PARTICLE_STREAM_SIZE_Y_OVER_LIFE 28u
#define ST_PARTICLE_STREAM_START_FRAME      30u

struct ParticleValue
{
	uint Mode;   // ValueMode in the low byte, the parameter slot in the second
	float A;
	float B;
	uint Tables; // Curve rows: the first in the low 16 bits, the second in the high
};

struct ParticleColorValue
{
	uint Mode;
	uint Table;
	uint Parameter;
	uint Padding;
	float4 Color;
};

struct ParticleSimulation
{
	uint Space;
	uint Flags;
	float Duration;
	float Speed;
};

struct ParticleShape
{
	float4 Rotation;
	float3 Position;
	uint Shape;
	float3 Scale;
	uint Flags;
	float Radius;
	float Angle;
	float Arc;
	float Length;
	float RandomizeDirection;
	float Spherize;
	float RadiusThickness;
	float Padding;
};

struct ParticleInitial
{
	ParticleValue Lifetime;
	ParticleValue Speed;
	ParticleValue Size;
	ParticleValue SizeY;
	ParticleValue Rotation;
	ParticleValue AngularVelocity;
	ParticleValue Mass;
	uint Flags;
	uint Padding0;
	uint Padding1;
	uint Padding2;
	ParticleColorValue Color;
};

struct ParticleVelocity
{
	ParticleValue LinearX;
	ParticleValue LinearY;
	ParticleValue LinearZ;
	ParticleValue OrbitalX;
	ParticleValue OrbitalY;
	ParticleValue OrbitalZ;
	ParticleValue Radial;
	ParticleValue SpeedLimit;
	uint Space;
	float InheritVelocity;
	float Dampen;
	uint Flags;
};

struct ParticleForces
{
	ParticleValue GravityMultiplier;
	ParticleValue Drag;
	float3 Force;
	uint Space;
	uint Flags;
	uint Padding0;
	uint Padding1;
	uint Padding2;
};

struct ParticleNoise
{
	ParticleValue Strength;
	float Frequency;
	uint Octaves;
	float ScrollSpeed;
	float PositionAmount;
	uint Quality;
	uint Padding0;
	uint Padding1;
	uint Padding2;
};

struct ParticleCollision
{
	uint Flags;
	uint LayerMask;
	uint PlaneCount;
	uint PlaneWorldMask;
	float RadiusScale;
	float Friction;
	float LifetimeLoss;
	float KillBelowSpeed;
	ParticleValue Bounce;
	float4 Planes[ST_PARTICLE_MAX_COLLISION_PLANES];
};

struct ParticleColorOverLife
{
	ParticleColorValue Color;
	ParticleValue Alpha;
};

struct ParticleSizeOverLife
{
	ParticleValue Size;
	ParticleValue SizeY;
	uint Flags;
	uint Padding0;
	uint Padding1;
	uint Padding2;
};

struct ParticleRotationOverLife
{
	ParticleValue AngularVelocity;
};

struct ParticleFlipbook
{
	uint Columns;
	uint Rows;
	uint Mode;
	uint Flags;
	float Cycles;
	float FramesPerSecond;
	float SpeedMin;
	float SpeedMax;
	ParticleValue StartFrame;
};

struct ParticleSubEmitter
{
	uint Trigger;
	uint Emitter;
	uint Count;
	uint Flags;
	float Probability;
	float InheritVelocity;
	uint Padding0;
	uint Padding1;
};

struct ParticleSubEmitters
{
	uint Count;
	uint Padding0;
	uint Padding1;
	uint Padding2;
	ParticleSubEmitter Entries[ST_PARTICLE_MAX_SUB_EMITTERS];
};

struct ParticleRendererParams
{
	uint Mode;
	uint Lighting;
	uint Flags;
	int SortBias;
	float3 Albedo;
	float Blend;
	float Emission;
	float AmbientScale;
	float SoftDistance;
	float Curvature;
	float2 CameraFade;
	float2 ScreenSize;
	float2 Pivot;
	float StretchSeconds;
	float EmissionHeadroom;
};

// GPUEmitterParams (1088 bytes)
struct ParticleEmitterParams
{
	uint ModuleFlags;
	uint EmitterIndex;
	uint Padding0;
	uint Padding1;
	ParticleSimulation Simulation;
	ParticleShape Shape;
	ParticleInitial Initial;
	ParticleVelocity Velocity;
	ParticleForces Forces;
	ParticleNoise Noise;
	ParticleCollision Collision;
	ParticleColorOverLife ColorOverLife;
	ParticleSizeOverLife SizeOverLife;
	ParticleRotationOverLife RotationOverLife;
	ParticleFlipbook Flipbook;
	ParticleSubEmitters SubEmitters;
	ParticleRendererParams Renderer;
};

// GPUParticle (80 bytes)
struct Particle
{
	float3 Position;
	float Age;
	float3 PreviousPosition;
	float Lifetime;
	float3 Velocity;
	uint SpawnIndex;
	uint Size;     // Half floats x, y
	uint Rotation; // Half floats angle, angular velocity
	uint ColorRG;
	uint ColorBA;
	uint Emitter;  // Low 16 bits: the GPUEmitter index; high: flags
	uint RibbonPrevious;
	uint RibbonPreviousSpawn;
	float RibbonDistance;
};

// GPUEmitter (48 bytes)
struct ParticleEmitter
{
	uint FirstSlot;
	uint Capacity;
	uint Params;
	uint Instance;
	uint CurveBase;
	uint GradientBase;
	uint Seed;
	uint Flags;
	uint FirstChild;
	uint Padding0;
	uint Padding1;
	uint Padding2;
};

// GPUInstance (112 bytes)
struct ParticleInstance
{
	float3 Origin;
	uint Seed;
	float4 Rotation; // Quaternion (x, y, z, w)
	float3 Scale;
	float SizeScale;
	float4 Tint;
	float Brightness;
	float Time;
	float StepSeconds;
	uint Flags;
	float3 OriginShift;
	uint ParameterBase;
	float3 Velocity;
	uint Index;
};

// Whether a slot holds a particle (ParticleGPU: Lifetime 0 or Age at its lifetime is none).
bool IsParticleAlive(Particle particle)
{
	return particle.Lifetime > 0.0 && particle.Age < particle.Lifetime;
}

// ParticleGPU::PCGHash, ParticleHash and ParticleRandom, word for word.
uint ParticlePCGHash(uint value)
{
	uint state = value * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}

uint ParticleHash(uint seed, uint spawnIndex, uint stream)
{
	return ParticlePCGHash(ParticlePCGHash(ParticlePCGHash(seed) ^ spawnIndex) ^ stream);
}

float ParticleRandom(uint seed, uint spawnIndex, uint stream)
{
	return float(ParticleHash(seed, spawnIndex, stream) >> 8u) * (1.0 / 16777216.0);
}

// A quaternion (x, y, z, w) applied to a vector.
float3 RotateByQuaternion(float4 rotation, float3 value)
{
	float3 t = 2.0 * cross(rotation.xyz, value);
	return value + rotation.w * t + cross(rotation.xyz, t);
}

#endif
