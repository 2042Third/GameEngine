#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// What the surfaces in a mirror's plane show of it (GPUScenePlanarReflectionTests.cpp and GPUScenePlanarReflectionViewTests.cpp hold
// the mirrored pictures themselves).

using namespace Strata;
using namespace Strata::Tests;
using PlanarState = PlanarReflectionOrder::State;

namespace
{

	constexpr uint32_t c_Size = 160;
	const glm::quat c_Flat = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
	const glm::quat c_FacesFront = glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)); // +Z

	SkyLightComponent& AddAtmosphere(Scene& scene, const glm::vec3& sunDirection, bool haze)
	{
		AddSun(scene, sunDirection, 3.0f, false);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Atmosphere;
		sky.AerialPerspective = haze;
		sky.AerialPerspectiveScale = SkyLightComponent::c_MaxAerialPerspectiveScale;
		return sky;
	}

	// Renders until the scene's sky lights it, then once more.
	void RenderSettled(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		} while (!renderer.GetStats().EnvironmentLighting && std::chrono::steady_clock::now() < deadline);
		REQUIRE(renderer.GetStats().EnvironmentLighting);
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
	}

}

TEST_SUITE("GPU.SceneRenderer.PlanarReflections.Surfaces")
{
	TEST_CASE("The outdoor air begins at the mirror: a wall mirror in a room shows none of it, one outdoors what lies past the mirror")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		SkyLightComponent& sky = AddAtmosphere(scene, glm::normalize(glm::vec3(0.3f, -0.6f, -0.5f)), true);
		HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		fog.Density = 0.05f;
		fog.HeightFalloff = 0.05f;
		// A wall mirror at z = -4 faces the back wall at z = 6; the camera stands between them, its image 8 m behind the mirror.
		Entity back = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(0.6f, 0.4f, 0.2f, 1.0f))), glm::vec3(0.0f, 0.0f, 6.5f), "Back");
		back.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 60.0f, 1.0f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f, 0.0f, -4.0f), c_FacesFront, glm::vec2(6.0f));
		Entity room = scene.CreateEntity("Room");
		room.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 1.0f);
		ReflectionProbeComponent& probe = room.AddComponent<ReflectionProbeComponent>();
		probe.Extents = glm::vec3(14.0f, 14.0f, 5.2f);
		probe.Room = true;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f, 0.0f, -4.0f));
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		const auto picture = [&]()
		{
			RenderSettled(renderer, scene, camera, options);
			REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
			return ReadColor(FindReflection(renderer, mirror).Color);
		};
		const ReadbackImage inRoom = picture();
		CHECK(renderer.FindPlanarRenderer(mirror.GetHandle())->GetStats().HeightFog);
		CHECK(renderer.FindPlanarRenderer(mirror.GetHandle())->GetStats().AerialPerspective);
		probe.Room = false;
		const ReadbackImage outdoors = picture();
		fog.Density = 0.0f;
		sky.AerialPerspective = false;
		const ReadbackImage clear = picture();
		CHECK(Compare(inRoom, clear).Codes == 0);
		CHECK(ReadHalfTexel(clear, c_Size / 2, c_Size / 2).x == doctest::Approx(0.6f).epsilon(0.01));

		// Outdoors the middle of the picture shows the back wall through the 10 m past the mirror, not the 18 m from its camera.
		probe.Room = false;
		fog.Density = 0.05f;
		fog.ColorFromSky = false;
		fog.Color = glm::vec3(0.0f);
		const float seen = ReadHalfTexel(picture(), c_Size / 2, c_Size / 2).x;
		CHECK(seen == doctest::Approx(0.6f * std::exp(-0.05f * 10.0f)).epsilon(0.01));
		CHECK(Compare(outdoors, clear).Codes > 5);
		// The fog's start distance still counts from the viewer, along the whole way of the light.
		fog.StartDistance = 13.0f;
		CHECK(ReadHalfTexel(picture(), c_Size / 2, c_Size / 2).x == doctest::Approx(0.6f * std::exp(-0.05f * 5.0f)).epsilon(0.01));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A mirrored view leaves out the sun's disk and the glow of its lights' faces, which the mirror shows as highlights")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// The sun stands where the middle of a floor mirror shows it, a panel beside it.
		const glm::vec3 eye(0.0f, 4.0f, 4.0f);
		AddAtmosphere(scene, glm::normalize(glm::vec3(0.0f, -1.0f, 1.0f)), false);
		const glm::vec3 place(2.0f, 2.0f, -2.0f);
		Entity panel = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Emitting(2.0f)), place, "Panel");
		panel.AddComponent<LightSurfaceComponent>();
		Entity light = scene.CreateEntity("Light");
		light.GetComponent<TransformComponent>().Translation = place - glm::vec3(0.0f, 0.6f, 0.0f);
		light.AddComponent<RectLightComponent>().CastShadows = false;
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(7.0f));
		const SceneCamera camera = LookAt(eye, glm::vec3(0.0f));
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		RenderSettled(renderer, scene, camera, options);
		const PlanarReflection reflection = FindReflection(renderer, mirror);
		REQUIRE(reflection.State == PlanarState::Drawn);
		const ReadbackImage shown = ReadColor(reflection.Color);

		// The same camera's own picture shows both.
		SceneRenderer direct(SceneRendererSpecification::ForReflection(MirrorSpecification()));
		direct.SetViewportSize(c_Size, c_Size);
		options.HDROutput = true;
		RenderSettled(direct, scene, reflection.Camera, options);
		const ReadbackImage whole = ReadColor(direct.GetHDRTexture());
		const glm::uvec2 face = ProjectToPixel(reflection.Camera, place, c_Size);
		CHECK(ReadHalfTexel(whole, face.x, face.y).x == doctest::Approx(2.0f));
		CHECK(ReadHalfTexel(shown, face.x, face.y).x == 0.0f); // It still hides what lies behind it
		const float sky = ReadHalfTexel(shown, c_Size / 2 - 10, c_Size / 2).x;
		CHECK(ReadHalfTexel(whole, c_Size / 2, c_Size / 2).x > 100.0f * sky);
		CHECK(ReadHalfTexel(shown, c_Size / 2, c_Size / 2).x < 2.0f * sky);
		CHECK(sky > 0.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A perfect mirror shows what the reflected camera sees, within a code")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		const glm::quat rotations[] = { c_Flat, c_FacesFront, glm::angleAxis(glm::radians(41.0f), glm::normalize(glm::vec3(0.6f, 0.3f, -1.0f))) };
		const auto check = [&](const glm::vec3& origin, const glm::quat& rotation, GPUDrivenMode mode, RendererQualityPreset preset, bool entityIDs)
		{
			CAPTURE(origin.x);
			CAPTURE(rotation.w);
			CAPTURE(mode == GPUDrivenMode::Auto);
			CAPTURE(std::string(RendererQuality::PresetToString(preset)));
			CAPTURE(entityIDs);
			gpu.ReleaseFinished(); // The six renderers of the check before, or a software driver holds all of theirs
			SceneTestAssets assets;
			TestSkinningPoses poses;
			Scene scene;
			FillMirrorScene(assets, scene, poses, origin, rotation);
			// Without its lamp the scene has room for a sharper shadow of the rect light, which would change its highlight below.
			scene.FindEntityByName("Panel").GetComponent<RectLightComponent>().CastShadows = false;
			Entity mirror = AddMirror(scene, origin, rotation, glm::vec2(5.0f));
			mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
			Entity surface = AddMirrorSurface(assets, scene, origin, rotation, glm::vec2(5.0f));
			const SceneCamera camera = LookAt(origin + rotation * glm::vec3(0.6f, 2.5f, 4.5f), origin + rotation * glm::vec3(0.0f, 0.2f, 0.0f));
			SceneRendererSpecification specification = MirrorSpecification();
			specification.GPUDriven = mode;
			specification.Quality = RendererQuality::GetPreset(preset);
			SceneRenderOptions options;
			options.PreExposure = 1.0f;
			// Where the view shows the mirror itself, with nothing before it.
			SceneRenderer identifier(specification);
			identifier.SetViewportSize(c_Size, c_Size);
			REQUIRE(identifier.Render(scene, camera, nullptr, options));
			const std::vector<glm::uvec2> pixels = FindPixels(identifier, surface);
			CHECK(pixels.size() > 4000);

			specification.EntityIDs = entityIDs;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			const PlanarReflection reflection = FindReflection(renderer, mirror);
			REQUIRE(reflection.State == PlanarState::Drawn);
			const ReadbackImage shown = ReadColor(renderer.GetHDRTexture());
			const ReadbackImage direct = RenderDirect(specification, scene, reflection, options);
			// What the surface shows beside the picture: its highlights of the sun and of the rect light, which no picture holds, but none of
			// the lamp's, which the mirror shows itself (it has no bulb here). The stain on the surface is lit by the lamp as ever.
			specification.MaxPlanarReflections = 0;
			const auto drawPlain = [&]()
			{
				SceneRenderer plain(specification);
				plain.SetViewportSize(c_Size, c_Size);
				REQUIRE(plain.Render(scene, camera, nullptr, options));
				return ReadColor(plain.GetHDRTexture());
			};
			const ReadbackImage stained = drawPlain();
			scene.FindEntityByName("Stain").SetActive(false);
			const ReadbackImage unstained = drawPlain();
			scene.DestroyEntity(scene.FindEntityByName("Lamp"));
			const ReadbackImage highlights = drawPlain();
			uint32_t stains = 0;
			uint32_t others = 0;
			int brightest = 0;
			glm::uvec2 worst(0);
			for (const glm::uvec2& pixel : pixels)
			{
				const glm::vec4 seen = ReadHalfTexel(shown, pixel.x, pixel.y);
				const bool isStain = ReadHalfTexel(stained, pixel.x, pixel.y) != ReadHalfTexel(unstained, pixel.x, pixel.y);
				stains += isStain ? 1u : 0u;
				const glm::vec4 expected = ReadHalfTexel(direct, c_Size - 1 - pixel.x, pixel.y) + ReadHalfTexel(isStain ? stained : highlights, pixel.x, pixel.y);
				int difference = 0;
				for (int channel = 0; channel < 3; channel++)
				{
					difference = std::max(difference, std::abs(GetCode(seen[channel]) - GetCode(expected[channel])));
					brightest = std::max(brightest, GetCode(expected[channel]));
				}
				others += difference > 1 ? 1u : 0u;
				worst = difference > 1 ? pixel : worst;
			}
			CAPTURE(worst.x);
			CAPTURE(worst.y);
			// But for a pixel where the arm goes into the mirror: there the mirrored camera looks through under the arm, which the mirror
			// leaves out (Include/PlanarPicture.slang).
			CHECK(others <= 1);
			CHECK(brightest > 100);
			CHECK(stains > 10);
			CHECK(stains < pixels.size() / 20);
			scene.UnregisterService<ISkinningPoses>(poses);
		};
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			for (const glm::quat& rotation : rotations)
				check(glm::vec3(0.0f), rotation, mode, RendererQualityPreset::Medium, true);
			check(glm::vec3(10000.0f, 20.0f, -10000.0f), rotations[2], mode, RendererQualityPreset::Medium, true);
		}
		for (const RendererQualityPreset preset : { RendererQualityPreset::Low, RendererQualityPreset::High, RendererQualityPreset::Ultra })
			check(glm::vec3(0.0f), rotations[0], GPUDrivenMode::Auto, preset, preset != RendererQualityPreset::Low);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A flat mirror shows its picture's texels bit for bit, and what stands still in it does not move at all")
	{
		// Its rays end on the texels but for a millionth of one. Neighbors mixed in by that much made the last bits of the same frame
		// differ from one moment to the next on an RTX 5090, with the same bits in everything the pass read, and temporal
		// anti-aliasing, which looked its history up beside the texels too, made up to 9 codes of them.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.2f);
		for (int index = 0; index < 8; index++)
		{
			const glm::vec3 color(0.2f + 0.1f * static_cast<float>(index), 0.9f - 0.1f * static_cast<float>(index), 0.3f);
			Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(color, 1.0f))),
				glm::vec3(-2.1f + 0.6f * static_cast<float>(index), 0.7f + 0.4f * static_cast<float>(index % 3), 0.2f + 0.6f * static_cast<float>(index % 2)), "Box");
			box.GetComponent<TransformComponent>().Scale = glm::vec3(0.35f, 0.5f, 0.35f);
			box.GetComponent<TransformComponent>().Rotation = glm::angleAxis(0.5f * static_cast<float>(index), glm::normalize(glm::vec3(0.2f, 1.0f, 0.3f)));
		}
		Entity mirror = AddMirror(scene, glm::vec3(0.0f, 0.0f, 0.5f), c_Flat, glm::vec2(8.0f, 6.0f));
		mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
		Entity surface = AddMirrorSurface(assets, scene, glm::vec3(0.0f, 0.0f, 0.5f), c_Flat, glm::vec2(6.0f, 4.0f));
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		for (const bool temporal : { false, true })
		{
			CAPTURE(temporal);
			postProcess.AntiAliasing = temporal;
			SceneRendererSpecification specification = MirrorSpecification();
			specification.TemporalAntiAliasing = temporal;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			// Other views and, with anti-aliasing, other parts of a pixel: each rounds elsewhere.
			for (uint32_t frame = 0; frame < 8; frame++)
			{
				CAPTURE(frame);
				const SceneCamera camera = LookAt(glm::vec3(0.1f * static_cast<float>(frame), 2.0f, 5.0f), glm::vec3(0.0f, 0.0f, 0.5f));
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				const PlanarReflection reflection = FindReflection(renderer, mirror);
				REQUIRE(reflection.State == PlanarState::Drawn);
				// Inside the surface alone: beside its edge the picture shows, under it, what no flat mirror would (IsPictureSeen).
				std::vector<glm::uvec2> pixels = FindPixels(renderer, surface);
				std::vector<uint8_t> covered(static_cast<size_t>(c_Size) * c_Size, 0);
				for (const glm::uvec2& pixel : pixels)
					covered[static_cast<size_t>(pixel.y) * c_Size + pixel.x] = 1;
				std::erase_if(pixels, [&](const glm::uvec2& pixel)
				{
					if (pixel.x == 0 || pixel.y == 0 || pixel.x + 1 >= c_Size || pixel.y + 1 >= c_Size)
						return true;
					size_t around = 0;
					for (uint32_t y = pixel.y - 1; y <= pixel.y + 1; y++)
					{
						for (uint32_t x = pixel.x - 1; x <= pixel.x + 1; x++)
							around += covered[static_cast<size_t>(y) * c_Size + x];
					}
					return around < 9;
				});
				CHECK(pixels.size() > 4000);
				const ReadbackImage shown = ReadColor(renderer.GetPlanarSurfaceTexture());
				const ReadbackImage picture = ReadColor(reflection.Color);
				REQUIRE(glm::uvec2(picture.Width, picture.Height) == glm::uvec2(c_Size));
				size_t others = 0;
				size_t bright = 0;
				glm::uvec2 worst(0);
				for (const glm::uvec2& pixel : pixels)
				{
					const glm::vec4 expected(glm::vec3(ReadHalfTexel(picture, c_Size - 1 - pixel.x, pixel.y)), 1.0f);
					bright += expected.y > 0.1f ? 1u : 0u;
					if (ReadHalfTexel(shown, pixel.x, pixel.y) != expected)
					{
						others++;
						worst = pixel;
					}
				}
				CAPTURE(worst.x);
				CAPTURE(worst.y);
				CAPTURE(ReadHalfTexel(shown, worst.x, worst.y).x);
				CAPTURE(ReadHalfTexel(shown, worst.x, worst.y).y);
				CAPTURE(ReadHalfTexel(shown, worst.x, worst.y).w);
				CAPTURE(ReadHalfTexel(picture, c_Size - 1 - worst.x, worst.y).x);
				CAPTURE(ReadHalfTexel(picture, c_Size - 1 - worst.x, worst.y).y);
				CHECK(bright > 500);
				CHECK(others == 0);
				if (!temporal)
					continue;
				// The same view again: the motion of the reflected image (two half floats) is none, not nearly none.
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				ReadbackImage motion;
				REQUIRE(Renderer::ReadTexture(renderer.GetPlanarMotionTexture(), motion));
				REQUIRE(motion.BytesPerPixel == sizeof(uint32_t));
				size_t moving = 0;
				for (const glm::uvec2& pixel : pixels)
				{
					uint32_t packed = 0;
					std::memcpy(&packed, motion.Pixels.data() + (static_cast<size_t>(pixel.y) * c_Size + pixel.x) * sizeof(packed), sizeof(packed));
					moving += glm::unpackHalf2x16(packed) != glm::vec2(0.0f) ? 1u : 0u;
				}
				CHECK(moving == 0);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A lamp in a mirror is its bulb, without a second, blown-out highlight over it, and a rough floor keeps the highlight")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene).AmbientOcclusion = false;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		// A bulb that shines with its light inside.
		const glm::vec3 place(0.3f, 1.0f, -1.0f);
		Entity bulb = AddMesh(scene, BuiltinAssets::SphereMesh, assets.AddMaterial(UnlitColor(glm::vec4(2.0f, 1.8f, 1.5f, 1.0f))), place, "Bulb");
		bulb.GetComponent<TransformComponent>().Scale = glm::vec3(0.3f);
		bulb.GetComponent<MeshRendererComponent>().CastShadows = false;
		AddPointLight(scene, place, glm::vec3(1.0f, 0.9f, 0.75f), 5.0f, 10.0f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f));
		mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(6.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.8f, 3.0f), glm::vec3(0.0f, 0.0f, 0.4f));
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		const auto render = [&](uint32_t planes, float roughness, SceneRenderer& renderer)
		{
			MaterialProperties properties = PerfectMirror();
			properties.Roughness = roughness;
			floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
			floor.MarkModified<MeshRendererComponent>();
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			CHECK(renderer.GetStats().PlanarReflections == planes);
			return ReadColor(renderer.GetHDRTexture());
		};
		SceneRenderer renderer(MirrorSpecification());
		SceneRenderer plain(MirrorSpecification(0));
		const ReadbackImage shown = render(1, 0.0f, renderer);
		const ReadbackImage highlight = render(0, 0.0f, plain);
		const ReadbackImage direct = RenderDirect(MirrorSpecification(), scene, FindReflection(renderer, mirror), options);
		const std::vector<glm::uvec2> pixels = FindPixels(renderer, floor);
		CHECK(pixels.size() > 4000);
		const auto getBrightest = [&pixels](const ReadbackImage& image)
		{
			float brightest = 0.0f;
			for (const glm::uvec2& pixel : pixels)
				brightest = std::max(brightest, ReadHalfTexel(image, pixel.x, pixel.y).x);
			return brightest;
		};
		float largest = 0.0f;
		for (const glm::uvec2& pixel : pixels)
			largest = std::max(largest, std::abs(ReadHalfTexel(shown, pixel.x, pixel.y).x - ReadHalfTexel(direct, c_Size - 1 - pixel.x, pixel.y).x));
		CHECK(largest < 0.02f);
		CHECK(getBrightest(shown) == doctest::Approx(2.0f).epsilon(0.01));
		CHECK(getBrightest(highlight) > 20.0f); // What a mirror without a picture has in its place

		// A blurred picture of a bulb is no highlight: from a roughness of 0.15 the light draws it as without a plane.
		const ReadbackImage rough = render(1, 0.3f, renderer);
		const ReadbackImage roughHighlight = render(0, 0.3f, plain);
		float least = std::numeric_limits<float>::max();
		for (const glm::uvec2& pixel : pixels)
			least = std::min(least, ReadHalfTexel(rough, pixel.x, pixel.y).x - ReadHalfTexel(roughHighlight, pixel.x, pixel.y).x);
		CHECK(least > -0.01f);
		CHECK(getBrightest(roughHighlight) > 0.5f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Fog before the mirror and past it adds up to the fog of the light's whole way")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// Things that shine by themselves, before a wall behind the camera.
		const glm::vec3 places[] = { { -1.5f, 0.3f, 2.0f }, { 1.2f, -0.6f, 3.5f }, { 0.0f, 1.5f, 1.0f } };
		for (const glm::vec3& place : places)
			AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(0.8f, 0.5f, 0.3f, 1.0f))), place, "Cube");
		Entity back = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(0.2f, 0.9f, 0.4f, 1.0f))), glm::vec3(0.0f, 0.0f, 9.0f), "Back");
		back.GetComponent<TransformComponent>().Scale = glm::vec3(40.0f, 40.0f, 1.0f);
		HeightFogComponent& fog = scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		fog.Density = 0.08f;
		fog.HeightFalloff = 0.2f;
		fog.StartDistance = 1.0f;
		fog.ColorFromSky = false; // The light the fog scatters is the same in every direction...
		fog.Color = glm::vec3(0.3f, 0.4f, 0.5f);
		fog.SunScattering = 0.0f; // ...the sun's too
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_FacesFront, glm::vec2(5.0f));
		mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
		Entity surface = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_FacesFront, glm::vec2(5.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.6f, 1.0f, 6.0f), glm::vec3(0.0f));
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		const std::vector<glm::uvec2> pixels = FindPixels(renderer, surface);
		CHECK(pixels.size() > 4000);
		const ReadbackImage shown = ReadColor(renderer.GetHDRTexture());
		const PlanarReflection reflection = FindReflection(renderer, mirror);

		// The reflected camera without a mirror to start at: nothing stands behind it but the surface itself.
		scene.DestroyEntity(surface);
		SceneRenderer direct(SceneRendererSpecification::ForReflection(MirrorSpecification()));
		direct.SetViewportSize(c_Size, c_Size);
		options.HDROutput = true;
		REQUIRE(direct.Render(scene, reflection.Camera, nullptr, options));
		const ReadbackImage whole = ReadColor(direct.GetHDRTexture());
		uint32_t compared = 0;
		int codes = 0;
		for (const glm::uvec2& pixel : pixels)
		{
			const glm::uvec2 other(c_Size - 1 - pixel.x, pixel.y);
			const glm::vec4 expected = ReadHalfTexel(whole, other.x, other.y);
			for (int channel = 0; channel < 3; channel++)
				codes = std::max(codes, std::abs(GetCode(ReadHalfTexel(shown, pixel.x, pixel.y)[channel]) - GetCode(expected[channel])));
			compared++;
		}
		CHECK(compared > 4000);
		CHECK(codes <= 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The reflection fades toward the rectangle's edges, off its plane, on tilted and on rough surfaces, and unlit ones take none")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		// A white ceiling over a floor that reflects perfectly and has no light of its own: the image is the plane's weight.
		Entity ceiling = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(1.0f))), glm::vec3(0.0f, 10.5f, 0.0f), "Ceiling");
		ceiling.GetComponent<TransformComponent>().Scale = glm::vec3(400.0f, 1.0f, 400.0f);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(4.0f, 6.0f));
		PlanarReflectionComponent& plane = mirror.GetComponent<PlanarReflectionComponent>();
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(20.0f));
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 8.0f, 0.001f), glm::vec3(0.0f), 8.0f); // From above, 20 pixels a meter
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		const auto render = [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
			return ReadColor(renderer.GetHDRTexture());
		};
		const auto weightAt = [](const ReadbackImage& image, float x, float z)
		{
			return ReadHalfTexel(image, static_cast<uint32_t>(c_Size / 2 + x * 20.0f), static_cast<uint32_t>(c_Size / 2 + z * 20.0f)).x;
		};
		const auto smooth = [](float t) { return t * t * (3.0f - 2.0f * t); };

		// Edges: whole inside, nothing outside, a smooth blend between, and a sharp cut without one.
		plane.BlendDistance = 1.0f;
		ReadbackImage image = render();
		CHECK(weightAt(image, 0.0f, 0.0f) == doctest::Approx(1.0f).epsilon(0.002));
		CHECK(weightAt(image, 0.0f, 1.9f) == doctest::Approx(1.0f).epsilon(0.002));
		for (int step = 0; step < 20; step++)
		{
			CAPTURE(step);
			const float inside = (static_cast<float>(step) + 0.5f) / 20.0f; // A pixel's center
			CHECK(weightAt(image, 2.0f - inside, 0.0f) == doctest::Approx(smooth(inside)).epsilon(0.02));
			CHECK(weightAt(image, 0.0f, inside - 3.0f) == doctest::Approx(smooth(inside)).epsilon(0.02));
		}
		CHECK(weightAt(image, 2.03f, 0.0f) == 0.0f);
		CHECK(weightAt(image, 0.0f, 3.03f) == 0.0f);
		plane.BlendDistance = 0.0f;
		image = render();
		CHECK(weightAt(image, 1.97f, 2.97f) == doctest::Approx(1.0f).epsilon(0.002));
		CHECK(weightAt(image, 2.03f, 0.0f) == 0.0f);
		// A blend longer than the rectangle is wide reaches its middle, no farther.
		plane.BlendDistance = 100.0f;
		image = render();
		CHECK(weightAt(image, 0.0f, 0.0f) > 0.99f);
		plane.BlendDistance = 0.0f;
		// Toward its greatest distance the whole of it fades.
		plane.MaxDistance = 8.0f / 0.9f;
		image = render();
		CHECK(FindReflection(renderer, mirror).Fade == doctest::Approx(0.5f).epsilon(0.01));
		CHECK(weightAt(image, 0.0f, 0.0f) == doctest::Approx(FindReflection(renderer, mirror).Fade).epsilon(0.01));
		CHECK(weightAt(image, 1.9f, 2.9f) == doctest::Approx(FindReflection(renderer, mirror).Fade).epsilon(0.01));
		plane.MaxDistance = std::numeric_limits<float>::infinity();

		// Off the plane: whole up to three quarters of Thickness, none from it.
		plane.Thickness = 0.1f;
		const auto atHeight = [&](float height)
		{
			floor.GetComponent<TransformComponent>().Translation.y = height;
			floor.MarkModified<TransformComponent>();
			return weightAt(render(), 0.0f, 0.0f);
		};
		CHECK(atHeight(0.07f) == doctest::Approx(1.0f).epsilon(0.002));
		CHECK(atHeight(0.0875f) == doctest::Approx(0.5f).epsilon(0.02));
		CHECK(atHeight(0.101f) == 0.0f);
		CHECK(atHeight(-0.0875f) == doctest::Approx(0.5f).epsilon(0.02));
		CHECK(atHeight(-0.101f) == 0.0f);

		// Tilted: whole up to 15 degrees, none from 20.
		plane.Thickness = 10.0f;
		const auto tilted = [&](float degrees)
		{
			floor.GetComponent<TransformComponent>().Translation.y = 0.0f;
			floor.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(degrees), glm::vec3(1.0f, 0.0f, 0.0f));
			floor.MarkModified<TransformComponent>();
			return weightAt(render(), 0.0f, 0.0f);
		};
		CHECK(tilted(14.8f) == doctest::Approx(1.0f).epsilon(0.002));
		const float between = tilted(17.5f);
		CHECK(between > 0.2f);
		CHECK(between < 0.8f);
		CHECK(tilted(20.2f) == 0.0f);
		CHECK(tilted(0.0f) == doctest::Approx(1.0f).epsilon(0.002));

		// Rough: whole up to 70% of MaxRoughness, none from it. The light a rough surface reflects of a white room is all of it, too.
		const auto rough = [&](float roughness)
		{
			MaterialProperties properties = PerfectMirror();
			properties.Roughness = roughness;
			floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
			floor.MarkModified<MeshRendererComponent>();
			return weightAt(render(), 0.0f, 0.0f);
		};
		CHECK(rough(0.34f) == doctest::Approx(1.0f).epsilon(0.01));
		CHECK(rough(0.425f) == doctest::Approx(0.5f).epsilon(0.03));
		CHECK(rough(0.505f) == 0.0f);
		plane.MaxRoughness = 0.0f;
		CHECK(rough(0.0f) == doctest::Approx(1.0f).epsilon(0.002));
		CHECK(rough(0.1f) == 0.0f);
		plane.MaxRoughness = 1.0f;
		CHECK(rough(0.85f) == doctest::Approx(0.5f).epsilon(0.03));
		floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(UnlitColor(glm::vec4(0.25f, 0.25f, 0.25f, 1.0f)));
		floor.MarkModified<MeshRendererComponent>();
		CHECK(weightAt(render(), 0.0f, 0.0f) == doctest::Approx(0.25f));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Every level of a plane's blurred picture is written, however smooth the surfaces are that it takes")
	{
		// What a rough surface reads is bounded neither by MaxRoughness nor, in an orthographic view, by the picture's size: a level left
		// out would show it what the memory held before.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity ceiling = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(1.0f))), glm::vec3(0.0f, 10.5f, 0.0f), "Ceiling");
		ceiling.GetComponent<TransformComponent>().Scale = glm::vec3(400.0f, 1.0f, 400.0f);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(20.0f));
		mirror.GetComponent<PlanarReflectionComponent>().MaxRoughness = 0.05f;
		AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(20.0f));
		const SceneCamera orthographic = OrthographicLookAt(glm::vec3(0.0f, 8.0f, 0.001f), glm::vec3(0.0f), 8.0f);
		const SceneCamera perspective = LookAt(glm::vec3(0.0f, 8.0f, 0.001f), glm::vec3(0.0f));
		for (const SceneCamera& camera : { orthographic, perspective })
		{
			CAPTURE(camera.Orthographic);
			SceneRenderer renderer(MirrorSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			SceneRenderOptions options;
			options.PreExposure = 1.0f;
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			const PlanarReflection& reflection = FindReflection(renderer, mirror);
			REQUIRE(reflection.State == PlanarState::Drawn);
			REQUIRE(reflection.Blurred);
			REQUIRE(reflection.Nearness);
			const uint32_t levels = reflection.Blurred->getDesc().mipLevels;
			CHECK(levels >= 6);
			for (uint32_t level = 0; level < levels; level++)
			{
				CAPTURE(level);
				ReadbackImage light;
				ReadbackImage nearness;
				REQUIRE(Renderer::ReadTexture(reflection.Blurred, light, level));
				REQUIRE(Renderer::ReadTexture(reflection.Nearness, nearness, level));
				// The white ceiling, all of which belongs to the mirror.
				const glm::vec4 middle = ReadHalfTexel(light, light.Width / 2, light.Height / 2);
				CHECK(middle.x == doctest::Approx(1.0f).epsilon(0.002));
				CHECK(middle.w == doctest::Approx(1.0f).epsilon(0.002));
				CHECK(ReadHalfTexel(nearness, nearness.Width / 2, nearness.Height / 2).w == doctest::Approx(1.0f).epsilon(0.002));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A thing is as dark at its foot in the mirror as beside it: the mirror's surface occludes though its view leaves it out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		PostProcessComponent& postProcess = scene.GetRegistry().get<PostProcessComponent>(scene.GetRegistry().view<PostProcessComponent>().front());
		postProcess.AmbientOcclusion = true;
		postProcess.AmbientOcclusionRadius = 1.0f;
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(1.0f);
		// A white box on the floor, lit by a white sky alone: its color is what its surface sees of the sky.
		Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(MaterialProperties {}), glm::vec3(0.0f, 1.0f, 0.0f), "Box");
		box.GetComponent<TransformComponent>().Scale = glm::vec3(4.0f, 2.0f, 2.0f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(30.0f));
		AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(30.0f));
		constexpr uint32_t c_Large = 480;
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		for (const float eyeHeight : { 1.2f, 3.5f, 6.0f })
		{
			for (const RendererQualityPreset preset : { RendererQualityPreset::Medium, RendererQualityPreset::Ultra }) // Without and with the depth's levels
			{
				const SceneCamera camera = LookAt(glm::vec3(0.0f, eyeHeight, 6.0f), glm::vec3(0.0f, 0.2f, 1.0f));
				CAPTURE(static_cast<int>(preset));
				SceneRendererSpecification specification = MirrorSpecification();
				specification.Quality.AmbientOcclusionQuality = RendererQuality::GetPreset(preset).AmbientOcclusionQuality;
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(c_Large, c_Large);
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
				const ReadbackImage image = ReadColor(renderer.GetHDRTexture());
				const auto valueAt = [&](float height)
				{
					float sum = 0.0f;
					constexpr int c_Across = 16; // Of the front face, which has one value along a height
					for (int column = 0; column < c_Across; column++)
					{
						const std::optional<glm::uvec2> pixel = FindPixel(camera, glm::vec3(-0.75f + 0.1f * static_cast<float>(column), height, 1.0f), c_Large, c_Large);
						REQUIRE(pixel);
						sum += ReadHalfTexel(image, pixel->x, pixel->y).x;
					}
					return sum / c_Across;
				};
				const float open = valueAt(1.6f);
				CHECK(valueAt(0.05f) < 0.85f * open); // The floor does darken the foot
				for (const float height : { 0.05f, 0.1f, 0.2f, 0.4f, 0.8f, 1.6f })
				{
					const float direct = valueAt(height);
					const float mirrored = valueAt(-height);
					MESSAGE("eye ", eyeHeight, " occlusion quality ", static_cast<int>(specification.Quality.AmbientOcclusionQuality), ", ", height, " m up: ", direct, ", in the mirror ", mirrored);
					// At the foot the mirrored view knows the floor by a closed form alone; above it nothing darkens either.
					CHECK(mirrored == doctest::Approx(direct).epsilon(height > 0.65f ? 0.02 : 0.1));
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A place of the floor shows the same as the camera turns, polished and rough, whole and at the edge of the plane")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.2f);
		Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(1.0f))), glm::vec3(0.0f, 1.0f, 6.0f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 2.0f, 0.001f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(10.0f));
		mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 2.0f;
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(30.0f));
		constexpr uint32_t c_Large = 640;
		const glm::vec3 eye(0.0f, 1.5f, -3.0f);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Large, c_Large);
		for (const float roughness : { 0.0f, 0.2f, 0.35f })
		{
			CAPTURE(roughness);
			MaterialProperties properties = PerfectMirror();
			properties.Roughness = roughness;
			floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
			floor.MarkModified<MeshRendererComponent>();
			std::vector<float> ahead;
			float largest = 0.0f;
			for (const float turn : { 0.0f, -20.0f, 20.0f })
			{
				const float angle = glm::radians(turn);
				const SceneCamera camera = LookAt(eye, eye + glm::vec3(5.5f * std::sin(angle), -1.5f, 5.5f * std::cos(angle)));
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
				const ReadbackImage image = ReadColor(renderer.GetHDRTexture());
				size_t place = 0;
				for (float z = 1.0f; z < 5.8f; z += 0.1f)
				{
					// The line a perfect mirror shows the wall's upper edge at: a pixel to a side it shows the other.
					if (roughness == 0.0f && std::abs(z - (6.0f * 1.5f - 3.0f * 2.0f) / 3.5f) < 0.1f)
						continue;
					const std::optional<glm::uvec2> pixel = FindPixel(camera, glm::vec3(0.0f, 0.0f, z), c_Large, c_Large);
					REQUIRE(pixel);
					const float value = ReadHalfTexel(image, pixel->x, pixel->y).x;
					if (turn == 0.0f)
						ahead.push_back(value);
					else
						largest = std::max(largest, std::abs(value - ahead[place]));
					place++;
				}
			}
			MESSAGE("roughness ", roughness, ": turned by 20 degrees a place changes by at most ", largest);
			// A rough place near the picture's edge has less of its lobe in the picture.
			CHECK(largest < (roughness > 0.3f ? 0.08f : 0.035f));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A normal map bends the reflection as the surface's normals say, times Distortion")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.0f);
		// A ceiling 4 m up in stripes along Z, over a floor mirror whose map leans every normal to one side.
		const AssetHandle white = assets.AddMaterial(UnlitColor(glm::vec4(1.0f)));
		constexpr float c_StripeWidth = 1.5f;
		for (int stripe = -6; stripe <= 6; stripe++)
		{
			Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, white, glm::vec3(static_cast<float>(stripe) * 2.0f * c_StripeWidth, 4.5f, 0.0f), "Stripe");
			entity.GetComponent<TransformComponent>().Scale = glm::vec3(c_StripeWidth, 1.0f, 200.0f);
		}
		Entity black = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f))), glm::vec3(0.0f, 4.6f, 0.0f), "Black");
		black.GetComponent<TransformComponent>().Scale = glm::vec3(200.0f, 1.0f, 200.0f);
		Entity mirror = AddMirror(scene, glm::vec3(0.0f), c_Flat, glm::vec2(8.0f));
		MaterialProperties properties = PerfectMirror();
		properties.NormalMap = assets.AddSolidTexture(glm::u8vec4(140, 128, 254, 255), TextureFormat::RGBA8);
		Entity floor = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Flat, glm::vec2(8.0f));
		floor.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(properties);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 5.0f), glm::vec3(0.0f));
		SceneRenderer renderer(MirrorSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		const glm::vec3 mapped = glm::normalize(glm::vec3(140.0f / 127.5f - 1.0f, 128.0f / 127.5f - 1.0f, 254.0f / 127.5f - 1.0f));
		// The share of the floor's pixels that show what a ray traced by hand finds, with the map's lean along X times `lean`.
		const auto countMatches = [&](float lean)
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
			const ReadbackImage shown = ReadColor(renderer.GetHDRTexture());
			ReadbackImage depth;
			REQUIRE(Renderer::ReadTexture(renderer.GetDepthTexture(), depth));
			uint32_t compared = 0;
			uint32_t matches = 0;
			for (uint32_t y = 0; y < c_Size; y++)
			{
				for (uint32_t x = 0; x < c_Size; x++)
				{
					const glm::vec3 position = GetWorldPosition(camera, { x, y }, glm::uvec2(c_Size), ReadFloatTexel(depth, { x, y }));
					if (std::abs(position.y) > 0.001f || glm::max(std::abs(position.x), std::abs(position.z)) > 3.0f)
						continue; // Not the floor, or where its edge blends
					const glm::vec3 up(0.0f, 1.0f, 0.0f);
					const glm::vec3 normal = glm::normalize(up + (glm::vec3(mapped.x * lean, mapped.z, 0.0f) - up));
					const glm::vec3 direction = glm::reflect(glm::normalize(position - camera.Position), normal);
					const glm::vec3 met = position + direction * (4.0f - position.y) / direction.y;
					const glm::vec4 image = camera.Projection * camera.View * glm::vec4(met.x, -met.y, met.z, 1.0f);
					if (glm::max(std::abs(image.x), std::abs(image.y)) > 0.98f * image.w)
						continue; // Beyond the picture
					const float at = met.x / c_StripeWidth;
					const float phase = at + 0.5f - 2.0f * std::floor((at + 0.5f) * 0.5f); // 0 to 1 on a stripe, 1 to 2 between
					if (std::abs(phase - std::round(phase)) < 0.03f)
						continue; // A pixel across an edge
					compared++;
					matches += (ReadHalfTexel(shown, x, y).x > 0.5f) == (phase < 1.0f) ? 1 : 0;
				}
			}
			REQUIRE(compared > 2000);
			return static_cast<float>(matches) / static_cast<float>(compared);
		};
		const float asMapped = countMatches(1.0f);
		const float mirrored = countMatches(-1.0f);
		MESSAGE("pixels as the normals say: ", asMapped, ", leaning the other way: ", mirrored);
		// The plane mesh's tangent runs along +X or -X; one of the two is what its map says.
		const float sign = asMapped > mirrored ? 1.0f : -1.0f;
		CHECK(std::max(asMapped, mirrored) > 0.99f);
		CHECK(std::min(asMapped, mirrored) < 0.9f);
		CHECK(countMatches(0.0f) < 0.95f);
		PlanarReflectionComponent& plane = mirror.GetComponent<PlanarReflectionComponent>();
		plane.Distortion = 0.0f;
		CHECK(countMatches(0.0f) > 0.99f);
		plane.Distortion = 0.5f;
		CHECK(countMatches(sign * 0.5f) > 0.99f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
