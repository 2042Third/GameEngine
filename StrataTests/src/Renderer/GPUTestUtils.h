#pragma once

#include "Strata/Renderer/GraphicsDevice.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/Renderer.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace Strata::Tests
{

	// Access to the headless graphics device and renderer shared by all GPU tests of a run. Like an application, the
	// test process creates its Vulkan device once: tearing instances down and up again for every test is not a usage
	// pattern of the engine, and some drivers and overlay layers handle that churn poorly. Validation is enabled (tests
	// check GetNewErrorCount() at the end) unless the environment variable STRATA_TEST_GPU_VALIDATION is "0", which the
	// perf tests' CTest sets (StrataTests.PerfGPU). The run's --no-ray-tracing makes the device without ray queries, as on a
	// GPU that has none: the tests that need them say so and skip.
	class GPUContext
	{
	public:
		// Before the first context: whether the run's device has ray queries where the GPU does (it does by default).
		static void SetRayTracing(bool enabled);
		static bool IsRayTracingWanted();
		// The same for clip distances.
		static void SetClipDistances(bool enabled);
		static bool AreClipDistancesWanted();

		GPUContext();
		// Waits for the GPU and releases deferred resources, so each test starts from an idle device.
		~GPUContext();

		GPUContext(const GPUContext&) = delete;
		GPUContext& operator=(const GPUContext&) = delete;

		bool IsValid() const { return m_Device != nullptr; }
		GraphicsDevice& GetDevice() { return *m_Device; }
		nvrhi::IDevice* GetNvrhiDevice() { return m_Device->GetDevice(); }
		// Validation errors reported since this context was created.
		uint32_t GetNewErrorCount() const { return m_Device->GetErrorCount() - m_InitialErrorCount; }

		// Executes a closed command list, waits for the GPU and recycles its command buffer the way the engine does after
		// every frame (nvrhi::IDevice::runGarbageCollection): the buffer releases the resources it referenced and returns
		// to the queue's pool. Without that, every later open() creates a new command pool and buffer, so tests that
		// submit repeatedly (perf tests above all) go through this. False if the device was lost.
		bool ExecuteAndWait(nvrhi::ICommandList* commandList);

		// Waits for the GPU and lets go of what only its finished work still held, as the engine does every frame: tests render
		// without frames, and a submitted command buffer keeps all it used alive until it is recycled. A case that makes one
		// renderer after another calls this between them, or it holds the targets and shadow maps of all of them until its end
		// (14 GB in one case, which on a software driver is the machine's memory).
		void ReleaseFinished();

		// Destroys the shared device (end of the test run).
		static void ShutdownShared();
	private:
		GraphicsDevice* m_Device = nullptr;
		uint32_t m_InitialErrorCount = 0;
	};

	// A range of a GPU buffer, copied to the CPU (blocks until the GPU is done); empty when the copy cannot be made.
	std::vector<uint8_t> ReadBufferRange(GPUContext& gpu, nvrhi::IBuffer* buffer, uint64_t offset, uint64_t size);

	// A mesh's geometry as the geometry pool holds it: the bytes of each of its streams (the skin stream empty for meshes
	// without one). Nullopt while the mesh is not uploaded.
	struct MeshGeometryBytes
	{
		std::vector<uint8_t> Positions;
		std::vector<uint8_t> Attributes;
		std::vector<uint8_t> Skin;
		std::vector<uint8_t> Indices;
	};
	std::optional<MeshGeometryBytes> ReadMeshGeometry(GPUContext& gpu, const Mesh& mesh);

	inline glm::u8vec4 GetPixelRGBA8(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		const uint8_t* pixel = image.Pixels.data() + (static_cast<size_t>(y) * image.Width + x) * image.BytesPerPixel;
		return glm::u8vec4(pixel[0], pixel[1], pixel[2], pixel[3]);
	}

}
