#include "stpch.h"
#include "Platform/Vulkan/VulkanPipelineCacheData.h"

#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <cstring>

namespace Strata
{

	bool IsPipelineCacheDataOf(std::span<const uint8_t> data, uint32_t vendorID, uint32_t deviceID, std::span<const uint8_t, 16> cacheUUID)
	{
		static_assert(VK_UUID_SIZE == 16);
		VkPipelineCacheHeaderVersionOne header;
		if (data.size() < sizeof(header))
			return false;
		std::memcpy(&header, data.data(), sizeof(header));
		return header.headerSize == sizeof(header) && header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && header.vendorID == vendorID
			&& header.deviceID == deviceID && std::equal(cacheUUID.begin(), cacheUUID.end(), std::begin(header.pipelineCacheUUID));
	}

}
