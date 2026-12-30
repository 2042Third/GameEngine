#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/GIScenes.h"
#include "Renderer/PlanarReflectionTestUtils.h"
#include "Strata/Renderer/PipelineCache.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using PlanarState = PlanarReflectionOrder::State;

namespace
{

	constexpr uint32_t c_Size = 160;
	const glm::quat c_Flat = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

	// Renders a moving view of a scene without mirrors, by a renderer that draws none and by one that would, and with a mirror: the
	// view's own picture is the same bits each time. `full`: with what two renderers of a scene could most disturb in each other,
	// histories, a metered exposure and traced light.
	void CheckViewUnchanged(GPUContext& gpu, bool full)
	{
		SceneTestAssets assets;
		TestSkinningPoses poses;
		Scene scene;
		FillMirrorScene(assets, scene, poses, glm::vec3(0.0f), c_Flat);
		if (full)
		{
			PostProcessComponent& postProcess = GetPostProcess(scene);
			postProcess.AntiAliasing = true;
			postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
			postProcess.AutoExposure = true;
			postProcess.AmbientOcclusion = true;
			postProcess.Bloom = true;
			postProcess.GlobalIllumination = true;
			postProcess.ScreenSpaceReflections = true;
			SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.Source = SkyLightSource::Procedural;
		}
		const auto camera = [](uint32_t frame) { return LookAt(glm::vec3(0.6f + 0.05f * static_cast<float>(frame), 2.5f, 4.5f), glm::vec3(0.0f, 0.2f, 0.0f)); };
		SceneRenderOptions options;
		options.AdaptationSeconds = 1.0f / 60.0f;
		constexpr uint32_t c_Frames = 4;
		const auto render = [&](uint32_t planes, std::vector<ReadbackImage>& images)
		{
			SceneRendererSpecification specification = MirrorSpecification(planes);
			specification.TemporalAntiAliasing = full;
			specification.Quality = RendererQuality::GetPreset(full ? RendererQualityPreset::High : RendererQualityPreset::Medium);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			for (uint32_t frame = 0; frame < c_Frames; frame++)
				images.push_back(RenderToImage(renderer, scene, camera(frame), options));
			CHECK(renderer.GetStats().TemporalAntiAliasing == full);
			CHECK(renderer.GetStats().GlobalIllumination == full);
			return renderer.GetStats().PlanarReflections;
		};
		std::vector<ReadbackImage> without;
		CHECK(render(0, without) == 0);
		// A scene without a plane makes no renderer and no pipeline for one that could draw them. The cache is every test's: what an
		// earlier one compiled counts as no creation, but asking for it does count.
		const PipelineCache::Counts before = Renderer::GetPipelines().GetCreatedCounts();
		const uint64_t requests = Renderer::GetPipelines().GetPrepareRequestCount();
		std::vector<ReadbackImage> allowed;
		CHECK(render(2, allowed) == 0);
		CHECK(Renderer::GetPipelines().GetCreatedCounts().GraphicsPipelines == before.GraphicsPipelines);
		CHECK(Renderer::GetPipelines().GetCreatedCounts().ComputePipelines == before.ComputePipelines);
		CHECK(Renderer::GetPipelines().GetPrepareRequestCount() == requests);
		AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(5.0f));
		std::vector<ReadbackImage> with;
		CHECK(render(2, with) == (gpu.GetDevice().GetInfo().SupportsClipDistance ? 1u : 0u));
		for (uint32_t frame = 0; frame < c_Frames; frame++)
		{
			CAPTURE(frame);
			CHECK(MaxDifference(without[frame], allowed[frame]) == 0);
			CHECK(MaxDifference(without[frame], with[frame]) == 0);
		}
		scene.UnregisterService<ISkinningPoses>(poses);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	// `temporal`: its frames have motion vectors, for which the passes have forms of their own. `rippling`: water, box-projected and coated blocks,
	// with screen-space reflections for `reflections` (whose surface target is there before the mirror shows). The cache is every test's, so
	// both draw them in a state of their own: double-sided, or mirrored.
	void CheckPreparation(GPUContext& gpu, bool temporal, bool rippling = false, bool reflections = false)
	{
		ScopedJobSystem jobs(2, 1); // The pipelines compile beside the frames, as in a program
		SceneTestAssets assets;
		TestSkinningPoses poses;
		Scene scene;
		FillMirrorScene(assets, scene, poses, glm::vec3(0.0f), c_Flat, false);
		GetPostProcess(scene).AntiAliasing = temporal;
		GetPostProcess(scene).AntiAliasingMethod = AntiAliasingMode::TAA;
		if (rippling)
		{
			GetPostProcess(scene).ScreenSpaceReflections = reflections;
			MaterialProperties water = PerfectMirror();
			water.Ripples = 0.2f;
			water.DoubleSided = !reflections;
			const float side = reflections ? -1.0f : 1.0f;
			AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(water), glm::vec3(0.0f, -0.02f, 0.0f), "Water").GetComponent<TransformComponent>().Scale = glm::vec3(7.0f * side, 1.0f, 7.0f);
			MaterialProperties block;
			block.UVProjection = MaterialUVProjection::BoxObject;
			block.DoubleSided = !reflections;
			AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(block), glm::vec3(-1.5f, 1.0f, -1.5f), "Block").GetComponent<TransformComponent>().Scale = glm::vec3(side, 1.0f, 1.0f);
			block.UVProjection = MaterialUVProjection::Mesh;
			block.Clearcoat = 1.0f;
			AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(block), glm::vec3(1.5f, 1.0f, -1.5f), "Coated").GetComponent<TransformComponent>().Scale = glm::vec3(side, 1.0f, 1.0f);
		}
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(5.0f));
		// Decals far below: the scene has some, and neither view does.
		Entity decal = scene.CreateEntity("Decal");
		decal.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -200.0f, 0.0f);
		decal.AddComponent<DecalComponent>().Material = assets.AddMaterial(MaterialProperties {});
		const glm::vec3 eye(0.6f, 2.5f, 4.5f);
		// The view of the scene in which the mirror is behind the camera's back is one from below it.
		const SceneCamera away = LookAt(glm::vec3(0.6f, -2.0f, 6.0f), glm::vec3(0.0f, 0.5f, 0.0f));
		const SceneCamera toward = LookAt(eye, glm::vec3(0.0f, 0.2f, 0.0f));
		SceneRendererSpecification specification = MirrorSpecification();
		specification.SpreadLightingUpdates = true;
		specification.TemporalAntiAliasing = temporal;
		if (reflections)
			specification.Quality.Reflections = ReflectionsQuality::SpatialHigh;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);

		// The first frame shows the mirror while its view is still being prepared.
		const uint64_t requests = Renderer::GetPipelines().GetPrepareRequestCount();
		REQUIRE(renderer.Render(scene, toward));
		const PipelineCache::Counts first = Renderer::GetPipelines().GetCreatedCounts();
		CHECK(FindReflection(renderer, mirror).State == PlanarState::Preparing);
		CHECK(renderer.GetStats().PlanarReflections == 0);
		// Turned away, it goes on; what the view needs is there once the mirror shows.
		const auto inAMinute = []() { return std::chrono::steady_clock::now() + std::chrono::seconds(60); };
		auto deadline = inAMinute();
		while (!renderer.ArePlanarReflectionsReady() && std::chrono::steady_clock::now() < deadline)
		{
			REQUIRE(renderer.Render(scene, away));
			CHECK(FindReflection(renderer, mirror).State == PlanarState::BehindMirror);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(renderer.ArePlanarReflectionsReady());
		const PipelineCache::Counts before = Renderer::GetPipelines().GetCreatedCounts();
		// The mirrored view's renderer adds the clipped forms of the scene's pipelines; the first frame asked for every compute pass.
		MESSAGE("pipelines made for the mirrored view: ", before.GraphicsPipelines - first.GraphicsPipelines, " graphics, ",
			before.ComputePipelines - first.ComputePipelines, " compute");
		CHECK(before.ComputePipelines == first.ComputePipelines);
		CHECK(Renderer::GetPipelines().GetPrepareRequestCount() > requests);
		REQUIRE(renderer.Render(scene, toward));
		CHECK(FindReflection(renderer, mirror).State == PlanarState::Drawn);
		CHECK(renderer.GetStats().TemporalAntiAliasing == temporal);
		CHECK(Renderer::GetPipelines().GetCreatedCounts().GraphicsPipelines == before.GraphicsPipelines);
		CHECK(Renderer::GetPipelines().GetCreatedCounts().ComputePipelines == before.ComputePipelines);

		// A decal comes into the mirror: once another renderer has compiled the ordinary forms that lay it, nothing is missing.
		decal.GetComponent<TransformComponent>().Translation = glm::vec3(-1.2f, 0.8f, -0.8f);
		decal.MarkModified<TransformComponent>();
		specification.MaxPlanarReflections = 0;
		SceneRenderer plain(specification);
		plain.SetViewportSize(c_Size, c_Size);
		REQUIRE(plain.Render(scene, toward));
		REQUIRE(plain.GetStats().DecalShading);
		const PipelineCache::Counts withDecals = Renderer::GetPipelines().GetCreatedCounts();
		REQUIRE(renderer.Render(scene, toward));
		CHECK(renderer.GetStats().DecalShading);
		CHECK(Renderer::GetPipelines().GetCreatedCounts().GraphicsPipelines == withDecals.GraphicsPipelines);

		// Turned away and back, the plane finds its view as it left it.
		nvrhi::ITexture* picture = FindReflection(renderer, mirror).Color;
		REQUIRE(renderer.Render(scene, away));
		REQUIRE(renderer.Render(scene, toward));
		CHECK(FindReflection(renderer, mirror).Color == picture);

		// A hidden view lets its targets go, its mirrors' too, and shows the mirror again in its next frame.
		renderer.SetViewportSize(0, 0);
		CHECK_FALSE(renderer.Render(scene, toward));
		renderer.SetViewportSize(c_Size, c_Size);
		REQUIRE(renderer.Render(scene, toward));
		CHECK(FindReflection(renderer, mirror).State == PlanarState::Drawn);

		// The last plane gone, the view goes once the GPU has finished with it, without a wait for the device, and one that comes back
		// is drawn again.
		CHECK(renderer.GetStats().PlanarViews == 1);
		CHECK(renderer.GetStats().RetiredPlanarViews == 0);
		const uint64_t waits = gpu.GetDevice().GetCounters().IdleWaits;
		scene.DestroyEntity(mirror);
		REQUIRE(renderer.Render(scene, toward));
		CHECK(renderer.GetPlanarReflections().empty());
		CHECK(renderer.ArePlanarReflectionsReady());
		CHECK(renderer.GetStats().PlanarViews == 0);
		CHECK(renderer.GetStats().RetiredPlanarViews == 1);
		gpu.GetNvrhiDevice()->waitForIdle(); // The test's own, past the counter
		REQUIRE(renderer.Render(scene, toward));
		CHECK(renderer.GetStats().RetiredPlanarViews == 0);
		CHECK(gpu.GetDevice().GetCounters().IdleWaits == waits);
		deadline = inAMinute();
		mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(5.0f));
		do
		{
			REQUIRE(renderer.Render(scene, toward));
		} while (FindReflection(renderer, mirror).State != PlanarState::Drawn && std::chrono::steady_clock::now() < deadline);
		CHECK(FindReflection(renderer, mirror).State == PlanarState::Drawn);

		// Another scene (a level after its loading screen) draws with other pipelines: its mirror waits for a frame of it.
		Scene next;
		AddNeutralPostProcess(next);
		const Entity nextMirror = AddMirror(next, glm::vec3(0.0f), c_Flat, glm::vec2(5.0f));
		REQUIRE(renderer.Render(next, toward));
		CHECK(FindReflection(renderer, nextMirror).State == PlanarState::Preparing);
		CHECK_FALSE(renderer.ArePlanarReflectionsReady());
		deadline = inAMinute();
		do
		{
			REQUIRE(renderer.Render(next, toward));
		} while (FindReflection(renderer, nextMirror).State != PlanarState::Drawn && std::chrono::steady_clock::now() < deadline);
		CHECK(FindReflection(renderer, nextMirror).State == PlanarState::Drawn);
		scene.UnregisterService<ISkinningPoses>(poses);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

}

TEST_SUITE("GPU.SceneRenderer.PlanarReflections")
{
	TEST_CASE("A mirror's picture is what its camera sees of the scene without what stands behind the mirror")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		const glm::quat rotations[] = { c_Flat, glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f)),
			glm::angleAxis(glm::radians(41.0f), glm::normalize(glm::vec3(0.6f, 0.3f, -1.0f))) };
		const auto check = [&](const glm::vec3& origin, const glm::quat& rotation, GPUDrivenMode mode, RendererQualityPreset preset)
		{
			CAPTURE(origin.x);
			CAPTURE(rotation.w);
			CAPTURE(mode == GPUDrivenMode::Auto);
			CAPTURE(std::string(RendererQuality::PresetToString(preset)));
			SceneTestAssets assets;
			TestSkinningPoses poses;
			Scene scene;
			const std::vector<Entity> hidden = FillMirrorScene(assets, scene, poses, origin, rotation);
			Entity mirror = AddMirror(scene, origin, rotation, glm::vec2(5.0f));
			const SceneCamera camera = LookAt(origin + rotation * glm::vec3(0.6f, 2.5f, 4.5f), origin + rotation * glm::vec3(0.0f, 0.2f, 0.0f));
			SceneRendererSpecification specification = MirrorSpecification();
			specification.GPUDriven = mode;
			specification.Quality = RendererQuality::GetPreset(preset);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			SceneRenderOptions options;
			options.PreExposure = 1.0f;
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			const PlanarReflection reflection = FindReflection(renderer, mirror);
			REQUIRE(PlanarReflectionOrder::StateToString(reflection.State) == "Drawn");
			CHECK(renderer.GetStats().PlanarReflections == 1);
			CHECK(reflection.Size == glm::uvec2(c_Size));
			CHECK(reflection.Jitter == glm::vec2(0.0f)); // Nothing resolves the frame over time
			CHECK(reflection.Fade == 1.0f);
			const ReadbackImage shown = ReadColor(reflection.Color);
			ReadbackImage shownDepth;
			REQUIRE(Renderer::ReadTexture(reflection.Depth, shownDepth));

			// The same view drawn directly, with nothing behind the mirror to cut away.
			for (Entity entity : hidden)
				scene.DestroyEntity(entity);
			SceneRenderer direct(SceneRendererSpecification::ForReflection(specification));
			direct.SetViewportSize(c_Size, c_Size);
			options.HDROutput = true;
			REQUIRE(direct.Render(scene, reflection.Camera, nullptr, options));
			const ImageDifference difference = Compare(shown, ReadColor(direct.GetHDRTexture()));
			CHECK(difference.Codes <= 1);
			CHECK(difference.Relative <= 0.01f);
			CHECK(difference.Brightest > 100);
			ReadbackImage directDepth;
			REQUIRE(Renderer::ReadTexture(direct.GetDepthTexture(), directDepth));
			REQUIRE(shownDepth.Format == nvrhi::Format::D32);
			CHECK(shownDepth.Width == reflection.Size.x);
			CHECK(shownDepth.Height == reflection.Size.y);
			CHECK(shownDepth.Pixels == directDepth.Pixels);

			// Its camera is the reflected one, which the picture's flip makes a rigid one: looking from the reflected position at the
			// reflected target.
			const glm::vec3 normal = rotation * glm::vec3(0.0f, 1.0f, 0.0f);
			const auto reflect = [&normal](const glm::vec3& direction) { return direction - 2.0f * glm::dot(direction, normal) * normal; };
			const glm::vec3 up = glm::vec3(glm::transpose(glm::mat3(camera.View)) * glm::vec3(0.0f, 1.0f, 0.0f));
			const glm::vec3 forward = glm::vec3(glm::transpose(glm::mat3(camera.View)) * glm::vec3(0.0f, 0.0f, -1.0f));
			const glm::mat3 expected = glm::mat3(glm::lookAt(glm::vec3(0.0f), reflect(forward), reflect(up)));
			for (int column = 0; column < 3; column++)
				CHECK(glm::distance(glm::mat3(reflection.Camera.View)[column], expected[column]) < 1e-4f);
			CHECK(glm::distance(reflection.Camera.Position, origin + reflect(camera.Position - origin)) < 0.005f);
			scene.UnregisterService<ISkinningPoses>(poses);
		};
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			for (const glm::quat& rotation : rotations)
				check(glm::vec3(0.0f), rotation, mode, RendererQualityPreset::Medium);
			check(glm::vec3(10000.0f, 20.0f, -10000.0f), rotations[2], mode, RendererQualityPreset::Medium);
		}
		check(glm::vec3(0.0f), rotations[0], GPUDrivenMode::Auto, RendererQualityPreset::Low);
		check(glm::vec3(0.0f), rotations[0], GPUDrivenMode::Auto, RendererQualityPreset::Ultra);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A surface through the mirror is cut at it, and an orthographic view has its mirror too")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// A post through a floor mirror: red above it, and seen from below the mirrored camera would show its foot in front.
		Entity post = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(1.0f, 0.0f, 0.0f, 1.0f))), glm::vec3(0.0f, 0.0f, 0.0f), "Post");
		post.GetComponent<TransformComponent>().Scale = glm::vec3(0.5f, 2.0f, 0.5f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(8.0f));
		// Looking along the floor from 45 degrees above, 4 m high on the picture: the post's reflection hangs from the middle down.
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 5.0f, 5.0f), glm::vec3(0.0f), 4.0f);
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		const PlanarReflection reflection = FindReflection(renderer, mirror);
		REQUIRE(reflection.State == PlanarState::Drawn);
		const ReadbackImage image = ReadColor(reflection.Color);
		// The post's 1 m above the floor spans cos 45 of a meter from its foot, the foot's front edge a quarter meter times sin 45
		// lower; both are 40 pixels a meter. In the picture the reflection hangs below the foot.
		const auto red = [&image](float metersDown) { return ReadHalfTexel(image, c_Size / 2, static_cast<uint32_t>(c_Size / 2 + metersDown * 40.0f)).x; };
		CHECK(red(0.3f) == doctest::Approx(1.0f).epsilon(0.01));
		CHECK(red(0.65f) == doctest::Approx(1.0f).epsilon(0.01));
		CHECK(red(1.0f) == 0.0f);
		CHECK(red(-0.3f) == 0.0f); // The part under the floor would be here
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The limit, the priorities and the reasons choose the planes, and a facing pair of mirrors ends")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(1.0f))), glm::vec3(0.0f, 0.5f, 0.0f), "Cube");
		const glm::quat facesFront = glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)); // +Z
		const glm::quat facesBack = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));  // -Z
		Entity greater = AddMirror(scene, glm::vec3(0.0f, 2.0f, -3.0f), facesFront, glm::vec2(4.0f));
		Entity lesser = AddMirror(scene, glm::vec3(2.0f, 0.5f, -1.0f), facesFront, glm::vec2(1.0f));
		Entity back = AddMirror(scene, glm::vec3(0.0f, 2.0f, 8.0f), facesBack, glm::vec2(4.0f)); // Behind the camera, facing the first
		Entity flat = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(0.0f));
		Entity inactive = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(1.0f));
		inactive.SetActive(false);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 6.0f), glm::vec3(0.0f, 1.5f, 0.0f));

		SceneRenderer renderer(MirrorSpecification(1));
		renderer.SetViewportSize(c_Size, c_Size);
		REQUIRE(renderer.Render(scene, camera));
		REQUIRE(renderer.GetPlanarReflections().size() == 4);
		if (!gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			// Without clip distances no plane is drawn, and each says why.
			for (const PlanarReflection& reflection : renderer.GetPlanarReflections())
				CHECK(reflection.State == PlanarState::Unsupported);
			CHECK(renderer.GetStats().PlanarReflections == 0);
			CHECK(gpu.GetNewErrorCount() == 0);
			return;
		}
		CHECK(FindReflection(renderer, greater).State == PlanarState::Drawn);
		CHECK(FindReflection(renderer, lesser).State == PlanarState::OverLimit);
		CHECK(FindReflection(renderer, back).State == PlanarState::OutsideView);
		CHECK(FindReflection(renderer, flat).State == PlanarState::NoArea);
		CHECK(renderer.GetStats().PlanarReflections == 1);
		CHECK(FindReflection(renderer, lesser).Color == nullptr);

		// The quality has its say in how many, the renderer's limit above it, and a frame may ask for none.
		RendererQualitySettings quality = MirrorSpecification().Quality;
		quality.PlanarReflections = PlanarReflectionsLevel::Off;
		renderer.SetQuality(quality);
		REQUIRE(renderer.Render(scene, camera));
		CHECK(renderer.GetStats().PlanarReflections == 0);
		CHECK(renderer.FindPlanarRenderer(greater.GetHandle()) == nullptr);
		quality.PlanarReflections = PlanarReflectionsLevel::Two;
		renderer.SetQuality(quality);
		REQUIRE(renderer.Render(scene, camera));
		CHECK(renderer.GetStats().PlanarReflections == 1);
		SceneRenderOptions without;
		without.PlanarReflections = false;
		REQUIRE(renderer.Render(scene, camera, nullptr, without));
		CHECK(renderer.GetStats().PlanarReflections == 0);
		CHECK(renderer.FindPlanarRenderer(greater.GetHandle()) == nullptr);
		REQUIRE(renderer.Render(scene, camera));
		CHECK(FindReflection(renderer, greater).State == PlanarState::Drawn);

		// The smaller by its priority, and the larger one's texture is taken over: one view serves one plane at a time.
		lesser.GetComponent<PlanarReflectionComponent>().Priority = 1;
		REQUIRE(renderer.Render(scene, camera));
		CHECK(FindReflection(renderer, greater).State == PlanarState::OverLimit);
		CHECK(FindReflection(renderer, lesser).State == PlanarState::Drawn);

		// A scene view that looks from behind, and one too far away.
		REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f, 1.5f, -8.0f), glm::vec3(0.0f, 1.5f, 0.0f))));
		CHECK(FindReflection(renderer, greater).State == PlanarState::BehindMirror);
		CHECK(FindReflection(renderer, back).State == PlanarState::Drawn);
		back.GetComponent<PlanarReflectionComponent>().MaxDistance = 10.0f;
		REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.0f, 1.5f, -8.0f), glm::vec3(0.0f, 1.5f, 0.0f))));
		CHECK(FindReflection(renderer, back).State == PlanarState::TooFar);
		CHECK(renderer.GetStats().PlanarReflections == 0);

		// A probe's captures show no mirror.
		SceneRenderOptions capture;
		capture.HDROutput = true;
		capture.PreExposure = 1.0f;
		capture.ProbeCapture = true;
		REQUIRE(renderer.Render(scene, camera, nullptr, capture));
		CHECK(renderer.GetPlanarReflections().empty());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Drawing the mirrored views leaves the frame as it is, and without planes a renderer costs what it did")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		CheckViewUnchanged(gpu, false);
	}

	TEST_CASE("Drawing the mirrored views leaves the frame as it is: histories, metered exposure and traced light")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		CheckViewUnchanged(gpu, true);
	}

	TEST_CASE("A mirror's first frame meets materials laid by box projection and glass, with motion vectors, before its view can draw them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		ScopedJobSystem jobs(2, 1);
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA; // Its frames have motion vectors, whose shaders a new view does not have
		AddSun(scene, glm::vec3(-0.4f, -1.0f, -0.6f), 2.0f);
		MaterialProperties boxes;
		boxes.UVProjection = MaterialUVProjection::BoxObject;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(boxes), glm::vec3(-0.8f, 0.5f, 0.0f), "Box projected");
		MaterialProperties glass;
		glass.Transmission = 1.0f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(glass), glm::vec3(0.8f, 0.5f, 0.0f), "Glass");
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(5.0f));
		SceneRendererSpecification specification = MirrorSpecification();
		specification.SpreadLightingUpdates = true;
		specification.TemporalAntiAliasing = true;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.6f, 2.5f, 4.5f), glm::vec3(0.0f, 0.2f, 0.0f));
		REQUIRE(renderer.Render(scene, camera));
		CHECK(FindReflection(renderer, mirror).State == PlanarState::Preparing);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (FindReflection(renderer, mirror).State != PlanarState::Drawn && std::chrono::steady_clock::now() < deadline)
		{
			REQUIRE(renderer.Render(scene, camera));
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		CHECK(FindReflection(renderer, mirror).State == PlanarState::Drawn);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A renderer of moving pictures prepares its mirrors before one shows, and lets them go without waiting")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		CheckPreparation(gpu, false);
	}

	TEST_CASE("A renderer with temporal anti-aliasing prepares its mirrors, their motion vectors' forms too, before one shows")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		CheckPreparation(gpu, true);
	}

	TEST_CASE("Water's mirror and the box-projected blocks in it are prepared as well, with screen-space reflections and without")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		for (const bool temporal : { false, true })
		{
			for (const bool reflections : { false, true })
			{
				CAPTURE(temporal);
				CAPTURE(reflections);
				CheckPreparation(gpu, temporal, true, reflections);
			}
		}
	}

	TEST_CASE("A mirror that comes once anti-aliasing has changed is drawn all the same")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		ScopedJobSystem jobs(2, 1);
		for (const bool temporalFirst : { true, false })
		{
			CAPTURE(temporalFirst);
			// The pipelines of the frames before, of the prepass and the glass with motion vectors or without, are the renderer's still.
			SceneTestAssets assets;
			Scene scene;
			PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
			postProcess.AntiAliasing = temporalFirst;
			postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
			AddSun(scene, glm::vec3(-0.4f, -1.0f, -0.6f), 2.0f);
			AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(MaterialProperties {}), glm::vec3(-0.8f, 0.5f, 0.0f), "Cube");
			MaterialProperties glass;
			glass.Transmission = 1.0f;
			AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(glass), glm::vec3(0.8f, 0.5f, 0.0f), "Glass");
			SceneRendererSpecification specification = MirrorSpecification();
			specification.SpreadLightingUpdates = true;
			specification.TemporalAntiAliasing = true;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			const SceneCamera camera = LookAt(glm::vec3(0.6f, 2.5f, 4.5f), glm::vec3(0.0f, 0.2f, 0.0f));
			for (int frame = 0; frame < 3; frame++)
				REQUIRE(renderer.Render(scene, camera));
			CHECK(renderer.GetStats().TemporalAntiAliasing == temporalFirst);
			postProcess.AntiAliasing = !temporalFirst;
			Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(5.0f));
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			do
			{
				REQUIRE(renderer.Render(scene, camera));
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (FindReflection(renderer, mirror).State != PlanarState::Drawn && std::chrono::steady_clock::now() < deadline);
			CHECK(FindReflection(renderer, mirror).State == PlanarState::Drawn);
			CHECK(renderer.GetStats().TemporalAntiAliasing == !temporalFirst);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The mirrored view is lit by the global illumination of the view it belongs to")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra })
		{
			const bool nearProbes = level == GlobalIlluminationLevel::Ultra;
			CAPTURE(nearProbes);
			SceneTestAssets assets;
			Scene scene;
			BuildCornellBox(scene, assets);
			PostProcessComponent& postProcess = GetPostProcess(scene);
			postProcess.GlobalIllumination = true;
			// A mirror across the box's open front, and a camera inside the box looking at it: it shows the box's back.
			const glm::quat facesBack = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
			Entity mirror = AddMirror(scene, glm::vec3(0.0f, 2.75f, 3.5f), facesBack, glm::vec2(5.5f));
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.5f, 1.5f), glm::vec3(0.0f, 2.4f, 3.5f), 1.0f, 75.0f);
			SceneRendererSpecification specification = MirrorSpecification();
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
			specification.Quality.GlobalIllumination = level;
			SceneRenderOptions options;
			options.PreExposure = 1.0f / 1024.0f;
			const auto settle = [&](SceneRenderer& renderer, const SceneCamera& view)
			{
				renderer.SetViewportSize(c_Size, c_Size);
				for (uint32_t frame = 0; frame < RenderData::c_GIMaxSettleFrames + 8; frame++)
				{
					REQUIRE(renderer.Render(scene, view, nullptr, options));
					if (frame >= 3 && renderer.GetStats().GlobalIlluminationSettled && renderer.GetStats().PendingAssets == 0)
						break;
				}
				REQUIRE(renderer.GetStats().GlobalIlluminationSettled);
				// The mirrored view reads the field of the frame before.
				REQUIRE(renderer.Render(scene, view, nullptr, options));
			};
			SceneRenderer renderer(specification);
			settle(renderer, camera);
			const PlanarReflection reflection = FindReflection(renderer, mirror);
			REQUIRE(reflection.State == PlanarState::Drawn);
			const ReadbackImage shown = ReadColor(reflection.Color);
			// Ultra's near probes too, at the lender's places.
			CHECK(renderer.GetStats().GINearProbesShaded == nearProbes);
			SceneRenderer* mirrored = renderer.FindPlanarRenderer(mirror);
			REQUIRE(mirrored);
			CHECK(mirrored->GetStats().GlobalIlluminationShaded);
			CHECK(mirrored->GetStats().GINearProbesShaded == nearProbes);

			// The same surfaces seen from inside the box by a view with global illumination of its own.
			SceneRenderer direct(specification);
			const SceneCamera inside = LookAt(glm::vec3(0.0f, 2.5f, 2.6f), glm::vec3(0.0f, 2.4f, 0.0f), 1.0f, 75.0f);
			settle(direct, inside);
			const ReadbackImage expected = ReadColor(direct.GetHDRTexture());
			const glm::vec3 points[] = { glm::vec3(0.6f, 4.0f, -2.75f), glm::vec3(1.7f, 3.0f, -2.75f), glm::vec3(-2.75f, 4.2f, -1.6f), glm::vec3(2.75f, 3.2f, -1.6f),
				glm::vec3(1.6f, 5.5f, -2.0f) };
			for (const glm::vec3& point : points)
			{
				CAPTURE(point.x);
				CAPTURE(point.y);
				CAPTURE(point.z);
				const glm::uvec2 mirroredPixel = ProjectToPixel(reflection.Camera, point, c_Size);
				const glm::uvec2 directPixel = ProjectToPixel(inside, point, c_Size);
				REQUIRE(mirroredPixel.x < c_Size);
				REQUIRE(mirroredPixel.y < c_Size);
				REQUIRE(directPixel.x < c_Size);
				REQUIRE(directPixel.y < c_Size);
				const glm::vec3 luminance(0.2126f, 0.7152f, 0.0722f);
				const float seen = glm::dot(glm::vec3(ReadHalfTexel(shown, mirroredPixel.x, mirroredPixel.y)), luminance);
				const float own = glm::dot(glm::vec3(ReadHalfTexel(expected, directPixel.x, directPixel.y)), luminance);
				MESSAGE("mirrored " << seen * 1024.0f << " nits, direct " << own * 1024.0f);
				// Only the traced light reaches these surfaces (the panel is no light): both fields are traced from the camera's place.
				CHECK(own * 1024.0f > 1.0f);
				CHECK(seen == doctest::Approx(own).epsilon(0.06));
			}

			// A perfect mirror there shows the picture and none of the field's own reflections.
			mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
			Entity surface = AddMirrorSurface(assets, scene, glm::vec3(0.0f, 2.75f, 3.5f), facesBack, glm::vec2(5.5f));
			specification.EntityIDs = true;
			SceneRenderer reflecting(specification);
			settle(reflecting, camera);
			const ReadbackImage picture = ReadColor(FindReflection(reflecting, mirror).Color);
			const ReadbackImage image = ReadColor(reflecting.GetHDRTexture());
			const std::vector<glm::uvec2> pixels = FindPixels(reflecting, surface);
			CHECK(pixels.size() > 4000);
			int codes = 0;
			for (const glm::uvec2& pixel : pixels)
			{
				for (int channel = 0; channel < 3; channel++)
				{
					codes = std::max(codes, std::abs(GetCode(ReadHalfTexel(image, pixel.x, pixel.y)[channel] * 16.0f)
						- GetCode(ReadHalfTexel(picture, c_Size - 1 - pixel.x, pixel.y)[channel] * 16.0f)));
				}
			}
			CHECK(codes <= 1);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
