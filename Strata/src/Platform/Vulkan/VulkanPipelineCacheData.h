#pragma once

#include <cstdint>
#include <span>

namespace Strata
{

	// Whether `data` (what vkGetPipelineCacheData returned at an earlier start) is of this GPU and driver, whose vendor, device and
	// pipelineCacheUUID its header names. Drivers must ignore data that is not theirs, but not all have.
	bool IsPipelineCacheDataOf(std::span<const uint8_t> data, uint32_t vendorID, uint32_t deviceID, std::span<const uint8_t, 16> cacheUUID);

}
