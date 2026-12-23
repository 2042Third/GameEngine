#include "stpch.h"
#include "Strata/Renderer/AccelerationStructures.h"

#include "Strata/Core/Profiling.h"
#include "Strata/Renderer/Renderer.h"

#include <algorithm>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr uint64_t c_Unit = AccelerationStructureBackend::c_StructureAlignment;

		uint64_t ToUnits(uint64_t bytes)
		{
			return (bytes + c_Unit - 1) / c_Unit;
		}

		uint32_t GetSlot(AccelerationStructureHandle handle)
		{
			return static_cast<uint32_t>(handle & 0xFFFFFFFFu);
		}

		uint32_t GetGeneration(AccelerationStructureHandle handle)
		{
			return static_cast<uint32_t>(handle >> 32);
		}

	}

	// A structure and its place, which it gives back when the last reference goes: the deferred release queue's, once the GPU
	// is done with it.
	class AccelerationStructures::PlacedStructure final : public nvrhi::RefCounter<nvrhi::IResource>
	{
	public:
		PlacedStructure(Ref<Block> block, uint32_t offset, uint64_t bytes, Scope<AccelerationStructureBackend::Structure> structure)
			: m_Block(std::move(block)), m_Offset(offset), m_Bytes(bytes), m_Structure(std::move(structure))
		{
		}

		~PlacedStructure() override
		{
			m_Structure.reset();
			m_Block->Allocator.Free(m_Offset);
		}

		AccelerationStructureBackend::Structure* Get() const { return m_Structure.get(); }
		uint64_t GetAddress() const { return m_Structure->GetAddress(); }
		uint64_t GetBytes() const { return m_Bytes; }
	private:
		Ref<Block> m_Block;
		uint32_t m_Offset = 0; // In units
		uint64_t m_Bytes = 0;
		Scope<AccelerationStructureBackend::Structure> m_Structure;
	};

	AccelerationStructures::AccelerationStructures(Scope<AccelerationStructureBackend> backend, ReleaseFunction release)
		: m_Backend(std::move(backend)), m_Release(std::move(release))
	{
		if (!m_Release)
			m_Release = [](std::vector<nvrhi::ResourceHandle> resources) { Renderer::ReleaseDeferred(std::move(resources)); };
	}

	AccelerationStructures::~AccelerationStructures() = default;

	AccelerationStructures::Entry* AccelerationStructures::Find(AccelerationStructureHandle handle)
	{
		return const_cast<Entry*>(std::as_const(*this).Find(handle));
	}

	const AccelerationStructures::Entry* AccelerationStructures::Find(AccelerationStructureHandle handle) const
	{
		const uint32_t slot = GetSlot(handle);
		if (slot == 0 || slot > m_Entries.size())
			return nullptr;
		const Entry& entry = m_Entries[slot - 1];
		return entry.State != AccelerationStructureState::Invalid && entry.Generation == GetGeneration(handle) ? &entry : nullptr;
	}

	AccelerationStructureHandle AccelerationStructures::Request(std::string name, GeometrySource source)
	{
		if (!source)
			return c_InvalidAccelerationStructure;
		uint32_t slot = 0;
		if (!m_FreeEntries.empty())
		{
			slot = m_FreeEntries.back();
			m_FreeEntries.pop_back();
		}
		else
		{
			m_Entries.emplace_back();
			slot = static_cast<uint32_t>(m_Entries.size());
		}
		Entry& entry = m_Entries[slot - 1];
		entry.Name = std::move(name);
		entry.Source = std::move(source);
		entry.State = AccelerationStructureState::Waiting;
		entry.Triangles = 0;
		m_StatsChanged = true;
		const AccelerationStructureHandle handle = (static_cast<uint64_t>(entry.Generation) << 32) | slot;
		m_Queue.push_back(handle);
		return handle;
	}

	void AccelerationStructures::Remove(AccelerationStructureHandle handle)
	{
		Entry* entry = Find(handle);
		if (!entry)
			return;
		if (entry->Structure)
		{
			Release(std::move(entry->Structure));
			m_Version++;
		}
		m_StatsChanged = true;
		const uint32_t generation = entry->Generation + 1;
		*entry = Entry();
		entry->Generation = std::max(generation, 1u);
		m_FreeEntries.push_back(GetSlot(handle));
	}

	AccelerationStructureState AccelerationStructures::GetState(AccelerationStructureHandle handle) const
	{
		const Entry* entry = Find(handle);
		return entry ? entry->State : AccelerationStructureState::Invalid;
	}

	uint64_t AccelerationStructures::GetAddress(AccelerationStructureHandle handle) const
	{
		const Entry* entry = Find(handle);
		return entry && entry->Structure ? entry->Structure->GetAddress() : 0;
	}

	void AccelerationStructures::Release(nvrhi::RefCountPtr<PlacedStructure>&& structure)
	{
		m_Dropped.emplace_back(structure.Get());
		structure = nullptr;
	}

	const AccelerationStructureStats& AccelerationStructures::GetStats()
	{
		UpdateStats();
		return m_Stats;
	}

	void AccelerationStructures::Fail(Entry& entry, const char* reason)
	{
		ST_CORE_ERROR("Ray tracing: no structure for '{}': {}", entry.Name, reason);
		entry.State = AccelerationStructureState::Failed;
		entry.Source = nullptr;
		entry.Structure = nullptr; // Never submitted: nothing on the GPU uses it
	}

	nvrhi::RefCountPtr<AccelerationStructures::PlacedStructure> AccelerationStructures::Place(std::vector<Ref<Block>>& heap, uint64_t bytes)
	{
		const uint64_t units = ToUnits(bytes);
		if (units == 0 || units >= RangeAllocator::c_InvalidOffset)
			return nullptr;
		Ref<Block> block;
		uint32_t offset = RangeAllocator::c_InvalidOffset;
		for (const Ref<Block>& candidate : heap)
		{
			offset = candidate->Allocator.Allocate(static_cast<uint32_t>(units));
			if (offset != RangeAllocator::c_InvalidOffset)
			{
				block = candidate;
				break;
			}
		}
		if (!block)
		{
			// A structure larger than a block gets one of its own size.
			block = CreateRef<Block>();
			block->Bytes = std::max(units * c_Unit, c_BlockBytes);
			block->Memory = m_Backend->CreateStorage(block->Bytes);
			if (!block->Memory)
				return nullptr;
			block->Allocator.Grow(static_cast<uint32_t>(ToUnits(block->Bytes)));
			offset = block->Allocator.Allocate(static_cast<uint32_t>(units));
			heap.push_back(block);
		}
		Scope<AccelerationStructureBackend::Structure> structure = m_Backend->CreateStructure(*block->Memory, offset * c_Unit, bytes);
		if (!structure)
		{
			block->Allocator.Free(offset);
			return nullptr;
		}
		block->IdleFrames = 0;
		return nvrhi::RefCountPtr<PlacedStructure>::Create(new PlacedStructure(std::move(block), offset, bytes, std::move(structure)));
	}

	void AccelerationStructures::ReadCompactedSizes()
	{
		std::vector<uint64_t> sizes;
		while (!m_Submissions.empty() && m_Backend->ReadCompactedSizes(m_Submissions.front().Number, sizes))
		{
			const Submission submission = std::move(m_Submissions.front());
			m_Submissions.pop_front();
			for (size_t index = 0; index < std::min(sizes.size(), submission.Built.size()); index++)
			{
				Entry* entry = Find(submission.Built[index]);
				if (!entry || entry->State != AccelerationStructureState::Built)
					continue;
				// Both counted in whole units, as they are placed. A size of 0 or a larger one makes no sense: the structure stays.
				const uint64_t before = ToUnits(entry->Structure->GetBytes());
				const uint64_t after = ToUnits(sizes[index]);
				if (after == 0 || static_cast<double>(after) > static_cast<double>(before) * (1.0 - c_MinCompactionGain))
					entry->State = AccelerationStructureState::Compacted;
				else
					m_Compactions.push_back({ submission.Built[index], sizes[index] });
			}
		}
	}

	void AccelerationStructures::Update()
	{
		if (m_Entries.empty())
			return;
		ST_PROFILE_FUNCTION();
		m_Stats.FrameBuilds = 0;
		m_Stats.FrameCompactions = 0;
		m_Stats.FrameTriangles = 0;

		// The frame before is submitted: what it may have named can go once the GPU finished it.
		if (!m_Dropped.empty())
			m_Release(std::exchange(m_Dropped, {}));

		m_Compactions.clear();
		ReadCompactedSizes();
		std::vector<AccelerationStructureBackend::Compaction> compactions;
		std::vector<std::pair<Entry*, nvrhi::RefCountPtr<PlacedStructure>>> compacted;
		for (const PendingCompaction& pending : m_Compactions)
		{
			Entry& entry = *Find(pending.Handle);
			entry.State = AccelerationStructureState::Compacted;
			nvrhi::RefCountPtr<PlacedStructure> structure = Place(m_CompactHeap, pending.Bytes);
			// Without memory for the smaller one the structure stays as it was built.
			if (!structure)
				continue;
			compactions.push_back({ entry.Structure->Get(), structure->Get() });
			compacted.emplace_back(&entry, std::move(structure));
		}

		// The builds whose turn it is. Each one's geometries stay where they are until the submission.
		std::deque<std::vector<AccelerationGeometry>> geometries;
		std::vector<AccelerationStructureBackend::Build> builds;
		std::vector<AccelerationStructureHandle> built;
		uint64_t triangles = 0;
		while (!m_Queue.empty() && builds.size() < c_MaxBuildsPerFrame)
		{
			Entry* entry = Find(m_Queue.front());
			if (!entry || entry->State != AccelerationStructureState::Waiting)
			{
				m_Queue.pop_front();
				continue;
			}
			std::vector<AccelerationGeometry>& pieces = geometries.emplace_back();
			uint64_t count = 0;
			if (entry->Source(pieces))
			{
				for (const AccelerationGeometry& piece : pieces)
					count += piece.IndexCount / 3;
			}
			if (count == 0)
			{
				entry->State = AccelerationStructureState::Empty;
				entry->Source = nullptr;
				m_Queue.pop_front();
				continue;
			}
			// The next frame's, unless it would never fit: then it is a frame's only one.
			if (!builds.empty() && triangles + count > c_MaxTrianglesPerFrame)
				break;
			const AccelerationStructureHandle handle = m_Queue.front();
			m_Queue.pop_front();
			const uint64_t bytes = m_Backend->GetBuildBytes(pieces);
			if (bytes == 0)
			{
				Fail(*entry, "the device cannot build it");
				continue;
			}
			entry->Structure = Place(m_BuildHeap, bytes);
			if (!entry->Structure)
			{
				Fail(*entry, "no GPU memory for it");
				continue;
			}
			entry->Triangles = count;
			triangles += count;
			builds.push_back({ pieces, entry->Structure->Get() });
			built.push_back(handle);
		}

		if (!builds.empty() || !compactions.empty())
		{
			const uint64_t number = m_Backend->Submit(builds, compactions);
			for (const AccelerationStructureHandle handle : built)
			{
				Entry& entry = *Find(handle);
				if (number == 0)
				{
					Fail(entry, "the device records no work");
					continue;
				}
				entry.State = AccelerationStructureState::Built;
				entry.Source = nullptr;
			}
			if (number != 0)
			{
				for (auto& [entry, structure] : compacted)
					Release(std::exchange(entry->Structure, std::move(structure)));
				// The copies read the first places: released after the submission they are part of.
				if (!m_Dropped.empty())
					m_Release(std::exchange(m_Dropped, {}));
				if (!built.empty())
					m_Submissions.push_back({ number, std::move(built) });
				m_Stats.FrameBuilds = static_cast<uint32_t>(builds.size());
				m_Stats.FrameCompactions = static_cast<uint32_t>(compactions.size());
				m_Stats.FrameTriangles = triangles;
				m_Stats.PeakFrameTriangles = std::max(m_Stats.PeakFrameTriangles, triangles);
				m_Version++;
			}
		}
		// Structures that turned out to be empty, or to be small enough, changed without any work.
		m_StatsChanged = true;
		TrimMemory(!builds.empty() || !m_Queue.empty());
	}

	void AccelerationStructures::TrimMemory(bool worked)
	{
		m_IdleFrames = worked ? 0 : m_IdleFrames + 1;
		if (m_IdleFrames == c_IdleFrames)
			m_Backend->ReleaseScratch();
		for (std::vector<Ref<Block>>* heap : { &m_BuildHeap, &m_CompactHeap })
		{
			// An empty block's structures are gone, so the GPU is done with its memory.
			std::erase_if(*heap, [](const Ref<Block>& block)
			{
				block->IdleFrames = block->Allocator.GetAllocationCount() == 0 ? block->IdleFrames + 1 : 0;
				return block->IdleFrames > c_IdleFrames;
			});
		}
	}

	void AccelerationStructures::UpdateStats()
	{
		if (!std::exchange(m_StatsChanged, false))
			return;
		m_Stats.Structures = 0;
		m_Stats.Compacted = 0;
		m_Stats.Waiting = 0;
		m_Stats.Failed = 0;
		m_Stats.Triangles = 0;
		m_Stats.StructureBytes = 0;
		m_Stats.HeldBytes = 0;
		for (const Entry& entry : m_Entries)
		{
			switch (entry.State)
			{
				case AccelerationStructureState::Built:
				case AccelerationStructureState::Compacted:
					m_Stats.Structures++;
					m_Stats.Compacted += entry.State == AccelerationStructureState::Compacted ? 1 : 0;
					m_Stats.Triangles += entry.Triangles;
					m_Stats.StructureBytes += entry.Structure->GetBytes();
					break;
				case AccelerationStructureState::Waiting: m_Stats.Waiting++; break;
				case AccelerationStructureState::Failed: m_Stats.Failed++; break;
				case AccelerationStructureState::Invalid:
				case AccelerationStructureState::Empty: break;
			}
		}
		for (const std::vector<Ref<Block>>* heap : { &m_BuildHeap, &m_CompactHeap })
		{
			for (const Ref<Block>& block : *heap)
				m_Stats.HeldBytes += block->Bytes;
		}
		m_Stats.ScratchBytes = m_Backend->GetScratchBytes();
	}

}
