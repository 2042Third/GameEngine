#ifndef STRATA_CURLNOISE_SLANG
#define STRATA_CURLNOISE_SLANG

#include "Include/ParticleData.slang"

// Simplex noise with analytic gradients and the curl noise of particles (the Noise module): the twin of ParticleMath.cpp's
// SimplexNoise3, SimplexNoise2 and CurlNoise, in the same order of operations. Lattice gradients come from an integer hash
// of the cell and a seed (PCGHash), not a permutation table, so the CPU and GPU pick the same ones. Written for Strata
// after Perlin's simplex noise ("Improving Noise", 2002) and Gustavson's "Simplex noise demystified" (2005); the
// curl of noise potentials is Bridson, Hourihan and Nordenstam's "Curl-Noise for Procedural Fluid Flow" (2007).

static const float3 c_NoiseGradients3[12] = {
	float3(1.0, 1.0, 0.0), float3(-1.0, 1.0, 0.0), float3(1.0, -1.0, 0.0), float3(-1.0, -1.0, 0.0),
	float3(1.0, 0.0, 1.0), float3(-1.0, 0.0, 1.0), float3(1.0, 0.0, -1.0), float3(-1.0, 0.0, -1.0),
	float3(0.0, 1.0, 1.0), float3(0.0, -1.0, 1.0), float3(0.0, 1.0, -1.0), float3(0.0, -1.0, -1.0)
};

static const float2 c_NoiseGradients2[8] = {
	float2(1.0, 0.0), float2(-1.0, 0.0), float2(0.0, 1.0), float2(0.0, -1.0),
	float2(0.70710678, 0.70710678), float2(-0.70710678, 0.70710678), float2(0.70710678, -0.70710678), float2(-0.70710678, -0.70710678)
};

uint NoiseLatticeHash3(int x, int y, int z, uint seed)
{
	return PCGHash(uint(x) ^ PCGHash(uint(y) ^ PCGHash(uint(z) ^ seed)));
}

uint NoiseLatticeHash2(int x, int y, uint seed)
{
	return PCGHash(uint(x) ^ PCGHash(uint(y) ^ seed));
}

float NoiseDot3(float3 a, float3 b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

// The kernel reaches r^2 = 0.5 (not 0.6, which jumps at simplex faces): ParticleMath.cpp's AddCorner3.
void NoiseAddCorner3(float3 offset, int x, int y, int z, uint seed, inout float value, inout float3 gradient)
{
	float falloff = 0.5 - NoiseDot3(offset, offset);
	if (falloff > 0.0)
	{
		float3 g = c_NoiseGradients3[NoiseLatticeHash3(x, y, z, seed) % 12u];
		float falloff2 = falloff * falloff;
		float falloff4 = falloff2 * falloff2;
		float along = NoiseDot3(g, offset);
		value += falloff4 * along;
		gradient += g * falloff4 - offset * (8.0 * falloff2 * falloff * along);
	}
}

void NoiseAddCorner2(float2 offset, int x, int y, uint seed, inout float value, inout float2 gradient)
{
	float falloff = 0.5 - (offset.x * offset.x + offset.y * offset.y);
	if (falloff > 0.0)
	{
		float2 g = c_NoiseGradients2[NoiseLatticeHash2(x, y, seed) % 8u];
		float falloff2 = falloff * falloff;
		float falloff4 = falloff2 * falloff2;
		float along = g.x * offset.x + g.y * offset.y;
		value += falloff4 * along;
		gradient += g * falloff4 - offset * (8.0 * falloff2 * falloff * along);
	}
}

// (d/dx, d/dy, d/dz, value).
float4 SimplexNoise3(float3 p, uint seed)
{
	float skew = 1.0 / 3.0;
	float unskew = 1.0 / 6.0;
	float s = (p.x + p.y + p.z) * skew;
	float cellX = floor(p.x + s);
	float cellY = floor(p.y + s);
	float cellZ = floor(p.z + s);
	float t = (cellX + cellY + cellZ) * unskew;
	float3 offset0 = float3(p.x - (cellX - t), p.y - (cellY - t), p.z - (cellZ - t));

	float3 corner1;
	float3 corner2;
	if (offset0.x >= offset0.y)
	{
		if (offset0.y >= offset0.z)
		{
			corner1 = float3(1.0, 0.0, 0.0);
			corner2 = float3(1.0, 1.0, 0.0);
		}
		else if (offset0.x >= offset0.z)
		{
			corner1 = float3(1.0, 0.0, 0.0);
			corner2 = float3(1.0, 0.0, 1.0);
		}
		else
		{
			corner1 = float3(0.0, 0.0, 1.0);
			corner2 = float3(1.0, 0.0, 1.0);
		}
	}
	else
	{
		if (offset0.y < offset0.z)
		{
			corner1 = float3(0.0, 0.0, 1.0);
			corner2 = float3(0.0, 1.0, 1.0);
		}
		else if (offset0.x < offset0.z)
		{
			corner1 = float3(0.0, 1.0, 0.0);
			corner2 = float3(0.0, 1.0, 1.0);
		}
		else
		{
			corner1 = float3(0.0, 1.0, 0.0);
			corner2 = float3(1.0, 1.0, 0.0);
		}
	}
	float3 offset1 = offset0 - corner1 + float3(unskew, unskew, unskew);
	float3 offset2 = offset0 - corner2 + float3(2.0 * unskew, 2.0 * unskew, 2.0 * unskew);
	float3 offset3 = offset0 - float3(1.0, 1.0, 1.0) + float3(3.0 * unskew, 3.0 * unskew, 3.0 * unskew);
	int x = int(cellX);
	int y = int(cellY);
	int z = int(cellZ);

	float value = 0.0;
	float3 gradient = float3(0.0, 0.0, 0.0);
	NoiseAddCorner3(offset0, x, y, z, seed, value, gradient);
	NoiseAddCorner3(offset1, x + int(corner1.x), y + int(corner1.y), z + int(corner1.z), seed, value, gradient);
	NoiseAddCorner3(offset2, x + int(corner2.x), y + int(corner2.y), z + int(corner2.z), seed, value, gradient);
	NoiseAddCorner3(offset3, x + 1, y + 1, z + 1, seed, value, gradient);
	return float4(gradient * 72.0, value * 72.0);
}

// (d/dx, d/dy, value).
float3 SimplexNoise2(float2 p, uint seed)
{
	float skew = 0.36602540378;
	float unskew = 0.21132486541;
	float s = (p.x + p.y) * skew;
	float cellX = floor(p.x + s);
	float cellY = floor(p.y + s);
	float t = (cellX + cellY) * unskew;
	float2 offset0 = float2(p.x - (cellX - t), p.y - (cellY - t));
	float2 corner1 = offset0.x > offset0.y ? float2(1.0, 0.0) : float2(0.0, 1.0);
	float2 offset1 = offset0 - corner1 + float2(unskew, unskew);
	float2 offset2 = offset0 - float2(1.0, 1.0) + float2(2.0 * unskew, 2.0 * unskew);
	int x = int(cellX);
	int y = int(cellY);

	float value = 0.0;
	float2 gradient = float2(0.0, 0.0);
	NoiseAddCorner2(offset0, x, y, seed, value, gradient);
	NoiseAddCorner2(offset1, x + int(corner1.x), y + int(corner1.y), seed, value, gradient);
	NoiseAddCorner2(offset2, x + 1, y + 1, seed, value, gradient);
	return float3(gradient * 70.0, value * 70.0);
}

float3 CurlNoise(float3 p, uint seed, uint octaves, bool high)
{
	float3 total = float3(0.0, 0.0, 0.0);
	float frequency = 1.0;
	float amplitude = 1.0;
	uint count = min(max(octaves, 1u), 4u);
	for (uint octave = 0u; octave < count; octave++)
	{
		float3 q = p * frequency;
		uint seedA = PCGHash(seed + octave * 3u);
		uint seedB = PCGHash(seed + octave * 3u + 1u);
		uint seedC = PCGHash(seed + octave * 3u + 2u);
		float3 curl;
		if (high)
		{
			float4 a = SimplexNoise3(q, seedA);
			float4 b = SimplexNoise3(q, seedB);
			float4 c = SimplexNoise3(q, seedC);
			curl = float3(c.y - b.z, a.z - c.x, b.x - a.y);
		}
		else
		{
			float3 a = SimplexNoise2(float2(q.y, q.z), seedA);
			float3 b = SimplexNoise2(float2(q.z, q.x), seedB);
			float3 c = SimplexNoise2(float2(q.x, q.y), seedC);
			curl = float3(c.y - b.x, a.y - c.x, b.y - a.x);
		}
		total += curl * amplitude;
		frequency *= 2.0;
		amplitude *= 0.5;
	}
	return total;
}

#endif
