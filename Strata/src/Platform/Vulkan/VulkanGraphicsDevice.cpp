#include "stpch.h"
#include "Strata/Renderer/GraphicsDevice.h"

#include "Platform/Vulkan/VulkanAccelerationStructures.h"
#include "Platform/Vulkan/VulkanBindlessSupport.h"
#include "Platform/Vulkan/VulkanDebugMessages.h"
#include "Platform/Vulkan/VulkanDeviceFault.h"
#include "Platform/Vulkan/VulkanDeviceKind.h"
#include "Platform/Vulkan/VulkanLoader.h"
#include "Platform/Vulkan/VulkanPipelineCacheData.h"
#include "Platform/Vulkan/VulkanPresentation.h"
#include "Platform/Vulkan/VulkanRayTracingSupport.h"
#include "Strata/Core/Window.h"
#include "Strata/Renderer/AccelerationStructures.h"

#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#include <vulkan/vulkan.hpp>

// NVRHI is linked as a static library, which leaves defining vulkan.hpp's dynamic dispatcher to the application.
VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

#if !defined(ST_DIST)
	#include <nvrhi/validation.h>
#endif
#include <nvrhi/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_MinimumVulkanVersion = VK_API_VERSION_1_2;
		constexpr const char* c_ValidationLayerName = "VK_LAYER_KHRONOS_validation";

		// What the debug messenger's callback knows of its device.
		struct DebugMessengerState
		{
			std::atomic<uint32_t> ErrorCount = 0;
			// VulkanMessageContext's members.
			std::atomic<bool> SupportQueryUnderReportsBindlessTable = false;
			std::atomic<bool> CreatingInstanceWithLayers = false;
		};

		// Hands the pipeline cache that NVRHI creates with its device (one, empty, for every pipeline) the data of an earlier start, and
		// keeps its handle: NVRHI has a way for neither. The entry point of vulkan.hpp's dispatcher, which this file defines and NVRHI
		// calls through, is this class's while it exists. For the thread that creates the device.
		class PipelineCacheInterception
		{
		public:
			explicit PipelineCacheInterception(std::span<const uint8_t> data)
				: m_Data(data), m_Create(VULKAN_HPP_DEFAULT_DISPATCHER.vkCreatePipelineCache)
			{
				s_Current = this;
				VULKAN_HPP_DEFAULT_DISPATCHER.vkCreatePipelineCache = &PipelineCacheInterception::Create;
			}

			~PipelineCacheInterception()
			{
				VULKAN_HPP_DEFAULT_DISPATCHER.vkCreatePipelineCache = m_Create;
				s_Current = nullptr;
			}

			PipelineCacheInterception(const PipelineCacheInterception&) = delete;
			PipelineCacheInterception& operator=(const PipelineCacheInterception&) = delete;

			VkPipelineCache GetCache() const { return m_Cache; }
		private:
			static VKAPI_ATTR VkResult VKAPI_CALL Create(VkDevice device, const VkPipelineCacheCreateInfo* info, const VkAllocationCallbacks* allocator,
				VkPipelineCache* outCache)
			{
				PipelineCacheInterception& current = *s_Current;
				VkPipelineCacheCreateInfo filled = *info;
				filled.initialDataSize = current.m_Data.size();
				filled.pInitialData = current.m_Data.empty() ? nullptr : current.m_Data.data();
				VkResult result = current.m_Create(device, &filled, allocator, outCache);
				if (result != VK_SUCCESS && !current.m_Data.empty())
				{
					ST_CORE_WARN("The graphics driver rejects the pipelines kept from an earlier start ({}): it compiles them again",
						nvrhi::vulkan::resultToString(result));
					result = current.m_Create(device, info, allocator, outCache);
				}
				current.m_Cache = result == VK_SUCCESS ? *outCache : VK_NULL_HANDLE;
				return result;
			}
		private:
			static inline PipelineCacheInterception* s_Current = nullptr;
			std::span<const uint8_t> m_Data;
			PFN_vkCreatePipelineCache m_Create = nullptr;
			VkPipelineCache m_Cache = VK_NULL_HANDLE;
		};

		std::string FormatVulkanVersion(uint32_t version)
		{
			return fmt::format("{}.{}.{}", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));
		}

		// The swapchain's log names present modes as the Vulkan specification does, without the prefix.
		const char* GetPresentModeName(VkPresentModeKHR mode)
		{
			switch (mode)
			{
				case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
				case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
				case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
				case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
				case VK_PRESENT_MODE_FIFO_LATEST_READY_KHR: return "FIFO_LATEST_READY";
				case VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR: return "SHARED_DEMAND_REFRESH";
				case VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR: return "SHARED_CONTINUOUS_REFRESH";
				default: return "another mode";
			}
		}

		std::string FormatDriverVersion(uint32_t vendorId, uint32_t version)
		{
			if (vendorId == 0x10DE) // NVIDIA
				return fmt::format("{}.{}.{}", (version >> 22) & 0x3FF, (version >> 14) & 0xFF, (version >> 6) & 0xFF);
#if defined(ST_PLATFORM_WINDOWS)
			if (vendorId == 0x8086) // Intel on Windows
				return fmt::format("{}.{}", version >> 14, version & 0x3FFF);
#endif
			return FormatVulkanVersion(version);
		}

		bool HasExtension(const std::vector<VkExtensionProperties>& extensions, const char* name)
		{
			for (const VkExtensionProperties& extension : extensions)
			{
				if (std::strcmp(extension.extensionName, name) == 0)
					return true;
			}
			return false;
		}

		class NvrhiMessageCallback final : public nvrhi::IMessageCallback
		{
		public:
			void message(nvrhi::MessageSeverity severity, const char* messageText) override
			{
				switch (severity)
				{
					case nvrhi::MessageSeverity::Info:
						ST_CORE_TRACE("NVRHI: {}", messageText);
						break;
					case nvrhi::MessageSeverity::Warning:
						ST_CORE_WARN("NVRHI: {}", messageText);
						break;
					case nvrhi::MessageSeverity::Error:
					case nvrhi::MessageSeverity::Fatal:
						ST_CORE_ERROR("NVRHI: {}", messageText);
						ErrorCount.fetch_add(1);
						break;
				}
			}

			std::atomic<uint32_t> ErrorCount = 0;
		};

		VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilsCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
			const VkDebugUtilsMessengerCallbackDataEXT* callbackData, void* userData)
		{
			const char* message = callbackData && callbackData->pMessage ? callbackData->pMessage : "(no message)";
			auto* state = static_cast<DebugMessengerState*>(userData);
			VulkanMessage classified;
			classified.Error = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0;
			classified.Warning = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0;
			classified.IdName = callbackData ? callbackData->pMessageIdName : nullptr;
			classified.Text = message;
			VulkanMessageContext context;
			context.SupportQueryUnderReportsBindlessTable = state->SupportQueryUnderReportsBindlessTable.load();
			context.CreatingInstanceWithLayers = state->CreatingInstanceWithLayers.load();
			switch (ClassifyVulkanMessage(classified, context))
			{
				case VulkanMessageDisposition::Error:
					ST_CORE_ERROR("Vulkan: {}", message);
					state->ErrorCount.fetch_add(1);
					break;
				case VulkanMessageDisposition::Warning:
					ST_CORE_WARN("Vulkan: {}", message);
					break;
				case VulkanMessageDisposition::Trace:
					ST_CORE_TRACE("Vulkan: {}", message);
					break;
			}
			return VK_FALSE;
		}

		nvrhi::Format ConvertSwapchainFormat(VkFormat format)
		{
			switch (format)
			{
				case VK_FORMAT_B8G8R8A8_UNORM: return nvrhi::Format::BGRA8_UNORM;
				case VK_FORMAT_R8G8B8A8_UNORM: return nvrhi::Format::RGBA8_UNORM;
				case VK_FORMAT_B8G8R8A8_SRGB:  return nvrhi::Format::SBGRA8_UNORM;
				case VK_FORMAT_R8G8B8A8_SRGB:  return nvrhi::Format::SRGBA8_UNORM;
				default:                       return nvrhi::Format::UNKNOWN;
			}
		}

		// A timestamp query pool. Results are read with their availability, as 64-bit values (32-bit reads may saturate).
		class VulkanTimestampPool final : public GPUTimestampPool
		{
		public:
			VulkanTimestampPool(VkDevice device, nvrhi::IDevice* nvrhiDevice, VkQueryPool pool, uint32_t count, bool hostReset, uint32_t validBits)
				: m_Device(device), m_NvrhiDevice(nvrhiDevice), m_Pool(pool), m_Count(count), m_HostReset(hostReset)
				, m_ValueMask(validBits >= 64 ? ~uint64_t(0) : (uint64_t(1) << validBits) - 1)
			{
				m_Results.resize(static_cast<size_t>(count) * 2);
			}

			~VulkanTimestampPool() override
			{
				// Its resets may still run: the pool goes once the GPU is idle. Pools live as long as the renderer, so this
				// waits at shutdown only (and in tests).
				if (m_ResetList)
					m_NvrhiDevice->waitForIdle();
				VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyQueryPool(m_Device, m_Pool, nullptr);
			}

			uint32_t GetCount() const override { return m_Count; }
			uint64_t GetValueMask() const override { return m_ValueMask; }

			// The whole pool, before its first use: on the host where the device resets queries there.
			void ResetAll()
			{
				const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
				if (m_HostReset && dispatch.vkResetQueryPool)
					dispatch.vkResetQueryPool(m_Device, m_Pool, 0, m_Count);
				else
					Reset(0, m_Count);
			}

			void Reset(uint32_t first, uint32_t count) override
			{
				if (first >= m_Count || count == 0)
					return;
				count = std::min(count, m_Count - first);
				const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
				// Recorded, in a command list of its own executed at once: query commands of one queue run in submission order,
				// so the reset follows the earlier writes and precedes every later one without waiting for the GPU (a host reset
				// needs the writes to have completed: ResetCompleted).
				if (!m_ResetList)
					m_ResetList = m_NvrhiDevice->createCommandList();
				if (!m_ResetList)
					return;
				m_ResetList->open();
				VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(m_ResetList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
				if (commandBuffer != VK_NULL_HANDLE)
					dispatch.vkCmdResetQueryPool(commandBuffer, m_Pool, first, count);
				m_ResetList->close();
				m_NvrhiDevice->executeCommandList(m_ResetList);
			}

			void ResetCompleted(uint32_t first, uint32_t count) override
			{
				if (first >= m_Count || count == 0)
					return;
				count = std::min(count, m_Count - first);
				const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
				// The caller saw the writes complete by polling an event query, which reads the queue's timeline semaphore: the
				// validation layer retires the queue's submissions up to the value read before that read returns, so it knows
				// them complete too and takes the timestamps as reset from here on.
				if (m_HostReset && dispatch.vkResetQueryPool)
					dispatch.vkResetQueryPool(m_Device, m_Pool, first, count);
				else
					Reset(first, count);
			}

			void Write(nvrhi::ICommandList* commandList, uint32_t index) override
			{
				if (!commandList || index >= m_Count)
					return;
				VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(commandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
				if (commandBuffer == VK_NULL_HANDLE)
					return;
				// synchronization2 is required of every device (core in Vulkan 1.3, else its extension, which vulkan.hpp's
				// dispatcher aliases): the write happens once every earlier command of the queue completed.
				VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdWriteTimestamp2(commandBuffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m_Pool, index);
			}

			bool Read(uint32_t first, uint32_t count, std::span<uint64_t> outTicks) override
			{
				if (count == 0)
					return true;
				if (first >= m_Count || count > m_Count - first || outTicks.size() < count)
					return false;
				// Value and availability per timestamp; VK_NOT_READY when any is not available, which the availability shows too.
				constexpr VkDeviceSize stride = sizeof(uint64_t) * 2;
				const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetQueryPoolResults(m_Device, m_Pool, first, count, static_cast<size_t>(count) * stride,
					m_Results.data(), stride, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
				if (result != VK_SUCCESS && result != VK_NOT_READY)
					return false;
				for (uint32_t index = 0; index < count; index++)
				{
					if (m_Results[static_cast<size_t>(index) * 2 + 1] == 0)
						return false;
				}
				for (uint32_t index = 0; index < count; index++)
					outTicks[index] = m_Results[static_cast<size_t>(index) * 2] & m_ValueMask;
				return true;
			}
		private:
			VkDevice m_Device = VK_NULL_HANDLE;
			nvrhi::IDevice* m_NvrhiDevice = nullptr;
			VkQueryPool m_Pool = VK_NULL_HANDLE;
			uint32_t m_Count = 0;
			bool m_HostReset = false;
			uint64_t m_ValueMask = 0;
			nvrhi::CommandListHandle m_ResetList; // Without host resets
			std::vector<uint64_t> m_Results;      // Read's scratch: value and availability per timestamp
		};

	}

	class VulkanGraphicsDevice final : public GraphicsDevice
	{
	public:
		explicit VulkanGraphicsDevice(const GraphicsDeviceSpecification& specification)
			: m_Specification(specification)
		{
			m_Specification.MaxFramesInFlight = std::clamp(m_Specification.MaxFramesInFlight, 1u, 4u);
			if (!m_Specification.Headless)
			{
				m_Presentation = m_Specification.PresentationWindow ? m_Specification.PresentationWindow->GetVulkanPresentation() : nullptr;
				if (!m_Presentation)
				{
					// The defined behavior of such a window (a test's stand-in), not a fault: the device works offscreen.
					ST_CORE_INFO("Graphics device: the window cannot present through Vulkan; rendering offscreen only");
					m_Specification.Headless = true;
				}
			}
		}

		~VulkanGraphicsDevice() override
		{
			Shutdown();
		}

		bool Initialize()
		{
			if (!LoadVulkanLibrary() || !CreateInstance() || !SelectPhysicalDevice() || !CreateLogicalDevice())
				return false;

			m_BarrierCommandList = m_NvrhiDevice->createCommandList();
			ST_CORE_INFO("Graphics device: {} (Vulkan {}, driver {}){}{}{}", m_Info.AdapterName, m_Info.APIVersion, m_Info.DriverVersion,
				m_Info.ValidationEnabled ? ", validation enabled" : "", m_Info.DeviceFaultReports ? ", device fault reports" : "",
				m_Info.SupportsRayQuery ? ", ray tracing" : "");
			if (!m_Info.SupportsRayQuery)
				ST_CORE_INFO("Graphics device: {}", m_Info.RayQueryUnavailable);
			return true;
		}

		nvrhi::IDevice* GetDevice() const override { return m_NvrhiDevice.Get(); }
		const GraphicsDeviceInfo& GetInfo() const override { return m_Info; }

		GraphicsMemoryBudget GetMemoryBudget() const override
		{
			GraphicsMemoryBudget result;
			const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
			if (!m_HasMemoryBudget || !dispatch.vkGetPhysicalDeviceMemoryProperties2)
			{
				result.Budget = m_Info.DedicatedVideoMemory;
				return result;
			}

			VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
			VkPhysicalDeviceMemoryProperties2 properties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 };
			properties.pNext = &budget;
			dispatch.vkGetPhysicalDeviceMemoryProperties2(m_PhysicalDevice, &properties);
			for (uint32_t heap = 0; heap < properties.memoryProperties.memoryHeapCount; heap++)
			{
				if (properties.memoryProperties.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
				{
					result.Budget += budget.heapBudget[heap];
					result.Usage += budget.heapUsage[heap];
				}
			}
			return result;
		}

		bool CreateSwapchain(Window& window, bool vsync) override;
		void DestroySwapchain() override;
		bool HasSwapchain() const override { return m_Window != nullptr; }
		bool CanPresent() const override { return !m_Specification.Headless; }

		void SetVSync(bool vsync) override
		{
			if (vsync != m_VSync)
			{
				m_VSync = vsync;
				m_SwapchainDirty = true;
			}
		}

		bool IsVSync() const override { return m_VSync; }

		nvrhi::ITexture* GetBackBuffer() const override
		{
			return m_ImageAcquired ? m_SwapchainImages[m_CurrentImageIndex].Texture.Get() : nullptr;
		}

		nvrhi::IFramebuffer* GetBackBufferFramebuffer() const override
		{
			return m_ImageAcquired ? m_SwapchainImages[m_CurrentImageIndex].Framebuffer.Get() : nullptr;
		}

		nvrhi::Format GetBackBufferFormat() const override { return ConvertSwapchainFormat(m_SwapchainFormat); }
		glm::uvec2 GetBackBufferSize() const override { return glm::uvec2(m_SwapchainExtent.width, m_SwapchainExtent.height); }

		bool BeginFrame() override;
		void EndFrame() override;
		bool PrepareBackBuffer() override;
		bool RenewBackBuffer() override;
		uint64_t GetFrameIndex() const override { return m_FrameIndex; }
		uint32_t GetMaxFramesInFlight() const override { return m_Specification.MaxFramesInFlight; }

		void WaitForIdle() override
		{
			m_IdleWaits++;
			if (m_NvrhiDevice)
				m_NvrhiDevice->waitForIdle();
		}

		size_t GetPipelineCacheSize() const override
		{
			size_t size = 0;
			if (m_PipelineCache == VK_NULL_HANDLE
				|| VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPipelineCacheData(m_Device, m_PipelineCache, &size, nullptr) != VK_SUCCESS)
				return 0;
			return size;
		}

		std::vector<uint8_t> GetPipelineCacheData() const override
		{
			// A pipeline compiled between the two calls makes the data larger than was asked for: once more, a few times.
			for (uint32_t attempt = 0; attempt < 4; attempt++)
			{
				std::vector<uint8_t> data(GetPipelineCacheSize());
				if (data.empty())
					return data;
				size_t size = data.size();
				const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPipelineCacheData(m_Device, m_PipelineCache, &size, data.data());
				if (result == VK_SUCCESS)
				{
					data.resize(size);
					return data;
				}
				if (result != VK_INCOMPLETE)
					break;
			}
			return {};
		}

		bool HasTransferQueue() const override { return m_TransferQueue != VK_NULL_HANDLE; }
		void RecordQueueTransfer(nvrhi::ICommandList* commandList, const GPUQueueTransfer& transfer, bool acquire) override;
		void RecordBufferToTextureCopies(nvrhi::ICommandList* commandList, std::span<const GPUBufferTextureCopy> copies) override;
		Scope<GPUTimestampPool> CreateTimestampPool(uint32_t count) override;
		Scope<AccelerationStructureBackend> CreateAccelerationStructureBackend() override;

		GraphicsDeviceCounters GetCounters() const override
		{
			GraphicsDeviceCounters counters;
			counters.FrameIndex = m_FrameIndex;
			// A lost device reports no progress: its timeline semaphore cannot be read (vulkan.hpp throws when the loss was not
			// noticed yet; the frame that notices it reports it).
			if (m_NvrhiVulkanDevice && !m_DeviceLost)
			{
				try
				{
					counters.CompletedSubmissions = m_NvrhiVulkanDevice->queueGetCompletedInstance(nvrhi::CommandQueue::Graphics);
				}
				catch (const vk::SystemError&)
				{
					counters.CompletedSubmissions = 0;
				}
			}
			counters.SwapchainCreations = m_SwapchainCreations;
			counters.IdleWaits = m_IdleWaits;
			counters.FramesInFlight = static_cast<uint32_t>(m_FramesInFlight.size());
			counters.PooledFrameQueries = static_cast<uint32_t>(m_EventQueryPool.size());
			return counters;
		}

		uint32_t GetErrorCount() const override
		{
			return m_MessageCallback.ErrorCount.load() + m_DebugMessengerState.ErrorCount.load();
		}

		bool IsDeviceLost() const override { return m_DeviceLost; }
	private:
		bool LoadVulkanLibrary();
		bool CreateInstance();
		bool SelectPhysicalDevice();
		bool CreateLogicalDevice();
		void CheckBindlessTableSupport();
		bool CreateSurface();
		void DestroySurface();
		bool CreateSwapchainResources();
		void DestroySwapchainResources();
		bool RecreateSwapchainResources();
		bool AcquireImage(); // The frame's image of the swapchain, which is made again where the surface refuses it
		void InitializeAcquiredImage();
		// Submits the GPU's wait for the acquired image (m_PendingAcquireWait), which is then cleared.
		VkResult SubmitPendingAcquireWait();
		// Stops rendering for good. `deviceLost` is false for other unrecoverable errors of a Vulkan call (an exception of
		// vulkan.hpp that is not VK_ERROR_DEVICE_LOST): the driver has no fault to report about them.
		void OnDeviceLost(const char* operation, bool deviceLost = true);
		// Logs what VK_EXT_device_fault reports about the loss (FormatVulkanDeviceFault), where the device has it.
		void ReportDeviceFault();
		void Shutdown();
	private:
		GraphicsDeviceSpecification m_Specification;
		GraphicsDeviceInfo m_Info;
		NvrhiMessageCallback m_MessageCallback;
		DebugMessengerState m_DebugMessengerState;

		VkInstance m_Instance = VK_NULL_HANDLE;
		VkDebugUtilsMessengerEXT m_DebugMessenger = VK_NULL_HANDLE;
		VkPhysicalDevice m_PhysicalDevice = VK_NULL_HANDLE;
		VkDevice m_Device = VK_NULL_HANDLE;
		uint32_t m_InstanceApiVersion = 0; // Highest version the loader and the engine both support
		uint32_t m_ApiVersion = 0;         // Version used with the selected device
		int32_t m_GraphicsFamily = -1;
		int32_t m_ComputeFamily = -1;
		int32_t m_TransferFamily = -1;
		VkQueue m_GraphicsQueue = VK_NULL_HANDLE;
		VkQueue m_ComputeQueue = VK_NULL_HANDLE;
		VkQueue m_TransferQueue = VK_NULL_HANDLE;
		std::vector<std::string> m_InstanceExtensions;
		std::vector<std::string> m_DeviceExtensions;
		bool m_HasDebugUtils = false;
		VkPipelineCache m_PipelineCache = VK_NULL_HANDLE; // NVRHI's, which its device destroys
		bool m_HasMemoryBudget = false;
		// Why a lost device cannot say what failed (VK_EXT_device_fault unusable: GraphicsDeviceInfo::DeviceFaultReports false).
		const char* m_DeviceFaultUnavailable = "the driver does not offer VK_EXT_device_fault";
		bool m_HostQueryReset = false;          // Queries are reset on the host (vkResetQueryPool)
		uint32_t m_TimestampValidBits = 0;      // Of the graphics queue's timestamps
		VkDriverId m_DriverID = {};

		nvrhi::vulkan::DeviceHandle m_NvrhiVulkanDevice;
		nvrhi::DeviceHandle m_NvrhiDevice; // Validation-wrapped when validation is enabled
		nvrhi::CommandListHandle m_BarrierCommandList;

		struct SwapchainImage
		{
			VkImage Image = VK_NULL_HANDLE;
			nvrhi::TextureHandle Texture;
			nvrhi::FramebufferHandle Framebuffer;
			bool Initialized = false;
		};

		// What the presentation window gives the instance and the queue family (null when headless); the surface comes from
		// the window CreateSwapchain is given.
		const VulkanPresentation* m_Presentation = nullptr;
		Window* m_Window = nullptr;
		VkSurfaceKHR m_Surface = VK_NULL_HANDLE;
		VkSwapchainKHR m_Swapchain = VK_NULL_HANDLE;
		VkFormat m_SwapchainFormat = VK_FORMAT_UNDEFINED;
		VkExtent2D m_SwapchainExtent = {};
		bool m_VSync = true;
		bool m_SwapchainDirty = false;
		std::vector<SwapchainImage> m_SwapchainImages;
		std::vector<VkSemaphore> m_AcquireSemaphores;
		std::vector<VkSemaphore> m_PresentSemaphores;
		uint32_t m_AcquireSemaphoreIndex = 0;
		uint32_t m_CurrentImageIndex = 0;
		bool m_ImageAcquired = false;
		// The acquired image's semaphore while the GPU's wait for it is not submitted yet (PrepareBackBuffer submits it).
		VkSemaphore m_PendingAcquireWait = VK_NULL_HANDLE;

		std::queue<nvrhi::EventQueryHandle> m_FramesInFlight;
		std::vector<nvrhi::EventQueryHandle> m_EventQueryPool;
		uint64_t m_FrameIndex = 0;
		uint64_t m_SwapchainCreations = 0;
		uint64_t m_IdleWaits = 0;
		bool m_DeviceLost = false;
	};

	Scope<GraphicsDevice> GraphicsDevice::Create(const GraphicsDeviceSpecification& specification)
	{
		auto device = CreateScope<VulkanGraphicsDevice>(specification);
		if (!device->Initialize())
			return nullptr;
		return device;
	}

	std::string GraphicsDevice::GetDriverInstallAdvice()
	{
		return VulkanLoader::GetInstallAdvice();
	}

	bool VulkanGraphicsDevice::LoadVulkanLibrary()
	{
		const PFN_vkGetInstanceProcAddr getInstanceProcAddr = VulkanLoader::GetInstanceProcAddr();
		if (!getInstanceProcAddr)
		{
			ST_CORE_ERROR("Vulkan is not available: {}. {}", VulkanLoader::GetLoadError(), VulkanLoader::GetInstallAdvice());
			return false;
		}

		VULKAN_HPP_DEFAULT_DISPATCHER.init(getInstanceProcAddr);
		return true;
	}

	bool VulkanGraphicsDevice::CreateInstance()
	{
		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;

		uint32_t instanceVersion = VK_API_VERSION_1_0;
		if (dispatch.vkEnumerateInstanceVersion)
			dispatch.vkEnumerateInstanceVersion(&instanceVersion);
		if (instanceVersion < c_MinimumVulkanVersion)
		{
			ST_CORE_ERROR("Vulkan {} is required, but the installed loader only supports {}", FormatVulkanVersion(c_MinimumVulkanVersion), FormatVulkanVersion(instanceVersion));
			return false;
		}
		m_InstanceApiVersion = std::min(instanceVersion, static_cast<uint32_t>(VK_API_VERSION_1_3));

		uint32_t extensionCount = 0;
		dispatch.vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr);
		std::vector<VkExtensionProperties> availableExtensions(extensionCount);
		dispatch.vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, availableExtensions.data());

		if (!m_Specification.Headless)
		{
			std::vector<std::string> extensions;
			if (!m_Presentation->GetRequiredInstanceExtensions(extensions))
			{
				ST_CORE_ERROR("The window system reports no Vulkan presentation support on this system");
				return false;
			}
			m_InstanceExtensions.insert(m_InstanceExtensions.end(), extensions.begin(), extensions.end());
		}

		VkInstanceCreateFlags createFlags = 0;
		if (HasExtension(availableExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
		{
			m_InstanceExtensions.emplace_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
			m_HasDebugUtils = true;
		}
		if (HasExtension(availableExtensions, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
		{
			// Required to see MoltenVK (macOS) devices, harmless elsewhere.
			m_InstanceExtensions.emplace_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
			createFlags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
		}

		std::vector<const char*> layers;
		if (m_Specification.EnableValidation)
		{
			uint32_t layerCount = 0;
			dispatch.vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
			std::vector<VkLayerProperties> availableLayers(layerCount);
			dispatch.vkEnumerateInstanceLayerProperties(&layerCount, availableLayers.data());
			const bool hasValidation = std::any_of(availableLayers.begin(), availableLayers.end(), [](const VkLayerProperties& layer) { return std::strcmp(layer.layerName, c_ValidationLayerName) == 0; });
			if (hasValidation)
				layers.push_back(c_ValidationLayerName);
			else
				ST_CORE_WARN("Vulkan validation requested but {} is not installed (install the Vulkan SDK); using NVRHI validation only", c_ValidationLayerName);
		}

		std::vector<const char*> extensionNames;
		for (const std::string& extension : m_InstanceExtensions)
			extensionNames.push_back(extension.c_str());

		VkApplicationInfo applicationInfo = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
		applicationInfo.pApplicationName = m_Specification.ApplicationName.c_str();
		applicationInfo.applicationVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
		applicationInfo.pEngineName = "Strata";
		applicationInfo.engineVersion = VK_MAKE_API_VERSION(0, 0, 1, 0);
		applicationInfo.apiVersion = m_InstanceApiVersion;

		VkDebugUtilsMessengerCreateInfoEXT messengerInfo = { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
		messengerInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		messengerInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
		messengerInfo.pfnUserCallback = DebugUtilsCallback;
		messengerInfo.pUserData = &m_DebugMessengerState;

		VkInstanceCreateInfo instanceInfo = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
		instanceInfo.flags = createFlags;
		instanceInfo.pApplicationInfo = &applicationInfo;
		instanceInfo.enabledLayerCount = static_cast<uint32_t>(layers.size());
		instanceInfo.ppEnabledLayerNames = layers.data();
		instanceInfo.enabledExtensionCount = static_cast<uint32_t>(extensionNames.size());
		instanceInfo.ppEnabledExtensionNames = extensionNames.data();
		// Also report problems during instance creation and destruction.
		if (m_HasDebugUtils && !layers.empty())
			instanceInfo.pNext = &messengerInfo;

		m_DebugMessengerState.CreatingInstanceWithLayers = !layers.empty();
		VkResult result = dispatch.vkCreateInstance(&instanceInfo, nullptr, &m_Instance);
		m_DebugMessengerState.CreatingInstanceWithLayers = false;
		std::optional<VkResult> resultWithLayers;
		if (result != VK_SUCCESS && !layers.empty())
		{
			// The loader lists the layer but may not load its library: its manifest names a library outside the loader's search
			// path (Homebrew's on macOS names it without its directory) or one that is missing. Loaders fail differently then
			// (VK_ERROR_LAYER_NOT_PRESENT on macOS, VK_ERROR_OUT_OF_HOST_MEMORY on Windows), so any failure with the layer tries
			// again without it, which tells whether the layer was the cause: run without it rather than not at all. The retry
			// chains no messenger, so the loader's reports of it are not taken for those of the layer it could not load.
			resultWithLayers = result;
			m_Instance = VK_NULL_HANDLE; // A failed vkCreateInstance leaves its handle undefined
			layers.clear();
			instanceInfo.enabledLayerCount = 0;
			instanceInfo.ppEnabledLayerNames = nullptr;
			instanceInfo.pNext = nullptr;
			result = dispatch.vkCreateInstance(&instanceInfo, nullptr, &m_Instance);
			if (result == VK_SUCCESS)
			{
				ST_CORE_WARN("Vulkan validation requested but {} could not be loaded (the Vulkan loader found its manifest, but creating the "
					"instance with it failed: {}); using NVRHI validation only", c_ValidationLayerName, nvrhi::vulkan::resultToString(*resultWithLayers));
			}
		}
		if (result != VK_SUCCESS)
		{
			m_Instance = VK_NULL_HANDLE;
			// VK_ERROR_INCOMPATIBLE_DRIVER: a loader without a driver (e.g. without MoltenVK on macOS). The layer was not the cause
			// when the instance cannot be created without it either; what it failed with is part of the report.
			const std::string withLayers = resultWithLayers
				? fmt::format(" (with {}: {})", c_ValidationLayerName, nvrhi::vulkan::resultToString(*resultWithLayers)) : std::string();
			ST_CORE_ERROR("vkCreateInstance failed: {}{}. {}", nvrhi::vulkan::resultToString(result), withLayers, VulkanLoader::GetInstallAdvice());
			return false;
		}
		VULKAN_HPP_DEFAULT_DISPATCHER.init(vk::Instance(m_Instance));

		if (m_HasDebugUtils && dispatch.vkCreateDebugUtilsMessengerEXT)
			dispatch.vkCreateDebugUtilsMessengerEXT(m_Instance, &messengerInfo, nullptr, &m_DebugMessenger);

		m_Info.ValidationEnabled = m_Specification.EnableValidation;
		return true;
	}

	bool VulkanGraphicsDevice::SelectPhysicalDevice()
	{
		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;

		uint32_t deviceCount = 0;
		dispatch.vkEnumeratePhysicalDevices(m_Instance, &deviceCount, nullptr);
		std::vector<VkPhysicalDevice> devices(deviceCount);
		dispatch.vkEnumeratePhysicalDevices(m_Instance, &deviceCount, devices.data());
		if (devices.empty())
		{
			ST_CORE_ERROR("No Vulkan-capable GPU found. {}", VulkanLoader::GetInstallAdvice());
			return false;
		}

		int64_t bestScore = -1;
		for (uint32_t deviceIndex = 0; deviceIndex < deviceCount; deviceIndex++)
		{
			const VkPhysicalDevice physicalDevice = devices[deviceIndex];
			if (m_Specification.AdapterIndex >= 0 && static_cast<uint32_t>(m_Specification.AdapterIndex) != deviceIndex)
				continue;

			VkPhysicalDeviceProperties properties;
			dispatch.vkGetPhysicalDeviceProperties(physicalDevice, &properties);
			auto reject = [&](const std::string& reason)
			{
				ST_CORE_INFO("GPU '{}' skipped: {}", properties.deviceName, reason);
			};

			if (properties.apiVersion < c_MinimumVulkanVersion)
			{
				reject(fmt::format("supports Vulkan {} (1.2 required)", FormatVulkanVersion(properties.apiVersion)));
				continue;
			}

			uint32_t extensionCount = 0;
			dispatch.vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, nullptr);
			std::vector<VkExtensionProperties> extensions(extensionCount);
			dispatch.vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, extensions.data());

			if (!m_Specification.Headless && !HasExtension(extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
			{
				reject("no swapchain support");
				continue;
			}

			// Required features: dynamic rendering (NVRHI render passes), synchronization2 (NVRHI barriers), timeline
			// semaphores (NVRHI queues) and descriptor indexing (bindless textures). Vulkan 1.2 devices provide the first
			// two through extensions.
			const uint32_t deviceApiVersion = std::min(m_InstanceApiVersion, properties.apiVersion);
			const bool vulkan13 = deviceApiVersion >= VK_API_VERSION_1_3;
			VkPhysicalDeviceVulkan13Features features13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
			VkPhysicalDeviceDynamicRenderingFeaturesKHR dynamicRendering = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR };
			VkPhysicalDeviceSynchronization2FeaturesKHR synchronization2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR };
			VkPhysicalDeviceVulkan12Features features12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
			VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
			features.pNext = &features12;
			if (vulkan13)
			{
				features12.pNext = &features13;
			}
			else
			{
				features12.pNext = &dynamicRendering;
				dynamicRendering.pNext = &synchronization2;
			}
			dispatch.vkGetPhysicalDeviceFeatures2(physicalDevice, &features);

			const bool hasDynamicRendering = vulkan13 ? features13.dynamicRendering == VK_TRUE
				: (HasExtension(extensions, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) && dynamicRendering.dynamicRendering == VK_TRUE);
			if (!hasDynamicRendering)
			{
				reject("no dynamic rendering support");
				continue;
			}
			const bool hasSynchronization2 = vulkan13 ? features13.synchronization2 == VK_TRUE
				: (HasExtension(extensions, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME) && synchronization2.synchronization2 == VK_TRUE);
			if (!hasSynchronization2)
			{
				reject("no synchronization2 support");
				continue;
			}
			if (!features12.timelineSemaphore || !features12.descriptorIndexing || !features12.runtimeDescriptorArray
				|| !features12.descriptorBindingPartiallyBound || !features12.shaderSampledImageArrayNonUniformIndexing
				|| !features12.descriptorBindingSampledImageUpdateAfterBind || !features12.descriptorBindingUpdateUnusedWhilePending)
			{
				reject("missing timeline semaphores or descriptor indexing features");
				continue;
			}
			if (!features.features.samplerAnisotropy)
			{
				reject("no anisotropic filtering");
				continue;
			}
			// The scene passes' one binding layout holds the reflection probes' cube array, which SPIR-V may sample only with
			// the feature enabled.
			if (!features.features.imageCubeArray)
			{
				reject("no cube map arrays (imageCubeArray)");
				continue;
			}

			uint32_t familyCount = 0;
			dispatch.vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, nullptr);
			std::vector<VkQueueFamilyProperties> families(familyCount);
			dispatch.vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, families.data());

			int32_t graphicsFamily = -1;
			for (uint32_t family = 0; family < familyCount; family++)
			{
				if (!(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
					continue;
				if (!m_Specification.Headless && !m_Presentation->SupportsPresentation(m_Instance, physicalDevice, family))
					continue;
				graphicsFamily = static_cast<int32_t>(family);
				break;
			}
			if (graphicsFamily < 0)
			{
				reject("no graphics queue with presentation support");
				continue;
			}

			VkPhysicalDeviceMemoryProperties memoryProperties;
			dispatch.vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memoryProperties);
			const DeviceLocalMemory memory = GetDeviceLocalMemory(memoryProperties);

			int64_t score = static_cast<int64_t>(memory.Total >> 20);
			if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
				score += 1'000'000;
			else if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
				score += 100'000;

			if (score <= bestScore)
				continue;

			bestScore = score;
			m_PhysicalDevice = physicalDevice;
			m_GraphicsFamily = graphicsFamily;
			m_Info.AdapterName = properties.deviceName;
			m_Info.DriverVersion = FormatDriverVersion(properties.vendorID, properties.driverVersion);
			m_Info.Type = GetGraphicsDeviceType(properties.deviceType);
			m_Info.DedicatedVideoMemory = memory.Total;
			m_Info.LargestVideoMemoryHeap = memory.LargestHeap;
			m_Info.SupportsBCCompression = features.features.textureCompressionBC == VK_TRUE;
			m_Info.SupportsWireframe = features.features.fillModeNonSolid == VK_TRUE;
			m_Info.SupportsExtendedStorageFormats = features.features.shaderStorageImageExtendedFormats == VK_TRUE;
			m_Info.MaxTextureDimension2D = properties.limits.maxImageDimension2D;
			m_Info.MaxDrawIndirectCount = std::max(properties.limits.maxDrawIndirectCount, 1u);
			// Bindless tables are update-after-bind sets of sampled images, visible to every stage: they count against
			// these limits rather than the plain per-set ones.
			VkPhysicalDeviceVulkan12Properties properties12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
			VkPhysicalDeviceProperties2 properties2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
			properties2.pNext = &properties12;
			dispatch.vkGetPhysicalDeviceProperties2(physicalDevice, &properties2);
			m_Info.MaxBindlessTextures = std::min({ GraphicsDevice::c_MaxBindlessTextures, properties12.maxDescriptorSetUpdateAfterBindSampledImages,
				properties12.maxPerStageDescriptorUpdateAfterBindSampledImages });
			m_DriverID = properties12.driverID;
			m_ApiVersion = deviceApiVersion;
			m_TimestampValidBits = families[static_cast<uint32_t>(graphicsFamily)].timestampValidBits;
			m_Info.SupportsTimestamps = m_TimestampValidBits > 0 && properties.limits.timestampPeriod > 0.0f;
			m_Info.TimestampPeriodNs = static_cast<double>(properties.limits.timestampPeriod);

			// Dedicated async compute and transfer families, when the GPU has them.
			m_ComputeFamily = -1;
			m_TransferFamily = -1;
			for (uint32_t family = 0; family < familyCount; family++)
			{
				const VkQueueFlags flags = families[family].queueFlags;
				if (m_ComputeFamily < 0 && (flags & VK_QUEUE_COMPUTE_BIT) && !(flags & VK_QUEUE_GRAPHICS_BIT))
					m_ComputeFamily = static_cast<int32_t>(family);
				if (m_TransferFamily < 0 && (flags & VK_QUEUE_TRANSFER_BIT) && !(flags & (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT)))
					m_TransferFamily = static_cast<int32_t>(family);
			}
		}

		if (m_PhysicalDevice == VK_NULL_HANDLE)
		{
			ST_CORE_ERROR("No GPU meets Strata's requirements (Vulkan 1.2 with dynamic rendering, synchronization2 and descriptor indexing)");
			return false;
		}

		m_Info.APIVersion = FormatVulkanVersion(m_ApiVersion);
		return true;
	}

	bool VulkanGraphicsDevice::CreateLogicalDevice()
	{
		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;

		uint32_t extensionCount = 0;
		dispatch.vkEnumerateDeviceExtensionProperties(m_PhysicalDevice, nullptr, &extensionCount, nullptr);
		std::vector<VkExtensionProperties> availableExtensions(extensionCount);
		dispatch.vkEnumerateDeviceExtensionProperties(m_PhysicalDevice, nullptr, &extensionCount, availableExtensions.data());

		const bool vulkan13 = m_ApiVersion >= VK_API_VERSION_1_3;
		if (!m_Specification.Headless)
			m_DeviceExtensions.emplace_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
		if (!vulkan13)
		{
			m_DeviceExtensions.emplace_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
			m_DeviceExtensions.emplace_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		}
		if (HasExtension(availableExtensions, "VK_KHR_portability_subset"))
			m_DeviceExtensions.emplace_back("VK_KHR_portability_subset"); // Required whenever the device exposes it (MoltenVK)
		if (HasExtension(availableExtensions, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
		{
			m_DeviceExtensions.emplace_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
			m_HasMemoryBudget = true;
		}

		// Query what is supported, then enable the required set plus every useful optional feature that exists.
		VkPhysicalDeviceVulkan13Features supported13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
		VkPhysicalDeviceVulkan12Features supported12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
		VkPhysicalDeviceFaultFeaturesEXT supportedFault = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
		VkPhysicalDeviceFeatures2 supported = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		supported.pNext = &supported12;
		if (vulkan13)
			supported12.pNext = &supported13;
		const bool faultExtension = HasExtension(availableExtensions, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
		if (faultExtension)
		{
			supportedFault.pNext = supported.pNext;
			supported.pNext = &supportedFault;
		}
		VulkanRayTracingOffer rayTracing;
		rayTracing.AccelerationStructureExtension = HasExtension(availableExtensions, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
		rayTracing.RayQueryExtension = HasExtension(availableExtensions, VK_KHR_RAY_QUERY_EXTENSION_NAME);
		rayTracing.DeferredHostOperationsExtension = HasExtension(availableExtensions, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
		rayTracing.RayTracingPipelineExtension = HasExtension(availableExtensions, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
		VkPhysicalDeviceAccelerationStructureFeaturesKHR supportedStructures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
		VkPhysicalDeviceRayQueryFeaturesKHR supportedRayQuery = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
		VkPhysicalDeviceRayTracingPipelineFeaturesKHR supportedRayPipeline = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR };
		if (rayTracing.HasExtensions())
		{
			supportedStructures.pNext = supported.pNext;
			supportedRayQuery.pNext = &supportedStructures;
			supportedRayPipeline.pNext = &supportedRayQuery;
			supported.pNext = &supportedRayPipeline;
		}
		dispatch.vkGetPhysicalDeviceFeatures2(m_PhysicalDevice, &supported);
		rayTracing.AccelerationStructure = supportedStructures.accelerationStructure == VK_TRUE;
		rayTracing.RayQuery = supportedRayQuery.rayQuery == VK_TRUE;
		rayTracing.RayTracingPipeline = supportedRayPipeline.rayTracingPipeline == VK_TRUE;
		rayTracing.BufferDeviceAddress = supported12.bufferDeviceAddress == VK_TRUE;

		VkPhysicalDeviceFeatures2 enabled = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		const VkPhysicalDeviceFeatures& core = supported.features;
		enabled.features.samplerAnisotropy = VK_TRUE;
		enabled.features.fillModeNonSolid = core.fillModeNonSolid;
		enabled.features.depthClamp = core.depthClamp;
		enabled.features.depthBiasClamp = core.depthBiasClamp;
		enabled.features.independentBlend = core.independentBlend;
		enabled.features.imageCubeArray = VK_TRUE;
		enabled.features.textureCompressionBC = core.textureCompressionBC;
		enabled.features.multiDrawIndirect = core.multiDrawIndirect;
		enabled.features.drawIndirectFirstInstance = core.drawIndirectFirstInstance;
		enabled.features.shaderImageGatherExtended = core.shaderImageGatherExtended;
		enabled.features.fragmentStoresAndAtomics = core.fragmentStoresAndAtomics;
		enabled.features.shaderStorageImageReadWithoutFormat = core.shaderStorageImageReadWithoutFormat;
		enabled.features.shaderStorageImageWriteWithoutFormat = core.shaderStorageImageWriteWithoutFormat;
		enabled.features.shaderStorageImageExtendedFormats = core.shaderStorageImageExtendedFormats;
		enabled.features.shaderInt16 = core.shaderInt16;
		enabled.features.shaderClipDistance = m_Specification.ClipDistances ? core.shaderClipDistance : VK_FALSE;
		m_Info.SupportsClipDistance = enabled.features.shaderClipDistance == VK_TRUE;
		if (!m_Specification.ClipDistances)
			ST_CORE_INFO("Clip distances are switched off (--no-clip-distances)");

		VkPhysicalDeviceVulkan12Features enabled12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
		enabled12.timelineSemaphore = VK_TRUE;
		enabled12.descriptorIndexing = VK_TRUE;
		enabled12.runtimeDescriptorArray = VK_TRUE;
		enabled12.descriptorBindingPartiallyBound = VK_TRUE;
		enabled12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
		enabled12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
		enabled12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
		enabled12.descriptorBindingVariableDescriptorCount = supported12.descriptorBindingVariableDescriptorCount;
		// Bindless layouts may only contain descriptor types whose update-after-bind feature is enabled here. Sampled
		// images are required; the others are enabled wherever the device supports them.
		enabled12.descriptorBindingStorageBufferUpdateAfterBind = supported12.descriptorBindingStorageBufferUpdateAfterBind;
		enabled12.descriptorBindingStorageImageUpdateAfterBind = supported12.descriptorBindingStorageImageUpdateAfterBind;
		enabled12.descriptorBindingUniformTexelBufferUpdateAfterBind = supported12.descriptorBindingUniformTexelBufferUpdateAfterBind;
		enabled12.descriptorBindingStorageTexelBufferUpdateAfterBind = supported12.descriptorBindingStorageTexelBufferUpdateAfterBind;
		enabled12.descriptorBindingUniformBufferUpdateAfterBind = supported12.descriptorBindingUniformBufferUpdateAfterBind;
		enabled12.shaderStorageBufferArrayNonUniformIndexing = supported12.shaderStorageBufferArrayNonUniformIndexing;
		enabled12.scalarBlockLayout = supported12.scalarBlockLayout;
		enabled12.samplerFilterMinmax = supported12.samplerFilterMinmax;
		enabled12.hostQueryReset = supported12.hostQueryReset;
		enabled12.shaderFloat16 = supported12.shaderFloat16;
		enabled12.drawIndirectCount = supported12.drawIndirectCount;
		enabled12.separateDepthStencilLayouts = supported12.separateDepthStencilLayouts;
		enabled.pNext = &enabled12;
		m_HostQueryReset = enabled12.hostQueryReset == VK_TRUE;
		m_Info.SupportsMultiDrawIndirect = enabled.features.multiDrawIndirect == VK_TRUE;
		if (!m_Info.SupportsMultiDrawIndirect)
			m_Info.MaxDrawIndirectCount = 1; // What the limit means without the feature, whatever the device reports
		m_Info.SupportsDrawIndirectFirstInstance = enabled.features.drawIndirectFirstInstance == VK_TRUE;
		// Mesa's software driver keeps the count buffer of the last vkCmdDrawIndexedIndirectCount for the plain indirect draws
		// after it (lvp_execute.c: handle_draw_indirect never clears indirect_draw_count; Mesa 25.2.8, and its main branch in
		// December 2026): blended surfaces and particles, drawn after the culled buckets, vanish. It draws without counts.
		m_Info.SupportsDrawIndirectCount = enabled12.drawIndirectCount == VK_TRUE && m_DriverID != VK_DRIVER_ID_MESA_LLVMPIPE;
		m_Info.SupportsSamplerMinMax = enabled12.samplerFilterMinmax == VK_TRUE;

		VkPhysicalDeviceVulkan13Features enabled13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
		VkPhysicalDeviceDynamicRenderingFeaturesKHR dynamicRendering = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR };
		VkPhysicalDeviceSynchronization2FeaturesKHR synchronization2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES_KHR };
		if (vulkan13)
		{
			enabled13.dynamicRendering = VK_TRUE;
			enabled13.synchronization2 = VK_TRUE;
			enabled13.maintenance4 = supported13.maintenance4;
			enabled12.pNext = &enabled13;
		}
		else
		{
			dynamicRendering.dynamicRendering = VK_TRUE;
			synchronization2.synchronization2 = VK_TRUE;
			dynamicRendering.pNext = &synchronization2;
			enabled12.pNext = &dynamicRendering;
		}
		// A lost device says what failed (an address, the vendor's codes): what a report of a loss in a player's game starts
		// from. The device's own dump is not asked for.
		VkPhysicalDeviceFaultFeaturesEXT enabledFault = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
		if (faultExtension && supportedFault.deviceFault == VK_TRUE)
		{
			m_DeviceExtensions.emplace_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
			enabledFault.deviceFault = VK_TRUE;
			enabledFault.pNext = enabled.pNext;
			enabled.pNext = &enabledFault;
			m_Info.DeviceFaultReports = true;
		}
		else if (faultExtension)
		{
			m_DeviceFaultUnavailable = "the driver offers VK_EXT_device_fault without its deviceFault feature";
		}
		// Ray queries: all of it or nothing, so that a device without them is the same whatever it lacks.
		VkPhysicalDeviceAccelerationStructureFeaturesKHR enabledStructures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
		VkPhysicalDeviceRayQueryFeaturesKHR enabledRayQuery = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
		VkPhysicalDeviceRayTracingPipelineFeaturesKHR enabledRayPipeline = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR };
		m_Info.RayQueryUnavailable = GetRayQueryUnavailableReason(m_Specification.RayTracing, rayTracing, m_Specification.RayTracingOffReason);
		m_Info.SupportsRayQuery = m_Info.RayQueryUnavailable.empty();
		if (m_Info.SupportsRayQuery)
		{
			m_DeviceExtensions.emplace_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
			m_DeviceExtensions.emplace_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
			m_DeviceExtensions.emplace_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
			m_DeviceExtensions.emplace_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
			enabledStructures.accelerationStructure = VK_TRUE;
			enabledRayQuery.rayQuery = VK_TRUE;
			enabledRayPipeline.rayTracingPipeline = VK_TRUE;
			enabledStructures.pNext = enabled.pNext;
			enabledRayQuery.pNext = &enabledStructures;
			enabledRayPipeline.pNext = &enabledRayQuery;
			enabled.pNext = &enabledRayPipeline;
			enabled12.bufferDeviceAddress = VK_TRUE;
			// Mesa's software driver before 26.3.2 writes only as many of a top level's instances as are active, counted from the first
			// (lvp_acceleration_structure.c: lvp_encode_as; https://gitlab.freedesktop.org/mesa/mesa/-/issues/16833). With inactive ones
			// among them the last stay what the memory held: rays miss them, or follow an address that is none.
			m_Info.SupportsInactiveInstances = m_DriverID != VK_DRIVER_ID_MESA_LLVMPIPE;
		}

		const float queuePriority = 1.0f;
		std::vector<VkDeviceQueueCreateInfo> queueInfos;
		for (const int32_t family : { m_GraphicsFamily, m_ComputeFamily, m_TransferFamily })
		{
			if (family < 0)
				continue;
			VkDeviceQueueCreateInfo queueInfo = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
			queueInfo.queueFamilyIndex = static_cast<uint32_t>(family);
			queueInfo.queueCount = 1;
			queueInfo.pQueuePriorities = &queuePriority;
			queueInfos.push_back(queueInfo);
		}

		std::vector<const char*> extensionNames;
		for (const std::string& extension : m_DeviceExtensions)
			extensionNames.push_back(extension.c_str());

		VkDeviceCreateInfo deviceInfo = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
		deviceInfo.pNext = &enabled;
		deviceInfo.queueCreateInfoCount = static_cast<uint32_t>(queueInfos.size());
		deviceInfo.pQueueCreateInfos = queueInfos.data();
		deviceInfo.enabledExtensionCount = static_cast<uint32_t>(extensionNames.size());
		deviceInfo.ppEnabledExtensionNames = extensionNames.data();

		const VkResult result = dispatch.vkCreateDevice(m_PhysicalDevice, &deviceInfo, nullptr, &m_Device);
		if (result != VK_SUCCESS)
		{
			ST_CORE_ERROR("vkCreateDevice failed: {}", nvrhi::vulkan::resultToString(result));
			return false;
		}
		VULKAN_HPP_DEFAULT_DISPATCHER.init(vk::Device(m_Device));
		if (m_Info.DeviceFaultReports && !VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceFaultInfoEXT)
		{
			// Enabled, but the loader gives no entry point: nothing to ask.
			m_Info.DeviceFaultReports = false;
			m_DeviceFaultUnavailable = "the Vulkan loader gives no vkGetDeviceFaultInfoEXT";
		}
		if (m_Info.SupportsRayQuery && !HasAccelerationStructureEntryPoints())
		{
			// Likewise: nothing could build what rays are traced against.
			m_Info.SupportsRayQuery = false;
			m_Info.RayQueryUnavailable = "No ray tracing: the Vulkan loader gives no entry points for acceleration structures";
		}
		CheckBindlessTableSupport();

		dispatch.vkGetDeviceQueue(m_Device, static_cast<uint32_t>(m_GraphicsFamily), 0, &m_GraphicsQueue);
		if (m_ComputeFamily >= 0)
			dispatch.vkGetDeviceQueue(m_Device, static_cast<uint32_t>(m_ComputeFamily), 0, &m_ComputeQueue);
		if (m_TransferFamily >= 0)
			dispatch.vkGetDeviceQueue(m_Device, static_cast<uint32_t>(m_TransferFamily), 0, &m_TransferQueue);

		std::vector<const char*> instanceExtensionNames;
		for (const std::string& extension : m_InstanceExtensions)
			instanceExtensionNames.push_back(extension.c_str());

		nvrhi::vulkan::DeviceDesc nvrhiDesc;
		nvrhiDesc.errorCB = &m_MessageCallback;
		nvrhiDesc.instance = m_Instance;
		nvrhiDesc.physicalDevice = m_PhysicalDevice;
		nvrhiDesc.device = m_Device;
		nvrhiDesc.graphicsQueue = m_GraphicsQueue;
		nvrhiDesc.graphicsQueueIndex = m_GraphicsFamily;
		nvrhiDesc.computeQueue = m_ComputeQueue;
		nvrhiDesc.computeQueueIndex = m_ComputeFamily;
		nvrhiDesc.transferQueue = m_TransferQueue;
		nvrhiDesc.transferQueueIndex = m_TransferFamily;
		nvrhiDesc.instanceExtensions = instanceExtensionNames.data();
		nvrhiDesc.numInstanceExtensions = instanceExtensionNames.size();
		nvrhiDesc.deviceExtensions = extensionNames.data();
		nvrhiDesc.numDeviceExtensions = extensionNames.size();
		// Gives every buffer an address (what structures are built from), and its memory the flag for it.
		nvrhiDesc.bufferDeviceAddressSupported = m_Info.SupportsRayQuery;
		nvrhiDesc.descriptorBindingUniformBufferUpdateAfterBind = enabled12.descriptorBindingUniformBufferUpdateAfterBind == VK_TRUE;

		VkPhysicalDeviceProperties properties;
		dispatch.vkGetPhysicalDeviceProperties(m_PhysicalDevice, &properties);
		if (!m_Specification.PipelineCacheData.empty()
			&& !IsPipelineCacheDataOf(m_Specification.PipelineCacheData, properties.vendorID, properties.deviceID, properties.pipelineCacheUUID))
		{
			ST_CORE_INFO("Graphics device: the pipelines kept from an earlier start are another GPU's or driver's; they are compiled again");
			m_Specification.PipelineCacheData.clear();
		}

		// NVRHI uses vulkan.hpp with exceptions enabled; failures surface as vk::SystemError.
		try
		{
			PipelineCacheInterception interception(m_Specification.PipelineCacheData);
			m_NvrhiVulkanDevice = nvrhi::vulkan::createDevice(nvrhiDesc);
			m_PipelineCache = interception.GetCache();
		}
		catch (const vk::SystemError& error)
		{
			ST_CORE_ERROR("Failed to create the NVRHI Vulkan device: {}", error.what());
			return false;
		}
		if (!m_NvrhiVulkanDevice)
		{
			ST_CORE_ERROR("Failed to create the NVRHI Vulkan device");
			return false;
		}
		m_Specification.PipelineCacheData = {}; // The driver has its own copy

#if defined(ST_DIST)
		// NVRHI's validation layer is not part of shipping builds (games never ask for it): the plain device.
		if (m_Specification.EnableValidation)
			ST_CORE_WARN("NVRHI validation is not part of Dist builds: the device runs without it");
		m_NvrhiDevice = nvrhi::DeviceHandle(m_NvrhiVulkanDevice);
#else
		m_NvrhiDevice = m_Specification.EnableValidation ? nvrhi::validation::createValidationLayer(m_NvrhiVulkanDevice) : nvrhi::DeviceHandle(m_NvrhiVulkanDevice);
#endif
		return true;
	}

	void VulkanGraphicsDevice::CheckBindlessTableSupport()
	{
		// A table as the renderer creates it (BindlessTextureTable, through NVRHI's bindless layouts).
		VkDescriptorSetLayoutBinding binding = {};
		binding.binding = 0;
		binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
		binding.descriptorCount = m_Info.MaxBindlessTextures;
		binding.stageFlags = VK_SHADER_STAGE_ALL;
		const VkDescriptorBindingFlags bindingFlags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT
			| VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
		VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO };
		flagsInfo.bindingCount = 1;
		flagsInfo.pBindingFlags = &bindingFlags;
		VkDescriptorSetLayoutCreateInfo layoutInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
		layoutInfo.pNext = &flagsInfo;
		layoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
		layoutInfo.bindingCount = 1;
		layoutInfo.pBindings = &binding;
		const auto isSupported = [this, &binding, &layoutInfo](uint32_t slots)
		{
			binding.descriptorCount = slots;
			VkDescriptorSetLayoutSupport support = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT };
			VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDescriptorSetLayoutSupport(m_Device, &layoutInfo, &support);
			return support.supported == VK_TRUE;
		};

		// MoltenVK's query counts every set against maxPerSetDescriptors (1,212 descriptors), update-after-bind or not, while
		// its update-after-bind limits allow a million sampled images, and it samples every slot of tables far larger than the
		// query allows (GPU test "A material texture in the last slot of the bindless table samples its own texels"). Other
		// drivers' queries decide.
		const uint32_t wanted = m_Info.MaxBindlessTextures;
		const BindlessTableSize size = ChooseBindlessTableSize(wanted, m_DriverID == VK_DRIVER_ID_MOLTENVK, isSupported);
		m_Info.MaxBindlessTextures = size.Slots;
		m_DebugMessengerState.SupportQueryUnderReportsBindlessTable = size.SupportQueryUnderReports;
		if (size.SupportQueryUnderReports)
			ST_CORE_INFO("Graphics device: the driver's support query rejects the bindless texture table of {} slots, which the driver samples", size.Slots);
		else if (size.Slots < wanted)
			ST_CORE_WARN("Graphics device: the driver supports a bindless texture table of {} slots, not the {} its limits allow", size.Slots, wanted);
	}

	bool VulkanGraphicsDevice::CreateSwapchain(Window& window, bool vsync)
	{
		if (m_Specification.Headless)
		{
			ST_CORE_ERROR("Cannot create a swapchain on a headless graphics device");
			return false;
		}
		DestroySwapchain();

		m_Window = &window;
		m_VSync = vsync;
		if (!CreateSurface() || !CreateSwapchainResources())
		{
			DestroySwapchain();
			return false;
		}
		// A minimized window has no swapchain yet; BeginFrame creates it once the window has a size.
		return true;
	}

	void VulkanGraphicsDevice::DestroySwapchain()
	{
		DestroySwapchainResources();
		DestroySurface();
		m_Window = nullptr;
	}

	bool VulkanGraphicsDevice::CreateSurface()
	{
		const VulkanPresentation* presentation = m_Window->GetVulkanPresentation();
		if (!presentation)
		{
			ST_CORE_ERROR("The window cannot present through Vulkan");
			return false;
		}
		const VkResult result = presentation->CreateSurface(m_Instance, m_Surface);
		if (result != VK_SUCCESS)
		{
			ST_CORE_ERROR("Failed to create the window surface: {}", nvrhi::vulkan::resultToString(result));
			m_Surface = VK_NULL_HANDLE;
			return false;
		}

		VkBool32 supported = VK_FALSE;
		VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceSurfaceSupportKHR(m_PhysicalDevice, static_cast<uint32_t>(m_GraphicsFamily), m_Surface, &supported);
		if (!supported)
		{
			ST_CORE_ERROR("The selected GPU cannot present to this window");
			DestroySurface();
			return false;
		}
		return true;
	}

	void VulkanGraphicsDevice::DestroySurface()
	{
		if (m_Surface != VK_NULL_HANDLE)
		{
			VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroySurfaceKHR(m_Instance, m_Surface, nullptr);
			m_Surface = VK_NULL_HANDLE;
		}
	}

	bool VulkanGraphicsDevice::CreateSwapchainResources()
	{
		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;

		VkSurfaceCapabilitiesKHR capabilities = {};
		VkResult result = dispatch.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_PhysicalDevice, m_Surface, &capabilities);
		if (result != VK_SUCCESS)
		{
			ST_CORE_ERROR("vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed: {}", nvrhi::vulkan::resultToString(result));
			return false;
		}

		// Copies to and from the back buffer are used for clears and captures.
		constexpr VkImageUsageFlags requiredUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		if ((capabilities.supportedUsageFlags & requiredUsage) != requiredUsage)
		{
			ST_CORE_ERROR("The window surface does not support color attachment and transfer usage of swapchain images");
			return false;
		}

		VkExtent2D extent = capabilities.currentExtent;
		if (extent.width == UINT32_MAX)
		{
			const glm::uvec2 size = m_Window->GetFramebufferSize();
			extent.width = std::clamp(size.x, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
			extent.height = std::clamp(size.y, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
		}
		if (extent.width == 0 || extent.height == 0)
			return true; // Minimized: no swapchain for now, BeginFrame creates it once the window has a size

		uint32_t formatCount = 0;
		dispatch.vkGetPhysicalDeviceSurfaceFormatsKHR(m_PhysicalDevice, m_Surface, &formatCount, nullptr);
		std::vector<VkSurfaceFormatKHR> formats(formatCount);
		dispatch.vkGetPhysicalDeviceSurfaceFormatsKHR(m_PhysicalDevice, m_Surface, &formatCount, formats.data());

		// The engine writes display-encoded (sRGB) values itself, so it wants a UNORM back buffer.
		VkSurfaceFormatKHR surfaceFormat = { VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR };
		for (const VkFormat preferred : { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM })
		{
			for (const VkSurfaceFormatKHR& format : formats)
			{
				if (format.format == preferred && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
				{
					surfaceFormat = format;
					break;
				}
			}
			if (surfaceFormat.format != VK_FORMAT_UNDEFINED)
				break;
		}
		if (surfaceFormat.format == VK_FORMAT_UNDEFINED)
		{
			ST_CORE_ERROR("The window surface supports no 8-bit UNORM sRGB format");
			return false;
		}

		uint32_t presentModeCount = 0;
		dispatch.vkGetPhysicalDeviceSurfacePresentModesKHR(m_PhysicalDevice, m_Surface, &presentModeCount, nullptr);
		std::vector<VkPresentModeKHR> presentModes(presentModeCount);
		dispatch.vkGetPhysicalDeviceSurfacePresentModesKHR(m_PhysicalDevice, m_Surface, &presentModeCount, presentModes.data());
		auto supportsMode = [&](VkPresentModeKHR mode) { return std::find(presentModes.begin(), presentModes.end(), mode) != presentModes.end(); };

		VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR; // Always supported
		if (!m_VSync)
		{
			if (supportsMode(VK_PRESENT_MODE_MAILBOX_KHR))
				presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
			else if (supportsMode(VK_PRESENT_MODE_IMMEDIATE_KHR))
				presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
		}

		uint32_t imageCount = std::max(capabilities.minImageCount + 1, m_Specification.MaxFramesInFlight + 1);
		if (capabilities.maxImageCount > 0)
			imageCount = std::min(imageCount, capabilities.maxImageCount);

		VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
		for (const VkCompositeAlphaFlagBitsKHR candidate : { VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR })
		{
			if (capabilities.supportedCompositeAlpha & candidate)
			{
				compositeAlpha = candidate;
				break;
			}
		}

		VkSwapchainCreateInfoKHR swapchainInfo = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
		swapchainInfo.surface = m_Surface;
		swapchainInfo.minImageCount = imageCount;
		swapchainInfo.imageFormat = surfaceFormat.format;
		swapchainInfo.imageColorSpace = surfaceFormat.colorSpace;
		swapchainInfo.imageExtent = extent;
		swapchainInfo.imageArrayLayers = 1;
		swapchainInfo.imageUsage = requiredUsage;
		swapchainInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
		swapchainInfo.preTransform = capabilities.currentTransform;
		swapchainInfo.compositeAlpha = compositeAlpha;
		swapchainInfo.presentMode = presentMode;
		swapchainInfo.clipped = VK_TRUE;

		result = dispatch.vkCreateSwapchainKHR(m_Device, &swapchainInfo, nullptr, &m_Swapchain);
		if (result != VK_SUCCESS)
		{
			ST_CORE_ERROR("vkCreateSwapchainKHR failed: {}", nvrhi::vulkan::resultToString(result));
			m_Swapchain = VK_NULL_HANDLE;
			return false;
		}

		m_SwapchainFormat = surfaceFormat.format;
		m_SwapchainExtent = extent;

		uint32_t swapchainImageCount = 0;
		dispatch.vkGetSwapchainImagesKHR(m_Device, m_Swapchain, &swapchainImageCount, nullptr);
		std::vector<VkImage> images(swapchainImageCount);
		dispatch.vkGetSwapchainImagesKHR(m_Device, m_Swapchain, &swapchainImageCount, images.data());

		nvrhi::TextureDesc textureDesc;
		textureDesc.width = extent.width;
		textureDesc.height = extent.height;
		textureDesc.format = ConvertSwapchainFormat(surfaceFormat.format);
		textureDesc.debugName = "SwapchainImage";
		textureDesc.isRenderTarget = true;
		textureDesc.initialState = nvrhi::ResourceStates::Present;
		textureDesc.keepInitialState = true;

		m_SwapchainImages.clear();
		for (VkImage image : images)
		{
			SwapchainImage& swapchainImage = m_SwapchainImages.emplace_back();
			swapchainImage.Image = image;
			swapchainImage.Texture = m_NvrhiDevice->createHandleForNativeTexture(nvrhi::ObjectTypes::VK_Image, nvrhi::Object(image), textureDesc);
			swapchainImage.Framebuffer = m_NvrhiDevice->createFramebuffer(nvrhi::FramebufferDesc().addColorAttachment(swapchainImage.Texture));
		}

		// Present semaphores are indexed by swapchain image. Acquire semaphores rotate per frame: an acquire semaphore
		// is reused only after the frame that waited on it has completed, which frame pacing guarantees once there are
		// more semaphores than frames in flight.
		VkSemaphoreCreateInfo semaphoreInfo = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
		const uint32_t acquireSemaphoreCount = std::max(swapchainImageCount, m_Specification.MaxFramesInFlight) + 1;
		m_AcquireSemaphores.assign(acquireSemaphoreCount, VK_NULL_HANDLE);
		m_PresentSemaphores.assign(swapchainImageCount, VK_NULL_HANDLE);
		for (VkSemaphore& semaphore : m_AcquireSemaphores)
		{
			if (dispatch.vkCreateSemaphore(m_Device, &semaphoreInfo, nullptr, &semaphore) != VK_SUCCESS)
			{
				ST_CORE_ERROR("Failed to create swapchain semaphores");
				return false;
			}
		}
		for (VkSemaphore& semaphore : m_PresentSemaphores)
		{
			if (dispatch.vkCreateSemaphore(m_Device, &semaphoreInfo, nullptr, &semaphore) != VK_SUCCESS)
			{
				ST_CORE_ERROR("Failed to create swapchain semaphores");
				return false;
			}
		}
		m_AcquireSemaphoreIndex = 0;
		m_SwapchainDirty = false;
		m_SwapchainCreations++;

		// The modes the surface offers too: whether vsync paces the frames is the presentation engine's (a driver or the
		// compositor may present FIFO without waiting), and the log is where a report starts.
		std::string offeredModes;
		for (const VkPresentModeKHR mode : presentModes)
			offeredModes += fmt::format("{}{}", offeredModes.empty() ? "" : ", ", GetPresentModeName(mode));
		ST_CORE_INFO("Swapchain: {} x {}, {} images, {} ({}; the surface offers {})", extent.width, extent.height, swapchainImageCount,
			presentMode == VK_PRESENT_MODE_FIFO_KHR ? "vsync" : (presentMode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "immediate"),
			GetPresentModeName(presentMode), offeredModes);
		return true;
	}

	void VulkanGraphicsDevice::DestroySwapchainResources()
	{
		if (m_Device == VK_NULL_HANDLE)
			return;

		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
		// An acquired image's semaphore whose wait was not submitted is still to be waited for before it may be destroyed.
		if (m_PendingAcquireWait != VK_NULL_HANDLE && SubmitPendingAcquireWait() != VK_SUCCESS)
			ST_CORE_ERROR("Waiting for the acquired swapchain image failed while the swapchain is destroyed");
		if (m_NvrhiDevice)
			m_NvrhiDevice->waitForIdle();

		m_ImageAcquired = false;
		m_SwapchainImages.clear();
		if (m_NvrhiDevice)
			m_NvrhiDevice->runGarbageCollection();

		for (VkSemaphore semaphore : m_AcquireSemaphores)
		{
			if (semaphore != VK_NULL_HANDLE)
				dispatch.vkDestroySemaphore(m_Device, semaphore, nullptr);
		}
		for (VkSemaphore semaphore : m_PresentSemaphores)
		{
			if (semaphore != VK_NULL_HANDLE)
				dispatch.vkDestroySemaphore(m_Device, semaphore, nullptr);
		}
		m_AcquireSemaphores.clear();
		m_PresentSemaphores.clear();

		if (m_Swapchain != VK_NULL_HANDLE)
		{
			dispatch.vkDestroySwapchainKHR(m_Device, m_Swapchain, nullptr);
			m_Swapchain = VK_NULL_HANDLE;
		}
	}

	bool VulkanGraphicsDevice::RecreateSwapchainResources()
	{
		DestroySwapchainResources();
		return CreateSwapchainResources();
	}

	void VulkanGraphicsDevice::InitializeAcquiredImage()
	{
		// NVRHI tracks swapchain images as being in the Present state between frames, but an image that has
		// never been presented is still in VK_IMAGE_LAYOUT_UNDEFINED. Move it to PRESENT_SRC once, on first acquire.
		SwapchainImage& image = m_SwapchainImages[m_CurrentImageIndex];
		if (image.Initialized)
			return;

		m_BarrierCommandList->open();
		VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(m_BarrierCommandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
		VkImageMemoryBarrier barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		barrier.srcAccessMask = 0;
		barrier.dstAccessMask = 0;
		barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = image.Image;
		barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		// ALL_COMMANDS on both sides chains this transition after the acquire semaphore wait submitted just before.
		VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
			0, 0, nullptr, 0, nullptr, 1, &barrier);
		m_BarrierCommandList->close();
		m_NvrhiDevice->executeCommandList(m_BarrierCommandList);
		image.Initialized = true;
	}

	void VulkanGraphicsDevice::RecordQueueTransfer(nvrhi::ICommandList* commandList, const GPUQueueTransfer& transfer, bool acquire)
	{
		if (m_TransferQueue == VK_NULL_HANDLE || !commandList || (!transfer.Texture && !transfer.Buffer))
			return;
		// NVRHI's barriers waiting in the command list go first: the transfer follows whatever was recorded before it.
		commandList->commitBarriers();
		VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(commandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
		if (commandBuffer == VK_NULL_HANDLE)
			return;

		// The release makes the transfer queue's copies available (its destination half is ignored); the acquire makes them
		// visible to every later use on the graphics queue (its source half is ignored). Both name the same families and, for
		// images, the same layout transition, which happens once, between them.
		const VkPipelineStageFlags sourceStage = acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
		const VkPipelineStageFlags destinationStage = acquire ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
		const uint32_t transferFamily = static_cast<uint32_t>(m_TransferFamily);
		const uint32_t graphicsFamily = static_cast<uint32_t>(m_GraphicsFamily);
		if (transfer.Texture)
		{
			VkImageMemoryBarrier barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
			barrier.srcAccessMask = acquire ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT;
			barrier.dstAccessMask = acquire ? VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT : 0;
			barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			barrier.srcQueueFamilyIndex = transferFamily;
			barrier.dstQueueFamilyIndex = graphicsFamily;
			barrier.image = static_cast<VkImage>(transfer.Texture->getNativeObject(nvrhi::ObjectTypes::VK_Image).pointer);
			barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, transfer.FirstMip, transfer.MipCount, 0, 1 };
			VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(commandBuffer, sourceStage, destinationStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
			return;
		}
		VkBufferMemoryBarrier barrier = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
		barrier.srcAccessMask = acquire ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = acquire ? VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_SHADER_READ_BIT : 0;
		barrier.srcQueueFamilyIndex = transferFamily;
		barrier.dstQueueFamilyIndex = graphicsFamily;
		barrier.buffer = static_cast<VkBuffer>(transfer.Buffer->getNativeObject(nvrhi::ObjectTypes::VK_Buffer).pointer);
		barrier.offset = 0;
		barrier.size = VK_WHOLE_SIZE;
		VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(commandBuffer, sourceStage, destinationStage, 0, 0, nullptr, 1, &barrier, 0, nullptr);
	}

	void VulkanGraphicsDevice::RecordBufferToTextureCopies(nvrhi::ICommandList* commandList, std::span<const GPUBufferTextureCopy> copies)
	{
		if (!commandList || copies.empty())
			return;
		// The destinations' layouts through NVRHI's tracking (which then knows them), committed before the raw copies.
		for (const GPUBufferTextureCopy& copy : copies)
		{
			ST_CORE_ASSERT(copy.Source && copy.Destination && copy.SourceOffset % 16 == 0, "Invalid buffer-to-texture copy");
			commandList->setTextureState(copy.Destination, nvrhi::TextureSubresourceSet(copy.MipLevel, 1, 0, 1), nvrhi::ResourceStates::CopyDest);
		}
		commandList->commitBarriers();
		VkCommandBuffer commandBuffer = static_cast<VkCommandBuffer>(commandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
		if (commandBuffer == VK_NULL_HANDLE)
			return;

		for (const GPUBufferTextureCopy& copy : copies)
		{
			// Rows of whole blocks: the buffer's row length and image height are counted in texels, rounded up to blocks.
			const nvrhi::FormatInfo& format = nvrhi::getFormatInfo(copy.Destination->getDesc().format);
			const uint32_t blockSize = std::max<uint32_t>(format.blockSize, 1);
			VkBufferImageCopy region = {};
			region.bufferOffset = copy.SourceOffset;
			region.bufferRowLength = (copy.Width + blockSize - 1) / blockSize * blockSize;
			region.bufferImageHeight = (copy.Rows + blockSize - 1) / blockSize * blockSize;
			region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, copy.MipLevel, 0, 1 };
			region.imageOffset = { 0, static_cast<int32_t>(copy.FirstRow), 0 };
			region.imageExtent = { copy.Width, copy.Rows, std::max(copy.Depth, 1u) };
			const VkBuffer buffer = static_cast<VkBuffer>(copy.Source->getNativeObject(nvrhi::ObjectTypes::VK_Buffer).pointer);
			const VkImage image = static_cast<VkImage>(copy.Destination->getNativeObject(nvrhi::ObjectTypes::VK_Image).pointer);
			VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdCopyBufferToImage(commandBuffer, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		}
	}

	Scope<GPUTimestampPool> VulkanGraphicsDevice::CreateTimestampPool(uint32_t count)
	{
		if (!m_Info.SupportsTimestamps || count == 0 || m_Device == VK_NULL_HANDLE)
			return nullptr;
		VkQueryPoolCreateInfo info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
		info.queryType = VK_QUERY_TYPE_TIMESTAMP;
		info.queryCount = count;
		VkQueryPool pool = VK_NULL_HANDLE;
		const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateQueryPool(m_Device, &info, nullptr, &pool);
		if (result != VK_SUCCESS)
		{
			ST_CORE_ERROR("vkCreateQueryPool failed: {}", nvrhi::vulkan::resultToString(result));
			return nullptr;
		}
		auto timestamps = CreateScope<VulkanTimestampPool>(m_Device, m_NvrhiDevice.Get(), pool, count, m_HostQueryReset, m_TimestampValidBits);
		// New queries are in an undefined state: every one is reset before its first write or read.
		timestamps->ResetAll();
		return timestamps;
	}

	Scope<AccelerationStructureBackend> VulkanGraphicsDevice::CreateAccelerationStructureBackend()
	{
		if (!m_Info.SupportsRayQuery || m_Device == VK_NULL_HANDLE)
			return nullptr;
		return CreateVulkanAccelerationStructureBackend(m_NvrhiDevice.Get(), m_PhysicalDevice, m_Device);
	}

	void VulkanGraphicsDevice::OnDeviceLost(const char* operation, bool deviceLost)
	{
		if (!m_DeviceLost)
		{
			ST_CORE_CRITICAL("The graphics device was lost ({}) after {} frames. Rendering stops; restart the application.", operation, m_FrameIndex);
			if (deviceLost)
				ReportDeviceFault();
		}
		m_DeviceLost = true;
		m_ImageAcquired = false;
	}

	void VulkanGraphicsDevice::ReportDeviceFault()
	{
		if (!m_Info.DeviceFaultReports)
		{
			ST_CORE_ERROR("The device reports nothing about the loss: {}", m_DeviceFaultUnavailable);
			return;
		}
		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
		// First the counts, then the records: the second call fills at most as many as the first reported.
		VkDeviceFaultCountsEXT counts = { VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT };
		VkResult result = dispatch.vkGetDeviceFaultInfoEXT(m_Device, &counts, nullptr);
		if (result != VK_SUCCESS)
		{
			ST_CORE_ERROR("vkGetDeviceFaultInfoEXT failed: {}", nvrhi::vulkan::resultToString(result));
			return;
		}
		std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
		std::vector<VkDeviceFaultVendorInfoEXT> vendorInfos(counts.vendorInfoCount);
		const uint64_t vendorBinaryBytes = counts.vendorBinarySize;
		counts.vendorBinarySize = 0;
		VkDeviceFaultInfoEXT info = { VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT };
		info.pAddressInfos = addresses.empty() ? nullptr : addresses.data();
		info.pVendorInfos = vendorInfos.empty() ? nullptr : vendorInfos.data();
		result = dispatch.vkGetDeviceFaultInfoEXT(m_Device, &counts, &info);
		if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		{
			ST_CORE_ERROR("vkGetDeviceFaultInfoEXT failed: {}", nvrhi::vulkan::resultToString(result));
			return;
		}

		const VulkanDeviceFault fault = CopyVulkanDeviceFault(counts, info, static_cast<uint32_t>(addresses.size()), static_cast<uint32_t>(vendorInfos.size()),
			vendorBinaryBytes);
		for (const std::string& line : FormatVulkanDeviceFault(fault))
			ST_CORE_ERROR("{}", line);
	}

	bool VulkanGraphicsDevice::BeginFrame()
	{
		m_ImageAcquired = false;
		if (m_DeviceLost)
			return false;

		// Frame pacing: wait until the GPU has finished the frame that last used this slot.
		try
		{
			while (m_FramesInFlight.size() >= m_Specification.MaxFramesInFlight)
			{
				nvrhi::EventQueryHandle query = m_FramesInFlight.front();
				m_FramesInFlight.pop();
				m_NvrhiDevice->waitEventQuery(query);
				m_EventQueryPool.push_back(query);
			}
		}
		catch (const vk::SystemError& error)
		{
			OnDeviceLost(error.what(), error.code().value() == static_cast<int>(vk::Result::eErrorDeviceLost));
			return false;
		}

		if (!m_Window)
			return true; // Headless or no window: offscreen rendering only
		if (m_Surface == VK_NULL_HANDLE && !CreateSurface())
			return false; // Retried every frame

		const glm::uvec2 framebufferSize = m_Window->GetFramebufferSize();
		if (framebufferSize.x == 0 || framebufferSize.y == 0)
			return false; // Minimized

		if (m_Swapchain == VK_NULL_HANDLE || m_SwapchainDirty || framebufferSize != GetBackBufferSize())
		{
			if (!RecreateSwapchainResources() || m_Swapchain == VK_NULL_HANDLE)
				return false;
		}
		return AcquireImage();
	}

	bool VulkanGraphicsDevice::RenewBackBuffer()
	{
		if (!m_ImageAcquired || m_PendingAcquireWait == VK_NULL_HANDLE)
			return m_ImageAcquired; // No back buffer this frame, or work on it was submitted
		const glm::uvec2 framebufferSize = m_Window->GetFramebufferSize();
		if (framebufferSize.x == 0 || framebufferSize.y == 0 || (!m_SwapchainDirty && framebufferSize == GetBackBufferSize()))
			return true;
		return RecreateSwapchainResources() && m_Swapchain != VK_NULL_HANDLE && AcquireImage();
	}

	bool VulkanGraphicsDevice::AcquireImage()
	{
		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
		for (int attempt = 0; attempt < 2; attempt++)
		{
			VkSemaphore acquireSemaphore = m_AcquireSemaphores[m_AcquireSemaphoreIndex];
			VkResult result = dispatch.vkAcquireNextImageKHR(m_Device, m_Swapchain, UINT64_MAX, acquireSemaphore, VK_NULL_HANDLE, &m_CurrentImageIndex);
			if (result == VK_ERROR_OUT_OF_DATE_KHR)
			{
				if (!RecreateSwapchainResources() || m_Swapchain == VK_NULL_HANDLE)
					return false;
				continue;
			}
			if (result == VK_ERROR_DEVICE_LOST)
			{
				OnDeviceLost("vkAcquireNextImageKHR");
				return false;
			}
			if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
			{
				ST_CORE_ERROR("vkAcquireNextImageKHR failed: {}", nvrhi::vulkan::resultToString(result));
				// Rebuild the surface and swapchain next frame (e.g. after VK_ERROR_SURFACE_LOST_KHR).
				DestroySwapchainResources();
				DestroySurface();
				return false;
			}

			if (result == VK_SUBOPTIMAL_KHR)
				m_SwapchainDirty = true; // Present this frame, recreate before the next one

			m_AcquireSemaphoreIndex = (m_AcquireSemaphoreIndex + 1) % static_cast<uint32_t>(m_AcquireSemaphores.size());

			// The GPU waits for the image only once the frame's first work on it is about to be submitted (PrepareBackBuffer):
			// waiting here would make every submission of the frame wait for the display, the asset uploads too.
			m_PendingAcquireWait = acquireSemaphore;
			m_ImageAcquired = true;
			return true;
		}
		return false;
	}

	VkResult VulkanGraphicsDevice::SubmitPendingAcquireWait()
	{
		// Every later submission on the graphics queue waits for the image. NVRHI's own semaphore waits use the TOP_OF_PIPE
		// stage, which blocks nothing, so the wait is submitted here with ALL_COMMANDS: a semaphore wait also orders all work
		// submitted after it on the same queue (and none submitted before it, such as the frame's uploads).
		const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		VkSubmitInfo submitInfo = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
		submitInfo.waitSemaphoreCount = 1;
		submitInfo.pWaitSemaphores = &m_PendingAcquireWait;
		submitInfo.pWaitDstStageMask = &waitStage;
		const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
		m_PendingAcquireWait = VK_NULL_HANDLE;
		return result;
	}

	bool VulkanGraphicsDevice::PrepareBackBuffer()
	{
		if (!m_ImageAcquired)
			return false;
		if (m_PendingAcquireWait == VK_NULL_HANDLE)
			return true; // Submitted earlier in the frame

		const VkResult result = SubmitPendingAcquireWait();
		if (result != VK_SUCCESS)
		{
			if (result == VK_ERROR_DEVICE_LOST)
			{
				OnDeviceLost("vkQueueSubmit");
			}
			else
			{
				// The acquired image and its signaled semaphore cannot be used; start over with a new swapchain.
				ST_CORE_ERROR("vkQueueSubmit failed: {}", nvrhi::vulkan::resultToString(result));
				DestroySwapchainResources();
			}
			m_ImageAcquired = false;
			return false;
		}
		InitializeAcquiredImage();
		return true;
	}

	void VulkanGraphicsDevice::EndFrame()
	{
		// Present waits for the image's acquisition too, also in a frame that never used the back buffer.
		if (m_ImageAcquired)
			PrepareBackBuffer();
		if (m_ImageAcquired)
		{
			VkSemaphore presentSemaphore = m_PresentSemaphores[m_CurrentImageIndex];
			m_NvrhiVulkanDevice->queueSignalSemaphore(nvrhi::CommandQueue::Graphics, presentSemaphore, 0);

			// NVRHI attaches queued semaphore signals to the next submission; submit an empty command list to flush.
			m_BarrierCommandList->open();
			m_BarrierCommandList->close();
			m_NvrhiDevice->executeCommandList(m_BarrierCommandList);

			VkPresentInfoKHR presentInfo = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
			presentInfo.waitSemaphoreCount = 1;
			presentInfo.pWaitSemaphores = &presentSemaphore;
			presentInfo.swapchainCount = 1;
			presentInfo.pSwapchains = &m_Swapchain;
			presentInfo.pImageIndices = &m_CurrentImageIndex;
			const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkQueuePresentKHR(m_GraphicsQueue, &presentInfo);
			if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
				m_SwapchainDirty = true;
			else if (result == VK_ERROR_DEVICE_LOST)
				OnDeviceLost("vkQueuePresentKHR");
			else if (result != VK_SUCCESS)
				ST_CORE_ERROR("vkQueuePresentKHR failed: {}", nvrhi::vulkan::resultToString(result));

			m_ImageAcquired = false;
		}

		nvrhi::EventQueryHandle query;
		if (!m_EventQueryPool.empty())
		{
			query = m_EventQueryPool.back();
			m_EventQueryPool.pop_back();
		}
		else
		{
			query = m_NvrhiDevice->createEventQuery();
		}
		m_NvrhiDevice->resetEventQuery(query);
		m_NvrhiDevice->setEventQuery(query, nvrhi::CommandQueue::Graphics);
		m_FramesInFlight.push(query);

		m_NvrhiDevice->runGarbageCollection();
		m_FrameIndex++;
	}

	void VulkanGraphicsDevice::Shutdown()
	{
		if (m_NvrhiDevice)
			m_NvrhiDevice->waitForIdle();

		DestroySwapchain();
		while (!m_FramesInFlight.empty())
			m_FramesInFlight.pop();
		m_EventQueryPool.clear();
		m_BarrierCommandList = nullptr;

		if (m_NvrhiDevice)
			m_NvrhiDevice->runGarbageCollection();
		m_NvrhiDevice = nullptr;
		m_NvrhiVulkanDevice = nullptr;
		m_PipelineCache = VK_NULL_HANDLE;

		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
		if (m_Device != VK_NULL_HANDLE)
		{
			dispatch.vkDestroyDevice(m_Device, nullptr);
			m_Device = VK_NULL_HANDLE;
		}
		if (m_DebugMessenger != VK_NULL_HANDLE)
		{
			dispatch.vkDestroyDebugUtilsMessengerEXT(m_Instance, m_DebugMessenger, nullptr);
			m_DebugMessenger = VK_NULL_HANDLE;
		}
		if (m_Instance != VK_NULL_HANDLE)
		{
			dispatch.vkDestroyInstance(m_Instance, nullptr);
			m_Instance = VK_NULL_HANDLE;
		}
	}

}
