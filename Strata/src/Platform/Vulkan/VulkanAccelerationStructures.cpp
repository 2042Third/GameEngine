#include "stpch.h"
#include "Platform/Vulkan/VulkanAccelerationStructures.h"

#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/Renderer.h"

#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#include <vulkan/vulkan.hpp>

#include <nvrhi/vulkan.h>

#include <algorithm>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		uint64_t AlignUp(uint64_t value, uint64_t alignment)
		{
			return (value + alignment - 1) / alignment * alignment;
		}

		class VulkanStorage final : public AccelerationStructureBackend::Storage
		{
		public:
			explicit VulkanStorage(nvrhi::BufferHandle buffer)
				: m_Buffer(std::move(buffer))
			{
			}

			VkBuffer GetBuffer() const { return m_Buffer->getNativeObject(nvrhi::ObjectTypes::VK_Buffer); }
		private:
			nvrhi::BufferHandle m_Buffer;
		};

		class VulkanStructure final : public AccelerationStructureBackend::Structure
		{
		public:
			VulkanStructure(VkDevice device, VkAccelerationStructureKHR structure)
				: m_Device(device), m_Structure(structure)
			{
				VkAccelerationStructureDeviceAddressInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
				info.accelerationStructure = structure;
				m_Address = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetAccelerationStructureDeviceAddressKHR(device, &info);
			}

			~VulkanStructure() override
			{
				VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyAccelerationStructureKHR(m_Device, m_Structure, nullptr);
			}

			uint64_t GetAddress() const override { return m_Address; }
			VkAccelerationStructureKHR Get() const { return m_Structure; }
		private:
			VkDevice m_Device = VK_NULL_HANDLE;
			VkAccelerationStructureKHR m_Structure = VK_NULL_HANDLE;
			uint64_t m_Address = 0;
		};

		// The geometries of one build as Vulkan takes them.
		struct BuildInput
		{
			std::vector<VkAccelerationStructureGeometryKHR> Geometries;
			std::vector<VkAccelerationStructureBuildRangeInfoKHR> Ranges;
			std::vector<uint32_t> TriangleCounts;

			explicit BuildInput(std::span<const AccelerationGeometry> geometries)
			{
				for (const AccelerationGeometry& source : geometries)
				{
					VkAccelerationStructureGeometryKHR geometry = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
					geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
					VkAccelerationStructureGeometryTrianglesDataKHR& triangles = geometry.geometry.triangles;
					triangles = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR };
					triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
					triangles.vertexData.deviceAddress = source.Positions->getGpuVirtualAddress() + source.PositionOffset;
					triangles.vertexStride = GeometryPool::c_PositionStride;
					triangles.maxVertex = std::max(source.VertexCount, 1u) - 1;
					triangles.indexType = VK_INDEX_TYPE_UINT32;
					triangles.indexData.deviceAddress = source.Indices->getGpuVirtualAddress() + source.IndexOffset;
					Geometries.push_back(geometry);
					Ranges.push_back({ source.IndexCount / 3, 0, 0, 0 });
					TriangleCounts.push_back(source.IndexCount / 3);
				}
			}

			// Of a structure that is compacted once, or of a dynamic one, which is refitted instead.
			VkAccelerationStructureBuildGeometryInfoKHR GetInfo(bool dynamic) const
			{
				VkAccelerationStructureBuildGeometryInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
				info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
				// A dynamic one is worked on every frame, for the few rays that meet it: 64 characters of 10,000 triangles take a
				// quarter of the time to refit when the driver may build them fast.
				info.flags = dynamic ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR
					: VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
				info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
				info.geometryCount = static_cast<uint32_t>(Geometries.size());
				info.pGeometries = Geometries.data();
				return info;
			}

			VkAccelerationStructureBuildSizesInfoKHR GetSizes(VkDevice device, bool dynamic) const
			{
				const VkAccelerationStructureBuildGeometryInfoKHR info = GetInfo(dynamic);
				VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
				VULKAN_HPP_DEFAULT_DISPATCHER.vkGetAccelerationStructureBuildSizesKHR(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info,
					TriangleCounts.data(), &sizes);
				return sizes;
			}
		};

		// The builds of one command as Vulkan takes them, side by side in the scratch memory.
		struct BuildBatch
		{
			std::vector<BuildInput> Inputs; // What the infos and ranges point into
			std::vector<VkAccelerationStructureBuildGeometryInfoKHR> Infos;
			std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> Ranges;
			std::vector<VkAccelerationStructureKHR> Structures;
			uint64_t ScratchBytes = 0;

			BuildBatch(std::span<const AccelerationStructureBackend::Build> builds, bool dynamic, uint64_t scratchAlignment)
			{
				Inputs.reserve(builds.size());
				Infos.reserve(builds.size());
				Ranges.reserve(builds.size());
				Structures.reserve(builds.size());
				for (const AccelerationStructureBackend::Build& build : builds)
				{
					const BuildInput& input = Inputs.emplace_back(build.Geometries);
					VkAccelerationStructureBuildGeometryInfoKHR& info = Infos.emplace_back(input.GetInfo(dynamic));
					info.dstAccelerationStructure = static_cast<VulkanStructure*>(build.Destination)->Get();
					if (build.Refit)
					{
						info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
						info.srcAccelerationStructure = info.dstAccelerationStructure;
					}
					info.scratchData.deviceAddress = ScratchBytes; // From the scratch memory's start, which Record adds
					ScratchBytes += AlignUp(build.ScratchBytes, scratchAlignment);
					Ranges.push_back(input.Ranges.data());
					Structures.push_back(info.dstAccelerationStructure);
				}
			}

			void Record(VkCommandBuffer commands, uint64_t scratchAddress)
			{
				for (VkAccelerationStructureBuildGeometryInfoKHR& info : Infos)
					info.scratchData.deviceAddress += scratchAddress;
				VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdBuildAccelerationStructuresKHR(commands, static_cast<uint32_t>(Infos.size()), Infos.data(), Ranges.data());
			}
		};

		class VulkanAccelerationStructureBackend final : public AccelerationStructureBackend
		{
		public:
			VulkanAccelerationStructureBackend(nvrhi::IDevice* nvrhiDevice, VkPhysicalDevice physicalDevice, VkDevice device)
				: m_NvrhiDevice(nvrhiDevice), m_Device(device)
			{
				VkPhysicalDeviceAccelerationStructurePropertiesKHR structures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR };
				VkPhysicalDeviceProperties2 properties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
				properties.pNext = &structures;
				VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties2(physicalDevice, &properties);
				m_ScratchAlignment = std::max<uint64_t>(structures.minAccelerationStructureScratchOffsetAlignment, 1);
				m_MaxGeometries = structures.maxGeometryCount;
				m_MaxTriangles = structures.maxPrimitiveCount;
			}

			~VulkanAccelerationStructureBackend() override
			{
				// Submissions may still write their queries. The renderer's shutdown has waited already; tests may not have.
				if (!m_Submissions.empty())
					m_NvrhiDevice->waitForIdle();
				for (const Submission& submission : m_Submissions)
					DestroyQueries(submission.Sizes);
				for (const Queries& queries : m_IdleQueries)
					DestroyQueries(queries);
			}

			BuildSizes GetBuildSizes(std::span<const AccelerationGeometry> geometries, bool dynamic) override
			{
				uint64_t triangles = 0;
				for (const AccelerationGeometry& geometry : geometries)
				{
					if (!geometry.Positions || !geometry.Indices)
						return {};
					triangles += geometry.IndexCount / 3;
				}
				if (geometries.empty() || geometries.size() > m_MaxGeometries || triangles > m_MaxTriangles)
					return {};
				const VkAccelerationStructureBuildSizesInfoKHR sizes = BuildInput(geometries).GetSizes(m_Device, dynamic);
				return { sizes.accelerationStructureSize, sizes.buildScratchSize, sizes.updateScratchSize };
			}

			Scope<Storage> CreateStorage(uint64_t bytes) override
			{
				nvrhi::BufferDesc desc;
				desc.byteSize = bytes;
				desc.isAccelStructStorage = true;
				desc.debugName = "AccelerationStructures";
				nvrhi::BufferHandle buffer = m_NvrhiDevice->createBuffer(desc);
				if (!buffer)
					return nullptr;
				return CreateScope<VulkanStorage>(std::move(buffer));
			}

			Scope<Structure> CreateStructure(Storage& storage, uint64_t offset, uint64_t bytes) override
			{
				VkAccelerationStructureCreateInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
				info.buffer = static_cast<VulkanStorage&>(storage).GetBuffer();
				info.offset = offset;
				info.size = bytes;
				info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
				VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
				const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateAccelerationStructureKHR(m_Device, &info, nullptr, &structure);
				if (result != VK_SUCCESS)
				{
					ST_CORE_ERROR("vkCreateAccelerationStructureKHR failed: {}", nvrhi::vulkan::resultToString(result));
					return nullptr;
				}
				return CreateScope<VulkanStructure>(m_Device, structure);
			}

			uint64_t Submit(std::span<const Build> builds, std::span<const Compaction> compactions) override
			{
				if (builds.empty() && compactions.empty())
					return 0;
				BuildBatch batch(builds, false, m_ScratchAlignment);
				const std::vector<VkAccelerationStructureKHR>& structures = batch.Structures;
				if (!builds.empty() && !EnsureScratch(batch.ScratchBytes))
					return 0;
				if (!m_CommandList)
					m_CommandList = m_NvrhiDevice->createCommandList(nvrhi::CommandListParameters().setEnableImmediateExecution(false));
				if (!m_CommandList)
					return 0;
				Queries queries;
				if (!builds.empty() && !TakeQueries(static_cast<uint32_t>(builds.size()), queries))
					return 0;

				const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
				m_CommandList->open();
				{
					GPUPassTimer timer(m_CommandList.Get(), RendererGPUStages::Get().RayStructures);
					PrepareGeometry(m_CommandList, builds);
					const VkCommandBuffer commands = m_CommandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer);
					// After everything submitted before: the geometry's uploads, earlier builds in the same scratch memory, and frames
					// that trace what is placed where structures were.
					RecordBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
						VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
					for (const Compaction& compaction : compactions)
					{
						VkCopyAccelerationStructureInfoKHR copy = { VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR };
						copy.src = static_cast<VulkanStructure*>(compaction.Source)->Get();
						copy.dst = static_cast<VulkanStructure*>(compaction.Destination)->Get();
						copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
						dispatch.vkCmdCopyAccelerationStructureKHR(commands, &copy);
					}
					if (!builds.empty())
					{
						batch.Record(commands, GetScratchAddress());
						RecordBarrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
							VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
						dispatch.vkCmdResetQueryPool(commands, queries.Pool, 0, static_cast<uint32_t>(structures.size()));
						dispatch.vkCmdWriteAccelerationStructuresPropertiesKHR(commands, static_cast<uint32_t>(structures.size()), structures.data(),
							VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, queries.Pool, 0);
					}
					// Before the top-level structures' builds and the rays of what is submitted after.
					RecordBarrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
						VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
				}
				m_CommandList->close();
				m_NvrhiDevice->executeCommandList(m_CommandList);

				const uint64_t number = m_NextSubmission++;
				if (!builds.empty())
				{
					m_NvrhiDevice->setEventQuery(queries.Done, nvrhi::CommandQueue::Graphics);
					m_Submissions.push_back({ number, static_cast<uint32_t>(builds.size()), std::move(queries) });
				}
				return number;
			}

			bool Record(nvrhi::ICommandList* commandList, std::span<const Build> builds) override
			{
				if (builds.empty())
					return true;
				BuildBatch batch(builds, true, m_ScratchAlignment);
				if (!EnsureScratch(batch.ScratchBytes))
					return false;
				PrepareGeometry(commandList, builds);
				const VkCommandBuffer commands = commandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer);
				// The builds of earlier submissions used the same scratch memory, and their frames may still trace what is refitted
				// where it stands.
				RecordBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
					VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
				batch.Record(commands, GetScratchAddress());
				RecordBarrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
					VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
				return true;
			}

			bool ReadCompactedSizes(uint64_t submission, std::vector<uint64_t>& outBytes) override
			{
				outBytes.clear();
				const auto found = std::find_if(m_Submissions.begin(), m_Submissions.end(), [submission](const Submission& entry) { return entry.Number == submission; });
				// Read already, or without builds: nothing to wait for.
				if (found == m_Submissions.end())
					return true;
				if (!m_NvrhiDevice->pollEventQuery(found->Sizes.Done))
					return false;
				outBytes.resize(found->Count);
				const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetQueryPoolResults(m_Device, found->Sizes.Pool, 0, found->Count,
					found->Count * sizeof(uint64_t), outBytes.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
				// Drivers may make results readable a little after the work completed.
				if (result == VK_NOT_READY)
				{
					outBytes.clear();
					return false;
				}
				if (result != VK_SUCCESS)
				{
					ST_CORE_ERROR("Reading the sizes of acceleration structures failed: {}", nvrhi::vulkan::resultToString(result));
					outBytes.clear();
				}
				m_NvrhiDevice->resetEventQuery(found->Sizes.Done);
				m_IdleQueries.push_back(std::move(found->Sizes));
				m_Submissions.erase(found);
				return true;
			}

			uint64_t GetScratchBytes() const override { return m_Scratch ? m_Scratch->getDesc().byteSize : 0; }

			void ReleaseScratch() override
			{
				if (m_Scratch)
					Renderer::ReleaseDeferred({ nvrhi::ResourceHandle(m_Scratch.Get()) });
				m_Scratch = nullptr;
			}
		private:
			// Where a submission's compacted sizes are written, and when they are.
			struct Queries
			{
				VkQueryPool Pool = VK_NULL_HANDLE;
				uint32_t Capacity = 0;
				nvrhi::EventQueryHandle Done;
			};

			struct Submission
			{
				uint64_t Number = 0;
				uint32_t Count = 0;
				Queries Sizes;
			};

			static void RecordBarrier(VkCommandBuffer commands, VkPipelineStageFlags fromStages, VkAccessFlags from, VkPipelineStageFlags toStages, VkAccessFlags to)
			{
				VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
				barrier.srcAccessMask = from;
				barrier.dstAccessMask = to;
				VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdPipelineBarrier(commands, fromStages, toStages, 0, 1, &barrier, 0, nullptr, 0, nullptr);
			}

			// Every write to the geometry the command list knows of ends before builds read it.
			static void PrepareGeometry(nvrhi::ICommandList* commandList, std::span<const Build> builds)
			{
				for (const Build& build : builds)
				{
					for (const AccelerationGeometry& geometry : build.Geometries)
					{
						commandList->setBufferState(geometry.Positions, nvrhi::ResourceStates::AccelStructBuildInput);
						commandList->setBufferState(geometry.Indices, nvrhi::ResourceStates::AccelStructBuildInput);
					}
				}
				commandList->commitBarriers();
			}

			uint64_t GetScratchAddress() const { return AlignUp(m_Scratch->getGpuVirtualAddress(), m_ScratchAlignment); }

			bool EnsureScratch(uint64_t bytes)
			{
				// The first build's scratch starts at the alignment's next multiple.
				bytes += m_ScratchAlignment;
				if (m_Scratch && m_Scratch->getDesc().byteSize >= bytes)
					return true;
				ReleaseScratch();
				nvrhi::BufferDesc desc;
				desc.byteSize = std::max(bytes, c_MinScratchBytes);
				desc.canHaveUAVs = true;
				desc.debugName = "AccelerationStructures.Scratch";
				m_Scratch = m_NvrhiDevice->createBuffer(desc);
				return m_Scratch != nullptr;
			}

			// Queries for `count` structures: some a completed submission left, or new ones.
			bool TakeQueries(uint32_t count, Queries& outQueries)
			{
				const auto idle = std::find_if(m_IdleQueries.begin(), m_IdleQueries.end(), [count](const Queries& queries) { return queries.Capacity >= count; });
				if (idle != m_IdleQueries.end())
				{
					outQueries = std::move(*idle);
					m_IdleQueries.erase(idle);
					return true;
				}
				outQueries.Capacity = std::max(count, AccelerationStructures::c_MaxBuildsPerFrame);
				outQueries.Done = m_NvrhiDevice->createEventQuery();
				if (!outQueries.Done)
					return false;
				VkQueryPoolCreateInfo info = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
				info.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
				info.queryCount = outQueries.Capacity;
				const VkResult result = VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateQueryPool(m_Device, &info, nullptr, &outQueries.Pool);
				if (result != VK_SUCCESS)
				{
					ST_CORE_ERROR("vkCreateQueryPool failed: {}", nvrhi::vulkan::resultToString(result));
					return false;
				}
				return true;
			}

			void DestroyQueries(const Queries& queries)
			{
				VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyQueryPool(m_Device, queries.Pool, nullptr);
			}
		private:
			// What a few small meshes need: scratch memory that would grow with every mesh that loads starts at this.
			static constexpr uint64_t c_MinScratchBytes = 1ull << 20;

			nvrhi::IDevice* m_NvrhiDevice = nullptr;
			VkDevice m_Device = VK_NULL_HANDLE;
			uint64_t m_ScratchAlignment = 256;
			uint64_t m_MaxGeometries = 0;
			uint64_t m_MaxTriangles = 0;
			nvrhi::CommandListHandle m_CommandList;
			nvrhi::BufferHandle m_Scratch;
			std::deque<Submission> m_Submissions; // Whose sizes are not read yet, oldest first
			std::vector<Queries> m_IdleQueries;
			uint64_t m_NextSubmission = 1;
		};

	}

	bool HasAccelerationStructureEntryPoints()
	{
		const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
		return dispatch.vkCreateAccelerationStructureKHR && dispatch.vkDestroyAccelerationStructureKHR && dispatch.vkGetAccelerationStructureBuildSizesKHR
			&& dispatch.vkGetAccelerationStructureDeviceAddressKHR && dispatch.vkCmdBuildAccelerationStructuresKHR && dispatch.vkCmdCopyAccelerationStructureKHR
			&& dispatch.vkCmdWriteAccelerationStructuresPropertiesKHR;
	}

	Scope<AccelerationStructureBackend> CreateVulkanAccelerationStructureBackend(nvrhi::IDevice* nvrhiDevice, VkPhysicalDevice physicalDevice, VkDevice device)
	{
		return CreateScope<VulkanAccelerationStructureBackend>(nvrhiDevice, physicalDevice, device);
	}

}
