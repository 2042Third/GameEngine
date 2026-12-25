#pragma once

#include "Strata/Renderer/AccelerationStructures.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

// A stand-in for the graphics device's side of the acceleration structures: what they do is tested without ray tracing.
namespace Strata::Tests
{

	// What a test's stand-in for the graphics device was asked for, and what it answers. Structures take 100 bytes a triangle as
	// built and 30 compacted, and building them 10.
	struct FakeDevice
	{
		struct Submission
		{
			std::vector<uint64_t> Triangles;                            // Of each build
			std::vector<std::pair<uint64_t, uint64_t>> Compactions;     // Addresses, from and to
			std::vector<uint64_t> CompactedBytes;
			bool Done = false; // The GPU has run it
			bool Read = false;
		};
		// Of what was recorded into a caller's command list: triangles, addresses, and whether it only follows the vertices.
		struct Recorded
		{
			uint64_t Triangles = 0;
			uint64_t Address = 0;
			bool Refit = false;
		};
		struct Placed
		{
			uint32_t Storage = 0;
			uint64_t Offset = 0;
			uint64_t Bytes = 0;
		};

		static constexpr uint64_t c_BuildBytesPerTriangle = 100;
		static constexpr uint64_t c_ScratchBytesPerTriangle = 10;
		static constexpr uint64_t c_DynamicBytesPerTriangle = 120; // Structures that can be refitted
		static constexpr uint64_t c_RefitScratchBytesPerTriangle = 4;
		uint64_t CompactedBytesPerTriangle = 30;
		std::vector<Submission> Submissions;
		std::deque<AccelerationStructureBackend::BuildTime> BuildTimes; // What ReadBuildTime gives next
		std::vector<std::vector<Recorded>> Records; // One per command
		std::map<uint64_t, Placed> Structures; // Alive, by address
		std::map<uint32_t, uint64_t> Storages; // Alive, their bytes by number
		uint32_t NextStorage = 1;
		uint64_t NextAddress = 0x1000;
		uint64_t ScratchBytes = 0;
		uint64_t MemoryLimit = ~0ull; // Bytes of storages the device can have
		uint32_t RefusedStorages = 0; // How often there was no memory for one
		uint64_t ScratchLimit = ~0ull; // Bytes the builds of a submission may work in
		uint32_t RefusedSubmissions = 0;
		bool Builds = true;        // Whether the device can build what it is asked about
		bool Submits = true;
		bool SizesReadable = true; // Whether reading the compacted sizes works
		bool OutlivedStorage = false; // A structure was still there when its storage went

		uint64_t GetStorageBytes() const
		{
			uint64_t bytes = 0;
			for (const std::pair<const uint32_t, uint64_t>& storage : Storages)
				bytes += storage.second;
			return bytes;
		}

		// No two structures share a byte, each starts aligned and lies within its storage.
		bool IsPlacementValid() const
		{
			for (auto first = Structures.begin(); first != Structures.end(); ++first)
			{
				const Placed& a = first->second;
				const auto storage = Storages.find(a.Storage);
				if (storage == Storages.end() || a.Offset % AccelerationStructureBackend::c_StructureAlignment != 0 || a.Offset + a.Bytes > storage->second)
					return false;
				for (auto second = std::next(first); second != Structures.end(); ++second)
				{
					const Placed& b = second->second;
					if (a.Storage == b.Storage && a.Offset < b.Offset + b.Bytes && b.Offset < a.Offset + a.Bytes)
						return false;
				}
			}
			return true;
		}
	};

	class FakeBackend final : public AccelerationStructureBackend
	{
	public:
		explicit FakeBackend(Ref<FakeDevice> device)
			: m_Device(std::move(device))
		{
		}

		BuildSizes GetBuildSizes(std::span<const AccelerationGeometry> geometries, bool dynamic) override
		{
			if (!m_Device->Builds)
				return {};
			const uint64_t triangles = CountTriangles(geometries);
			return { triangles * (dynamic ? FakeDevice::c_DynamicBytesPerTriangle : FakeDevice::c_BuildBytesPerTriangle),
				triangles * FakeDevice::c_ScratchBytesPerTriangle, dynamic ? triangles * FakeDevice::c_RefitScratchBytesPerTriangle : 0 };
		}

		Scope<Storage> CreateStorage(uint64_t bytes) override
		{
			if (m_Device->GetStorageBytes() + bytes > m_Device->MemoryLimit)
			{
				m_Device->RefusedStorages++;
				return nullptr;
			}
			const uint32_t number = m_Device->NextStorage++;
			m_Device->Storages[number] = bytes;
			return CreateScope<FakeStorage>(m_Device, number);
		}

		Scope<Structure> CreateStructure(Storage& storage, uint64_t offset, uint64_t bytes) override
		{
			const uint64_t address = m_Device->NextAddress;
			m_Device->NextAddress += 0x1000;
			m_Device->Structures[address] = { static_cast<FakeStorage&>(storage).Number, offset, bytes };
			return CreateScope<FakeStructure>(m_Device, address);
		}

		uint64_t Submit(std::span<const Build> builds, std::span<const Compaction> compactions) override
		{
			uint64_t scratchBytes = 0;
			for (const Build& build : builds)
			{
				CHECK(build.ScratchBytes == CountTriangles(build.Geometries) * FakeDevice::c_ScratchBytesPerTriangle);
				scratchBytes += build.ScratchBytes;
			}
			if (!m_Device->Submits || scratchBytes > m_Device->ScratchLimit)
			{
				m_Device->RefusedSubmissions++;
				return 0;
			}
			FakeDevice::Submission& submission = m_Device->Submissions.emplace_back();
			for (const Build& build : builds)
			{
				const uint64_t triangles = CountTriangles(build.Geometries);
				// Into a place of its own that holds it.
				const auto destination = m_Device->Structures.find(build.Destination->GetAddress());
				REQUIRE(destination != m_Device->Structures.end());
				CHECK(destination->second.Bytes == triangles * FakeDevice::c_BuildBytesPerTriangle);
				CHECK(m_Built.insert(destination->first).second);
				submission.Triangles.push_back(triangles);
				submission.CompactedBytes.push_back(triangles * m_Device->CompactedBytesPerTriangle);
			}
			for (const Compaction& compaction : compactions)
				submission.Compactions.emplace_back(compaction.Source->GetAddress(), compaction.Destination->GetAddress());
			m_Device->ScratchBytes = std::max(m_Device->ScratchBytes, scratchBytes);
			return m_Device->Submissions.size();
		}

		bool Record(nvrhi::ICommandList*, std::span<const Build> builds) override
		{
			uint64_t scratchBytes = 0;
			for (const Build& build : builds)
			{
				CHECK(build.ScratchBytes == CountTriangles(build.Geometries) * (build.Refit ? FakeDevice::c_RefitScratchBytesPerTriangle : FakeDevice::c_ScratchBytesPerTriangle));
				scratchBytes += build.ScratchBytes;
			}
			if (scratchBytes > m_Device->ScratchLimit)
			{
				m_Device->RefusedSubmissions++;
				return false;
			}
			std::vector<FakeDevice::Recorded>& record = m_Device->Records.emplace_back();
			std::set<uint64_t> destinations;
			for (const Build& build : builds)
			{
				const uint64_t triangles = CountTriangles(build.Geometries);
				const uint64_t address = build.Destination->GetAddress();
				const auto destination = m_Device->Structures.find(address);
				REQUIRE(destination != m_Device->Structures.end());
				CHECK(destination->second.Bytes >= triangles * FakeDevice::c_DynamicBytesPerTriangle);
				CHECK(destinations.insert(address).second); // They run side by side
				// A refit is of what was built there.
				if (build.Refit)
					CHECK(m_Dynamic[address] == triangles);
				m_Dynamic[address] = triangles;
				record.push_back({ triangles, address, build.Refit });
			}
			m_Device->ScratchBytes = std::max(m_Device->ScratchBytes, scratchBytes);
			return true;
		}

		bool ReadCompactedSizes(uint64_t number, std::vector<uint64_t>& outBytes) override
		{
			FakeDevice::Submission& submission = m_Device->Submissions[number - 1];
			CHECK_FALSE(submission.Read);
			if (!submission.Done)
				return false;
			submission.Read = true;
			outBytes = m_Device->SizesReadable ? submission.CompactedBytes : std::vector<uint64_t>();
			return true;
		}

		std::optional<BuildTime> ReadBuildTime() override
		{
			if (m_Device->BuildTimes.empty())
				return std::nullopt;
			const BuildTime time = m_Device->BuildTimes.front();
			m_Device->BuildTimes.pop_front();
			return time;
		}

		uint64_t GetScratchBytes() const override { return m_Device->ScratchBytes; }
		void ReleaseScratch() override { m_Device->ScratchBytes = 0; }
	private:
		class FakeStorage final : public Storage
		{
		public:
			FakeStorage(Ref<FakeDevice> device, uint32_t number)
				: Number(number), m_Device(std::move(device))
			{
			}

			~FakeStorage() override
			{
				for (const std::pair<const uint64_t, FakeDevice::Placed>& structure : m_Device->Structures)
					m_Device->OutlivedStorage = m_Device->OutlivedStorage || structure.second.Storage == Number;
				m_Device->Storages.erase(Number);
			}

			const uint32_t Number;
		private:
			Ref<FakeDevice> m_Device;
		};

		class FakeStructure final : public Structure
		{
		public:
			FakeStructure(Ref<FakeDevice> device, uint64_t address)
				: m_Device(std::move(device)), m_Address(address)
			{
			}

			~FakeStructure() override { m_Device->Structures.erase(m_Address); }
			uint64_t GetAddress() const override { return m_Address; }
		private:
			Ref<FakeDevice> m_Device;
			uint64_t m_Address = 0;
		};

		static uint64_t CountTriangles(std::span<const AccelerationGeometry> geometries)
		{
			uint64_t triangles = 0;
			for (const AccelerationGeometry& geometry : geometries)
				triangles += geometry.IndexCount / 3;
			return triangles;
		}
	private:
		Ref<FakeDevice> m_Device;
		std::set<uint64_t> m_Built; // Addresses builds were written to
		std::map<uint64_t, uint64_t> m_Dynamic; // The triangles built at an address, of dynamic structures
	};

}
