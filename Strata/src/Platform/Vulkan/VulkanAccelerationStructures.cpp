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

			VkAccelerationStructureBuildGeometryInfoKHR GetInfo() const
			{
				VkAccelerationStructureBuildGeometryInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
				info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
				info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
				info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
				info.geometryCount = static_cast<uint32_t>(Geometries.size());
				info.pGeometries = Geometries.data();
				return info;
			}

			VkAccelerationStructureBuildSizesInfoKHR GetSizes(VkDevice device) const
			{
				const VkAccelerationStructureBuildGeometryInfoKHR info = GetInfo();
				VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
				VULKAN_HPP_DEFAULT_DISPATCHER.vkGetAccelerationStructureBuildSizesKHR(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info,
					TriangleCounts.data(), &sizes);
				return sizes;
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

			BuildSizes GetBuildSizes(std::span<const AccelerationGeometry> geometries) override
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
				const VkAccelerationStructureBuildSizesInfoKHR sizes = BuildInput(geometries).GetSizes(m_Device);
				return { sizes.accelerationStructureSize, sizes.buildScratchSize };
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
				std::vector<BuildInput> inputs;
				inputs.reserve(builds.size());
				std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
				std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges;
				std::vector<VkAccelerationStructureKHR> structures;
				uint64_t scratchBytes = 0;
				for (const Build& build : builds)
				{
					const BuildInput& input = inputs.emplace_back(build.Geometries);
					VkAccelerationStructureBuildGeometryInfoKHR& info = infos.emplace_back(input.GetInfo());
					info.dstAccelerationStructure = static_cast<VulkanStructure*>(build.Destination)->Get();
					info.scratchData.deviceAddress = scratchBytes; // From the scratch memory's start, which is added below
					scratchBytes += AlignUp(build.ScratchBytes, m_ScratchAlignment);
					ranges.push_back(input.Ranges.data());
					structures.push_back(info.dstAccelerationStructure);
				}
				if (!builds.empty() && !EnsureScratch(scratchBytes))
					return 0;
				if (!m_CommandList)
					m_CommandList = m_NvrhiDevice->createCommandList(nvrhi::CommandListParameters().setEnableImmediateExecution(false));
				if (!m_CommandList)
					return 0;
				Queries queries;
				if (!builds.empty() && !TakeQueries(static_cast<uint32_t>(builds.size()), queries))
					return 0;

				const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
				GPUTimerRecord timed;
				m_CommandList->open();
				{
					GPUPassTimer timer(m_CommandList.Get(), RendererGPUStages::Get().RayStructures, &timed);
					for (const Build& build : builds)
					{
						for (const AccelerationGeometry& geometry : build.Geometries)
						{
							m_CommandList->setBufferState(geometry.Positions, nvrhi::ResourceStates::AccelStructBuildInput);
							m_CommandList->setBufferState(geometry.Indices, nvrhi::ResourceStates::AccelStructBuildInput);
						}
					}
					m_CommandList->commitBarriers();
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
						const uint64_t scratch = AlignUp(m_Scratch->getGpuVirtualAddress(), m_ScratchAlignment);
						for (VkAccelerationStructureBuildGeometryInfoKHR& info : infos)
							info.scratchData.deviceAddress += scratch;
						dispatch.vkCmdBuildAccelerationStructuresKHR(commands, static_cast<uint32_t>(infos.size()), infos.data(), ranges.data());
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
					if (!timed.Intervals.empty())
					{
						// One whose timestamps were lost never comes.
						if (m_TimedSubmissions.size() == c_MaxTimedSubmissions)
							m_TimedSubmissions.pop_front();
						m_TimedSubmissions.emplace_back(number, std::move(timed));
					}
				}
				return number;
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

			std::optional<BuildTime> ReadBuildTime() override
			{
				// The oldest whose time is known: one lost in between holds up none after it.
				for (auto timed = m_TimedSubmissions.begin(); timed != m_TimedSubmissions.end(); ++timed)
				{
					if (!Renderer::GetGPUProfiler().ReadRecord(timed->second, m_StageTimes))
						continue;
					BuildTime time;
					time.Submission = timed->first;
					for (const GPUStageTime& stage : m_StageTimes)
						time.Milliseconds += stage.Milliseconds;
					m_TimedSubmissions.erase(m_TimedSubmissions.begin(), timed + 1);
					return time;
				}
				return std::nullopt;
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
			std::deque<std::pair<uint64_t, GPUTimerRecord>> m_TimedSubmissions; // Whose time is not read yet, oldest first
			std::vector<GPUStageTime> m_StageTimes; // Scratch of ReadBuildTime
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
