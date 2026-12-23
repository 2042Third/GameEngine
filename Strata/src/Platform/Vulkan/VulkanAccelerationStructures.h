#pragma once

#include "Strata/Core/Base.h"

#include <nvrhi/nvrhi.h>
#include <vulkan/vulkan_core.h>

namespace Strata
{

	class AccelerationStructureBackend;

	// Bottom-level acceleration structures built with Vulkan's own calls: NVRHI builds each into a buffer of its own and cannot
	// compact them. For devices with ray queries only (GraphicsDeviceInfo::SupportsRayQuery); null when the entry points are
	// missing (logged).
	Scope<AccelerationStructureBackend> CreateVulkanAccelerationStructureBackend(nvrhi::IDevice* nvrhiDevice, VkPhysicalDevice physicalDevice, VkDevice device);

}
