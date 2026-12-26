#include <doctest/doctest.h>

#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Core/FrameProfiler.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/GPUUploadQueue.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/StagingPool.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// Distinct bytes for an allocation's units: what it holds where.
	std::vector<uint8_t> MakePattern(uint32_t seed, uint64_t bytes)
	{
		std::vector<uint8_t> pattern(bytes);
		for (uint64_t index = 0; index < bytes; index++)
			pattern[index] = static_cast<uint8_t>((seed * 131 + index * 7) & 0xFF);
		return pattern;
	}

	struct Filled
	{
		GeometryHandle Handle = c_InvalidGeometry;
		std::vector<uint8_t> Positions;
		std::vector<uint8_t> Indices;
	};

	// Allocates static geometry of `vertices` and `indices` units and writes patterns into its positions and indices.
	Filled AllocateFilled(GPUContext& gpu, GeometryPool& pool, uint32_t seed, uint32_t vertices, uint32_t indices)
	{
		Filled filled;
		const GeometryPool::AllocateResult result = pool.Allocate(GeometryArena::Static, vertices, indices, 0);
		REQUIRE(result.Handle != c_InvalidGeometry);
		filled.Handle = result.Handle;
		const GeometryAllocation* allocation = pool.Find(result.Handle);
		REQUIRE(allocation);
		filled.Positions = MakePattern(seed, uint64_t(allocation->VertexCount) * GeometryPool::c_PositionStride);
		filled.Indices = MakePattern(seed + 1000, uint64_t(allocation->IndexCount) * GeometryPool::c_IndexStride);
		nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
		commandList->open();
		commandList->writeBuffer(pool.GetPositionBuffer(GeometryArena::Static), filled.Positions.data(), filled.Positions.size(),
			uint64_t(allocation->FirstVertex) * GeometryPool::c_PositionStride);
		commandList->writeBuffer(pool.GetIndexBuffer(), filled.Indices.data(), filled.Indices.size(), uint64_t(allocation->FirstIndex) * GeometryPool::c_IndexStride);
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));
		pool.SetUploading(result.Handle, false);
		return filled;
	}

	// Whether the pool holds the allocation's patterns where its table says it is now.
	bool HoldsPattern(GPUContext& gpu, const GeometryPool& pool, const Filled& filled)
	{
		const GeometryAllocation* allocation = pool.Find(filled.Handle);
		if (!allocation)
			return false;
		const std::vector<uint8_t> positions = ReadBufferRange(gpu, pool.GetPositionBuffer(GeometryArena::Static),
			uint64_t(allocation->FirstVertex) * GeometryPool::c_PositionStride, filled.Positions.size());
		const std::vector<uint8_t> indices = ReadBufferRange(gpu, pool.GetIndexBuffer(), uint64_t(allocation->FirstIndex) * GeometryPool::c_IndexStride,
			filled.Indices.size());
		return positions == filled.Positions && indices == filled.Indices;
	}

	// A layout of submeshes and levels for SetLayout: per submesh its base vertex and its levels' (index offset, count); each
	// submesh's UV density is made from its base vertex, so the tables tell submeshes apart.
	struct TestLayout
	{
		std::vector<RenderData::GeometrySubmesh> Submeshes;
		std::vector<RenderData::GeometryLOD> LODs;

		void AddSubmesh(uint32_t baseVertex, std::initializer_list<std::pair<uint32_t, uint32_t>> levels)
		{
			Submeshes.push_back(RenderData::GeometrySubmesh { baseVertex, static_cast<uint32_t>(LODs.size()), static_cast<uint32_t>(levels.size()), 0,
				glm::vec4(0.5f + static_cast<float>(baseVertex), 1.0f, 2.0f, 0.0f) });
			for (const auto& [offset, count] : levels)
				LODs.push_back(RenderData::GeometryLOD { offset, count, baseVertex, 0 });
		}
	};

	template<typename Record>
	std::vector<Record> ReadTable(GPUContext& gpu, nvrhi::IBuffer* buffer)
	{
		REQUIRE(buffer);
		const std::vector<uint8_t> bytes = ReadBufferRange(gpu, buffer, 0, buffer->getDesc().byteSize);
		std::vector<Record> records(bytes.size() / sizeof(Record));
		std::memcpy(records.data(), bytes.data(), records.size() * sizeof(Record));
		return records;
	}

	// Uploads the pool's tables and checks that the GPU's copies give each handle its place and layout.
	void CheckTables(GPUContext& gpu, GeometryPool& pool, const std::map<GeometryHandle, TestLayout>& layouts)
	{
		nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
		commandList->open();
		REQUIRE(pool.RecordTableUploads(commandList));
		commandList->close();
		REQUIRE(gpu.ExecuteAndWait(commandList));
		const std::vector<RenderData::GeometryEntry> entries = ReadTable<RenderData::GeometryEntry>(gpu, pool.GetEntryBuffer());
		const std::vector<RenderData::GeometrySubmesh> submeshes = ReadTable<RenderData::GeometrySubmesh>(gpu, pool.GetSubmeshBuffer());
		const std::vector<RenderData::GeometryLOD> lods = ReadTable<RenderData::GeometryLOD>(gpu, pool.GetLODBuffer());
		CHECK(lods.size() >= pool.GetLODCapacity());
		for (const auto& [handle, layout] : layouts)
		{
			CAPTURE(handle);
			REQUIRE(handle < entries.size());
			const RenderData::GeometryEntry& entry = entries[handle];
			const GeometryAllocation* allocation = pool.Find(handle);
			if (!allocation)
			{
				// Freed: nothing to draw.
				CHECK(entry.SubmeshCount == 0);
				continue;
			}
			CHECK(entry.FirstVertex == allocation->FirstVertex);
			CHECK(entry.FirstIndex == allocation->FirstIndex);
			REQUIRE(entry.SubmeshCount == layout.Submeshes.size());
			for (uint32_t index = 0; index < entry.SubmeshCount; index++)
			{
				REQUIRE(entry.FirstSubmesh + index < submeshes.size());
				const RenderData::GeometrySubmesh& submesh = submeshes[entry.FirstSubmesh + index];
				const RenderData::GeometrySubmesh& expected = layout.Submeshes[index];
				CHECK(submesh.BaseVertex == expected.BaseVertex);
				CHECK(submesh.UVDensity == expected.UVDensity);
				REQUIRE(submesh.LODCount == expected.LODCount);
				for (uint32_t level = 0; level < submesh.LODCount; level++)
				{
					REQUIRE(submesh.FirstLOD + level < lods.size());
					const RenderData::GeometryLOD& lod = lods[submesh.FirstLOD + level];
					const RenderData::GeometryLOD& expectedLOD = layout.LODs[expected.FirstLOD + level];
					CHECK(lod.IndexOffset == expectedLOD.IndexOffset);
					CHECK(lod.IndexCount == expectedLOD.IndexCount);
					CHECK(lod.BaseVertex == expectedLOD.BaseVertex);
					CHECK(lod.Mesh == handle);
				}
			}
		}
	}

	// Whether a boundary of the memory's blocks lies in the middle of the attributes of a mesh at `firstVertex`, within the half
	// vertex that whole vertices allow.
	bool IsPlacedInMiddle(uint32_t firstVertex, uint32_t vertices)
	{
		const uint64_t middle = uint64_t(firstVertex) * GeometryPool::c_AttributeStride + uint64_t(vertices) * GeometryPool::c_AttributeStride / 2;
		const uint64_t inBlock = middle % GeometryPool::c_MemoryBlockBytes;
		return std::min(inBlock, GeometryPool::c_MemoryBlockBytes - inBlock) <= GeometryPool::c_AttributeStride / 2;
	}

	GeometryPool::Specification SmallPool()
	{
		GeometryPool::Specification specification;
		specification.StaticVertices = 256;
		specification.SkinnedVertices = 64;
		specification.Indices = 1024;
		return specification;
	}

}

TEST_SUITE("Renderer.GeometryPool")
{
	TEST_CASE("Small meshes are placed with their attributes in two of the memory's blocks")
	{
		// Very many instances of a cube whose attributes lie in one block of 1 KiB took the GPU 1.8 times as long as with half of
		// them in each of two (100,000 cubes: 1.55 ms a frame instead of 1.0).
		// Every start a range can have, through more than a period of the blocks (256 vertices are 9 blocks).
		for (uint32_t start = 0; start <= 1024; start += GeometryPool::c_VertexGranularity)
		{
			CAPTURE(start);
			for (const uint32_t vertices : { 15u, 24u, 32u, 42u })
			{
				CAPTURE(vertices);
				const uint32_t first = GeometryPool::PlaceVertices(start, vertices);
				CHECK(first >= start);
				CHECK(first - start <= GeometryPool::c_MaxPlacingVertices);
				CHECK(IsPlacedInMiddle(first, vertices));
			}
			// Half a block or less is served as fast anywhere, and larger meshes fill a block in every place.
			for (const uint32_t vertices : { 0u, 1u, 4u, 14u, 43u, 100u, 100000u })
				CHECK(GeometryPool::PlaceVertices(start, vertices) == start);
		}
	}
}

TEST_SUITE("GPU.Renderer.GeometryPool")
{
	TEST_CASE("Freed ranges are reused only once the GPU finished the work submitted before they were freed")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<GeometryPool> pool = GeometryPool::Create(gpu.GetNvrhiDevice(), SmallPool());
		REQUIRE(pool);
		const GeometryPool::AllocateResult first = pool->Allocate(GeometryArena::Static, 100, 300, 0);
		REQUIRE(first.Handle != c_InvalidGeometry);
		const GeometryAllocation firstPlace = *pool->Find(first.Handle);
		CHECK(firstPlace.VertexCount == 112); // Rounded to the granularity
		CHECK(firstPlace.IndexCount == 320);
		CHECK(pool->GetStats().Allocations == 1);
		CHECK(pool->GetStats().UsedBytes == GeometryPool::GetAllocationBytes(GeometryArena::Static, 100, 300));

		// Freed (from any thread): its ranges stay taken until a frame saw the GPU finish what was submitted before.
		pool->Free(first.Handle);
		CHECK(pool->Find(first.Handle) != nullptr);
		const GeometryPool::AllocateResult second = pool->Allocate(GeometryArena::Static, 100, 300, 0);
		REQUIRE(second.Handle != c_InvalidGeometry);
		CHECK(pool->Find(second.Handle)->FirstVertex != firstPlace.FirstVertex);
		pool->Free(second.Handle);

		// A frame with work in flight queues the frees behind it; once it completed, the ranges return.
		nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
		commandList->open();
		commandList->clearBufferUInt(pool->GetIndexBuffer(), 0);
		commandList->close();
		gpu.GetNvrhiDevice()->executeCommandList(commandList);
		pool->BeginFrame();
		gpu.GetDevice().WaitForIdle();
		pool->BeginFrame();
		CHECK(pool->Find(first.Handle) == nullptr);
		CHECK(pool->GetStats().Allocations == 0);
		CHECK(pool->GetStats().PendingFrees == 0);
		// The handle and the ranges are reused.
		const GeometryPool::AllocateResult third = pool->Allocate(GeometryArena::Static, 100, 300, 0);
		REQUIRE(third.Handle != c_InvalidGeometry);
		CHECK(pool->Find(third.Handle)->FirstVertex == firstPlace.FirstVertex);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The pool grows by a GPU copy that keeps what it holds")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<GeometryPool> pool = GeometryPool::Create(gpu.GetNvrhiDevice(), SmallPool());
		REQUIRE(pool);
		std::vector<Filled> filled;
		for (uint32_t index = 0; index < 3; index++)
			filled.push_back(AllocateFilled(gpu, *pool, index, 60, 200));
		const uint64_t version = pool->GetBufferVersion();
		nvrhi::IBuffer* oldPositions = pool->GetPositionBuffer(GeometryArena::Static);

		// Too large for the rest: outside an upload batch that wrote into the buffers, it grows at once.
		const GeometryPool::AllocateResult large = pool->Allocate(GeometryArena::Static, 1000, 4000, 0);
		REQUIRE(large.Handle != c_InvalidGeometry);
		CHECK(pool->GetBufferVersion() > version);
		CHECK(pool->GetPositionBuffer(GeometryArena::Static) != oldPositions);
		CHECK(pool->GetVertexCapacity(GeometryArena::Static) >= 1000 + 3 * 64);
		CHECK(pool->GetIndexCapacity() >= 4000 + 3 * 256);
		CHECK(pool->GetStats().Growths >= 1);
		gpu.GetDevice().WaitForIdle();
		for (const Filled& entry : filled)
			CHECK(HoldsPattern(gpu, *pool, entry));

		// Under an upload batch that wrote into the buffers it waits for the next frame (the batch's copies target the
		// current buffers).
		pool->NoteUploadWrite(42);
		const GeometryPool::AllocateResult later = pool->Allocate(GeometryArena::Static, 100000, 10, 42);
		CHECK(later.Handle == c_InvalidGeometry);
		CHECK(later.Retry);
		pool->BeginFrame();
		CHECK(pool->GetVertexCapacity(GeometryArena::Static) >= 100000);
		CHECK(pool->Allocate(GeometryArena::Static, 100000, 10, 43).Handle != c_InvalidGeometry);
		// Ranges no upload writes never grow it under the frame that is being recorded.
		const uint64_t grown = pool->GetBufferVersion();
		const uint32_t capacity = pool->GetVertexCapacity(GeometryArena::Static);
		const GeometryPool::AllocateResult written = pool->Allocate(GeometryArena::Static, capacity, 1, GeometryPool::c_NextFrame);
		CHECK(written.Handle == c_InvalidGeometry);
		CHECK(written.Retry);
		CHECK(pool->GetBufferVersion() == grown);
		CHECK(pool->GetVertexCapacity(GeometryArena::Static) == capacity);
		pool->BeginFrame();
		CHECK(pool->GetBufferVersion() > grown);
		CHECK(pool->Allocate(GeometryArena::Static, capacity, 1, GeometryPool::c_NextFrame).Handle != c_InvalidGeometry);
		// Larger than any buffer the pool makes: never.
		const GeometryPool::AllocateResult never = pool->Allocate(GeometryArena::Static, 0xFFFFFFF0u, 10, 0);
		CHECK(never.Handle == c_InvalidGeometry);
		CHECK_FALSE(never.Retry);
		gpu.GetDevice().WaitForIdle();
		for (const Filled& entry : filled)
			CHECK(HoldsPattern(gpu, *pool, entry));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The pool grows at once under an upload batch whose command list is open")
	{
		// A batch opens its graphics command list with its first upload (a texture's, say) and keeps it open while the
		// frame's assets finalize; a mesh finalized after it may need the pool to grow before the batch wrote into the pool's
		// buffers. NVRHI lets one immediate command list be open at a time: the growth's copies must run all the same.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const Ref<GeometryPool> pool = GeometryPool::Create(gpu.GetNvrhiDevice(), SmallPool());
		REQUIRE(pool);
		std::vector<Filled> filled;
		for (uint32_t index = 0; index < 3; index++)
			filled.push_back(AllocateFilled(gpu, *pool, index, 60, 200));
		const uint64_t version = pool->GetBufferVersion();
		nvrhi::TextureDesc desc;
		desc.width = 4;
		desc.height = 4;
		desc.format = nvrhi::Format::RGBA8_UNORM;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.debugName = "BatchSource";
		const nvrhi::TextureHandle source = gpu.GetNvrhiDevice()->createTexture(desc);
		desc.debugName = "BatchDestination";
		const nvrhi::TextureHandle destination = gpu.GetNvrhiDevice()->createTexture(desc);
		REQUIRE(source);
		REQUIRE(destination);
		{
			StagingPool staging(gpu.GetNvrhiDevice());
			GPUUploadQueue queue(gpu.GetDevice(), staging);
			queue.BeginBatch();
			// The batch's first recording opens its graphics command list, as a texture's upload step does.
			queue.CopyTextureLevels(destination, 0, source, 0, 1);
			const GeometryPool::AllocateResult large = pool->Allocate(GeometryArena::Static, 1000, 4000, queue.GetOpenBatch());
			CHECK(large.Handle != c_InvalidGeometry);
			CHECK(pool->GetBufferVersion() > version);
			queue.SubmitBatch();
			gpu.GetDevice().WaitForIdle();
		}
		for (const Filled& entry : filled)
			CHECK(HoldsPattern(gpu, *pool, entry));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The frame's GPU times hold the pool's growth under an upload batch whose command list is open")
	{
		// The batch's graphics list is the frame's first timed list (its first upload opened it) and executes last; the
		// growth's timed list executes at once, ahead of it. Every slot of the renderer's profiler was written before, so a
		// write into one before its reset ran is what the validation layer reports, and the frame's times would be lost.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		GPUProfiler& gpuProfiler = Renderer::GetGPUProfiler();
		if (!gpuProfiler.IsEnabled())
		{
			MESSAGE("skipped: no timestamps");
			return;
		}
		FrameProfiler& profiler = FrameProfiler::Get();
		profiler.Reset();
		nvrhi::TextureDesc desc;
		desc.width = 4;
		desc.height = 4;
		desc.format = nvrhi::Format::RGBA8_UNORM;
		desc.initialState = nvrhi::ResourceStates::ShaderResource;
		desc.keepInitialState = true;
		desc.debugName = "BatchSource";
		const nvrhi::TextureHandle source = gpu.GetNvrhiDevice()->createTexture(desc);
		desc.debugName = "BatchDestination";
		const nvrhi::TextureHandle destination = gpu.GetNvrhiDevice()->createTexture(desc);
		REQUIRE(source);
		REQUIRE(destination);
		StagingPool staging(gpu.GetNvrhiDevice());
		GPUUploadQueue queue(gpu.GetDevice(), staging);
		const auto runFrame = [&](const std::function<void()>& work)
		{
			profiler.BeginFrame();
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			work();
			gpu.GetDevice().EndFrame();
			profiler.EndFrame(0.001);
		};
		const auto uploadBatch = [&]()
		{
			queue.BeginBatch();
			queue.CopyTextureLevels(destination, 0, source, 0, 1);
			queue.SubmitBatch();
		};
		for (uint32_t frame = 0; frame < 2 * gpuProfiler.GetSlotCount(); frame++)
			runFrame(uploadBatch);
		const uint64_t dropped = gpuProfiler.GetStats().DroppedFrames;

		const Ref<GeometryPool> pool = GeometryPool::Create(gpu.GetNvrhiDevice(), SmallPool());
		REQUIRE(pool);
		uint64_t grown = 0;
		runFrame([&]()
		{
			grown = profiler.GetTotalFrameCount();
			queue.BeginBatch();
			queue.CopyTextureLevels(destination, 0, source, 0, 1);
			const uint64_t version = pool->GetBufferVersion();
			CHECK(pool->Allocate(GeometryArena::Static, 1000, 4000, queue.GetOpenBatch()).Handle != c_InvalidGeometry);
			CHECK(pool->GetBufferVersion() > version);
			queue.SubmitBatch();
		});
		// The frames after it bring its GPU times.
		for (uint32_t frame = 0; frame < gpuProfiler.GetSlotCount(); frame++)
			runFrame([]() {});
		gpu.GetDevice().WaitForIdle();
		gpuProfiler.Resolve(true);
		const FrameSample sample = profiler.GetFrame(static_cast<uint32_t>(profiler.GetTotalFrameCount() - 1 - grown));
		REQUIRE(sample.Index == grown);
		CHECK(sample.HasGPU);
		CHECK(sample.GPUStageMs[RendererGPUStages::Get().Uploads] > 0.0f);
		CHECK(gpuProfiler.GetStats().DroppedFrames == dropped);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Compaction moves geometry by GPU copies, its table follows, and uploads in progress stay")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		GeometryPool::Specification specification = SmallPool();
		specification.StaticVertices = 1024;
		specification.Indices = 4096;
		const Ref<GeometryPool> pool = GeometryPool::Create(gpu.GetNvrhiDevice(), specification);
		REQUIRE(pool);
		std::vector<Filled> filled;
		for (uint32_t index = 0; index < 12; index++)
			filled.push_back(AllocateFilled(gpu, *pool, index, 48 + index * 8, 160 + index * 16));
		// Every other one goes; the last stays "uploading", which pins it.
		std::vector<Filled> kept;
		for (uint32_t index = 0; index < filled.size(); index++)
		{
			if (index % 2 == 0)
				pool->Free(filled[index].Handle);
			else
				kept.push_back(filled[index]);
		}
		pool->SetUploading(kept.back().Handle, true);
		const GeometryAllocation pinned = *pool->Find(kept.back().Handle);
		std::map<GeometryHandle, GeometryAllocation> before;
		for (const Filled& entry : kept)
			before[entry.Handle] = *pool->Find(entry.Handle);
		// The frees return once the GPU is done; the frame then compacts the fragmented arena within its budget, and
		// Compact finishes the job in calls bounded by the bytes given.
		gpu.GetDevice().WaitForIdle();
		pool->BeginFrame();
		pool->BeginFrame();
		REQUIRE(pool->GetStats().Allocations == kept.size());
		int calls = 0;
		while (pool->Compact(512))
			REQUIRE(++calls < 1000);
		CHECK(pool->GetStats().Moves > 0);
		CHECK(pool->GetStats().MovedBytes > 0);
		gpu.GetDevice().WaitForIdle();
		bool anyMoved = false;
		for (const Filled& entry : kept)
		{
			const GeometryAllocation now = *pool->Find(entry.Handle);
			anyMoved = anyMoved || now.FirstVertex != before[entry.Handle].FirstVertex || now.FirstIndex != before[entry.Handle].FirstIndex;
			CHECK(HoldsPattern(gpu, *pool, entry));
		}
		CHECK(anyMoved);
		CHECK(*pool->Find(kept.back().Handle) == pinned);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Small meshes keep their vertices and their place in the memory's blocks through compaction")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		GeometryPool::Specification specification = SmallPool();
		specification.StaticVertices = 2048;
		specification.SkinnedVertices = 2048;
		specification.Indices = 4096;
		const Ref<GeometryPool> pool = GeometryPool::Create(gpu.GetNvrhiDevice(), specification);
		REQUIRE(pool);
		struct SmallMesh
		{
			GeometryHandle Handle = c_InvalidGeometry;
			uint32_t Vertices = 0;
			uint32_t Seed = 0;
		};
		struct Stream
		{
			nvrhi::IBuffer* Buffer = nullptr;
			uint32_t Stride = 0;
			uint32_t Seed = 0;
		};
		const auto streams = [&](GeometryArena arena)
		{
			std::vector<Stream> result = { { pool->GetPositionBuffer(arena), GeometryPool::c_PositionStride, 0 }, { pool->GetAttributeBuffer(arena), GeometryPool::c_AttributeStride, 100 } };
			if (arena == GeometryArena::Skinned)
				result.push_back({ pool->GetSkinBuffer(), GeometryPool::c_SkinStride, 200 });
			return result;
		};
		for (const GeometryArena arena : { GeometryArena::Static, GeometryArena::Skinned })
		{
			CAPTURE(static_cast<int>(arena));
			const uint64_t used = pool->GetStats().UsedBytes;
			uint64_t expected = 0;
			std::vector<SmallMesh> meshes;
			const auto isWhole = [&](const SmallMesh& mesh)
			{
				const GeometryAllocation& place = *pool->Find(mesh.Handle);
				for (const Stream& stream : streams(arena))
				{
					const uint64_t bytes = uint64_t(mesh.Vertices) * stream.Stride;
					if (ReadBufferRange(gpu, stream.Buffer, uint64_t(place.FirstVertex) * stream.Stride, bytes) != MakePattern(mesh.Seed + stream.Seed, bytes))
						return false;
				}
				return true;
			};
			for (uint32_t index = 0; index < 16; index++)
			{
				const uint32_t vertices = std::array { 24u, 16u, 100u, 32u, 4u, 40u, 24u }[index % 7];
				REQUIRE(pool->HasRoomFor(arena, vertices, 36));
				const SmallMesh mesh { pool->Allocate(arena, vertices, 36, 0).Handle, vertices, index };
				REQUIRE(mesh.Handle != c_InvalidGeometry);
				const GeometryAllocation& place = *pool->Find(mesh.Handle);
				CHECK(place.VertexCount >= vertices);
				if (vertices > 14 && vertices < 43)
					CHECK(IsPlacedInMiddle(place.FirstVertex, vertices));
				expected += GeometryPool::GetAllocationBytes(arena, vertices, 36);
				nvrhi::CommandListHandle commandList = gpu.GetNvrhiDevice()->createCommandList();
				commandList->open();
				for (const Stream& stream : streams(arena))
				{
					const std::vector<uint8_t> pattern = MakePattern(index + stream.Seed, uint64_t(vertices) * stream.Stride);
					commandList->writeBuffer(stream.Buffer, pattern.data(), pattern.size(), uint64_t(place.FirstVertex) * stream.Stride);
				}
				commandList->close();
				REQUIRE(gpu.ExecuteAndWait(commandList));
				pool->SetUploading(mesh.Handle, false);
				meshes.push_back(mesh);
			}
			// What a mesh counts is what its range takes, and no mesh's vertices lie in another's.
			CHECK(pool->GetStats().UsedBytes - used == expected);
			for (const SmallMesh& mesh : meshes)
				CHECK(isWhole(mesh));

			// A mesh moved alone lies in another range of its size, whole and placed; the range it left is free.
			for (const uint32_t index : { 0u, 2u, 5u })
			{
				const GeometryAllocation from = *pool->Find(meshes[index].Handle);
				const uint64_t taken = pool->GetStats().UsedBytes;
				CHECK(pool->MoveVertices(meshes[index].Handle));
				const GeometryAllocation& to = *pool->Find(meshes[index].Handle);
				CHECK((to.FirstVertex >= from.FirstVertex + from.VertexCount || to.FirstVertex + to.VertexCount <= from.FirstVertex));
				CHECK(to.FirstIndex == from.FirstIndex);
				CHECK(pool->GetStats().UsedBytes == taken);
				if (meshes[index].Vertices < 43)
					CHECK(IsPlacedInMiddle(to.FirstVertex, meshes[index].Vertices));
			}
			// Moved again and again it does not come back to a place while others are free: every attempt of a perf check draws it
			// at a place of its own.
			std::vector<uint32_t> places = { pool->Find(meshes[0].Handle)->FirstVertex };
			for (uint32_t move = 0; move < 5; move++)
			{
				CHECK(pool->MoveVertices(meshes[0].Handle));
				const uint32_t first = pool->Find(meshes[0].Handle)->FirstVertex;
				CHECK(std::find(places.begin(), places.end(), first) == places.end());
				CHECK(IsPlacedInMiddle(first, meshes[0].Vertices));
				places.push_back(first);
			}
			for (const SmallMesh& mesh : meshes)
				CHECK(isWhole(mesh));
			pool->SetUploading(meshes[0].Handle, true);
			CHECK_FALSE(pool->MoveVertices(meshes[0].Handle));
			pool->SetUploading(meshes[0].Handle, false);
			CHECK_FALSE(pool->MoveVertices(c_InvalidGeometry));

			// Every third one goes; compaction moves others down by distances that are no whole number of blocks.
			std::vector<SmallMesh> kept;
			std::map<GeometryHandle, uint32_t> before;
			for (uint32_t index = 0; index < meshes.size(); index++)
			{
				if (index % 3 == 0)
				{
					pool->Free(meshes[index].Handle);
					continue;
				}
				kept.push_back(meshes[index]);
				before[meshes[index].Handle] = pool->Find(meshes[index].Handle)->FirstVertex;
			}
			gpu.GetDevice().WaitForIdle();
			pool->BeginFrame();
			pool->BeginFrame();
			int calls = 0;
			while (pool->Compact(512))
				REQUIRE(++calls < 1000);
			gpu.GetDevice().WaitForIdle();
			uint32_t movedSmall = 0;
			for (const SmallMesh& mesh : kept)
			{
				CAPTURE(mesh.Seed);
				const GeometryAllocation& place = *pool->Find(mesh.Handle);
				CHECK(place.VertexCount >= mesh.Vertices);
				CHECK(isWhole(mesh));
				if (mesh.Vertices > 14 && mesh.Vertices < 43)
				{
					CHECK(IsPlacedInMiddle(place.FirstVertex, mesh.Vertices));
					movedSmall += (place.FirstVertex - before[mesh.Handle]) % 256 != 0 ? 1u : 0u;
				}
			}
			CHECK(movedSmall > 0);
			// Their ranges come back whole.
			for (const SmallMesh& mesh : kept)
				pool->Free(mesh.Handle);
			gpu.GetDevice().WaitForIdle();
			pool->BeginFrame();
			pool->BeginFrame();
			CHECK(pool->GetStats().UsedBytes == used);
			CHECK(pool->GetStats().Allocations == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Culling's tables give each handle its place, submeshes and levels, and follow frees and compaction")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		GeometryPool::Specification specification = SmallPool();
		specification.StaticVertices = 1024;
		specification.Indices = 4096;
		const Ref<GeometryPool> pool = GeometryPool::Create(gpu.GetNvrhiDevice(), specification);
		REQUIRE(pool);

		std::map<GeometryHandle, TestLayout> layouts;
		std::vector<Filled> filled;
		for (uint32_t index = 0; index < 6; index++)
		{
			filled.push_back(AllocateFilled(gpu, *pool, index, 64 + index * 8, 192 + index * 24));
			TestLayout layout;
			layout.AddSubmesh(0, { { 0, 96 }, { 96, 48 }, { 144, 24 } });
			if (index % 2 == 1)
				layout.AddSubmesh(40, { { 168, 24 } });
			REQUIRE(pool->SetLayout(filled.back().Handle, layout.Submeshes, layout.LODs));
			layouts[filled.back().Handle] = layout;
		}
		CHECK(pool->GetLODCapacity() >= 3 * 6 + 3);
		CheckTables(gpu, *pool, layouts);
		// A handle that does not exist has no layout to set.
		TestLayout unused;
		unused.AddSubmesh(0, { { 0, 3 } });
		CHECK_FALSE(pool->SetLayout(c_InvalidGeometry, unused.Submeshes, unused.LODs));
		CHECK_FALSE(pool->SetLayout(1000, unused.Submeshes, unused.LODs));

		// A new layout replaces the handle's earlier one.
		TestLayout replaced;
		replaced.AddSubmesh(8, { { 0, 30 }, { 30, 12 } });
		REQUIRE(pool->SetLayout(filled[2].Handle, replaced.Submeshes, replaced.LODs));
		layouts[filled[2].Handle] = replaced;
		CheckTables(gpu, *pool, layouts);

		// Every other allocation is freed: once the GPU is done, their entries hold nothing to draw, and compaction moves the
		// others, whose entries follow.
		for (uint32_t index = 0; index < filled.size(); index += 2)
			pool->Free(filled[index].Handle);
		gpu.GetDevice().WaitForIdle();
		pool->BeginFrame();
		pool->BeginFrame();
		while (pool->Compact(256))
		{
		}
		CHECK(pool->GetStats().Moves > 0);
		gpu.GetDevice().WaitForIdle();
		CheckTables(gpu, *pool, layouts);
		for (uint32_t index = 1; index < filled.size(); index += 2)
			CHECK(HoldsPattern(gpu, *pool, filled[index]));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame draws the same pixels before and after the renderer's pool compacts its meshes")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// Meshes of several shapes in a pack, so they can be unloaded (memory assets cannot): the first ones go, and the later
		// ones' geometry has gaps below it.
		const std::vector<Ref<Mesh>> sources = { MeshFactory::CreateSphere(0.5f, 64, 32), MeshFactory::CreateTorus(0.4f, 0.15f, 64, 32),
			MeshFactory::CreateCylinder(0.4f, 1.0f, 48), MeshFactory::CreateCone(0.5f, 1.0f, 48) };
		std::vector<AssetMetadata> metadata;
		for (size_t index = 0; index < sources.size(); index++)
		{
			AssetMetadata entry;
			entry.Handle = UUID(0x6E000 + index);
			entry.Type = AssetType::Mesh;
			entry.Path = fmt::format("Shape{}.mesh", index);
			metadata.push_back(entry);
		}
		const std::filesystem::path pack = CreateTemporaryDirectory("GeometryPoolPack") / "Shapes.stpak";
		REQUIRE(AssetPackWriter::Write(pack, metadata, [&](const AssetMetadata& entry, std::vector<uint8_t>& outData, std::string*)
		{
			outData = sources[static_cast<uint64_t>(entry.Handle) - 0x6E000]->Serialize();
			return true;
		}));
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack);
		REQUIRE(manager);
		AssetManager::SetActive(manager);
		// Earlier tests left the renderer's pool as they left it: compacted first, its free space is one range at its end, so
		// the meshes load one after the other and the first two leave a gap below the others when they go.
		const Ref<GeometryPool> pool = Renderer::GetGeometryPool();
		gpu.GetDevice().WaitForIdle();
		pool->BeginFrame();
		while (pool->Compact(GeometryPool::c_MaxDefragBytesPerFrame))
		{
		}
		gpu.GetDevice().WaitForIdle();
		for (const AssetMetadata& entry : metadata)
			REQUIRE(manager->LoadAssetSync(entry.Handle));

		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.5f)), 3.0f);
		std::vector<Entity> entities;
		for (size_t index = 0; index < metadata.size(); index++)
			entities.push_back(AddMesh(scene, metadata[index].Handle, UUID::Null(), glm::vec3(static_cast<float>(index) * 1.5f - 2.25f, 0.0f, 0.0f), "Shape"));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 6.0f), glm::vec3(0.0f));

		SceneRenderer renderer;
		renderer.SetViewportSize(c_SceneTestSize, c_SceneTestSize);
		RenderToImage(renderer, scene, camera);
		// The sphere and the torus go: their geometry is freed once the GPU is done with the frames that drew them. The image
		// of what stays is taken before their ranges return, so nothing has moved yet.
		scene.DestroyEntity(entities[0]);
		scene.DestroyEntity(entities[1]);
		manager->UnloadAsset(metadata[0].Handle);
		manager->UnloadAsset(metadata[1].Handle);
		const ReadbackImage before = RenderToImage(renderer, scene, camera);
		const uint32_t movesBefore = pool->GetStats().Moves;
		// Frames return the ranges (and may compact within their budget); Compact finishes the job.
		for (int frame = 0; frame < 4; frame++)
		{
			REQUIRE(renderer.Render(scene, camera));
			gpu.GetDevice().WaitForIdle();
			pool->BeginFrame();
		}
		while (pool->Compact(GeometryPool::c_MaxDefragBytesPerFrame))
		{
		}
		CHECK(pool->GetStats().Moves > movesBefore);
		const ReadbackImage after = RenderToImage(renderer, scene, camera);
		CHECK(MaxDifference(before, after) == 0);
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
