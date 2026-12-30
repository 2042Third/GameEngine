#include "Renderer/SceneRendererTestUtils.h"

#include "Renderer/TextureStreamingTestUtils.h"
#include "Strata/Renderer/MaterialData.h"
#include "Strata/Renderer/MaterialRipples.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureTable.h"
#include "Strata/Scene/SceneWorkBudget.h"

#include <algorithm>
#include <cstring>
#include <random>
#include <utility>
#include <vector>

// The GPU's copy of a render scene (RenderSceneGPU): shared by the scene's renderers, uploaded where it changed, new proxies
// within a frame's budget, grown by GPU copies, released with its scene; its mesh and material tables follow what is loaded.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 96;

	std::vector<Entity> AddCubeRow(Scene& scene, uint32_t count, float z = 0.0f)
	{
		std::vector<Entity> cubes;
		for (uint32_t index = 0; index < count; index++)
			cubes.push_back(AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(static_cast<float>(index % 100) * 2.0f, 0.0f, z - static_cast<float>(index / 100) * 2.0f), "Cube"));
		return cubes;
	}

	// A camera above the rows of cubes, seeing all of them.
	SceneCamera ViewOfRows()
	{
		SceneCamera camera = LookAt(glm::vec3(100.0f, 120.0f, 60.0f), glm::vec3(100.0f, 0.0f, -10.0f));
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(75.0f), 1.0f, 0.1f, 1000.0f);
		camera.VerticalFOV = glm::radians(75.0f);
		camera.Far = 1000.0f;
		return camera;
	}

	// The meshes and the material the tests draw, loaded before the first frame, so frames draw what they place.
	void LoadBuiltinAssets(SceneTestAssets& assets)
	{
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::SphereMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
	}

	template<typename Record>
	std::vector<Record> ReadRecords(GPUContext& gpu, nvrhi::IBuffer* buffer, uint64_t count)
	{
		REQUIRE(buffer);
		REQUIRE(buffer->getDesc().byteSize >= count * sizeof(Record));
		const std::vector<uint8_t> bytes = ReadBufferRange(gpu, buffer, 0, count * sizeof(Record));
		std::vector<Record> records(count);
		std::memcpy(records.data(), bytes.data(), bytes.size());
		return records;
	}

	// The mirror's buffers hold every resident proxy's record, visibility bits and instances as the render scene has them,
	// and a record and bits of zeros for every other proxy.
	void CheckMirror(GPUContext& gpu, const RenderScene& renderScene, const RenderSceneGPU& mirror)
	{
		gpu.GetDevice().WaitForIdle();
		const uint32_t proxies = renderScene.GetProxyCapacity();
		const std::vector<RenderData::GPUProxy> records = ReadRecords<RenderData::GPUProxy>(gpu, mirror.GetProxyBuffer(), proxies);
		const std::vector<uint32_t> visibility = ReadRecords<uint32_t>(gpu, mirror.GetProxyVisibilityBuffer(), proxies);
		const std::span<const RenderData::InstanceData> instances = renderScene.GetInstances();
		const std::vector<RenderData::InstanceData> gpuInstances = ReadRecords<RenderData::InstanceData>(gpu, mirror.GetInstanceBuffer(), instances.size());
		for (uint32_t proxy = 0; proxy < proxies; proxy++)
		{
			CAPTURE(proxy);
			const RenderData::GPUProxy expected = mirror.IsResident(proxy) ? RenderSceneGPU::MakeRecord(renderScene, proxy) : RenderData::GPUProxy {};
			REQUIRE(std::memcmp(&records[proxy], &expected, sizeof(expected)) == 0);
			REQUIRE(visibility[proxy] == (mirror.IsResident(proxy) ? renderScene.GetProxyVisibility(proxy) : 0u));
			if (!mirror.IsResident(proxy))
				continue;
			for (uint32_t index = 0; index < renderScene.GetInstanceCount(proxy); index++)
			{
				const uint32_t instance = renderScene.GetFirstInstance(proxy) + index;
				REQUIRE(std::memcmp(&gpuInstances[instance], &instances[instance], sizeof(RenderData::InstanceData)) == 0);
			}
		}
		// The light records, as the render scene keeps them.
		const std::span<const RenderData::LightRecord> lights = renderScene.GetLights().GetRecords();
		REQUIRE(mirror.GetLightCapacity() == lights.size());
		if (!lights.empty())
		{
			const std::vector<RenderData::LightRecord> gpuLights = ReadRecords<RenderData::LightRecord>(gpu, mirror.GetLightRecordBuffer(), lights.size());
			for (size_t record = 0; record < lights.size(); record++)
			{
				CAPTURE(record);
				REQUIRE(std::memcmp(&gpuLights[record], &lights[record], sizeof(RenderData::LightRecord)) == 0);
			}
		}
	}

	// A device frame around `work` (the renderer's frame begins with it: budgets start again, released copies go).
	template<typename Work>
	void Frame(GPUContext& gpu, const Work& work)
	{
		REQUIRE(gpu.GetDevice().BeginFrame());
		Renderer::BeginFrame();
		work();
		gpu.GetDevice().EndFrame();
	}

	void EmptyFrame(GPUContext& gpu)
	{
		Frame(gpu, []() {});
	}

	// The mesh and material tables' buffers hold what the mirror says they hold.
	void CheckTables(GPUContext& gpu, const RenderSceneGPU& mirror)
	{
		gpu.GetDevice().WaitForIdle();
		const uint32_t meshSlots = mirror.GetMeshSlotCount();
		const uint32_t materialSlots = mirror.GetMaterialSlotCount();
		REQUIRE(meshSlots > 0);
		REQUIRE(materialSlots > 0);
		const std::vector<uint32_t> meshTable = ReadRecords<uint32_t>(gpu, mirror.GetMeshTableBuffer(), meshSlots);
		const std::vector<uint32_t> flags = ReadRecords<uint32_t>(gpu, mirror.GetMaterialFlagBuffer(), materialSlots);
		const std::vector<RenderData::MaterialData> data = ReadRecords<RenderData::MaterialData>(gpu, mirror.GetMaterialBuffer(), materialSlots);
		for (uint32_t slot = 0; slot < meshSlots; slot++)
		{
			CAPTURE(slot);
			CHECK(meshTable[slot] == mirror.GetMeshTableEntry(slot));
		}
		for (uint32_t slot = 0; slot < materialSlots; slot++)
		{
			CAPTURE(slot);
			CHECK(flags[slot] == mirror.GetMaterialFlags(slot));
			CHECK(std::memcmp(&data[slot], mirror.GetMaterialData(slot), sizeof(RenderData::MaterialData)) == 0);
		}
	}

	// A device frame that syncs the scene's render scene and updates its GPU copy with `manager`.
	RenderSceneGPUUpdate UpdateMirror(GPUContext& gpu, Scene& scene, const Ref<AssetManagerBase>& manager)
	{
		RenderSceneGPUUpdate update;
		Frame(gpu, [&]()
		{
			RenderScene& renderScene = RenderScene::Get(scene);
			renderScene.Sync(manager);
			REQUIRE(Renderer::GetRenderSceneGPUs().Get(renderScene).Update(renderScene, manager, 64ull << 20, &update));
		});
		return update;
	}

	// What the mesh table holds for a loaded mesh, and its LOD records.
	uint32_t ExpectedMeshEntry(const AssetManagerBase& manager, AssetHandle handle, uint32_t* outRecords)
	{
		const Ref<Mesh> mesh = manager.PeekLoadedAsset<Mesh>(handle);
		REQUIRE(mesh);
		const GeometryAllocation* geometry = mesh->GetGeometry();
		REQUIRE(geometry);
		*outRecords = 0;
		for (const Submesh& submesh : mesh->GetSubmeshes())
			*outRecords += static_cast<uint32_t>(submesh.LODs.size());
		return mesh->GetGeometryHandle() | (geometry->Arena == GeometryArena::Skinned ? RenderData::c_CullMeshSkinnedArena : 0u);
	}

}

TEST_SUITE("GPU.Renderer.RenderSceneGPU")
{
	TEST_CASE("The renderers of a scene share its GPU copy, which uploads what changed once")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		Scene scene;
		AddNeutralPostProcess(scene);
		const std::vector<Entity> cubes = AddCubeRow(scene, 300);
		const SceneCamera camera = ViewOfRows();
		const size_t mirrorsBefore = Renderer::GetRenderSceneGPUs().GetMirrorCount();

		SceneRenderer first;
		first.SetViewportSize(c_Size, c_Size);
		SceneRenderer second;
		second.SetViewportSize(c_Size, c_Size);
		REQUIRE(first.Render(scene, camera));
		CHECK(first.GetStats().InstanceBytesUploaded >= 300 * sizeof(RenderData::InstanceData));
		CHECK(first.GetStats().ProxyBytesUploaded == 300 * sizeof(RenderData::GPUProxy));
		CHECK(first.GetStats().DeferredInstanceBytes == 0);
		REQUIRE(second.Render(scene, camera));
		CHECK(second.GetStats().InstanceUploadRanges == 0);
		CHECK(second.GetStats().ProxyBytesUploaded == 0);
		CHECK(GetDrawnCounts(first).Instances > 0);
		CHECK(GetDrawnCounts(second).Instances == GetDrawnCounts(first).Instances);
		CHECK(Renderer::GetRenderSceneGPUs().GetMirrorCount() == mirrorsBefore + 1);
		RenderSceneGPU* mirror = Renderer::GetRenderSceneGPUs().Find(RenderScene::Get(scene).GetId());
		REQUIRE(mirror);
		CheckMirror(gpu, RenderScene::Get(scene), *mirror);

		// A moved cube: its instance and its record, once.
		Entity moved = cubes[123];
		moved.GetComponent<TransformComponent>().Translation.y += 0.5f;
		moved.MarkModified<TransformComponent>();
		REQUIRE(first.Render(scene, camera));
		CHECK(first.GetStats().InstanceUploadRanges == 1);
		CHECK(first.GetStats().InstanceBytesUploaded == sizeof(RenderData::InstanceData));
		CHECK(first.GetStats().ProxyBytesUploaded == sizeof(RenderData::GPUProxy));
		REQUIRE(second.Render(scene, camera));
		CHECK(second.GetStats().InstanceBytesUploaded == 0);
		CHECK(second.GetStats().ProxyBytesUploaded == 0);
		CheckMirror(gpu, RenderScene::Get(scene), *mirror);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("After random edits the GPU copy holds every resident proxy as the render scene has it, grown by GPU copies")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		Scene scene;
		AddNeutralPostProcess(scene);
		std::vector<Entity> entities = AddCubeRow(scene, 50);
		const SceneCamera camera = ViewOfRows();
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		REQUIRE(renderer.Render(scene, camera));
		RenderSceneGPU* mirror = Renderer::GetRenderSceneGPUs().Find(RenderScene::Get(scene).GetId());
		REQUIRE(mirror);
		const uint64_t firstVersion = mirror->GetBufferVersion();

		std::mt19937 random(77);
		auto pick = [&](size_t count) { return std::uniform_int_distribution<size_t>(0, count - 1)(random); };
		for (int round = 0; round < 40; round++)
		{
			CAPTURE(round);
			for (int edit = 0; edit < 25; edit++)
			{
				std::erase_if(entities, [](const Entity& entity) { return !entity.IsValid(); });
				switch (pick(7))
				{
					case 0:
					case 1:
					{
						// Batches of new cubes make the buffers grow.
						const std::vector<Entity> added = AddCubeRow(scene, 1 + static_cast<uint32_t>(pick(60)), -static_cast<float>(pick(50)));
						entities.insert(entities.end(), added.begin(), added.end());
						break;
					}
					case 2:
						if (!entities.empty())
							scene.DestroyEntity(entities[pick(entities.size())]);
						break;
					case 3:
						if (!entities.empty())
						{
							Entity entity = entities[pick(entities.size())];
							entity.GetComponent<TransformComponent>().Translation.y += 1.0f;
							entity.MarkModified<TransformComponent>();
						}
						break;
					case 4:
						if (!entities.empty())
						{
							Entity entity = entities[pick(entities.size())];
							MeshRendererComponent& meshRenderer = entity.GetComponent<MeshRendererComponent>();
							meshRenderer.Mesh = meshRenderer.Mesh == BuiltinAssets::CubeMesh ? BuiltinAssets::SphereMesh : BuiltinAssets::CubeMesh;
							entity.MarkModified<MeshRendererComponent>();
						}
						break;
					case 5:
						if (!entities.empty())
							entities[pick(entities.size())].SetActive(pick(2) == 0);
						break;
					case 6:
						// Visibility bits, set and cleared (their GPU copy uploads with the proxies' and alone).
						if (!entities.empty())
						{
							const uint32_t bits = pick(3) == 0 ? 0u : static_cast<uint32_t>(1 + pick(31));
							RenderScene::Get(scene).SetVisibilityBits(entities[pick(entities.size())].GetHandle(), bits);
						}
						break;
				}
			}
			REQUIRE(renderer.Render(scene, camera));
			CheckMirror(gpu, RenderScene::Get(scene), *mirror);
		}
		CHECK(mirror->GetBufferVersion() > firstVersion);
		CHECK(mirror->GetDeferredProxies() == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("New proxies upload within the frame's budget and are drawn once they arrived; destroyed ones are cleared at once")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		Scene scene;
		AddNeutralPostProcess(scene);
		const std::vector<Entity> cubes = AddCubeRow(scene, 1000);
		// Bits on proxies the budget defers, which reach the GPU with their records.
		for (size_t index = 0; index < cubes.size(); index += 97)
			RenderScene::Get(scene).SetVisibilityBits(cubes[index].GetHandle(), ProxyVisibilityBits::EditorHidden);
		const SceneCamera camera = ViewOfRows();
		SceneRendererSpecification specification;
		constexpr uint64_t c_ProxyBytes = sizeof(RenderData::GPUProxy) + sizeof(RenderData::InstanceData);
		specification.NewInstanceBytesPerFrame = 300 * c_ProxyBytes;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);

		// 300 proxies a frame: the others wait, undrawn, until later frames' budgets take them.
		Frame(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().ProxyBytesUploaded == 300 * sizeof(RenderData::GPUProxy));
			CHECK(renderer.GetStats().DeferredProxies == 700);
			CHECK(renderer.GetStats().DeferredInstanceBytes == 700 * c_ProxyBytes);
			CHECK(GetDrawnCounts(renderer).Instances > 0);
			CHECK(GetDrawnCounts(renderer).Instances <= 300);
			// Another render in the same frame finds the budget spent.
			REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().DeferredProxies == 700);
		});
		RenderSceneGPU* mirror = Renderer::GetRenderSceneGPUs().Find(RenderScene::Get(scene).GetId());
		REQUIRE(mirror);
		CheckMirror(gpu, RenderScene::Get(scene), *mirror);
		uint32_t frames = 1;
		while (renderer.GetStats().DeferredProxies > 0)
		{
			REQUIRE(++frames <= 4);
			Frame(gpu, [&]() { REQUIRE(renderer.Render(scene, camera)); });
		}
		CHECK(frames == 4);
		const DrawnCounts drawn = GetDrawnCounts(renderer);
		CHECK(drawn.VisibleProxies == 1000);
		CHECK(drawn.Instances == 1000);
		CheckMirror(gpu, RenderScene::Get(scene), *mirror);

		// Destroyed: its record holds zeros in the same frame.
		const uint32_t proxy = RenderScene::Get(scene).FindProxy(cubes[10].GetHandle());
		scene.DestroyEntity(cubes[10]);
		Frame(gpu, [&]() { REQUIRE(renderer.Render(scene, camera)); });
		CHECK_FALSE(mirror->IsResident(proxy));
		CheckMirror(gpu, RenderScene::Get(scene), *mirror);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A destroyed scene's GPU copy goes at the next frame, and so does one no renderer used for 300 frames")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		RenderSceneGPUCache& cache = Renderer::GetRenderSceneGPUs();
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 5.0f, 10.0f), glm::vec3(0.0f));
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		// Copies of other tests' scenes leave first.
		for (uint64_t frame = 0; frame <= RenderSceneGPUCache::c_UnusedFrames; frame++)
			EmptyFrame(gpu);
		const size_t before = cache.GetMirrorCount();

		uint64_t destroyedId = 0;
		{
			Scope<Scene> scene = CreateScope<Scene>("Destroyed");
			AddCubeRow(*scene, 10);
			REQUIRE(renderer.Render(*scene, camera));
			destroyedId = RenderScene::Get(*scene).GetId();
			CHECK(cache.Find(destroyedId) != nullptr);
		}
		CHECK(cache.Find(destroyedId) != nullptr); // Until the next frame
		EmptyFrame(gpu);
		CHECK(cache.Find(destroyedId) == nullptr);
		CHECK(cache.GetMirrorCount() == before);

		Scene idle("Idle");
		AddCubeRow(idle, 10);
		REQUIRE(renderer.Render(idle, camera));
		const uint64_t idleId = RenderScene::Get(idle).GetId();
		for (uint64_t frame = 0; frame < RenderSceneGPUCache::c_UnusedFrames; frame++)
			EmptyFrame(gpu);
		CHECK(cache.Find(idleId) != nullptr);
		EmptyFrame(gpu);
		CHECK(cache.Find(idleId) == nullptr);
		// Rendered again: uploaded again from scratch.
		REQUIRE(renderer.Render(idle, camera));
		REQUIRE(cache.Find(idleId) != nullptr);
		CHECK(renderer.GetStats().ProxyBytesUploaded == 10 * sizeof(RenderData::GPUProxy));
		CheckMirror(gpu, RenderScene::Get(idle), *cache.Find(idleId));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The next scene's GPU copy takes over a released small copy's buffers, cleared, and draws as with buffers of its own")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		RenderSceneGPUCache& cache = Renderer::GetRenderSceneGPUs();
		const SceneCamera camera = ViewOfRows();
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		// Other tests' copies go after c_UnusedFrames frames (the buffers of one of them may wait for the next copy), the
		// buffers kept after as many frames more.
		const auto waitOutRecycled = [&]()
		{
			for (uint64_t frame = 0; frame <= 2 * RenderSceneGPUCache::c_UnusedFrames + 1; frame++)
				EmptyFrame(gpu);
			REQUIRE(cache.GetRecycledBytes() == 0);
		};
		// Thumbnails draw one small scene after another: 40 cubes, then 10 elsewhere and a light.
		const auto makeFirst = []()
		{
			Scope<Scene> scene = CreateScope<Scene>("First");
			AddNeutralPostProcess(*scene);
			const std::vector<Entity> cubes = AddCubeRow(*scene, 40);
			// Bits the second scene's copy must not inherit with the buffers.
			for (const Entity& cube : cubes)
				RenderScene::Get(*scene).SetVisibilityBits(cube.GetHandle(), ProxyVisibilityBits::EditorHidden);
			return scene;
		};
		const auto makeSecond = []()
		{
			Scope<Scene> scene = CreateScope<Scene>("Second");
			AddNeutralPostProcess(*scene);
			AddCubeRow(*scene, 10, -6.0f);
			AddPointLight(*scene, glm::vec3(10.0f, 4.0f, -6.0f), glm::vec3(1.0f), 20.0f, 30.0f);
			return scene;
		};

		// The first scene drawn and let go; its copy's buffer version and instance buffer.
		const auto drawFirst = [&]()
		{
			Scope<Scene> first = makeFirst();
			Frame(gpu, [&]() { REQUIRE(renderer.Render(*first, camera)); });
			const RenderSceneGPU* mirror = cache.Find(RenderScene::Get(*first).GetId());
			REQUIRE(mirror);
			REQUIRE(mirror->GetBufferBytes() <= RenderSceneGPUCache::c_RecycleBytes);
			return std::pair<uint64_t, nvrhi::IBuffer*>(mirror->GetBufferVersion(), mirror->GetInstanceBuffer());
		};

		// The reference: the same two scenes, the second one's copy in buffers of its own (the first one's released).
		waitOutRecycled();
		const uint64_t releasedVersion = drawFirst().first;
		waitOutRecycled();
		ReadbackImage reference;
		{
			Scope<Scene> second = makeSecond();
			Frame(gpu, [&]() { REQUIRE(renderer.Render(*second, camera)); });
			reference = RenderToImage(renderer, *second, camera);
			CHECK(cache.Find(RenderScene::Get(*second).GetId())->GetBufferVersion() > releasedVersion);
		}
		waitOutRecycled();

		// The first scene, then at once the second one, which takes the first one's buffers over.
		const std::pair<uint64_t, nvrhi::IBuffer*> firstDrawn = drawFirst();
		EmptyFrame(gpu);
		CHECK(cache.GetRecycledBytes() > 0);

		Scope<Scene> second = makeSecond();
		Frame(gpu, [&]() { REQUIRE(renderer.Render(*second, camera)); });
		const ReadbackImage taken = RenderToImage(renderer, *second, camera);
		CHECK(cache.GetRecycledBytes() == 0);
		const RenderSceneGPU* mirror = cache.Find(RenderScene::Get(*second).GetId());
		REQUIRE(mirror);
		// The same buffers under the same version: the renderer keeps its binding sets.
		CHECK(mirror->GetBufferVersion() == firstDrawn.first);
		CHECK(mirror->GetInstanceBuffer() == firstDrawn.second);
		CheckMirror(gpu, RenderScene::Get(*second), *mirror);
		CheckTables(gpu, *mirror);
		// Whatever the first scene left beyond the second's records reads as cleared, as in new buffers.
		const uint64_t recordCapacity = mirror->GetProxyBuffer()->getDesc().byteSize / sizeof(RenderData::GPUProxy);
		const std::vector<RenderData::GPUProxy> records = ReadRecords<RenderData::GPUProxy>(gpu, mirror->GetProxyBuffer(), recordCapacity);
		const RenderData::GPUProxy empty = {};
		for (uint64_t record = RenderScene::Get(*second).GetProxyCapacity(); record < recordCapacity; record++)
		{
			CAPTURE(record);
			REQUIRE(std::memcmp(&records[record], &empty, sizeof(empty)) == 0);
		}
		CHECK(MaxDifference(reference, taken) == 0);
		second.reset();
		EmptyFrame(gpu);

		// Buffers no copy takes over go after c_UnusedFrames frames.
		CHECK(cache.GetRecycledBytes() > 0);
		for (uint64_t frame = 0; frame < RenderSceneGPUCache::c_UnusedFrames; frame++)
			EmptyFrame(gpu);
		CHECK(cache.GetRecycledBytes() > 0);
		EmptyFrame(gpu);
		CHECK(cache.GetRecycledBytes() == 0);

		// A large copy's buffers are released, never kept.
		{
			Scope<Scene> large = CreateScope<Scene>("Large");
			AddCubeRow(*large, 20'000);
			Frame(gpu, [&]() { REQUIRE(renderer.Render(*large, camera)); });
			REQUIRE(cache.Find(RenderScene::Get(*large).GetId())->GetBufferBytes() > RenderSceneGPUCache::c_RecycleBytes);
		}
		EmptyFrame(gpu);
		CHECK(cache.GetRecycledBytes() == 0);
		gpu.GetDevice().WaitForIdle();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A loaded scene's GPU copy is filled while it is prepared, so the frame that shows it uploads no proxy")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddCubeRow(scene, 500);
		int calls = 0;
		for (SceneWorkBudget budget = SceneWorkBudget::ForFrame(scene.GetSettings()); !RenderScene::PrepareLoadedScene(scene, budget);
			budget = SceneWorkBudget::ForFrame(scene.GetSettings()))
		{
			REQUIRE(++calls < 100);
		}
		RenderSceneGPU* mirror = Renderer::GetRenderSceneGPUs().Find(RenderScene::Get(scene).GetId());
		REQUIRE(mirror);
		CHECK(mirror->GetDeferredProxies() == 0);

		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = ViewOfRows();
		REQUIRE(renderer.Render(scene, camera));
		CHECK(renderer.GetStats().ProxyBytesUploaded == 0);
		CHECK(renderer.GetStats().InstanceUploadRanges == 0);
		CHECK(GetDrawnCounts(renderer).Instances > 0);
		CheckMirror(gpu, RenderScene::Get(scene), *mirror);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A loaded scene's preparation draws from the frame's loading budget: a spent one leaves the GPU copy for the next frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddCubeRow(scene, 200);
		// A frame whose loading time is spent (other loads drew it): the proxies get their chunk, the GPU copy nothing yet.
		SceneWorkBudget spent = SceneWorkBudget::ForFrame(scene.GetSettings());
		spent.Deadline = std::chrono::steady_clock::now();
		CHECK_FALSE(RenderScene::PrepareLoadedScene(scene, spent));
		const RenderSceneGPU* untouched = Renderer::GetRenderSceneGPUs().Find(RenderScene::Get(scene).GetId());
		CHECK((!untouched || !untouched->IsResident(0)));
		// The next frame's budget fills it. That frame made the copy, so the scene is ready only at the one after it, which
		// uploads nothing more (the frame that swaps a scene in builds the renderers' binding sets for its copy).
		SceneWorkBudget next = SceneWorkBudget::ForFrame(scene.GetSettings());
		next.Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		CHECK_FALSE(RenderScene::PrepareLoadedScene(scene, next));
		const RenderSceneGPU* mirror = Renderer::GetRenderSceneGPUs().Find(RenderScene::Get(scene).GetId());
		REQUIRE(mirror);
		CHECK(mirror->GetDeferredProxies() == 0);
		CHECK(mirror->IsResident(0));
		const uint64_t writes = mirror->GetWriteVersion();
		const uint64_t buffers = mirror->GetBufferVersion();
		SceneWorkBudget last = SceneWorkBudget::ForFrame(scene.GetSettings());
		last.Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		CHECK(RenderScene::PrepareLoadedScene(scene, last));
		CHECK(mirror->GetWriteVersion() == writes);
		CHECK(mirror->GetBufferVersion() == buffers);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The GPU copy's mesh and material tables follow loads, edits and evictions, and build only what changed")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// A material with a texture of its own, one without and a mesh, in a pack: loaded objects of a pack can be unloaded and
		// replaced (built-in assets cannot).
		constexpr AssetHandle c_Texture(0xE100);
		constexpr AssetHandle c_TexturedMaterial(0xE101);
		constexpr AssetHandle c_PlainMaterial(0xE102);
		constexpr AssetHandle c_Torus(0xE103);
		MaterialProperties textured = UnlitColor(glm::vec4(1.0f));
		textured.BaseColorMap = c_Texture;
		const std::filesystem::path pack = WriteStreamingPack({
			StreamingPackAsset { c_Texture, AssetType::Texture, "Textures/Red.png", CookSolidTexture(4, { 255, 0, 0, 255 }) },
			StreamingPackAsset { c_TexturedMaterial, AssetType::Material, "Materials/Textured.stmat", SerializeMaterial(textured) },
			StreamingPackAsset { c_PlainMaterial, AssetType::Material, "Materials/Plain.stmat", SerializeMaterial(UnlitColor(glm::vec4(0.0f, 1.0f, 0.0f, 1.0f))) },
			StreamingPackAsset { c_Torus, AssetType::Mesh, "Meshes/Torus.mesh", MeshFactory::CreateTorus()->Serialize() } });
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		REQUIRE(manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const Ref<Material> defaultMaterial = manager->LoadAssetSync<Material>(BuiltinAssets::DefaultMaterial);
		REQUIRE(defaultMaterial);

		Scene scene;
		AddMesh(scene, BuiltinAssets::CubeMesh, c_TexturedMaterial, glm::vec3(-2.0f, 0.0f, 0.0f), "Textured");
		Entity plain = AddMesh(scene, BuiltinAssets::CubeMesh, c_PlainMaterial, glm::vec3(2.0f, 0.0f, 0.0f), "Plain");
		const Ref<AssetManagerBase> assets = manager;
		UpdateMirror(gpu, scene, assets);
		RenderScene& renderScene = RenderScene::Get(scene);
		const RenderSceneGPU& mirror = Renderer::GetRenderSceneGPUs().Get(renderScene);
		const uint32_t cubeSlot = renderScene.FindMeshSlot(BuiltinAssets::CubeMesh);
		const uint32_t texturedSlot = renderScene.FindMaterialSlot(c_TexturedMaterial);
		const uint32_t plainSlot = renderScene.FindMaterialSlot(c_PlainMaterial);
		REQUIRE(cubeSlot < mirror.GetMeshSlotCount());
		REQUIRE(texturedSlot < mirror.GetMaterialSlotCount());
		REQUIRE(plainSlot < mirror.GetMaterialSlotCount());

		// The loaded cube is drawn; the materials, not loaded yet, as the default material.
		uint32_t cubeRecords = 0;
		CHECK(mirror.GetMeshTableEntry(cubeSlot) == ExpectedMeshEntry(*manager, BuiltinAssets::CubeMesh, &cubeRecords));
		CHECK(mirror.GetMeshRecords(cubeSlot) == cubeRecords);
		CHECK(mirror.GetArenaRecords(0) == cubeRecords);
		const uint32_t defaultFlags = MaterialGPU::GetFlags(defaultMaterial->GetProperties());
		CHECK(mirror.GetMaterialFlags(texturedSlot) == defaultFlags);
		CHECK(mirror.GetMaterialFlags(plainSlot) == defaultFlags);
		CHECK(mirror.GetMaterialData(texturedSlot)->BaseColor == defaultMaterial->GetProperties().BaseColor);
		CHECK(std::memcmp(mirror.GetMaterialData(texturedSlot), mirror.GetMaterialData(plainSlot), sizeof(RenderData::MaterialData)) == 0);
		CheckTables(gpu, mirror);

		// Nothing changed: nothing is built or uploaded.
		RenderSceneGPUUpdate update = UpdateMirror(gpu, scene, assets);
		CHECK(update.MeshesChecked == 0);
		CHECK(update.MaterialsBuilt == 0);
		CHECK(update.TableBytes == 0);
		CHECK(update.MaterialBytes == 0);

		// The textured material loads before its texture: the texture's place holds the loading fallback.
		REQUIRE(manager->LoadAssetSync(c_TexturedMaterial));
		update = UpdateMirror(gpu, scene, assets);
		CHECK(update.MaterialsBuilt == 1);
		CHECK(update.MaterialBytes == sizeof(RenderData::MaterialData));
		CHECK(mirror.GetMaterialFlags(texturedSlot) == (MaterialGPU::GetFlags(textured) | RenderData::c_CullMaterialTextured));
		CHECK(mirror.GetMaterialData(texturedSlot)->BaseColorMap == TextureTable::c_White);
		CHECK(mirror.GetMaterialFlags(plainSlot) == defaultFlags);
		CheckTables(gpu, mirror);

		// The texture arrives: only the material that names it is built again, now with the texture's table index.
		const Ref<Texture> texture = manager->LoadAssetSync<Texture>(c_Texture);
		REQUIRE(texture);
		REQUIRE(texture->GetTableIndex() != TextureTable::c_InvalidIndex);
		update = UpdateMirror(gpu, scene, assets);
		CHECK(update.MaterialsBuilt == 1);
		CHECK(update.MeshesChecked == 0);
		CHECK(mirror.GetMaterialData(texturedSlot)->BaseColorMap == texture->GetTableIndex());
		CheckTables(gpu, mirror);

		// An edit publishes a new object: its flags follow (alpha-masked and double-sided now).
		REQUIRE(manager->LoadAssetSync(c_PlainMaterial));
		UpdateMirror(gpu, scene, assets);
		CHECK_FALSE(mirror.HasAlphaMaskedMaterials());
		CHECK_FALSE(mirror.HasDoubleSidedMaterials());
		MaterialProperties edited = UnlitColor(glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
		edited.AlphaMode = MaterialAlphaMode::Mask;
		edited.DoubleSided = true;
		REQUIRE(manager->ReplaceLoadedAsset(c_PlainMaterial, Material::Create(edited)));
		update = UpdateMirror(gpu, scene, assets);
		CHECK(update.MaterialsBuilt == 1);
		CHECK(mirror.GetMaterialFlags(plainSlot) == MaterialGPU::GetFlags(edited));
		CHECK(mirror.GetMaterialData(plainSlot)->BaseColor == edited.BaseColor);
		CHECK(mirror.HasAlphaMaskedMaterials());
		CHECK(mirror.HasDoubleSidedMaterials());
		CheckTables(gpu, mirror);

		// The texture is evicted: the material that names it shows the fallback again. Then the material goes too.
		manager->UnloadAsset(c_Texture);
		update = UpdateMirror(gpu, scene, assets);
		CHECK(update.MaterialsBuilt == 1);
		CHECK(mirror.GetMaterialData(texturedSlot)->BaseColorMap == TextureTable::c_White);
		manager->UnloadAsset(c_TexturedMaterial);
		UpdateMirror(gpu, scene, assets);
		CHECK(mirror.GetMaterialFlags(texturedSlot) == defaultFlags);
		CHECK(mirror.GetMaterialData(texturedSlot)->BaseColor == defaultMaterial->GetProperties().BaseColor);
		CheckTables(gpu, mirror);

		// Another mesh takes a new slot: nothing to draw until it loads, and nothing again once it is evicted.
		plain.GetComponent<MeshRendererComponent>().Mesh = c_Torus;
		plain.MarkModified<MeshRendererComponent>();
		UpdateMirror(gpu, scene, assets);
		const uint32_t torusSlot = renderScene.FindMeshSlot(c_Torus);
		REQUIRE(torusSlot < mirror.GetMeshSlotCount());
		CHECK(mirror.GetMeshTableEntry(torusSlot) == 0);
		CHECK(mirror.GetArenaRecords(0) == cubeRecords);
		REQUIRE(manager->LoadAssetSync(c_Torus));
		update = UpdateMirror(gpu, scene, assets);
		CHECK(update.MeshesChecked == 1);
		uint32_t torusRecords = 0;
		CHECK(mirror.GetMeshTableEntry(torusSlot) == ExpectedMeshEntry(*manager, c_Torus, &torusRecords));
		CHECK(mirror.GetMeshRecords(torusSlot) == torusRecords);
		CHECK(mirror.GetArenaRecords(0) == cubeRecords + torusRecords);
		CheckTables(gpu, mirror);
		manager->UnloadAsset(c_Torus);
		UpdateMirror(gpu, scene, assets);
		CHECK(mirror.GetMeshTableEntry(torusSlot) == 0);
		CHECK(mirror.GetArenaRecords(0) == cubeRecords);
		CheckTables(gpu, mirror);

		// Another asset manager: every slot is built again from its objects (its own built-in cube, nothing of the pack).
		{
			SceneTestAssets other;
			update = UpdateMirror(gpu, scene, other.Manager);
			CHECK(update.MeshesChecked == mirror.GetMeshSlotCount());
			CHECK(update.MaterialsBuilt == mirror.GetMaterialSlotCount());
			uint32_t otherCubeRecords = 0;
			CHECK(mirror.GetMeshTableEntry(cubeSlot) == ExpectedMeshEntry(*other.Manager, BuiltinAssets::CubeMesh, &otherCubeRecords));
			CHECK(mirror.GetMeshTableEntry(torusSlot) == 0);
			CHECK(mirror.GetMaterialFlags(plainSlot) == defaultFlags);
			CHECK_FALSE(mirror.HasAlphaMaskedMaterials());
			CheckTables(gpu, mirror);
		}

		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Box-world materials hold entries of the GPU copy's offset list, given back when they change projection")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr AssetHandle c_World(0xE111);
		constexpr AssetHandle c_Object(0xE112);
		constexpr AssetHandle c_SecondWorld(0xE113);
		MaterialProperties world = UnlitColor(glm::vec4(1.0f));
		world.UVProjection = MaterialUVProjection::BoxWorld;
		MaterialProperties object = UnlitColor(glm::vec4(1.0f));
		object.UVProjection = MaterialUVProjection::BoxObject;
		const std::filesystem::path pack = WriteStreamingPack({
			StreamingPackAsset { c_World, AssetType::Material, "Materials/World.stmat", SerializeMaterial(world) },
			StreamingPackAsset { c_Object, AssetType::Material, "Materials/Object.stmat", SerializeMaterial(object) },
			StreamingPackAsset { c_SecondWorld, AssetType::Material, "Materials/SecondWorld.stmat", SerializeMaterial(world) } });
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		REQUIRE(manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		for (const AssetHandle material : { c_World, c_Object, c_SecondWorld })
			REQUIRE(manager->LoadAssetSync(material));

		Scene scene;
		AddMesh(scene, BuiltinAssets::CubeMesh, c_World, glm::vec3(-2.0f, 0.0f, 0.0f), "World");
		AddMesh(scene, BuiltinAssets::CubeMesh, c_Object, glm::vec3(0.0f), "Object");
		Entity secondEntity = AddMesh(scene, BuiltinAssets::CubeMesh, c_SecondWorld, glm::vec3(2.0f, 0.0f, 0.0f), "SecondWorld");
		const Ref<AssetManagerBase> assets = manager;
		UpdateMirror(gpu, scene, assets);
		RenderScene& renderScene = RenderScene::Get(scene);
		const RenderSceneGPU& mirror = Renderer::GetRenderSceneGPUs().Get(renderScene);
		const uint32_t worldSlot = renderScene.FindMaterialSlot(c_World);
		const uint32_t objectSlot = renderScene.FindMaterialSlot(c_Object);
		const uint32_t secondSlot = renderScene.FindMaterialSlot(c_SecondWorld);
		REQUIRE(secondSlot < mirror.GetMaterialSlotCount());

		// Each box-world material names its entry, and the entry its slot; the others take none.
		const auto checkListed = [&](uint32_t slot)
		{
			const uint32_t index = mirror.GetMaterialData(slot)->ProjectionIndex;
			REQUIRE(index < mirror.GetBoxWorldSlots().size());
			CHECK(mirror.GetBoxWorldSlots()[index] == slot);
			return index;
		};
		const uint32_t worldIndex = checkListed(worldSlot);
		const uint32_t secondIndex = checkListed(secondSlot);
		CHECK(worldIndex != secondIndex);
		CHECK(mirror.GetBoxWorldSlots().size() == 2);
		CHECK(std::count(mirror.GetBoxWorldSlots().begin(), mirror.GetBoxWorldSlots().end(), objectSlot) == 0);
		CHECK(mirror.GetMaterialFlags(objectSlot) == MaterialGPU::GetFlags(object));
		CheckTables(gpu, mirror);

		// The first turns to Box object: its entry is given back, and the object material, turned to Box world, takes it.
		REQUIRE(manager->ReplaceLoadedAsset(c_World, Material::Create(object)));
		UpdateMirror(gpu, scene, assets);
		CHECK(mirror.GetBoxWorldSlots()[worldIndex] == RenderSceneGPU::c_NoBoxWorldSlot);
		CHECK(checkListed(secondSlot) == secondIndex);
		REQUIRE(manager->ReplaceLoadedAsset(c_Object, Material::Create(world)));
		UpdateMirror(gpu, scene, assets);
		CHECK(checkListed(objectSlot) == worldIndex);
		CHECK(mirror.GetBoxWorldSlots().size() == 2);

		// A new tiling keeps the entry.
		MaterialProperties retiled = world;
		retiled.UVTiling = glm::vec2(3.0f);
		REQUIRE(manager->ReplaceLoadedAsset(c_SecondWorld, Material::Create(retiled)));
		UpdateMirror(gpu, scene, assets);
		CHECK(mirror.GetMaterialData(secondSlot)->UVTransform.x == 3.0f);
		CHECK(checkListed(secondSlot) == secondIndex);
		CheckTables(gpu, mirror);

		// The last entity drawing it goes: its slot is let go, and so is its entry, which the next box-world material takes.
		scene.DestroyEntity(secondEntity);
		UpdateMirror(gpu, scene, assets);
		REQUIRE(renderScene.FindMaterialSlot(c_SecondWorld) == RenderScene::c_InvalidIndex);
		CHECK(mirror.GetBoxWorldSlots()[secondIndex] == RenderSceneGPU::c_NoBoxWorldSlot);
		AddMesh(scene, BuiltinAssets::CubeMesh, c_SecondWorld, glm::vec3(4.0f, 0.0f, 0.0f), "SecondWorld again");
		UpdateMirror(gpu, scene, assets);
		const uint32_t againSlot = renderScene.FindMaterialSlot(c_SecondWorld);
		REQUIRE(againSlot < mirror.GetMaterialSlotCount());
		CHECK(checkListed(againSlot) == secondIndex);
		CHECK(mirror.GetBoxWorldSlots().size() == 2);
		CheckTables(gpu, mirror);

		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Rippling materials hold entries of the GPU copy's list of ripples, given back when they come to rest")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr AssetHandle c_Lake(0xE121);
		constexpr AssetHandle c_Pond(0xE122);
		MaterialProperties lake;
		lake.Ripples = 0.5f;
		lake.RippleSize = 2.0f;
		MaterialProperties pond;
		pond.Ripples = 0.25f;
		MaterialProperties still;
		const std::filesystem::path pack = WriteStreamingPack({
			StreamingPackAsset { c_Lake, AssetType::Material, "Materials/Lake.stmat", SerializeMaterial(lake) },
			StreamingPackAsset { c_Pond, AssetType::Material, "Materials/Pond.stmat", SerializeMaterial(still) } });
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		REQUIRE(manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(manager->LoadAssetSync(c_Lake));
		REQUIRE(manager->LoadAssetSync(c_Pond));
		Scene scene;
		AddMesh(scene, BuiltinAssets::CubeMesh, c_Lake, glm::vec3(-2.0f, 0.0f, 0.0f), "Lake");
		Entity pondEntity = AddMesh(scene, BuiltinAssets::CubeMesh, c_Pond, glm::vec3(2.0f, 0.0f, 0.0f), "Pond");
		const Ref<AssetManagerBase> assets = manager;
		UpdateMirror(gpu, scene, assets);
		RenderScene& renderScene = RenderScene::Get(scene);
		const RenderSceneGPU& mirror = Renderer::GetRenderSceneGPUs().Get(renderScene);
		const uint32_t lakeSlot = renderScene.FindMaterialSlot(c_Lake);
		const uint32_t pondSlot = renderScene.FindMaterialSlot(c_Pond);
		CHECK(mirror.HasRipplingMaterials());
		REQUIRE(mirror.GetRipples().size() == 1);
		CHECK(mirror.GetRipples()[mirror.GetMaterialData(lakeSlot)->RippleIndex] == MaterialRipples::GetSettings(lake));
		CheckTables(gpu, mirror);

		// The lake comes to rest: its entry waits empty, and the pond takes it.
		REQUIRE(manager->ReplaceLoadedAsset(c_Lake, Material::Create(still)));
		UpdateMirror(gpu, scene, assets);
		CHECK_FALSE(mirror.HasRipplingMaterials());
		REQUIRE(manager->ReplaceLoadedAsset(c_Pond, Material::Create(pond)));
		UpdateMirror(gpu, scene, assets);
		REQUIRE(mirror.GetRipples().size() == 1);
		CHECK(mirror.GetRipples()[mirror.GetMaterialData(pondSlot)->RippleIndex] == MaterialRipples::GetSettings(pond));
		// Both again; a new strength keeps the entry.
		REQUIRE(manager->ReplaceLoadedAsset(c_Lake, Material::Create(lake)));
		pond.Ripples = 0.75f;
		REQUIRE(manager->ReplaceLoadedAsset(c_Pond, Material::Create(pond)));
		UpdateMirror(gpu, scene, assets);
		REQUIRE(mirror.GetRipples().size() == 2);
		CHECK(mirror.GetMaterialData(pondSlot)->RippleIndex == 0);
		CHECK(mirror.GetRipples()[0] == MaterialRipples::GetSettings(pond));
		CHECK(mirror.GetRipples()[mirror.GetMaterialData(lakeSlot)->RippleIndex] == MaterialRipples::GetSettings(lake));
		CheckTables(gpu, mirror);

		// The pond is let go with its entity: its waves are flat until another material takes the entry.
		scene.DestroyEntity(pondEntity);
		UpdateMirror(gpu, scene, assets);
		CHECK(mirror.GetRipples()[0].Strength == 0.0f);
		CHECK(mirror.HasRipplingMaterials());
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The mirror knows whether the scene has a coated material")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		MaterialProperties properties;
		const AssetHandle plain = assets.AddMaterial(properties);
		properties.Clearcoat = 0.5f;
		const AssetHandle coated = assets.AddMaterial(properties);
		properties.Unlit = true; // Nothing lights its coat
		const AssetHandle unlit = assets.AddMaterial(properties);
		Scene scene;
		AddMesh(scene, BuiltinAssets::CubeMesh, plain, glm::vec3(-2.0f, 0.0f, 0.0f), "Plain");
		AddMesh(scene, BuiltinAssets::CubeMesh, unlit, glm::vec3(0.0f), "Unlit");
		const Ref<AssetManagerBase> manager = assets.Manager;
		UpdateMirror(gpu, scene, manager);
		const RenderSceneGPU& mirror = Renderer::GetRenderSceneGPUs().Get(RenderScene::Get(scene));
		CHECK_FALSE(mirror.HasCoatedMaterials());
		Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, coated, glm::vec3(2.0f, 0.0f, 0.0f), "Coated");
		UpdateMirror(gpu, scene, manager);
		CHECK(mirror.HasCoatedMaterials());
		scene.DestroyEntity(entity);
		UpdateMirror(gpu, scene, manager);
		CHECK_FALSE(mirror.HasCoatedMaterials());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A copied scene's GPU copy is cloned from its source's: the copy's first frame uploads nothing and draws the same")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		Ref<Scene> source = CreateRef<Scene>("Source");
		AddNeutralPostProcess(*source);
		const std::vector<Entity> cubes = AddCubeRow(*source, 500);
		// Hidden for editing in the source (no view of these renderers excludes it): the copy's GPU copy has its bits too.
		RenderScene::Get(*source).SetVisibilityBits(cubes[7].GetHandle(), ProxyVisibilityBits::EditorHidden);
		const SceneCamera camera = ViewOfRows();
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		RenderSceneGPUCache& cache = Renderer::GetRenderSceneGPUs();
		Frame(gpu, [&]() { REQUIRE(renderer.Render(*source, camera)); });
		const ReadbackImage before = RenderToImage(renderer, *source, camera);
		CHECK(GetDrawnCounts(renderer).Instances == 500);
		const RenderSceneGPU* sourceMirror = cache.Find(RenderScene::Get(*source).GetId());
		REQUIRE(sourceMirror);
		const uint64_t sourceBytes = sourceMirror->GetBufferBytes();
		const uint64_t bytesBefore = cache.GetBufferBytes();

		// The play start: the copy's render scene is a clone, its GPU copy is copied on the GPU, and the renderer keeps what
		// it knew (its next frame takes its requests from the feedback of the source's).
		Ref<Scene> copy = Scene::Copy(source);
		const ReadbackImage after = RenderToImage(renderer, *copy, camera);
		const SceneRendererStats& stats = renderer.GetStats();
		CHECK(stats.ProxyBytesUploaded == 0);
		CHECK(stats.MaterialBytesUploaded == 0);
		CHECK(stats.DeferredProxies == 0);
		CHECK(stats.FeedbackRequests == stats.GPUDriven);
		CHECK(MaxDifference(before, after) == 0);
		CHECK(GetDrawnCounts(renderer).Instances == 500);
		const RenderSceneGPU* cloneMirror = cache.Find(RenderScene::Get(*copy).GetId());
		REQUIRE(cloneMirror);
		CHECK(cloneMirror->GetBufferVersion() != sourceMirror->GetBufferVersion());
		CHECK(cache.GetBufferBytes() == bytesBefore + sourceBytes);
		CheckMirror(gpu, RenderScene::Get(*copy), *cloneMirror);
		CheckTables(gpu, *cloneMirror);

		// They diverge: what changes in the copy uploads to its own mirror only.
		Entity moved = copy->GetEntityByUUID(cubes[3].GetUUID());
		moved.GetComponent<TransformComponent>().Translation.y += 1.0f;
		moved.MarkModified<TransformComponent>();
		REQUIRE(renderer.Render(*copy, camera));
		CHECK(renderer.GetStats().ProxyBytesUploaded == sizeof(RenderData::GPUProxy));
		CheckMirror(gpu, RenderScene::Get(*copy), *cloneMirror);
		CheckMirror(gpu, RenderScene::Get(*source), *sourceMirror);
		// Bits that change alone upload alone: no record.
		RenderScene::Get(*copy).SetVisibilityBits(moved.GetHandle(), ProxyVisibilityBits::InLocalView(0));
		RenderScene::Get(*copy).SetVisibilityBits(copy->GetEntityByUUID(cubes[7].GetUUID()).GetHandle(), 0);
		REQUIRE(renderer.Render(*copy, camera));
		CHECK(renderer.GetStats().ProxyBytesUploaded == 0);
		// The bits of cubes 3 to 7: changes a few proxies apart merge into one copy.
		CHECK(renderer.GetStats().VisibilityBytesUploaded == 5 * sizeof(uint32_t));
		CheckMirror(gpu, RenderScene::Get(*copy), *cloneMirror);
		CheckMirror(gpu, RenderScene::Get(*source), *sourceMirror);
		CHECK(RenderScene::Get(*source).GetProxyVisibility(RenderScene::Get(*source).FindProxy(cubes[7].GetHandle())) == ProxyVisibilityBits::EditorHidden);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The GPU copy logs the instances and joints it writes; versions older than its log, than the mirror or than its copy read as unknown")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		Ref<Scene> scene = CreateRef<Scene>("Logged");
		AddNeutralPostProcess(*scene);
		const std::vector<Entity> cubes = AddCubeRow(*scene, 40);
		const SceneCamera camera = ViewOfRows();
		SceneRenderer renderer;
		renderer.SetViewportSize(c_Size, c_Size);
		const auto render = [&](Scene& target) { Frame(gpu, [&]() { REQUIRE(renderer.Render(target, camera)); }); };
		const auto move = [](Entity cube)
		{
			cube.GetComponent<TransformComponent>().Translation.y += 1.0f;
			cube.MarkModified<TransformComponent>();
		};
		render(*scene);
		RenderScene& renderScene = RenderScene::Get(*scene);
		RenderSceneGPUCache& cache = Renderer::GetRenderSceneGPUs();
		const RenderSceneGPU& mirror = cache.Get(renderScene);
		const uint64_t id = renderScene.GetId();
		const uint64_t version = mirror.GetWriteVersion();
		std::vector<std::pair<uint32_t, uint32_t>> ranges;
		CHECK(mirror.GetInstanceWrites(id, version, ranges));
		CHECK(mirror.GetPaletteWrites(id, version, ranges));
		CHECK(ranges.empty());
		// The first update wrote every instance.
		REQUIRE(mirror.GetInstanceWrites(id, version - 1, ranges));
		REQUIRE(ranges.size() == 1);
		CHECK(ranges[0] == std::pair<uint32_t, uint32_t>(0u, 40u));
		ranges.clear();

		// A still frame writes nothing; moved cubes write their instances, logged newest first.
		render(*scene);
		CHECK(mirror.GetWriteVersion() == version);
		move(cubes[3]);
		render(*scene);
		move(cubes[30]);
		render(*scene);
		CHECK(mirror.GetWriteVersion() > version);
		REQUIRE(mirror.GetInstanceWrites(id, version, ranges));
		REQUIRE(ranges.size() == 2);
		const auto instanceOf = [&](Entity cube) { return renderScene.GetFirstInstance(renderScene.FindProxy(cube.GetHandle())); };
		CHECK(ranges[0] == std::pair<uint32_t, uint32_t>(instanceOf(cubes[30]), 1u));
		CHECK(ranges[1] == std::pair<uint32_t, uint32_t>(instanceOf(cubes[3]), 1u));
		ranges.clear();
		CHECK(mirror.GetPaletteWrites(id, version, ranges));
		CHECK(ranges.empty());

		// The log remembers at most as many elements as the buffer has room for: writing more forgets the oldest.
		const uint64_t before = mirror.GetWriteVersion();
		for (uint64_t written = 0; written <= mirror.GetInstanceCapacity(); written += cubes.size())
		{
			for (const Entity cube : cubes)
				move(cube);
			render(*scene);
		}
		CHECK_FALSE(mirror.GetInstanceWrites(id, before, ranges));
		CHECK(ranges.empty());
		CHECK(mirror.GetInstanceWrites(id, mirror.GetWriteVersion(), ranges));

		// A clone made by GPU copies keeps the source's log; a mirror made later never knows a version from before it.
		Ref<Scene> copy = Scene::Copy(scene);
		render(*copy);
		const RenderSceneGPU* clone = cache.Find(RenderScene::Get(*copy).GetId());
		REQUIRE(clone);
		const uint64_t sourceVersion = mirror.GetWriteVersion();
		CHECK(clone->GetWriteVersion() == sourceVersion);
		CHECK(clone->GetInstanceWrites(id, sourceVersion, ranges));
		CHECK(ranges.empty());
		// The source's writes after the copy are not in the clone's buffers: its later versions read as unknown there.
		move(cubes[7]);
		render(*scene);
		const RenderSceneGPU* source = cache.Find(id);
		REQUIRE(source);
		REQUIRE(source->GetWriteVersion() > sourceVersion);
		CHECK_FALSE(clone->GetInstanceWrites(id, source->GetWriteVersion(), ranges));
		CHECK_FALSE(clone->GetPaletteWrites(id, source->GetWriteVersion(), ranges));
		CHECK(clone->GetInstanceWrites(id, sourceVersion, ranges));
		CHECK(ranges.empty());
		Ref<Scene> other = CreateRef<Scene>("Other");
		AddCubeRow(*other, 2);
		render(*other);
		const RenderSceneGPU* otherMirror = cache.Find(RenderScene::Get(*other).GetId());
		REQUIRE(otherMirror);
		CHECK_FALSE(otherMirror->GetInstanceWrites(otherMirror->GetRenderSceneId(), sourceVersion, ranges));
		CHECK_FALSE(otherMirror->GetInstanceWrites(id, sourceVersion, ranges));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The GPU copy follows the scene's light records: created, changed, moved and destroyed lights upload only themselves")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		LoadBuiltinAssets(assets);
		Scene scene("Lights");
		std::vector<Entity> lights;
		for (uint32_t index = 0; index < 40; index++)
			lights.push_back(AddPointLight(scene, glm::vec3(static_cast<float>(index), 1.0f, 0.0f), glm::vec3(1.0f), 2.0f, 3.0f));
		Entity spot = scene.CreateEntity("Spot");
		spot.AddComponent<SpotLightComponent>().Range = 6.0f;
		RenderScene& renderScene = RenderScene::Get(scene);
		RenderSceneGPU mirror(gpu.GetNvrhiDevice(), renderScene.GetId());
		RenderSceneGPUUpdate update;
		Frame(gpu, [&]()
		{
			renderScene.Sync(nullptr);
			mirror.BeginFrame(1);
			REQUIRE(mirror.Update(renderScene, nullptr, 16ull << 20, &update));
		});
		CHECK(update.LightBytes == 41 * sizeof(RenderData::LightRecord));
		CheckMirror(gpu, renderScene, mirror);

		// One light moved, one changed (signaled), one destroyed, one created: the changed records alone go up.
		lights[3].GetComponent<TransformComponent>().Translation.y = 4.0f;
		lights[3].MarkModified<TransformComponent>();
		scene.GetRegistry().patch<PointLightComponent>(lights[5].GetHandle(), [](PointLightComponent& light) { light.Color = glm::vec3(1.0f, 0.0f, 0.0f); });
		scene.DestroyEntity(lights[7]);
		AddPointLight(scene, glm::vec3(0.0f, 9.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), 1.0f, 2.0f);
		Frame(gpu, [&]()
		{
			renderScene.Sync(nullptr);
			mirror.BeginFrame(2);
			REQUIRE(mirror.Update(renderScene, nullptr, 16ull << 20, &update));
		});
		// Records 3 to 7 (the new light took the destroyed one's record): nearby changes go up in one run.
		CHECK(update.LightBytes > 0);
		CHECK(update.LightBytes <= 5 * sizeof(RenderData::LightRecord));
		CheckMirror(gpu, renderScene, mirror);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
