#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "VFX/ParticleFixtures.h"
#include "VFX/ParticleRenderFixtures.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// The views of mirrors beside each other and over time: which planes hold them, how reflections come and go, what the view they
// belong to lends them. GPUScenePlanarReflectionTests.cpp holds what one picture shows.

using namespace Strata;
using namespace Strata::Tests;
using PlanarState = PlanarReflectionOrder::State;

namespace
{

	constexpr uint32_t c_Size = 160;
	const glm::quat c_Flat = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	const glm::quat c_FacesRight = glm::angleAxis(-glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f)); // +X
	const glm::quat c_FacesLeft = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 0.0f, 1.0f));   // -X
	constexpr float c_FrameSeconds = 1.0f / 60.0f;

	// The specification of a view that moves on: work spreads over frames and reflections come and go by time.
	SceneRendererSpecification MovingSpecification(uint32_t planes)
	{
		SceneRendererSpecification specification = MirrorSpecification(planes);
		specification.SpreadLightingUpdates = true;
		return specification;
	}

	// Renders until the condition holds, by the clock.
	bool RenderUntil(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options, const std::function<bool()>& condition)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (std::chrono::steady_clock::now() < deadline)
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			if (condition())
				return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return false;
	}

	Entity AddProceduralSky(Scene& scene, const glm::vec3& zenith)
	{
		Entity sky = scene.CreateEntity("Sky");
		SkyLightComponent& component = sky.AddComponent<SkyLightComponent>();
		component.Source = SkyLightSource::Procedural;
		component.ZenithColor = zenith;
		component.HorizonColor = zenith;
		return sky;
	}

	// Two walls that face each other with a scene between them, both seen by a camera that looks along them.
	struct Corridor
	{
		SceneTestAssets Assets;
		TestSkinningPoses Poses;
		Ref<Scene> Contents = CreateRef<Scene>("Corridor");
		Entity Left;
		Entity Right;
		SceneCamera Camera = LookAt(glm::vec3(0.1f, 1.4f, 6.0f), glm::vec3(0.0f, 1.0f, 0.0f));

		Corridor()
		{
			FillMirrorScene(Assets, *Contents, Poses, glm::vec3(0.0f), c_Flat);
			Left = AddMirror(*Contents, glm::vec3(-2.4f, 1.5f, 0.0f), c_FacesRight, glm::vec2(3.0f, 6.0f));
			Right = AddMirror(*Contents, glm::vec3(2.4f, 1.5f, 0.0f), c_FacesLeft, glm::vec2(3.0f, 5.0f));
		}

		~Corridor()
		{
			Contents->UnregisterService<ISkinningPoses>(Poses);
		}

		Corridor(const Corridor&) = delete;
		Corridor& operator=(const Corridor&) = delete;
	};

}

TEST_SUITE("GPU.SceneRenderer.PlanarReflections.Views")
{
	TEST_CASE("Two mirrors that face each other are drawn in one frame, each with its own picture and none in it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		Corridor corridor;
		const SceneRendererSpecification specification = MirrorSpecification(2);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		REQUIRE(renderer.Render(*corridor.Contents, corridor.Camera, nullptr, options));
		CHECK(renderer.GetStats().PlanarReflections == 2);
		CHECK(renderer.GetStats().PlanarViews == 2);
		const PlanarReflection left = FindReflection(renderer, corridor.Left);
		const PlanarReflection right = FindReflection(renderer, corridor.Right);
		REQUIRE(left.State == PlanarState::Drawn);
		REQUIRE(right.State == PlanarState::Drawn);
		CHECK(left.Color != right.Color);
		CHECK(left.Depth != right.Depth);
		CHECK(renderer.FindPlanarRenderer(corridor.Left.GetHandle()) != renderer.FindPlanarRenderer(corridor.Right.GetHandle()));
		// Each is what a renderer without mirrors sees from its camera.
		const ReadbackImage leftPicture = ReadColor(left.Color);
		const ReadbackImage rightPicture = ReadColor(right.Color);
		CHECK(Compare(leftPicture, RenderDirect(specification, *corridor.Contents, left, options)).Codes <= 1);
		CHECK(Compare(rightPicture, RenderDirect(specification, *corridor.Contents, right, options)).Codes <= 1);
		CHECK(Compare(leftPicture, rightPicture).Codes > 50);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A plane keeps its view while another hides, and one that is only inactive finds its own again")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		ScopedJobSystem jobs(2, 1);
		Corridor corridor;
		Scene& scene = *corridor.Contents;
		SceneRenderer renderer(MovingSpecification(2));
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.AdaptationSeconds = c_FrameSeconds;
		// One renderer a frame.
		REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
		CHECK(renderer.GetStats().PlanarViews == 1);
		REQUIRE(RenderUntil(renderer, scene, corridor.Camera, options, [&]() { return renderer.ArePlanarReflectionsReady(); }));
		CHECK(renderer.GetStats().PlanarViews == 2);
		REQUIRE(RenderUntil(renderer, scene, corridor.Camera, options, [&]()
		{
			return renderer.GetStats().PlanarReflections == 2 && renderer.GetStats().PlanarReflectionsFading == 0;
		}));
		nvrhi::ITexture* left = FindReflection(renderer, corridor.Left).Color;
		nvrhi::ITexture* right = FindReflection(renderer, corridor.Right).Color;

		corridor.Left.SetActive(false);
		REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
		CHECK(renderer.GetPlanarReflections().size() == 1);
		CHECK(renderer.GetStats().PlanarViews == 2);
		CHECK(renderer.GetStats().RetiredPlanarViews == 0);
		CHECK(FindReflection(renderer, corridor.Right).Color == right);
		CHECK(renderer.FindPlanarRenderer(corridor.Left.GetHandle()) == nullptr);

		// Back on, its reflection is there at once: it was not seen without one.
		corridor.Left.SetActive(true);
		REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
		CHECK(FindReflection(renderer, corridor.Left).State == PlanarState::Drawn);
		CHECK(FindReflection(renderer, corridor.Left).Fade == 1.0f);
		CHECK(FindReflection(renderer, corridor.Left).Color == left);
		CHECK(FindReflection(renderer, corridor.Right).Color == right);

		// The last one hidden, the views stay too.
		corridor.Left.SetActive(false);
		corridor.Right.SetActive(false);
		REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
		CHECK(renderer.GetStats().PlanarViews == 2);
		corridor.Left.SetActive(true);
		REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
		CHECK(FindReflection(renderer, corridor.Left).Color == left);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A copy of the scene (entering Play) goes on with the mirrors the scene had")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		ScopedJobSystem jobs(2, 1);
		Corridor corridor;
		SceneRenderer renderer(MovingSpecification(2));
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.AdaptationSeconds = c_FrameSeconds;
		REQUIRE(RenderUntil(renderer, *corridor.Contents, corridor.Camera, options, [&]()
		{
			return renderer.GetStats().PlanarReflections == 2 && renderer.GetStats().PlanarReflectionsFading == 0;
		}));
		const Ref<Scene> copy = Scene::Copy(corridor.Contents);
		REQUIRE(copy->RegisterService<ISkinningPoses>(corridor.Poses));
		REQUIRE(renderer.Render(*copy, corridor.Camera, nullptr, options));
		CHECK(renderer.GetStats().PlanarReflections == 2);
		CHECK(renderer.GetStats().PlanarReflectionsFading == 0);
		CHECK(renderer.ArePlanarReflectionsReady());
		copy->UnregisterService<ISkinningPoses>(corridor.Poses);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A plane without an area neither takes a view nor keeps the others waiting")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		ScopedJobSystem jobs(2, 1);
		Corridor corridor;
		Scene& scene = *corridor.Contents;
		const glm::vec2 size = corridor.Left.GetComponent<PlanarReflectionComponent>().Size;
		corridor.Left.GetComponent<PlanarReflectionComponent>().Size = glm::vec2(0.0f);
		SceneRenderer renderer(MovingSpecification(2));
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.AdaptationSeconds = c_FrameSeconds;
		REQUIRE(RenderUntil(renderer, scene, corridor.Camera, options, [&]() { return renderer.ArePlanarReflectionsReady(); }));
		CHECK(renderer.GetStats().PlanarViews == 1);
		CHECK(FindReflection(renderer, corridor.Left).State == PlanarState::NoArea);
		CHECK(FindReflection(renderer, corridor.Right).State == PlanarState::Drawn);

		// With one it gets a view: its renderer in this frame, its targets in the next, its picture in the one after, so that no frame
		// makes all of it. The other mirror shows meanwhile.
		corridor.Left.GetComponent<PlanarReflectionComponent>().Size = size;
		REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
		CHECK(renderer.GetStats().PlanarViews == 2);
		CHECK(!renderer.ArePlanarReflectionsReady());
		CHECK(FindReflection(renderer, corridor.Left).State == PlanarState::Preparing);
		CHECK(FindReflection(renderer, corridor.Right).State == PlanarState::Drawn);
		REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
		CHECK(!renderer.ArePlanarReflectionsReady());
		CHECK(FindReflection(renderer, corridor.Left).State == PlanarState::Preparing);
		CHECK(FindReflection(renderer, corridor.Right).State == PlanarState::Drawn);
		REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
		CHECK(FindReflection(renderer, corridor.Left).State == PlanarState::Drawn);
		CHECK(FindReflection(renderer, corridor.Right).State == PlanarState::Drawn);

		corridor.Left.GetComponent<PlanarReflectionComponent>().Size = glm::vec2(0.0f);
		corridor.Right.GetComponent<PlanarReflectionComponent>().Size = glm::vec2(1.0f, 0.0f);
		SceneRenderer none(MovingSpecification(2));
		none.SetViewportSize(c_Size, c_Size);
		REQUIRE(none.Render(scene, corridor.Camera, nullptr, options));
		CHECK(none.ArePlanarReflectionsReady());
		CHECK(none.GetStats().PlanarViews == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Under the limit a plane that loses its place goes over time before the other comes, and a camera cut changes both at once")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		ScopedJobSystem jobs(2, 1);
		Corridor corridor;
		Scene& scene = *corridor.Contents;
		corridor.Left.GetComponent<PlanarReflectionComponent>().Priority = 1;
		SceneRenderer renderer(MovingSpecification(1));
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.AdaptationSeconds = c_FrameSeconds;
		const float step = c_FrameSeconds / SceneRenderer::c_PlanarFadeSeconds;
		const auto fade = [&renderer](Entity mirror) { return FindReflection(renderer, mirror).Fade; };

		// Seen without its reflection while that was being prepared, it takes it in from nothing.
		REQUIRE(RenderUntil(renderer, scene, corridor.Camera, options, [&]() { return renderer.GetStats().PlanarReflections == 1; }));
		CHECK(fade(corridor.Left) == doctest::Approx(step));
		CHECK(renderer.GetStats().PlanarReflectionsFading == 1);
		uint32_t frames = 0;
		for (float before = fade(corridor.Left); before < 1.0f && frames < 100; frames++)
		{
			REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
			const float now = fade(corridor.Left);
			CHECK(now > before);
			CHECK(now - before <= step * 1.001f);
			before = now;
		}
		CHECK(frames >= 14); // A quarter of a second, but for the last step's rounding
		CHECK(frames <= 15);
		CHECK(renderer.GetStats().PlanarReflectionsFading == 0);
		CHECK(FindReflection(renderer, corridor.Right).State == PlanarState::OverLimit);
		CHECK(fade(corridor.Right) == 0.0f);

		// The other becomes the more important one.
		corridor.Right.GetComponent<PlanarReflectionComponent>().Priority = 2;
		float left = 1.0f;
		for (frames = 0; frames < 100; frames++)
		{
			REQUIRE(renderer.Render(scene, corridor.Camera, nullptr, options));
			CHECK(renderer.GetStats().PlanarViews == 1);
			CHECK(renderer.GetStats().PlanarReflections == 1);
			CHECK(renderer.GetStats().PlanarReflectionsFading == 1);
			if (FindReflection(renderer, corridor.Right).State == PlanarState::Drawn)
				break;
			CHECK(FindReflection(renderer, corridor.Right).State == PlanarState::Preparing);
			CHECK(FindReflection(renderer, corridor.Left).State == PlanarState::Drawn);
			CHECK(left - fade(corridor.Left) == doctest::Approx(step).epsilon(0.01));
			left = fade(corridor.Left);
		}
		CHECK(frames >= 14);
		CHECK(frames <= 15);
		CHECK(left <= step * 1.001f); // It was gone but for a step
		CHECK(fade(corridor.Left) == 0.0f);
		CHECK(fade(corridor.Right) == doctest::Approx(step));
		REQUIRE(RenderUntil(renderer, scene, corridor.Camera, options, [&]() { return renderer.GetStats().PlanarReflectionsFading == 0; }));
		CHECK(fade(corridor.Right) == 1.0f);

		// A cut to the other end of the corridor: nothing on screen could fade.
		corridor.Left.GetComponent<PlanarReflectionComponent>().Priority = 3;
		REQUIRE(renderer.Render(scene, LookAt(glm::vec3(0.1f, 1.4f, -6.0f), glm::vec3(0.0f, 1.0f, 0.0f)), nullptr, options));
		CHECK(FindReflection(renderer, corridor.Left).State == PlanarState::Drawn);
		CHECK(fade(corridor.Left) == 1.0f);
		CHECK(FindReflection(renderer, corridor.Right).State == PlanarState::OverLimit);
		CHECK(renderer.GetStats().PlanarReflectionsFading == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A picture has motion vectors only where the frame before showed the same plane of the same things")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		Corridor corridor;
		Scene& scene = *corridor.Contents;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		SceneRendererSpecification specification = MirrorSpecification(1);
		specification.TemporalAntiAliasing = true;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		const auto hasMotion = [&](Entity mirror)
		{
			REQUIRE(renderer.Render(scene, corridor.Camera));
			const PlanarReflection reflection = FindReflection(renderer, mirror);
			REQUIRE(reflection.State == PlanarState::Drawn);
			CHECK(renderer.GetStats().PlanarViews == 1);
			return reflection.Motion != nullptr;
		};
		corridor.Left.GetComponent<PlanarReflectionComponent>().Priority = 1;
		CHECK_FALSE(hasMotion(corridor.Left)); // The first frame
		CHECK(hasMotion(corridor.Left));
		CHECK(hasMotion(corridor.Left));
		// The view goes to the other plane, whose frame before nobody drew.
		corridor.Right.GetComponent<PlanarReflectionComponent>().Priority = 2;
		CHECK_FALSE(hasMotion(corridor.Right));
		CHECK(hasMotion(corridor.Right));
		// So many things appear that the instances' buffers grow, and what they held comes over later in the frame.
		for (int index = 0; index < 5000; index++)
			AddMesh(scene, BuiltinAssets::CubeMesh, AssetHandle(), glm::vec3(0.0f, 0.5f, -20.0f - static_cast<float>(index)), "Late");
		CHECK_FALSE(hasMotion(corridor.Right));
		CHECK(hasMotion(corridor.Right));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The picture's size follows the scale and the component's Resolution, its fade the distance, and its depth gives back the world")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// A ceiling 3 m above a floor mirror, and a red cube hanging under it.
		Entity ceiling = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(0.2f, 0.2f, 0.2f, 1.0f))), glm::vec3(0.0f, 3.5f, 0.0f), "Ceiling");
		ceiling.GetComponent<TransformComponent>().Scale = glm::vec3(100.0f, 1.0f, 100.0f);
		const glm::vec3 hung(0.8f, 2.0f, -2.0f);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(1.0f, 0.0f, 0.0f, 1.0f))), hung, "Cube");
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f));
		SceneRendererSpecification specification = MirrorSpecification();
		specification.PlanarReflectionScale = 0.5f;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		for (const auto& [resolution, expected] : { std::pair(0.5f, c_Size / 4), std::pair(1.0f, c_Size / 2), std::pair(2.0f, c_Size) })
		{
			CAPTURE(resolution);
			mirror.GetComponent<PlanarReflectionComponent>().Resolution = resolution;
			REQUIRE(renderer.Render(scene, camera));
			const PlanarReflection reflection = FindReflection(renderer, mirror);
			REQUIRE(reflection.State == PlanarState::Drawn);
			CHECK(reflection.Size == glm::uvec2(expected));
			CHECK(reflection.Color->getDesc().width == expected);
			CHECK(reflection.Depth->getDesc().height == expected);
			CHECK(reflection.Coverage > 0.1f);
			CHECK(reflection.Distance == doctest::Approx(glm::length(glm::vec2(1.6f, 2.0f))).epsilon(0.001));

			// Where the view shows the cube in the mirror, at (u, v), the picture has it at (1 - u, v).
			const ReadbackImage color = ReadColor(reflection.Color);
			const glm::vec4 clip = camera.Projection * camera.View * glm::vec4(hung.x, -hung.y, hung.z, 1.0f);
			const glm::vec2 uv(0.5f + 0.5f * clip.x / clip.w, 0.5f - 0.5f * clip.y / clip.w);
			const glm::uvec2 cube(glm::vec2(1.0f - uv.x, uv.y) * glm::vec2(reflection.Size));
			const glm::vec4 shown = ReadHalfTexel(color, cube.x, cube.y);
			CHECK(shown.x > 0.9f * renderer.GetStats().PreExposure);
			CHECK(shown.y == 0.0f);
			// Beside it hangs the ceiling, whose lower face is 3 m up.
			ReadbackImage depth;
			REQUIRE(Renderer::ReadTexture(reflection.Depth, depth));
			const glm::uvec2 beside(reflection.Size.x * 7 / 8, cube.y);
			REQUIRE(ReadHalfTexel(color, beside.x, beside.y).x < 0.5f * renderer.GetStats().PreExposure);
			CHECK(GetWorldPosition(reflection.Camera, beside, reflection.Size, ReadFloatTexel(depth, beside)).y == doctest::Approx(3.0f).epsilon(0.002));
			// The cube's face toward the mirror or a side of it: half a meter from its center along one axis.
			const glm::vec3 offset = glm::abs(GetWorldPosition(reflection.Camera, cube, reflection.Size, ReadFloatTexel(depth, cube)) - hung);
			CHECK(std::max({ offset.x, offset.y, offset.z }) == doctest::Approx(0.5f).epsilon(0.01));
		}

		// Toward its greatest distance a reflection fades; without one it does not.
		PlanarReflectionComponent& component = mirror.GetComponent<PlanarReflectionComponent>();
		const float distance = glm::length(glm::vec2(1.6f, 2.0f));
		component.MaxDistance = distance / 0.9f;
		REQUIRE(renderer.Render(scene, camera));
		CHECK(FindReflection(renderer, mirror).Fade == doctest::Approx(0.5f).epsilon(0.01));
		component.MaxDistance = std::numeric_limits<float>::infinity();
		REQUIRE(renderer.Render(scene, camera));
		CHECK(FindReflection(renderer, mirror).Fade == 1.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Where temporal anti-aliasing resolves the view, a mirror's pictures take its jitter and average to a finer one")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddTemporalPostProcess(scene, TemporalAntiAliasingPreset::Sharp);
		// Slanted bars over the mirror, flat white on black.
		const AssetHandle white = assets.AddMaterial(UnlitColor(glm::vec4(1.0f)));
		for (int bar = 0; bar < 5; bar++)
		{
			Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, white, glm::vec3(-1.6f + 0.8f * static_cast<float>(bar), 1.5f, -1.0f), "Bar");
			entity.GetComponent<TransformComponent>().Rotation = glm::angleAxis(0.2f + 0.1f * static_cast<float>(bar), glm::vec3(0.0f, 0.0f, 1.0f));
			entity.GetComponent<TransformComponent>().Scale = glm::vec3(0.2f, 2.0f, 0.2f);
		}
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(8.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f));
		SceneRendererSpecification specification = MirrorSpecification();
		specification.TemporalAntiAliasing = true;
		specification.PlanarReflectionScale = 0.5f;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		std::vector<ReadbackImage> pictures;
		std::vector<glm::vec2> jitters;
		for (uint32_t frame = 0; frame < SceneRenderer::c_TemporalJitterPhases; frame++)
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			REQUIRE(renderer.GetStats().TemporalAntiAliasing);
			const PlanarReflection reflection = FindReflection(renderer, mirror);
			REQUIRE(reflection.State == PlanarState::Drawn);
			CHECK(reflection.Jitter == renderer.GetStats().Jitter * glm::vec2(-1.0f, 1.0f)); // Turned left to right, as the picture
			CHECK(reflection.Jitter != glm::vec2(0.0f));
			pictures.push_back(ReadColor(reflection.Color));
			jitters.push_back(reflection.Jitter);
		}
		const PlanarReflection reflection = FindReflection(renderer, mirror);
		const uint32_t size = reflection.Size.x;
		REQUIRE(size == c_Size / 2);

		// The same view at 16 times the size, without a jitter.
		constexpr uint32_t c_Finer = 16;
		SceneRendererSpecification finer = specification;
		finer.TemporalAntiAliasing = false;
		PlanarReflection large = reflection;
		large.Size = reflection.Size * c_Finer;
		const ReadbackImage reference = RenderDirect(finer, scene, large, options);
		// A texel of a jittered picture shows what lies at its center less the jitter.
		const auto countMatches = [&](float sign)
		{
			uint32_t matches = 0;
			for (size_t frame = 0; frame < pictures.size(); frame++)
			{
				for (uint32_t y = 1; y + 1 < size; y++)
				{
					for (uint32_t x = 1; x + 1 < size; x++)
					{
						const glm::vec2 sample = (glm::vec2(x, y) + 0.5f - sign * jitters[frame]) * static_cast<float>(c_Finer);
						const float expected = ReadHalfTexel(reference, static_cast<uint32_t>(sample.x), static_cast<uint32_t>(sample.y)).x;
						matches += (ReadHalfTexel(pictures[frame], x, y).x > 0.5f) == (expected > 0.5f) ? 1 : 0;
					}
				}
			}
			return static_cast<double>(matches) / static_cast<double>(pictures.size() * (size - 2) * (size - 2));
		};
		const double matching = countMatches(1.0f);
		CHECK(matching > 0.999);
		CHECK(countMatches(-1.0f) < 0.999);
		CHECK(countMatches(0.0f) < 0.999);

		// Their average is close to the finer picture's, as no single one is.
		double averageError = 0.0;
		double singleError = 0.0;
		for (uint32_t y = 0; y < size; y++)
		{
			for (uint32_t x = 0; x < size; x++)
			{
				double exact = 0.0;
				for (uint32_t row = 0; row < c_Finer; row++)
				{
					for (uint32_t column = 0; column < c_Finer; column++)
						exact += ReadHalfTexel(reference, x * c_Finer + column, y * c_Finer + row).x;
				}
				exact /= c_Finer * c_Finer;
				double average = 0.0;
				for (const ReadbackImage& picture : pictures)
					average += ReadHalfTexel(picture, x, y).x;
				average /= static_cast<double>(pictures.size());
				averageError += (average - exact) * (average - exact);
				const double single = ReadHalfTexel(pictures.front(), x, y).x;
				singleError += (single - exact) * (single - exact);
			}
		}
		MESSAGE("squared error to the finer picture: one frame ", singleError, ", eight ", averageError);
		CHECK(averageError < 0.25 * singleError);

		// Without the resolve nothing would take the jitter out again.
		postProcess.AntiAliasing = false;
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		CHECK(FindReflection(renderer, mirror).Jitter == glm::vec2(0.0f));
		const ReadbackImage still = ReadColor(FindReflection(renderer, mirror).Color);
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		CHECK(Compare(still, ReadColor(FindReflection(renderer, mirror).Color)).Codes == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Every shadowed lamp of the view has its shadow in the mirror: none shines through a wall")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		MaterialProperties surface;
		surface.Roughness = 1.0f;
		surface.BaseColor = glm::vec4(0.9f, 0.9f, 0.9f, 1.0f);
		const AssetHandle white = assets.AddMaterial(surface);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.AmbientColor = glm::vec3(0.0f);
		sky.ShowBackground = false;
		// A room without a light over the mirror; behind a thick wall, lamps at several distances from it.
		Entity ceiling = AddMesh(scene, BuiltinAssets::CubeMesh, white, glm::vec3(0.0f, 3.5f, 0.0f), "Ceiling");
		ceiling.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 1.0f, 20.0f);
		Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, white, glm::vec3(0.0f, 0.0f, -3.0f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(40.0f, 20.0f, 1.0f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(5.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 4.0f), glm::vec3(0.0f, 0.0f, 0.0f));
		std::vector<Entity> lamps;
		for (int index = 0; index < 8; index++)
		{
			Entity lamp = AddPointLight(scene, glm::vec3(-2.0f + 0.6f * static_cast<float>(index), 1.0f, -4.5f - 0.3f * static_cast<float>(index)), glm::vec3(1.0f), 60.0f, 14.0f);
			lamp.GetComponent<PointLightComponent>().CastShadows = true;
			lamps.push_back(lamp);
		}
		for (const RendererQualityPreset preset : { RendererQualityPreset::Low, RendererQualityPreset::High })
		{
			CAPTURE(std::string(RendererQuality::PresetToString(preset)));
			SceneRendererSpecification specification = MirrorSpecification();
			specification.Quality = RendererQuality::GetPreset(preset);
			// As many as the view gives a shadow.
			const size_t shadowed = std::min<size_t>(specification.Quality.MaxShadowedLocalLights, lamps.size());
			for (size_t index = 0; index < lamps.size(); index++)
			{
				lamps[index].SetActive(index < shadowed);
				lamps[index].GetComponent<PointLightComponent>().CastShadows = true;
				lamps[index].MarkModified<PointLightComponent>();
			}
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			SceneRenderOptions options;
			options.PreExposure = 1.0f;
			const auto brightest = [&]()
			{
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
				const ReadbackImage picture = ReadColor(FindReflection(renderer, mirror).Color);
				return Compare(picture, picture).Brightest;
			};
			CHECK(brightest() <= 1);
			// One without a shadow does shine through.
			lamps.front().GetComponent<PointLightComponent>().CastShadows = false;
			lamps.front().MarkModified<PointLightComponent>();
			CHECK(brightest() > 40);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Particles show in a mirror that draws effects, and the view's own are what they were")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		VFX::ParticleScene particles(VFX::MakeEffect({ { "Texture", VFX::FormatHandle(white) }, { "Emission", 100.0 } }));
		const glm::vec3 place(0.4f, 1.0f, 0.0f);
		particles.Add(place, 0.8f, glm::vec4(1.0f));
		VFX::ScopedSimulation simulation(particles.Simulation);
		Entity mirror = AddMirror(particles.SceneData, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 5.0f), glm::vec3(0.0f, 0.2f, 0.0f));
		SceneRenderer with(MirrorSpecification());
		SceneRenderer without(MirrorSpecification(0));
		for (SceneRenderer* renderer : { &with, &without })
			renderer->SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f / 256.0f;
		const auto settle = [&](SceneRenderer& renderer)
		{
			for (int attempt = 0; attempt < 30; attempt++)
			{
				REQUIRE(renderer.Render(particles.SceneData, camera, nullptr, options));
				if (renderer.GetStats().PendingAssets == 0 && attempt >= 1)
					break;
			}
			REQUIRE(renderer.GetStats().PendingAssets == 0);
		};
		settle(with);
		settle(without);
		const PlanarReflection reflection = FindReflection(with, mirror);
		REQUIRE(reflection.State == PlanarState::Drawn);
		const glm::uvec2 pixel = ProjectToPixel(reflection.Camera, place, c_Size);
		CHECK(ReadHalfTexel(ReadColor(reflection.Color), pixel.x, pixel.y).x == doctest::Approx(100.0f / 256.0f).epsilon(0.01));
		CHECK(ReadColor(with.GetHDRTexture()).Pixels == ReadColor(without.GetHDRTexture()).Pixels);

		mirror.GetComponent<PlanarReflectionComponent>().DrawEffects = false;
		REQUIRE(with.Render(particles.SceneData, camera, nullptr, options));
		CHECK(ReadHalfTexel(ReadColor(FindReflection(with, mirror).Color), pixel.x, pixel.y).x == 0.0f);
		CHECK(ReadColor(with.GetHDRTexture()).Pixels == ReadColor(without.GetHDRTexture()).Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A mirror takes the computed sky of the view it belongs to, and never another scene's")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		MaterialProperties surface;
		surface.Roughness = 0.6f;
		const AssetHandle material = assets.AddMaterial(surface);
		const auto fill = [&](Scene& scene, const glm::vec3& zenith)
		{
			AddNeutralPostProcess(scene);
			AddMesh(scene, BuiltinAssets::SphereMesh, material, glm::vec3(0.0f, 1.0f, 0.0f), "Ball");
			AddProceduralSky(scene, zenith);
			return AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(5.0f));
		};
		Scene first;
		const Entity firstMirror = fill(first, glm::vec3(0.1f, 0.3f, 0.9f));
		Entity sun = AddSun(first, glm::vec3(0.3f, -1.0f, -0.2f), 2.0f, false);
		Scene second;
		const Entity secondMirror = fill(second, glm::vec3(0.9f, 0.2f, 0.1f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 4.0f), glm::vec3(0.0f, 0.2f, 0.0f));
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		for (int frame = 0; frame < 3; frame++)
			REQUIRE(renderer.Render(first, camera, nullptr, options));

		// The sun moves: one sky is computed a frame, and the mirror shows the frame's before.
		for (int frame = 0; frame < 4; frame++)
		{
			CAPTURE(frame);
			sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::vec3(0.3f, -1.0f, 0.1f * static_cast<float>(frame)));
			sun.MarkModified<TransformComponent>();
			REQUIRE(renderer.Render(first, camera, nullptr, options));
			CHECK(renderer.GetStats().EnvironmentUpdates == 1);
			SceneRenderer* mirrored = renderer.FindPlanarRenderer(firstMirror.GetHandle());
			REQUIRE(mirrored);
			CHECK(mirrored->GetStats().EnvironmentUpdates == 0);
			CHECK(mirrored->GetStats().EnvironmentLighting);
		}
		// Once it stands still both skies are the same: the picture is that of a renderer that computed its own.
		REQUIRE(renderer.Render(first, camera, nullptr, options));
		const PlanarReflection settled = FindReflection(renderer, firstMirror);
		CHECK(Compare(ReadColor(settled.Color), RenderDirect(MirrorSpecification(), first, settled, options)).Codes <= 1);

		// A renderer of single images that draws another scene next lends nothing of the last one.
		REQUIRE(renderer.Render(second, camera, nullptr, options));
		const PlanarReflection other = FindReflection(renderer, secondMirror);
		REQUIRE(other.State == PlanarState::Drawn);
		CHECK(Compare(ReadColor(other.Color), RenderDirect(MirrorSpecification(), second, other, options)).Codes <= 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The views of light show it in the mirror too, and those of values draw no mirror")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		Corridor corridor;
		const SceneRendererSpecification specification = MirrorSpecification();
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		const auto picture = [&](SceneLightingView view)
		{
			options.LightingView = view;
			REQUIRE(renderer.Render(*corridor.Contents, corridor.Camera, nullptr, options));
			REQUIRE(FindReflection(renderer, corridor.Left).State == PlanarState::Drawn);
			return ReadColor(FindReflection(renderer, corridor.Left).Color);
		};
		const ReadbackImage lit = picture(SceneLightingView::None);
		CHECK(Compare(lit, picture(SceneLightingView::Luminance)).Codes == 0);
		for (const SceneLightingView view : { SceneLightingView::Lighting, SceneLightingView::Diffuse, SceneLightingView::Specular })
		{
			CAPTURE(static_cast<int>(view));
			const ReadbackImage light = picture(view);
			CHECK(Compare(light, lit).Codes > 20);
			CHECK(Compare(light, RenderDirect(specification, *corridor.Contents, FindReflection(renderer, corridor.Left), options)).Codes <= 1);
		}
		for (const SceneLightingView view : { SceneLightingView::Albedo, SceneLightingView::AmbientOcclusion, SceneLightingView::Clusters })
		{
			CAPTURE(static_cast<int>(view));
			options.LightingView = view;
			REQUIRE(renderer.Render(*corridor.Contents, corridor.Camera, nullptr, options));
			CHECK(renderer.GetPlanarReflections().empty());
			CHECK(renderer.GetStats().PlanarReflections == 0);
			CHECK(renderer.GetStats().PlanarViews == 1);
		}
		CHECK(Compare(lit, picture(SceneLightingView::None)).Codes == 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A renderer of HDR images alone refuses a frame that asks for more")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		Scene scene;
		AddNeutralPostProcess(scene);
		SceneRenderer renderer(SceneRendererSpecification::ForReflection(ExactSpecification()));
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		CHECK_FALSE(renderer.Render(scene, camera));
		SceneRenderOptions options;
		options.HDROutput = true;
		CHECK(renderer.Render(scene, camera, nullptr, options));
		CHECK(renderer.GetHDRTexture());
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame waits for a texture only its mirror sees")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(WriteGradientStreamingPack());
		REQUIRE(manager);
		AssetManager::SetActive(manager);
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			// High over the mirror, above the view.
			Entity poster = AddMesh(scene, BuiltinAssets::CubeMesh, c_GradientMaterialHandle, glm::vec3(0.0f, 6.0f, -2.0f), "Poster");
			poster.GetComponent<TransformComponent>().Scale = glm::vec3(3.0f, 0.1f, 3.0f);
			AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(8.0f));
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.6f, 4.0f), glm::vec3(0.0f, 0.0f, 0.0f));
			SceneRendererSpecification specification = MirrorSpecification();
			specification.GPUDriven = GPUDrivenMode::Off; // Decides what is in view before it asks for materials
			SceneRenderer with(specification);
			specification.MaxPlanarReflections = 0;
			SceneRenderer without(specification);
			for (SceneRenderer* renderer : { &without, &with })
				renderer->SetViewportSize(c_Size, c_Size);
			REQUIRE(without.Render(scene, camera));
			CHECK(without.GetStats().PendingAssets == 0);
			REQUIRE(with.Render(scene, camera));
			REQUIRE(with.GetStats().PlanarReflections == 1);
			CHECK(with.GetStats().PendingAssets > 0);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
			while (with.GetStats().PendingAssets > 0 && std::chrono::steady_clock::now() < deadline)
			{
				manager->Update();
				REQUIRE(with.Render(scene, camera));
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			CHECK(with.GetStats().PendingAssets == 0);
			CHECK(manager->GetAssetState(c_GradientTextureHandle) == AssetState::Ready);
		}
		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
