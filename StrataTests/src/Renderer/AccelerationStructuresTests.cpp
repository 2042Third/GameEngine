#include <doctest/doctest.h>

#include "Renderer/FakeAccelerationStructures.h"
#include "Strata/Renderer/AccelerationStructures.h"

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
		fixture.Structures.Update();
		fixture.Structures.Update();
		CHECK(fixture.Device->Storages.size() == 2);
		CHECK(fixture.Structures.GetStats().HeldBytes == 2 * AccelerationStructures::c_BlockBytes);
		CHECK(fixture.Device->IsPlacementValid());

		const AccelerationStructureHandle large = fixture.Request(500'000); // 50 MB
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(large) == AccelerationStructureState::Built);
		CHECK(fixture.Device->Storages.size() == 3);
		CHECK(fixture.Structures.GetStats().HeldBytes == 2 * AccelerationStructures::c_BlockBytes + 50'000'128);

		// Compacted (9 MB and 15 MB: two blocks), the first places stand empty and go after a while, the scratch memory with them.
		fixture.FinishGPU();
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

	TEST_CASE("Without memory or without a command list a structure fails, and the others go on")
	{
		Fixture fixture;
		fixture.Device->MemoryLimit = AccelerationStructures::c_BlockBytes;
		const AccelerationStructureHandle fits = fixture.Request(1000);
		const AccelerationStructureHandle tooLarge = fixture.Request(500'000);
		const AccelerationStructureHandle after = fixture.Request(2000);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(fits) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetState(tooLarge) == AccelerationStructureState::Failed);
		CHECK(fixture.Structures.GetAddress(tooLarge) == 0);
		CHECK(fixture.Structures.GetState(after) == AccelerationStructureState::Built);
		CHECK(fixture.Structures.GetStats().Failed == 1);

		// No memory for the compacted ones: they stay as built, usable, and are not asked about again.
		const uint64_t address = fixture.Structures.GetAddress(fits);
		fixture.FinishGPU();
		fixture.Structures.Update();
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetAddress(fits) == address);
		CHECK(fixture.Structures.GetState(fits) == AccelerationStructureState::Compacted);
		CHECK(fixture.Device->Submissions.size() == 1);

		fixture.Device->Submits = false;
		const AccelerationStructureHandle unrecorded = fixture.Request(10);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(unrecorded) == AccelerationStructureState::Failed);
		CHECK(fixture.Structures.GetAddress(unrecorded) == 0);
		CHECK(fixture.Device->Structures.size() == 2);
		fixture.Device->Submits = true;
		const AccelerationStructureHandle recovered = fixture.Request(10);
		fixture.Structures.Update();
		CHECK(fixture.Structures.GetState(recovered) == AccelerationStructureState::Built);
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
}
