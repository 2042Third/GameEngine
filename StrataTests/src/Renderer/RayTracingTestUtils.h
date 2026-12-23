#pragma once

#include "Renderer/GPUTestUtils.h"
#include "Strata/Renderer/Mesh.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Rays traced by the graphics card (Debug/TraceRays.comp) and, for comparison, over a mesh's triangles on the CPU.
namespace Strata::Tests
{

	// Laid out as the shader's.
	struct TestRay
	{
		glm::vec3 Origin { 0.0f };
		float MinDistance = 0.0f;
		glm::vec3 Direction { 0.0f, 0.0f, -1.0f };
		float MaxDistance = 1000.0f;
	};
	static_assert(sizeof(TestRay) == 32);

	struct TestHit
	{
		float Distance = -1.0f; // Below 0: nothing was hit
		uint32_t Instance = 0;
		uint32_t Geometry = 0;
		uint32_t Primitive = 0;

		bool IsHit() const { return Distance >= 0.0f; }
	};
	static_assert(sizeof(TestHit) == 16);

	// An acceleration structure where a test puts it.
	struct TestInstance
	{
		uint64_t Address = 0;
		glm::vec3 Translation { 0.0f };
		uint32_t Number = 0;
	};

	// Builds a top-level structure of the instances and traces the rays against it; waits for the GPU. Only on devices with ray
	// queries; empty when something could not be made.
	std::vector<TestHit> TraceOnGPU(GPUContext& gpu, std::span<const TestInstance> instances, std::span<const TestRay> rays);

	// The closest hit of a ray with a level of detail of the mesh at `translation` (both sides of its triangles).
	TestHit TraceOnCPU(const Mesh& mesh, uint32_t level, const glm::vec3& translation, const TestRay& ray);

	// `count` rays from points on a sphere of `radius` around `center` toward points near the center, no longer than the sphere is
	// wide; the same ones for a seed.
	std::vector<TestRay> MakeInwardRays(size_t count, const glm::vec3& center, float radius, uint32_t seed);

	// Runs a frame of the device and the renderer as an application does, drawing nothing.
	void RunEmptyFrame(GPUContext& gpu);

}
