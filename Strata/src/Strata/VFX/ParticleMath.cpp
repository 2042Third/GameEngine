#include "stpch.h"
#include "Strata/VFX/ParticleMath.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>

// Every function here has a twin in Strata/shaders/Include/ParticleMath.slang (prefixed Particle where a bare name could
// clash; CurlNoise.slang for the noise) in the same order of operations: products and sums are spelled out where a library
// call could reorder them, so the GPU's particles stay within rounding of these.
namespace Strata::ParticleMath
{

	using namespace ParticleGPU;

	namespace
	{

		constexpr float c_TwoPi = 6.28318530717958647692f;

		float Mix(float a, float b, float t)
		{
			return a + (b - a) * t;
		}

		glm::vec3 Mix(const glm::vec3& a, const glm::vec3& b, float t)
		{
			return glm::vec3(Mix(a.x, b.x, t), Mix(a.y, b.y, t), Mix(a.z, b.z, t));
		}

		float Dot(const glm::vec3& a, const glm::vec3& b)
		{
			return a.x * b.x + a.y * b.y + a.z * b.z;
		}

		glm::vec3 Cross(const glm::vec3& a, const glm::vec3& b)
		{
			return glm::vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
		}

		float Length(const glm::vec3& v)
		{
			return std::sqrt(Dot(v, v));
		}

		// v / |v|, or `fallback` for a vector too short to have a direction.
		glm::vec3 NormalizeOr(const glm::vec3& v, const glm::vec3& fallback)
		{
			const float length = Length(v);
			return length > 1.0e-6f ? v / length : fallback;
		}

		// Comparisons, as the Slang twin: NaN becomes 0 (std::min and std::max would pass it on).
		float Clamp01(float value)
		{
			return value > 0.0f ? (value < 1.0f ? value : 1.0f) : 0.0f;
		}

		// An angle in [0, 2 pi).
		float WrapAngle(float angle)
		{
			return angle - c_TwoPi * std::floor(angle / c_TwoPi);
		}

		uint32_t PackHalves(float x, float y)
		{
			return glm::packHalf2x16(glm::vec2(x, y));
		}

		glm::vec2 UnpackHalves(uint32_t value)
		{
			return glm::unpackHalf2x16(value);
		}

		// A unit vector from two random numbers (uniform on the sphere).
		glm::vec3 RandomDirection(float a, float b)
		{
			const float z = 1.0f - 2.0f * a;
			const float ring = std::sqrt(std::max(0.0f, 1.0f - z * z));
			const float phi = c_TwoPi * b;
			return glm::vec3(ring * std::cos(phi), z, ring * std::sin(phi));
		}

		const glm::vec3 c_Gradients3[12] = {
			{ 1.0f, 1.0f, 0.0f }, { -1.0f, 1.0f, 0.0f }, { 1.0f, -1.0f, 0.0f }, { -1.0f, -1.0f, 0.0f },
			{ 1.0f, 0.0f, 1.0f }, { -1.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, -1.0f }, { -1.0f, 0.0f, -1.0f },
			{ 0.0f, 1.0f, 1.0f }, { 0.0f, -1.0f, 1.0f }, { 0.0f, 1.0f, -1.0f }, { 0.0f, -1.0f, -1.0f }
		};

		const glm::vec2 c_Gradients2[8] = {
			{ 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f },
			{ 0.70710678f, 0.70710678f }, { -0.70710678f, 0.70710678f }, { 0.70710678f, -0.70710678f }, { -0.70710678f, -0.70710678f }
		};

		uint32_t LatticeHash3(int32_t x, int32_t y, int32_t z, uint32_t seed)
		{
			return PCGHash(static_cast<uint32_t>(x) ^ PCGHash(static_cast<uint32_t>(y) ^ PCGHash(static_cast<uint32_t>(z) ^ seed)));
		}

		uint32_t LatticeHash2(int32_t x, int32_t y, uint32_t seed)
		{
			return PCGHash(static_cast<uint32_t>(x) ^ PCGHash(static_cast<uint32_t>(y) ^ seed));
		}

		// A corner's share of 3D simplex noise and of its gradient. Its kernel reaches r^2 = 0.5, not the classic 0.6, whose
		// kernels reach past the four corners summed: that noise jumps at simplex faces, and its curl is not free of
		// divergence there (VFX.Math checks the curl's divergence).
		void AddCorner3(const glm::vec3& offset, int32_t x, int32_t y, int32_t z, uint32_t seed, float& value, glm::vec3& gradient)
		{
			const float falloff = 0.5f - Dot(offset, offset);
			if (falloff > 0.0f)
			{
				const glm::vec3 g = c_Gradients3[LatticeHash3(x, y, z, seed) % 12u];
				const float falloff2 = falloff * falloff;
				const float falloff4 = falloff2 * falloff2;
				const float along = Dot(g, offset);
				value += falloff4 * along;
				gradient += g * falloff4 - offset * (8.0f * falloff2 * falloff * along);
			}
		}

		void AddCorner2(const glm::vec2& offset, int32_t x, int32_t y, uint32_t seed, float& value, glm::vec2& gradient)
		{
			const float falloff = 0.5f - (offset.x * offset.x + offset.y * offset.y);
			if (falloff > 0.0f)
			{
				const glm::vec2 g = c_Gradients2[LatticeHash2(x, y, seed) % 8u];
				const float falloff2 = falloff * falloff;
				const float falloff4 = falloff2 * falloff2;
				const float along = g.x * offset.x + g.y * offset.y;
				value += falloff4 * along;
				gradient += g * falloff4 - offset * (8.0f * falloff2 * falloff * along);
			}
		}

		// The size, color and spin a particle spawns with (the Initial module), at `position` moving along `direction`.
		GPUParticle InitializeParticle(const EmitterView& emitter, const InstanceView& instance, uint32_t spawnIndex, float cycle, const glm::vec3& position,
			const glm::vec3& direction)
		{
			const GPUInitial& initial = emitter.Params->Initial;
			// Values over the cycle read its 12-bit form, which the particle keeps: Mass and the spin are read again later.
			const uint32_t cycleBits = EncodeCycle(cycle);
			cycle = DecodeCycle(cycleBits);
			GPUParticle particle;
			const float lifetime = Evaluate(initial.Lifetime, cycle, Random(emitter, spawnIndex, RandomStream::Lifetime), emitter, instance);
			const float speed = Evaluate(initial.Speed, cycle, Random(emitter, spawnIndex, RandomStream::Speed), emitter, instance);
			const float size = Evaluate(initial.Size, cycle, Random(emitter, spawnIndex, RandomStream::Size), emitter, instance);
			float sizeY = size;
			if ((initial.Flags & c_InitialSeparateAxes) != 0u)
				sizeY = Evaluate(initial.SizeY, cycle, Random(emitter, spawnIndex, RandomStream::SizeY), emitter, instance);
			const float rotation = Evaluate(initial.Rotation, cycle, Random(emitter, spawnIndex, RandomStream::Rotation), emitter, instance);
			const glm::vec4 color = EvaluateColor(initial.Color, cycle, Random(emitter, spawnIndex, RandomStream::Color), emitter.Gradients, instance.Parameters);
			particle.Position = position;
			particle.PreviousPosition = position;
			particle.Age = 0.0f;
			particle.Lifetime = std::max(lifetime, 0.001f);
			particle.Velocity = direction * speed;
			particle.SpawnIndex = spawnIndex;
			particle.Size = PackHalves(size, sizeY);
			particle.Rotation = PackHalves(WrapAngle(rotation), WrapAngle(rotation));
			particle.ColorRG = PackHalves(color.r, color.g);
			particle.ColorBA = PackHalves(color.b, color.a);
			particle.Emitter = emitter.Index | cycleBits;
			return particle;
		}

		// Pushes a particle of `radius` at `position` out of a surface it is `depth` into along the unit `normal`, and bounces
		// its velocity off it.
		void Respond(glm::vec3& position, glm::vec3& velocity, const glm::vec3& normal, float depth, float bounce, float friction)
		{
			position += normal * depth;
			const float into = Dot(velocity, normal);
			if (into < 0.0f)
			{
				const glm::vec3 tangent = velocity - normal * into;
				velocity = tangent * (1.0f - friction) - normal * (into * bounce);
			}
		}

	}

	glm::vec3 Rotate(const glm::vec4& q, const glm::vec3& v)
	{
		const glm::vec3 axis(q.x, q.y, q.z);
		const glm::vec3 t = Cross(axis, v) * 2.0f;
		return v + t * q.w + Cross(axis, t);
	}

	glm::vec3 InverseRotate(const glm::vec4& q, const glm::vec3& v)
	{
		return Rotate(glm::vec4(-q.x, -q.y, -q.z, q.w), v);
	}

	glm::vec3 RotateAxisAngle(const glm::vec3& v, const glm::vec3& axis, float angle)
	{
		const float c = std::cos(angle);
		const float s = std::sin(angle);
		return v * c + Cross(axis, v) * s + axis * (Dot(axis, v) * (1.0f - c));
	}

	glm::vec4 Nlerp(const glm::vec4& a, const glm::vec4& b, float t)
	{
		const float sign = (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w) < 0.0f ? -1.0f : 1.0f;
		const glm::vec4 blended(Mix(a.x, b.x * sign, t), Mix(a.y, b.y * sign, t), Mix(a.z, b.z * sign, t), Mix(a.w, b.w * sign, t));
		const float length = std::sqrt(blended.x * blended.x + blended.y * blended.y + blended.z * blended.z + blended.w * blended.w);
		return length > 1.0e-6f ? blended / length : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
	}

	float Fract(float value)
	{
		return value - std::floor(value);
	}

	glm::vec4 SampleGradientRow(const glm::vec4* row, float parameter)
	{
		const float clamped = Clamp01(parameter);
		const float position = clamped * static_cast<float>(c_CurveSamples - 1);
		const uint32_t first = static_cast<uint32_t>(position);
		const uint32_t second = first + 1 < c_CurveSamples ? first + 1 : first;
		const float t = position - static_cast<float>(first);
		return row[first] + (row[second] - row[first]) * t;
	}

	glm::vec4 EvaluateColor(const GPUColorValue& value, float parameter, float random, const glm::vec4* gradients, const glm::vec4* parameters)
	{
		glm::vec4 result = value.Color;
		if (value.Table != c_NoRow && gradients)
		{
			if (value.Mode == static_cast<uint32_t>(ColorMode::Gradient))
				result = SampleGradientRow(gradients + size_t(value.Table) * c_CurveSamples, parameter) * value.Color;
			else if (value.Mode == static_cast<uint32_t>(ColorMode::RandomFromGradient))
				result = SampleGradientRow(gradients + size_t(value.Table) * c_CurveSamples, random) * value.Color;
		}
		if (parameters && value.Parameter < c_MaxParameters)
			result *= parameters[value.Parameter];
		return result;
	}

	float Evaluate(const GPUValue& value, float parameter, float random, const EmitterView& emitter, const InstanceView& instance)
	{
		return EvaluateValue(value, parameter, random, emitter.Curves, instance.Parameters);
	}

	float Random(const EmitterView& emitter, uint32_t spawnIndex, RandomStream stream)
	{
		return ParticleRandom(emitter.Emitter->Seed, spawnIndex, stream);
	}

	float GetCycleParameter(const GPUSimulation& simulation, float emitterTime)
	{
		if (!(simulation.Duration > 0.0f))
			return 0.0f;
		const float cycles = emitterTime / simulation.Duration;
		return (simulation.Flags & c_SimulationLooping) != 0u ? Fract(cycles) : Clamp01(cycles);
	}

	uint32_t EncodeCycle(float cycle)
	{
		return static_cast<uint32_t>(Clamp01(cycle) * static_cast<float>(c_ParticleCycleMax) + 0.5f) << c_ParticleCycleShift;
	}

	float DecodeCycle(uint32_t emitterWord)
	{
		return static_cast<float>((emitterWord >> c_ParticleCycleShift) & c_ParticleCycleMax) / static_cast<float>(c_ParticleCycleMax);
	}

	bool IsLocal(const EmitterView& emitter)
	{
		return emitter.Params->Simulation.Space == static_cast<uint32_t>(SimulationSpace::Local);
	}

	glm::vec3 SafeScale(const glm::vec3& scale)
	{
		glm::vec3 result = scale;
		for (int axis = 0; axis < 3; axis++)
		{
			if (std::abs(result[axis]) < c_MinScale)
				result[axis] = result[axis] < 0.0f ? -c_MinScale : c_MinScale;
		}
		return result;
	}

	glm::vec3 WorldVectorToSimulation(const glm::vec3& vector, bool local, const GPUInstance& instance)
	{
		if (!local)
			return vector;
		return InverseRotate(instance.Rotation, vector) / SafeScale(instance.Scale);
	}

	glm::vec3 EffectVectorToSimulation(const glm::vec3& vector, bool local, const GPUInstance& instance)
	{
		return local ? vector : Rotate(instance.Rotation, vector);
	}

	glm::vec3 SimulationToWorld(const glm::vec3& vector, bool local, const GPUInstance& instance)
	{
		return local ? Rotate(instance.Rotation, instance.Scale * vector) : vector;
	}

	glm::vec4 SimplexNoise3(const glm::vec3& point, uint32_t seed)
	{
		const float skew = 1.0f / 3.0f;
		const float unskew = 1.0f / 6.0f;
		const float s = (point.x + point.y + point.z) * skew;
		const float cellX = std::floor(point.x + s);
		const float cellY = std::floor(point.y + s);
		const float cellZ = std::floor(point.z + s);
		const float t = (cellX + cellY + cellZ) * unskew;
		const glm::vec3 offset0(point.x - (cellX - t), point.y - (cellY - t), point.z - (cellZ - t));

		// The simplex the point is in: the corners after the first, by the order of its offsets.
		glm::vec3 corner1;
		glm::vec3 corner2;
		if (offset0.x >= offset0.y)
		{
			if (offset0.y >= offset0.z)
			{
				corner1 = glm::vec3(1.0f, 0.0f, 0.0f);
				corner2 = glm::vec3(1.0f, 1.0f, 0.0f);
			}
			else if (offset0.x >= offset0.z)
			{
				corner1 = glm::vec3(1.0f, 0.0f, 0.0f);
				corner2 = glm::vec3(1.0f, 0.0f, 1.0f);
			}
			else
			{
				corner1 = glm::vec3(0.0f, 0.0f, 1.0f);
				corner2 = glm::vec3(1.0f, 0.0f, 1.0f);
			}
		}
		else
		{
			if (offset0.y < offset0.z)
			{
				corner1 = glm::vec3(0.0f, 0.0f, 1.0f);
				corner2 = glm::vec3(0.0f, 1.0f, 1.0f);
			}
			else if (offset0.x < offset0.z)
			{
				corner1 = glm::vec3(0.0f, 1.0f, 0.0f);
				corner2 = glm::vec3(0.0f, 1.0f, 1.0f);
			}
			else
			{
				corner1 = glm::vec3(0.0f, 1.0f, 0.0f);
				corner2 = glm::vec3(1.0f, 1.0f, 0.0f);
			}
		}
		const glm::vec3 offset1 = offset0 - corner1 + glm::vec3(unskew);
		const glm::vec3 offset2 = offset0 - corner2 + glm::vec3(2.0f * unskew);
		const glm::vec3 offset3 = offset0 - glm::vec3(1.0f) + glm::vec3(3.0f * unskew);
		const int32_t x = static_cast<int32_t>(cellX);
		const int32_t y = static_cast<int32_t>(cellY);
		const int32_t z = static_cast<int32_t>(cellZ);

		float value = 0.0f;
		glm::vec3 gradient(0.0f);
		AddCorner3(offset0, x, y, z, seed, value, gradient);
		AddCorner3(offset1, x + static_cast<int32_t>(corner1.x), y + static_cast<int32_t>(corner1.y), z + static_cast<int32_t>(corner1.z), seed, value, gradient);
		AddCorner3(offset2, x + static_cast<int32_t>(corner2.x), y + static_cast<int32_t>(corner2.y), z + static_cast<int32_t>(corner2.z), seed, value, gradient);
		AddCorner3(offset3, x + 1, y + 1, z + 1, seed, value, gradient);
		return glm::vec4(gradient * 72.0f, value * 72.0f);
	}

	glm::vec3 SimplexNoise2(const glm::vec2& point, uint32_t seed)
	{
		const float skew = 0.36602540378f;   // (sqrt(3) - 1) / 2
		const float unskew = 0.21132486541f; // (3 - sqrt(3)) / 6
		const float s = (point.x + point.y) * skew;
		const float cellX = std::floor(point.x + s);
		const float cellY = std::floor(point.y + s);
		const float t = (cellX + cellY) * unskew;
		const glm::vec2 offset0(point.x - (cellX - t), point.y - (cellY - t));
		const glm::vec2 corner1 = offset0.x > offset0.y ? glm::vec2(1.0f, 0.0f) : glm::vec2(0.0f, 1.0f);
		const glm::vec2 offset1 = offset0 - corner1 + glm::vec2(unskew);
		const glm::vec2 offset2 = offset0 - glm::vec2(1.0f) + glm::vec2(2.0f * unskew);
		const int32_t x = static_cast<int32_t>(cellX);
		const int32_t y = static_cast<int32_t>(cellY);

		float value = 0.0f;
		glm::vec2 gradient(0.0f);
		AddCorner2(offset0, x, y, seed, value, gradient);
		AddCorner2(offset1, x + static_cast<int32_t>(corner1.x), y + static_cast<int32_t>(corner1.y), seed, value, gradient);
		AddCorner2(offset2, x + 1, y + 1, seed, value, gradient);
		return glm::vec3(gradient * 70.0f, value * 70.0f);
	}

	glm::vec3 CurlNoise(const glm::vec3& point, uint32_t seed, uint32_t octaves, bool high)
	{
		glm::vec3 total(0.0f);
		float frequency = 1.0f;
		float amplitude = 1.0f;
		const uint32_t count = std::min(std::max(octaves, 1u), 4u);
		for (uint32_t octave = 0; octave < count; octave++)
		{
			const glm::vec3 q = point * frequency;
			const uint32_t seedA = PCGHash(seed + octave * 3u);
			const uint32_t seedB = PCGHash(seed + octave * 3u + 1u);
			const uint32_t seedC = PCGHash(seed + octave * 3u + 2u);
			glm::vec3 curl;
			if (high)
			{
				// Three potentials; the curl of (A, B, C).
				const glm::vec4 a = SimplexNoise3(q, seedA);
				const glm::vec4 b = SimplexNoise3(q, seedB);
				const glm::vec4 c = SimplexNoise3(q, seedC);
				curl = glm::vec3(c.y - b.z, a.z - c.x, b.x - a.y);
			}
			else
			{
				// Potentials of two axes each: A(y, z) along X, B(z, x) along Y, C(x, y) along Z.
				const glm::vec3 a = SimplexNoise2(glm::vec2(q.y, q.z), seedA);
				const glm::vec3 b = SimplexNoise2(glm::vec2(q.z, q.x), seedB);
				const glm::vec3 c = SimplexNoise2(glm::vec2(q.x, q.y), seedC);
				curl = glm::vec3(c.y - b.x, a.y - c.x, b.y - a.x);
			}
			total += curl * amplitude;
			frequency *= 2.0f;
			amplitude *= 0.5f;
		}
		return total;
	}

	ShapeSample SampleShape(const GPUShape& shape, uint32_t seed, uint32_t spawnIndex)
	{
		const float a = ParticleRandom(seed, spawnIndex, RandomStream::ShapeA);
		const float b = ParticleRandom(seed, spawnIndex, RandomStream::ShapeB);
		const float c = ParticleRandom(seed, spawnIndex, RandomStream::ShapeC);
		const bool surface = (shape.Flags & c_ShapeFromSurface) != 0u;
		const float thickness = Clamp01(shape.RadiusThickness);
		const float inner = 1.0f - thickness;

		ShapeSample sample;
		switch (static_cast<ShapeType>(shape.Shape))
		{
			case ShapeType::Point:
				break;
			case ShapeType::Sphere:
			case ShapeType::Hemisphere:
			{
				glm::vec3 normal = RandomDirection(a, b);
				if (shape.Shape == static_cast<uint32_t>(ShapeType::Hemisphere))
					normal.y = std::abs(normal.y);
				const float share = surface ? 1.0f : std::pow(Mix(inner * inner * inner, 1.0f, c), 1.0f / 3.0f);
				sample.Position = normal * (shape.Radius * share);
				sample.Direction = normal;
				break;
			}
			case ShapeType::Cone:
			{
				const float phi = shape.Arc * a;
				const float share = surface ? 1.0f : std::sqrt(Mix(inner * inner, 1.0f, b));
				const float cosPhi = std::cos(phi);
				const float sinPhi = std::sin(phi);
				const float tilt = shape.Angle * share;
				const float sinTilt = std::sin(tilt);
				sample.Direction = glm::vec3(sinTilt * cosPhi, std::cos(tilt), sinTilt * sinPhi);
				sample.Position = glm::vec3(shape.Radius * share * cosPhi, 0.0f, shape.Radius * share * sinPhi);
				if ((shape.Flags & c_ShapeConeFromBase) == 0u)
					sample.Position += sample.Direction * (shape.Length * c);
				break;
			}
			case ShapeType::Box:
			{
				if (surface)
				{
					const uint32_t face = std::min(static_cast<uint32_t>(c * 6.0f), 5u);
					const float side = (face & 1u) != 0u ? -0.5f : 0.5f;
					const uint32_t axis = face / 2u;
					if (axis == 0u)
						sample.Position = glm::vec3(side, a - 0.5f, b - 0.5f);
					else if (axis == 1u)
						sample.Position = glm::vec3(a - 0.5f, side, b - 0.5f);
					else
						sample.Position = glm::vec3(a - 0.5f, b - 0.5f, side);
					sample.Direction = glm::vec3(0.0f);
					sample.Direction[static_cast<int>(axis)] = side * 2.0f;
				}
				else
					sample.Position = glm::vec3(a - 0.5f, b - 0.5f, c - 0.5f);
				break;
			}
			case ShapeType::Circle:
			{
				const float phi = shape.Arc * a;
				const float share = surface ? 1.0f : std::sqrt(Mix(inner * inner, 1.0f, b));
				const float cosPhi = std::cos(phi);
				const float sinPhi = std::sin(phi);
				sample.Position = glm::vec3(shape.Radius * share * cosPhi, 0.0f, shape.Radius * share * sinPhi);
				sample.Direction = glm::vec3(cosPhi, 0.0f, sinPhi);
				break;
			}
			case ShapeType::Edge:
				sample.Position = glm::vec3((a - 0.5f) * shape.Length, 0.0f, 0.0f);
				break;
		}

		if (shape.RandomizeDirection > 0.0f)
		{
			const glm::vec3 random = RandomDirection(ParticleRandom(seed, spawnIndex, RandomStream::ShapeDirectionA),
				ParticleRandom(seed, spawnIndex, RandomStream::ShapeDirectionB));
			sample.Direction = NormalizeOr(Mix(sample.Direction, random, shape.RandomizeDirection), sample.Direction);
		}
		if (shape.Spherize > 0.0f)
		{
			const glm::vec3 away = NormalizeOr(sample.Position, sample.Direction);
			sample.Direction = NormalizeOr(Mix(sample.Direction, away, shape.Spherize), sample.Direction);
		}
		sample.Position = shape.Position + Rotate(shape.Rotation, shape.Scale * sample.Position);
		sample.Direction = Rotate(shape.Rotation, sample.Direction);
		return sample;
	}

	float IntegrateCurveRow(const float* row, float parameter)
	{
		const float position = Clamp01(parameter) * static_cast<float>(c_CurveSamples - 1);
		const uint32_t whole = static_cast<uint32_t>(position);
		float sum = row[c_CurveSamples + whole];
		if (whole + 1 < c_CurveSamples)
		{
			const float t = position - static_cast<float>(whole);
			const float end = row[whole] + (row[whole + 1] - row[whole]) * t;
			sum += (row[whole] + end) * 0.5f * t;
		}
		return sum / static_cast<float>(c_CurveSamples - 1);
	}

	float IntegrateValue(const GPUValue& value, float parameter, float random, const float* curves, const glm::vec4* parameters)
	{
		const float clamped = Clamp01(parameter);
		float result = value.A * clamped;
		const uint32_t first = value.Tables & 0xFFFFu;
		const uint32_t second = value.Tables >> 16u;
		switch (static_cast<ValueMode>(value.Mode & 0xFFu))
		{
			case ValueMode::Constant:
				break;
			case ValueMode::Range:
				result = (value.A + (value.B - value.A) * random) * clamped;
				break;
			case ValueMode::Curve:
				result = first != c_NoRow ? IntegrateCurveRow(curves + size_t(first) * c_CurveSamples, clamped) : 0.0f;
				break;
			case ValueMode::CurveRange:
			{
				const float low = first != c_NoRow ? IntegrateCurveRow(curves + size_t(first) * c_CurveSamples, clamped) : 0.0f;
				const float high = second != c_NoRow ? IntegrateCurveRow(curves + size_t(second) * c_CurveSamples, clamped) : 0.0f;
				result = low + (high - low) * random;
				break;
			}
		}
		const uint32_t slot = (value.Mode >> 8u) & 0xFFu;
		if (parameters && slot < c_MaxParameters)
			result *= parameters[slot].x;
		return result;
	}

	float GetParticleAngle(const GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance)
	{
		const GPUEmitterParams& params = *emitter.Params;
		const float start = UnpackHalves(particle.Rotation).y;
		const float spin = Evaluate(params.Initial.AngularVelocity, DecodeCycle(particle.Emitter), Random(emitter, particle.SpawnIndex, RandomStream::AngularVelocity),
			emitter, instance);
		float angle = start + spin * particle.Age;
		if ((params.ModuleFlags & c_ModuleRotationOverLife) != 0u)
		{
			const float turned = IntegrateValue(params.RotationOverLife.AngularVelocity, GetNormalizedAge(particle),
				Random(emitter, particle.SpawnIndex, RandomStream::RotationOverLife), emitter.Curves, instance.Parameters);
			angle += turned * particle.Lifetime;
		}
		return WrapAngle(angle);
	}

	float GetNormalizedAge(const GPUParticle& particle)
	{
		return particle.Lifetime > 0.0f ? Clamp01(particle.Age / particle.Lifetime) : 1.0f;
	}

	glm::vec2 GetParticleSize(const GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance)
	{
		glm::vec2 size = UnpackHalves(particle.Size);
		const GPUEmitterParams& params = *emitter.Params;
		if ((params.ModuleFlags & c_ModuleSizeOverLife) != 0u)
		{
			const float age = GetNormalizedAge(particle);
			const float scale = Evaluate(params.SizeOverLife.Size, age, Random(emitter, particle.SpawnIndex, RandomStream::SizeOverLife), emitter, instance);
			float scaleY = scale;
			if ((params.SizeOverLife.Flags & c_SizeSeparateAxes) != 0u)
				scaleY = Evaluate(params.SizeOverLife.SizeY, age, Random(emitter, particle.SpawnIndex, RandomStream::SizeYOverLife), emitter, instance);
			size = glm::vec2(size.x * scale, size.y * scaleY);
		}
		return size;
	}

	glm::vec4 GetParticleColor(const GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance)
	{
		const glm::vec2 rg = UnpackHalves(particle.ColorRG);
		const glm::vec2 ba = UnpackHalves(particle.ColorBA);
		glm::vec4 color(rg.x, rg.y, ba.x, ba.y);
		const GPUEmitterParams& params = *emitter.Params;
		if ((params.ModuleFlags & c_ModuleColorOverLife) != 0u)
		{
			const float age = GetNormalizedAge(particle);
			const glm::vec4 over = EvaluateColor(params.ColorOverLife.Color, age, Random(emitter, particle.SpawnIndex, RandomStream::ColorOverLife),
				emitter.Gradients, instance.Parameters);
			const float alpha = Evaluate(params.ColorOverLife.Alpha, age, Random(emitter, particle.SpawnIndex, RandomStream::AlphaOverLife), emitter, instance);
			color = color * over;
			color.a = color.a * alpha;
		}
		return color;
	}

	void Integrate(GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance, float seconds, float noiseTime)
	{
		const GPUEmitterParams& params = *emitter.Params;
		const GPUInstance& record = *instance.Instance;
		const bool local = IsLocal(emitter);
		const uint32_t index = particle.SpawnIndex;
		const float age = GetNormalizedAge(particle);
		glm::vec3 velocity = particle.Velocity;
		glm::vec3 displacement(0.0f);

		if ((params.ModuleFlags & c_ModuleForces) != 0u)
		{
			const GPUForces& forces = params.Forces;
			const float gravity = Evaluate(forces.GravityMultiplier, age, Random(emitter, index, RandomStream::GravityMultiplier), emitter, instance);
			glm::vec3 acceleration = WorldVectorToSimulation(instance.Gravity * gravity, local, record);
			if (forces.Space == static_cast<uint32_t>(SimulationSpace::Local))
				acceleration += EffectVectorToSimulation(forces.Force, local, record);
			else
				acceleration += WorldVectorToSimulation(forces.Force, local, record);
			velocity += acceleration * seconds;
			float drag = Evaluate(forces.Drag, age, Random(emitter, index, RandomStream::Drag), emitter, instance);
			if ((forces.Flags & c_ForcesDragBySize) != 0u)
			{
				const float size = GetParticleSize(particle, emitter, instance).x * record.SizeScale;
				const float mass = Evaluate(params.Initial.Mass, DecodeCycle(particle.Emitter), Random(emitter, index, RandomStream::Mass), emitter, instance);
				drag = drag * (size * size) / std::max(mass, 0.001f);
			}
			velocity = velocity * std::exp(-std::max(drag, 0.0f) * seconds);
		}

		if ((params.ModuleFlags & c_ModuleNoise) != 0u)
		{
			const GPUNoise& noise = params.Noise;
			const float strength = Evaluate(noise.Strength, age, Random(emitter, index, RandomStream::NoiseStrength), emitter, instance);
			const glm::vec3 scroll = glm::vec3(0.31f, 0.83f, 0.47f) * (noise.ScrollSpeed * noiseTime);
			const glm::vec3 samplePoint = local ? particle.Position : particle.Position + instance.NoiseOffset;
			const glm::vec3 curl = CurlNoise(samplePoint * noise.Frequency + scroll, emitter.Emitter->Seed, noise.Octaves,
				noise.Quality == static_cast<uint32_t>(NoiseQuality::High));
			const float share = Clamp01(noise.PositionAmount);
			velocity += curl * (strength * (1.0f - share) * seconds);
			displacement += curl * (strength * share * seconds);
		}

		if ((params.ModuleFlags & c_ModuleVelocity) != 0u)
		{
			const GPUVelocity& over = params.Velocity;
			if ((over.Flags & c_VelocityLimit) != 0u)
			{
				const float limit = Evaluate(over.SpeedLimit, age, Random(emitter, index, RandomStream::SpeedLimit), emitter, instance);
				const float speed = Length(velocity);
				if (speed > limit && speed > 0.0f)
					velocity = velocity * ((speed - Clamp01(over.Dampen) * (speed - limit)) / speed);
			}
			const glm::vec3 linear(Evaluate(over.LinearX, age, Random(emitter, index, RandomStream::VelocityX), emitter, instance),
				Evaluate(over.LinearY, age, Random(emitter, index, RandomStream::VelocityY), emitter, instance),
				Evaluate(over.LinearZ, age, Random(emitter, index, RandomStream::VelocityZ), emitter, instance));
			glm::vec3 added = over.Space == static_cast<uint32_t>(SimulationSpace::Local) ? EffectVectorToSimulation(linear, local, record)
				: WorldVectorToSimulation(linear, local, record);
			const glm::vec3 orbital = EffectVectorToSimulation(glm::vec3(Evaluate(over.OrbitalX, age, Random(emitter, index, RandomStream::OrbitalX), emitter, instance),
				Evaluate(over.OrbitalY, age, Random(emitter, index, RandomStream::OrbitalY), emitter, instance),
				Evaluate(over.OrbitalZ, age, Random(emitter, index, RandomStream::OrbitalZ), emitter, instance)), local, record);
			const float rate = Length(orbital);
			if (rate > 0.0f && seconds > 0.0f)
			{
				// About the effect's center, which is the origin of both spaces.
				const glm::vec3 turned = RotateAxisAngle(particle.Position, orbital / rate, rate * seconds);
				added += (turned - particle.Position) / seconds;
			}
			const float radial = Evaluate(over.Radial, age, Random(emitter, index, RandomStream::Radial), emitter, instance);
			const float distance = Length(particle.Position);
			if (radial != 0.0f && distance > 1.0e-6f)
				added += particle.Position * (radial / distance);
			displacement += added * seconds;
		}

		particle.Position += velocity * seconds + displacement;
		particle.Velocity = velocity;

		if ((params.ModuleFlags & c_ModuleCollision) == 0u)
			return;
		const GPUCollision& collision = params.Collision;
		const float radius = GetParticleSize(particle, emitter, instance).x * record.SizeScale * collision.RadiusScale * 0.5f;
		const float bounce = Evaluate(collision.Bounce, age, Random(emitter, index, RandomStream::Bounce), emitter, instance);
		const float friction = Clamp01(collision.Friction);
		glm::vec3 position = SimulationToWorld(particle.Position, local, record);
		glm::vec3 worldVelocity = SimulationToWorld(particle.Velocity, local, record);
		bool collided = false;
		if ((collision.Flags & c_CollisionPlanes) != 0u)
		{
			for (uint32_t plane = 0; plane < std::min(collision.PlaneCount, c_MaxCollisionPlanes); plane++)
			{
				glm::vec3 normal(collision.Planes[plane]);
				float offset = collision.Planes[plane].w;
				if ((collision.PlaneWorldMask & (1u << plane)) != 0u)
					offset = offset + Dot(normal, record.Origin);
				else
				{
					// A plane of the effect's frame: its point and normal in world space (normals take the inverse scale).
					const glm::vec3 point = Rotate(record.Rotation, record.Scale * (normal * -offset));
					normal = NormalizeOr(Rotate(record.Rotation, normal / SafeScale(record.Scale)), glm::vec3(0.0f, 1.0f, 0.0f));
					offset = -Dot(normal, point);
				}
				const float depth = radius - (Dot(normal, position) + offset);
				if (depth > 0.0f)
				{
					Respond(position, worldVelocity, normal, depth, bounce, friction);
					collided = true;
				}
			}
		}
		if ((collision.Flags & c_CollisionPrimitives) != 0u && instance.Primitives)
		{
			for (uint32_t primitiveIndex = 0; primitiveIndex < instance.PrimitiveCount; primitiveIndex++)
			{
				const GPUCollisionPrimitive& primitive = instance.Primitives[primitiveIndex];
				if (primitive.Layer >= 32u || ((collision.LayerMask >> primitive.Layer) & 1u) == 0u)
					continue;
				if (primitive.Kind == static_cast<uint32_t>(CollisionPrimitiveKind::Box))
				{
					const glm::vec3 inBox = InverseRotate(primitive.Rotation, position - primitive.Center);
					const glm::vec3 reach = primitive.HalfExtents + glm::vec3(radius);
					const glm::vec3 gap = reach - glm::abs(inBox);
					if (gap.x > 0.0f && gap.y > 0.0f && gap.z > 0.0f)
					{
						// Out through the nearest face.
						int axis = 0;
						if (gap.y < gap[axis])
							axis = 1;
						if (gap.z < gap[axis])
							axis = 2;
						glm::vec3 boxNormal(0.0f);
						boxNormal[axis] = inBox[axis] < 0.0f ? -1.0f : 1.0f;
						Respond(position, worldVelocity, Rotate(primitive.Rotation, boxNormal), gap[axis], bounce, friction);
						collided = true;
					}
				}
				else
				{
					glm::vec3 closest = primitive.Center;
					if (primitive.Kind == static_cast<uint32_t>(CollisionPrimitiveKind::Capsule))
					{
						const glm::vec3 axis = Rotate(primitive.Rotation, glm::vec3(0.0f, 1.0f, 0.0f));
						const float along = std::min(std::max(Dot(position - primitive.Center, axis), -primitive.HalfHeight), primitive.HalfHeight);
						closest = primitive.Center + axis * along;
					}
					const glm::vec3 away = position - closest;
					const float distance = Length(away);
					const float depth = primitive.Radius + radius - distance;
					if (depth > 0.0f)
					{
						Respond(position, worldVelocity, distance > 1.0e-6f ? away / distance : glm::vec3(0.0f, 1.0f, 0.0f), depth, bounce, friction);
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
			particle.Position = InverseRotate(record.Rotation, position) / SafeScale(record.Scale);
			particle.Velocity = InverseRotate(record.Rotation, worldVelocity) / SafeScale(record.Scale);
		}
		else
		{
			particle.Position = position;
			particle.Velocity = worldVelocity;
		}
		particle.Lifetime = particle.Lifetime - particle.Lifetime * Clamp01(collision.LifetimeLoss);
		if ((collision.Flags & c_CollisionKill) != 0u || Length(worldVelocity) < collision.KillBelowSpeed)
			particle.Lifetime = std::min(particle.Lifetime, particle.Age);
	}

	void UpdateParticle(GPUParticle& particle, const EmitterView& emitter, const InstanceView& instance)
	{
		const GPUInstance& record = *instance.Instance;
		const uint32_t flags = particle.Emitter & c_ParticleFlagMask;
		const uint32_t kept = !(record.StepSeconds > 0.0f) ? (flags & c_ParticleSpawned) : ((flags & c_ParticleSpawned) != 0u ? c_ParticleBorn : 0u);
		particle.Emitter = (particle.Emitter & ~c_ParticleFlagMask) | kept;
		if (!(particle.Lifetime > 0.0f) || particle.Age >= particle.Lifetime)
			return;
		if (!IsLocal(emitter))
			particle.Position -= record.OriginShift;
		particle.PreviousPosition = particle.Position;
		const float seconds = record.StepSeconds * emitter.Params->Simulation.Speed;
		if (!(seconds > 0.0f))
			return;
		particle.Age += seconds;
		if (particle.Age >= particle.Lifetime)
		{
			particle.Emitter |= c_ParticleDied;
			return;
		}
		Integrate(particle, emitter, instance, seconds, record.Time * emitter.Params->Simulation.Speed);
		particle.Rotation = PackHalves(GetParticleAngle(particle, emitter, instance), UnpackHalves(particle.Rotation).y);
		if (particle.Age >= particle.Lifetime)
			particle.Emitter |= c_ParticleDied;
	}

	GPUParticle SpawnParticle(const GPUSpawnRecord& record, uint32_t index, const EmitterView& emitter, const InstanceView& instance)
	{
		const GPUEmitterParams& params = *emitter.Params;
		const GPUInstance& effect = *instance.Instance;
		const bool local = IsLocal(emitter);
		const float stepSeconds = effect.StepSeconds * params.Simulation.Speed;
		const float offset = record.Burst != 0u ? record.FirstOffset : record.FirstOffset + static_cast<float>(index) * record.OffsetStep;
		const float remaining = std::max(1.0f - offset, 0.0f) * stepSeconds;
		const float along = Clamp01(offset);
		const uint32_t spawnIndex = record.FirstSpawn + index;
		const float cycleTime = record.Burst != 0u ? record.CycleTime : record.CycleTime + static_cast<float>(index) * record.OffsetStep * stepSeconds;
		const float cycle = GetCycleParameter(params.Simulation, cycleTime);

		ShapeSample shape;
		if ((params.ModuleFlags & c_ModuleShape) != 0u)
			shape = SampleShape(params.Shape, emitter.Emitter->Seed, spawnIndex);
		glm::vec3 position = shape.Position;
		glm::vec3 direction = shape.Direction;
		if (!local)
		{
			const glm::vec4 rotation = Nlerp(record.Start.Rotation, record.End.Rotation, along);
			const glm::vec3 scale = Mix(record.Start.Scale, record.End.Scale, along);
			position = Mix(record.Start.Position, record.End.Position, along) + Rotate(rotation, scale * shape.Position);
			direction = Rotate(rotation, shape.Direction);
		}
		GPUParticle particle = InitializeParticle(emitter, instance, spawnIndex, cycle, position, direction);
		if ((params.ModuleFlags & c_ModuleVelocity) != 0u)
			particle.Velocity += WorldVectorToSimulation(effect.Velocity, local, effect) * params.Velocity.InheritVelocity;

		if (remaining > 0.0f)
		{
			uint32_t substeps = 1;
			if (stepSeconds > 0.0f)
				substeps = std::min(std::max(static_cast<uint32_t>(std::ceil(remaining / stepSeconds)), 1u), c_MaxSpawnSubsteps);
			const float substep = remaining / static_cast<float>(substeps);
			const float noiseTime = effect.Time * params.Simulation.Speed;
			for (uint32_t step = 0; step < substeps; step++)
			{
				particle.PreviousPosition = particle.Position;
				particle.Age += substep;
				if (particle.Age >= particle.Lifetime)
					return particle;
				Integrate(particle, emitter, instance, substep, noiseTime);
				if (particle.Age >= particle.Lifetime)
				{
					particle.Emitter &= ~c_ParticleFlagMask;
					return particle;
				}
			}
			particle.Emitter &= ~c_ParticleFlagMask;
			particle.Rotation = PackHalves(GetParticleAngle(particle, emitter, instance), UnpackHalves(particle.Rotation).y);
		}
		particle.Emitter |= c_ParticleSpawned;
		return particle;
	}

	uint32_t CountChildren(const GPUParticle& parent, const EmitterView& parentEmitter, uint32_t entry)
	{
		const GPUSubEmitters& subEmitters = parentEmitter.Params->SubEmitters;
		if (entry >= subEmitters.Count || entry >= c_MaxSubEmitters)
			return 0;
		const GPUSubEmitter& sub = subEmitters.Entries[entry];
		const uint32_t trigger = sub.Trigger == static_cast<uint32_t>(SubEmitterTrigger::Birth) ? c_ParticleBorn : c_ParticleDied;
		if ((parent.Emitter & trigger) == 0u)
			return 0;
		if (sub.Probability < 1.0f
			&& ParticleRandom(parentEmitter.Emitter->Seed ^ PCGHash(entry + 1u), parent.SpawnIndex, RandomStream::SubEmitter) >= sub.Probability)
			return 0;
		return sub.Count;
	}

	GPUParticle SpawnChild(const GPUParticle& parent, const EmitterView& parentEmitter, uint32_t entry, uint32_t spawnIndex, const EmitterView& child,
		const InstanceView& instance)
	{
		const GPUSubEmitter& sub = parentEmitter.Params->SubEmitters.Entries[entry];
		const GPUEmitterParams& params = *child.Params;
		const GPUInstance& effect = *instance.Instance;
		const bool parentLocal = IsLocal(parentEmitter);
		const bool local = IsLocal(child);
		const float cycle = GetCycleParameter(params.Simulation, effect.Time * params.Simulation.Speed);

		ShapeSample shape;
		if ((params.ModuleFlags & c_ModuleShape) != 0u)
			shape = SampleShape(params.Shape, child.Emitter->Seed, spawnIndex);
		const glm::vec3 parentPosition = SimulationToWorld(parent.Position, parentLocal, effect);
		glm::vec3 position;
		glm::vec3 direction;
		if (local)
		{
			position = InverseRotate(effect.Rotation, parentPosition) / SafeScale(effect.Scale) + shape.Position;
			direction = shape.Direction;
		}
		else
		{
			position = parentPosition + Rotate(effect.Rotation, effect.Scale * shape.Position);
			direction = Rotate(effect.Rotation, shape.Direction);
		}
		GPUParticle particle = InitializeParticle(child, instance, spawnIndex, cycle, position, direction);
		if ((params.ModuleFlags & c_ModuleVelocity) != 0u)
			particle.Velocity += WorldVectorToSimulation(effect.Velocity, local, effect) * params.Velocity.InheritVelocity;
		if (sub.InheritVelocity > 0.0f)
			particle.Velocity += WorldVectorToSimulation(SimulationToWorld(parent.Velocity, parentLocal, effect), local, effect) * sub.InheritVelocity;
		if ((sub.Flags & c_InheritColor) != 0u)
		{
			const glm::vec4 color = GetParticleColor(parent, parentEmitter, instance);
			particle.ColorRG = PackHalves(color.r, color.g);
			particle.ColorBA = PackHalves(color.b, color.a);
		}
		if ((sub.Flags & c_InheritSize) != 0u)
		{
			const glm::vec2 size = GetParticleSize(parent, parentEmitter, instance);
			particle.Size = PackHalves(size.x, size.y);
		}
		if ((sub.Flags & c_InheritRotation) != 0u)
		{
			const float angle = UnpackHalves(parent.Rotation).x;
			particle.Rotation = PackHalves(angle, angle);
		}
		particle.Emitter |= c_ParticleSpawned;
		return particle;
	}

}
