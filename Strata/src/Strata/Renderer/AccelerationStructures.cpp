#include "stpch.h"
#include "Strata/Renderer/AccelerationStructures.h"

#include "Strata/Core/Profiling.h"
#include "Strata/Renderer/Renderer.h"

#include <algorithm>
#include <optional>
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

	AccelerationStructureHandle AccelerationStructures::AddEntry(std::string name)
	{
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
		entry.State = AccelerationStructureState::Waiting;
		m_StatsChanged = true;
		return (static_cast<uint64_t>(entry.Generation) << 32) | slot;
	}

	AccelerationStructureHandle AccelerationStructures::Request(std::string name, GeometrySource source)
	{
		if (!source)
			return c_InvalidAccelerationStructure;
		const AccelerationStructureHandle handle = AddEntry(std::move(name));
		Find(handle)->Source = std::move(source);
		m_Queue.push_back(handle);
		return handle;
	}

	AccelerationStructureHandle AccelerationStructures::AddDynamic(std::string name)
	{
		const AccelerationStructureHandle handle = AddEntry(std::move(name));
		Find(handle)->Dynamic = true;
		return handle;
	}

	bool AccelerationStructures::PrepareDynamicBuild(DynamicBuild& build, Entry& entry, uint64_t triangles)
	{
		PendingBuild work;
		work.Of = &build;
		work.Owner = &entry;
		work.Triangles = triangles;
		if (build.Refit)
		{
			work.Input = { build.Geometries, entry.Structure->Get(), entry.RefitScratchBytes, true };
			m_DynamicPending.push_back(std::move(work));
			return true;
		}
		const AccelerationStructureBackend::BuildSizes sizes = m_Backend->GetBuildSizes(build.Geometries, true);
		if (sizes.StructureBytes == 0)
		{
			ST_CORE_ERROR("Ray tracing: no structure for '{}': the device cannot build it", entry.Name);
			if (entry.Structure)
				Release(std::move(entry.Structure));
			entry.State = AccelerationStructureState::Failed;
			m_StatsChanged = true;
			return true;
		}
		// Without memory to work in there is no use for a place.
		if (sizes.ScratchBytes > m_DynamicScratchLimit)
			return false;
		if (!entry.Structure || entry.Structure->GetBytes() < sizes.StructureBytes)
		{
			work.Structure = Place(m_DynamicHeap, sizes.StructureBytes);
			if (!work.Structure)
			{
				Postpone("no GPU memory for the structures of what moves");
				return false;
			}
		}
		work.RefitScratchBytes = sizes.RefitScratchBytes;
		work.Input = { build.Geometries, work.Structure ? work.Structure->Get() : entry.Structure->Get(), sizes.ScratchBytes, false };
		m_DynamicPending.push_back(std::move(work));
		return true;
	}

	void AccelerationStructures::RecordDynamic(nvrhi::ICommandList* commandList, std::span<DynamicBuild> builds)
	{
		ST_PROFILE_FUNCTION();
		m_DynamicShort = false;
		m_DynamicPending.clear();
		// The refits first: when there is not enough memory to work in for everything, what is met goes on following its vertices.
		for (const bool refits : { true, false })
		{
			for (DynamicBuild& build : builds)
			{
				Entry* entry = Find(build.Structure);
				if (refits)
				{
					build.Done = false;
					build.Refit = build.Refit && entry && entry->Structure && std::equal(build.Geometries.begin(), build.Geometries.end(), entry->IndexCounts.begin(),
						entry->IndexCounts.end(), [](const AccelerationGeometry& geometry, uint32_t indices) { return geometry.IndexCount == indices; });
				}
				if (build.Refit != refits || !entry || !entry->Dynamic || entry->State == AccelerationStructureState::Failed)
					continue;
				uint64_t triangles = 0;
				for (const AccelerationGeometry& geometry : build.Geometries)
					triangles += geometry.IndexCount / 3;
				if (triangles > 0 && !PrepareDynamicBuild(build, *entry, triangles))
					m_DynamicShort = true;
			}
		}

		// Everything at once, or as much of it, in order, as the memory to work in holds: half as much after each refusal, but no less
		// than the memory there is.
		uint64_t scratchBytes = 0;
		const auto selectFitting = [&]()
		{
			scratchBytes = 0;
			m_DynamicRecorded.clear();
			for (PendingBuild& work : m_DynamicPending)
			{
				work.Recorded = work.Input.ScratchBytes <= m_DynamicScratchLimit - scratchBytes;
				if (!work.Recorded)
				{
					m_DynamicShort = true;
					continue;
				}
				scratchBytes += work.Input.ScratchBytes;
				m_DynamicRecorded.push_back(work.Input);
			}
			return !m_DynamicRecorded.empty();
		};
		bool recorded = false;
		while (!recorded && selectFitting())
		{
			recorded = m_Backend->Record(commandList, m_DynamicRecorded);
			if (recorded)
				continue;
			m_DynamicShort = true;
			const uint64_t held = m_Backend->GetScratchBytes();
			m_DynamicScratchLimit = held < scratchBytes ? std::max(scratchBytes / 2, held) : scratchBytes / 2;
			Postpone("no GPU memory for the structures of what moves to be built in");
			if (scratchBytes == 0)
				break;
		}
		if (recorded)
		{
			m_DynamicWork = true;
			m_ScratchNeed = std::max(m_ScratchNeed, scratchBytes);
			for (PendingBuild& work : m_DynamicPending)
			{
				if (!work.Recorded)
					continue;
				work.Of->Done = true;
				if (work.Of->Refit)
				{
					m_Stats.FrameRefits++;
					continue;
				}
				Entry& entry = *work.Owner;
				// Frames before may still trace the one it had.
				if (work.Structure && entry.Structure)
					Release(std::move(entry.Structure));
				if (work.Structure)
					entry.Structure = std::move(work.Structure);
				entry.State = AccelerationStructureState::Compacted;
				entry.Triangles = work.Triangles;
				entry.RefitScratchBytes = work.RefitScratchBytes;
				entry.IndexCounts.clear();
				for (const AccelerationGeometry& geometry : work.Of->Geometries)
					entry.IndexCounts.push_back(geometry.IndexCount);
				m_Stats.FrameDynamicBuilds++;
				m_StatsChanged = true;
			}
		}
		// New places of what was not recorded go at once: nothing names them.
		m_DynamicPending.clear();
	}

	void AccelerationStructures::Remove(AccelerationStructureHandle handle)
	{
		Entry* entry = Find(handle);
		if (!entry)
			return;
		if (entry->Structure)
		{
			Release(std::move(entry->Structure));
			m_Version += entry->Dynamic ? 0 : 1;
		}
		// Whoever still waits says so again.
		m_DynamicShort = m_DynamicShort && !entry->Dynamic;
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

	void AccelerationStructures::Postpone(const char* reason)
	{
		if (m_RetryFrames == 0)
			m_RetryFrames = c_RetryFrames;
		if (!std::exchange(m_ShortageReported, true))
			ST_CORE_WARN("Ray tracing: {}; structures wait and are tried again every {} frames", reason, c_RetryFrames);
	}

	void AccelerationStructures::RetryPostponed()
	{
		if (m_RetryFrames == 0)
		{
			// Nothing was short since the last try, and all of what it had to place is placed.
			if (m_Queue.empty() && m_Compactions.empty() && !m_DynamicShort)
				m_ShortageReported = false;
			return;
		}
		if (--m_RetryFrames > 0)
			return;
		m_Queue.insert(m_Queue.begin(), m_PostponedBuilds.begin(), m_PostponedBuilds.end());
		m_PostponedBuilds.clear();
		m_Compactions.insert(m_Compactions.begin(), m_PostponedCompactions.begin(), m_PostponedCompactions.end());
		m_PostponedCompactions.clear();
		m_ShortBytes = ~0ull;
		m_SubmitFailed = false;
		m_DynamicScratchLimit = ~0ull;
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
			// A structure larger than a block gets one of its own size. What the device just had no memory for is not asked again
			// for every structure that waits.
			const uint64_t blockBytes = std::max(units * c_Unit, c_BlockBytes);
			if (blockBytes >= m_ShortBytes)
				return nullptr;
			block = CreateRef<Block>();
			block->Bytes = blockBytes;
			block->Memory = m_Backend->CreateStorage(block->Bytes);
			if (!block->Memory)
			{
				m_ShortBytes = blockBytes;
				return nullptr;
			}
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
			for (size_t index = 0; index < submission.Built.size(); index++)
			{
				Entry* entry = Find(submission.Built[index]);
				if (!entry || entry->State != AccelerationStructureState::Built)
					continue;
				// Both counted in whole units, as they are placed. A size of 0 (or none: it could not be read) or a larger one makes no
				// sense: the structure stays as it is.
				const uint64_t before = ToUnits(entry->Structure->GetBytes());
				const uint64_t after = index < sizes.size() ? ToUnits(sizes[index]) : 0;
				if (after == 0 || static_cast<double>(after) > static_cast<double>(before) * (1.0 - c_MinCompactionGain))
				{
					entry->State = AccelerationStructureState::Compacted;
					m_StatsChanged = true;
				}
				else
				{
					m_Compactions.push_back({ submission.Built[index], sizes[index] });
				}
			}
		}
	}

	void AccelerationStructures::Update()
	{
		m_Frame++;
		if (m_Entries.empty())
			return;
		ST_PROFILE_FUNCTION();
		m_Stats.FrameBuilds = 0;
		m_Stats.FrameCompactions = 0;
		m_Stats.FrameTriangles = 0;
		m_Stats.FrameDynamicBuilds = 0;
		m_Stats.FrameRefits = 0;

		// The frame before is submitted: what it may have named can go once the GPU finished it.
		if (!m_Dropped.empty())
			m_Release(std::exchange(m_Dropped, {}));

		if (!m_Submissions.empty())
			ReadCompactedSizes();
		if (!m_Timed.empty())
			ReadBuildTimes();
		RetryPostponed();
		const bool building = !m_Queue.empty();
		if (!m_SubmitFailed && (building || !m_Compactions.empty()))
			Submit();
		TrimMemory(std::exchange(m_DynamicWork, false) || building);
	}

	void AccelerationStructures::ReadBuildTimes()
	{
		while (const std::optional<AccelerationStructureBackend::BuildTime> time = m_Backend->ReadBuildTime())
		{
			while (!m_Timed.empty() && m_Timed.front().first < time->Submission)
				m_Timed.pop_front();
			if (m_Timed.empty() || m_Timed.front().first != time->Submission)
				continue;
			const uint64_t triangles = m_Timed.front().second;
			m_Timed.pop_front();
			m_Stats.BuildMilliseconds = time->Milliseconds;
			// Few triangles that took little say little: their time is mostly that of starting the builds. Few that took too long are
			// what the limit is for, at 32 small meshes a frame as much as at one large one.
			if (!(time->Milliseconds > 0.0f) || (triangles < m_TriangleLimit / 2 && time->Milliseconds <= c_MaxFrameMilliseconds))
				continue;
			const double fitting = static_cast<double>(triangles) * c_MaxFrameMilliseconds / time->Milliseconds;
			// Down at once, up in steps: one frame the GPU ran fast says less than one that hitched.
			const double limit = std::min(fitting, static_cast<double>(m_TriangleLimit) * 2.0);
			m_TriangleLimit = static_cast<uint64_t>(std::clamp(limit, static_cast<double>(c_MinTrianglesPerFrame), static_cast<double>(c_MaxTrianglesPerFrame)));
		}
	}

	void AccelerationStructures::Submit()
	{
		std::vector<AccelerationStructureBackend::Compaction> compactions;
		std::vector<std::pair<PendingCompaction, nvrhi::RefCountPtr<PlacedStructure>>> compacted;
		while (!m_Compactions.empty() && compactions.size() < c_MaxBuildsPerFrame)
		{
			const PendingCompaction pending = m_Compactions.front();
			m_Compactions.pop_front();
			const Entry* entry = Find(pending.Handle);
			if (!entry || entry->State != AccelerationStructureState::Built)
				continue;
			nvrhi::RefCountPtr<PlacedStructure> structure = Place(m_CompactHeap, pending.Bytes);
			if (!structure)
			{
				// It stays usable at its size as built until there is memory for the smaller one.
				m_PostponedCompactions.push_back(pending);
				Postpone("no GPU memory for compacted structures");
				continue;
			}
			compactions.push_back({ entry->Structure->Get(), structure->Get() });
			compacted.emplace_back(pending, std::move(structure));
		}

		// The builds whose turn it is: a frame looks at no more than it may build, also when none finds memory. Each one's
		// geometries stay where they are until the submission.
		std::deque<std::vector<AccelerationGeometry>> geometries;
		std::vector<AccelerationStructureBackend::Build> builds;
		std::vector<AccelerationStructureHandle> built;
		uint64_t triangles = 0;
		for (uint32_t looked = 0; !m_Queue.empty() && looked < m_BuildLimit;)
		{
			const AccelerationStructureHandle handle = m_Queue.front();
			Entry* entry = Find(handle);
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
				m_StatsChanged = true;
				m_Queue.pop_front();
				continue;
			}
			// The next frame's, unless it would never fit: then it is a frame's only one.
			if (!builds.empty() && triangles + count > m_TriangleLimit)
				break;
			looked++;
			m_Queue.pop_front();
			const AccelerationStructureBackend::BuildSizes sizes = m_Backend->GetBuildSizes(pieces);
			if (sizes.StructureBytes == 0)
			{
				ST_CORE_ERROR("Ray tracing: no structure for '{}': the device cannot build it", entry->Name);
				entry->State = AccelerationStructureState::Failed;
				entry->Source = nullptr;
				m_StatsChanged = true;
				continue;
			}
			entry->Structure = Place(m_BuildHeap, sizes.StructureBytes);
			if (!entry->Structure)
			{
				m_PostponedBuilds.push_back(handle);
				Postpone("no GPU memory for the structures");
				continue;
			}
			entry->Triangles = count;
			triangles += count;
			builds.push_back({ pieces, entry->Structure->Get(), sizes.ScratchBytes });
			built.push_back(handle);
		}
		if (builds.empty() && compactions.empty())
			return;

		uint64_t number = m_Backend->Submit(builds, compactions);
		if (number == 0 && !builds.empty())
		{
			// The builds as they were before: nothing on the GPU uses their places. Fewer of them need less memory to work in, and
			// one that cannot be recorded alone lets the others pass.
			for (const AccelerationStructureHandle handle : built)
				Find(handle)->Structure = nullptr;
			if (built.size() > 1)
				m_Queue.insert(m_Queue.begin(), built.begin(), built.end());
			else
				m_Queue.push_back(built.front());
			m_BuildLimit = std::max(static_cast<uint32_t>(built.size() / 2), 1u);
			m_SubmitFailed = true;
			Postpone("builds could not be recorded");
			builds.clear();
			built.clear();
			triangles = 0;
			// Copies need no memory to work in, and give some back.
			if (!compactions.empty())
				number = m_Backend->Submit(builds, compactions);
		}
		else if (!builds.empty())
		{
			m_BuildLimit = std::min(m_BuildLimit * 2, c_MaxBuildsPerFrame);
			uint64_t scratchBytes = 0;
			for (const AccelerationStructureBackend::Build& build : builds)
				scratchBytes += build.ScratchBytes;
			m_ScratchNeed = std::max(m_ScratchNeed, scratchBytes);
		}
		if (number == 0)
		{
			for (auto pending = compacted.rbegin(); pending != compacted.rend(); ++pending)
				m_Compactions.push_front(pending->first);
			m_SubmitFailed = true;
			Postpone("copies could not be recorded");
			return;
		}

		for (const AccelerationStructureHandle handle : built)
		{
			Entry& entry = *Find(handle);
			entry.State = AccelerationStructureState::Built;
			entry.Source = nullptr;
		}
		for (auto& [pending, structure] : compacted)
		{
			Entry& entry = *Find(pending.Handle);
			Release(std::exchange(entry.Structure, std::move(structure)));
			entry.State = AccelerationStructureState::Compacted;
		}
		// The copies read the first places: released after the submission they are part of.
		if (!m_Dropped.empty())
			m_Release(std::exchange(m_Dropped, {}));
		m_Stats.FrameBuilds = static_cast<uint32_t>(builds.size());
		m_Stats.FrameCompactions = static_cast<uint32_t>(compactions.size());
		m_Stats.FrameTriangles = triangles;
		m_Stats.PeakFrameTriangles = std::max(m_Stats.PeakFrameTriangles, triangles);
		if (!built.empty())
		{
			m_Submissions.push_back({ number, std::move(built) });
			// Times that never come (no timestamps, or a frame's were lost) make room for newer ones.
			if (m_Timed.size() == AccelerationStructureBackend::c_MaxTimedSubmissions)
				m_Timed.pop_front();
			m_Timed.emplace_back(number, triangles);
		}
		m_StatsChanged = true;
		m_Version++;
	}

	void AccelerationStructures::TrimMemory(bool worked)
	{
		m_IdleFrames = worked ? 0 : m_IdleFrames + 1;
		if (m_IdleFrames == c_IdleFrames)
			m_Backend->ReleaseScratch();
		// What moves is refitted every frame: the memory of the largest burst of builds would stay for as long as anything does.
		if (++m_ScratchFrames >= c_IdleFrames)
		{
			if (m_ScratchNeed > 0 && m_Backend->GetScratchBytes() > c_ScratchSlack * std::max(m_ScratchNeed, AccelerationStructureBackend::c_MinScratchBytes))
				m_Backend->ReleaseScratch();
			m_ScratchFrames = 0;
			m_ScratchNeed = 0;
		}
		for (std::vector<Ref<Block>>* heap : { &m_BuildHeap, &m_CompactHeap, &m_DynamicHeap })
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
		// The memory changes without the structures' doing, too (empty blocks go).
		m_Stats.HeldBytes = 0;
		for (const std::vector<Ref<Block>>* heap : { &m_BuildHeap, &m_CompactHeap, &m_DynamicHeap })
		{
			for (const Ref<Block>& block : *heap)
				m_Stats.HeldBytes += block->Bytes;
		}
		m_Stats.ScratchBytes = m_Backend->GetScratchBytes();
		if (!std::exchange(m_StatsChanged, false))
			return;
		m_Stats.Structures = 0;
		m_Stats.Compacted = 0;
		m_Stats.Waiting = 0;
		m_Stats.Failed = 0;
		m_Stats.Triangles = 0;
		m_Stats.StructureBytes = 0;
		m_Stats.Dynamic = 0;
		for (const Entry& entry : m_Entries)
		{
			switch (entry.State)
			{
				case AccelerationStructureState::Built:
				case AccelerationStructureState::Compacted:
					m_Stats.Structures++;
					m_Stats.Compacted += entry.State == AccelerationStructureState::Compacted ? 1 : 0;
					m_Stats.Dynamic += entry.Dynamic ? 1 : 0;
					m_Stats.Triangles += entry.Triangles;
					m_Stats.StructureBytes += entry.Structure->GetBytes();
					break;
				case AccelerationStructureState::Waiting: m_Stats.Waiting++; break;
				case AccelerationStructureState::Failed: m_Stats.Failed++; break;
				case AccelerationStructureState::Invalid:
				case AccelerationStructureState::Empty: break;
			}
		}
	}

}
