#pragma once

#include "Strata/Renderer/GraphicsDevice.h"

#include <string>
#include <string_view>

namespace Strata
{

	// What a Vulkan device offers of what ray queries need (VulkanGraphicsDevice::CreateLogicalDevice). Strata traces with
	// ray queries only, but NVRHI names the ray tracing pipelines' buffer usage and shader stage wherever acceleration
	// structures are on, so their extension is needed as well; structures are built from buffers named by their addresses.
	struct VulkanRayTracingOffer
	{
		bool AccelerationStructureExtension = false;  // VK_KHR_acceleration_structure
		bool RayQueryExtension = false;               // VK_KHR_ray_query
		bool DeferredHostOperationsExtension = false; // VK_KHR_deferred_host_operations
		bool RayTracingPipelineExtension = false;     // VK_KHR_ray_tracing_pipeline
		bool AccelerationStructure = false;           // The features of the same names
		bool RayQuery = false;
		bool RayTracingPipeline = false;
		bool BufferDeviceAddress = false;

		// Whether the extensions are all there: only then may their features be asked for.
		bool HasExtensions() const
		{
			return AccelerationStructureExtension && RayQueryExtension && DeferredHostOperationsExtension && RayTracingPipelineExtension;
		}
	};

	// Why a device made with this offer has no ray queries, as a sentence for people (GraphicsDeviceInfo::RayQueryUnavailable);
	// empty when it has them. `wanted` is GraphicsDeviceSpecification::RayTracing.
	// `offReason`, its RayTracingOffReason, is the answer when they were not wanted.
	std::string GetRayQueryUnavailableReason(bool wanted, const VulkanRayTracingOffer& offer,
		std::string_view offReason = GraphicsDeviceSpecification().RayTracingOffReason);

}
