#include <doctest/doctest.h>

#include "Platform/Vulkan/VulkanDeviceKind.h"

#include <cstdint>
#include <initializer_list>
#include <utility>

using namespace Strata;

namespace
{

	VkPhysicalDeviceMemoryProperties MakeHeaps(std::initializer_list<std::pair<uint64_t, VkMemoryHeapFlags>> heaps)
	{
		VkPhysicalDeviceMemoryProperties properties = {};
		for (const auto& [size, flags] : heaps)
			properties.memoryHeaps[properties.memoryHeapCount++] = VkMemoryHeap { size, flags };
		return properties;
	}

	constexpr VkMemoryHeapFlags c_Local = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;

}

TEST_SUITE("Renderer.DeviceKind")
{
	TEST_CASE("The largest device-local heap is the card's memory, whatever windows into it the driver lists beside it")
	{
		// A card without Resizable BAR: its memory, the computer's and the 256 MiB the processor reaches.
		const DeviceLocalMemory window = GetDeviceLocalMemory(MakeHeaps({ { 6442450944ull, c_Local }, { 31239137280ull, 0 }, { 268435456ull, c_Local } }));
		CHECK(window.LargestHeap == 6442450944ull);
		CHECK(window.Total == 6442450944ull + 268435456ull);
		// The order says nothing.
		CHECK(GetDeviceLocalMemory(MakeHeaps({ { 268435456ull, c_Local }, { 8534777856ull, c_Local } })).LargestHeap == 8534777856ull);
		// An integrated GPU's memory is the computer's.
		const DeviceLocalMemory shared = GetDeviceLocalMemory(MakeHeaps({ { 17179869184ull, c_Local } }));
		CHECK(shared.LargestHeap == 17179869184ull);
		CHECK(shared.Total == shared.LargestHeap);
		// None at all.
		CHECK(GetDeviceLocalMemory(MakeHeaps({ { 17179869184ull, 0 } })).LargestHeap == 0);
		CHECK(GetDeviceLocalMemory({}).Total == 0);
	}

	TEST_CASE("Every device type of the driver has a kind")
	{
		CHECK(GetGraphicsDeviceType(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) == GraphicsDeviceType::Integrated);
		CHECK(GetGraphicsDeviceType(VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) == GraphicsDeviceType::Discrete);
		CHECK(GetGraphicsDeviceType(VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) == GraphicsDeviceType::Virtual);
		CHECK(GetGraphicsDeviceType(VK_PHYSICAL_DEVICE_TYPE_CPU) == GraphicsDeviceType::Software);
		CHECK(GetGraphicsDeviceType(VK_PHYSICAL_DEVICE_TYPE_OTHER) == GraphicsDeviceType::Unknown);
	}
}
