#pragma once

#include "Strata/Core/Base.h"
#include "Strata/Core/RangeAllocator.h"

#include <nvrhi/nvrhi.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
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
			uint64_t ScratchBytes = 0; // As GetBuildSizes said, for a build or for a refit
			// Record only: the structure keeps its tree and only follows its vertices. It was built by Record, of the same
			// triangles.
			bool Refit = false;
		};

		// The memory a build takes.
		struct BuildSizes
		{
			uint64_t StructureBytes = 0; // The structure's, before compaction (0: the device cannot build it)
			uint64_t ScratchBytes = 0;   // What the build works in
			uint64_t RefitScratchBytes = 0; // What a refit does (dynamic structures only)
		};

		struct Compaction
		{
			Structure* Source = nullptr;
			Structure* Destination = nullptr;
		};

		// Structures start at multiples of this in their storage.
		static constexpr uint32_t c_StructureAlignment = 256;
		// The least memory to build in a device makes, so that it does not grow with every small mesh that loads.
		static constexpr uint64_t c_MinScratchBytes = 1ull << 20;

		virtual ~AccelerationStructureBackend() = default;

		// `dynamic`: of a structure Record builds, which can be refitted and is never compacted; else of one Submit builds.
		virtual BuildSizes GetBuildSizes(std::span<const AccelerationGeometry> geometries, bool dynamic = false) = 0;
		// Null when the memory cannot be had.
		virtual Scope<Storage> CreateStorage(uint64_t bytes) = 0;
		virtual Scope<Structure> CreateStructure(Storage& storage, uint64_t offset, uint64_t bytes) = 0;
		// Records the builds and the compactions (copies of structures built by earlier submissions into ones of their compacted
		// sizes) into a command list of its own and executes it on the graphics queue: work submitted afterwards may trace them.
		// Returns the number ReadCompactedSizes asks by; 0, with nothing done, when it cannot be recorded (no memory for the
		// builds to work in, for one).
		virtual uint64_t Submit(std::span<const Build> builds, std::span<const Compaction> compactions) = 0;
		// Records builds and refits of dynamic structures into the caller's command list, all to run side by side: after what the
		// list and the queue hold before them, and before whatever the list traces or builds afterwards. False, with nothing
		// recorded, when there is no memory for them to work in.
		virtual bool Record(nvrhi::ICommandList* commandList, std::span<const Build> builds) = 0;
		// The bytes each structure a submission built needs once compacted, in the order of its builds, when the GPU has run it;
		// false, never waiting, before. A submission's sizes are read once; none are given when they cannot be read.
		virtual bool ReadCompactedSizes(uint64_t submission, std::vector<uint64_t>& outBytes) = 0;
		// The GPU time of the oldest submission with builds whose time is known and was not read yet, frames after it ran. Nothing
		// where the device writes no timestamps.
		struct BuildTime
		{
			uint64_t Submission = 0;
			float Milliseconds = 0.0f;
		};
		virtual std::optional<BuildTime> ReadBuildTime() = 0;
		// The submissions whose time may still come: older ones are given up.
		static constexpr size_t c_MaxTimedSubmissions = 8;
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
		Waiting,     // For its turn to be built, or for memory
		Built,       // Usable, at its size before compaction
		Compacted,   // Usable, at its final size
		Empty,       // Its geometries hold no triangle (or are gone): nothing to trace
		Failed       // The device cannot build it (logged)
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
		// What the GPU took for the latest builds whose time is known (0 before the first, and on a device without timestamps).
		float BuildMilliseconds = 0.0f;
		// Dynamic structures (AddDynamic), counted among the usable ones and those at their final size; and what the frame's
		// command lists built and refitted of them since the latest Update.
		uint32_t Dynamic = 0;
		uint32_t FrameDynamicBuilds = 0;
		uint32_t FrameRefits = 0;
	};

	// The acceleration structures of the scene's geometry (bottom levels), which rays are traced against on devices with ray
	// queries (Renderer::GetAccelerationStructures). A structure is asked for once (Request) and built in its turn: a frame
	// builds at most c_MaxBuildsPerFrame structures and c_MaxTrianglesPerFrame triangles, or one larger structure alone, and
	// compacts at most as many structures, so that a scene's structures appear over frames instead of in one long one.
	// Structures are placed in shared blocks of c_BlockBytes. The GPU tells what each really needs once it is built, and a
	// later frame copies it to a place of that size (about a third), without anything ever waiting for the GPU.
	//
	// A shortage of GPU memory passes: what finds none stays as it is (waiting, or at its size as built) and is tried again
	// every c_RetryFrames frames, with one warning a shortage. Meanwhile what fits into the blocks there are goes on.
	//
	// A structure's address changes when it is compacted, always in Update (Renderer::BeginFrame): whatever names structures by
	// their addresses - the top-level structure - is written every frame from GetAddress. Structures that went, compacted ones'
	// first places included, are released once the GPU finished the frames submitted before (Renderer::ReleaseDeferred). Whether
	// a surface stops every ray is up to the instances (nvrhi::rt::InstanceFlags::ForceOpaque or ForceNonOpaque): no geometry
	// is marked opaque.
	//
	// Geometry that moves every frame (characters) has dynamic structures (AddDynamic): they are built and refitted when their
	// owner says so, in the command list that moves the vertices (RecordDynamic), keep the size they are built at and are
	// limited by nothing but their owner. Main thread only.
	class AccelerationStructures
	{
	public:
		static constexpr uint64_t c_BlockBytes = 16ull << 20;
		// The driver takes about 0.015 ms of the main thread to record a build, however few triangles it has (an RTX 5090).
		static constexpr uint32_t c_MaxBuildsPerFrame = 32;
		static constexpr uint64_t c_MaxTrianglesPerFrame = 1'000'000;
		// A frame's builds take about a millisecond at that limit on an RTX 5090. Where the GPU's own time says they would take
		// longer than this, a frame builds fewer triangles, never fewer than the least.
		static constexpr float c_MaxFrameMilliseconds = 2.0f;
		static constexpr uint64_t c_MinTrianglesPerFrame = 100'000;
		// Memory that nothing used for this many frames goes back to the device, and memory to build in that is c_ScratchSlack times
		// what the builds of as many frames needed is made anew at their size.
		static constexpr uint32_t c_IdleFrames = 120;
		static constexpr uint64_t c_ScratchSlack = 4;
		// What found no memory, or could not be recorded, is tried again after this many frames: by then the memory nothing used
		// when it ran short went back.
		static constexpr uint32_t c_RetryFrames = c_IdleFrames + 30;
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

		// A structure for geometry that moves: Waiting, with no address, until RecordDynamic builds it. Remove forgets it.
		AccelerationStructureHandle AddDynamic(std::string name);
		struct DynamicBuild
		{
			AccelerationStructureHandle Structure = c_InvalidAccelerationStructure;
			std::span<const AccelerationGeometry> Geometries;
			// Keep the structure's tree and follow the vertices: far cheaper than a build, and slower to trace the farther the
			// triangles moved since. One that cannot be (never built, other triangles) is a build.
			bool Refit = false;
			bool Done = false; // Set by RecordDynamic: the structure is of these geometries from here on
		};
		// Records the builds and refits into a command list that is executed on the graphics queue, for all of them to run side by
		// side: what the list traces or builds afterwards sees them. GetAddress tells a new structure's address at once; one
		// whose geometry grew has another afterwards. What finds no memory stays as it was, of the geometries before (not Done), and
		// what fits into the memory there is goes on, refits first; asking again every frame is right: the device is asked for more
		// after c_RetryFrames.
		void RecordDynamic(nvrhi::ICommandList* commandList, std::span<DynamicBuild> builds);

		AccelerationStructureState GetState(AccelerationStructureHandle handle) const;
		// What instances name the structure by; 0 while it is not built. Valid until the next Update (a dynamic structure's:
		// until the next RecordDynamic of it).
		uint64_t GetAddress(AccelerationStructureHandle handle) const;
		// Changes whenever a structure's address does: built, compacted or removed. Dynamic ones do not count: their owner reads
		// their addresses every frame.
		uint64_t GetVersion() const { return m_Version; }
		// The triangles a frame may build (one larger structure alone still is).
		uint64_t GetTriangleLimit() const { return m_TriangleLimit; }

		// The frame uses structures: whoever asks for them, or traces them, says so every frame.
		void MarkInUse() { m_UseFrame = m_Frame; }
		// Whether anything did in this frame or the one before.
		bool IsInUse() const { return m_UseFrame != 0 && m_Frame - m_UseFrame <= 1; }

		// The frame's builds and compactions (Renderer::BeginFrame, after the geometry pool moved what it moves).
		void Update();
		// Counted when asked for (statistics views and commands): it walks every structure after a frame that changed any.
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
			// Dynamic structures: what the last build was of, which a refit must be of too, and what a refit works in.
			bool Dynamic = false;
			std::vector<uint32_t> IndexCounts;
			uint64_t RefitScratchBytes = 0;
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
		// A place among the entries for a structure that waits.
		AccelerationStructureHandle AddEntry(std::string name);
		// A structure of `bytes` in one of the heap's blocks (a new one when none has room); null when the device has no memory.
		nvrhi::RefCountPtr<PlacedStructure> Place(std::vector<Ref<Block>>& heap, uint64_t bytes);
		void ReadCompactedSizes();
		// Fits the frame's triangles to the time earlier ones took.
		void ReadBuildTimes();
		// The frame's builds and compactions: gathers, places, submits and takes what was submitted over.
		void Submit();
		void Release(nvrhi::RefCountPtr<PlacedStructure>&& structure);
		// Starts the wait for the next try, and says so once a shortage.
		void Postpone(const char* reason);
		// Counts the wait down; at its end everything postponed is tried again, before what came later.
		void RetryPostponed();
		// A frame's work in RecordDynamic: what the list holds, and the structure it goes to.
		struct PendingBuild
		{
			DynamicBuild* Of = nullptr;
			Entry* Owner = nullptr;
			AccelerationStructureBackend::Build Input;
			nvrhi::RefCountPtr<PlacedStructure> Structure; // A new place; null: where it is
			uint64_t Triangles = 0;
			uint64_t RefitScratchBytes = 0;
			bool Recorded = false;
		};
		// Adds a build of what moves to the pending ones; false when there is no place for it.
		bool PrepareDynamicBuild(DynamicBuild& build, Entry& entry, uint64_t triangles);
		// Lets go of the blocks (and the scratch memory) nothing used for c_IdleFrames, and of scratch memory far too large.
		void TrimMemory(bool worked);
		void UpdateStats();
	private:
		Scope<AccelerationStructureBackend> m_Backend;
		ReleaseFunction m_Release;
		// Structures as built and compacted ones apart: the first kind comes and goes, and would leave holes between the others.
		std::vector<Ref<Block>> m_BuildHeap;
		std::vector<Ref<Block>> m_CompactHeap;
		std::vector<Ref<Block>> m_DynamicHeap;
		std::vector<Entry> m_Entries; // By the handle's low half - 1
		std::vector<uint32_t> m_FreeEntries;
		std::deque<AccelerationStructureHandle> m_Queue; // Waiting, oldest first (removed ones are skipped)
		std::deque<Submission> m_Submissions;            // Oldest first
		std::deque<PendingCompaction> m_Compactions;     // To be made, oldest first (removed structures' are skipped)
		// What found no memory, until the next try.
		std::vector<AccelerationStructureHandle> m_PostponedBuilds;
		std::vector<PendingCompaction> m_PostponedCompactions;
		uint32_t m_RetryFrames = 0;         // Until the next try (0: nothing is postponed)
		uint64_t m_ShortBytes = ~0ull;      // The smallest block the device had no memory for since the last try
		bool m_SubmitFailed = false;        // Nothing could be recorded: nothing is until the next try
		bool m_ShortageReported = false;
		uint64_t m_TriangleLimit = c_MaxTrianglesPerFrame;
		std::deque<std::pair<uint64_t, uint64_t>> m_Timed; // Submissions whose GPU time is to come, and their triangles
		uint32_t m_BuildLimit = c_MaxBuildsPerFrame; // Fewer after builds that could not be recorded, until some are
		std::vector<nvrhi::ResourceHandle> m_Dropped;    // Since the last Update
		uint32_t m_IdleFrames = 0;   // Updates without a build
		bool m_DynamicWork = false;    // Something was recorded since the last Update
		bool m_DynamicShort = false;   // The latest RecordDynamic found no memory for some of it
		uint64_t m_DynamicScratchLimit = ~0ull; // What it works in at most, after the device had no memory for more, until the next try
		std::vector<PendingBuild> m_DynamicPending; // Kept for their memory
		std::vector<AccelerationStructureBackend::Build> m_DynamicRecorded;
		uint64_t m_ScratchNeed = 0;    // The most a command's builds worked in, of the last m_ScratchFrames
		uint32_t m_ScratchFrames = 0;
		bool m_StatsChanged = false; // The structures' share of the statistics is to be counted again
		uint64_t m_Version = 1;
		uint64_t m_Frame = 1;    // Counts the Updates
		uint64_t m_UseFrame = 0; // Of the latest MarkInUse
		AccelerationStructureStats m_Stats;
	};

}
