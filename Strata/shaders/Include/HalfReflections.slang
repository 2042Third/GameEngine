#ifndef ST_HALF_REFLECTIONS_SLANG
#define ST_HALF_REFLECTIONS_SLANG

// Which pixels half-resolution screen-space reflections stand for (Effects/ScreenSpaceReflectionsSpatial.comp traces them and
// Effects/ReflectionResolve.comp weighs them, both with ST_HALF_TRACE).

// Another pixel of a block is taken only if its surface is smoother by this much.
static const float c_MuchSmoother = 0.25;

// The pixel a texel of the trace stands for: the first of its 2x2 block, or, where another shows a much smoother surface, that one. Along the
// line where a wall meets a wet floor the frame's offset decides which of the two the first pixel shows: the texel would hold the floor's reflection
// in some frames and nothing in others.
int2 GetHalfTracePixel(Texture2D<float4> depths, Texture2D<float4> surfaces, int2 texel, int2 size)
{
	static const float c_Nothing = 2.0; // Rougher than any surface
	int2 pixel = texel * 2;
	float smoothest = c_Nothing + 2.0 * c_MuchSmoother;
	for (int index = 0; index < 4; index++)
	{
		int2 candidate = min(texel * 2 + int2(index & 1, index >> 1), size - 1);
		float roughness = depths.Load(int3(candidate, 0)).r > 0.0 ? surfaces.Load(int3(candidate, 0)).z : c_Nothing;
		if (roughness < smoothest - c_MuchSmoother)
		{
			smoothest = roughness;
			pixel = candidate;
		}
	}
	return pixel;
}

#endif
