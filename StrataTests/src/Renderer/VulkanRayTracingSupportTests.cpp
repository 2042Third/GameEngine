#include <doctest/doctest.h>

#include "Platform/Vulkan/VulkanRayTracingSupport.h"

#include <iterator>
#include <string>
#include <utility>

using namespace Strata;

namespace
{

	VulkanRayTracingOffer Everything()
	{
		VulkanRayTracingOffer offer;
		offer.AccelerationStructureExtension = true;
		offer.RayQueryExtension = true;
		offer.DeferredHostOperationsExtension = true;
		offer.RayTracingPipelineExtension = true;
		offer.AccelerationStructure = true;
		offer.RayQuery = true;
		offer.RayTracingPipeline = true;
		offer.BufferDeviceAddress = true;
		return offer;
	}

}

TEST_SUITE("Renderer.RayTracingSupport")
{
	TEST_CASE("A device that offers everything has ray queries, unless they are switched off")
	{
		CHECK(Everything().HasExtensions());
		CHECK(GetRayQueryUnavailableReason(true, Everything()).empty());
		CHECK(GetRayQueryUnavailableReason(false, Everything()) == "Ray tracing is switched off: start without --no-ray-tracing");
		// An application's own reason, never an empty one, which would say that rays are supported.
		CHECK(GetRayQueryUnavailableReason(false, Everything(), "Rays are off here") == "Rays are off here");
		CHECK(GetRayQueryUnavailableReason(false, Everything(), "") == "Ray tracing is switched off: start without --no-ray-tracing");
		// Switched off comes first: what the device lacks does not matter then.
		CHECK(GetRayQueryUnavailableReason(false, VulkanRayTracingOffer()) == "Ray tracing is switched off: start without --no-ray-tracing");
	}

	TEST_CASE("Each missing part leaves the device without ray queries and is named")
	{
		const std::pair<bool VulkanRayTracingOffer::*, const char*> parts[] = {
			{ &VulkanRayTracingOffer::AccelerationStructureExtension, "VK_KHR_acceleration_structure" },
			{ &VulkanRayTracingOffer::RayQueryExtension, "VK_KHR_ray_query" },
			{ &VulkanRayTracingOffer::DeferredHostOperationsExtension, "VK_KHR_deferred_host_operations" },
			{ &VulkanRayTracingOffer::RayTracingPipelineExtension, "VK_KHR_ray_tracing_pipeline" },
			{ &VulkanRayTracingOffer::AccelerationStructure, "accelerationStructure" },
			{ &VulkanRayTracingOffer::RayQuery, "rayQuery" },
			{ &VulkanRayTracingOffer::RayTracingPipeline, "rayTracingPipeline" },
			{ &VulkanRayTracingOffer::BufferDeviceAddress, "bufferDeviceAddress" }
		};
		for (size_t index = 0; index < std::size(parts); index++)
		{
			INFO(parts[index].second);
			VulkanRayTracingOffer offer = Everything();
			offer.*parts[index].first = false;
			const std::string reason = GetRayQueryUnavailableReason(true, offer);
			CHECK(reason.starts_with("No ray tracing: "));
			CHECK(reason.ends_with("(a newer one may have it)"));
			CHECK(reason.find(parts[index].second) != std::string::npos);
			// The features may only be asked for when all four extensions, the first four parts, are there.
			CHECK(offer.HasExtensions() == (index >= 4));
		}
	}
}
