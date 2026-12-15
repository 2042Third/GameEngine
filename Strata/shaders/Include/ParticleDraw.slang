#ifndef STRATA_PARTICLE_DRAW_SLANG
#define STRATA_PARTICLE_DRAW_SLANG

// What the particle renderer's passes share (VFX/ParticleRenderer.cpp): the view's constants and tables (set 2, beside the
// scene set 0 and the bindless table 1), and how a particle becomes a quad, which the compaction (culling and sort keys),
// the lighting (the sun's shadow at the quad's corners) and the vertex shader compute alike. Positions are camera-relative:
// an instance's origin minus the camera arrives subtracted in double (u_ParticleViewInstances).

#include "Include/Scene.slang"
#include "Include/ParticleLayouts.slang"

// ParticleViewConstants (ParticleRenderer.cpp's mirror).
struct ParticleViewConstants
{
	float4 Timing;     // x: the step alpha (Scene::GetStepAlpha), y: stretched quads' seconds when an emitter says 0
	float4 DepthRange; // x: near, y: far, z: 1 / log2(far / near) (perspective) or 1 / (far - near) (orthographic), w: 1 orthographic
	uint4 Counts;      // x: pool slots, y: emitters, z: entries of the view's instance table, w: 0
	// x: the viewport's height in pixels, y: the projection's vertical scale (Projection[1][1]), z: 1 where emission rolls off
	// against the exposure (VFX/Particle.vert), 0 where the image is not tone mapped by it
	float4 Screen;
};

// The narrowest a particle is drawn, in pixels (BuildParticleQuad).
#define ST_PARTICLE_MIN_PIXELS 1.5

// ParticleViewEmitter::Flags (per GPUEmitter index, uploaded per view).
#define ST_PARTICLE_DRAWN      1u // Its instance is in view and its texture resident: its particles are drawn
#define ST_PARTICLE_NO_TEXTURE 2u // Drawn as a soft disc instead of a texture
#define ST_PARTICLE_NORMAL_MAP 4u // Lit with the normal map in ParticleViewEmitter::NormalMap
#define ST_PARTICLE_GRAYSCALE  8u // The texture has one channel: its red is coverage, its color white
#define ST_PARTICLE_PUFF      16u // With ST_PARTICLE_NO_TEXTURE: a puff that breaks up instead of the round dot

struct ParticleViewEmitter
{
	uint Flags;
	uint Texture;   // Bindless slot of the base color and coverage
	uint NormalMap; // Bindless slot of the normal map (ST_PARTICLE_NORMAL_MAP)
	uint Padding;
};

ConstantBuffer<ParticleViewConstants> u_ParticleView : register(b4, space2);
StructuredBuffer<Particle> u_Particles : register(t70, space2);
StructuredBuffer<ParticleEmitter> u_ParticleEmitters : register(t71, space2);
StructuredBuffer<ParticleEmitterParams> u_ParticleParams : register(t72, space2);
StructuredBuffer<ParticleInstance> u_ParticleInstances : register(t73, space2);
// An instance as the view draws it (ParticleRenderer.cpp's ViewInstance), relative to the camera (subtracted in double): its
// origin (world-space particles are relative to it) and its drawn pose, interpolated between its latest step's start and end by
// the step alpha (local-space particles are in its frame: relative to its position, before its rotation and scale).
struct ParticleViewInstance
{
	float4 Origin;   // xyz: GPUInstance::Origin minus the camera
	float4 Position; // xyz: the drawn position minus the camera
	float4 Rotation; // The drawn rotation (quaternion x, y, z, w)
	float4 Scale;    // xyz: the drawn scale
};
StructuredBuffer<ParticleViewInstance> u_ParticleViewInstances : register(t74, space2);
StructuredBuffer<ParticleViewEmitter> u_ParticleViewEmitters : register(t75, space2);
StructuredBuffer<float> u_ParticleCurves : register(t76, space2);
StructuredBuffer<float4> u_ParticleParameters : register(t77, space2);
StructuredBuffer<float4> u_ParticleGradients : register(t83, space2); // ParticleSceneBuffers::Gradients (color rows)

// A drawn particle's lighting (Light.comp writes one per drawn particle, the vertex shader reads it): the ambient
// cube's six faces (+X, -X, +Y, -Y, +Z, -Z; RGB halves, irradiance over pi as surfaces take it), the sun's visibility
// at the quad's four corners, sampled inside the drawn particle (unorm8: -X-Y, +X-Y, -X+Y, +X+Y), and the fog between
// it and the camera: what reaches the camera of a radiance c is c * Transmittance + Inscattering (RGB halves).
struct ParticleLighting
{
	uint4 Data0; // Ambient faces 0-1 (x: +X rg, y: +X b and -X r, z: -X gb, w: +Y rg)
	uint4 Data1; // x: +Y b, -Y r; y: -Y gb; z: +Z rg; w: +Z b, -Z r
	uint4 Data2; // x: -Z gb; y: the sun's four corners; z: transmittance rg; w: transmittance b, inscattering r
	uint4 Data3; // x: inscattering gb; yzw: unused
};

// A particle's quad in camera-relative space: Center plus or minus AxisX and AxisY (half extents) are its corners.
struct ParticleQuad
{
	float3 Center;
	float3 AxisX;
	float3 AxisY;
	float4 Color;    // Linear, the instance's tint applied; alpha times the camera fade
	float ViewDepth; // Along the camera's forward axis
	float Age;       // Seconds, at the drawn time
	float Speed;     // Meters per second
};

float3 GetCameraAxis(uint axis)
{
	float4 direction = float4(0.0);
	direction[axis] = 1.0;
	return mul(u_Frame.InverseView, direction).xyz;
}

float EvaluateParticleValue(ParticleValue value, float parameter, float random, ParticleEmitter emitter, ParticleInstance instance)
{
	float result = value.A;
	uint first = value.Tables & 0xFFFFu;
	uint second = value.Tables >> 16u;
	uint mode = value.Mode & 0xFFu;
	float clamped = clamp(parameter, 0.0, 1.0);
	float position = clamped * float(ST_PARTICLE_CURVE_SAMPLES - 1u);
	uint low = uint(position);
	uint high = min(low + 1u, ST_PARTICLE_CURVE_SAMPLES - 1u);
	float t = position - float(low);
	if (mode == ST_PARTICLE_VALUE_RANGE)
		result = value.A + (value.B - value.A) * random;
	else if (mode == ST_PARTICLE_VALUE_CURVE || mode == ST_PARTICLE_VALUE_CURVE_RANGE)
	{
		float sampleA = 0.0;
		if (first != ST_PARTICLE_NO_ROW)
		{
			uint row = (emitter.CurveBase + first) * ST_PARTICLE_CURVE_SAMPLES;
			sampleA = lerp(u_ParticleCurves[row + low], u_ParticleCurves[row + high], t);
		}
		result = sampleA;
		if (mode == ST_PARTICLE_VALUE_CURVE_RANGE)
		{
			float sampleB = 0.0;
			if (second != ST_PARTICLE_NO_ROW)
			{
				uint row = (emitter.CurveBase + second) * ST_PARTICLE_CURVE_SAMPLES;
				sampleB = lerp(u_ParticleCurves[row + low], u_ParticleCurves[row + high], t);
			}
			result = sampleA + (sampleB - sampleA) * random;
		}
	}
	uint slot = (value.Mode >> 8u) & 0xFFu;
	if (slot < ST_PARTICLE_MAX_PARAMETERS)
		result *= u_ParticleParameters[instance.ParameterBase + slot].x;
	return result;
}

// ParticleGPU::EvaluateColor: a gradient row from the emitter's GradientBase on, times a Color parameter.
float4 EvaluateParticleColor(ParticleColorValue value, float parameter, float random, ParticleEmitter emitter, ParticleInstance instance)
{
	float4 result = value.Color;
	if (value.Table != ST_PARTICLE_NO_ROW && (value.Mode == ST_PARTICLE_COLOR_GRADIENT || value.Mode == ST_PARTICLE_COLOR_RANDOM_FROM_GRADIENT))
	{
		float position = clamp(value.Mode == ST_PARTICLE_COLOR_GRADIENT ? parameter : random, 0.0, 1.0) * float(ST_PARTICLE_CURVE_SAMPLES - 1u);
		uint low = uint(position);
		uint high = min(low + 1u, ST_PARTICLE_CURVE_SAMPLES - 1u);
		uint row = (emitter.GradientBase + value.Table) * ST_PARTICLE_CURVE_SAMPLES;
		result = lerp(u_ParticleGradients[row + low], u_ParticleGradients[row + high], position - float(low)) * value.Color;
	}
	if (value.Parameter < ST_PARTICLE_MAX_PARAMETERS)
		result *= u_ParticleParameters[instance.ParameterBase + value.Parameter];
	return result;
}

// The quad of `particle` (alive) of `emitter` with `params`, drawn at the view's step alpha.
ParticleQuad BuildParticleQuad(Particle particle, ParticleEmitter emitter, ParticleEmitterParams params)
{
	ParticleInstance instance = u_ParticleInstances[emitter.Instance];
	ParticleViewInstance viewInstance = u_ParticleViewInstances[emitter.Instance];
	float alpha = u_ParticleView.Timing.x;
	float3 local = lerp(particle.PreviousPosition, particle.Position, alpha);
	float3 velocity = particle.Velocity;
	float3 base = viewInstance.Origin.xyz;
	if (params.Simulation.Space == ST_PARTICLE_SPACE_LOCAL)
	{
		local = RotateByQuaternion(viewInstance.Rotation, local * viewInstance.Scale.xyz);
		velocity = RotateByQuaternion(viewInstance.Rotation, velocity * viewInstance.Scale.xyz);
		base = viewInstance.Position.xyz;
	}

	ParticleQuad quad;
	quad.Center = base + local;
	quad.Speed = length(velocity);
	quad.Age = max(particle.Age - (1.0 - alpha) * instance.StepSeconds, 0.0);
	// The particle keeps the size and color it spawned with; the modules over life multiply them at the drawn age, as the
	// simulation reads them (Include/ParticleMath.slang's GetParticleColor and GetParticleSize).
	float normalizedAge = particle.Lifetime > 0.0 ? clamp(quad.Age / particle.Lifetime, 0.0, 1.0) : 1.0;
	float2 colorRG = UnpackHalf2x16(particle.ColorRG);
	float2 colorBA = UnpackHalf2x16(particle.ColorBA);
	float4 color = float4(colorRG, colorBA);
	if ((params.ModuleFlags & ST_PARTICLE_MODULE_COLOR_OVER_LIFE) != 0u)
	{
		float4 tint = EvaluateParticleColor(params.ColorOverLife.Color, normalizedAge,
			ParticleRandom(emitter.Seed, particle.SpawnIndex, ST_PARTICLE_STREAM_COLOR_OVER_LIFE), emitter, instance);
		float alphaOverLife = EvaluateParticleValue(params.ColorOverLife.Alpha, normalizedAge,
			ParticleRandom(emitter.Seed, particle.SpawnIndex, ST_PARTICLE_STREAM_ALPHA_OVER_LIFE), emitter, instance);
		color *= tint;
		color.a *= alphaOverLife;
	}
	quad.Color = color * instance.Tint;

	bool orthographic = u_ParticleView.DepthRange.w > 0.5;
	float3 forward = u_Frame.CameraForward.xyz;
	quad.ViewDepth = dot(quad.Center, forward);
	float cameraDistance = orthographic ? quad.ViewDepth : length(quad.Center);
	float3 toCamera = orthographic ? -forward : (cameraDistance > 1e-6 ? -quad.Center / cameraDistance : -forward);

	// The size, held between the smallest and largest share of the viewport's height it may cover.
	float2 size = UnpackHalf2x16(particle.Size);
	if ((params.ModuleFlags & ST_PARTICLE_MODULE_SIZE_OVER_LIFE) != 0u)
	{
		ParticleSizeOverLife over = params.SizeOverLife;
		float scale = EvaluateParticleValue(over.Size, normalizedAge, ParticleRandom(emitter.Seed, particle.SpawnIndex, ST_PARTICLE_STREAM_SIZE_OVER_LIFE),
			emitter, instance);
		float scaleY = (over.Flags & ST_PARTICLE_SIZE_SEPARATE_AXES) != 0u ? EvaluateParticleValue(over.SizeY, normalizedAge,
			ParticleRandom(emitter.Seed, particle.SpawnIndex, ST_PARTICLE_STREAM_SIZE_Y_OVER_LIFE), emitter, instance) : scale;
		size *= float2(scale, scaleY);
	}
	size = abs(size) * instance.SizeScale;
	float pixelsPerMeter = u_ParticleView.Screen.y * 0.5 / (orthographic ? 1.0 : max(quad.ViewDepth, 1e-4));
	float largest = max(size.x, size.y) * pixelsPerMeter; // In shares of the viewport's height
	if (params.Renderer.ScreenSize.y > 0.0 && largest > params.Renderer.ScreenSize.y)
		size *= params.Renderer.ScreenSize.y / largest;
	else if (params.Renderer.ScreenSize.x > 0.0 && largest > 0.0 && largest < params.Renderer.ScreenSize.x)
		size *= params.Renderer.ScreenSize.x / largest;
	// Never thinner than ST_PARTICLE_MIN_PIXELS along either axis: a smaller extent is drawn that wide with the coverage
	// lowered by as much, so the particle keeps its light and covers a pixel center wherever it is (sparks neither flicker nor
	// vanish without temporal anti-aliasing). Each axis widens by its drawn extent: a stretched quad's length is its streak.
	float pixelsPerMeterOnScreen = pixelsPerMeter * u_ParticleView.Screen.x;
	float2 widen = max(ST_PARTICLE_MIN_PIXELS / max(size * pixelsPerMeterOnScreen, 1e-6), 1.0);

	float angle = UnpackHalf2x16(particle.Rotation).x;
	float sine = sin(angle);
	float cosine = cos(angle);
	float3 right = GetCameraAxis(0u);
	float3 up = GetCameraAxis(1u);
	uint mode = params.Renderer.Mode;
	if (mode == ST_PARTICLE_RENDER_STRETCHED)
	{
		// Along the velocity as the camera sees it, speed times the stretch seconds long (at least the size).
		float3 across = velocity - toCamera * dot(velocity, toCamera);
		float acrossLength = length(across);
		if (acrossLength > 1e-5)
		{
			float seconds = params.Renderer.StretchSeconds > 0.0 ? params.Renderer.StretchSeconds : u_ParticleView.Timing.y;
			float3 along = across / acrossLength;
			float3 side = normalize(cross(along, toCamera));
			float streak = max(quad.Speed * seconds, size.y);
			widen.y = max(ST_PARTICLE_MIN_PIXELS / max(streak * pixelsPerMeterOnScreen, 1e-6), 1.0);
			size = float2(size.x * widen.x, streak * widen.y);
			quad.AxisY = along * (0.5 * size.y);
			quad.AxisX = side * (0.5 * size.x);
		}
		else
		{
			size *= widen;
			quad.AxisX = right * (0.5 * size.x);
			quad.AxisY = up * (0.5 * size.y);
		}
	}
	else if (mode == ST_PARTICLE_RENDER_HORIZONTAL)
	{
		size *= widen;
		quad.AxisX = float3(cosine, 0.0, sine) * (0.5 * size.x);
		quad.AxisY = float3(-sine, 0.0, cosine) * (0.5 * size.y);
	}
	else if (mode == ST_PARTICLE_RENDER_VERTICAL)
	{
		size *= widen;
		float3 flat = float3(right.x, 0.0, right.z);
		float flatLength = length(flat);
		quad.AxisX = (flatLength > 1e-5 ? flat / flatLength : float3(1.0, 0.0, 0.0)) * (0.5 * size.x);
		quad.AxisY = float3(0.0, 0.5 * size.y, 0.0);
	}
	else
	{
		size *= widen;
		quad.AxisX = (right * cosine + up * sine) * (0.5 * size.x);
		quad.AxisY = (up * cosine - right * sine) * (0.5 * size.y);
	}
	quad.Color.a /= widen.x * widen.y;
	// The pivot moves the quad's center by shares of its size.
	quad.Center -= 2.0 * (quad.AxisX * params.Renderer.Pivot.x + quad.AxisY * params.Renderer.Pivot.y);

	// Invisible at CameraFade.x meters, whole from CameraFade.y on.
	float2 cameraFade = params.Renderer.CameraFade;
	if (cameraFade.y > cameraFade.x)
		quad.Color.a *= clamp((cameraDistance - cameraFade.x) / (cameraFade.y - cameraFade.x), 0.0, 1.0);
	else if (cameraFade.x > 0.0 && cameraDistance < cameraFade.x)
		quad.Color.a = 0.0;
	return quad;
}

// Whether any of the quad is in the view's frustum (its bounding sphere against the clip planes).
bool IsParticleQuadVisible(ParticleQuad quad)
{
	if (!(quad.Color.a > 0.0))
		return false;
	float radius = length(quad.AxisX) + length(quad.AxisY);
	float4 clip = mul(u_Frame.UnjitteredViewProjection, float4(quad.Center, 1.0));
	// The sphere's reach in clip units along x and y is at most its radius times the projection's scale on each axis.
	float reachX = radius * abs(u_Frame.Projection[0][0]);
	float reachY = radius * abs(u_Frame.Projection[1][1]);
	bool orthographic = u_ParticleView.DepthRange.w > 0.5;
	float w = orthographic ? 1.0 : clip.w;
	if (!orthographic && quad.ViewDepth + radius <= u_ParticleView.DepthRange.x)
		return false;
	if (quad.ViewDepth - radius >= u_ParticleView.DepthRange.y)
		return false;
	return abs(clip.x) - reachX <= w && abs(clip.y) - reachY <= w;
}

// The sort key: the view depth quantized to 24 bits, far first (smaller), under the emitter's sort bias (higher draws later).
uint GetParticleSortKey(ParticleQuad quad, int sortBias)
{
	float nearPlane = u_ParticleView.DepthRange.x;
	float position = u_ParticleView.DepthRange.w > 0.5 ? (quad.ViewDepth - nearPlane) * u_ParticleView.DepthRange.z
		: log2(max(quad.ViewDepth, nearPlane) / nearPlane) * u_ParticleView.DepthRange.z;
	uint quantized = uint(clamp(position, 0.0, 1.0) * 16777215.0);
	uint bias = uint(clamp(sortBias + 128, 0, 255));
	return (bias << 24u) | (16777215u - quantized);
}

// The flipbook's two frames and their blend at `age` (frames count across rows from the top left).
struct ParticleFrames
{
	float4 First;  // xy: the cell's top-left UV, zw: its size
	float4 Second;
	float Blend;   // Of Second over First
};

ParticleFrames GetParticleFrames(Particle particle, ParticleEmitter emitter, ParticleEmitterParams params, float age, float speed)
{
	ParticleFrames frames;
	frames.First = float4(0.0, 0.0, 1.0, 1.0);
	frames.Second = frames.First;
	frames.Blend = 0.0;
	if ((params.ModuleFlags & ST_PARTICLE_MODULE_FLIPBOOK) == 0u)
		return frames;
	ParticleFlipbook flipbook = params.Flipbook;
	uint columns = max(flipbook.Columns, 1u);
	uint rows = max(flipbook.Rows, 1u);
	uint count = columns * rows;
	float frame = 0.0;
	if (flipbook.Mode == ST_PARTICLE_FLIPBOOK_FRAMES_PER_SECOND)
		frame = age * flipbook.FramesPerSecond;
	else if (flipbook.Mode == ST_PARTICLE_FLIPBOOK_BY_SPEED)
		frame = clamp((speed - flipbook.SpeedMin) / max(flipbook.SpeedMax - flipbook.SpeedMin, 1e-5), 0.0, 1.0) * float(count - 1u);
	else
		frame = clamp(age / max(particle.Lifetime, 1e-6), 0.0, 1.0) * flipbook.Cycles * float(count);
	ParticleInstance instance = u_ParticleInstances[emitter.Instance];
	float random = ParticleRandom(emitter.Seed, particle.SpawnIndex, ST_PARTICLE_STREAM_START_FRAME);
	frame += EvaluateParticleValue(flipbook.StartFrame, 0.0, random, emitter, instance);
	// Over its life the last frame of the last cycle holds to the end instead of blending or wrapping to the first; by speed
	// the frames stop at both ends; frames per second loop.
	float whole = floor(frame);
	uint first;
	uint second;
	if (flipbook.Mode == ST_PARTICLE_FLIPBOOK_BY_SPEED)
	{
		first = uint(clamp(whole, 0.0, float(count - 1u)));
		second = min(first + 1u, count - 1u);
	}
	else if (flipbook.Mode == ST_PARTICLE_FLIPBOOK_OVER_LIFE && frame >= max(flipbook.Cycles, 1.0) * float(count) - 1.0)
	{
		first = count - 1u;
		second = first;
	}
	else
	{
		float wrapped = whole - floor(whole / float(count)) * float(count);
		first = min(uint(wrapped), count - 1u);
		second = (first + 1u) % count;
	}
	if ((flipbook.Flags & ST_PARTICLE_FLIPBOOK_BLEND) != 0u)
		frames.Blend = clamp(frame - whole, 0.0, 1.0);
	float2 cell = float2(1.0 / float(columns), 1.0 / float(rows));
	frames.First = float4(float2(float(first % columns), float(first / columns)) * cell, cell);
	frames.Second = float4(float2(float(second % columns), float(second / columns)) * cell, cell);
	return frames;
}

#endif
