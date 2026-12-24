#include "Renderer/RayTracingTestUtils.h"

#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/ShaderLibrary.h"

#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#include <vulkan/vulkan.hpp>

#include <doctest/doctest.h>
#include <nvrhi/nvrhi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <string_view>

namespace Strata::Tests
{

	namespace
	{

		nvrhi::BufferHandle CreateInputBuffer(nvrhi::IDevice* device, uint64_t bytes, uint32_t stride, bool instances, const char* name)
		{
			nvrhi::BufferDesc desc;
			desc.byteSize = bytes;
			desc.structStride = stride;
			desc.isAccelStructBuildInput = instances;
			desc.debugName = name;
			desc.initialState = instances ? nvrhi::ResourceStates::AccelStructBuildInput : nvrhi::ResourceStates::ShaderResource;
			desc.keepInitialState = true;
			return device->createBuffer(desc);
		}

	}

	bool DriverOffersRayQueries(GPUContext& gpu)
	{
		const VkPhysicalDevice physicalDevice = gpu.GetNvrhiDevice()->getNativeObject(nvrhi::ObjectTypes::VK_PhysicalDevice);
		REQUIRE(physicalDevice != VK_NULL_HANDLE);
		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
		uint32_t count = 0;
		REQUIRE(dispatch.vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, nullptr) == VK_SUCCESS);
		std::vector<VkExtensionProperties> extensions(count);
		REQUIRE(dispatch.vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, extensions.data()) == VK_SUCCESS);
		for (const std::string_view name : { VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
				VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME })
		{
			if (std::none_of(extensions.begin(), extensions.end(), [name](const VkExtensionProperties& extension) { return extension.extensionName == name; }))
				return false;
		}

		VkPhysicalDeviceVulkan12Features features12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
		VkPhysicalDeviceAccelerationStructureFeaturesKHR structures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
		VkPhysicalDeviceRayQueryFeaturesKHR rayQuery = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
		VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayPipeline = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR };
		VkPhysicalDeviceFeatures2 features = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		features.pNext = &features12;
		features12.pNext = &structures;
		structures.pNext = &rayQuery;
		rayQuery.pNext = &rayPipeline;
		dispatch.vkGetPhysicalDeviceFeatures2(physicalDevice, &features);
		return features12.bufferDeviceAddress == VK_TRUE && structures.accelerationStructure == VK_TRUE && rayQuery.rayQuery == VK_TRUE
			&& rayPipeline.rayTracingPipeline == VK_TRUE;
	}

	bool HasRayQueries(GPUContext& gpu)
	{
		if (gpu.GetDevice().GetInfo().SupportsRayQuery)
			return true;
		CHECK_FALSE((GPUContext::IsRayTracingWanted() && DriverOffersRayQueries(gpu)));
		CHECK(Renderer::GetAccelerationStructures() == nullptr);
		CHECK(Renderer::GetMeshAccelerationStructures() == nullptr);
		MESSAGE("skipped: no ray tracing");
		return false;
	}

	std::vector<TestHit> TraceOnGPU(GPUContext& gpu, std::span<const TestInstance> instances, std::span<const TestRay> rays)
	{
		nvrhi::IDevice* device = gpu.GetNvrhiDevice();
		std::vector<nvrhi::rt::InstanceDesc> descs;
		for (const TestInstance& instance : instances)
		{
			nvrhi::rt::InstanceDesc& desc = descs.emplace_back();
			for (int row = 0; row < 3; row++)
			{
				for (int column = 0; column < 3; column++)
					desc.transform[row * 4 + column] = row == column ? 1.0f : 0.0f;
				desc.transform[row * 4 + 3] = instance.Translation[row];
			}
			desc.instanceID = instance.Number;
			desc.instanceMask = 1;
			desc.flags = nvrhi::rt::InstanceFlags::TriangleCullDisable | nvrhi::rt::InstanceFlags::ForceOpaque;
			desc.blasDeviceAddress = instance.Address;
		}

		nvrhi::rt::AccelStructDesc topDesc;
		topDesc.setTopLevelMaxInstances(descs.size());
		topDesc.buildFlags = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace; // As it is built: NVRHI sizes its memory by them
		topDesc.debugName = "TestTopLevel";
		const nvrhi::rt::AccelStructHandle top = device->createAccelStruct(topDesc);
		const nvrhi::BufferHandle instanceBuffer = CreateInputBuffer(device, descs.size() * sizeof(nvrhi::rt::InstanceDesc), sizeof(nvrhi::rt::InstanceDesc), true,
			"TestInstances");
		const nvrhi::BufferHandle rayBuffer = CreateInputBuffer(device, rays.size_bytes(), sizeof(TestRay), false, "TestRays");
		nvrhi::BufferDesc hitDesc;
		hitDesc.byteSize = rays.size() * sizeof(TestHit);
		hitDesc.structStride = sizeof(TestHit);
		hitDesc.canHaveUAVs = true;
		hitDesc.debugName = "TestHits";
		hitDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
		hitDesc.keepInitialState = true;
		const nvrhi::BufferHandle hitBuffer = device->createBuffer(hitDesc);

		nvrhi::BindingLayoutDesc layoutDesc;
		layoutDesc.visibility = nvrhi::ShaderType::Compute;
		layoutDesc.bindings = { nvrhi::BindingLayoutItem::RayTracingAccelStruct(0), nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
			nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0), nvrhi::BindingLayoutItem::PushConstants(0, sizeof(uint32_t)) };
		const nvrhi::BindingLayoutHandle layout = device->createBindingLayout(layoutDesc);
		nvrhi::ComputePipelineDesc pipelineDesc;
		pipelineDesc.CS = Renderer::GetShaderLibrary().Get("Debug/TraceRays.comp");
		pipelineDesc.bindingLayouts = { layout };
		if (!top || !instanceBuffer || !rayBuffer || !hitBuffer || !layout || !pipelineDesc.CS)
			return {};
		const nvrhi::ComputePipelineHandle pipeline = device->createComputePipeline(pipelineDesc);
		nvrhi::BindingSetDesc setDesc;
		setDesc.bindings = { nvrhi::BindingSetItem::RayTracingAccelStruct(0, top), nvrhi::BindingSetItem::StructuredBuffer_SRV(1, rayBuffer),
			nvrhi::BindingSetItem::StructuredBuffer_UAV(0, hitBuffer), nvrhi::BindingSetItem::PushConstants(0, sizeof(uint32_t)) };
		const nvrhi::BindingSetHandle set = device->createBindingSet(setDesc, layout);
		const nvrhi::CommandListHandle commandList = device->createCommandList();
		if (!pipeline || !set || !commandList)
			return {};

		commandList->open();
		commandList->writeBuffer(instanceBuffer, descs.data(), descs.size() * sizeof(nvrhi::rt::InstanceDesc));
		commandList->writeBuffer(rayBuffer, rays.data(), rays.size_bytes());
		commandList->buildTopLevelAccelStructFromBuffer(top, instanceBuffer, 0, descs.size(), nvrhi::rt::AccelStructBuildFlags::PreferFastTrace);
		nvrhi::ComputeState state;
		state.pipeline = pipeline;
		state.bindings = { set };
		commandList->setComputeState(state);
		const uint32_t count = static_cast<uint32_t>(rays.size());
		commandList->setPushConstants(&count, sizeof(count));
		commandList->dispatch((count + 63) / 64);
		commandList->close();
		if (!gpu.ExecuteAndWait(commandList))
			return {};
		if (instances.size() <= 8)
			DumpTopLevel("plain", top->getDeviceAddress(), static_cast<uint32_t>(instances.size()));
		const std::vector<uint8_t> bytes = ReadBufferRange(gpu, hitBuffer, 0, hitDesc.byteSize);
		if (bytes.size() != hitDesc.byteSize)
			return {};
		std::vector<TestHit> hits(rays.size());
		std::memcpy(hits.data(), bytes.data(), bytes.size());
		return hits;
	}

	TestHit TraceOnCPU(const Mesh& mesh, uint32_t level, const glm::vec3& translation, const TestRay& ray)
	{
		TestHit closest;
		const glm::dvec3 origin = glm::dvec3(ray.Origin) - glm::dvec3(translation);
		const glm::dvec3 direction(ray.Direction);
		double nearest = ray.MaxDistance;
		for (size_t geometry = 0; geometry < mesh.GetSubmeshes().size(); geometry++)
		{
			const Submesh& submesh = mesh.GetSubmeshes()[geometry];
			const MeshLOD& lod = submesh.LODs[std::min<size_t>(level, submesh.LODs.size() - 1)];
			for (uint32_t triangle = 0; triangle < lod.IndexCount / 3; triangle++)
			{
				glm::dvec3 corners[3];
				for (uint32_t corner = 0; corner < 3; corner++)
					corners[corner] = mesh.GetPositions()[submesh.BaseVertex + mesh.GetIndices()[lod.IndexOffset + triangle * 3 + corner]];
				const glm::dvec3 first = corners[1] - corners[0];
				const glm::dvec3 second = corners[2] - corners[0];
				const glm::dvec3 cross = glm::cross(direction, second);
				const double determinant = glm::dot(first, cross);
				if (determinant == 0.0)
					continue;
				const glm::dvec3 offset = origin - corners[0];
				const double u = glm::dot(offset, cross) / determinant;
				const glm::dvec3 other = glm::cross(offset, first);
				const double v = glm::dot(direction, other) / determinant;
				const double distance = glm::dot(second, other) / determinant;
				if (u < 0.0 || v < 0.0 || u + v > 1.0 || distance < ray.MinDistance || distance >= nearest)
					continue;
				nearest = distance;
				closest = { static_cast<float>(distance), 0, static_cast<uint32_t>(geometry), triangle };
			}
		}
		return closest;
	}

	std::vector<TestRay> MakeInwardRays(size_t count, const glm::vec3& center, float radius, uint32_t seed)
	{
		// The generator's own numbers: the standard distributions differ between libraries.
		std::mt19937 random(seed);
		const auto unit = [&random]() { return static_cast<float>(random() >> 8) / 16777216.0f; };
		const auto onSphere = [&unit]()
		{
			const float z = unit() * 2.0f - 1.0f;
			const float angle = unit() * 6.2831853f;
			const float ring = std::sqrt(std::max(1.0f - z * z, 0.0f));
			return glm::vec3(ring * std::cos(angle), ring * std::sin(angle), z);
		};
		std::vector<TestRay> rays(count);
		for (TestRay& ray : rays)
		{
			ray.Origin = center + onSphere() * radius;
			const glm::vec3 target = center + onSphere() * (radius * 0.4f * unit());
			ray.Direction = glm::normalize(target - ray.Origin);
			ray.MaxDistance = 2.0f * radius;
		}
		return rays;
	}

	void DumpTopLevel(const char* what, uint64_t address, uint32_t leaves)
	{
		// lvp_acceleration_structure.h of Mesa 25.2.8: a header of 40 bytes (bounds 24, serialization size, instance count, offset of
		// the leaves, padding), box nodes of 56 bytes (two boxes, two children), instance leaves of 120 bytes.
		const uint8_t* bytes = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(address));
		uint32_t header[10];
		std::memcpy(header, bytes, sizeof(header));
		std::printf("DIAG %s: top level %llx, %u instances, leaves at %u (%u internal nodes)\n", what, static_cast<unsigned long long>(address), header[7], header[8],
			(header[8] - 40) / 56);
		std::vector<bool> named(leaves, false);
		std::string children;
		for (uint32_t node = 0; node < (header[8] - 40) / 56; node++)
		{
			uint32_t child[2];
			std::memcpy(child, bytes + 40 + node * 56 + 48, sizeof(child));
			for (const uint32_t id : child)
			{
				if (id == 0xFFFFFFFFu || (id & 3u) != 2u)
					continue;
				const uint32_t leaf = ((id & ~3u) - header[8]) / 120;
				children += " " + std::to_string(leaf);
				if (leaf < leaves)
					named[leaf] = true;
			}
		}
		std::printf("DIAG   leaves its boxes name:%s\n", children.c_str());
		for (uint32_t leaf = 0; leaf < leaves; leaf++)
		{
			uint32_t words[4];
			std::memcpy(words, bytes + header[8] + leaf * 120, sizeof(words));
			std::printf("DIAG   leaf %u%s: structure %08x%08x, number and mask %08x, flags %08x\n", leaf, named[leaf] ? " (named)" : "", words[1], words[0], words[2], words[3]);
		}
		std::fflush(stdout);
	}

	void RunEmptyFrame(GPUContext& gpu)
	{
		REQUIRE(gpu.GetDevice().BeginFrame());
		Renderer::BeginFrame();
		gpu.GetDevice().EndFrame();
	}

	bool RunFramesUntil(GPUContext& gpu, const std::function<bool()>& condition)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (!condition())
		{
			if (std::chrono::steady_clock::now() > deadline)
				return false;
			gpu.GetDevice().WaitForIdle();
			RunEmptyFrame(gpu);
		}
		return true;
	}

}
