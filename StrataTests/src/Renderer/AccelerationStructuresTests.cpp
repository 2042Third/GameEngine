#include <doctest/doctest.h>

#include "Renderer/FakeAccelerationStructures.h"
#include "Strata/Renderer/AccelerationStructures.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The structures over the stand-in. What they release is held, as the GPU would hold it, until FinishGPU.
	struct Fixture
	{
		Ref<FakeDevice> Device = CreateRef<FakeDevice>();
		std::vector<nvrhi::ResourceHandle> Held;
		AccelerationStructures Structures { CreateScope<FakeBackend>(Device), [this](std::vector<nvrhi::ResourceHandle> resources)
		{
			Held.insert(Held.end(), resources.begin(), resources.end());
		} };

		AccelerationStructureHandle Request(uint32_t triangles)
		{
			return Structures.Request("Test", [triangles](std::vector<AccelerationGeometry>& out)
			{
				out.emplace_back().IndexCount = triangles * 3;
				return true;
			});
		}

		struct Work
		{
			AccelerationStructureHandle Structure = c_InvalidAccelerationStructure;
			uint32_t Triangles = 0;
			bool Refit = false;
		};

		// Records a frame's work for what moves; whether each was done.
		std::vector<bool> Record(const std::vector<Work>& works)
		{
			std::vector<AccelerationGeometry> geometries(works.size());
			std::vector<AccelerationStructures::DynamicBuild> builds;
			for (size_t index = 0; index < works.size(); index++)
			{
				geometries[index].IndexCount = works[index].Triangles * 3;
				builds.push_back({ works[index].Structure, { &geometries[index], 1 }, works[index].Refit });
			}
			Structures.RecordDynamic(nullptr, builds);
			std::vector<bool> done;
			for (const AccelerationStructures::DynamicBuild& build : builds)
				done.push_back(build.Done);
			return done;
		}

		void FinishGPU()
		{
			for (FakeDevice::Submission& submission : Device->Submissions)
				submission.Done = true;
			Held.clear();
		}
	};

}

TEST_SUITE("Renderer.AccelerationStructures")
{
	TEST_CASE("A structure is built, traced at its first size, and compacted once the GPU told its real one")
	{
		Fixture fixture;
		const AccelerationStructureHandle handle = fixture.Request(1000);
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Waiting);
		CHECK(fixture.Structures.GetAddress(handle) == 0);

		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Built);
		const uint64_t built = fixture.Structures.GetAddress(handle);
		CHECK(built != 0);
		CHECK(fixture.Structures.GetStats().StructureBytes == 100'000);
		const uint64_t version = fixture.Structures.GetVersion();

		// The GPU has not run it: nothing changes, and nothing waits.
		for (int frame = 0; frame < 5; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetAddress(handle) == built);
		CHECK(fixture.Structures.GetVersion() == version);
		CHECK(fixture.Device->Submissions.size() == 1);

		fixture.FinishGPU();
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Compacted);
		const uint64_t compacted = fixture.Structures.GetAddress(handle);
		CHECK(compacted != built);
		CHECK(fixture.Structures.GetVersion() != version);
		REQUIRE(fixture.Device->Submissions.size() == 2);
		CHECK(fixture.Device->Submissions[1].Compactions == std::vector<std::pair<uint64_t, uint64_t>> { { built, compacted } });
		// The copy reads the first place, which is held until the GPU is done.
		CHECK(fixture.Device->Structures.contains(built));
		CHECK(fixture.Device->IsPlacementValid());
		fixture.FinishGPU();
		CHECK_FALSE(fixture.Device->Structures.contains(built));

		const AccelerationStructureStats stats = fixture.Structures.GetStats();
		CHECK(stats.Structures == 1);
		CHECK(stats.Compacted == 1);
		CHECK(stats.Triangles == 1000);
		CHECK(stats.StructureBytes == 30'000);
		CHECK(stats.Waiting == 0);
	}

	TEST_CASE("On a GPU that builds slowly a frame builds fewer triangles, by the time earlier frames took")
	{
		Fixture fixture;
		constexpr uint64_t c_Most = AccelerationStructures::c_MaxTrianglesPerFrame;
		CHECK(fixture.Structures.GetTriangleLimit() == c_Most);
		const auto build = [&fixture](uint32_t structures, uint32_t triangles, float milliseconds)
		{
			for (uint32_t index = 0; index < structures; index++)
				fixture.Request(triangles);
			fixture.Structures.Update();
			const uint64_t built = fixture.Structures.GetStats().FrameTriangles;
			fixture.Device->BuildTimes.push_back({ fixture.Device->Submissions.size(), milliseconds });
			return built;
		};
		// As fast as the machine the limit was chosen on: it stays.
		CHECK(build(10, 100'000, 1.0f) == 1'000'000);
		CHECK(fixture.Structures.GetStats().BuildMilliseconds == 0.0f);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().BuildMilliseconds == 1.0f);
		CHECK(fixture.Structures.GetTriangleLimit() == c_Most);
		// Five milliseconds for a full frame: two fifths of the triangles take the two a frame may.
		CHECK(build(10, 100'000, 5.0f) == 1'000'000);
		CHECK(build(10, 100'000, 2.0f) == 400'000);
		CHECK(fixture.Structures.GetTriangleLimit() == 400'000);
		// Few triangles tell nothing about many: the time of starting their builds is most of it.
		fixture.Structures.Update();
		fixture.Structures.Update();
		CHECK(build(1, 1'000, 1.0f) == 1'000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == 400'000);
		// Fast again, the limit doubles at most, up to its largest.
		CHECK(build(4, 100'000, 0.1f) == 400'000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == 800'000);
		CHECK(build(8, 100'000, 0.1f) == 800'000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == c_Most);
		// Never below the least, whatever a frame took, and a time that is none changes nothing.
		CHECK(build(10, 100'000, 1000.0f) == 1'000'000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == AccelerationStructures::c_MinTrianglesPerFrame);
		CHECK(build(1, 100'000, 0.0f) == 100'000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == AccelerationStructures::c_MinTrianglesPerFrame);
	}

	TEST_CASE("Many small structures that take too long bring the limit down too")
	{
		// 320,000 triangles of a million a frame may take: a third of the limit, and twice the time.
		Fixture fixture;
		for (uint32_t index = 0; index < 32; index++)
			fixture.Request(10'000);
		fixture.Structures.Update();
		fixture.Device->BuildTimes.push_back({ fixture.Device->Submissions.size(), 4.0f });
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == 160'000);
	}

	TEST_CASE("A build's time belongs to its own submission, however late the times come, and none at all leaves the limit")
	{
		Fixture fixture;
		constexpr uint64_t c_Most = AccelerationStructures::c_MaxTrianglesPerFrame;
		const auto submit = [&fixture](uint32_t structures)
		{
			for (uint32_t index = 0; index < structures; index++)
				fixture.Request(100'000);
			fixture.Structures.Update();
			return static_cast<uint64_t>(fixture.Device->Submissions.size());
		};
		// The times of the first two are lost. The third's 400,000 triangles took 4 ms, so 200,000 take the 2 ms a frame may: with
		// the first's million it would be 500,000.
		submit(10);
		submit(8);
		const uint64_t third = submit(4);
		fixture.Device->BuildTimes.push_back({ third, 4.0f });
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == 200'000);
		// A time that comes after a later one's, or of a submission nobody knows, is nobody's.
		fixture.Device->BuildTimes.push_back({ third - 1, 100.0f });
		fixture.Device->BuildTimes.push_back({ third + 100, 100.0f });
		submit(2);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == 200'000);
		// Ten submissions whose times never come, more than are remembered; then one of 200,000 triangles that took half a
		// millisecond: twice the limit, the most a time raises it by.
		for (uint32_t frame = 0; frame < 10; frame++)
			submit(2);
		CHECK(fixture.Structures.GetTriangleLimit() == 200'000);
		fixture.Device->BuildTimes.push_back({ submit(2), 0.5f });
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetTriangleLimit() == 400'000);
		CHECK(fixture.Structures.GetTriangleLimit() <= c_Most);
	}

	TEST_CASE("A frame builds at most its number of structures and of triangles, in the order they were asked for")
	{
		Fixture fixture;
		std::vector<AccelerationStructureHandle> small;
		for (uint32_t index = 0; index < AccelerationStructures::c_MaxBuildsPerFrame + 10; index++)
			small.push_back(fixture.Request(index + 1));
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().FrameBuilds == AccelerationStructures::c_MaxBuildsPerFrame);
		CHECK(fixture.Structures.GetStats().Waiting == 10);
		CHECK(fixture.Structures.GetState(small[AccelerationStructures::c_MaxBuildsPerFrame - 1]) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetState(small[AccelerationStructures::c_MaxBuildsPerFrame]) == AccelerationStructureState::Waiting);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().FrameBuilds == 10);
		CHECK(fixture.Structures.GetStats().Waiting == 0);

		// 600,000 and 400,000 fill a frame; 500,000 waits for the next; a structure beyond the limit is built alone.
		const uint32_t sizes[] = { 600'000, 400'000, 500'000, 3'000'000, 1 };
		const size_t first = fixture.Device->Submissions.size();
		for (const uint32_t triangles : sizes)
			fixture.Request(triangles);
		for (int frame = 0; frame < 6; frame++)
			fixture.Structures.Update();
		REQUIRE(fixture.Device->Submissions.size() == first + 4);
		CHECK(fixture.Device->Submissions[first].Triangles == std::vector<uint64_t> { 600'000, 400'000 });
		CHECK(fixture.Device->Submissions[first + 1].Triangles == std::vector<uint64_t> { 500'000 });
		CHECK(fixture.Device->Submissions[first + 2].Triangles == std::vector<uint64_t> { 3'000'000 });
		CHECK(fixture.Device->Submissions[first + 3].Triangles == std::vector<uint64_t> { 1 });
		CHECK(fixture.Structures.GetStats().PeakFrameTriangles == 3'000'000);
		CHECK(fixture.Structures.GetStats().FrameBuilds == 0);
		CHECK(fixture.Device->IsPlacementValid());
	}

	TEST_CASE("Structures share blocks, a larger one gets its own, and memory nothing uses goes back")
	{
		Fixture fixture;
		std::vector<AccelerationStructureHandle> handles;
		for (int index = 0; index < 100; index++)
			handles.push_back(fixture.Request(3000)); // 300 KB each: 30 MB in two blocks
		constexpr uint32_t c_Pace = 101 / AccelerationStructures::c_MaxBuildsPerFrame + 1; // Frames until all are built, or compacted
		for (uint32_t frame = 0; frame < c_Pace; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().Structures == 100);
		CHECK(fixture.Device->Storages.size() == 2);
		CHECK(fixture.Structures.GetStats().HeldBytes == 2 * AccelerationStructures::c_BlockBytes);
		CHECK(fixture.Device->IsPlacementValid());

		const AccelerationStructureHandle large = fixture.Request(500'000); // 50 MB
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(large) == AccelerationStructureState::Built);
		CHECK(fixture.Device->Storages.size() == 3);
		CHECK(fixture.Structures.GetStats().HeldBytes == 2 * AccelerationStructures::c_BlockBytes + 50'000'128);

		// Compacted (9 MB and 15 MB: two blocks), the first places stand empty and go after a while, the scratch memory with them.
		// A frame copies as many as it builds.
		fixture.FinishGPU();
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().FrameCompactions == AccelerationStructures::c_MaxBuildsPerFrame);
		CHECK(fixture.Structures.GetStats().Compacted == AccelerationStructures::c_MaxBuildsPerFrame);
		for (uint32_t frame = 1; frame < c_Pace; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().Compacted == 101);
		fixture.FinishGPU();
		CHECK(fixture.Device->ScratchBytes > 0);
		for (uint32_t frame = 0; frame < AccelerationStructures::c_IdleFrames + 1; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Device->ScratchBytes == 0);
		CHECK(fixture.Structures.GetStats().HeldBytes == 2 * AccelerationStructures::c_BlockBytes);
		CHECK(fixture.Device->GetStorageBytes() == 2 * AccelerationStructures::c_BlockBytes);
		CHECK(fixture.Structures.GetStats().StructureBytes == 100u * 90'000 + 15'000'000);

		// Removed ones leave their places to the next.
		for (const AccelerationStructureHandle handle : handles)
			fixture.Structures.Remove(handle);
		fixture.Structures.Remove(large);
		CHECK(fixture.Device->Structures.size() == 101); // The frame recorded so far may name them
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().Structures == 0);
		fixture.FinishGPU();
		CHECK(fixture.Device->Structures.empty());
		for (uint32_t frame = 0; frame < AccelerationStructures::c_IdleFrames + 1; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().HeldBytes == 0);
		CHECK(fixture.Device->Storages.empty());
		CHECK_FALSE(fixture.Device->OutlivedStorage);
	}

	TEST_CASE("A structure removed while it waits, is built or is compacted leaves nothing behind")
	{
		Fixture fixture;
		const AccelerationStructureHandle waiting = fixture.Request(10);
		const AccelerationStructureHandle kept = fixture.Request(20);
		fixture.Structures.Remove(waiting);
		CHECK(fixture.Structures.GetState(waiting) == AccelerationStructureState::Invalid);
		fixture.Structures.Update();
		CHECK(fixture.Device->Submissions[0].Triangles == std::vector<uint64_t> { 20 });

		// Removed between its build and the reading of its size: the size belongs to nothing any more, also when the place in the
		// table has a new owner.
		fixture.Structures.Remove(kept);
		const AccelerationStructureHandle next = fixture.Request(30);
		CHECK(next != waiting);
		CHECK(next != kept);
		CHECK(fixture.Structures.GetAddress(kept) == 0);
		fixture.FinishGPU();
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(next) == AccelerationStructureState::Built);
		CHECK(fixture.Device->Submissions.back().Compactions.empty());
		fixture.FinishGPU();
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(next) == AccelerationStructureState::Compacted);
		fixture.Structures.Remove(next);
		fixture.Structures.Remove(next); // Nothing twice
		fixture.Structures.Update();
		fixture.FinishGPU();
		CHECK(fixture.Device->Structures.empty());
		CHECK(fixture.Structures.GetStats().Structures == 0);
		CHECK(fixture.Structures.GetState(c_InvalidAccelerationStructure) == AccelerationStructureState::Invalid);
	}

	TEST_CASE("The structures are in use for the frame that says so and the next one, whether there are any or not")
	{
		Fixture fixture;
		CHECK_FALSE(fixture.Structures.IsInUse());
		for (const bool any : { false, true })
		{
			CAPTURE(any);
			if (any)
				fixture.Request(10);
			fixture.Structures.MarkInUse();
			CHECK(fixture.Structures.IsInUse());
			fixture.Structures.Update();
			CHECK(fixture.Structures.IsInUse());
			fixture.Structures.Update();
			CHECK_FALSE(fixture.Structures.IsInUse());
		}
	}

	TEST_CASE("Geometry without triangles, or gone when its turn comes, makes no structure and no error")
	{
		Fixture fixture;
		const AccelerationStructureHandle empty = fixture.Request(0);
		const AccelerationStructureHandle gone = fixture.Structures.Request("Gone", [](std::vector<AccelerationGeometry>&) { return false; });
		CHECK(fixture.Structures.Request("None", nullptr) == c_InvalidAccelerationStructure);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(empty) == AccelerationStructureState::Empty);
		CHECK(fixture.Structures.GetState(gone) == AccelerationStructureState::Empty);
		CHECK(fixture.Structures.GetAddress(empty) == 0);
		CHECK(fixture.Device->Submissions.empty());
		CHECK(fixture.Structures.GetStats().Failed == 0);
	}

	TEST_CASE("What finds no memory waits, usable or not as it was, and is tried again until there is some")
	{
		Fixture fixture;
		fixture.Device->MemoryLimit = AccelerationStructures::c_BlockBytes;
		const AccelerationStructureHandle fits = fixture.Request(1000);
		const AccelerationStructureHandle tooLarge = fixture.Request(500'000);
		const AccelerationStructureHandle after = fixture.Request(2000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(fits) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetState(tooLarge) == AccelerationStructureState::Waiting);
		CHECK(fixture.Structures.GetAddress(tooLarge) == 0);
		CHECK(fixture.Structures.GetState(after) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetStats().Waiting == 1);
		CHECK(fixture.Structures.GetStats().Failed == 0);

		// No memory for the compacted ones either: they stay as built, usable.
		const uint64_t address = fixture.Structures.GetAddress(fits);
		fixture.FinishGPU();
		for (uint32_t frame = 1; frame < AccelerationStructures::c_RetryFrames; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Structures.GetAddress(fits) == address);
		CHECK(fixture.Structures.GetState(fits) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetState(tooLarge) == AccelerationStructureState::Waiting);
		CHECK(fixture.Device->Submissions.size() == 1);
		// The device was asked once for each size, not every frame.
		CHECK(fixture.Device->RefusedStorages == 2);

		fixture.Device->MemoryLimit = ~0ull;
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(tooLarge) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetState(fits) == AccelerationStructureState::Compacted);
		CHECK(fixture.Structures.GetAddress(fits) != address);
		CHECK(fixture.Structures.GetState(after) == AccelerationStructureState::Compacted);
		CHECK(fixture.Device->IsPlacementValid());
	}

	TEST_CASE("Many structures without memory ask the device for it once a try, not once each, and all are built in the end")
	{
		Fixture fixture;
		fixture.Device->MemoryLimit = AccelerationStructures::c_BlockBytes;
		std::vector<AccelerationStructureHandle> handles;
		for (int index = 0; index < 200; index++)
			handles.push_back(fixture.Request(3000)); // 300 KB each: 55 fit
		uint32_t refused = 0;
		for (uint32_t frame = 0; frame < 3 * AccelerationStructures::c_RetryFrames; frame++)
		{
			fixture.Structures.Update();
			CHECK(fixture.Device->RefusedStorages <= refused + 1);
			refused = fixture.Device->RefusedStorages;
		}
		CHECK(refused == 3);
		CHECK(fixture.Structures.GetStats().Structures == 55);
		CHECK(fixture.Structures.GetStats().Waiting == 145);
		CHECK(fixture.Structures.GetStats().Failed == 0);

		fixture.Device->MemoryLimit = ~0ull;
		const size_t first = fixture.Device->Submissions.size();
		constexpr uint32_t c_Pace = (145 + AccelerationStructures::c_MaxBuildsPerFrame - 1) / AccelerationStructures::c_MaxBuildsPerFrame;
		for (uint32_t frame = 0; frame < AccelerationStructures::c_RetryFrames + c_Pace; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().Structures == 200);
		CHECK(fixture.Structures.GetStats().Waiting == 0);
		CHECK(fixture.Device->Submissions.size() == first + c_Pace); // As many a frame as ever
		CHECK(fixture.Device->IsPlacementValid());

		// Removed while it waits for memory: forgotten.
		fixture.Device->MemoryLimit = 0;
		const AccelerationStructureHandle gone = fixture.Request(500'000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(gone) == AccelerationStructureState::Waiting);
		fixture.Structures.Remove(gone);
		const size_t submissions = fixture.Device->Submissions.size();
		fixture.Device->MemoryLimit = ~0ull;
		for (uint32_t frame = 0; frame < AccelerationStructures::c_RetryFrames; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Device->Submissions.size() == submissions);
		CHECK(fixture.Structures.GetStats().Waiting == 0);
	}

	TEST_CASE("Builds that find no memory to work in are tried again with fewer at a time, and compaction goes on")
	{
		Fixture fixture;
		const AccelerationStructureHandle early = fixture.Request(100);
		fixture.Structures.Update();
		const uint64_t address = fixture.Structures.GetAddress(early);
		fixture.FinishGPU();

		// A frame's builds are due, and a few more than half of them may work at once.
		constexpr uint32_t c_Due = AccelerationStructures::c_MaxBuildsPerFrame;
		fixture.Device->ScratchLimit = (c_Due / 2 + 4) * 1000 * FakeDevice::c_ScratchBytesPerTriangle;
		std::vector<AccelerationStructureHandle> handles;
		for (uint32_t index = 0; index < c_Due; index++)
			handles.push_back(fixture.Request(1000));
		fixture.Structures.Update();
		CHECK(fixture.Device->RefusedSubmissions == 1);
		CHECK(fixture.Structures.GetStats().Waiting == c_Due);
		CHECK(fixture.Structures.GetAddress(handles[0]) == 0);
		// The copy that was due in the same frame needs no such memory.
		CHECK(fixture.Structures.GetState(early) == AccelerationStructureState::Compacted);
		CHECK(fixture.Structures.GetAddress(early) != address);
		CHECK(fixture.Device->Submissions.size() == 2);
		// The places of the builds that never ran are free again.
		CHECK(fixture.Structures.GetStats().Structures == 1);
		fixture.FinishGPU();
		CHECK(fixture.Device->Structures.size() == 1);

		for (uint32_t frame = 1; frame < AccelerationStructures::c_RetryFrames; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Device->RefusedSubmissions == 1);
		CHECK(fixture.Structures.GetStats().Waiting == c_Due);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(handles[c_Due / 2 - 1]) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetState(handles[c_Due / 2]) == AccelerationStructureState::Waiting);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().Waiting == 0);
		CHECK(fixture.Device->RefusedSubmissions == 1);
		CHECK(fixture.Device->IsPlacementValid());

		// One that never fits lets the others pass.
		const AccelerationStructureHandle huge = fixture.Request(3'000'000);
		const AccelerationStructureHandle small = fixture.Request(10);
		for (uint32_t frame = 0; frame < AccelerationStructures::c_RetryFrames + 1; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(small) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetState(huge) == AccelerationStructureState::Waiting);
	}

	TEST_CASE("When nothing can be recorded, structures keep their state and go on once something can")
	{
		Fixture fixture;
		const AccelerationStructureHandle built = fixture.Request(1000);
		fixture.Structures.Update();
		const uint64_t address = fixture.Structures.GetAddress(built);
		fixture.FinishGPU();
		fixture.Device->Submits = false;
		const AccelerationStructureHandle waiting = fixture.Request(10);
		for (uint32_t frame = 0; frame < AccelerationStructures::c_RetryFrames; frame++)
			fixture.Structures.Update();
		// The compaction never ran: the structure stands where it was, and does not count as compacted.
		CHECK(fixture.Structures.GetState(built) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetAddress(built) == address);
		CHECK(fixture.Structures.GetStats().Compacted == 0);
		CHECK(fixture.Structures.GetState(waiting) == AccelerationStructureState::Waiting);
		CHECK(fixture.Device->Structures.size() == 1);
		CHECK(fixture.Device->RefusedSubmissions == 2); // The builds' and the copies', in one frame

		fixture.Device->Submits = true;
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(built) == AccelerationStructureState::Compacted);
		CHECK(fixture.Structures.GetAddress(built) != address);
		CHECK(fixture.Structures.GetState(waiting) == AccelerationStructureState::Built);
	}

	TEST_CASE("What the device cannot build fails for good, and the others go on")
	{
		Fixture fixture;
		fixture.Device->Builds = false;
		const AccelerationStructureHandle failed = fixture.Request(1000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(failed) == AccelerationStructureState::Failed);
		CHECK(fixture.Structures.GetAddress(failed) == 0);
		CHECK(fixture.Structures.GetStats().Failed == 1);
		fixture.Device->Builds = true;
		const AccelerationStructureHandle next = fixture.Request(10);
		for (uint32_t frame = 0; frame < AccelerationStructures::c_RetryFrames + 1; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(failed) == AccelerationStructureState::Failed);
		CHECK(fixture.Structures.GetState(next) == AccelerationStructureState::Built);
	}

	TEST_CASE("Structures whose compacted size cannot be read keep the size they have")
	{
		Fixture fixture;
		fixture.Device->SizesReadable = false;
		const AccelerationStructureHandle handle = fixture.Request(1000);
		fixture.Structures.Update();
		const uint64_t address = fixture.Structures.GetAddress(handle);
		fixture.FinishGPU();
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Compacted);
		CHECK(fixture.Structures.GetAddress(handle) == address);
		CHECK(fixture.Structures.GetStats().Compacted == 1);
		CHECK(fixture.Structures.GetStats().StructureBytes == 100'000);
	}

	TEST_CASE("The version changes with every address: built, compacted and removed")
	{
		Fixture fixture;
		uint64_t version = fixture.Structures.GetVersion();
		const auto changed = [&]()
		{
			const uint64_t before = std::exchange(version, fixture.Structures.GetVersion());
			return before != version;
		};
		const AccelerationStructureHandle handle = fixture.Request(1000);
		const AccelerationStructureHandle waiting = fixture.Structures.Request("Gone", [](std::vector<AccelerationGeometry>&) { return false; });
		CHECK_FALSE(changed());
		fixture.Structures.Update();
		CHECK(changed());
		fixture.Structures.Update();
		CHECK_FALSE(changed());
		fixture.FinishGPU();
		fixture.Structures.Update();
		CHECK(changed());
		fixture.Structures.Remove(waiting); // Has no address
		CHECK_FALSE(changed());
		fixture.Structures.Remove(handle);
		CHECK(changed());
	}

	TEST_CASE("A structure compaction hardly shrinks stays where it is")
	{
		Fixture fixture;
		fixture.Device->CompactedBytesPerTriangle = 95;
		const AccelerationStructureHandle handle = fixture.Request(1000);
		fixture.Structures.Update();
		const uint64_t address = fixture.Structures.GetAddress(handle);
		fixture.FinishGPU();
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Compacted);
		CHECK(fixture.Structures.GetAddress(handle) == address);
		CHECK(fixture.Device->Submissions.size() == 1);
	}

	TEST_CASE("What moves is built and refitted in its owner's command list, at one address, and is never compacted")
	{
		Fixture fixture;
		const AccelerationStructureHandle handle = fixture.Structures.AddDynamic("Character");
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Waiting);
		CHECK(fixture.Structures.GetAddress(handle) == 0);
		fixture.Structures.Update();
		CHECK(fixture.Device->Submissions.empty()); // Only its owner builds it
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Waiting);

		const uint64_t version = fixture.Structures.GetVersion();
		// Nothing to refit yet: a build.
		CHECK(fixture.Record({ { handle, 1000, true } }) == std::vector<bool> { true });
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Compacted);
		const uint64_t address = fixture.Structures.GetAddress(handle);
		CHECK(address != 0);
		CHECK(fixture.Structures.GetStats().FrameDynamicBuilds == 1);
		CHECK(fixture.Structures.GetStats().FrameRefits == 0);
		CHECK(fixture.Structures.GetStats().Dynamic == 1);
		CHECK(fixture.Structures.GetStats().Structures == 1);
		CHECK(fixture.Structures.GetStats().Triangles == 1000);
		CHECK(fixture.Structures.GetStats().StructureBytes == 1000 * FakeDevice::c_DynamicBytesPerTriangle);

		for (int frame = 0; frame < 5; frame++)
		{
			fixture.FinishGPU();
			fixture.Structures.Update();
			CHECK(fixture.Record({ { handle, 1000, true } }) == std::vector<bool> { true });
			CHECK(fixture.Structures.GetStats().FrameRefits == 1);
			CHECK(fixture.Structures.GetStats().FrameDynamicBuilds == 0);
		}
		// Built anew where it is, and again with fewer triangles.
		CHECK(fixture.Record({ { handle, 1000, false } }) == std::vector<bool> { true });
		CHECK(fixture.Record({ { handle, 400, false } }) == std::vector<bool> { true });
		CHECK(fixture.Structures.GetAddress(handle) == address);
		CHECK(fixture.Structures.GetStats().Triangles == 400);
		REQUIRE(fixture.Device->Records.size() == 8);
		CHECK_FALSE(fixture.Device->Records[0][0].Refit);
		CHECK(fixture.Device->Records[1][0].Refit);
		CHECK_FALSE(fixture.Device->Records[6][0].Refit);
		// Other triangles than it was built of cannot be refitted.
		CHECK(fixture.Record({ { handle, 500, true } }) == std::vector<bool> { true });
		CHECK_FALSE(fixture.Device->Records[8][0].Refit);
		CHECK(fixture.Structures.GetVersion() == version); // Its owner reads its address every frame

		// More of them than its place holds: another place, and the one the GPU may still trace is held.
		CHECK(fixture.Record({ { handle, 2000, true } }) == std::vector<bool> { true });
		CHECK(fixture.Structures.GetAddress(handle) != address);
		CHECK(fixture.Device->Structures.contains(address));
		fixture.Structures.Update();
		CHECK(fixture.Device->Structures.contains(address));
		fixture.FinishGPU();
		CHECK_FALSE(fixture.Device->Structures.contains(address));
		CHECK(fixture.Device->Submissions.empty());

		const uint64_t last = fixture.Structures.GetAddress(handle);
		fixture.Structures.Remove(handle);
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Invalid);
		CHECK(fixture.Structures.GetStats().Dynamic == 0);
		CHECK(fixture.Device->Structures.contains(last)); // The frame's list may name it
		fixture.Structures.Update();
		fixture.FinishGPU();
		CHECK(fixture.Device->Structures.empty());
		CHECK(fixture.Record({ { handle, 1000, false } }) == std::vector<bool> { false });
		for (uint32_t frame = 0; frame <= AccelerationStructures::c_IdleFrames + 1; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Device->Storages.empty());
		CHECK_FALSE(fixture.Device->OutlivedStorage);
	}

	TEST_CASE("Structures of what moves and of what stands do not disturb each other, and only the first kind is recorded")
	{
		Fixture fixture;
		const AccelerationStructureHandle still = fixture.Request(1000);
		const AccelerationStructureHandle moving = fixture.Structures.AddDynamic("Character");
		CHECK(fixture.Record({ { still, 1000, false }, { moving, 100, false }, { c_InvalidAccelerationStructure, 100, false } })
			== std::vector<bool> { false, true, false });
		fixture.Structures.Update();
		REQUIRE(fixture.Device->Submissions.size() == 1);
		CHECK(fixture.Device->Submissions[0].Triangles == std::vector<uint64_t> { 1000 });
		fixture.FinishGPU();
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetStats().Compacted == 2);
		CHECK(fixture.Structures.GetStats().Triangles == 1100);
		CHECK(fixture.Device->IsPlacementValid());
		// Nothing without triangles is recorded, and what was there stands.
		const size_t records = fixture.Device->Records.size();
		CHECK(fixture.Record({ { moving, 0, false } }) == std::vector<bool> { false });
		CHECK(fixture.Record({}).empty());
		CHECK(fixture.Device->Records.size() == records);
		CHECK(fixture.Structures.GetAddress(moving) != 0);
	}

	TEST_CASE("What moves and finds no memory stays as it was, and is there once there is some")
	{
		Fixture fixture;
		fixture.Device->MemoryLimit = AccelerationStructures::c_BlockBytes;
		const AccelerationStructureHandle first = fixture.Structures.AddDynamic("First");
		const AccelerationStructureHandle second = fixture.Structures.AddDynamic("Second");
		CHECK(fixture.Record({ { first, 100'000, false }, { second, 100'000, false } }) == std::vector<bool> { true, false });
		CHECK(fixture.Structures.GetState(second) == AccelerationStructureState::Waiting);
		// Asked again every frame, the device is not; the first goes on.
		const uint32_t refused = fixture.Device->RefusedStorages;
		for (uint32_t frame = 0; frame < AccelerationStructures::c_RetryFrames - 1; frame++)
		{
			fixture.Structures.Update();
			CHECK(fixture.Record({ { first, 100'000, true }, { second, 100'000, false } }) == std::vector<bool> { true, false });
		}
		CHECK(fixture.Device->RefusedStorages == refused);
		// A character that should grow keeps the structure it has.
		const uint64_t address = fixture.Structures.GetAddress(first);
		CHECK(fixture.Record({ { first, 300'000, false } }) == std::vector<bool> { false });
		CHECK(fixture.Structures.GetAddress(first) == address);
		CHECK(fixture.Structures.GetStats().Triangles == 100'000);
		fixture.Device->MemoryLimit = ~0ull;
		fixture.Structures.Update();
		CHECK(fixture.Record({ { first, 100'000, true }, { second, 100'000, false } }) == std::vector<bool> { true, true });
		CHECK(fixture.Device->IsPlacementValid());
	}

	TEST_CASE("Without memory to refit in nothing is recorded, and structures of before stand until the next try")
	{
		Fixture fixture;
		const AccelerationStructureHandle handle = fixture.Structures.AddDynamic("Character");
		const AccelerationStructureHandle late = fixture.Structures.AddDynamic("Late");
		CHECK(fixture.Record({ { handle, 1000, false } }) == std::vector<bool> { true });
		fixture.Device->ScratchLimit = 1;
		fixture.Structures.Update();
		const size_t placed = fixture.Device->Structures.size();
		CHECK(fixture.Record({ { handle, 1000, true }, { late, 1000, false } }) == std::vector<bool> { false, false });
		CHECK(fixture.Structures.GetAddress(handle) != 0);
		CHECK(fixture.Structures.GetState(late) == AccelerationStructureState::Waiting);
		CHECK(fixture.Structures.GetAddress(late) == 0);
		CHECK(fixture.Device->RefusedSubmissions == 2); // Both, and the refit alone
		CHECK(fixture.Record({ { handle, 1000, true } }) == std::vector<bool> { false });
		CHECK(fixture.Device->RefusedSubmissions == 2);
		fixture.Structures.Update();
		fixture.FinishGPU();
		CHECK(fixture.Device->Structures.size() == placed);
		fixture.Device->ScratchLimit = ~0ull;
		for (uint32_t frame = 0; frame < AccelerationStructures::c_RetryFrames; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Record({ { handle, 1000, true }, { late, 1000, false } }) == std::vector<bool> { true, true });
	}

	TEST_CASE("With little memory to work in the refits go on, and as many builds as it holds")
	{
		Fixture fixture;
		std::vector<AccelerationStructureHandle> handles;
		for (const char* name : { "Old", "Older", "New", "Newer", "Newest", "Last" })
			handles.push_back(fixture.Structures.AddDynamic(name));
		CHECK(fixture.Record({ { handles[0], 1000, false }, { handles[1], 1000, false } }) == std::vector<bool> { true, true });
		// The refits need 4,000 bytes each and the builds 10,000: everything is refused, and half of that holds one build.
		fixture.Device->ScratchLimit = 30'000;
		const std::vector<Fixture::Work> works = { { handles[2], 1000, false }, { handles[3], 1000, false }, { handles[4], 1000, false }, { handles[5], 1000, false },
			{ handles[0], 1000, true }, { handles[1], 1000, true } };
		fixture.Structures.Update();
		const size_t placed = fixture.Device->Structures.size();
		CHECK(fixture.Record(works) == std::vector<bool> { true, false, false, false, true, true });
		CHECK(fixture.Device->RefusedSubmissions == 1);
		CHECK(fixture.Structures.GetStats().FrameRefits == 2);
		CHECK(fixture.Structures.GetState(handles[3]) == AccelerationStructureState::Waiting);
		CHECK(fixture.Device->Structures.size() == placed + 1); // The others' places are not kept
		// Another build fits beside the refits in the next frame, and then no more: the device is not asked meanwhile.
		const auto isDone = [&]()
		{
			std::vector<Fixture::Work> later;
			for (const AccelerationStructureHandle handle : handles)
				later.push_back({ handle, 1000, true });
			return fixture.Record(later);
		};
		fixture.Structures.Update();
		CHECK(isDone() == std::vector<bool> { true, true, true, true, false, false });
		fixture.Structures.Update();
		CHECK(isDone() == std::vector<bool> { true, true, true, true, false, false });
		CHECK(fixture.Device->RefusedSubmissions == 1);
		fixture.Device->ScratchLimit = ~0ull;
		for (uint32_t frame = 0; frame < AccelerationStructures::c_RetryFrames; frame++)
			fixture.Structures.Update();
		CHECK(isDone() == std::vector<bool>(6, true));
		CHECK(fixture.Device->IsPlacementValid());
	}

	TEST_CASE("Memory to build in stays while something moves, and shrinks to what that needs after many were built at once")
	{
		Fixture fixture;
		const AccelerationStructureHandle burst = fixture.Structures.AddDynamic("Burst");
		const AccelerationStructureHandle walker = fixture.Structures.AddDynamic("Walker");
		CHECK(fixture.Record({ { burst, 1'000'000, false }, { walker, 100'000, false } }) == std::vector<bool> { true, true });
		const uint64_t largest = fixture.Device->ScratchBytes;
		CHECK(largest == 1'100'000 * FakeDevice::c_ScratchBytesPerTriangle);
		uint32_t made = 0; // How often the memory was made anew
		for (uint32_t frame = 0; frame < 6 * AccelerationStructures::c_IdleFrames; frame++)
		{
			fixture.Structures.Update();
			const uint64_t before = fixture.Device->ScratchBytes;
			CHECK(fixture.Record({ { walker, 100'000, true } }) == std::vector<bool> { true });
			made += fixture.Device->ScratchBytes != before ? 1 : 0;
		}
		CHECK(fixture.Device->ScratchBytes == 100'000 * FakeDevice::c_RefitScratchBytesPerTriangle);
		CHECK(made == 1);
		// Once nothing moves it goes, too.
		for (uint32_t frame = 0; frame <= AccelerationStructures::c_IdleFrames + 1; frame++)
			fixture.Structures.Update();
		CHECK(fixture.Device->ScratchBytes == 0);
	}

	TEST_CASE("What the device cannot build of what moves fails for good")
	{
		Fixture fixture;
		const AccelerationStructureHandle handle = fixture.Structures.AddDynamic("Character");
		fixture.Device->Builds = false;
		CHECK(fixture.Record({ { handle, 1000, false } }) == std::vector<bool> { false });
		CHECK(fixture.Structures.GetState(handle) == AccelerationStructureState::Failed);
		CHECK(fixture.Structures.GetStats().Failed == 1);
		fixture.Device->Builds = true;
		CHECK(fixture.Record({ { handle, 1000, false } }) == std::vector<bool> { false });
		CHECK(fixture.Device->Records.empty());
	}
}
