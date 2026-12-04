#include "Include/Common.slang"

#include "Include/Scene.slang"

// Infinite editor grid on a world plane through the origin (the ground, y = 0, or the plane an axis view faces), drawn
// over the finished image. Each pixel intersects its view ray with the plane and writes the intersection's depth, so scene
// geometry hides the grid; or, behind the scene (an orthographic front or side view's backdrop, as Blender's), it shows
// only where nothing was drawn, wherever the plane lies. Lines are anti-aliased with screen-space derivatives. The grid has
// levels by powers of MajorEvery, as Blender's: where a level's lines get denser than the pixels it fades out and the
// next coarser level takes its place, so some level always shows however far the view is zoomed out. It may also fade out
// with distance.

struct GridParameters
{
	float4 MinorColor;
	float4 MajorColor;
	float4 AxisUColor;  // The plane's first axis (X on the ground and the front plane, Z on the side plane): its line
	float4 AxisVColor;  // The plane's second axis (Z on the ground, Y on the front and side planes)
	float Spacing;      // World units between the finest level's lines
	float MajorEvery;   // Lines of a level per line of the next coarser one
	float FadeDistance; // The grid fades out between half this distance and this distance from the camera; 0: never
	float Plane;        // 0: XZ (y = 0), 1: XY (z = 0), 2: YZ (x = 0); plus c_BehindScene when the grid lies behind the scene
};
[[vk::push_constant]] ConstantBuffer<GridParameters> u_Grid;

static float2 v_UV;
static float4 o_Color;

// Depth bias toward the camera, in depth slopes per pixel: a surface in the grid's plane (a floor at y = 0) is rasterized
// with vertex positions snapped to the subpixel grid, so its depth differs from the exact plane by up to about a pixel's
// worth of slope, most at grazing angles. Geometry further than that above the plane still hides the grid. With temporal
// anti-aliasing the scene's depth was drawn with the frame's jitter (JitterParams; the grid is not): its step is added.
static const float c_DepthSlopeBias = 2.0;

// A level's lines are fully shown while they are at least this many pixels apart, and gone at a MajorEvery-th of it (where
// they would fade anyway as denser than the pixels: LevelLines).
static const float c_LevelPixels = 4.0;

// Added to Plane: the grid is the scene's backdrop (SceneRenderOptions::GridBehindScene).
static const float c_BehindScene = 4.0;

// Coverage (0-1) of one pixel wide lines at whole grid coordinates.
float LineCoverage(float2 coordinate, float2 derivative)
{
	float2 pixels = abs(frac(coordinate - 0.5) - 0.5) / max(derivative, float2(1e-6));
	return 1.0 - min(min(pixels.x, pixels.y), 1.0);
}

// Non-premultiplied "over" compositing.
float4 Over(float4 top, float4 bottom)
{
	float alpha = top.a + bottom.a * (1.0 - top.a);
	if (alpha <= 0.0)
		return float4(0.0);
	return float4((top.rgb * top.a + bottom.rgb * bottom.a * (1.0 - top.a)) / alpha, alpha);
}

// The lines of one level `spacing` world units apart, in `color` at `alpha`; they also fade where they get denser than
// the pixels (moire).
float4 LevelLines(float2 position, float2 derivative, float spacing, float4 color, float alpha)
{
	float2 coordinate = position / spacing;
	float2 levelDerivative = derivative / spacing;
	float density = 1.0 - smoothstep(0.3, 0.6, max(levelDerivative.x, levelDerivative.y));
	return float4(color.rgb, color.a * alpha * density * LineCoverage(coordinate, levelDerivative));
}

void st_Main()
{
	// The pixel's view ray (valid for perspective and orthographic projections) meets the plane at t, in camera-relative
	// space (the plane lies at the camera's height below it); the lines are drawn at world coordinates.
	float2 ndc = UVToNDC(v_UV);
	float4 nearPoint = mul(u_Frame.InverseViewProjection, float4(ndc, 1.0, 1.0));
	float4 farPoint = mul(u_Frame.InverseViewProjection, float4(ndc, 0.5, 1.0));
	float3 origin = nearPoint.xyz / nearPoint.w;
	float3 direction = farPoint.xyz / farPoint.w - origin;
	bool behindScene = u_Grid.Plane >= c_BehindScene - 0.5;
	float plane = behindScene ? u_Grid.Plane - c_BehindScene : u_Grid.Plane;
	float3 normal = plane < 0.5 ? float3(0.0, 1.0, 0.0) : (plane < 1.5 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0));
	float t = (-dot(u_Frame.CameraPosition.xyz, normal) - dot(origin, normal)) / dot(direction, normal);
	float3 relative = origin + direction * t;
	float3 position = relative + u_Frame.CameraPosition.xyz;
	// The plane's two axes: (x, z) on the ground, (x, y) in front, (z, y) at the side.
	float2 planar = plane < 0.5 ? position.xz : (plane < 1.5 ? position.xy : position.zy);

	// Derivatives need uniform control flow: take them before discarding.
	float2 derivative = fwidth(planar); // World units per pixel
	float2 axisDistance = abs(planar.yx) / max(derivative.yx, float2(1e-6)); // In pixels: from the first axis's line, the second's

	float4 clip = mul(u_Frame.ViewProjection, float4(relative, 1.0));
	float depth = clip.z / clip.w;
	// Neighbors whose rays miss the plane give no usable slope (NaN, infinite or the whole depth range).
	float depthSlope = fwidth(depth);
	depthSlope = depthSlope < 1.0 ? depthSlope : 0.0;
	// A backdrop needs only where the ray crosses the plane, in front of the eye or behind it.
	if (!behindScene && (!(t > 0.0) || !(depth > 0.0 && depth <= 1.0)))
		discard;
	if (behindScene && !isfinite(t))
		discard;

	// The level: 0 while the finest lines are c_LevelPixels or more apart, one more for every MajorEvery times denser. The
	// finest level shown fades out over its level, the next one turns from the major color to the minor one, and the
	// one after (whose lines are some of the next one's) takes the major color: at the next whole level the three show
	// as the level above showed at its start, so the grid never jumps.
	float unitsPerPixel = max(max(derivative.x, derivative.y), 1e-9);
	float lod = max(log(unitsPerPixel * c_LevelPixels / u_Grid.Spacing) / log(max(u_Grid.MajorEvery, 1.0001)), 0.0);
	float level = floor(lod);
	float blend = smoothstep(0.0, 1.0, lod - level);
	float spacing = u_Grid.Spacing * pow(u_Grid.MajorEvery, level);
	float4 middle = lerp(u_Grid.MajorColor, u_Grid.MinorColor, blend);
	float4 color = LevelLines(planar, derivative, spacing, u_Grid.MinorColor, 1.0 - blend);
	color = Over(LevelLines(planar, derivative, spacing * u_Grid.MajorEvery, middle, 1.0), color);
	color = Over(LevelLines(planar, derivative, spacing * u_Grid.MajorEvery * u_Grid.MajorEvery, u_Grid.MajorColor, blend), color);
	color = Over(float4(u_Grid.AxisVColor.rgb, u_Grid.AxisVColor.a * (1.0 - min(axisDistance.y, 1.0))), color);
	color = Over(float4(u_Grid.AxisUColor.rgb, u_Grid.AxisUColor.a * (1.0 - min(axisDistance.x, 1.0))), color);

	if (u_Grid.FadeDistance > 0.0)
	{
		float distanceToCamera = length(relative);
		color.a *= 1.0 - smoothstep(0.5 * u_Grid.FadeDistance, u_Grid.FadeDistance, distanceToCamera);
	}
	if (color.a <= 0.0)
		discard;
	o_Color = color;
	if (behindScene)
	{
		// At the far plane (reversed-Z: 0): the depth test passes only where the scene drew nothing.
		st_FragDepth = 0.0;
		return;
	}
	float2 jitterPixels = abs(u_Frame.JitterParams.xy) * u_Frame.ViewportSize.xy * 0.5;
	st_FragDepth = min(depth + depthSlope * (c_DepthSlopeBias + max(jitterPixels.x, jitterPixels.y)), 1.0); // Reversed-Z: larger is nearer
}

// --- Entry point ---
struct ST_Input
{
	[[vk::location(0)]] float2 v_UV : TEXCOORD0;
};
struct ST_Output
{
	[[vk::location(0)]] float4 o_Color : SV_Target0;
	float st_FragDepth : SV_Depth;
};
ST_Output main(ST_Input input, float4 fragCoord : SV_Position, bool frontFacing : SV_IsFrontFace)
{
	st_FragCoord = fragCoord;
	st_FrontFacing = frontFacing;
	v_UV = input.v_UV;
	st_Main();
	ST_Output output;
	output.o_Color = o_Color;
	output.st_FragDepth = st_FragDepth;
	return output;
}
