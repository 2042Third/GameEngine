#include "Include/Common.slang"

// Diagnostic shader used by GPU tests: traces a list of rays against a top-level acceleration structure with ray queries and
// returns each one's closest hit, for comparison with the same rays traced on the CPU.

struct TestRay
{
	float3 Origin;
	float MinDistance;
	float3 Direction;
	float MaxDistance;
};

struct TestHit
{
	float Distance; // Below 0: the ray hit nothing
	uint Instance;  // The instance's own number (InstanceDesc::instanceID)
	uint Geometry;
	uint Primitive;
};

RaytracingAccelerationStructure u_Scene : register(t0);
StructuredBuffer<TestRay> u_Rays : register(t1);
RWStructuredBuffer<TestHit> o_Hits : register(u0);

struct TraceRaysParameters
{
	uint Count;
};
[[vk::push_constant]] ConstantBuffer<TraceRaysParameters> u_Parameters;

[numthreads(64, 1, 1)]
void main(uint3 globalID : SV_DispatchThreadID)
{
	uint index = globalID.x;
	if (index >= u_Parameters.Count)
		return;
	RayDesc ray;
	ray.Origin = u_Rays[index].Origin;
	ray.Direction = u_Rays[index].Direction;
	ray.TMin = u_Rays[index].MinDistance;
	ray.TMax = u_Rays[index].MaxDistance;
	RayQuery<RAY_FLAG_NONE> query;
	query.TraceRayInline(u_Scene, RAY_FLAG_NONE, 0xFFu, ray);
	query.Proceed(); // Opaque instances only: there are no candidates to decide on

	TestHit hit;
	hit.Distance = -1.0;
	hit.Instance = 0u;
	hit.Geometry = 0u;
	hit.Primitive = 0u;
	if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
	{
		hit.Distance = query.CommittedRayT();
		hit.Instance = query.CommittedInstanceID();
		hit.Geometry = query.CommittedGeometryIndex();
		hit.Primitive = query.CommittedPrimitiveIndex();
	}
	o_Hits[index] = hit;
}
