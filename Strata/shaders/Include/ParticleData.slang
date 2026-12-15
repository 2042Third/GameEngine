#ifndef STRATA_PARTICLEDATA_SLANG
#define STRATA_PARTICLEDATA_SLANG

// The particle layouts of Strata/src/Strata/VFX/ParticleSceneGPU.h (structured buffers, std430: the C++ structs' bytes),
// their constants, and the stateless random numbers and value evaluation every particle kernel shares. A change there is a
// change here (VFX.Contract checks the C++ side's sizes and offsets; GPU.VFX.Simulation reads these back).

static const uint c_CurveSamples = 128u;
static const uint c_MaxParameters = 8u;
static const uint c_MaxSubEmitters = 4u;
static const uint c_MaxCollisionPlanes = 8u;
static const uint c_NoParameter = 0xFFu;
static const uint c_NoRow = 0xFFFFu;

// ValueMode, ColorMode, SimulationSpace, ShapeType, NoiseQuality, SubEmitterTrigger, CollisionPrimitiveKind.
static const uint c_ValueConstant = 0u;
static const uint c_ValueRange = 1u;
static const uint c_ValueCurve = 2u;
static const uint c_ValueCurveRange = 3u;
static const uint c_ColorGradient = 1u;
static const uint c_ColorRandomFromGradient = 2u;
static const uint c_SpaceLocal = 1u;
static const uint c_ShapePoint = 0u;
static const uint c_ShapeSphere = 1u;
static const uint c_ShapeHemisphere = 2u;
static const uint c_ShapeCone = 3u;
static const uint c_ShapeBox = 4u;
static const uint c_ShapeCircle = 5u;
static const uint c_ShapeEdge = 6u;
static const uint c_NoiseHigh = 1u;
static const uint c_TriggerBirth = 0u;
static const uint c_PrimitiveSphere = 0u;
static const uint c_PrimitiveCapsule = 1u;
static const uint c_PrimitiveBox = 2u;

// Module and option flags.
static const uint c_ModuleShape = 1u << 0;
static const uint c_ModuleVelocity = 1u << 1;
static const uint c_ModuleForces = 1u << 2;
static const uint c_ModuleNoise = 1u << 3;
static const uint c_ModuleCollision = 1u << 4;
static const uint c_ModuleColorOverLife = 1u << 5;
static const uint c_ModuleSizeOverLife = 1u << 6;
static const uint c_ModuleRotationOverLife = 1u << 7;
static const uint c_ModuleSubEmitters = 1u << 9;
static const uint c_SimulationLooping = 1u << 0;
static const uint c_ShapeFromSurface = 1u << 0;
static const uint c_ShapeConeFromBase = 1u << 1;
static const uint c_InitialSeparateAxes = 1u << 0;
static const uint c_VelocityLimit = 1u << 0;
static const uint c_ForcesDragBySize = 1u << 0;
static const uint c_CollisionPlanes = 1u << 0;
static const uint c_CollisionPrimitives = 1u << 1;
static const uint c_CollisionKill = 1u << 2;
static const uint c_SizeSeparateAxes = 1u << 0;
static const uint c_InheritColor = 1u << 0;
static const uint c_InheritSize = 1u << 1;
static const uint c_InheritRotation = 1u << 2;

// GPUParticle::Emitter's index, flags and cycle position.
static const uint c_ParticleCollided = 1u << 16;
static const uint c_ParticleDied = 1u << 17;
static const uint c_ParticleBorn = 1u << 18;
static const uint c_ParticleSpawned = 1u << 19;
static const uint c_ParticleEmitterMask = 0xFFFFu;
static const uint c_ParticleFlagMask = 0xF0000u;
static const uint c_ParticleCycleShift = 20u;
static const uint c_ParticleCycleMax = 0xFFFu;

static const uint c_EmitterActive = 1u << 0;
static const uint c_InstanceClear = 1u << 1;

// RandomStream.
static const uint c_StreamLifetime = 0u;
static const uint c_StreamSpeed = 1u;
static const uint c_StreamSize = 2u;
static const uint c_StreamSizeY = 3u;
static const uint c_StreamRotation = 4u;
static const uint c_StreamAngularVelocity = 5u;
static const uint c_StreamMass = 6u;
static const uint c_StreamColor = 7u;
static const uint c_StreamShapeA = 8u;
static const uint c_StreamShapeB = 9u;
static const uint c_StreamShapeC = 10u;
static const uint c_StreamShapeDirectionA = 11u;
static const uint c_StreamShapeDirectionB = 12u;
static const uint c_StreamVelocityX = 13u;
static const uint c_StreamVelocityY = 14u;
static const uint c_StreamVelocityZ = 15u;
static const uint c_StreamOrbitalX = 16u;
static const uint c_StreamOrbitalY = 17u;
static const uint c_StreamOrbitalZ = 18u;
static const uint c_StreamRadial = 19u;
static const uint c_StreamSpeedLimit = 20u;
static const uint c_StreamGravityMultiplier = 21u;
static const uint c_StreamDrag = 22u;
static const uint c_StreamNoiseStrength = 23u;
static const uint c_StreamBounce = 24u;
static const uint c_StreamColorOverLife = 25u;
static const uint c_StreamAlphaOverLife = 26u;
static const uint c_StreamSizeOverLife = 27u;
static const uint c_StreamSizeYOverLife = 28u;
static const uint c_StreamRotationOverLife = 29u;
static const uint c_StreamSubEmitter = 31u;

struct GPUValue
{
	uint Mode;
	float A;
	float B;
	uint Tables;
};

struct GPUColorValue
{
	uint Mode;
	uint Table;
	uint Parameter;
	uint Padding;
	float4 Color;
};

struct GPUSimulation
{
	uint Space;
	uint Flags;
	float Duration;
	float Speed;
};

struct GPUShape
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

struct GPUInitial
{
	GPUValue Lifetime;
	GPUValue Speed;
	GPUValue Size;
	GPUValue SizeY;
	GPUValue Rotation;
	GPUValue AngularVelocity;
	GPUValue Mass;
	uint Flags;
	uint Padding0;
	uint Padding1;
	uint Padding2;
	GPUColorValue Color;
};

struct GPUVelocity
{
	GPUValue LinearX;
	GPUValue LinearY;
	GPUValue LinearZ;
	GPUValue OrbitalX;
	GPUValue OrbitalY;
	GPUValue OrbitalZ;
	GPUValue Radial;
	GPUValue SpeedLimit;
	uint Space;
	float InheritVelocity;
	float Dampen;
	uint Flags;
};

struct GPUForces
{
	GPUValue GravityMultiplier;
	GPUValue Drag;
	float3 Force;
	uint Space;
	uint Flags;
	uint Padding0;
	uint Padding1;
	uint Padding2;
};

struct GPUNoise
{
	GPUValue Strength;
	float Frequency;
	uint Octaves;
	float ScrollSpeed;
	float PositionAmount;
	uint Quality;
	uint Padding0;
	uint Padding1;
	uint Padding2;
};

struct GPUCollision
{
	uint Flags;
	uint LayerMask;
	uint PlaneCount;
	uint PlaneWorldMask;
	float RadiusScale;
	float Friction;
	float LifetimeLoss;
	float KillBelowSpeed;
	GPUValue Bounce;
	float4 Planes[8];
};

struct GPUColorOverLife
{
	GPUColorValue Color;
	GPUValue Alpha;
};

struct GPUSizeOverLife
{
	GPUValue Size;
	GPUValue SizeY;
	uint Flags;
	uint Padding0;
	uint Padding1;
	uint Padding2;
};

struct GPURotationOverLife
{
	GPUValue AngularVelocity;
};

struct GPUFlipbook
{
	uint Columns;
	uint Rows;
	uint Mode;
	uint Flags;
	float Cycles;
	float FramesPerSecond;
	float SpeedMin;
	float SpeedMax;
	GPUValue StartFrame;
};

struct GPUSubEmitter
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

struct GPUSubEmitters
{
	uint Count;
	uint Padding0;
	uint Padding1;
	uint Padding2;
	GPUSubEmitter Entries[4];
};

struct GPURenderer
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
	float EmissionHeadroom; // Stops above the frame's middle gray where the emission rolls off (Particle.vert); 0: never
};

struct GPUEmitterParams
{
	uint ModuleFlags;
	uint EmitterIndex;
	uint Padding0;
	uint Padding1;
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

struct GPUParticle
{
	float3 Position;
	float Age;
	float3 PreviousPosition;
	float Lifetime;
	float3 Velocity;
	uint SpawnIndex;
	uint Size;
	uint Rotation;
	uint ColorRG;
	uint ColorBA;
	uint Emitter;
	uint RibbonPrevious;
	uint RibbonPreviousSpawn;
	float RibbonDistance;
};

struct GPUEmitter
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

struct GPUPose
{
	float3 Position;
	float Padding0;
	float4 Rotation;
	float3 Scale;
	float Padding1;
};

struct GPUInstance
{
	float3 Origin;
	uint Seed;
	float4 Rotation;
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

struct GPUSpawnRecord
{
	uint Emitter;
	uint FirstSpawn;
	uint Count;
	uint Burst;
	float FirstOffset;
	float OffsetStep;
	uint FirstRingSlot;
	float CycleTime;
	GPUPose Start;
	GPUPose End;
};

// ParticleGPU::GPUInstanceStep: what a step gives an instance besides its GPUInstance.
struct GPUInstanceStep
{
	float3 NoiseOffset;
	uint FirstPrimitive;
	uint PrimitiveCount;
	uint Padding0;
	uint Padding1;
	uint Padding2;
};

struct GPUCollisionPrimitive
{
	float3 Center;
	uint Kind;
	float4 Rotation;
	float3 HalfExtents;
	float Radius;
	float HalfHeight;
	uint Layer;
	uint Padding0;
	uint Padding1;
};

// ParticleGPU::PCGHash, ParticleHash and ParticleRandom.
uint PCGHash(uint value)
{
	uint state = value * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}

uint ParticleHash(uint seed, uint spawnIndex, uint stream)
{
	return PCGHash(PCGHash(PCGHash(seed) ^ spawnIndex) ^ stream);
}

float ParticleRandom(uint seed, uint spawnIndex, uint stream)
{
	return float(ParticleHash(seed, spawnIndex, stream) >> 8u) * (1.0 / 16777216.0);
}

#endif
