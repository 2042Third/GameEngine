#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/RangeAllocator.h"

#include <nvrhi/nvrhi.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace Strata
{

	// Triangles as a ray tracing structure takes them: a piece of a mesh (a submesh) or of anything else whose triangles lie in
	// GPU buffers. The buffers must be made with isAccelStructBuildInput and stay alive until the GPU finished the frame the
	// structure was built in (hand replaced ones to Renderer::ReleaseDeferred); the structure copies what it needs, so they may
	// change afterwards.
	struct AccelerationGeometry
	{
		nvrhi::IBuffer* Positions = nullptr;
		uint64_t PositionOffset = 0;  // Bytes of the first vertex: three floats each, tightly packed
		uint32_t VertexCount = 0;
		nvrhi::IBuffer* Indices = nullptr;
		uint64_t IndexOffset = 0;     // Bytes of the first index: 32-bit, relative to the first vertex
		uint32_t IndexCount = 0;      // Three per triangle; 0: an empty geometry, which only keeps the others' indices in place
	};

	// The device's side of AccelerationStructures: what the graphics API builds structures with (GraphicsDevice::
	// CreateAccelerationStructureBackend), and what tests without a GPU stand in for. Main thread only.
	class AccelerationStructureBackend
	{
	public:
		// GPU memory structures are placed in.
		class Storage
		{
		public:
			virtual ~Storage() = default;
		};

		// A structure (bottom level) at its place in a storage. Destroyed once the GPU is done with it, before its storage.
		class Structure
		{
		public:
			virtual ~Structure() = default;
			// What the instances of a top-level structure name it by (nvrhi::rt::InstanceDesc::blasDeviceAddress).
			virtual uint64_t GetAddress() const = 0;
		};

		struct Build
		{
			std::span<const AccelerationGeometry> Geometries;
			Structure* Destination = nullptr;
		};

		struct Compaction
		{
			Structure* Source = nullptr;
			Structure* Destination = nullptr;
		};

		// Structures start at multiples of this in their storage.
		static constexpr uint32_t c_StructureAlignment = 256;

		virtual ~AccelerationStructureBackend() = default;

		// The bytes a structure of the geometries needs before compaction (0: the device cannot build it).
		virtual uint64_t GetBuildBytes(std::span<const AccelerationGeometry> geometries) = 0;
		// Null when the memory cannot be had.
		virtual Scope<Storage> CreateStorage(uint64_t bytes) = 0;
		virtual Scope<Structure> CreateStructure(Storage& storage, uint64_t offset, uint64_t bytes) = 0;
		// Records the builds and the compactions (copies of structures built by earlier submissions into ones of their compacted
		// sizes) into a command list of its own and executes it on the graphics queue: work submitted afterwards may trace them.
		// Returns the number ReadCompactedSizes asks by; 0, with nothing done, when it cannot be recorded.
		virtual uint64_t Submit(std::span<const Build> builds, std::span<const Compaction> compactions) = 0;
		// The bytes each structure a submission built needs once compacted, in the order of its builds, when the GPU has run it;
		// false, never waiting, before. A submission's sizes are read once.
		virtual bool ReadCompactedSizes(uint64_t submission, std::vector<uint64_t>& outBytes) = 0;
		// The memory builds work in, kept from one submission to the next, and letting go of it while nothing builds.
		virtual uint64_t GetScratchBytes() const = 0;
		virtual void ReleaseScratch() = 0;
	};

	// A structure's place in AccelerationStructures, valid until it is removed (a removed one's is never given out again).
	using AccelerationStructureHandle = uint64_t;
	constexpr AccelerationStructureHandle c_InvalidAccelerationStructure = 0;

	enum class AccelerationStructureState : uint8_t
	{
		Invalid = 0, // No such handle
		Waiting,     // For its turn to be built
		Built,       // Usable, at its size before compaction
		Compacted,   // Usable, at its final size
		Empty,       // Its geometries hold no triangle (or are gone): nothing to trace
		Failed       // It could not be built (logged)
	};

	struct AccelerationStructureStats
	{
		uint32_t Structures = 0;     // Usable ones
		uint32_t Compacted = 0;      // Of those, at their final size
		uint32_t Waiting = 0;        // For their turn to be built
		uint32_t Failed = 0;
		uint64_t Triangles = 0;      // Of the usable ones
		uint64_t StructureBytes = 0; // What the usable ones take
		uint64_t HeldBytes = 0;      // The memory they are placed in, with its free room
		uint64_t ScratchBytes = 0;   // The memory builds work in
		// The latest frame's work (Update), and the most triangles a frame built since the start.
		uint32_t FrameBuilds = 0;
		uint32_t FrameCompactions = 0;
		uint64_t FrameTriangles = 0;
		uint64_t PeakFrameTriangles = 0;
	};

	// The acceleration structures of the scene's geometry (bottom levels), which rays are traced against on devices with ray
	// queries (Renderer::GetAccelerationStructures). A structure is asked for once (Request) and built in its turn: a frame
	// builds at most c_MaxBuildsPerFrame structures and c_MaxTrianglesPerFrame triangles, or one larger structure alone, so
	// that a scene's structures appear over frames instead of in one long one. Structures are placed in shared blocks of
	// c_BlockBytes. The GPU tells what each really needs once it is built, and a later frame copies it to a place of that size
	// (about a third), without anything ever waiting for the GPU.
	//
	// A structure's address changes when it is compacted, always in Update (Renderer::BeginFrame): whatever names structures by
	// their addresses - the top-level structure - is written every frame from GetAddress. Structures that went, compacted ones'
	// first places included, are released once the GPU finished the frames submitted before (Renderer::ReleaseDeferred). Whether
	// a surface stops every ray is up to the instances (nvrhi::rt::InstanceFlags::ForceOpaque or ForceNonOpaque): no geometry
	// is marked opaque. Main thread only.
	class AccelerationStructures
	{
	public:
		static constexpr uint64_t c_BlockBytes = 16ull << 20;
		static constexpr uint32_t c_MaxBuildsPerFrame = 64;
		static constexpr uint64_t c_MaxTrianglesPerFrame = 1'000'000;
		// Memory that nothing used for this many frames goes back to the device.
		static constexpr uint32_t c_IdleFrames = 120;
		// A structure is moved to a place of its compacted size when that saves at least this share of it.
		static constexpr double c_MinCompactionGain = 0.1;

		// Writes the geometries to build from, asked in the frame a structure's turn comes: geometry may move while it waits.
		// False when they are gone.
		using GeometrySource = std::function<bool(std::vector<AccelerationGeometry>& outGeometries)>;
		// Keeps resources alive until the GPU is done with what was submitted so far (null: Renderer::ReleaseDeferred).
		using ReleaseFunction = std::function<void(std::vector<nvrhi::ResourceHandle> resources)>;

		explicit AccelerationStructures(Scope<AccelerationStructureBackend> backend, ReleaseFunction release = nullptr);
		// The owner waits for the GPU first (Renderer::Shutdown does).
		~AccelerationStructures();

		AccelerationStructures(const AccelerationStructures&) = delete;
		AccelerationStructures& operator=(const AccelerationStructures&) = delete;

		// A structure of the geometries `source` gives when its turn comes, in the order of the requests. `name` is for logs.
		AccelerationStructureHandle Request(std::string name, GeometrySource source);
		// Forgets a structure. What the frame recorded so far may still name it: it is released in the next Update.
		void Remove(AccelerationStructureHandle handle);

		AccelerationStructureState GetState(AccelerationStructureHandle handle) const;
		// What instances name the structure by; 0 while it is not built. Valid until the next Update.
		uint64_t GetAddress(AccelerationStructureHandle handle) const;
		// Changes whenever a structure's address does: built, compacted or removed.
		uint64_t GetVersion() const { return m_Version; }

		// The frame's builds and compactions (Renderer::BeginFrame, after the geometry pool moved what it moves).
		void Update();
		// Counted when asked for (statistics views and commands): it walks every structure.
		const AccelerationStructureStats& GetStats();
	private:
		// Memory of one kind of structures (as built, or compacted), in blocks. Shared with the structures placed in it, which
		// give their place back when the last reference to them goes.
		struct Block
		{
			Scope<AccelerationStructureBackend::Storage> Memory;
			RangeAllocator Allocator; // In units of c_StructureAlignment
			uint64_t Bytes = 0;
			uint32_t IdleFrames = 0;  // Updates it has been empty for
		};
		class PlacedStructure;

		struct Entry
		{
			std::string Name;
			GeometrySource Source;
			AccelerationStructureState State = AccelerationStructureState::Invalid;
			uint32_t Generation = 1;
			uint64_t Triangles = 0;
			nvrhi::RefCountPtr<PlacedStructure> Structure;
		};

		// A submission whose structures' compacted sizes are still to be read.
		struct Submission
		{
			uint64_t Number = 0;
			std::vector<AccelerationStructureHandle> Built;
		};

		struct PendingCompaction
		{
			AccelerationStructureHandle Handle = c_InvalidAccelerationStructure;
			uint64_t Bytes = 0;
		};

		Entry* Find(AccelerationStructureHandle handle);
		const Entry* Find(AccelerationStructureHandle handle) const;
		// A structure of `bytes` in one of the heap's blocks (a new one when none has room); null when the device has no memory.
		nvrhi::RefCountPtr<PlacedStructure> Place(std::vector<Ref<Block>>& heap, uint64_t bytes);
		void ReadCompactedSizes();
		void Release(nvrhi::RefCountPtr<PlacedStructure>&& structure);
		void Fail(Entry& entry, const char* reason);
		// Lets go of the blocks (and the scratch memory) nothing used for c_IdleFrames.
		void TrimMemory(bool worked);
		void UpdateStats();
	private:
		Scope<AccelerationStructureBackend> m_Backend;
		ReleaseFunction m_Release;
		// Structures as built and compacted ones apart: the first kind comes and goes, and would leave holes between the others.
		std::vector<Ref<Block>> m_BuildHeap;
		std::vector<Ref<Block>> m_CompactHeap;
		std::vector<Entry> m_Entries; // By the handle's low half - 1
		std::vector<uint32_t> m_FreeEntries;
		std::deque<AccelerationStructureHandle> m_Queue; // Waiting, oldest first (removed ones are skipped)
		std::deque<Submission> m_Submissions;            // Oldest first
		std::vector<PendingCompaction> m_Compactions;    // For this Update
		std::vector<nvrhi::ResourceHandle> m_Dropped;    // Since the last Update
		uint32_t m_IdleFrames = 0;   // Updates without a build
		bool m_StatsChanged = false; // The entries' share of the statistics is to be counted again
		uint64_t m_Version = 1;
		AccelerationStructureStats m_Stats;
	};

}
