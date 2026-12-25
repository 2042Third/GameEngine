#include <doctest/doctest.h>

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/GIScenes.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/PlanarReflectionOrder.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <thread>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using PlanarState = PlanarReflectionOrder::State;

namespace
{

	constexpr uint32_t c_Size = 160;

	// A renderer that draws `planes` mirrors at the view's own size, all in its first frame.
	SceneRendererSpecification MirrorSpecification(uint32_t planes = 1)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.MaxPlanarReflections = planes;
		specification.PlanarReflectionScale = 1.0f;
		specification.SpreadLightingUpdates = false;
		specification.FadeLevelsOfDetail = false;
		return specification;
	}

	Entity AddMirror(Scene& scene, const glm::vec3& position, const glm::quat& rotation, const glm::vec2& size)
	{
		Entity mirror = scene.CreateEntity("Mirror");
		TransformComponent& transform = mirror.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = rotation;
		mirror.AddComponent<PlanarReflectionComponent>().Size = size;
		return mirror;
	}

	const PlanarReflection& FindReflection(const SceneRenderer& renderer, Entity mirror)
	{
		for (const PlanarReflection& reflection : renderer.GetPlanarReflections())
		{
			if (reflection.Entity == mirror.GetHandle())
				return reflection;
		}
		FAIL("the renderer has no record of the mirror");
		return renderer.GetPlanarReflections().front();
	}

	ReadbackImage ReadColor(nvrhi::ITexture* texture)
	{
		ReadbackImage image;
		REQUIRE(texture);
		REQUIRE(Renderer::ReadTexture(texture, image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		return image;
	}

	// The 8-bit code a display shows of a channel at an exposure of 1.
	int GetCode(float value)
	{
		const float clamped = std::clamp(value, 0.0f, 1.0f);
		const float encoded = clamped <= 0.0031308f ? clamped * 12.92f : 1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f;
		return static_cast<int>(std::lround(encoded * 255.0f));
	}

	// The largest difference of two HDR images in codes, and how many codes the brighter image spans.
	struct ImageDifference
	{
		int Codes = 0;
		int Brightest = 0;
	};
	ImageDifference Compare(const ReadbackImage& a, const ReadbackImage& b)
	{
		REQUIRE(a.Width == b.Width);
		REQUIRE(a.Height == b.Height);
		ImageDifference difference;
		for (uint32_t y = 0; y < a.Height; y++)
		{
			for (uint32_t x = 0; x < a.Width; x++)
			{
				const glm::vec4 first = ReadHalfTexel(a, x, y);
				const glm::vec4 second = ReadHalfTexel(b, x, y);
				for (int channel = 0; channel < 3; channel++)
				{
					difference.Codes = std::max(difference.Codes, std::abs(GetCode(first[channel]) - GetCode(second[channel])));
					difference.Brightest = std::max(difference.Brightest, GetCode(first[channel]));
				}
			}
		}
		return difference;
	}

	// What a mirror can show, placed on its shown side in its own axes (`frame`: the mirror's position and rotation): cubes of every
	// kind of material, one mirrored by its scale, one with uneven scale, a posed skinned tube, a sun with shadows and a lamp.
	// Returns what stands behind the mirror and must not show.
	std::vector<Entity> FillMirrorScene(SceneTestAssets& assets, Scene& scene, TestSkinningPoses& poses, const glm::vec3& position, const glm::quat& rotation)
	{
		AddNeutralPostProcess(scene);
		AddSun(scene, rotation * glm::vec3(0.4f, -1.0f, -0.3f), 2.0f);
		const auto place = [&](AssetHandle mesh, AssetHandle material, const glm::vec3& local, const glm::vec3& scale, const char* name)
		{
			Entity entity = AddMesh(scene, mesh, material, position + rotation * local, name);
			TransformComponent& transform = entity.GetComponent<TransformComponent>();
			transform.Rotation = rotation * glm::angleAxis(0.5f, glm::vec3(0.0f, 1.0f, 0.0f));
			transform.Scale = scale;
			return entity;
		};
		MaterialProperties surface;
		surface.Roughness = 0.8f;
		surface.BaseColor = glm::vec4(0.8f, 0.3f, 0.2f, 1.0f);
		place(BuiltinAssets::CubeMesh, assets.AddMaterial(surface), glm::vec3(-1.2f, 0.8f, -0.8f), glm::vec3(0.8f), "Opaque");
		surface.BaseColor = glm::vec4(0.2f, 0.7f, 0.3f, 1.0f);
		surface.DoubleSided = true;
		place(BuiltinAssets::CubeMesh, assets.AddMaterial(surface), glm::vec3(1.2f, 0.9f, -0.9f), glm::vec3(-0.7f, 1.1f, 0.7f), "Mirrored");
		surface.DoubleSided = false;
		surface.AlphaMode = MaterialAlphaMode::Mask;
		surface.BaseColor = glm::vec4(0.3f, 0.4f, 0.9f, 1.0f);
		place(BuiltinAssets::CubeMesh, assets.AddMaterial(surface), glm::vec3(0.0f, 1.6f, -1.6f), glm::vec3(0.6f, 0.9f, 0.6f), "Masked");
		surface.AlphaMode = MaterialAlphaMode::Blend;
		surface.BaseColor = glm::vec4(0.9f, 0.9f, 0.3f, 0.5f);
		place(BuiltinAssets::CubeMesh, assets.AddMaterial(surface), glm::vec3(0.3f, 0.7f, 0.3f), glm::vec3(0.5f), "Blended");

		surface.AlphaMode = MaterialAlphaMode::Opaque;
		surface.BaseColor = glm::vec4(0.8f, 0.6f, 0.8f, 1.0f);
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.5f, .Radius = 0.15f }), "Tube");
		Entity arm = place(tube, assets.AddMaterial(surface), glm::vec3(-0.2f, 0.1f, 1.2f), glm::vec3(1.0f), "Arm");
		arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
		poses.Poses[arm.GetHandle()] = BentChain(3, 1, 0.5f);
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));

		Entity lamp = AddPointLight(scene, position + rotation * glm::vec3(0.5f, 1.5f, 0.8f), glm::vec3(1.0f, 0.8f, 0.6f), 6.0f, 6.0f);
		REQUIRE(lamp);

		// Behind the mirror: bright walls the mirrored camera looks straight through.
		const AssetHandle glowing = assets.AddMaterial(UnlitColor(glm::vec4(1.0f)));
		std::vector<Entity> hidden = { place(BuiltinAssets::CubeMesh, glowing, glm::vec3(0.0f, -0.6f, 0.0f), glm::vec3(6.0f, 1.0f, 6.0f), "Behind"),
			place(BuiltinAssets::CubeMesh, glowing, glm::vec3(0.0f, -2.5f, 0.0f), glm::vec3(1.0f), "Farther behind") };
		for (Entity entity : hidden)
			entity.GetComponent<MeshRendererComponent>().CastShadows = false;
		return hidden;
	}

	bool SkipWithoutClipDistances(GPUContext& gpu)
	{
		if (gpu.GetDevice().GetInfo().SupportsClipDistance)
			return false;
		MESSAGE("skipped: the device has no clip distances");
		return true;
	}

	const glm::quat c_Flat = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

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
			CAPTURE(RendererQuality::PresetToString(preset));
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
			const ReadbackImage shown = ReadColor(reflection.Color);

			// The same view drawn directly, with nothing behind the mirror to cut away.
			for (Entity entity : hidden)
				scene.DestroyEntity(entity);
			SceneRenderer direct(SceneRendererSpecification::ForReflection(specification));
			direct.SetViewportSize(c_Size, c_Size);
			options.HDROutput = true;
			REQUIRE(direct.Render(scene, reflection.Camera, nullptr, options));
			const ImageDifference difference = Compare(shown, ReadColor(direct.GetHDRTexture()));
			CHECK(difference.Codes <= 1);
			CHECK(difference.Brightest > 100);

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
		SceneTestAssets assets;
		TestSkinningPoses poses;
		Scene scene;
		FillMirrorScene(assets, scene, poses, glm::vec3(0.0f), c_Flat);
		const auto camera = [](uint32_t frame) { return LookAt(glm::vec3(0.6f + 0.05f * static_cast<float>(frame), 2.5f, 4.5f), glm::vec3(0.0f, 0.2f, 0.0f)); };
		SceneRenderOptions options;
		options.AdaptationSeconds = 1.0f / 60.0f;
		constexpr uint32_t c_Frames = 4;
		const auto render = [&](uint32_t planes, std::vector<ReadbackImage>& images)
		{
			SceneRenderer renderer(MirrorSpecification(planes));
			renderer.SetViewportSize(c_Size, c_Size);
			for (uint32_t frame = 0; frame < c_Frames; frame++)
				images.push_back(RenderToImage(renderer, scene, camera(frame), options));
			return renderer.GetStats().PlanarReflections;
		};
		std::vector<ReadbackImage> without;
		CHECK(render(0, without) == 0);
		// A scene without a plane makes no renderer and no pipeline for one that could draw them.
		const PipelineCache::Counts before = Renderer::GetPipelines().GetCreatedCounts();
		std::vector<ReadbackImage> allowed;
		CHECK(render(2, allowed) == 0);
		CHECK(Renderer::GetPipelines().GetCreatedCounts().GraphicsPipelines == before.GraphicsPipelines);
		CHECK(Renderer::GetPipelines().GetCreatedCounts().ComputePipelines == before.ComputePipelines);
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

	TEST_CASE("A renderer of moving pictures prepares its mirrors before one shows, and lets them go without waiting")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		TestSkinningPoses poses;
		Scene scene;
		FillMirrorScene(assets, scene, poses, glm::vec3(0.0f), c_Flat);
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
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);

		// The first frame shows the mirror while its view is still being prepared.
		REQUIRE(renderer.Render(scene, toward));
		const PipelineCache::Counts first = Renderer::GetPipelines().GetCreatedCounts();
		CHECK(FindReflection(renderer, mirror).State == PlanarState::Preparing);
		CHECK(renderer.GetStats().PlanarReflections == 0);
		// Turned away, it goes on; what the view needs is there once the mirror shows.
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (!renderer.ArePlanarReflectionsReady() && std::chrono::steady_clock::now() < deadline)
		{
			REQUIRE(renderer.Render(scene, away));
			CHECK(FindReflection(renderer, mirror).State == PlanarState::BehindMirror);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(renderer.ArePlanarReflectionsReady());
		const PipelineCache::Counts before = Renderer::GetPipelines().GetCreatedCounts();
		// The mirrored view's renderer adds the clipped forms of the scene's pipelines, none of its own compute passes.
		MESSAGE("pipelines made for the mirrored view: ", before.GraphicsPipelines - first.GraphicsPipelines, " graphics, ",
			before.ComputePipelines - first.ComputePipelines, " compute");
		CHECK(before.ComputePipelines == first.ComputePipelines);
		REQUIRE(renderer.Render(scene, toward));
		CHECK(FindReflection(renderer, mirror).State == PlanarState::Drawn);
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

		// The last plane gone, the view goes once the GPU has finished with it, and one that comes back is drawn again.
		scene.DestroyEntity(mirror);
		REQUIRE(renderer.Render(scene, toward));
		CHECK(renderer.GetPlanarReflections().empty());
		gpu.GetNvrhiDevice()->waitForIdle();
		REQUIRE(renderer.Render(scene, toward));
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
		do
		{
			REQUIRE(renderer.Render(next, toward));
		} while (FindReflection(renderer, nextMirror).State != PlanarState::Drawn && std::chrono::steady_clock::now() < deadline);
		CHECK(FindReflection(renderer, nextMirror).State == PlanarState::Drawn);
		scene.UnregisterService<ISkinningPoses>(poses);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The mirrored view is lit by the global illumination of the view it belongs to")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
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
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
