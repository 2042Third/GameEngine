#include "stpch.h"
#include "Platform/Vulkan/VulkanRayTracingSupport.h"

#include <utility>

namespace Strata
{

	std::string GetRayQueryUnavailableReason(bool wanted, const VulkanRayTracingOffer& offer, std::string_view offReason)
	{
		if (!wanted)
			return offReason.empty() ? GraphicsDeviceSpecification().RayTracingOffReason : std::string(offReason); // Never empty: that means supported
		const std::pair<bool, const char*> needed[] = {
			{ offer.AccelerationStructureExtension, "VK_KHR_acceleration_structure" },
			{ offer.RayQueryExtension, "VK_KHR_ray_query" },
			{ offer.DeferredHostOperationsExtension, "VK_KHR_deferred_host_operations" },
			{ offer.RayTracingPipelineExtension, "VK_KHR_ray_tracing_pipeline" },
			{ offer.AccelerationStructure, "the accelerationStructure feature" },
			{ offer.RayQuery, "the rayQuery feature" },
			{ offer.RayTracingPipeline, "the rayTracingPipeline feature" },
			{ offer.BufferDeviceAddress, "the bufferDeviceAddress feature" }
		};
		for (const auto& [present, name] : needed)
		{
			// The first one missing is enough to say: a card without ray tracing misses them all.
			if (!present)
				return fmt::format("No ray tracing: the graphics driver lacks {} (a newer one may have it)", name);
		}
		return {};
	}

}
