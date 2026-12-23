#pragma once

#include "Strata/Core/Base.h"

#include <nvrhi/nvrhi.h>
#include <vulkan/vulkan_core.h>

namespace Strata
{

	class AccelerationStructureBackend;

	// Whether the loader gave the device made last the entry points the structures need: a device without them has no ray
	// queries, whatever its driver offers.
	bool HasAccelerationStructureEntryPoints();

	// Bottom-level acceleration structures built with Vulkan's own calls: NVRHI builds each into a buffer of its own and cannot
	// compact them. For devices with ray queries only (GraphicsDeviceInfo::SupportsRayQuery).
	Scope<AccelerationStructureBackend> CreateVulkanAccelerationStructureBackend(nvrhi::IDevice* nvrhiDevice, VkPhysicalDevice physicalDevice, VkDevice device);

}
