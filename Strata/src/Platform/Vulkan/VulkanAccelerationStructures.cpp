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

		// Appends the geometries of a build as Vulkan takes them.
		void AppendGeometries(std::span<const AccelerationGeometry> geometries, std::vector<VkAccelerationStructureGeometryKHR>& outGeometries,
			std::vector<VkAccelerationStructureBuildRangeInfoKHR>& outRanges)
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
				outGeometries.push_back(geometry);
				outRanges.push_back({ source.IndexCount / 3, 0, 0, 0 });
			}
		}

		// Of a structure that is compacted once, or of a dynamic one, which is refitted instead.
		VkAccelerationStructureBuildGeometryInfoKHR DescribeBuild(const VkAccelerationStructureGeometryKHR* geometries, size_t count, bool dynamic)
		{
			VkAccelerationStructureBuildGeometryInfoKHR info = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
			info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
			// A dynamic one is worked on every frame. Built fast, 64 characters of 10,000 triangles were refitted and rebuilt in
			// 0.054 ms a frame on an RTX 5090 instead of 0.16 to 0.30 ms, while 921,600 rays took the same to within 1%, on one of
			// them that filled the view (0.21 ms) and scattered over all (0.175 ms). They take 38.4 MiB instead of 36.9.
			info.flags = dynamic ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR
				: VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
			info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
			info.geometryCount = static_cast<uint32_t>(count);
			info.pGeometries = geometries;
			return info;
		}

		// The builds of one command as Vulkan takes them, side by side in the scratch memory. Used again for the next command: one is
		// recorded every frame while characters move.
		class BuildBatch
		{
		public:
			void Set(std::span<const AccelerationStructureBackend::Build> builds, bool dynamic, uint64_t scratchAlignment)
			{
				m_Geometries.clear();
				m_Ranges.clear();
				m_Infos.clear();
				m_RangePointers.clear();
				m_Structures.clear();
				m_ScratchBytes = 0;
				for (const AccelerationStructureBackend::Build& build : builds)
					AppendGeometries(build.Geometries, m_Geometries, m_Ranges);
				size_t first = 0;
				for (const AccelerationStructureBackend::Build& build : builds)
				{
					VkAccelerationStructureBuildGeometryInfoKHR& info = m_Infos.emplace_back(DescribeBuild(m_Geometries.data() + first, build.Geometries.size(), dynamic));
					info.dstAccelerationStructure = static_cast<VulkanStructure*>(build.Destination)->Get();
					if (build.Refit)
					{
						info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
						info.srcAccelerationStructure = info.dstAccelerationStructure;
					}
					info.scratchData.deviceAddress = m_ScratchBytes; // From the scratch memory's start, which Record adds
					m_ScratchBytes += AlignUp(build.ScratchBytes, scratchAlignment);
					m_RangePointers.push_back(m_Ranges.data() + first);
					m_Structures.push_back(info.dstAccelerationStructure);
					first += build.Geometries.size();
				}
			}

			void Record(VkCommandBuffer commands, uint64_t scratchAddress)
			{
				for (VkAccelerationStructureBuildGeometryInfoKHR& info : m_Infos)
					info.scratchData.deviceAddress += scratchAddress;
				VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdBuildAccelerationStructuresKHR(commands, static_cast<uint32_t>(m_Infos.size()), m_Infos.data(), m_RangePointers.data());
			}

			uint64_t GetScratchBytes() const { return m_ScratchBytes; }
			const std::vector<VkAccelerationStructureKHR>& GetStructures() const { return m_Structures; }
		private:
			std::vector<VkAccelerationStructureGeometryKHR> m_Geometries; // What the infos and the pointers point into
			std::vector<VkAccelerationStructureBuildRangeInfoKHR> m_Ranges;
			std::vector<VkAccelerationStructureBuildGeometryInfoKHR> m_Infos;
			std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> m_RangePointers;
			std::vector<VkAccelerationStructureKHR> m_Structures;
			uint64_t m_ScratchBytes = 0;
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
				std::vector<VkAccelerationStructureGeometryKHR> inputs;
				std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
				AppendGeometries(geometries, inputs, ranges);
				std::vector<uint32_t> counts;
				for (const VkAccelerationStructureBuildRangeInfoKHR& range : ranges)
					counts.push_back(range.primitiveCount);
				const VkAccelerationStructureBuildGeometryInfoKHR info = DescribeBuild(inputs.data(), inputs.size(), dynamic);
				VkAccelerationStructureBuildSizesInfoKHR sizes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
				VULKAN_HPP_DEFAULT_DISPATCHER.vkGetAccelerationStructureBuildSizesKHR(m_Device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, counts.data(), &sizes);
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
				m_Batch.Set(builds, false, m_ScratchAlignment);
				const std::vector<VkAccelerationStructureKHR>& structures = m_Batch.GetStructures();
				if (!builds.empty() && !EnsureScratch(m_Batch.GetScratchBytes()))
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
						m_Batch.Record(commands, GetScratchAddress());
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

			bool Record(nvrhi::ICommandList* commandList, std::span<const Build> builds) override
			{
				if (builds.empty())
					return true;
				m_Batch.Set(builds, true, m_ScratchAlignment);
				if (!EnsureScratch(m_Batch.GetScratchBytes()))
					return false;
				PrepareGeometry(commandList, builds);
				const VkCommandBuffer commands = commandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer);
				// The builds of earlier submissions used the same scratch memory, and their frames may still trace what is refitted
				// where it stands.
				RecordBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
					VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
				m_Batch.Record(commands, GetScratchAddress());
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
				nvrhi::BufferDesc desc;
				desc.byteSize = std::max(bytes, c_MinScratchBytes);
				desc.canHaveUAVs = true;
				desc.debugName = "AccelerationStructures.Scratch";
				nvrhi::BufferHandle grown = m_NvrhiDevice->createBuffer(desc);
				if (!grown)
					return false; // What there is goes on working
				ReleaseScratch();
				m_Scratch = grown;
				return true;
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
			nvrhi::IDevice* m_NvrhiDevice = nullptr;
			VkDevice m_Device = VK_NULL_HANDLE;
			uint64_t m_ScratchAlignment = 256;
			uint64_t m_MaxGeometries = 0;
			uint64_t m_MaxTriangles = 0;
			nvrhi::CommandListHandle m_CommandList;
			nvrhi::BufferHandle m_Scratch;
			BuildBatch m_Batch;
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
