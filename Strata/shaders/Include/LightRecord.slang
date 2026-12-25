#ifndef STRATA_LIGHT_RECORD_SLANG
#define STRATA_LIGHT_RECORD_SLANG

// A light of the scene as its GPU copy holds it (RenderData::LightRecord, SceneRenderData.h; keep them in sync), in world space.
struct LightRecord
{
	float4 PositionRange; // xyz: world position, w: range
	float4 Color;         // rgb: color * intensity, w: 1 / range^2
	float4 DirectionType; // xyz: direction, w: type
	float4 SpotAngles;    // x: cos(inner), y: cos(outer), z: 1 when drawn, w: 1 when it casts shadows
	float4 Bounds;        // xyz: world center, w: radius
	float4 Source;        // x: the source radius in meters (highlights only), y: a rect light's 1 when two-sided
	float4 AxisX;         // A rect light's face (LightShape::AxisX; 0 for point and spot lights)
	float4 AxisY;
};

#endif
