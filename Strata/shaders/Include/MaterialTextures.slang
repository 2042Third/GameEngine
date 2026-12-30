#ifndef STRATA_MATERIAL_TEXTURES_SLANG
#define STRATA_MATERIAL_TEXTURES_SLANG

// Sampling material textures through the texture table (fragment shaders only: it takes screen-space derivatives), and where
// a material reads them on a surface (GetMaterialUV): the one projection every pass that samples materials uses (the forward
// pass, the depth prepass with its entity ids and selection mask, the alpha-masked shadow casters; both draw paths).
//
// Box-projected, rippling and coated materials draw with pipelines of their own, which set c_MaterialForms
// (SceneRenderer::GetMaterialSpecialization; the draws' batches and buckets keep them apart from the others). In every other pipeline
// GetMaterialUV returns the mesh's coordinates and GetShadingNormal the normal map's whatever the material says, so the driver drops
// the box's and the ripples' code, their derivatives and sampling branches from the shader: with the box's in, mesh-projected draws
// took more registers and lost up to 6% of the opaque pass. The forward pass drops the clear coat (up to 10% of it) and what only
// tools draw with (up to 5%) in the same way (Scene/Forward.frag).

#include "Include/Ripples.slang"
#include "Include/Scene.slang"

// The anisotropy of the material samplers (Renderer.cpp, SceneRenderer.cpp): what the hardware's level of detail divides
// the longer footprint axis by.
#define ST_MATERIAL_MAX_ANISOTROPY 16.0

// What the materials a pipeline draws and its frame need (SceneRenderer::GetMaterialSpecialization sets specialization constant 0 to
// RenderData::c_MaterialForm* bits). A bit that is missing says that nothing drawn with the pipeline has it: code asks the constant
// first, then the material or the frame.
#define ST_MATERIAL_FORM_BOX     1u // Box projections
#define ST_MATERIAL_FORM_RIPPLES 2u // Ripples: only in scenes with a rippling material
#define ST_MATERIAL_FORM_COAT    4u // Clear coats: only in scenes with a coated material
#define ST_MATERIAL_FORM_TOOLS   8u // The lighting debug views, reflection probes' captures and what a capture turned off
[vk::constant_id(0)] const uint c_MaterialForms = 0u;

// Where a material's textures are read at a pixel (GetMaterialUV): the tiled and offset texture coordinates; for the box
// projections also their screen-space derivatives, taken from the projection's own (SampleGrad: the levels of detail do not
// break where neighboring pixels lie on faces of another axis), and the world direction the texture's u runs along (its v
// runs along -cross(normal, tangent): the tangent frame's sign is always -1, as on the built-in cube).
struct MaterialUV
{
	float2 UV;
	float2 Dx;
	float2 Dy;
	float3 Tangent;
	bool Box;
};

// The box projection (MaterialUVProjection) of a camera-relative position: the axis the surface's geometric `normal` (any length,
// on the triangle's front side) points along most, ties going to Y, then X (a 45-degree slope keeps one axis however its
// derivatives round), with the texture laid in meters, upright on the sides. Box object measures in the instance's axes times
// its scale (the world matrix's columns; a mirroring transform takes the mirror on its X axis, so no face shows its texture
// mirrored), with the face's center of a 1 m cube at the texture's center: the built-in cube's six faces read exactly its
// texture coordinates. Box world measures in the world's axes from the world's origin, the camera's place in each tile coming
// from u_MaterialViews, worked out in double, so the projection keeps its precision far from the origin. `positionDx` and
// `positionDy` are the footprint's axes on the surface: a pixel's derivatives (GetMaterialUV) or a ray's cone
// (Include/RayHit.slang).
MaterialUV ProjectMaterialBox(MaterialData material, InstanceData instance, float3 relativePosition, float3 positionDx, float3 positionDy, float3 normal)
{
	MaterialUV result;
	uint projection = material.Flags & (ST_MATERIAL_BOX_OBJECT | ST_MATERIAL_BOX_WORLD);
	float3 position = relativePosition;
	float3 axisX = float3(1.0, 0.0, 0.0);
	float3 axisY = float3(0.0, 1.0, 0.0);
	float3 axisZ = float3(0.0, 0.0, 1.0);
	if (projection == ST_MATERIAL_BOX_OBJECT)
	{
		float3 column0 = float3(instance.WorldRows[0].x, instance.WorldRows[1].x, instance.WorldRows[2].x);
		float3 column1 = float3(instance.WorldRows[0].y, instance.WorldRows[1].y, instance.WorldRows[2].y);
		float3 column2 = float3(instance.WorldRows[0].z, instance.WorldRows[1].z, instance.WorldRows[2].z);
		float scale0 = max(length(column0), 1e-20);
		if ((instance.Flags & ST_INSTANCE_MIRRORED) != 0u)
			scale0 = -scale0;
		axisX = column0 / scale0;
		axisY = column1 / max(length(column1), 1e-20);
		axisZ = column2 / max(length(column2), 1e-20);
		// The pixel relative to the instance's origin (both camera-relative), in the instance's axes: its meters.
		float3 translation = float3(instance.WorldRows[0].w, instance.WorldRows[1].w, instance.WorldRows[2].w) - u_Frame.CameraPosition.xyz;
		float3 local = relativePosition - translation;
		position = float3(dot(axisX, local), dot(axisY, local), dot(axisZ, local));
		positionDx = float3(dot(axisX, positionDx), dot(axisY, positionDx), dot(axisZ, positionDx));
		positionDy = float3(dot(axisX, positionDy), dot(axisY, positionDy), dot(axisZ, positionDy));
		normal = float3(dot(axisX, normal), dot(axisY, normal), dot(axisZ, normal));
	}

	// The face's right and up in the projection's axes, as the built-in cube lays its faces (MeshFactory::CreateCube).
	float3 magnitude = abs(normal);
	float largest = max(magnitude.x, max(magnitude.y, magnitude.z));
	float tie = largest * 1e-3;
	float3 right;
	float3 up;
	if (magnitude.y >= largest - tie)
	{
		right = float3(1.0, 0.0, 0.0);
		up = float3(0.0, 0.0, normal.y >= 0.0 ? -1.0 : 1.0);
	}
	else if (magnitude.x >= largest - tie)
	{
		right = float3(0.0, 0.0, normal.x >= 0.0 ? -1.0 : 1.0);
		up = float3(0.0, 1.0, 0.0);
	}
	else
	{
		right = float3(normal.z >= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
		up = float3(0.0, 1.0, 0.0);
	}
	float2 tiling = material.UVTransform.xy;
	// Box object centers the texture on the entity's origin (the built-in cube reads its own coordinates); box world starts its
	// tiles at the world's origin, so tile edges fall on whole meters at a tile per meter (on grid-snapped block edges).
	float center = projection == ST_MATERIAL_BOX_OBJECT ? 0.5 : 0.0;
	result.UV = float2(dot(right, position) + center, center - dot(up, position)) * tiling + material.UVTransform.zw;
	if (projection == ST_MATERIAL_BOX_WORLD)
	{
		// The camera's world position in tiles, but for whole tiles: x of X and z of Z along u (right is X or Z), y of Y and w of
		// Z along v (up is Y or Z).
		float4 camera = u_MaterialViews[material.ProjectionIndex];
		result.UV += float2(dot(right, float3(camera.x, 0.0, camera.z)), -dot(up, float3(0.0, camera.y, camera.w)));
	}
	result.Dx = float2(dot(right, positionDx), -dot(up, positionDx)) * tiling;
	result.Dy = float2(dot(right, positionDy), -dot(up, positionDy)) * tiling;
	result.Tangent = axisX * right.x + axisY * right.y + axisZ * right.z;
	result.Box = true;
	return result;
}

// The texture coordinates of a material at a pixel: the mesh's (`texCoord`, tiled and offset) for UV projection Mesh and for
// skinned instances, else the box projection of the pixel's camera-relative position by the triangle's own normal (from the
// position's derivatives and the triangle's own facing). `frontFacing` is the triangle's own front (passes that draw back faces
// cull the front ones rather than reversing the winding). Takes derivatives: call it in control flow uniform over a quad (it
// branches on the material only), before any discard.
MaterialUV GetMaterialUV(MaterialData material, InstanceData instance, float2 texCoord, float3 relativePosition, bool frontFacing)
{
	uint projection = material.Flags & (ST_MATERIAL_BOX_OBJECT | ST_MATERIAL_BOX_WORLD);
	if ((c_MaterialForms & ST_MATERIAL_FORM_BOX) == 0u || projection == 0u || (instance.Flags & ST_INSTANCE_SKINNED) != 0u)
	{
		MaterialUV result;
		result.UV = TransformUV(material, texCoord);
		result.Dx = float2(0.0, 0.0);
		result.Dy = float2(0.0, 0.0);
		result.Tangent = float3(0.0, 0.0, 0.0);
		result.Box = false;
		return result;
	}
	float3 positionDx = ddx(relativePosition);
	float3 positionDy = ddy(relativePosition);
	// The screen's axes (right, down) span the triangle's plane; their cross product points away from the viewer, and a front
	// face faces the viewer: the triangle's front-side normal either way.
	float3 across = cross(positionDx, positionDy);
	return ProjectMaterialBox(material, instance, relativePosition, positionDx, positionDy, frontFacing ? -across : across);
}

// The texture of a texture table index at `uv`. An entry with a minimum level of detail (a texture fading in levels it
// just gained, TextureTable::SetFadeIn) is sampled with its gradients scaled up until the level of detail the hardware
// picks reaches that minimum: both axes by the same factor, so anisotropic filtering keeps the footprint's shape.
// Renderers of single images (captures, thumbnails: SceneRendererSpecification::FadeTextureLevels false) skip the fade.
float4 SampleMaterialTexture(uint textureIndex, float2 uv)
{
	uint2 entry = u_TextureTable[textureIndex];
	uint packedSlot = entry.x;
	uint slot = packedSlot & 0xFFFFFFu;
	uint samplerIndex = min((packedSlot >> 24) & 0x7Fu, uint(ST_SAMPLER_COUNT - 1));
	float minLod = asfloat(entry.y);
	// Taken in uniform control flow, for the fade below.
	float2 uvDx = ddx(uv);
	float2 uvDy = ddy(uv);
	float4 value;
	if (minLod > 0.0 && u_Frame.MaterialParams.x != 0.0)
	{
		float2 size = float2(TextureSize(u_Textures[NonUniformResourceIndex(slot)], 0));
		float lengthX = length(uvDx * size);
		float lengthY = length(uvDy * size);
		// The anisotropic level of detail: the shorter axis, unless the longer one exceeds the anisotropy it filters with.
		float footprint = max(min(lengthX, lengthY), max(lengthX, lengthY) / ST_MATERIAL_MAX_ANISOTROPY);
		float lod = log2(max(footprint, 1e-8));
		float scale = exp2(max(minLod - lod, 0.0));
		value = u_Textures[NonUniformResourceIndex(slot)].SampleGrad(u_Samplers[NonUniformResourceIndex(samplerIndex)], uv, uvDx * scale, uvDy * scale);
	}
	else
	{
		value = u_Textures[NonUniformResourceIndex(slot)].Sample(u_Samplers[NonUniformResourceIndex(samplerIndex)], uv);
	}
	return (packedSlot & ST_TEXTURE_SLOT_GRAYSCALE) != 0u ? float4(value.rrr, 1.0) : value;
}

// The texture of a texture table index at given coordinates and derivatives (the box projections'), with the same fade of
// raised levels.
float4 SampleMaterialTextureGrad(uint textureIndex, float2 uv, float2 uvDx, float2 uvDy)
{
	uint2 entry = u_TextureTable[textureIndex];
	uint packedSlot = entry.x;
	uint slot = packedSlot & 0xFFFFFFu;
	uint samplerIndex = min((packedSlot >> 24) & 0x7Fu, uint(ST_SAMPLER_COUNT - 1));
	float minLod = asfloat(entry.y);
	float scale = 1.0;
	if (minLod > 0.0 && u_Frame.MaterialParams.x != 0.0)
	{
		float2 size = float2(TextureSize(u_Textures[NonUniformResourceIndex(slot)], 0));
		float lengthX = length(uvDx * size);
		float lengthY = length(uvDy * size);
		float footprint = max(min(lengthX, lengthY), max(lengthX, lengthY) / ST_MATERIAL_MAX_ANISOTROPY);
		scale = exp2(max(minLod - log2(max(footprint, 1e-8)), 0.0));
	}
	float4 value = u_Textures[NonUniformResourceIndex(slot)].SampleGrad(u_Samplers[NonUniformResourceIndex(samplerIndex)], uv, uvDx * scale, uvDy * scale);
	return (packedSlot & ST_TEXTURE_SLOT_GRAYSCALE) != 0u ? float4(value.rrr, 1.0) : value;
}

// The texture of a texture table index where a material reads it (GetMaterialUV): the mesh's coordinates as before, the box
// projections' with their own derivatives.
float4 SampleMaterialTexture(uint textureIndex, MaterialUV uv)
{
	if (uv.Box)
		return SampleMaterialTextureGrad(textureIndex, uv.UV, uv.Dx, uv.Dy);
	return SampleMaterialTexture(textureIndex, uv.UV);
}

// One channel of a sampled map (0 R, 1 G, 2 B, 3 A).
float SelectMapChannel(float4 value, uint channel)
{
	return channel == 0u ? value.r : (channel == 1u ? value.g : (channel == 2u ? value.b : value.a));
}

// The material's roughness, metallic and occlusion maps at `uv` (each map's value from its channel, before the material's
// factors), occlusion only where `withOcclusion`. A texture two of the maps name (a packed map, or none: the white texture) is
// sampled once, so only materials with separate maps pay for more samples. Every material's pixels of a quad take the same
// branches (the same maps), which keeps the derivatives SampleMaterialTexture takes defined.
struct MaterialMapValues
{
	float Roughness;
	float Metallic;
	float Occlusion;
};

MaterialMapValues SampleMaterialMaps(MaterialData material, MaterialUV uv, bool withOcclusion)
{
	float4 roughnessSample = SampleMaterialTexture(material.RoughnessMap, uv);
	float4 metallicSample = roughnessSample;
	if (material.MetallicMap != material.RoughnessMap)
		metallicSample = SampleMaterialTexture(material.MetallicMap, uv);
	MaterialMapValues values;
	values.Roughness = SelectMapChannel(roughnessSample, material.MapChannels & 3u);
	values.Metallic = SelectMapChannel(metallicSample, (material.MapChannels >> 2u) & 3u);
	values.Occlusion = 1.0;
	if (withOcclusion)
	{
		float4 occlusionSample = roughnessSample;
		if (material.OcclusionMap == material.MetallicMap)
			occlusionSample = metallicSample;
		else if (material.OcclusionMap != material.RoughnessMap)
			occlusionSample = SampleMaterialTexture(material.OcclusionMap, uv);
		values.Occlusion = SelectMapChannel(occlusionSample, (material.MapChannels >> 4u) & 3u);
	}
	return values;
}

// The tangent frame normal maps are laid in at a surface: from its interpolated vertex normal and tangent (w: the bitangent's
// sign, already flipped for mirrored instances), or the box projection's. Not valid where the tangent runs along the normal: the
// surface then keeps its vertex normal.
struct TangentFrame
{
	float3 Tangent;
	float3 Bitangent;
	float3 Normal;
	bool Valid;
};

TangentFrame GetTangentFrame(MaterialUV uv, float3 vertexNormal, float4 vertexTangent)
{
	TangentFrame result;
	result.Normal = normalize(vertexNormal);
	float4 frame = uv.Box ? float4(uv.Tangent, -1.0) : vertexTangent;
	float3 tangent = frame.xyz - result.Normal * dot(result.Normal, frame.xyz);
	float tangentLength = length(tangent);
	result.Valid = tangentLength >= 1e-5;
	result.Tangent = result.Valid ? tangent / tangentLength : float3(0.0, 0.0, 0.0);
	result.Bitangent = cross(result.Normal, result.Tangent) * (frame.w < 0.0 ? -1.0 : 1.0);
	return result;
}

// The world normal a normal map's sample (`value`, its red and green) scaled by `normalScale` stands for in a valid frame.
float3 ApplyNormalSample(TangentFrame frame, float2 value, float normalScale)
{
	// Normal maps store X and Y (BC5 keeps only those); Z is reconstructed from them, so every format shades alike.
	float2 sampledXY = value * 2.0 - 1.0;
	float3 sampled = float3(sampledXY * normalScale, sqrt(clamp(1.0 - dot(sampledXY, sampledXY), 0.0, 1.0)));
	float3 mapped = mul(transpose(float3x3(frame.Tangent, frame.Bitangent, frame.Normal)), sampled);
	float mappedLength = length(mapped);
	return mappedLength > 1e-5 ? mapped / mappedLength : frame.Normal;
}

// The normal of a surface (world space) mapped by the normal map of a texture table index, scaled by `normalScale`, in the frame
// of its interpolated vertex normal and tangent, or the box projection's (GetTangentFrame).
float3 GetMappedNormal(uint normalMap, float normalScale, MaterialUV uv, float3 vertexNormal, float4 vertexTangent, bool frontFacing)
{
	// Back faces (double-sided materials) use the negated tangent frame: T, B and N all flip (glTF).
	float side = frontFacing ? 1.0 : -1.0;
	TangentFrame frame = GetTangentFrame(uv, vertexNormal, vertexTangent);
	if (!frame.Valid)
		return frame.Normal * side;
	return ApplyNormalSample(frame, SampleMaterialTexture(normalMap, uv).xy, normalScale) * side;
}

// A surface's normal tilted by its material's ripples at a camera-relative position (GetRippleSlope). The slopes the footprint hides are
// returned (`hidden`: the sum of their squares' means): the surface is as much rougher there (AddHiddenSlopes). Steep surfaces keep
// their normal.
float3 AddRipples(MaterialData material, float3 normal, float3 relativePosition, float3 positionDx, float3 positionDy, out float hidden)
{
	float2 slope = GetRippleSlope(material.RippleIndex, relativePosition, positionDx, positionDy, hidden);
	float3 uphill = float3(slope.x, 0.0, slope.y);
	uphill -= normal * dot(normal, uphill);
	hidden *= normal.y * normal.y;
	return normalize(normal - uphill * normal.y);
}

// Whether a material ripples in a pipeline that draws ripples.
bool IsRippling(MaterialData material)
{
	return (c_MaterialForms & ST_MATERIAL_FORM_RIPPLES) != 0u && (material.Flags & ST_MATERIAL_RIPPLES) != 0u;
}

// The normal of a surface (world space) as the forward pass shades it and the prepass's surface target stores it: normal-mapped, and
// tilted by the material's ripples.
struct ShadingNormal
{
	float3 Normal;
	// Before the ripples: what the roughness is widened by (WidenRoughness). The waves have a filter of their own, whose rest is
	// HiddenSlopes; their bends counted here too would light water from a sun its facets do not face.
	float3 Still;
	float HiddenSlopes; // AddRipples', 0 without
};

// Takes derivatives of the position in the pipelines of rippling materials: call it as GetMaterialUV.
ShadingNormal GetShadingNormal(MaterialData material, MaterialUV uv, float3 relativePosition, float3 vertexNormal, float4 vertexTangent, bool frontFacing)
{
	ShadingNormal result;
	result.Normal = GetMappedNormal(material.NormalMap, material.NormalScale, uv, vertexNormal, vertexTangent, frontFacing);
	result.Still = result.Normal;
	result.HiddenSlopes = 0.0;
	if (IsRippling(material))
		result.Normal = AddRipples(material, result.Still, relativePosition, ddx(relativePosition), ddy(relativePosition), result.HiddenSlopes);
	return result;
}

#endif
