#pragma once

#include "Renderer/GPUTestUtils.h"
#include "Strata/Renderer/Mesh.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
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

	// Whether the graphics driver offers all of what ray queries need, asked of the driver itself: the four extensions, their
	// features and buffer device addresses.
	bool DriverOffersRayQueries(GPUContext& gpu);

	// What a test that traces starts with: whether the run's device has ray queries. Where it has none the test says "skipped: no
	// ray tracing" and returns; a device that lacks them although the driver offers them and the run did not switch them off fails
	// the test, so that a slip which turns ray tracing off cannot pass as a card without it.
	bool HasRayQueries(GPUContext& gpu);

	// Builds a top-level structure of the instances and traces the rays against it; waits for the GPU. Only on devices with ray
	// queries; empty when something could not be made.
	std::vector<TestHit> TraceOnGPU(GPUContext& gpu, std::span<const TestInstance> instances, std::span<const TestRay> rays);

	// The closest hit of a ray with a level of detail of the mesh at `translation` (both sides of its triangles).
	TestHit TraceOnCPU(const Mesh& mesh, uint32_t level, const glm::vec3& translation, const TestRay& ray);

	// `count` rays from points on a sphere of `radius` around `center` toward points near the center, no longer than the sphere is
	// wide; the same ones for a seed.
	std::vector<TestRay> MakeInwardRays(size_t count, const glm::vec3& center, float radius, uint32_t seed);

	// Throwaway: the instance leaves of a top level as lavapipe wrote them (its addresses are the process's own pointers).
	void DumpTopLevel(const char* what, uint64_t address, uint32_t leaves);

	// Runs a frame of the device and the renderer as an application does, drawing nothing.
	void RunEmptyFrame(GPUContext& gpu);

	// Runs empty frames, the GPU waited for after each, until `condition` holds (asked before the first one, too); false when it
	// does not within half a minute.
	bool RunFramesUntil(GPUContext& gpu, const std::function<bool()>& condition);

}
