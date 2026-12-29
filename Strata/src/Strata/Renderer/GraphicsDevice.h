#pragma once

#include "Strata/Core/Base.h"

#include <glm/glm.hpp>
#include <nvrhi/nvrhi.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	class AccelerationStructureBackend;
	class Window;

	struct GraphicsDeviceSpecification
	{
		std::string ApplicationName = "Strata";
		// Enables the Khronos validation layer (when installed, e.g. with the Vulkan SDK) and NVRHI's own
		// validation layer. Intended for Debug builds and tests.
		bool EnableValidation = false;
		// No presentation support: offscreen rendering only (tests, servers, headless automation).
		bool Headless = false;
		// The window the device presents into (CreateSwapchain): its VulkanPresentation decides the instance extensions and
		// the queue family. A device that is not headless without a window that can present renders offscreen instead.
		Window* PresentationWindow = nullptr;
		uint32_t MaxFramesInFlight = 2;
		int32_t AdapterIndex = -1; // -1 selects the best adapter (discrete GPUs preferred)
		// Ray queries where the GPU has them (GraphicsDeviceInfo::SupportsRayQuery). False creates the device as on a GPU
		// without them: neither their extensions nor buffer device addresses (--no-ray-tracing).
		bool RayTracing = true;
		// Why RayTracing is false, a sentence for people (GraphicsDeviceInfo::RayQueryUnavailable).
		std::string RayTracingOffReason = "Ray tracing is switched off: start without --no-ray-tracing";
		// Clip distances where the GPU has them (GraphicsDeviceInfo::SupportsClipDistance). False creates the device as on a GPU
		// without them (--no-clip-distances): no renderer draws a planar reflection then.
		bool ClipDistances = true;
		// What GetPipelineCacheData returned at an earlier start (PipelineCacheFile): pipelines found in it are not compiled again.
		// Data of another GPU or driver is not used.
		std::vector<uint8_t> PipelineCacheData;
	};

	// What kind of device draws, as the driver says.
	enum class GraphicsDeviceType : uint8_t
	{
		Unknown = 0,
		Integrated, // Part of the processor, with its memory
		Discrete,   // A graphics card
		Virtual,    // A share of a graphics card in a virtual machine
		Software    // No GPU: the processor draws
	};

	struct GraphicsDeviceInfo
	{
		std::string API = "Vulkan";
		std::string APIVersion;
		std::string AdapterName;
		std::string DriverVersion;
		GraphicsDeviceType Type = GraphicsDeviceType::Unknown;
		uint64_t DedicatedVideoMemory = 0; // Every device-local heap together, also the parts of one memory a driver lists twice
		// The largest device-local heap: the memory a graphics card is sold with, or a little less. What a choice by the
		// card's size goes by.
		uint64_t LargestVideoMemoryHeap = 0;
		bool SupportsBCCompression = false;
		bool SupportsWireframe = false;
		// Storage images of the extended formats (r16f, r8...; shaderStorageImageExtendedFormats), enabled when present.
		bool SupportsExtendedStorageFormats = false;
		bool ValidationEnabled = false;
		// A lost device logs what the driver reports about the loss (Vulkan: VK_EXT_device_fault with its deviceFault
		// feature, enabled where offered).
		bool DeviceFaultReports = false;
		uint32_t MaxTextureDimension2D = 4096; // Largest width or height of a 2D texture or render target
		// Slots of the renderer's bindless texture table: GraphicsDevice::c_MaxBindlessTextures, or fewer on a device whose
		// update-after-bind limits allow fewer sampled images (bindless tables are update-after-bind descriptor sets) or
		// whose descriptor set support query rejects larger tables (halved down to 1,024: ChooseBindlessTableSize).
		uint32_t MaxBindlessTextures = 0;

		// GPU timestamps (GraphicsDevice::CreateTimestampPool): the graphics queue writes them (its timestampValidBits is not
		// 0), TimestampPeriodNs nanoseconds per tick.
		bool SupportsTimestamps = false;
		double TimestampPeriodNs = 0.0;
		// Indirect draws: several draws per call (multiDrawIndirect), arguments that set the first instance
		// (drawIndirectFirstInstance) and draw counts the GPU writes (drawIndirectCount). Enabled where supported.
		bool SupportsMultiDrawIndirect = false;
		bool SupportsDrawIndirectFirstInstance = false;
		bool SupportsDrawIndirectCount = false;
		// The most draws one indirect call may issue, and the largest draw count a count buffer may hold
		// (maxDrawIndirectCount; 1 without multiDrawIndirect). Vulkan guarantees 65,535 with multiDrawIndirect.
		uint32_t MaxDrawIndirectCount = 1;
		// Samplers that return the minimum or maximum of the texels they filter (samplerFilterMinmax).
		bool SupportsSamplerMinMax = false;
		// Vertex shaders may cut geometry at planes of their own (SV_ClipDistance: shaderClipDistance, enabled when present).
		bool SupportsClipDistance = false;
		// Shaders may trace rays (ray queries), and meshes get acceleration structures (AccelerationStructures). Never required:
		// what traces has a way without, and says why with RayQueryUnavailable, a sentence for people (empty when supported).
		bool SupportsRayQuery = false;
		std::string RayQueryUnavailable;
		// A top-level structure may hold instances without a structure (address 0) before others, as Vulkan has it. False on a
		// driver that then loses some of the others: what writes the instances gives those without one a stand-in
		// (RayTracingScene).
		bool SupportsInactiveInstances = false;
	};

	// GPU timestamps the graphics queue writes (GraphicsDevice::CreateTimestampPool), read back without waiting. A timestamp
	// is written once between resets: Reset makes timestamps writable again, Write records a write into a command list,
	// and Read returns them once the GPU wrote them all. Values are ticks of GraphicsDeviceInfo::TimestampPeriodNs, masked
	// to the queue's valid bits. Main thread only.
	class GPUTimestampPool
	{
	public:
		virtual ~GPUTimestampPool() = default;

		virtual uint32_t GetCount() const = 0;
		// The bits of a value the GPU writes: intervals are (end - begin) & mask, also across a wrap.
		virtual uint64_t GetValueMask() const = 0;
		// Makes timestamps [first, first + count) writable again, by a command list executed at once on the graphics queue:
		// after the writes submitted before it, before those submitted after it. Until the GPU ran it, Read may still return
		// the earlier values: read a range only once the work that wrote it after the reset completed.
		virtual void Reset(uint32_t first, uint32_t count) = 0;
		// Makes timestamps [first, first + count) writable again once every command that wrote them completed, as the caller
		// saw (an event query submitted after them, polled done): at once on the host where the device resets queries there
		// (no submission, and command lists recorded after it may write them in any order), else as Reset does.
		virtual void ResetCompleted(uint32_t first, uint32_t count) = 0;
		// Records into the open command list that the GPU writes its time into timestamp `index` once every command recorded
		// before it on the queue completed. Allowed inside render passes; pending NVRHI barriers are not committed (they run
		// with the next command, so their time counts toward what follows). The timestamp must have been reset since its last
		// write, and the command list executed on the graphics queue.
		virtual void Write(nvrhi::ICommandList* commandList, uint32_t index) = 0;
		// The ticks of timestamps [first, first + count) into `outTicks` (at least count entries) when the GPU has written
		// every one of them; false, never waiting, otherwise.
		virtual bool Read(uint32_t first, uint32_t count, std::span<uint64_t> outTicks) = 0;
	};

	struct GraphicsMemoryBudget
	{
		uint64_t Budget = 0; // Bytes the process can use without hurting performance (device-local heaps)
		uint64_t Usage = 0;  // Bytes currently allocated by the process
	};

	// A resource that copies on the transfer queue wrote and the graphics queue reads next: mip levels of a texture (left
	// in the copy destination layout by the copies, in the shader read layout after the transfer), or a whole buffer
	// (GraphicsDevice::RecordQueueTransfer).
	struct GPUQueueTransfer
	{
		nvrhi::ITexture* Texture = nullptr;
		uint32_t FirstMip = 0;
		uint32_t MipCount = 0;
		nvrhi::IBuffer* Buffer = nullptr; // Instead of a texture
	};

	// A copy of rows (of slices) of one mip level of a color texture from a buffer (GraphicsDevice::RecordBufferToTextureCopies): the
	// rows are tightly packed in the buffer from SourceOffset on, as whole blocks for block-compressed formats.
	struct GPUBufferTextureCopy
	{
		nvrhi::IBuffer* Source = nullptr;
		uint64_t SourceOffset = 0; // A multiple of 16 bytes (every format's texel block size divides it)
		nvrhi::ITexture* Destination = nullptr;
		uint32_t MipLevel = 0;
		uint32_t FirstRow = 0;     // Texel rows; for block-compressed formats the first row of a block
		uint32_t Width = 0;        // The level's width in texels
		uint32_t Rows = 0;         // Texel rows; for block-compressed formats whole blocks but at the level's end
		uint32_t Depth = 1;        // Slices of a 3D texture from its first, each Rows rows after the previous; 1 for 2D textures
	};

	// What a device holds for its frame pacing and has counted (GraphicsDevice::GetCounters). In a long session the held
	// counts stay flat; the others only advance, in 64 bits.
	struct GraphicsDeviceCounters
	{
		uint64_t FrameIndex = 0;           // Frames ended (GetFrameIndex)
		uint64_t CompletedSubmissions = 0; // Submissions to the graphics queue the GPU completed (its timeline semaphore)
		uint64_t SwapchainCreations = 0;   // Swapchains created, the first included
		uint64_t IdleWaits = 0;            // Calls of WaitForIdle, each a stall: a running game makes none
		uint32_t FramesInFlight = 0;       // Frames whose completion the device still waits for (at most GetMaxFramesInFlight)
		uint32_t PooledFrameQueries = 0;   // Event queries kept for frames to come
	};

	// Owns the GPU device (through NVRHI), the swapchain of the main window, and frame pacing.
	class GraphicsDevice
	{
	public:
		virtual ~GraphicsDevice() = default;

		// The bindless texture table's size where the device allows it: every texture resident at once takes a slot.
		static constexpr uint32_t c_MaxBindlessTextures = 32768;

		// Creates the device for the platform's graphics API. Returns nullptr (after logging the reason) when
		// no suitable GPU or driver is available.
		static Scope<GraphicsDevice> Create(const GraphicsDeviceSpecification& specification);
		// What to install when Create finds no graphics API or GPU on this platform (one sentence; its errors end with it).
		static std::string GetDriverInstallAdvice();

		virtual nvrhi::IDevice* GetDevice() const = 0;
		virtual const GraphicsDeviceInfo& GetInfo() const = 0;
		virtual GraphicsMemoryBudget GetMemoryBudget() const = 0;

		// Presentation. Not available on headless devices. A minimized window gets its swapchain once it has a size.
		virtual bool CreateSwapchain(Window& window, bool vsync) = 0;
		virtual void DestroySwapchain() = 0;
		virtual bool HasSwapchain() const = 0; // True while presenting to a window
		// Whether CreateSwapchain may be called: the device was made for a window it can present into (not headless).
		virtual bool CanPresent() const = 0;

		virtual void SetVSync(bool vsync) = 0;
		virtual bool IsVSync() const = 0;
		virtual nvrhi::ITexture* GetBackBuffer() const = 0;
		virtual nvrhi::IFramebuffer* GetBackBufferFramebuffer() const = 0;
		virtual nvrhi::Format GetBackBufferFormat() const = 0;
		virtual glm::uvec2 GetBackBufferSize() const = 0;

		// BeginFrame waits for a free frame slot and, with a swapchain, acquires the next back buffer (recreating
		// the swapchain after resizes). It returns false when nothing should be rendered this frame (e.g. the
		// window is minimized, or the device was lost); EndFrame must then not be called. EndFrame presents and
		// advances the frame index.
		virtual bool BeginFrame() = 0;
		virtual void EndFrame() = 0;
		// The GPU waits for the display to release the acquired back buffer only from here on: call it before the first
		// command list of the frame that uses the back buffer (Renderer::PrepareBackBuffer does), so that the frame's earlier
		// work - asset uploads, offscreen rendering - never queues behind the display. Does nothing after the first call of a
		// frame; EndFrame calls it when nothing did. False when the frame has no back buffer (headless, or the wait could not
		// be submitted: the back buffer is gone for the frame).
		virtual bool PrepareBackBuffer() = 0;
		// The window changed after the frame began (its size, or SetVSync) and nothing used the back buffer yet: the swapchain is
		// made again now, waiting for the GPU, and the frame draws into an image of the new one, instead of one more frame being
		// shown as the window was before the next BeginFrame stalls for it. Does nothing where nothing changed, once
		// PrepareBackBuffer ran, and without a window; whatever it leaves as it is, the next BeginFrame follows. False when the
		// frame has no back buffer.
		virtual bool RenewBackBuffer() = 0;
		virtual uint64_t GetFrameIndex() const = 0;
		virtual uint32_t GetMaxFramesInFlight() const = 0;
		virtual void WaitForIdle() = 0;

		// Whether the device has a dedicated transfer queue (nvrhi::CommandQueue::Copy), which copies can run on beside the
		// graphics queue's work.
		virtual bool HasTransferQueue() const = 0;
		// Records half of the queue family ownership transfer of a resource the transfer queue wrote to the graphics queue:
		// the release (acquire false) into a command list of the transfer queue, after the copies; the acquire into a command
		// list of the graphics queue that is executed once the release completed (observed on the CPU), before anything uses
		// the resource there. Both halves must be recorded with the same transfer. Pending barriers of the command list are
		// committed first. Does nothing without a transfer queue.
		virtual void RecordQueueTransfer(nvrhi::ICommandList* commandList, const GPUQueueTransfer& transfer, bool acquire) = 0;
		// Records copies from buffers into textures, which NVRHI's command lists only make from staging textures (one per
		// shape of upload, so they could hardly be reused). The destinations' levels are made copy destinations through the
		// command list's state tracking first; the sources must be copy sources already (staging buffers stay ones). The
		// command list does not keep the resources alive: the caller does until the GPU has run the copies.
		virtual void RecordBufferToTextureCopies(nvrhi::ICommandList* commandList, std::span<const GPUBufferTextureCopy> copies) = 0;
		// A pool of `count` timestamps, all writable (reset). Null without timestamp support (SupportsTimestamps) or when the
		// pool cannot be created (logged).
		virtual Scope<GPUTimestampPool> CreateTimestampPool(uint32_t count) = 0;
		// What builds acceleration structures on the device (AccelerationStructures). Null without ray queries
		// (SupportsRayQuery).
		virtual Scope<AccelerationStructureBackend> CreateAccelerationStructureBackend() = 0;

		// What the driver compiled since the device was created, with what it was created with, and its size in bytes, which grows
		// with every pipeline that was not there yet (empty and 0 where the driver gives none). Any thread, also while pipelines are
		// compiled.
		virtual std::vector<uint8_t> GetPipelineCacheData() const = 0;
		virtual size_t GetPipelineCacheSize() const = 0;

		// What the device's frame pacing holds and has counted so far (soak runs: StrataRuntime --perf-log, Tools/Soak.py).
		virtual GraphicsDeviceCounters GetCounters() const = 0;

		// Errors reported by the validation layers or NVRHI so far. Tests require this to stay zero.
		virtual uint32_t GetErrorCount() const = 0;
		// True after an unrecoverable GPU failure (driver reset, GPU removed); nothing renders afterwards.
		virtual bool IsDeviceLost() const = 0;
	};

}
