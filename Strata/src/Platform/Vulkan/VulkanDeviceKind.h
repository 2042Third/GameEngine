#pragma once

#include "Strata/Renderer/GraphicsDevice.h"

#include <vulkan/vulkan_core.h>

#include <cstdint>

namespace Strata
{

	GraphicsDeviceType GetGraphicsDeviceType(VkPhysicalDeviceType type);

	// The memory of a device's own (its device-local heaps). Drivers may list a window into the graphics card's memory that the
	// processor reaches as a heap of its own (256 MiB without Resizable BAR), so the heaps' sum says more than the card has.
	struct DeviceLocalMemory
	{
		uint64_t Total = 0;
		uint64_t LargestHeap = 0;
	};
	DeviceLocalMemory GetDeviceLocalMemory(const VkPhysicalDeviceMemoryProperties& properties);

}
