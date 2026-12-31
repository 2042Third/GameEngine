#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Asset/AssetTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "TestHelpers.h"

#include "Strata/Asset/Asset.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/GameUI/GameUIComponents.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 64;

	// All a renderer knows of a project's characters before one comes: that there is a skeleton.
	class NamedSkeleton final : public Asset
	{
	public:
		AssetType GetType() const override { return AssetType::Skeleton; }
	};

	Entity AddBoxLight(Scene& scene, const glm::vec3& position)
	{
		Entity entity = scene.CreateEntity("Panel");
		entity.GetComponent<TransformComponent>().Translation = position;
		RectLightComponent& light = entity.AddComponent<RectLightComponent>();
		light.CastShadows = true;
		light.TwoSided = true;
		return entity;
	}

	AssetHandle AddMaterial(SceneTestAssets& assets, const std::function<void(MaterialProperties&)>& edit)
	{
		MaterialProperties properties;
		edit(properties);
		return assets.AddMaterial(properties);
	}

	// A material of every kind of draw, each also mirrored.
	void AddSurfaces(SceneTestAssets& assets, Scene& scene)
	{
		const AssetHandle materials[] = {
			AddMaterial(assets, [](MaterialProperties& material) { material.Roughness = 0.3f; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.DoubleSided = true; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.AlphaMode = MaterialAlphaMode::Mask; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.AlphaMode = MaterialAlphaMode::Blend; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.Transmission = 0.8f; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.UVProjection = MaterialUVProjection::BoxWorld; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.Ripples = 0.5f; }),
			AddMaterial(assets, [](MaterialProperties& material) { material.Clearcoat = 1.0f; }),
		};
		float x = -3.5f;
		for (const AssetHandle material : materials)
		{
			AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(x, 0.0f, 0.0f), "Surface");
			Entity mirrored = AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(x, 1.2f, 0.0f), "Mirrored");
			mirrored.GetComponent<TransformComponent>().Scale.x = -1.0f;
			mirrored.MarkModified<TransformComponent>();
			x += 1.0f;
		}
	}

	RendererQualitySettings HighQuality()
	{
		return RendererQuality::GetPreset(RendererQualityPreset::High);
	}

	// As a program that just started (nothing another test compiled is there): prepares the scene, renders frames of it and names every
	// pipeline one of them waited for, except those `allowed` accepts. `shows`: whether a frame's statistics have what the scene is
	// there for, which some frame's must. `change` runs before the third frame: what a game does to a scene it shows.
	struct PreparedFrames
	{
		RendererQualitySettings Quality = HighQuality();
		SceneRenderOptions Options;
		std::function<bool(const SceneRendererStats&)> Shows;
		std::function<void()> Change;
		std::function<bool(const std::string&)> Allowed;
	};

	void CheckPreparedFrames(GPUContext& gpu, Scene& scene, const PreparedFrames& frames)
	{
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		// As the programs' renderers do; what a scene needs from its start is there without it.
		SceneRendererSpecification specification = ExactSpecification();
		specification.WaitForPipelines = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		renderer.SetQuality(frames.Quality);
		const uint32_t constructed = pipelines.GetCreatedCounts().GraphicsPipelines;
		PrepareLoadedScene(scene, [&] { return renderer.PreparePipelines(scene, frames.Options, nullptr); });
		CHECK(pipelines.GetCreatedCounts().GraphicsPipelines > constructed);
		const size_t waits = pipelines.GetWaits().size();
		bool shown = false;
		// The camera moves, so that history, motion and what enters the view come and go.
		for (uint32_t frame = 0; frame < 12; frame++)
		{
			if (frame == 2 && frames.Change)
				frames.Change();
			const SceneCamera camera = LookAt(glm::vec3(0.05f * static_cast<float>(frame), 1.0f, 6.0f), glm::vec3(0.0f));
			REQUIRE(renderer.Render(scene, camera, nullptr, frames.Options));
			shown = shown || frames.Shows(renderer.GetStats());
			CHECK_FALSE(renderer.GetStats().MaterialFormsPending);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationWaitsForPipelines);
			gpu.GetDevice().WaitForIdle();
			RunEmptyFrame(gpu); // Structures of rays are built from one device frame to the next
		}
		CHECK(shown);
		for (size_t index = waits; index < pipelines.GetWaits().size(); index++)
		{
			const std::string& name = pipelines.GetWaits()[index];
			CHECK_MESSAGE((frames.Allowed && frames.Allowed(name)), "a frame waited for ", name);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// What measures and colors a lighting view's finished picture: made when one is first shown.
	bool IsLightingViewPass(const std::string& name)
	{
		return name.starts_with("Effects/LightingView") || name.ends_with("Overlay/LightingView.frag");
	}

	// The largest difference of two pictures' half floats, in steps from one to the next (1/1024 to 1/2048 of a value).
	int FindLargestStep(const ReadbackImage& a, const ReadbackImage& b)
	{
		REQUIRE(a.BytesPerPixel == 8);
		REQUIRE(a.Pixels.size() == b.Pixels.size());
		int largest = 0;
		for (size_t index = 0; index + 1 < a.Pixels.size(); index += 2)
		{
			const auto read = [index](const ReadbackImage& image) { return static_cast<int>(image.Pixels[index]) | static_cast<int>(image.Pixels[index + 1]) << 8; };
			largest = std::max(largest, std::abs(read(a) - read(b)));
		}
		return largest;
	}

	// What every case needs: the shared device, an application's threads and the built-in assets the scenes use.
	struct PipelineFixture
	{
		GPUContext GPU;
		ScopedJobSystem Jobs { 3, 1 };
		SceneTestAssets Assets;
		Scene Level;
		PostProcessComponent* PostProcess = nullptr;

		PipelineFixture()
		{
			REQUIRE(GPU.IsValid());
			REQUIRE(Assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
			REQUIRE(Assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
			PostProcess = &Level.CreateEntity("PostProcess").AddComponent<PostProcessComponent>();
		}

		Entity AddLamp(float sourceRadius)
		{
			Entity lamp = AddPointLight(Level, glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(1.0f), 500.0f, 10.0f);
			lamp.GetComponent<PointLightComponent>().CastShadows = true;
			lamp.GetComponent<PointLightComponent>().SourceRadius = sourceRadius;
			lamp.MarkModified<PointLightComponent>();
			return lamp;
		}
	};

	// A renderer of a program in a scene that runs: no frame waits for the pipelines of a kind of material or of a lighting view the scene
	// begins to need, and once they are there the picture is what a renderer that waits for them draws. `mirror`: a mirror shows it too.
	void CheckFormsThatCome(GPUDrivenMode path, bool mirror)
	{
		CAPTURE(static_cast<int>(path));
		CAPTURE(mirror);
		PipelineFixture fixture;
		Scene& scene = fixture.Level;
		fixture.PostProcess->AntiAliasing = false; // Nothing that a picture keeps of the frames before it
		fixture.PostProcess->AutoExposure = false;
		AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		fixture.AddLamp(0.0f);
		AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f, -0.6f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(8.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(-2.0f, 0.0f, 0.0f), "Plain");
		// The first cut out surface is another state of the pipelines, not a form of them: one is there from the start.
		const std::vector<uint8_t> checker = { 255, 255, 255, 255,   255, 255, 255, 0,   255, 255, 255, 0,   255, 255, 255, 255 };
		const AssetHandle holes = fixture.Assets.AddTexture(2, 2, checker, TextureFormat::RGBA8SRGB);
		AddMesh(scene, BuiltinAssets::CubeMesh, AddMaterial(fixture.Assets, [&](MaterialProperties& material)
		{
			material.AlphaMode = MaterialAlphaMode::Mask;
			material.BaseColorMap = holes;
		}), glm::vec3(-3.2f, 0.0f, 0.0f), "Cut out");
		if (mirror)
		{
			AddMirrorSurface(fixture.Assets, scene, glm::vec3(0.0f, -0.55f, 1.5f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec2(4.0f, 2.0f));
			AddMirror(scene, glm::vec3(0.0f, -0.55f, 1.5f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec2(4.0f, 2.0f));
		}

		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		SceneRendererSpecification specification = ExactSpecification();
		specification.GPUDriven = path;
		specification.Quality = HighQuality();
		specification.MaxPlanarReflections = mirror ? 1 : 0;
		specification.SpreadLightingUpdates = false; // A new shadow of the lamp is whole at once, not faded in by the clock
		SceneRendererSpecification waiting = specification;
		specification.WaitForPipelines = false;
		SceneRenderer renderer(specification);
		constexpr uint32_t c_PictureSize = 128;
		renderer.SetViewportSize(c_PictureSize, c_PictureSize);
		PrepareLoadedScene(scene, [&] { return renderer.PreparePipelines(scene, {}, nullptr); });
		const SceneCamera camera = LookAt(glm::vec3(0.4f, 1.6f, 6.0f), glm::vec3(0.0f, -0.2f, 0.0f));
		const auto draw = [&](SceneRenderer& drawing, const SceneRenderOptions& options)
		{
			REQUIRE(drawing.Render(scene, camera, nullptr, options));
			fixture.GPU.GetDevice().WaitForIdle();
		};
		const auto read = [](SceneRenderer& drawn)
		{
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(drawn.GetHDRTexture(), image));
			return image;
		};
		// Draws until `isPending` ends, with no wait but the `allowed`, and returns how many frames that took.
		const auto drawUntil = [&](const SceneRenderOptions& options, bool SceneRendererStats::* isPending, const std::function<bool(const std::string&)>& allowed)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
			const size_t waits = pipelines.GetWaits().size();
			uint32_t frames = 0;
			do
			{
				draw(renderer, options);
				frames++;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (renderer.GetStats().*isPending && std::chrono::steady_clock::now() < deadline);
			CHECK_FALSE(renderer.GetStats().*isPending);
			for (size_t index = waits; index < pipelines.GetWaits().size(); index++)
			{
				const std::string& name = pipelines.GetWaits()[index];
				CHECK_MESSAGE((allowed && allowed(name)), "a frame waited for ", name);
			}
			return frames;
		};
		// A mirror's own pipelines come first: until they are there it does not show.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
		do
			draw(renderer, {});
		while (!renderer.ArePlanarReflectionsReady() && std::chrono::steady_clock::now() < deadline);
		REQUIRE(renderer.ArePlanarReflectionsReady());
		draw(renderer, {});
		CHECK(renderer.GetStats().PlanarReflections == (mirror ? 1 : 0));
		const ReadbackImage before = read(renderer);
		const auto checkPicture = [&](const SceneRenderOptions& options)
		{
			SceneRenderer whole(waiting);
			whole.SetViewportSize(c_PictureSize, c_PictureSize);
			draw(whole, options);
			for (uint32_t frame = 0; !whole.ArePlanarReflectionsReady() && frame < 10000; frame++)
				draw(whole, options);
			draw(whole, options);
			REQUIRE(whole.GetStats().PlanarReflections == renderer.GetStats().PlanarReflections);
			CHECK(FindLargestStep(read(renderer), read(whole)) == 0);
		};

		// Materials of every kind, one of them cut out: the shadows of its casters are drawn again once their holes lie as the projection
		// lays them, though nothing in the scene changed.
		AddMesh(scene, BuiltinAssets::CubeMesh, AddMaterial(fixture.Assets, [&](MaterialProperties& material)
		{
			material.AlphaMode = MaterialAlphaMode::Mask;
			material.BaseColorMap = holes;
			material.UVProjection = MaterialUVProjection::BoxWorld;
			material.UVTiling = glm::vec2(1.7f);
		}), glm::vec3(-0.7f, 0.1f, 0.0f), "Projected");
		AddMesh(scene, BuiltinAssets::CubeMesh, AddMaterial(fixture.Assets, [](MaterialProperties& material) { material.Ripples = 0.5f; }), glm::vec3(0.7f, 0.0f, 0.0f), "Rippling");
		Entity coated = AddMesh(scene, BuiltinAssets::CubeMesh, AddMaterial(fixture.Assets, [](MaterialProperties& material)
		{
			material.Clearcoat = 1.0f;
			material.Roughness = 0.9f;
		}), glm::vec3(2.0f, 0.0f, 0.0f), "Coated");
		CHECK(drawUntil({}, &SceneRendererStats::MaterialFormsPending, nullptr) > 1);
		draw(renderer, {});
		CHECK(FindLargestStep(read(renderer), before) > 100);
		checkPicture({});

		// The last coat leaves, and the pipelines stay as they are.
		scene.DestroyEntity(coated);
		size_t waits = pipelines.GetWaits().size();
		for (uint32_t frame = 0; frame < 4; frame++)
		{
			draw(renderer, {});
			CHECK_FALSE(renderer.GetStats().MaterialFormsPending);
		}
		CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
		checkPicture({});

		// A lighting view: the lit picture until it is there.
		const ReadbackImage lit = read(renderer);
		SceneRenderOptions view;
		view.LightingView = SceneLightingView::Specular; // Lighting would show these white surfaces as they are
		waits = pipelines.GetWaits().size();
		draw(renderer, view);
		CHECK(renderer.GetStats().LightingViewPending);
		CHECK(FindLargestStep(read(renderer), lit) == 0);
		CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
		drawUntil(view, &SceneRendererStats::LightingViewPending, IsLightingViewPass);
		draw(renderer, view);
		CHECK(FindLargestStep(read(renderer), lit) > 100);
		checkPicture(view);
		// And back.
		waits = pipelines.GetWaits().size();
		draw(renderer, {});
		CHECK(FindLargestStep(read(renderer), lit) == 0);
		CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
		CHECK(fixture.GPU.GetNewErrorCount() == 0);
	}

	// Each has pipelines of its own compiled beside the frames; together they are others again: a coat's with the light's field, a mirror's.
	void CheckLightWithForms(GPUDrivenMode path, bool mirror)
	{
		CAPTURE(static_cast<int>(path));
		CAPTURE(mirror);
		PipelineFixture fixture;
		Scene& scene = fixture.Level;
		fixture.PostProcess->GlobalIllumination = true;
		AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f, -0.6f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(8.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(-2.0f, 0.0f, 0.0f), "Plain");
		if (mirror)
		{
			AddMirrorSurface(fixture.Assets, scene, glm::vec3(0.0f, -0.55f, 1.5f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec2(4.0f, 2.0f));
			AddMirror(scene, glm::vec3(0.0f, -0.55f, 1.5f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec2(4.0f, 2.0f));
		}
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		SceneRendererSpecification specification = ExactSpecification();
		specification.GPUDriven = path;
		specification.MaxPlanarReflections = mirror ? 1 : 0;
		specification.WaitForPipelines = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		RendererQualitySettings quality = HighQuality();
		quality.GlobalIllumination = GlobalIlluminationLevel::Off;
		renderer.SetQuality(quality);
		PrepareLoadedScene(scene, [&] { return renderer.PreparePipelines(scene, {}, nullptr); });
		const SceneCamera camera = LookAt(glm::vec3(0.4f, 1.6f, 6.0f), glm::vec3(0.0f, -0.2f, 0.0f));
		const auto draw = [&]
		{
			REQUIRE(renderer.Render(scene, camera));
			fixture.GPU.GetDevice().WaitForIdle();
			RunEmptyFrame(fixture.GPU);
		};
		const auto drawUntil = [&](const std::function<bool()>& isThere)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			do
			{
				draw();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (!isThere() && std::chrono::steady_clock::now() < deadline);
			REQUIRE(isThere());
			// The mirror shows what the frame before had.
			for (uint32_t frame = 0; frame < 3; frame++)
				draw();
		};
		const auto addCube = [&](float x, auto&& set) { return AddMesh(scene, BuiltinAssets::CubeMesh, AddMaterial(fixture.Assets, set), glm::vec3(x, 0.0f, 0.0f), "Special"); };
		const auto shades = [&] { return renderer.GetStats().GlobalIlluminationShaded && !renderer.GetStats().MaterialFormsPending; };
		draw();
		drawUntil([&] { return renderer.ArePlanarReflectionsReady(); });
		CHECK(renderer.GetStats().PlanarReflections == (mirror ? 1 : 0));

		// A coat that left before the light comes is still in the pipelines.
		Entity coated = addCube(0.7f, [](MaterialProperties& material) { material.Clearcoat = 1.0f; });
		size_t waits = pipelines.GetWaits().size();
		drawUntil([&] { return !renderer.GetStats().MaterialFormsPending; });
		scene.DestroyEntity(coated);
		quality.GlobalIllumination = GlobalIlluminationLevel::High;
		renderer.SetQuality(quality);
		// The first rippling material comes after the light's passes began, whether its field is read already or not.
		draw();
		CHECK(renderer.GetStats().GlobalIlluminationWaitsForPipelines);
		drawUntil([&] { return renderer.GetGlobalIlluminationLayout() != nullptr; });
		CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
		waits = pipelines.GetWaits().size();
		addCube(0.7f, [](MaterialProperties& material) { material.Ripples = 0.5f; });
		drawUntil(shades);
		CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));

		// Both in one frame: a projection, and Ultra's near probes.
		waits = pipelines.GetWaits().size();
		addCube(2.0f, [](MaterialProperties& material) { material.UVProjection = MaterialUVProjection::BoxWorld; });
		quality.GlobalIllumination = GlobalIlluminationLevel::Ultra;
		renderer.SetQuality(quality);
		drawUntil([&] { return shades() && renderer.GetStats().GINearProbesShaded; });
		CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
		CHECK(renderer.GetStats().PlanarReflections == (mirror ? 1 : 0));
		CHECK(fixture.GPU.GetNewErrorCount() == 0);
	}

	// The forms of the scene's pipelines against the shader with every form, in every lighting view, on the CPU and the GPU path.
	void CheckFormsDrawTheWhole(bool globalIllumination)
	{
		PipelineFixture fixture;
		// Nothing that follows the clock between two pictures: neither the exposure nor a lamp's shadow, which fades in.
		fixture.PostProcess->AntiAliasing = false;
		fixture.PostProcess->AutoExposure = false;
		AddSurfaces(fixture.Assets, fixture.Level);
		const AssetHandle coats[] = {
			AddMaterial(fixture.Assets, [](MaterialProperties& material) { material.Clearcoat = 1.0f; material.UVProjection = MaterialUVProjection::BoxWorld; }),
			AddMaterial(fixture.Assets, [](MaterialProperties& material) { material.Clearcoat = 0.7f; material.Ripples = 0.5f; }),
			AddMaterial(fixture.Assets, [](MaterialProperties& material) { material.Clearcoat = 1.0f; material.Transmission = 0.8f; }),
			AddMaterial(fixture.Assets, [](MaterialProperties& material) { material.Clearcoat = 1.0f; material.AlphaMode = MaterialAlphaMode::Blend; material.BaseColor.a = 0.5f; }),
		};
		float x = -1.5f;
		for (const AssetHandle coat : coats)
		{
			AddMesh(fixture.Level, BuiltinAssets::CubeMesh, coat, glm::vec3(x, -1.2f, 0.0f), "Coated");
			x += 1.0f;
		}
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		AddPointLight(fixture.Level, glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(1.0f), 500.0f, 10.0f);
		SkyLightComponent& sky = fixture.Level.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Procedural;
		constexpr SceneLightingView c_Views[] = { SceneLightingView::None, SceneLightingView::Lighting, SceneLightingView::AmbientOcclusion, SceneLightingView::Indirect,
			SceneLightingView::Albedo, SceneLightingView::Specular, SceneLightingView::Diffuse, SceneLightingView::Clusters };
		constexpr uint32_t c_PictureSize = 256;
		const SceneCamera camera = LookAt(glm::vec3(0.4f, 0.8f, 5.0f), glm::vec3(0.0f));
		const auto draw = [&](SceneRenderer& renderer, const SceneRenderOptions& options)
		{
			REQUIRE(renderer.Render(fixture.Level, camera, nullptr, options));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			return image;
		};
		// What a game shows is the same to the bit. What only tools draw is compiled with other code around it, and the driver may round
		// it otherwise: up to 7 steps under a rect light, 1 without (NVIDIA 621.01).
		constexpr int c_Rounding = 16;
		TestSkinningPoses poses;
		REQUIRE(fixture.Level.RegisterService<ISkinningPoses>(poses));
		// Each adds what the forward draws of the ones before have other shaders without.
		enum class Content { Surfaces, RectLight, DecalAndCharacter, GlobalIllumination };
		for (const Content content : { Content::Surfaces, Content::RectLight, Content::DecalAndCharacter, Content::GlobalIllumination })
		{
			if (content == Content::RectLight)
				AddBoxLight(fixture.Level, glm::vec3(1.0f, 2.0f, 1.0f));
			if (content == Content::DecalAndCharacter)
			{
				Entity decal = fixture.Level.CreateEntity("Decal");
				decal.GetComponent<TransformComponent>().Translation = glm::vec3(-0.5f, -0.7f, 0.5f);
				DecalComponent& paint = decal.AddComponent<DecalComponent>();
				paint.Material = AddMaterial(fixture.Assets, [](MaterialProperties& material) { material.BaseColor = glm::vec4(0.1f, 0.2f, 0.9f, 1.0f); });
				paint.Size = glm::vec3(3.0f, 3.0f, 1.0f);
				const AssetHandle tube = fixture.Assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.5f, .Radius = 0.15f }), "Tube");
				Entity arm = AddMesh(fixture.Level, tube, coats[0], glm::vec3(0.0f, -0.6f, 1.5f), "Arm");
				arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
				poses.Poses[arm.GetHandle()] = BentChain(3, 1, 0.5f);
			}
			if (content == Content::GlobalIllumination)
				fixture.PostProcess->GlobalIllumination = true;
			// Without it the content before it is drawn, each addition in turn; with it, all of the content once more.
			if ((content == Content::GlobalIllumination) != globalIllumination)
				continue;
			for (const GPUDrivenMode path : { GPUDrivenMode::Off, GPUDrivenMode::Auto })
			{
				CAPTURE(static_cast<int>(content));
				CAPTURE(static_cast<int>(path));
				SceneRendererSpecification specification = ExactSpecification();
				specification.GPUDriven = path;
				if (content == Content::GlobalIllumination)
					specification.Quality = HighQuality();
				SceneRenderer renderer(specification);
				specification.WholeMaterialForms = true;
				SceneRenderer whole(specification);
				renderer.SetViewportSize(c_PictureSize, c_PictureSize);
				whole.SetViewportSize(c_PictureSize, c_PictureSize);
				for (const SceneLightingView view : c_Views)
				{
					CAPTURE(static_cast<int>(view));
					SceneRenderOptions options;
					options.LightingView = view;
					CHECK(FindLargestStep(draw(renderer, options), draw(whole, options)) <= (view == SceneLightingView::None ? 0 : c_Rounding));
				}
				CHECK(renderer.GetStats().DecalShading == (content >= Content::DecalAndCharacter));
				CHECK(renderer.GetStats().GlobalIllumination == (content == Content::GlobalIllumination));
				SceneRenderOptions capture;
				capture.ProbeCapture = true;
				CHECK(FindLargestStep(draw(renderer, capture), draw(whole, capture)) <= c_Rounding);
				CHECK(FindLargestStep(draw(renderer, {}), draw(whole, capture)) > 100); // A capture leaves the lights' highlights out
			}
		}
		CHECK(fixture.GPU.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.SceneRenderer.Pipelines")
{
	// The samples' scenes: outdoors, drawn with temporal anti-aliasing.
	TEST_CASE("The first frames of a prepared scene compile nothing: a sun and a sky, with temporal anti-aliasing and reflections")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::TAA;
		fixture.PostProcess->ScreenSpaceReflections = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		SkyLightComponent& sky = fixture.Level.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Atmosphere;
		sky.AerialPerspective = true;
		Entity sign = fixture.Level.CreateEntity("Sign");
		sign.AddComponent<TextComponent>().Text = "Sign";
		CheckPreparedFrames(fixture.GPU, fixture.Level, { .Shows = [](const SceneRendererStats& stats)
		{
			return stats.TemporalAntiAliasing && stats.ScreenSpaceReflections && stats.Atmosphere && stats.AerialPerspective && stats.ShadowMapSize > 0 && stats.Texts > 0;
		} });
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: a room of lamps and panels, with a decal and a reflection probe")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::TAA;
		fixture.PostProcess->ScreenSpaceReflections = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		fixture.AddLamp(0.1f);
		AddBoxLight(fixture.Level, glm::vec3(1.0f, 2.0f, 1.0f));
		Entity decal = fixture.Level.CreateEntity("Decal");
		decal.GetComponent<TransformComponent>().Translation = glm::vec3(-3.0f, 0.5f, 0.0f);
		decal.AddComponent<DecalComponent>().Material = BuiltinAssets::DefaultMaterial;
		ReflectionProbeComponent& probe = fixture.Level.CreateEntity("Probe").AddComponent<ReflectionProbeComponent>();
		probe.Capture = fixture.Assets.Add(CreateEnvironmentTexture(glm::vec3(0.5f, 0.4f, 0.3f), glm::vec3(0.1f)), "Capture");
		probe.Extents = glm::vec3(8.0f);
		CheckPreparedFrames(fixture.GPU, fixture.Level, { .Shows = [](const SceneRendererStats& stats)
		{
			return stats.TemporalAntiAliasing && stats.ScreenSpaceReflections && stats.LocalShadowLights >= 2 && stats.AreaShadowMasks > 0 && stats.DecalShading
				&& stats.ReflectionProbes == 1 && stats.ReflectionProbesPending == 0;
		} });
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: Medium quality, whose reflections come in a checkerboard")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::TAA;
		fixture.PostProcess->ScreenSpaceReflections = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		const RendererQualitySettings medium = RendererQuality::GetPreset(RendererQualityPreset::Medium);
		REQUIRE(medium.Reflections == ReflectionsQuality::Checkerboard);
		CheckPreparedFrames(fixture.GPU, fixture.Level, { .Quality = medium, .Shows = [](const SceneRendererStats& stats)
		{
			return stats.TemporalAntiAliasing && stats.ScreenSpaceReflections;
		} });
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: the lowest quality, with fast approximate anti-aliasing and text")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::FXAA;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		AddPointLight(fixture.Level, glm::vec3(0.0f, 2.0f, 2.0f), glm::vec3(1.0f), 500.0f, 10.0f);
		fixture.Level.CreateEntity("Text").AddComponent<TextComponent>().Text = "Text";
		CheckPreparedFrames(fixture.GPU, fixture.Level, { .Quality = RendererQuality::GetPreset(RendererQualityPreset::Low), .Shows = [](const SceneRendererStats& stats)
		{
			return !stats.TemporalAntiAliasing && stats.Texts > 0;
		} });
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: morphological anti-aliasing, motion blur and an environment")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::Morphological;
		fixture.PostProcess->MotionBlur = true;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		fixture.Level.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Procedural;
		PreparedFrames frames;
		frames.Options.MotionBlur = true;
		frames.Shows = [](const SceneRendererStats& stats) { return stats.MotionHistory && stats.EnvironmentLighting; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: an editor's view of an unlit scene")
	{
		PipelineFixture fixture;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		PreparedFrames frames;
		frames.Options.PreviewEnvironment = true;
		frames.Options.ShowGrid = true;
		frames.Shows = [](const SceneRendererStats& stats) { return stats.PreviewLighting && stats.EnvironmentLighting; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("The first frames of a prepared scene compile nothing: a lamp's prefab under the preview's sun and sky")
	{
		PipelineFixture fixture;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Lamp");
		fixture.AddLamp(0.0f);
		PreparedFrames frames;
		frames.Options.PreviewEnvironment = true;
		frames.Options.PreviewWhatIsMissing = true;
		frames.Shows = [](const SceneRendererStats& stats) { return stats.PreviewLighting && stats.ShadowMapSize > 0 && stats.LocalShadowLights == 1; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("Lights that are off while the scene is prepared are switched on without compiling anything")
	{
		PipelineFixture fixture;
		AddSurfaces(fixture.Assets, fixture.Level);
		Entity lamp = fixture.AddLamp(0.1f);
		Entity panel = AddBoxLight(fixture.Level, glm::vec3(1.0f, 2.0f, 1.0f));
		Entity sun = AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 0.0f);
		lamp.SetActive(false);
		const float luminance = panel.GetComponent<RectLightComponent>().Intensity;
		panel.GetComponent<RectLightComponent>().Intensity = 0.0f;
		panel.MarkModified<RectLightComponent>();
		PreparedFrames frames;
		frames.Change = [&]
		{
			lamp.SetActive(true);
			panel.GetComponent<RectLightComponent>().Intensity = luminance;
			panel.MarkModified<RectLightComponent>();
			sun.GetComponent<DirectionalLightComponent>().Intensity = 5.0f;
			sun.MarkModified<DirectionalLightComponent>();
		};
		frames.Shows = [](const SceneRendererStats& stats) { return stats.LocalShadowLights == 2 && stats.AreaShadowMasks > 0 && stats.ShadowMapSize > 0; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	// Menus, HUDs and signs come from prefabs the game's scripts spawn.
	TEST_CASE("The first canvases that come after the scene was prepared compile nothing")
	{
		PipelineFixture fixture;
		fixture.PostProcess->AntiAliasingMethod = AntiAliasingMode::TAA;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		const auto addCanvas = [&](UICanvasRenderMode mode)
		{
			Entity canvas = fixture.Level.CreateEntity("Canvas");
			canvas.AddComponent<UIRectComponent>();
			UICanvasComponent& component = canvas.AddComponent<UICanvasComponent>();
			component.ScaleMode = UICanvasScaleMode::ConstantPixelSize;
			component.RenderMode = mode;
			Entity image = fixture.Level.CreateChildEntity(canvas, "Image");
			image.AddComponent<UIRectComponent>().Size = glm::vec2(32.0f);
			image.AddComponent<UIImageComponent>();
		};
		PreparedFrames frames;
		frames.Change = [&]
		{
			addCanvas(UICanvasRenderMode::ScreenSpace);
			addCanvas(UICanvasRenderMode::WorldSpace);
		};
		frames.Shows = [](const SceneRendererStats& stats) { return stats.TemporalAntiAliasing && stats.Overlays.Canvases == 2; };
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("The first frames of a prepared scene with global illumination compile nothing, whether its rays march or are traced")
	{
		PipelineFixture fixture;
		fixture.PostProcess->GlobalIllumination = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		// Ultra has its near probes too.
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::Low, GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra, GlobalIlluminationLevel::LowTraced,
			GlobalIlluminationLevel::HighTraced, GlobalIlluminationLevel::UltraTraced })
		{
			CAPTURE(static_cast<int>(level));
			// Without ray queries the traced levels march.
			const bool traced = RendererQuality::GetMarchedGlobalIllumination(level) != level && fixture.GPU.GetDevice().GetInfo().SupportsRayQuery;
			PreparedFrames frames;
			frames.Quality.GlobalIllumination = level;
			frames.Shows = [traced](const SceneRendererStats& stats) { return stats.GlobalIllumination && stats.GlobalIlluminationRays == traced; };
			CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
		}
	}

	TEST_CASE("Global illumination switched on in a running view comes once its pipelines are compiled, and no frame waits for them")
	{
		PipelineFixture fixture;
		fixture.PostProcess->GlobalIllumination = true;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		SceneRendererSpecification specification = ExactSpecification();
		specification.WaitForPipelines = false;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		RendererQualitySettings quality = HighQuality();
		quality.GlobalIllumination = GlobalIlluminationLevel::Off;
		renderer.SetQuality(quality);
		PrepareLoadedScene(fixture.Level, [&] { return renderer.PreparePipelines(fixture.Level, {}, nullptr); });
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f));
		REQUIRE(renderer.Render(fixture.Level, camera));
		const size_t waits = pipelines.GetWaits().size();
		// Renders until a frame has the light of `level`; the first after the change cannot, unless nothing was left to compile.
		const auto switchTo = [&](GlobalIlluminationLevel level, bool before)
		{
			CAPTURE(static_cast<int>(level));
			quality.GlobalIllumination = level;
			renderer.SetQuality(quality);
			const GlobalIlluminationLayout wanted = *GlobalIllumination::ComputeLayout(level);
			const auto arrived = [&]
			{
				const GlobalIlluminationLayout* layout = renderer.GetGlobalIlluminationLayout();
				return layout && layout->Levels.size() == wanted.Levels.size() && layout->Levels.front().Dimensions == wanted.Levels.front().Dimensions
					&& layout->NearProbes.Cascades.size() == wanted.NearProbes.Cascades.size() && layout->Rays == wanted.Rays;
			};
			REQUIRE(renderer.Render(fixture.Level, camera));
			CHECK_FALSE(arrived());
			CHECK(renderer.GetStats().GlobalIllumination == before); // As the view was
			CHECK(renderer.GetStats().GlobalIlluminationWaitsForPipelines);
			CHECK(renderer.GetStats().GlobalIlluminationPending);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationSettled);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			while (!arrived() && std::chrono::steady_clock::now() < deadline)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				REQUIRE(renderer.Render(fixture.Level, camera));
				fixture.GPU.GetDevice().WaitForIdle();
				RunEmptyFrame(fixture.GPU);
			}
			CHECK(arrived());
			CHECK(renderer.GetStats().GlobalIllumination);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationWaitsForPipelines);
			// The light before this one settles: that says nothing of the next.
			for (uint32_t frame = 0; frame < RenderData::c_GIMaxSettleFrames + 16 && !renderer.GetStats().GlobalIlluminationSettled; frame++)
			{
				REQUIRE(renderer.Render(fixture.Level, camera));
				fixture.GPU.GetDevice().WaitForIdle();
				RunEmptyFrame(fixture.GPU);
			}
			CHECK(renderer.GetStats().GlobalIlluminationSettled);
			CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
		};
		switchTo(GlobalIlluminationLevel::High, false);
		switchTo(GlobalIlluminationLevel::Ultra, true); // High's light until Ultra's near probes can be drawn
		// The rays' passes, and the structures' and skinning's pipelines they need.
		if (fixture.GPU.GetDevice().GetInfo().SupportsRayQuery)
			switchTo(GlobalIlluminationLevel::HighTraced, true);
		// Off is off at once.
		quality.GlobalIllumination = GlobalIlluminationLevel::Off;
		renderer.SetQuality(quality);
		CHECK_FALSE(renderer.GetGlobalIlluminationLayout());
		REQUIRE(renderer.Render(fixture.Level, camera));
		CHECK_FALSE(renderer.GetStats().GlobalIllumination);
		CHECK(renderer.GetStats().GlobalIlluminationSettled);

		// A renderer of single pictures has it in the frame that asks for it.
		pipelines.Clear();
		SceneRenderer pictures(ExactSpecification());
		pictures.SetViewportSize(c_Size, c_Size);
		quality.GlobalIllumination = GlobalIlluminationLevel::High;
		pictures.SetQuality(quality);
		REQUIRE(pictures.Render(fixture.Level, camera));
		CHECK(pictures.GetStats().GlobalIllumination);
		CHECK(fixture.GPU.GetNewErrorCount() == 0);
	}

	TEST_CASE("Global illumination and the first materials of a kind that come to a running view together stop no frame, on the CPU and the GPU path")
	{
		CheckLightWithForms(GPUDrivenMode::Off, false);
		CheckLightWithForms(GPUDrivenMode::Auto, false);
	}

	TEST_CASE("Global illumination and the first materials of a kind that come while a mirror shows the scene stop no frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		CheckLightWithForms(GPUDrivenMode::Auto, true);
	}

	TEST_CASE("A view of global illumination in a scene without it shows the lit picture until its passes are compiled, and no frame waits for them")
	{
		for (const SceneLightingView view : { SceneLightingView::GlobalIllumination, SceneLightingView::Voxels })
		{
			CAPTURE(static_cast<int>(view));
			PipelineFixture fixture;
			fixture.PostProcess->AntiAliasing = false;
			fixture.PostProcess->AutoExposure = false;
			AddSurfaces(fixture.Assets, fixture.Level);
			AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
			PipelineCache& pipelines = Renderer::GetPipelines();
			pipelines.Clear();
			SceneRendererSpecification specification = ExactSpecification();
			specification.Quality = HighQuality();
			specification.WaitForPipelines = false;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			PrepareLoadedScene(fixture.Level, [&] { return renderer.PreparePipelines(fixture.Level, {}, nullptr); });
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f));
			const auto draw = [&](SceneRenderer& drawing, const SceneRenderOptions& options)
			{
				REQUIRE(drawing.Render(fixture.Level, camera, nullptr, options));
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(drawing.GetHDRTexture(), image));
				RunEmptyFrame(fixture.GPU);
				return image;
			};
			const ReadbackImage lit = draw(renderer, {});
			SceneRenderOptions options;
			options.LightingView = view;
			const size_t waits = pipelines.GetWaits().size();
			CHECK(FindLargestStep(draw(renderer, options), lit) == 0);
			CHECK(renderer.GetStats().LightingViewPending);
			CHECK_FALSE(renderer.GetStats().GlobalIllumination);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			while (!renderer.GetStats().GlobalIllumination && std::chrono::steady_clock::now() < deadline)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				static_cast<void>(draw(renderer, options));
			}
			CHECK(renderer.GetStats().GlobalIllumination);
			static_cast<void>(draw(renderer, options));
			// What finishes a view's picture is made when one is first shown.
			for (size_t index = waits; index < pipelines.GetWaits().size(); index++)
			{
				const std::string& name = pipelines.GetWaits()[index];
				CHECK_MESSAGE((IsLightingViewPass(name) || name.ends_with("GI/VoxelView.frag")), "a frame waited for ", name);
			}

			// A renderer of single pictures has it in its first frame.
			pipelines.Clear();
			SceneRendererSpecification single = ExactSpecification();
			single.Quality = HighQuality();
			SceneRenderer pictures(single);
			pictures.SetViewportSize(c_Size, c_Size);
			static_cast<void>(draw(pictures, options));
			CHECK(pictures.GetStats().GlobalIllumination);
			CHECK(fixture.GPU.GetNewErrorCount() == 0);
		}
	}

	TEST_CASE("A renderer of a game compiles what only tools draw with when a frame asks for it, never before")
	{
		PipelineFixture fixture;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		SceneRendererSpecification specification = ExactSpecification();
		specification.EntityIDs = false;
		PipelineCache& pipelines = Renderer::GetPipelines();
		const auto countCompiled = [&](const SceneRenderOptions& options)
		{
			pipelines.Clear();
			const uint32_t before = pipelines.GetCreatedCounts().GraphicsPipelines;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			PrepareLoadedScene(fixture.Level, [&] { return renderer.PreparePipelines(fixture.Level, options, nullptr); });
			const size_t waits = pipelines.GetWaits().size();
			REQUIRE(renderer.Render(fixture.Level, LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f)), nullptr, options));
			CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "a frame waited for ", DescribeWaitsSince(waits));
			return pipelines.GetCreatedCounts().GraphicsPipelines - before;
		};
		SceneRenderOptions tools;
		tools.ShowGrid = true;
		const uint32_t game = countCompiled({});
		CHECK(countCompiled(tools) > game);
		CHECK(fixture.GPU.GetNewErrorCount() == 0);
	}

	// The debug views of the lighting and reflection probes' captures: a form of the forward shaders that games never draw with.
	TEST_CASE("A view of the lighting and a probe's capture are prepared with their scene")
	{
		PipelineFixture fixture;
		AddSurfaces(fixture.Assets, fixture.Level);
		AddSun(fixture.Level, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		PreparedFrames frames;
		frames.Options.LightingView = SceneLightingView::Specular;
		frames.Shows = [](const SceneRendererStats& stats) { return stats.ShadowMapSize > 0; };
		frames.Allowed = IsLightingViewPass;
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
		frames.Options = {};
		frames.Options.ProbeCapture = true;
		frames.Allowed = nullptr;
		CheckPreparedFrames(fixture.GPU, fixture.Level, frames);
	}

	TEST_CASE("The first materials of a kind and a lighting view that come while a scene runs stop no frame, on the CPU and the GPU path")
	{
		CheckFormsThatCome(GPUDrivenMode::Off, false);
		CheckFormsThatCome(GPUDrivenMode::Auto, false);
	}

	TEST_CASE("The first materials of a kind and a lighting view that come while a mirror shows the scene stop no frame")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		CheckFormsThatCome(GPUDrivenMode::Auto, true);
	}

	TEST_CASE("A pipeline holds only what its draws' materials and its frame need")
	{
		PipelineFixture fixture;
		PipelineCache& pipelines = Renderer::GetPipelines();
		// The specializations a scene's first frame makes: none of the shader without any form.
		const auto countForms = [&](Scene& scene, const SceneRenderOptions& options)
		{
			pipelines.Clear();
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			const uint32_t before = pipelines.GetCreatedCounts().ShaderSpecializations;
			REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f)), nullptr, options));
			return pipelines.GetCreatedCounts().ShaderSpecializations - before;
		};
		SceneRenderOptions view;
		view.LightingView = SceneLightingView::Lighting;
		SceneRenderOptions capture;
		capture.ProbeCapture = true;
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		CHECK(countForms(fixture.Level, {}) == 0);
		CHECK(countForms(fixture.Level, view) == 1);
		CHECK(countForms(fixture.Level, capture) == 1);
		// A coated cube beside it: the opaque pass of its draws alone, not the prepass, which reads no coat.
		const AssetHandle coated = AddMaterial(fixture.Assets, [](MaterialProperties& material) { material.Clearcoat = 1.0f; });
		AddMesh(fixture.Level, BuiltinAssets::CubeMesh, coated, glm::vec3(1.5f, 0.0f, 0.0f), "Coated");
		CHECK(countForms(fixture.Level, {}) == 1);
		CHECK(countForms(fixture.Level, view) == 2);
		CHECK(fixture.GPU.GetNewErrorCount() == 0);
	}

	TEST_CASE("The pipelines' forms draw what the whole shader draws, to the bit")
	{
		CheckFormsDrawTheWhole(false);
	}

	TEST_CASE("The pipelines' forms draw what the whole shader draws with global illumination too, to the bit")
	{
		CheckFormsDrawTheWhole(true);
	}

	TEST_CASE("The first character that comes into a prepared scene compiles nothing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		// The project has characters; the scene, at first, has none.
		assets.Add(CreateRef<NamedSkeleton>(), "Skeleton");
		Scene scene;
		AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		AddSun(scene, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		TestSkinningPoses poses;
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));

		PipelineCache& pipelines = Renderer::GetPipelines();
		pipelines.Clear();
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		PrepareLoadedScene(scene, [&] { return renderer.PreparePipelines(scene, {}, nullptr); });
		const size_t waits = pipelines.GetWaits().size();
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.0f, 6.0f), glm::vec3(0.0f));
		REQUIRE(renderer.Render(scene, camera));
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.5f, .Radius = 0.15f }), "Tube");
		Entity arm = AddMesh(scene, tube, UUID::Null(), glm::vec3(1.0f, 0.0f, 0.0f), "Arm");
		arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
		poses.Poses[arm.GetHandle()] = BentChain(3, 1, 0.5f);
		for (uint32_t frame = 0; frame < 6; frame++)
		{
			REQUIRE(renderer.Render(scene, camera));
			CHECK_MESSAGE(pipelines.GetWaits().size() == waits, "frame ", frame, " waited for ", DescribeWaitsSince(waits));
			gpu.GetDevice().WaitForIdle();
		}
		CHECK_FALSE(poses.Reported.empty()); // It was drawn
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Preparing asks for what a scene needs, and for nothing without its copy on the GPU")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		ScopedJobSystem jobs(3, 1);
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::DefaultMaterial));
		PipelineCache& pipelines = Renderer::GetPipelines();
		const auto countPrepared = [&](Scene& scene)
		{
			pipelines.Clear();
			SceneRenderer renderer(ExactSpecification());
			const PipelineCache::Counts before = pipelines.GetCreatedCounts();
			PrepareLoadedScene(scene, [&] { return renderer.PreparePipelines(scene, {}, nullptr); });
			const PipelineCache::Counts& after = pipelines.GetCreatedCounts();
			return after.GraphicsPipelines + after.ComputePipelines - before.GraphicsPipelines - before.ComputePipelines;
		};
		Scene plain;
		AddNeutralPostProcess(plain);
		AddMesh(plain, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f), "Cube");
		{
			SceneRenderer renderer(ExactSpecification());
			const uint64_t requests = pipelines.GetPrepareRequestCount();
			CHECK(renderer.PreparePipelines(plain, {}, nullptr));
			CHECK(pipelines.GetPrepareRequestCount() == requests);
		}
		Scene lit;
		AddNeutralPostProcess(lit);
		AddSurfaces(assets, lit);
		AddSun(lit, glm::vec3(-0.3f, -1.0f, -0.4f), 5.0f);
		AddBoxLight(lit, glm::vec3(1.0f, 2.0f, 1.0f));
		const uint32_t few = countPrepared(plain);
		const uint32_t many = countPrepared(lit);
		CHECK(few > 0);
		CHECK(many > few * 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
