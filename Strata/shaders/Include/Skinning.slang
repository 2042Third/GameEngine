#ifndef STRATA_SKINNING_SLANG
#define STRATA_SKINNING_SLANG

// Linear blend skinning, shared by the vertex shaders that draw posed meshes (Include/Scene.slang) and the compute shader that
// poses them for rays (RayTracing/SkinVertices.comp): both must put a vertex at the same place.

// A joint of a palette (RenderScene::GetPalette): the upper three rows of the affine matrix that takes a bind-pose vertex into
// the instance's local space. Blended by a vertex's weights it is the vertex's skinning matrix.
struct JointMatrix
{
	float4 Rows[3];
};

JointMatrix BeginJoints()
{
	JointMatrix blended;
	blended.Rows[0] = float4(0.0);
	blended.Rows[1] = float4(0.0);
	blended.Rows[2] = float4(0.0);
	return blended;
}

// One influence more: a joint and its weight, in the order of the vertex's influences.
void AddJoint(inout JointMatrix blended, JointMatrix joint, float weight)
{
	blended.Rows[0] += joint.Rows[0] * weight;
	blended.Rows[1] += joint.Rows[1] * weight;
	blended.Rows[2] += joint.Rows[2] * weight;
}

float3 SkinPosition(JointMatrix skin, float3 position)
{
	float4 point = float4(position, 1.0);
	return float3(dot(skin.Rows[0], point), dot(skin.Rows[1], point), dot(skin.Rows[2], point));
}

float3 SkinDirection(JointMatrix skin, float3 direction)
{
	return float3(dot(skin.Rows[0].xyz, direction), dot(skin.Rows[1].xyz, direction), dot(skin.Rows[2].xyz, direction));
}

// A normal through the skinning matrix: its cofactor matrix, like TransformNormal (callers normalize).
float3 SkinNormal(JointMatrix skin, float3 normal)
{
	float3 column0 = float3(skin.Rows[0].x, skin.Rows[1].x, skin.Rows[2].x);
	float3 column1 = float3(skin.Rows[0].y, skin.Rows[1].y, skin.Rows[2].y);
	float3 column2 = float3(skin.Rows[0].z, skin.Rows[1].z, skin.Rows[2].z);
	float3 transformed = cross(column1, column2) * normal.x + cross(column2, column0) * normal.y + cross(column0, column1) * normal.z;
	return dot(column0, cross(column1, column2)) < 0.0 ? -transformed : transformed;
}

#endif
