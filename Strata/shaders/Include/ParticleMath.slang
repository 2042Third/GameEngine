#ifndef STRATA_PARTICLEMATH_SLANG
#define STRATA_PARTICLEMATH_SLANG

#include "Include/ParticleData.slang"
#include "Include/CurlNoise.slang"

// The particle simulation's math: the twin of Strata/src/Strata/VFX/ParticleMath.cpp, function for function (names
// prefixed Particle where a bare one could clash) and in the same order of operations; the kernels compile with
// -fp-mode precise (PRECISE_MATH), so the driver fuses none of it. GPU.VFX.Simulation compares the two. Spaces and the
// meaning of every value: ParticleMath.h.
//
// An including shader declares the tables these read, before including it:
//   StructuredBuffer<GPUEmitterParams> u_ParticleParams;  the scene's emitter parameters
//   StructuredBuffer<float> u_ParticleCurves;             curve rows (c_CurveSamples floats each)
//   StructuredBuffer<float4> u_ParticleGradients;         gradient rows
//   StructuredBuffer<float4> u_ParticleParameters;        instances' parameters (GPUInstance::ParameterBase on)
// and, for ParticleIntegrate and what calls it, StructuredBuffer<GPUCollisionPrimitive> u_ParticlePrimitives.

static const float c_ParticleTwoPi = 6.28318530717958647692;
static const float c_ParticleMinScale = 1.0e-6;
static const uint c_MaxSpawnSubsteps = 1024u;

// ParticleMath's EmitterView: the emitter's index and the fields of its table entry the math reads.
struct ParticleEmitterView
{
	uint Index;
	uint Params;
	uint Seed;
	uint CurveBase;
	uint GradientBase;
};

// ParticleMath's InstanceView: the instance's record, its colliders in u_ParticlePrimitives and the scene's gravity.
struct ParticleInstanceView
{
	GPUInstance Instance;
	uint FirstPrimitive;
	uint PrimitiveCount;
	float3 NoiseOffset; // GPUInstanceStep::NoiseOffset (0 where nothing simulates)
	float3 Gravity;
};

ParticleEmitterView MakeParticleEmitterView(GPUEmitter emitter, uint index)
{
	ParticleEmitterView view;
	view.Index = index;
	view.Params = emitter.Params;
	view.Seed = emitter.Seed;
	view.CurveBase = emitter.CurveBase;
	view.GradientBase = emitter.GradientBase;
	return view;
}

float ParticleMix(float a, float b, float t)
{
	return a + (b - a) * t;
}

float3 ParticleMix3(float3 a, float3 b, float t)
{
	return float3(ParticleMix(a.x, b.x, t), ParticleMix(a.y, b.y, t), ParticleMix(a.z, b.z, t));
}

float ParticleDot(float3 a, float3 b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

float3 ParticleCross(float3 a, float3 b)
{
	return float3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

float ParticleLength(float3 v)
{
	return sqrt(ParticleDot(v, v));
}

float3 ParticleNormalizeOr(float3 v, float3 fallback)
{
	float length = ParticleLength(v);
	return length > 1.0e-6 ? v / length : fallback;
}

// Comparisons, not min and max: NaN becomes 0 here and in the CPU twin alike.
float ParticleClamp01(float value)
{
	return value > 0.0 ? (value < 1.0 ? value : 1.0) : 0.0;
}

float ParticleWrapAngle(float angle)
{
	return angle - c_ParticleTwoPi * floor(angle / c_ParticleTwoPi);
}

float ParticleFract(float value)
{
	return value - floor(value);
}

float3 ParticleRandomDirection(float a, float b)
{
	float z = 1.0 - 2.0 * a;
	float ring = sqrt(max(0.0, 1.0 - z * z));
	float phi = c_ParticleTwoPi * b;
	return float3(ring * cos(phi), z, ring * sin(phi));
}

float3 ParticleRotate(float4 q, float3 v)
{
	float3 axis = float3(q.x, q.y, q.z);
	float3 t = ParticleCross(axis, v) * 2.0;
	return v + t * q.w + ParticleCross(axis, t);
}

float3 ParticleInverseRotate(float4 q, float3 v)
{
	return ParticleRotate(float4(-q.x, -q.y, -q.z, q.w), v);
}

float3 ParticleRotateAxisAngle(float3 v, float3 axis, float angle)
{
	float c = cos(angle);
	float s = sin(angle);
	return v * c + ParticleCross(axis, v) * s + axis * (ParticleDot(axis, v) * (1.0 - c));
}

float4 ParticleNlerp(float4 a, float4 b, float t)
{
	float sign = (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w) < 0.0 ? -1.0 : 1.0;
	float4 blended = float4(ParticleMix(a.x, b.x * sign, t), ParticleMix(a.y, b.y * sign, t), ParticleMix(a.z, b.z * sign, t), ParticleMix(a.w, b.w * sign, t));
	float length = sqrt(blended.x * blended.x + blended.y * blended.y + blended.z * blended.z + blended.w * blended.w);
	return length > 1.0e-6 ? blended / length : float4(0.0, 0.0, 0.0, 1.0);
}

// ParticleGPU::SampleCurveRow of a row of the scene's curve table.
float SampleCurveRow(uint row, float parameter)
{
	float clamped = parameter > 0.0 ? (parameter < 1.0 ? parameter : 1.0) : 0.0;
	float position = clamped * float(c_CurveSamples - 1u);
	uint first = uint(position);
	uint second = first + 1u < c_CurveSamples ? first + 1u : first;
	float t = position - float(first);
	float a = u_ParticleCurves[row * c_CurveSamples + first];
	float b = u_ParticleCurves[row * c_CurveSamples + second];
	return a + (b - a) * t;
}

// ParticleGPU::EvaluateValue: rows from curveBase on, parameters from parameterBase on.
float EvaluateValue(GPUValue value, float parameter, float random, uint curveBase, uint parameterBase)
{
	float result = value.A;
	uint first = value.Tables & 0xFFFFu;
	uint second = value.Tables >> 16u;
	uint mode = value.Mode & 0xFFu;
	if (mode == c_ValueRange)
		result = value.A + (value.B - value.A) * random;
	else if (mode == c_ValueCurve)
		result = first != c_NoRow ? SampleCurveRow(curveBase + first, parameter) : 0.0;
	else if (mode == c_ValueCurveRange)
	{
		float low = first != c_NoRow ? SampleCurveRow(curveBase + first, parameter) : 0.0;
		float high = second != c_NoRow ? SampleCurveRow(curveBase + second, parameter) : 0.0;
		result = low + (high - low) * random;
	}
	uint slot = (value.Mode >> 8u) & 0xFFu;
	if (slot < c_MaxParameters)
		result *= u_ParticleParameters[parameterBase + slot].x;
	return result;
}

float4 SampleGradientRow(uint row, float parameter)
{
	float clamped = ParticleClamp01(parameter);
	float position = clamped * float(c_CurveSamples - 1u);
	uint first = uint(position);
	uint second = first + 1u < c_CurveSamples ? first + 1u : first;
	float t = position - float(first);
	float4 a = u_ParticleGradients[row * c_CurveSamples + first];
	float4 b = u_ParticleGradients[row * c_CurveSamples + second];
	return a + (b - a) * t;
}

float4 EvaluateColor(GPUColorValue value, float parameter, float random, uint gradientBase, uint parameterBase)
{
	float4 result = value.Color;
	if (value.Table != c_NoRow)
	{
		if (value.Mode == c_ColorGradient)
			result = SampleGradientRow(gradientBase + value.Table, parameter) * value.Color;
		else if (value.Mode == c_ColorRandomFromGradient)
			result = SampleGradientRow(gradientBase + value.Table, random) * value.Color;
	}
	if (value.Parameter < c_MaxParameters)
		result *= u_ParticleParameters[parameterBase + value.Parameter];
	return result;
}

float ParticleEvaluate(GPUValue value, float parameter, float random, ParticleEmitterView emitter, ParticleInstanceView instance)
{
	return EvaluateValue(value, parameter, random, emitter.CurveBase, instance.Instance.ParameterBase);
}

float ParticleRandomOf(ParticleEmitterView emitter, uint spawnIndex, uint stream)
{
	return ParticleRandom(emitter.Seed, spawnIndex, stream);
}

float GetCycleParameter(GPUSimulation simulation, float emitterTime)
{
	if (!(simulation.Duration > 0.0))
		return 0.0;
	float cycles = emitterTime / simulation.Duration;
	return (simulation.Flags & c_SimulationLooping) != 0u ? ParticleFract(cycles) : ParticleClamp01(cycles);
}

uint EncodeCycle(float cycle)
{
	return uint(ParticleClamp01(cycle) * float(c_ParticleCycleMax) + 0.5) << c_ParticleCycleShift;
}

float DecodeCycle(uint emitterWord)
{
	return float((emitterWord >> c_ParticleCycleShift) & c_ParticleCycleMax) / float(c_ParticleCycleMax);
}

bool IsLocalEmitter(ParticleEmitterView emitter)
{
	return u_ParticleParams[emitter.Params].Simulation.Space == c_SpaceLocal;
}

float3 ParticleSafeScale(float3 scale)
{
	float3 result = scale;
	if (abs(result.x) < c_ParticleMinScale)
		result.x = result.x < 0.0 ? -c_ParticleMinScale : c_ParticleMinScale;
	if (abs(result.y) < c_ParticleMinScale)
		result.y = result.y < 0.0 ? -c_ParticleMinScale : c_ParticleMinScale;
	if (abs(result.z) < c_ParticleMinScale)
		result.z = result.z < 0.0 ? -c_ParticleMinScale : c_ParticleMinScale;
	return result;
}

float3 WorldVectorToSimulation(float3 vector, bool local, GPUInstance instance)
{
	if (!local)
		return vector;
	return ParticleInverseRotate(instance.Rotation, vector) / ParticleSafeScale(instance.Scale);
}

float3 EffectVectorToSimulation(float3 vector, bool local, GPUInstance instance)
{
	return local ? vector : ParticleRotate(instance.Rotation, vector);
}

float3 SimulationToWorld(float3 vector, bool local, GPUInstance instance)
{
	return local ? ParticleRotate(instance.Rotation, instance.Scale * vector) : vector;
}

struct ParticleShapeSample
{
	float3 Position;
	float3 Direction;
};

ParticleShapeSample SampleShape(GPUShape shape, uint seed, uint spawnIndex)
{
	float a = ParticleRandom(seed, spawnIndex, c_StreamShapeA);
	float b = ParticleRandom(seed, spawnIndex, c_StreamShapeB);
	float c = ParticleRandom(seed, spawnIndex, c_StreamShapeC);
	bool surface = (shape.Flags & c_ShapeFromSurface) != 0u;
	float thickness = ParticleClamp01(shape.RadiusThickness);
	float inner = 1.0 - thickness;

	ParticleShapeSample sample;
	sample.Position = float3(0.0, 0.0, 0.0);
	sample.Direction = float3(0.0, 1.0, 0.0);
	if (shape.Shape == c_ShapeSphere || shape.Shape == c_ShapeHemisphere)
	{
		float3 normal = ParticleRandomDirection(a, b);
		if (shape.Shape == c_ShapeHemisphere)
			normal.y = abs(normal.y);
		float share = surface ? 1.0 : pow(ParticleMix(inner * inner * inner, 1.0, c), 1.0 / 3.0);
		sample.Position = normal * (shape.Radius * share);
		sample.Direction = normal;
	}
	else if (shape.Shape == c_ShapeCone)
	{
		float phi = shape.Arc * a;
		float share = surface ? 1.0 : sqrt(ParticleMix(inner * inner, 1.0, b));
		float cosPhi = cos(phi);
		float sinPhi = sin(phi);
		float tilt = shape.Angle * share;
		float sinTilt = sin(tilt);
		sample.Direction = float3(sinTilt * cosPhi, cos(tilt), sinTilt * sinPhi);
		sample.Position = float3(shape.Radius * share * cosPhi, 0.0, shape.Radius * share * sinPhi);
		if ((shape.Flags & c_ShapeConeFromBase) == 0u)
			sample.Position += sample.Direction * (shape.Length * c);
	}
	else if (shape.Shape == c_ShapeBox)
	{
		if (surface)
		{
			uint face = min(uint(c * 6.0), 5u);
			float side = (face & 1u) != 0u ? -0.5 : 0.5;
			uint axis = face / 2u;
			if (axis == 0u)
				sample.Position = float3(side, a - 0.5, b - 0.5);
			else if (axis == 1u)
				sample.Position = float3(a - 0.5, side, b - 0.5);
			else
				sample.Position = float3(a - 0.5, b - 0.5, side);
			sample.Direction = float3(0.0, 0.0, 0.0);
			sample.Direction[axis] = side * 2.0;
		}
		else
			sample.Position = float3(a - 0.5, b - 0.5, c - 0.5);
	}
	else if (shape.Shape == c_ShapeCircle)
	{
		float phi = shape.Arc * a;
		float share = surface ? 1.0 : sqrt(ParticleMix(inner * inner, 1.0, b));
		float cosPhi = cos(phi);
		float sinPhi = sin(phi);
		sample.Position = float3(shape.Radius * share * cosPhi, 0.0, shape.Radius * share * sinPhi);
		sample.Direction = float3(cosPhi, 0.0, sinPhi);
	}
	else if (shape.Shape == c_ShapeEdge)
		sample.Position = float3((a - 0.5) * shape.Length, 0.0, 0.0);

	if (shape.RandomizeDirection > 0.0)
	{
		float3 random = ParticleRandomDirection(ParticleRandom(seed, spawnIndex, c_StreamShapeDirectionA), ParticleRandom(seed, spawnIndex, c_StreamShapeDirectionB));
		sample.Direction = ParticleNormalizeOr(ParticleMix3(sample.Direction, random, shape.RandomizeDirection), sample.Direction);
	}
	if (shape.Spherize > 0.0)
	{
		float3 away = ParticleNormalizeOr(sample.Position, sample.Direction);
		sample.Direction = ParticleNormalizeOr(ParticleMix3(sample.Direction, away, shape.Spherize), sample.Direction);
	}
	sample.Position = shape.Position + ParticleRotate(shape.Rotation, shape.Scale * sample.Position);
	sample.Direction = ParticleRotate(shape.Rotation, sample.Direction);
	return sample;
}

// `row` is a curve whose next row holds its running sums of trapezoids (ParticleTableBuilder::BakeIntegratedValue): the
// whole samples below the parameter cost one read.
float IntegrateCurveRow(uint row, float parameter)
{
	float position = ParticleClamp01(parameter) * float(c_CurveSamples - 1u);
	uint whole = uint(position);
	uint base = row * c_CurveSamples;
	float sum = u_ParticleCurves[base + c_CurveSamples + whole];
	if (whole + 1u < c_CurveSamples)
	{
		float t = position - float(whole);
		float start = u_ParticleCurves[base + whole];
		float end = start + (u_ParticleCurves[base + whole + 1u] - start) * t;
		sum += (start + end) * 0.5 * t;
	}
	return sum / float(c_CurveSamples - 1u);
}

float IntegrateValue(GPUValue value, float parameter, float random, uint curveBase, uint parameterBase)
{
	float clamped = ParticleClamp01(parameter);
	float result = value.A * clamped;
	uint first = value.Tables & 0xFFFFu;
	uint second = value.Tables >> 16u;
	uint mode = value.Mode & 0xFFu;
	if (mode == c_ValueRange)
		result = (value.A + (value.B - value.A) * random) * clamped;
	else if (mode == c_ValueCurve)
		result = first != c_NoRow ? IntegrateCurveRow(curveBase + first, clamped) : 0.0;
	else if (mode == c_ValueCurveRange)
	{
		float low = first != c_NoRow ? IntegrateCurveRow(curveBase + first, clamped) : 0.0;
		float high = second != c_NoRow ? IntegrateCurveRow(curveBase + second, clamped) : 0.0;
		result = low + (high - low) * random;
	}
	uint slot = (value.Mode >> 8u) & 0xFFu;
	if (slot < c_MaxParameters)
		result *= u_ParticleParameters[parameterBase + slot].x;
	return result;
}

float GetNormalizedAge(GPUParticle particle)
{
	return particle.Lifetime > 0.0 ? ParticleClamp01(particle.Age / particle.Lifetime) : 1.0;
}

float GetParticleAngle(GPUParticle particle, ParticleEmitterView emitter, ParticleInstanceView instance)
{
	float start = UnpackHalf2x16(particle.Rotation).y;
	float spin = ParticleEvaluate(u_ParticleParams[emitter.Params].Initial.AngularVelocity, DecodeCycle(particle.Emitter),
		ParticleRandomOf(emitter, particle.SpawnIndex, c_StreamAngularVelocity), emitter, instance);
	float angle = start + spin * particle.Age;
	if ((u_ParticleParams[emitter.Params].ModuleFlags & c_ModuleRotationOverLife) != 0u)
	{
		float turned = IntegrateValue(u_ParticleParams[emitter.Params].RotationOverLife.AngularVelocity, GetNormalizedAge(particle),
			ParticleRandomOf(emitter, particle.SpawnIndex, c_StreamRotationOverLife), emitter.CurveBase, instance.Instance.ParameterBase);
		angle += turned * particle.Lifetime;
	}
	return ParticleWrapAngle(angle);
}

float2 GetParticleSize(GPUParticle particle, ParticleEmitterView emitter, ParticleInstanceView instance)
{
	float2 size = UnpackHalf2x16(particle.Size);
	if ((u_ParticleParams[emitter.Params].ModuleFlags & c_ModuleSizeOverLife) != 0u)
	{
		GPUSizeOverLife over = u_ParticleParams[emitter.Params].SizeOverLife;
		float age = GetNormalizedAge(particle);
		float scale = ParticleEvaluate(over.Size, age, ParticleRandomOf(emitter, particle.SpawnIndex, c_StreamSizeOverLife), emitter, instance);
		float scaleY = scale;
		if ((over.Flags & c_SizeSeparateAxes) != 0u)
			scaleY = ParticleEvaluate(over.SizeY, age, ParticleRandomOf(emitter, particle.SpawnIndex, c_StreamSizeYOverLife), emitter, instance);
		size = float2(size.x * scale, size.y * scaleY);
	}
	return size;
}

float4 GetParticleColor(GPUParticle particle, ParticleEmitterView emitter, ParticleInstanceView instance)
{
	float2 rg = UnpackHalf2x16(particle.ColorRG);
	float2 ba = UnpackHalf2x16(particle.ColorBA);
	float4 color = float4(rg.x, rg.y, ba.x, ba.y);
	if ((u_ParticleParams[emitter.Params].ModuleFlags & c_ModuleColorOverLife) != 0u)
	{
		GPUColorOverLife over = u_ParticleParams[emitter.Params].ColorOverLife;
		float age = GetNormalizedAge(particle);
		float4 tint = EvaluateColor(over.Color, age, ParticleRandomOf(emitter, particle.SpawnIndex, c_StreamColorOverLife), emitter.GradientBase,
			instance.Instance.ParameterBase);
		float alpha = ParticleEvaluate(over.Alpha, age, ParticleRandomOf(emitter, particle.SpawnIndex, c_StreamAlphaOverLife), emitter, instance);
		color = color * tint;
		color.a = color.a * alpha;
	}
	return color;
}

GPUParticle InitializeParticle(ParticleEmitterView emitter, ParticleInstanceView instance, uint spawnIndex, float cycle, float3 position, float3 direction)
{
	GPUInitial initial = u_ParticleParams[emitter.Params].Initial;
	// Values over the cycle read its 12-bit form, which the particle keeps: Mass and the spin are read again later.
	uint cycleBits = EncodeCycle(cycle);
	float quantized = DecodeCycle(cycleBits);
	GPUParticle particle;
	float lifetime = ParticleEvaluate(initial.Lifetime, quantized, ParticleRandomOf(emitter, spawnIndex, c_StreamLifetime), emitter, instance);
	float speed = ParticleEvaluate(initial.Speed, quantized, ParticleRandomOf(emitter, spawnIndex, c_StreamSpeed), emitter, instance);
	float size = ParticleEvaluate(initial.Size, quantized, ParticleRandomOf(emitter, spawnIndex, c_StreamSize), emitter, instance);
	float sizeY = size;
	if ((initial.Flags & c_InitialSeparateAxes) != 0u)
		sizeY = ParticleEvaluate(initial.SizeY, quantized, ParticleRandomOf(emitter, spawnIndex, c_StreamSizeY), emitter, instance);
	float rotation = ParticleEvaluate(initial.Rotation, quantized, ParticleRandomOf(emitter, spawnIndex, c_StreamRotation), emitter, instance);
	float4 color = EvaluateColor(initial.Color, quantized, ParticleRandomOf(emitter, spawnIndex, c_StreamColor), emitter.GradientBase, instance.Instance.ParameterBase);
	particle.Position = position;
	particle.PreviousPosition = position;
	particle.Age = 0.0;
	particle.Lifetime = max(lifetime, 0.001);
	particle.Velocity = direction * speed;
	particle.SpawnIndex = spawnIndex;
	particle.Size = PackHalf2x16(float2(size, sizeY));
	float angle = ParticleWrapAngle(rotation);
	particle.Rotation = PackHalf2x16(float2(angle, angle));
	particle.ColorRG = PackHalf2x16(float2(color.r, color.g));
	particle.ColorBA = PackHalf2x16(float2(color.b, color.a));
	particle.Emitter = emitter.Index | cycleBits;
	particle.RibbonPrevious = 0u;
	particle.RibbonPreviousSpawn = 0u;
	particle.RibbonDistance = 0.0;
	return particle;
}

void ParticleRespond(inout float3 position, inout float3 velocity, float3 normal, float depth, float bounce, float friction)
{
	position += normal * depth;
	float into = ParticleDot(velocity, normal);
	if (into < 0.0)
	{
		float3 tangent = velocity - normal * into;
		velocity = tangent * (1.0 - friction) - normal * (into * bounce);
	}
}

void ParticleIntegrate(inout GPUParticle particle, ParticleEmitterView emitter, ParticleInstanceView instance, float seconds, float noiseTime)
{
	uint moduleFlags = u_ParticleParams[emitter.Params].ModuleFlags;
	GPUInstance record = instance.Instance;
	bool local = IsLocalEmitter(emitter);
	uint index = particle.SpawnIndex;
	float age = GetNormalizedAge(particle);
	float3 velocity = particle.Velocity;
	float3 displacement = float3(0.0, 0.0, 0.0);

	if ((moduleFlags & c_ModuleForces) != 0u)
	{
		GPUForces forces = u_ParticleParams[emitter.Params].Forces;
		float gravity = ParticleEvaluate(forces.GravityMultiplier, age, ParticleRandomOf(emitter, index, c_StreamGravityMultiplier), emitter, instance);
		float3 acceleration = WorldVectorToSimulation(instance.Gravity * gravity, local, record);
		if (forces.Space == c_SpaceLocal)
			acceleration += EffectVectorToSimulation(forces.Force, local, record);
		else
			acceleration += WorldVectorToSimulation(forces.Force, local, record);
		velocity += acceleration * seconds;
		float drag = ParticleEvaluate(forces.Drag, age, ParticleRandomOf(emitter, index, c_StreamDrag), emitter, instance);
		if ((forces.Flags & c_ForcesDragBySize) != 0u)
		{
			float size = GetParticleSize(particle, emitter, instance).x * record.SizeScale;
			float mass = ParticleEvaluate(u_ParticleParams[emitter.Params].Initial.Mass, DecodeCycle(particle.Emitter), ParticleRandomOf(emitter, index, c_StreamMass),
				emitter, instance);
			drag = drag * (size * size) / max(mass, 0.001);
		}
		velocity = velocity * exp(-max(drag, 0.0) * seconds);
	}

	if ((moduleFlags & c_ModuleNoise) != 0u)
	{
		GPUNoise noise = u_ParticleParams[emitter.Params].Noise;
		float strength = ParticleEvaluate(noise.Strength, age, ParticleRandomOf(emitter, index, c_StreamNoiseStrength), emitter, instance);
		float3 scroll = float3(0.31, 0.83, 0.47) * (noise.ScrollSpeed * noiseTime);
		// World space noise is fixed in the world (its anchor stays put while the effect moves), local space noise in the effect.
		float3 samplePoint = local ? particle.Position : particle.Position + instance.NoiseOffset;
		float3 curl = CurlNoise(samplePoint * noise.Frequency + scroll, emitter.Seed, noise.Octaves, noise.Quality == c_NoiseHigh);
		float share = ParticleClamp01(noise.PositionAmount);
		velocity += curl * (strength * (1.0 - share) * seconds);
		displacement += curl * (strength * share * seconds);
	}

	if ((moduleFlags & c_ModuleVelocity) != 0u)
	{
		GPUVelocity over = u_ParticleParams[emitter.Params].Velocity;
		if ((over.Flags & c_VelocityLimit) != 0u)
		{
			float limit = ParticleEvaluate(over.SpeedLimit, age, ParticleRandomOf(emitter, index, c_StreamSpeedLimit), emitter, instance);
			float speed = ParticleLength(velocity);
			if (speed > limit && speed > 0.0)
				velocity = velocity * ((speed - ParticleClamp01(over.Dampen) * (speed - limit)) / speed);
		}
		float3 linear = float3(ParticleEvaluate(over.LinearX, age, ParticleRandomOf(emitter, index, c_StreamVelocityX), emitter, instance),
			ParticleEvaluate(over.LinearY, age, ParticleRandomOf(emitter, index, c_StreamVelocityY), emitter, instance),
			ParticleEvaluate(over.LinearZ, age, ParticleRandomOf(emitter, index, c_StreamVelocityZ), emitter, instance));
		float3 added = over.Space == c_SpaceLocal ? EffectVectorToSimulation(linear, local, record) : WorldVectorToSimulation(linear, local, record);
		float3 orbital = EffectVectorToSimulation(float3(ParticleEvaluate(over.OrbitalX, age, ParticleRandomOf(emitter, index, c_StreamOrbitalX), emitter, instance),
			ParticleEvaluate(over.OrbitalY, age, ParticleRandomOf(emitter, index, c_StreamOrbitalY), emitter, instance),
			ParticleEvaluate(over.OrbitalZ, age, ParticleRandomOf(emitter, index, c_StreamOrbitalZ), emitter, instance)), local, record);
		float rate = ParticleLength(orbital);
		if (rate > 0.0 && seconds > 0.0)
		{
			// About the effect's center, which is the origin of both spaces.
			float3 turned = ParticleRotateAxisAngle(particle.Position, orbital / rate, rate * seconds);
			added += (turned - particle.Position) / seconds;
		}
		float radial = ParticleEvaluate(over.Radial, age, ParticleRandomOf(emitter, index, c_StreamRadial), emitter, instance);
		float distance = ParticleLength(particle.Position);
		if (radial != 0.0 && distance > 1.0e-6)
			added += particle.Position * (radial / distance);
		displacement += added * seconds;
	}

	particle.Position += velocity * seconds + displacement;
	particle.Velocity = velocity;

	if ((moduleFlags & c_ModuleCollision) == 0u)
		return;
	GPUCollision collision = u_ParticleParams[emitter.Params].Collision;
	float radius = GetParticleSize(particle, emitter, instance).x * record.SizeScale * collision.RadiusScale * 0.5;
	float bounce = ParticleEvaluate(collision.Bounce, age, ParticleRandomOf(emitter, index, c_StreamBounce), emitter, instance);
	float friction = ParticleClamp01(collision.Friction);
	float3 position = SimulationToWorld(particle.Position, local, record);
	float3 worldVelocity = SimulationToWorld(particle.Velocity, local, record);
	bool collided = false;
	if ((collision.Flags & c_CollisionPlanes) != 0u)
	{
		uint planes = min(collision.PlaneCount, c_MaxCollisionPlanes);
		for (uint plane = 0u; plane < planes; plane++)
		{
			float3 normal = collision.Planes[plane].xyz;
			float offset = collision.Planes[plane].w;
			if ((collision.PlaneWorldMask & (1u << plane)) != 0u)
				offset = offset + ParticleDot(normal, record.Origin);
			else
			{
				// A plane of the effect's frame: its point and normal in world space (normals take the inverse scale).
				float3 point = ParticleRotate(record.Rotation, record.Scale * (normal * -offset));
				normal = ParticleNormalizeOr(ParticleRotate(record.Rotation, normal / ParticleSafeScale(record.Scale)), float3(0.0, 1.0, 0.0));
				offset = -ParticleDot(normal, point);
			}
			float depth = radius - (ParticleDot(normal, position) + offset);
			if (depth > 0.0)
			{
				ParticleRespond(position, worldVelocity, normal, depth, bounce, friction);
				collided = true;
			}
		}
	}
	if ((collision.Flags & c_CollisionPrimitives) != 0u)
	{
		for (uint primitiveIndex = 0u; primitiveIndex < instance.PrimitiveCount; primitiveIndex++)
		{
			GPUCollisionPrimitive primitive = u_ParticlePrimitives[instance.FirstPrimitive + primitiveIndex];
			if (primitive.Layer >= 32u || ((collision.LayerMask >> primitive.Layer) & 1u) == 0u)
				continue;
			if (primitive.Kind == c_PrimitiveBox)
			{
				float3 inBox = ParticleInverseRotate(primitive.Rotation, position - primitive.Center);
				float3 reach = primitive.HalfExtents + float3(radius, radius, radius);
				float3 gap = reach - abs(inBox);
				if (gap.x > 0.0 && gap.y > 0.0 && gap.z > 0.0)
				{
					// Out through the nearest face.
					uint axis = 0u;
					if (gap.y < gap[axis])
						axis = 1u;
					if (gap.z < gap[axis])
						axis = 2u;
					float3 boxNormal = float3(0.0, 0.0, 0.0);
					boxNormal[axis] = inBox[axis] < 0.0 ? -1.0 : 1.0;
					ParticleRespond(position, worldVelocity, ParticleRotate(primitive.Rotation, boxNormal), gap[axis], bounce, friction);
					collided = true;
				}
			}
			else
			{
				float3 closest = primitive.Center;
				if (primitive.Kind == c_PrimitiveCapsule)
				{
					float3 axis = ParticleRotate(primitive.Rotation, float3(0.0, 1.0, 0.0));
					float along = min(max(ParticleDot(position - primitive.Center, axis), -primitive.HalfHeight), primitive.HalfHeight);
					closest = primitive.Center + axis * along;
				}
				float3 away = position - closest;
				float distance = ParticleLength(away);
				float depth = primitive.Radius + radius - distance;
				if (depth > 0.0)
				{
					ParticleRespond(position, worldVelocity, distance > 1.0e-6 ? away / distance : float3(0.0, 1.0, 0.0), depth, bounce, friction);
					collided = true;
				}
			}
		}
	}
	if (!collided)
		return;
	particle.Emitter |= c_ParticleCollided;
	if (local)
	{
		particle.Position = ParticleInverseRotate(record.Rotation, position) / ParticleSafeScale(record.Scale);
		particle.Velocity = ParticleInverseRotate(record.Rotation, worldVelocity) / ParticleSafeScale(record.Scale);
	}
	else
	{
		particle.Position = position;
		particle.Velocity = worldVelocity;
	}
	particle.Lifetime = particle.Lifetime - particle.Lifetime * ParticleClamp01(collision.LifetimeLoss);
	if ((collision.Flags & c_CollisionKill) != 0u || ParticleLength(worldVelocity) < collision.KillBelowSpeed)
		particle.Lifetime = min(particle.Lifetime, particle.Age);
}

void UpdateParticle(inout GPUParticle particle, ParticleEmitterView emitter, ParticleInstanceView instance)
{
	GPUInstance record = instance.Instance;
	// A step in which the instance stands still (paused, held) keeps a new spawn's flag: its Birth events fire in the first
	// step that moves, when event passes run for it again.
	uint flags = particle.Emitter & c_ParticleFlagMask;
	uint kept = !(record.StepSeconds > 0.0) ? (flags & c_ParticleSpawned) : ((flags & c_ParticleSpawned) != 0u ? c_ParticleBorn : 0u);
	particle.Emitter = (particle.Emitter & ~c_ParticleFlagMask) | kept;
	if (!(particle.Lifetime > 0.0) || particle.Age >= particle.Lifetime)
		return;
	float speed = u_ParticleParams[emitter.Params].Simulation.Speed;
	if (!IsLocalEmitter(emitter))
		particle.Position -= record.OriginShift;
	particle.PreviousPosition = particle.Position;
	float seconds = record.StepSeconds * speed;
	if (!(seconds > 0.0))
		return;
	particle.Age += seconds;
	if (particle.Age >= particle.Lifetime)
	{
		particle.Emitter |= c_ParticleDied;
		return;
	}
	ParticleIntegrate(particle, emitter, instance, seconds, record.Time * speed);
	particle.Rotation = PackHalf2x16(float2(GetParticleAngle(particle, emitter, instance), UnpackHalf2x16(particle.Rotation).y));
	if (particle.Age >= particle.Lifetime)
		particle.Emitter |= c_ParticleDied;
}

GPUParticle SpawnParticle(GPUSpawnRecord record, uint index, ParticleEmitterView emitter, ParticleInstanceView instance)
{
	uint moduleFlags = u_ParticleParams[emitter.Params].ModuleFlags;
	GPUSimulation simulation = u_ParticleParams[emitter.Params].Simulation;
	GPUInstance effect = instance.Instance;
	bool local = IsLocalEmitter(emitter);
	float stepSeconds = effect.StepSeconds * simulation.Speed;
	float offset = record.Burst != 0u ? record.FirstOffset : record.FirstOffset + float(index) * record.OffsetStep;
	float remaining = max(1.0 - offset, 0.0) * stepSeconds;
	float along = ParticleClamp01(offset);
	uint spawnIndex = record.FirstSpawn + index;
	float cycleTime = record.Burst != 0u ? record.CycleTime : record.CycleTime + float(index) * record.OffsetStep * stepSeconds;
	float cycle = GetCycleParameter(simulation, cycleTime);

	ParticleShapeSample shape;
	shape.Position = float3(0.0, 0.0, 0.0);
	shape.Direction = float3(0.0, 1.0, 0.0);
	if ((moduleFlags & c_ModuleShape) != 0u)
		shape = SampleShape(u_ParticleParams[emitter.Params].Shape, emitter.Seed, spawnIndex);
	float3 position = shape.Position;
	float3 direction = shape.Direction;
	if (!local)
	{
		float4 rotation = ParticleNlerp(record.Start.Rotation, record.End.Rotation, along);
		float3 scale = ParticleMix3(record.Start.Scale, record.End.Scale, along);
		position = ParticleMix3(record.Start.Position, record.End.Position, along) + ParticleRotate(rotation, scale * shape.Position);
		direction = ParticleRotate(rotation, shape.Direction);
	}
	GPUParticle particle = InitializeParticle(emitter, instance, spawnIndex, cycle, position, direction);
	if ((moduleFlags & c_ModuleVelocity) != 0u)
		particle.Velocity += WorldVectorToSimulation(effect.Velocity, local, effect) * u_ParticleParams[emitter.Params].Velocity.InheritVelocity;

	if (remaining > 0.0)
	{
		uint substeps = 1u;
		if (stepSeconds > 0.0)
			substeps = min(max(uint(ceil(remaining / stepSeconds)), 1u), c_MaxSpawnSubsteps);
		float substep = remaining / float(substeps);
		float noiseTime = effect.Time * simulation.Speed;
		for (uint step = 0u; step < substeps; step++)
		{
			particle.PreviousPosition = particle.Position;
			particle.Age += substep;
			if (particle.Age >= particle.Lifetime)
				return particle;
			ParticleIntegrate(particle, emitter, instance, substep, noiseTime);
			if (particle.Age >= particle.Lifetime)
			{
				particle.Emitter &= ~c_ParticleFlagMask;
				return particle;
			}
		}
		particle.Emitter &= ~c_ParticleFlagMask;
		particle.Rotation = PackHalf2x16(float2(GetParticleAngle(particle, emitter, instance), UnpackHalf2x16(particle.Rotation).y));
	}
	particle.Emitter |= c_ParticleSpawned;
	return particle;
}

uint CountChildren(GPUParticle parent, ParticleEmitterView parentEmitter, uint entry)
{
	GPUSubEmitters subEmitters = u_ParticleParams[parentEmitter.Params].SubEmitters;
	if (entry >= subEmitters.Count || entry >= c_MaxSubEmitters)
		return 0u;
	GPUSubEmitter sub = subEmitters.Entries[entry];
	uint trigger = sub.Trigger == c_TriggerBirth ? c_ParticleBorn : c_ParticleDied;
	if ((parent.Emitter & trigger) == 0u)
		return 0u;
	if (sub.Probability < 1.0 && ParticleRandom(parentEmitter.Seed ^ PCGHash(entry + 1u), parent.SpawnIndex, c_StreamSubEmitter) >= sub.Probability)
		return 0u;
	return sub.Count;
}

GPUParticle SpawnChild(GPUParticle parent, ParticleEmitterView parentEmitter, uint entry, uint spawnIndex, ParticleEmitterView child, ParticleInstanceView instance)
{
	GPUSubEmitter sub = u_ParticleParams[parentEmitter.Params].SubEmitters.Entries[entry];
	uint moduleFlags = u_ParticleParams[child.Params].ModuleFlags;
	GPUSimulation simulation = u_ParticleParams[child.Params].Simulation;
	GPUInstance effect = instance.Instance;
	bool parentLocal = IsLocalEmitter(parentEmitter);
	bool local = IsLocalEmitter(child);
	float cycle = GetCycleParameter(simulation, effect.Time * simulation.Speed);

	ParticleShapeSample shape;
	shape.Position = float3(0.0, 0.0, 0.0);
	shape.Direction = float3(0.0, 1.0, 0.0);
	if ((moduleFlags & c_ModuleShape) != 0u)
		shape = SampleShape(u_ParticleParams[child.Params].Shape, child.Seed, spawnIndex);
	float3 parentPosition = SimulationToWorld(parent.Position, parentLocal, effect);
	float3 position;
	float3 direction;
	if (local)
	{
		position = ParticleInverseRotate(effect.Rotation, parentPosition) / ParticleSafeScale(effect.Scale) + shape.Position;
		direction = shape.Direction;
	}
	else
	{
		position = parentPosition + ParticleRotate(effect.Rotation, effect.Scale * shape.Position);
		direction = ParticleRotate(effect.Rotation, shape.Direction);
	}
	GPUParticle particle = InitializeParticle(child, instance, spawnIndex, cycle, position, direction);
	if ((moduleFlags & c_ModuleVelocity) != 0u)
		particle.Velocity += WorldVectorToSimulation(effect.Velocity, local, effect) * u_ParticleParams[child.Params].Velocity.InheritVelocity;
	if (sub.InheritVelocity > 0.0)
		particle.Velocity += WorldVectorToSimulation(SimulationToWorld(parent.Velocity, parentLocal, effect), local, effect) * sub.InheritVelocity;
	if ((sub.Flags & c_InheritColor) != 0u)
	{
		float4 color = GetParticleColor(parent, parentEmitter, instance);
		particle.ColorRG = PackHalf2x16(float2(color.r, color.g));
		particle.ColorBA = PackHalf2x16(float2(color.b, color.a));
	}
	if ((sub.Flags & c_InheritSize) != 0u)
		particle.Size = PackHalf2x16(GetParticleSize(parent, parentEmitter, instance));
	if ((sub.Flags & c_InheritRotation) != 0u)
	{
		float angle = UnpackHalf2x16(parent.Rotation).x;
		particle.Rotation = PackHalf2x16(float2(angle, angle));
	}
	particle.Emitter |= c_ParticleSpawned;
	return particle;
}

#endif
