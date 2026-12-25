#include "stpch.h"
#include "Platform/Vulkan/VulkanDeviceKind.h"

#include <algorithm>

namespace Strata
{

	GraphicsDeviceType GetGraphicsDeviceType(VkPhysicalDeviceType type)
	{
		switch (type)
		{
			case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return GraphicsDeviceType::Integrated;
			case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return GraphicsDeviceType::Discrete;
			case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return GraphicsDeviceType::Virtual;
			case VK_PHYSICAL_DEVICE_TYPE_CPU: return GraphicsDeviceType::Software;
			case VK_PHYSICAL_DEVICE_TYPE_OTHER:
			case VK_PHYSICAL_DEVICE_TYPE_MAX_ENUM:
				break;
		}
		return GraphicsDeviceType::Unknown;
	}

	DeviceLocalMemory GetDeviceLocalMemory(const VkPhysicalDeviceMemoryProperties& properties)
	{
		DeviceLocalMemory memory;
		for (uint32_t heap = 0; heap < std::min<uint32_t>(properties.memoryHeapCount, VK_MAX_MEMORY_HEAPS); heap++)
		{
			if (!(properties.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
				continue;
			memory.Total += properties.memoryHeaps[heap].size;
			memory.LargestHeap = std::max<uint64_t>(memory.LargestHeap, properties.memoryHeaps[heap].size);
		}
		return memory;
	}

}
