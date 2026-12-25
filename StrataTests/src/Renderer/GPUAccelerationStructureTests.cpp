#include <doctest/doctest.h>

#include "Renderer/FakeAccelerationStructures.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/FrameProfiler.h"
#include "Strata/Core/Process.h"
#include "Strata/Renderer/AccelerationStructures.h"
#include "Strata/Renderer/GeometryPool.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/MeshAccelerationStructures.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/Renderer.h"
#include "TestHelpers.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// A cube in two submeshes, of a third and two thirds of its triangles: geometries of their own.
	Ref<Mesh> CreateSplitCube()
	{
		const Ref<Mesh> cube = MeshFactory::CreateCube(1.0f);
		REQUIRE(cube);
		Submesh first = cube->GetSubmeshes()[0];
		REQUIRE(first.LODs[0].IndexCount == 36);
		Submesh second = first;
		first.LODs[0].IndexCount = 12;
		second.LODs[0].IndexOffset += 12;
		second.LODs[0].IndexCount = 24;
		const Ref<Mesh> mesh = Mesh::Create(cube->GetPositions(), cube->GetAttributes(), cube->GetIndices(), { first, second });
		REQUIRE(mesh);
		return mesh;
	}

	// A sphere whose second level is a coarser sphere, `error` off as its level says (0: unknown).
	Ref<Mesh> CreateSphereWithLevels(float error)
	{
		const Ref<Mesh> fine = MeshFactory::CreateSphere(0.5f, 48, 24);
		const Ref<Mesh> coarse = MeshFactory::CreateSphere(0.5f, 8, 6);
		REQUIRE(fine);
		REQUIRE(coarse);
		std::vector<glm::vec3> positions = fine->GetPositions();
		std::vector<MeshVertexAttributes> attributes = fine->GetAttributes();
		std::vector<uint32_t> indices = fine->GetIndices();
		const uint32_t firstVertex = static_cast<uint32_t>(positions.size());
		const uint32_t firstIndex = static_cast<uint32_t>(indices.size());
		positions.insert(positions.end(), coarse->GetPositions().begin(), coarse->GetPositions().end());
		attributes.insert(attributes.end(), coarse->GetAttributes().begin(), coarse->GetAttributes().end());
		for (const uint32_t index : coarse->GetIndices())
			indices.push_back(firstVertex + index);
		Submesh submesh = fine->GetSubmeshes()[0];
		submesh.VertexCount = static_cast<uint32_t>(positions.size());
		submesh.LODs.push_back({ firstIndex, static_cast<uint32_t>(coarse->GetIndices().size()), error });
		const Ref<Mesh> mesh = Mesh::Create(std::move(positions), std::move(attributes), std::move(indices), { submesh });
		REQUIRE(mesh);
		return mesh;
	}

	// How many rays the graphics card and the CPU disagree about: another geometry or triangle, or another distance. Rays along
	// an edge may meet either of its triangles, or slip past one of the two sides' arithmetic, so a few may.
	size_t CountDifferences(const std::vector<TestHit>& hits, const std::vector<TestRay>& rays, const Mesh& mesh, uint32_t level, const glm::vec3& translation,
		size_t& outHits)
	{
		REQUIRE(hits.size() == rays.size());
		size_t differences = 0;
		outHits = 0;
		for (size_t index = 0; index < rays.size(); index++)
		{
			const TestHit expected = TraceOnCPU(mesh, level, translation, rays[index]);
			outHits += expected.IsHit() ? 1 : 0;
			const bool same = expected.IsHit() == hits[index].IsHit()
				&& (!expected.IsHit() || (std::abs(expected.Distance - hits[index].Distance) < 1e-4f && expected.Geometry == hits[index].Geometry
					&& expected.Primitive == hits[index].Primitive));
			differences += same ? 0 : 1;
		}
		return differences;
	}

	// Closes the geometry pool's holes. The pool alone begins a frame, to take freed ranges back: the renderer's would build.
	void CompactPool(GPUContext& gpu)
	{
		gpu.GetDevice().WaitForIdle();
		Renderer::GetGeometryPool()->BeginFrame();
		while (Renderer::GetGeometryPool()->Compact(GeometryPool::c_MaxDefragBytesPerFrame))
		{
		}
	}

	// Asks for the mesh's structure every frame, as a renderer does, until every structure is compacted, and returns its address.
	uint64_t WaitForCompacted(GPUContext& gpu, const Ref<Mesh>& mesh, uint32_t level)
	{
		uint64_t address = 0;
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			address = Renderer::GetMeshAccelerationStructures()->Request(mesh, level);
			const AccelerationStructureStats& stats = Renderer::GetAccelerationStructures()->GetStats();
			return address != 0 && stats.Waiting == 0 && stats.Compacted == stats.Structures;
		}));
		return address;
	}

	// Whether the graphics driver makes a sphere's structure smaller when asked to, by enough that the engine takes it: asked of the
	// device itself, past what AccelerationStructures decides, so that a slip there never passes as a driver that compacts nothing.
	bool DriverCompacts(GPUContext& gpu)
	{
		SceneTestAssets assets;
		const Ref<Mesh> sphere = MeshFactory::CreateSphere(1.0f, 64, 32);
		assets.Add(sphere, "Asked of the driver");
		std::vector<AccelerationGeometry> geometries;
		REQUIRE(MeshAccelerationStructures::Describe(*sphere, 0, *Renderer::GetGeometryPool(), geometries));
		const Scope<AccelerationStructureBackend> backend = gpu.GetDevice().CreateAccelerationStructureBackend();
		REQUIRE(backend);
		const AccelerationStructureBackend::BuildSizes sizes = backend->GetBuildSizes(geometries);
		REQUIRE(sizes.StructureBytes > 0);
		const Scope<AccelerationStructureBackend::Storage> storage = backend->CreateStorage(sizes.StructureBytes);
		REQUIRE(storage);
		const Scope<AccelerationStructureBackend::Structure> structure = backend->CreateStructure(*storage, 0, sizes.StructureBytes);
		REQUIRE(structure);
		const AccelerationStructureBackend::Build builds[] = { { geometries, structure.get(), sizes.ScratchBytes } };
		const uint64_t submission = backend->Submit(builds, {});
		REQUIRE(submission != 0);
		std::vector<uint64_t> compacted;
		REQUIRE(RunFramesUntil(gpu, [&]() { return backend->ReadCompactedSizes(submission, compacted); }));
		gpu.GetDevice().WaitForIdle();
		REQUIRE(compacted.size() == 1);
		REQUIRE(compacted[0] > 0);
		return static_cast<double>(compacted[0]) <= static_cast<double>(sizes.StructureBytes) * (1.0 - AccelerationStructures::c_MinCompactionGain);
	}

	// How many frames of a sphere's way to its final structure worked on it, as the profiler timed them.
	struct TimedWork
	{
		uint32_t Frames = 0;
		uint64_t Changes = 0; // Of the structures' version: once built, and once more when compacted
	};

	// Runs the frame that builds, the one that compacts (on a driver that does) and some that do neither, and checks the times of
	// each: the stage is timed on the GPU and the main thread in the first two, and holds all of their GPU time.
	TimedWork TimeStructureWork(GPUContext& gpu)
	{
		SceneTestAssets assets;
		const Ref<Mesh> sphere = MeshFactory::CreateSphere(1.0f, 200, 200);
		assets.Add(sphere, "Sphere");
		FrameProfiler& profiler = FrameProfiler::Get();
		const auto frame = [&]()
		{
			profiler.BeginFrame();
			RunEmptyFrame(gpu);
			profiler.EndFrame(0.001);
			gpu.GetDevice().WaitForIdle();
		};
		// What other tests left goes first.
		AccelerationStructures& structures = *Renderer::GetAccelerationStructures();
		REQUIRE(RunFramesUntil(gpu, [&]() { return structures.GetStats().Structures == 0; }));
		profiler.Reset();
		const uint64_t version = structures.GetVersion();
		Renderer::GetMeshAccelerationStructures()->Request(sphere, 0);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (structures.GetStats().Compacted == 0 && std::chrono::steady_clock::now() < deadline)
			frame();
		REQUIRE(structures.GetStats().Compacted == 1);
		TimedWork work;
		work.Changes = structures.GetVersion() - version;
		constexpr uint32_t c_IdleFrames = 4;
		for (uint32_t index = 0; index < c_IdleFrames; index++)
			frame();
		profiler.BeginFrame();
		RunEmptyFrame(gpu);
		Renderer::GetGPUProfiler().Resolve(true);
		profiler.EndFrame(0.001);

		const FrameStageID gpuStage = RendererGPUStages::Get().RayStructures;
		const FrameStageID cpuStage = profiler.FindStage("Render.RayStructures");
		REQUIRE(cpuStage != c_InvalidFrameStage);
		float buildMilliseconds = 0.0f; // The oldest working frame's: the one that builds
		for (uint32_t age = 1; age < profiler.GetRecordedFrameCount(); age++)
		{
			CAPTURE(age);
			const FrameSample sample = profiler.GetFrame(age);
			if (age <= c_IdleFrames)
				CHECK(sample.GPUStageMs[gpuStage] == 0.0f);
			if (sample.GPUStageMs[gpuStage] <= 0.0f)
				continue;
			work.Frames++;
			buildMilliseconds = sample.GPUStageMs[gpuStage];
			CHECK(sample.StageMs[cpuStage] > 0.0f);
			// Nothing else of the frame holds the builds' time: these frames draw nothing, so they are all of the GPU's.
			CHECK(sample.GPUBusyMs == doctest::Approx(sample.GPUStageMs[gpuStage] + sample.GPUStageMs[RendererGPUStages::Get().Uploads]).epsilon(1e-4));
		}
		// The structures read the builds' time themselves (AccelerationStructures::GetTriangleLimit).
		CHECK(structures.GetStats().BuildMilliseconds == doctest::Approx(buildMilliseconds).epsilon(1e-4));
		return work;
	}

	// The mesh structures over the stand-in for the device: whatever the graphics card, only the geometry pool is the real one.
	struct MeshFixture
	{
		Ref<FakeDevice> Device = CreateRef<FakeDevice>();
		AccelerationStructures Structures { CreateScope<FakeBackend>(Device), [](std::vector<nvrhi::ResourceHandle>) {} };
		MeshAccelerationStructures Meshes { Structures, Renderer::GetGeometryPool() };

		void RunFrame()
		{
			Meshes.BeginFrame();
			Structures.Update();
		}
	};

}

TEST_SUITE("GPU.Renderer.AccelerationStructures")
{
	TEST_CASE("Rays meet a mesh's triangles as the CPU finds them, as built and compacted, and after the geometry moved")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		MeshAccelerationStructures& meshes = *Renderer::GetMeshAccelerationStructures();
		{
			// Without holes other tests left, the pool places what comes now one after the other. The filler is first, and gone
			// while the others wait: compaction then moves them to its place.
			CompactPool(gpu);
			Scope<SceneTestAssets> filler = CreateScope<SceneTestAssets>();
			filler->Add(MeshFactory::CreateSphere(1.0f, 200, 200), "Filler");
			SceneTestAssets assets;
			const Ref<Mesh> torus = MeshFactory::CreateTorus();
			const Ref<Mesh> cube = CreateSplitCube();
			assets.Add(torus, "Torus");
			assets.Add(cube, "Cube");
			REQUIRE(torus->GetGeometry());
			CHECK(meshes.Request(torus, 0) == 0);
			CHECK(meshes.Request(cube, 0) == 0);
			const uint32_t firstVertex = torus->GetGeometry()->FirstVertex;
			filler.reset();
			// Between the request and the build.
			CompactPool(gpu);
			CHECK(torus->GetGeometry()->FirstVertex < firstVertex);

			RunEmptyFrame(gpu);
			const uint64_t built = meshes.Request(torus, 0);
			REQUIRE(built != 0);
			const glm::vec3 offset(12.0f, 3.0f, -8.0f); // Out of the rays' reach around the other mesh
			const std::vector<TestRay> rays = MakeInwardRays(4096, glm::vec3(0.0f), 2.0f, 7);
			std::vector<TestRay> movedRays = rays;
			for (TestRay& ray : movedRays)
				ray.Origin += offset;
			const auto check = [&](uint64_t torusAddress, uint64_t cubeAddress)
			{
				const TestInstance instances[] = { { torusAddress, glm::vec3(0.0f), 11 }, { cubeAddress, offset, 22 } };
				size_t torusHits = 0;
				const std::vector<TestHit> hits = TraceOnGPU(gpu, instances, rays);
				CHECK(CountDifferences(hits, rays, *torus, 0, glm::vec3(0.0f), torusHits) <= rays.size() / 500);
				CHECK(torusHits > rays.size() / 4);
				size_t cubeHits = 0;
				const std::vector<TestHit> cubeResults = TraceOnGPU(gpu, instances, movedRays);
				CHECK(CountDifferences(cubeResults, movedRays, *cube, 0, offset, cubeHits) <= rays.size() / 500);
				CHECK(cubeHits > rays.size() / 4);
				// Each ray's instance, and both of the cube's submeshes as geometries of their own.
				size_t wrongInstances = 0;
				size_t perGeometry[2] = { 0, 0 };
				for (const TestHit& hit : hits)
					wrongInstances += hit.IsHit() && hit.Instance != 11 ? 1 : 0;
				for (const TestHit& hit : cubeResults)
				{
					if (!hit.IsHit() || hit.Instance != 22 || hit.Geometry > 1)
						continue;
					perGeometry[hit.Geometry]++;
				}
				CHECK(wrongInstances == 0);
				CHECK(perGeometry[0] > 0);
				CHECK(perGeometry[1] > perGeometry[0]);
			};
			check(built, meshes.Request(cube, 0));

			// Whether the driver made them smaller, and so moved them, or not (the next case).
			const uint64_t compacted = WaitForCompacted(gpu, torus, 0);
			CHECK(compacted != 0);
			check(compacted, meshes.Request(cube, 0));
		}
		// The meshes went: so do their structures.
		CHECK(RunFramesUntil(gpu, [&]() { return meshes.GetCount() == 0 && Renderer::GetAccelerationStructures()->GetStats().Structures == 0; }));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Compacted structures take less memory, at another address")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		if (!DriverCompacts(gpu))
		{
			CHECK(gpu.GetNewErrorCount() == 0);
			MESSAGE("skipped: the driver compacts nothing");
			return;
		}
		AccelerationStructures& structures = *Renderer::GetAccelerationStructures();
		REQUIRE(RunFramesUntil(gpu, [&]() { return structures.GetStats().Structures == 0; }));
		SceneTestAssets assets;
		const Ref<Mesh> torus = MeshFactory::CreateTorus();
		assets.Add(torus, "Torus");
		CHECK(Renderer::GetMeshAccelerationStructures()->Request(torus, 0) == 0);
		RunEmptyFrame(gpu);
		const uint64_t built = Renderer::GetMeshAccelerationStructures()->Request(torus, 0);
		REQUIRE(built != 0);
		const uint64_t bytesBuilt = structures.GetStats().StructureBytes;
		const uint64_t compacted = WaitForCompacted(gpu, torus, 0);
		CHECK(compacted != 0);
		CHECK(compacted != built);
		const uint64_t bytesCompacted = structures.GetStats().StructureBytes;
		MESSAGE("A structure of ", structures.GetStats().Triangles, " triangles: ", bytesBuilt, " bytes as built, ", bytesCompacted, " compacted");
		CHECK(bytesCompacted < bytesBuilt);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A level of detail gets a structure of its own triangles")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		SceneTestAssets assets;
		const Ref<Mesh> sphere = CreateSphereWithLevels(0.05f);
		assets.Add(sphere, "Sphere");
		const uint64_t fine = WaitForCompacted(gpu, sphere, 0);
		const uint64_t coarse = WaitForCompacted(gpu, sphere, 1);
		REQUIRE(fine != 0);
		REQUIRE(coarse != 0);
		CHECK(fine != coarse);
		CHECK(Renderer::GetAccelerationStructures()->GetStats().Triangles == sphere->GetSubmeshes()[0].LODs[0].IndexCount / 3 + sphere->GetSubmeshes()[0].LODs[1].IndexCount / 3);
		const std::vector<TestRay> rays = MakeInwardRays(2048, glm::vec3(0.0f), 1.5f, 3);
		for (uint32_t level = 0; level < 2; level++)
		{
			CAPTURE(level);
			const TestInstance instances[] = { { Renderer::GetMeshAccelerationStructures()->Request(sphere, level), glm::vec3(0.0f), 1 } };
			size_t hits = 0;
			CHECK(CountDifferences(TraceOnGPU(gpu, instances, rays), rays, *sphere, level, glm::vec3(0.0f), hits) <= rays.size() / 500);
			CHECK(hits > rays.size() / 4);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame's builds are timed once, as a stage of their own, on the GPU and on the main thread")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		if (!Renderer::GetGPUProfiler().IsEnabled())
		{
			MESSAGE("The device writes no timestamps: nothing to check");
			return;
		}
		const TimedWork work = TimeStructureWork(gpu);
		CHECK(work.Changes >= 1);
		CHECK(work.Frames == work.Changes);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The frame that compacts is timed as the one that builds is")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		if (!Renderer::GetGPUProfiler().IsEnabled())
		{
			MESSAGE("The device writes no timestamps: nothing to check");
			return;
		}
		if (!DriverCompacts(gpu))
		{
			CHECK(gpu.GetNewErrorCount() == 0);
			MESSAGE("skipped: the driver compacts nothing");
			return;
		}
		const TimedWork work = TimeStructureWork(gpu);
		CHECK(work.Changes == 2);
		CHECK(work.Frames == 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A device with ray queries draws the picture one without them draws, bit for bit, when nothing traces")
	{
		// Each in a process of its own: a process makes one device. This one's says what the driver offers.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const bool offered = DriverOffersRayQueries(gpu);
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("RayTracingPictures");
		std::vector<std::string> pictures;
		for (const bool rayTracing : { true, false })
		{
			CAPTURE(rayTracing);
			const std::filesystem::path file = directory / (rayTracing ? "With.bin" : "Without.bin");
			ProcessSpecification specification;
			specification.Executable = Tests::GetTestExecutablePath();
			specification.Arguments = { "--strata-test-helper=draw-picture", FileSystem::ToUTF8(file) };
			if (!rayTracing)
				specification.Arguments.emplace_back("--no-ray-tracing");
			specification.Output = ProcessOutputMode::CaptureSeparate;
			const Process::RunResult result = Process::Run(specification, std::chrono::minutes(3));
			REQUIRE_MESSAGE(result.Started, result.Error);
			REQUIRE_FALSE(result.TimedOut);
			INFO(result.Output);
			INFO(result.ErrorOutput);
			REQUIRE(result.ExitCode == 0);
			CHECK(result.Output.find(rayTracing && offered ? "Ray queries: yes" : "Ray queries: no") != std::string::npos);
			if (rayTracing && !offered)
			{
				// Both would come from the same kind of device.
				MESSAGE("skipped: no ray tracing");
				return;
			}
			const std::optional<std::string> pixels = FileSystem::ReadText(file);
			REQUIRE(pixels);
			pictures.push_back(*pixels);
		}
		// A picture of something: not one color.
		REQUIRE(pictures[0].size() >= 480u * 270u * 4u);
		CHECK(std::set<char>(pictures[0].begin(), pictures[0].end()).size() > 32);
		CHECK(pictures[0].size() == pictures[1].size());
		CHECK((pictures[0] == pictures[1]));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Meshes share their structures, and lose them when they go or nothing asks for them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Scope<SceneTestAssets> assets = CreateScope<SceneTestAssets>();
		MeshFixture fixture;
		const Ref<FakeDevice>& device = fixture.Device;
		AccelerationStructures& structures = fixture.Structures;
		MeshAccelerationStructures& meshes = fixture.Meshes;
		const auto frame = [&]() { fixture.RunFrame(); };

		Ref<Mesh> sphere = CreateSphereWithLevels(0.05f);
		CHECK(meshes.Request(sphere, 0) == 0); // Not uploaded: asked again once it is
		CHECK(meshes.GetCount() == 0);
		CHECK_FALSE(structures.IsInUse());
		assets->Add(sphere, "Sphere");
		CHECK(meshes.Request(sphere, 0) == 0);
		CHECK(structures.IsInUse());
		frame();
		const uint64_t address = meshes.Request(sphere, 0);
		CHECK(address != 0);
		CHECK(meshes.Request(sphere, 0) == address);
		CHECK(meshes.GetCount() == 1);
		CHECK(device->Submissions.size() == 1);
		CHECK(device->Submissions[0].Triangles == std::vector<uint64_t> { sphere->GetSubmeshes()[0].LODs[0].IndexCount / 3 });
		// What the build reads is the mesh's place in the pool.
		std::vector<AccelerationGeometry> geometries;
		REQUIRE(MeshAccelerationStructures::Describe(*sphere, 1, *Renderer::GetGeometryPool(), geometries));
		REQUIRE(geometries.size() == 1);
		CHECK(geometries[0].Positions == Renderer::GetGeometryPool()->GetPositionBuffer(GeometryArena::Static));
		CHECK(geometries[0].PositionOffset == uint64_t(sphere->GetGeometry()->FirstVertex) * GeometryPool::c_PositionStride);
		CHECK(geometries[0].Indices == Renderer::GetGeometryPool()->GetIndexBuffer());
		CHECK(geometries[0].IndexOffset == uint64_t(sphere->GetGeometry()->FirstIndex + sphere->GetSubmeshes()[0].LODs[1].IndexOffset) * GeometryPool::c_IndexStride);
		CHECK(geometries[0].IndexCount == sphere->GetSubmeshes()[0].LODs[1].IndexCount);
		CHECK(geometries[0].VertexCount == sphere->GetSubmeshes()[0].VertexCount);

		// A second level, and only the first is asked for from then on.
		meshes.Request(sphere, 1);
		CHECK(meshes.GetCount() == 2);
		for (uint32_t index = 0; index < MeshAccelerationStructures::c_UnusedFrames; index++)
		{
			frame();
			meshes.Request(sphere, 0);
		}
		CHECK(meshes.GetCount() == 2);
		frame();
		CHECK(meshes.GetCount() == 1);
		CHECK(meshes.Request(sphere, 0) == address);
		frame();
		frame();
		CHECK_FALSE(structures.IsInUse());

		// The mesh goes: its structure with it, a frame later.
		assets.reset();
		sphere.reset();
		frame();
		CHECK(meshes.GetCount() == 0);
		frame();
		CHECK(structures.GetStats().Structures == 0);
		CHECK(device->Structures.empty());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("When meshes go, the others keep their structures")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		MeshFixture fixture;
		// More than a frame checks, in an asset manager each: a mesh goes with its own.
		constexpr size_t c_Count = 150;
		static_assert(c_Count > 2 * MeshAccelerationStructures::c_CheckedPerFrame);
		std::vector<Ref<Mesh>> meshes;
		std::vector<Scope<SceneTestAssets>> assets;
		for (size_t index = 0; index < c_Count; index++)
		{
			meshes.push_back(MeshFactory::CreateCube(1.0f));
			assets.push_back(CreateScope<SceneTestAssets>());
			assets.back()->Add(meshes.back(), "Cube");
			fixture.Meshes.Request(meshes.back(), 0);
		}
		while (fixture.Structures.GetStats().Waiting > 0)
			fixture.RunFrame();
		std::vector<uint64_t> addresses;
		for (const Ref<Mesh>& mesh : meshes)
			addresses.push_back(fixture.Meshes.Request(mesh, 0));
		const size_t submissions = fixture.Device->Submissions.size();
		const auto drop = [&](size_t index)
		{
			meshes[index].reset();
			assets[index].reset();
		};
		// What a renderer does every frame: the meshes that are left are asked for, and each has its own structure still.
		const auto runFrames = [&](size_t frames)
		{
			for (size_t frame = 0; frame < frames; frame++)
			{
				fixture.RunFrame();
				size_t wrong = 0;
				for (size_t index = 0; index < c_Count; index++)
					wrong += meshes[index] && fixture.Meshes.Request(meshes[index], 0) != addresses[index] ? 1 : 0;
				CHECK(wrong == 0);
			}
		};

		// One in the middle: the last one takes its place in the table.
		drop(40);
		// Every mesh is checked within three frames, one more for where the round starts.
		constexpr size_t c_Round = c_Count / MeshAccelerationStructures::c_CheckedPerFrame + 2;
		runFrames(c_Round);
		CHECK(fixture.Meshes.GetCount() == c_Count - 1);

		// Every third, the first and the last among them.
		size_t left = 0;
		for (size_t index = 0; index < c_Count; index++)
		{
			if (index % 3 == 0 || index + 1 == c_Count)
				drop(index);
			left += meshes[index] ? 1 : 0;
		}
		runFrames(c_Round);
		CHECK(fixture.Meshes.GetCount() == left);
		CHECK(fixture.Structures.GetStats().Structures == left);
		// Nothing was built again.
		CHECK(fixture.Device->Submissions.size() == submissions);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A new mesh where a gone one was gets a structure of its own")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MeshFixture fixture;
		const Ref<Mesh> cube = MeshFactory::CreateCube(1.0f);
		assets.Add(cube, "Cube");
		// Two meshes one after the other at one address, as an allocator may place them: owners that free nothing.
		Ref<Mesh> first(cube.get(), [](Mesh*) {});
		fixture.Meshes.Request(first, 0);
		fixture.RunFrame();
		const uint64_t address = fixture.Meshes.Request(first, 0);
		REQUIRE(address != 0);
		first.reset();
		const Ref<Mesh> second(cube.get(), [](Mesh*) {});
		CHECK(fixture.Meshes.Request(second, 0) == 0);
		CHECK(fixture.Meshes.GetCount() == 1);
		fixture.RunFrame();
		const uint64_t next = fixture.Meshes.Request(second, 0);
		CHECK(next != 0);
		CHECK(next != address);
		CHECK(fixture.Structures.GetStats().Structures == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Skinned meshes get no structure, and a level beyond a submesh's last is its last")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		MeshFixture fixture;
		const GeometryPool& pool = *Renderer::GetGeometryPool();
		std::vector<AccelerationGeometry> geometries;

		const Ref<Mesh> cube = MeshFactory::CreateCube(1.0f);
		MeshSkinVertex vertex;
		vertex.Weights[0] = 65535;
		MeshSkinBinding binding;
		binding.Joints = { 0 };
		binding.InverseBindMatrices = { glm::mat4(1.0f) };
		const Ref<Mesh> skinned = Mesh::CreateSkinned(cube->GetPositions(), cube->GetAttributes(), cube->GetIndices(), cube->GetSubmeshes(),
			std::vector<MeshSkinVertex>(cube->GetPositions().size(), vertex), binding);
		REQUIRE(skinned);
		assets.Add(skinned, "Skinned");
		REQUIRE(skinned->GetGeometry());
		CHECK(fixture.Meshes.Request(skinned, 0) == 0);
		CHECK(fixture.Meshes.GetCount() == 0);
		CHECK_FALSE(MeshAccelerationStructures::Describe(*skinned, 0, pool, geometries));
		CHECK(geometries.empty());

		// Three levels beside one.
		Submesh one = cube->GetSubmeshes()[0];
		Submesh three = one;
		three.LODs.push_back({ 0, 12, 0.01f });
		three.LODs.push_back({ 6, 6, 0.1f });
		const Ref<Mesh> mixed = Mesh::Create(cube->GetPositions(), cube->GetAttributes(), cube->GetIndices(), { one, three });
		REQUIRE(mixed);
		assets.Add(mixed, "Mixed");
		const uint64_t firstIndex = mixed->GetGeometry()->FirstIndex;
		for (const uint32_t level : { 1u, 2u, 7u })
		{
			CAPTURE(level);
			geometries.clear();
			REQUIRE(MeshAccelerationStructures::Describe(*mixed, level, pool, geometries));
			REQUIRE(geometries.size() == 2);
			CHECK(geometries[0].IndexCount == one.LODs[0].IndexCount);
			CHECK(geometries[0].IndexOffset == (firstIndex + one.LODs[0].IndexOffset) * GeometryPool::c_IndexStride);
			const MeshLOD& last = three.LODs[std::min(level, 2u)];
			CHECK(geometries[1].IndexCount == last.IndexCount);
			CHECK(geometries[1].IndexOffset == (firstIndex + last.IndexOffset) * GeometryPool::c_IndexStride);
		}
		// Every level beyond the last shares the last one's structure.
		fixture.Meshes.Request(mixed, 2);
		fixture.Meshes.Request(mixed, 3);
		fixture.Meshes.Request(mixed, 100);
		CHECK(fixture.Meshes.GetCount() == 1);
		fixture.RunFrame();
		CHECK(fixture.Meshes.Request(mixed, 2) != 0);
		CHECK(fixture.Meshes.Request(mixed, 100) == fixture.Meshes.Request(mixed, 2));
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("Renderer.AccelerationStructures")
{
	TEST_CASE("The coarsest level within the error is chosen, and never one whose error is unknown")
	{
		const Ref<Mesh> known = CreateSphereWithLevels(0.05f);
		CHECK(MeshAccelerationStructures::ChooseLevel(*known, 0.0f) == 0);
		CHECK(MeshAccelerationStructures::ChooseLevel(*known, 0.049f) == 0);
		CHECK(MeshAccelerationStructures::ChooseLevel(*known, 0.05f) == 1);
		CHECK(MeshAccelerationStructures::ChooseLevel(*known, 1000.0f) == 1);
		CHECK(MeshAccelerationStructures::ChooseLevel(*known, std::nanf("")) == 0);
		CHECK(MeshAccelerationStructures::ChooseLevel(*CreateSphereWithLevels(0.0f), 1000.0f) == 0);
		CHECK(MeshAccelerationStructures::ChooseLevel(*MeshFactory::CreateCube(), 1000.0f) == 0);

		// Submeshes with other numbers of levels: each level is judged by every submesh that has it.
		const Ref<Mesh> cube = MeshFactory::CreateCube(1.0f);
		Submesh one = cube->GetSubmeshes()[0];
		Submesh three = one;
		three.LODs.push_back({ 0, 12, 0.01f });
		three.LODs.push_back({ 0, 6, 0.1f });
		Submesh two = one;
		two.LODs.push_back({ 0, 12, 0.02f });
		const Ref<Mesh> mixed = Mesh::Create(cube->GetPositions(), cube->GetAttributes(), cube->GetIndices(), { one, three, two });
		REQUIRE(mixed);
		CHECK(MeshAccelerationStructures::ChooseLevel(*mixed, 0.015f) == 0);
		CHECK(MeshAccelerationStructures::ChooseLevel(*mixed, 0.02f) == 1);
		CHECK(MeshAccelerationStructures::ChooseLevel(*mixed, 0.1f) == 2);
	}
}
