#include <doctest/doctest.h>

#include "Renderer/SceneRendererTestUtils.h"
#include "VFX/ParticleFixtures.h"
#include "VFX/ParticleRenderFixtures.h"
#include "Strata/Core/FrameProfiler.h"
#include "Strata/Renderer/BufferReadback.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/VFX/ParticleMath.h"
#include "Strata/VFX/ParticleRenderer.h"
#include "Strata/VFX/ParticleSort.h"
#include "Strata/VFX/ParticleValues.h"
#include "Strata/VFX/ParticleWorld.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <numeric>
#include <random>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;
using namespace Strata::Tests::VFX;

namespace
{

	constexpr uint32_t c_Size = 64;
	const AssetHandle c_Effect = c_FixtureEffect;

	glm::vec4 GetHDRPixel(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		const size_t offset = (static_cast<size_t>(y) * image.Width + x) * 4 * sizeof(uint16_t);
		uint16_t halves[4] = {};
		std::memcpy(halves, image.Pixels.data() + offset, sizeof(halves));
		return glm::vec4(glm::unpackHalf1x16(halves[0]), glm::unpackHalf1x16(halves[1]), glm::unpackHalf1x16(halves[2]), glm::unpackHalf1x16(halves[3]));
	}

	// Renders until nothing the frame draws is pending (textures upload over frames), then reads the HDR target divided by the
	// frame's pre-exposure: luminance in nits.
	struct HDRFrame
	{
		ReadbackImage Image;
		float PreExposure = 1.0f;
		SceneRendererStats Stats;

		glm::vec3 At(uint32_t x, uint32_t y) const { return glm::vec3(GetHDRPixel(Image, x, y)) / PreExposure; }
		glm::vec3 At(const glm::uvec2& pixel) const { return At(pixel.x, pixel.y); }
	};

	HDRFrame RenderSettledHDR(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options = {})
	{
		HDRFrame frame;
		for (int attempt = 0; attempt < 30; attempt++)
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			frame.Stats = renderer.GetStats();
			if (frame.Stats.PendingAssets == 0 && attempt >= 1)
				break;
		}
		CHECK(frame.Stats.PendingAssets == 0);
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), frame.Image));
		frame.PreExposure = frame.Stats.PreExposure;
		return frame;
	}

	// The particle stats of the renderer's latest frame, once its GPU counts came back (they arrive frames late): renders until
	// the drawn count is the expected one, by the clock.
	SceneEffectStats RenderUntilCounted(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, uint32_t expectedDrawn)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		SceneEffectStats stats;
		do
		{
			REQUIRE(renderer.Render(scene, camera));
			Renderer::GetDevice()->waitForIdle();
			stats = renderer.GetStats().Effects;
		} while (stats.DrawnParticles != expectedDrawn && std::chrono::steady_clock::now() < deadline);
		CHECK(stats.DrawnParticles == expectedDrawn);
		return stats;
	}

	// The light an albedo of 1 shows from a point light (or a rect light's luminance times its area) of `intensity` at
	// `distance`, head-on: Lambert's 1/pi times PBR.slang's DistanceAttenuation over the range.
	float ExpectPointLight(float intensity, float distance, float range)
	{
		const float distanceSquared = distance * distance;
		const float ratio = distanceSquared / (range * range);
		const float window = std::clamp(1.0f - ratio * ratio, 0.0f, 1.0f);
		return intensity / glm::pi<float>() * window * window / std::max(distanceSquared, 1e-4f);
	}

	const VisibleTextureUse* FindVisibleTexture(const SceneRenderer& renderer, AssetHandle texture)
	{
		for (const VisibleTextureUse& use : renderer.GetVisibleTextures())
		{
			if (use.Texture == texture)
				return &use;
		}
		return nullptr;
	}

	std::vector<uint32_t> ReadBuffer(nvrhi::IBuffer* buffer, uint32_t count)
	{
		nvrhi::IDevice* device = Renderer::GetDevice();
		BufferReadback readback(device, uint64_t(count) * sizeof(uint32_t), "Tests.SortReadback");
		REQUIRE(readback.IsValid());
		nvrhi::CommandListHandle commandList = device->createCommandList();
		commandList->open();
		readback.Record(commandList, buffer, 0, uint64_t(count) * sizeof(uint32_t));
		commandList->close();
		device->executeCommandList(commandList);
		readback.Submit();
		readback.Wait();
		std::vector<uint32_t> values(count);
		REQUIRE(readback.Read(values.data(), values.size() * sizeof(uint32_t)));
		return values;
	}

}

TEST_SUITE("GPU.VFX.Render")
{
	TEST_CASE("The particle sort orders keys stably, its count read on the GPU")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		nvrhi::IDevice* device = gpu.GetNvrhiDevice();
		ParticleSort sort(device, "Tests.ParticleSort");
		REQUIRE(sort.IsValid());
		std::mt19937 random(1234);
		// None, one key, a group's worth, past FidelityFX's 800 groups (more blocks per group), and a count below the buffers' size.
		for (const uint32_t count : { 0u, 1u, 777u, 70'000u, 600'000u })
		{
			CAPTURE(count);
			const uint32_t capacity = count + 513;
			std::vector<uint32_t> keys(capacity);
			for (uint32_t& key : keys)
				key = random() % 1000 == 0 ? 0xFFFFFFFFu : (random() & 0x00FFF0F0u); // Many equal keys
			std::vector<uint32_t> payloads(capacity);
			std::iota(payloads.begin(), payloads.end(), 0u);
			auto makeBuffer = [&](const std::vector<uint32_t>& data, const char* name)
			{
				nvrhi::BufferHandle buffer = device->createBuffer(nvrhi::BufferDesc().setByteSize(data.size() * sizeof(uint32_t)).setStructStride(sizeof(uint32_t))
					.setCanHaveUAVs(true).setInitialState(nvrhi::ResourceStates::UnorderedAccess).setKeepInitialState(true).setDebugName(name));
				REQUIRE(buffer);
				return buffer;
			};
			nvrhi::BufferHandle keyBuffer = makeBuffer(keys, "Tests.Keys");
			nvrhi::BufferHandle payloadBuffer = makeBuffer(payloads, "Tests.Payloads");
			const std::vector<uint32_t> counts = { 0u, count, 0u, 0u };
			nvrhi::BufferHandle countBuffer = makeBuffer(counts, "Tests.Count");
			nvrhi::CommandListHandle commandList = device->createCommandList();
			commandList->open();
			commandList->writeBuffer(keyBuffer, keys.data(), keys.size() * sizeof(uint32_t));
			commandList->writeBuffer(payloadBuffer, payloads.data(), payloads.size() * sizeof(uint32_t));
			commandList->writeBuffer(countBuffer, counts.data(), counts.size() * sizeof(uint32_t));
			REQUIRE(sort.Record(commandList, keyBuffer, payloadBuffer, capacity, countBuffer, 1));
			commandList->close();
			device->executeCommandList(commandList);
			device->waitForIdle();

			std::vector<uint32_t> expected(count);
			std::iota(expected.begin(), expected.end(), 0u);
			std::stable_sort(expected.begin(), expected.end(), [&](uint32_t a, uint32_t b) { return keys[a] < keys[b]; });
			const std::vector<uint32_t> sortedKeys = ReadBuffer(keyBuffer, capacity);
			const std::vector<uint32_t> sortedPayloads = ReadBuffer(payloadBuffer, capacity);
			bool equal = true;
			for (uint32_t index = 0; index < count && equal; index++)
				equal = sortedPayloads[index] == expected[index] && sortedKeys[index] == keys[expected[index]];
			CHECK(equal);
			// What lies past the count is left alone.
			bool untouched = true;
			for (uint32_t index = count; index < capacity && untouched; index++)
				untouched = sortedKeys[index] == keys[index] && sortedPayloads[index] == index;
			CHECK(untouched);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The modules over life color, fade and size a particle when it is drawn")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		// The particle keeps what it spawned with (white, 1 m); the modules multiply it when it is read: a blackbody's color
		// from a gradient row (a flat curve in kelvin, so that the drawn age does not matter), half its alpha and half its size.
		const nlohmann::json modules = nlohmann::json::array({
			{ { "Type", "ColorOverLife" }, { "Color", { { "Temperature", { { "Curve", { { 0, 1500 }, { 1, 1500 } } } } } } }, { "Alpha", 0.5 } },
			{ { "Type", "SizeOverLife" }, { "Size", 0.5 } } });
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", 100.0 } }, modules));
		particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f));
		ScopedSimulation simulation(particles.Simulation);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f)));

		// Alpha blended over black: half of 100 nits of the blackbody's color.
		const glm::vec3 expected = 50.0f * BlackbodyColor(1500.0f);
		const glm::vec3 center = frame.At(c_Size / 2, c_Size / 2);
		CHECK(center.r == doctest::Approx(expected.r).epsilon(0.01));
		CHECK(center.g == doctest::Approx(expected.g).epsilon(0.01));
		CHECK(center.b == doctest::Approx(expected.b).epsilon(0.01));
		// The quad spans [-0.25, 0.25]: pixels a 1 m quad would cover stay black.
		const float halfPixels = 0.25f / (5.0f * std::tan(glm::radians(30.0f))) * static_cast<float>(c_Size) * 0.5f; // About 2.8
		for (const float side : { -1.0f, 1.0f })
		{
			const uint32_t outside = static_cast<uint32_t>(static_cast<float>(c_Size) * 0.5f + side * (halfPixels + 1.0f));
			CHECK(frame.At(outside, c_Size / 2).r == 0.0f);
			CHECK(frame.At(c_Size / 2, outside).r == 0.0f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Emission far above the frame's exposure rolls off toward its headroom; below it, off, or in HDR images it is as given")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		// With manual exposure the tone mapping multiplies nits by 2^Exposure, and middle gray is 0.18 exposed. A particle t stops
		// above it, past the headroom h, shows h + 2 (1 - exp(-(t - h) / 2)) stops above it (Particle.vert's RollOffEmission).
		const auto rolled = [](float nits, float exposure, float headroom)
		{
			const float multiplier = std::exp2(exposure);
			const float stops = std::log2(nits * multiplier / 0.18f);
			if (stops <= headroom)
				return nits;
			return 0.18f * std::exp2(headroom + 2.0f * (1.0f - std::exp(-(stops - headroom) / 2.0f))) / multiplier;
		};
		struct Case
		{
			float Emission;
			float Exposure;
			float Headroom;
			bool RollOff;
			bool HDROutput;
		};
		const Case cases[] = {
			{ 100.0f, 0.0f, 3.0f, true, false },  // 9.1 stops above middle gray: shows 4.9 (5.4 nits)
			{ 100.0f, -2.0f, 3.0f, true, false }, // The exposure moves it: 7.1 stops, shows 4.7
			{ 100.0f, 0.0f, 6.0f, true, false },  // More headroom keeps more
			{ 1.0f, 0.0f, 3.0f, true, false },    // 2.5 stops: below the headroom, unchanged
			{ 100.0f, 0.0f, 3.0f, false, false }, // Off
			{ 100.0f, 0.0f, 3.0f, true, true },   // An HDR image is not tone mapped: nothing to roll off against
		};
		for (const Case& test : cases)
		{
			CAPTURE(test.Emission);
			CAPTURE(test.Exposure);
			CAPTURE(test.Headroom);
			CAPTURE(test.RollOff);
			CAPTURE(test.HDROutput);
			ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", test.Emission }, { "RollOffEmission", test.RollOff },
				{ "EmissionHeadroom", test.Headroom } }), glm::vec3(0.0f), false);
			AddNeutralPostProcess(particles.SceneData).Exposure = test.Exposure;
			particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			SceneRenderOptions options;
			options.HDROutput = test.HDROutput;
			const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f)), options);
			const float expected = test.RollOff && !test.HDROutput ? rolled(test.Emission, test.Exposure, test.Headroom) : test.Emission;
			const glm::vec3 center = frame.At(c_Size / 2, c_Size / 2);
			CHECK(center.r == doctest::Approx(expected).epsilon(0.01));
			CHECK(center.g == doctest::Approx(expected).epsilon(0.01));
			CHECK(center.b == doctest::Approx(expected).epsilon(0.01));
		}
		CHECK(rolled(100.0f, 0.0f, 3.0f) < 6.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Automatic exposure meters the frame before its effects draw: a glowing particle over half the view never moves it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::QuadMesh));
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		// A 1,000-nit particle (without the roll-off: it adds all of it) 1.6 m wide, half of the view, in front of a wall of 0.5
		// nits that fills it. Metered with the particle, the window of 10% to 90% of the pixels would average about 4 in log2
		// nits instead of the wall's -1.
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", 1000.0 }, { "RollOffEmission", false } }),
			glm::vec3(0.0f), false);
		AddNeutralPostProcess(particles.SceneData).AutoExposure = true;
		Entity wall = AddMesh(particles.SceneData, BuiltinAssets::QuadMesh, assets.AddMaterial(Emitting(0.5f)), glm::vec3(0.0f, 0.0f, -1.0f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);
		wall.MarkModified<TransformComponent>();
		ScopedSimulation simulation(particles.Simulation);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 2.0f), glm::vec3(0.0f));
		// Each frame's exposure is what it meters (JumpExposureAdaptation); the metering comes back frames later.
		const auto meter = [&]()
		{
			std::optional<float> metered;
			for (int frame = 0; frame < 12; frame++)
			{
				renderer.JumpExposureAdaptation();
				REQUIRE(renderer.Render(particles.SceneData, camera));
				Renderer::GetDevice()->waitForIdle();
				metered = renderer.GetStats().ExposureLog2Luminance;
			}
			REQUIRE(metered.has_value());
			return *metered;
		};

		const float alone = meter();
		CHECK(alone == doctest::Approx(-1.0f).epsilon(0.02));
		particles.Add(glm::vec3(0.0f), 1.6f, glm::vec4(1.0f));
		const float withParticle = meter();
		const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, camera);
		CHECK(frame.At(c_Size / 2, c_Size / 2).r > 900.0f); // Drawn, over half the view
		CHECK(frame.At(2, 2).r == doctest::Approx(0.5f).epsilon(0.02));
		CHECK(withParticle == doctest::Approx(alone).epsilon(0.01));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The modules over life read each particle's age and random streams when it is drawn, as the CPU twin does")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		// Values that change with the age (a gradient, curves) and with the particle's own random numbers (a range, a curve
		// range), with separate axes: a drawn age, stream or axis other than the CPU twin's moves a particle's color or size.
		const nlohmann::json modules = nlohmann::json::array({
			{ { "Type", "ColorOverLife" }, { "Color", { { "Gradient", { { "Colors", { { 0, 1.0, 0.2, 0.1 }, { 1, 0.1, 0.4, 1.0 } } } } } } },
				{ "Alpha", { { "Range", { 0.3, 0.9 } } } } },
			{ { "Type", "SizeOverLife" }, { "Size", { { "CurveRange", { { { 0, 0.3 }, { 1, 0.6 } }, { { 0, 0.5 }, { 1, 1.0 } } } } } }, { "SeparateAxes", true },
				{ "SizeY", { { "Curve", { { 0, 0.9 }, { 1, 0.4 } } } } } } });
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", 100.0 } }, modules));
		struct Probe
		{
			float X;
			float Age;
			float Lifetime;
		};
		const Probe probes[] = { { -1.5f, 0.1f, 1.0f }, { -0.5f, 0.5f, 2.0f }, { 0.5f, 0.9f, 1.0f }, { 1.5f, 1.2f, 1.5f } };
		std::vector<uint32_t> slots;
		for (const Probe& probe : probes)
			slots.push_back(particles.Add(glm::vec3(probe.X, 0.0f, 0.0f), 0.8f, glm::vec4(1.0f), glm::vec3(0.0f), probe.Age, probe.Lifetime));
		ScopedSimulation simulation(particles.Simulation);
		constexpr uint32_t size = 256;
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(size, size);
		const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f)));
		CHECK(frame.Stats.Effects.DrawnInstances == 1);

		// The CPU twin's values (ParticleMath), from the same tables the renderer uploads.
		const ParticleWorld& world = *particles.World;
		const ParticleGPU::GPUEmitter& emitter = world.GetEmitters()[particles.Emitter];
		ParticleMath::EmitterView view;
		view.Emitter = &emitter;
		view.Params = &world.GetParams()[emitter.Params];
		view.Curves = world.GetCurveRows().data() + size_t(emitter.CurveBase) * ParticleGPU::c_CurveSamples;
		view.Gradients = world.GetGradientRows().data() + size_t(emitter.GradientBase) * ParticleGPU::c_CurveSamples;
		view.Index = particles.Emitter;
		const ParticleGPU::GPUInstance record {};
		const std::vector<glm::vec4> parameters(ParticleGPU::c_MaxParameters, glm::vec4(0.0f));
		ParticleMath::InstanceView instance;
		instance.Instance = &record;
		instance.Parameters = parameters.data();

		const float pixelsPerMeter = static_cast<float>(size) * 0.5f / (5.0f * std::tan(glm::radians(30.0f)));
		const auto covered = [&](uint32_t x, uint32_t y, int dx, int dy)
		{
			// Pixels lit from the particle's center outward along one axis (the center's included).
			int count = 0;
			for (int px = static_cast<int>(x), py = static_cast<int>(y); px >= 0 && py >= 0 && px < static_cast<int>(size) && py < static_cast<int>(size)
				&& frame.At(static_cast<uint32_t>(px), static_cast<uint32_t>(py)).r > 0.0f; px += dx, py += dy)
				count++;
			return count;
		};
		std::vector<float> alphas;
		for (size_t index = 0; index < std::size(probes); index++)
		{
			CAPTURE(index);
			const ParticleGPU::GPUParticle& particle = particles.Simulation.Particles[slots[index]];
			const glm::vec4 color = ParticleMath::GetParticleColor(particle, view, instance);
			const glm::vec2 drawnSize = ParticleMath::GetParticleSize(particle, view, instance);
			alphas.push_back(color.a);
			const uint32_t x = static_cast<uint32_t>(static_cast<float>(size) * 0.5f + probes[index].X * pixelsPerMeter);
			const uint32_t y = size / 2;
			// Alpha blended over black: the emission times the color times its coverage.
			const glm::vec3 expected = 100.0f * glm::vec3(color) * color.a;
			const glm::vec3 center = frame.At(x, y);
			CHECK(center.r == doctest::Approx(expected.r).epsilon(0.01));
			CHECK(center.g == doctest::Approx(expected.g).epsilon(0.01));
			CHECK(center.b == doctest::Approx(expected.b).epsilon(0.01));
			// Its width and height in pixels, within a pixel of the twin's (each half within one pixel).
			const float width = static_cast<float>(covered(x, y, 1, 0) + covered(x, y, -1, 0) - 1);
			const float height = static_cast<float>(covered(x, y, 0, 1) + covered(x, y, 0, -1) - 1);
			CHECK(std::abs(width - drawnSize.x * pixelsPerMeter) <= 2.0f);
			CHECK(std::abs(height - drawnSize.y * pixelsPerMeter) <= 2.0f);
		}
		// The ranges drew different numbers for different particles (one stream for all would draw them alike).
		CHECK(*std::max_element(alphas.begin(), alphas.end()) - *std::min_element(alphas.begin(), alphas.end()) > 0.05f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("An unlit particle covers the pixels its quad projects to with its emission")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", 100.0 } }));
		particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f, 0.5f, 0.25f, 1.0f));
		ScopedSimulation simulation(particles.Simulation);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, camera);

		// The quad spans [-0.5, 0.5] around the origin, facing the camera.
		const glm::vec3 center = frame.At(c_Size / 2, c_Size / 2);
		CHECK(center.r == doctest::Approx(100.0f).epsilon(0.002));
		CHECK(center.g == doctest::Approx(50.0f).epsilon(0.002));
		CHECK(center.b == doctest::Approx(25.0f).epsilon(0.002));
		const float halfPixels = 0.5f / (5.0f * std::tan(glm::radians(30.0f))) * static_cast<float>(c_Size) * 0.5f; // About 5.5
		for (const float side : { -1.0f, 1.0f })
		{
			const uint32_t inside = static_cast<uint32_t>(static_cast<float>(c_Size) * 0.5f + side * (halfPixels - 1.0f));
			const uint32_t outside = static_cast<uint32_t>(static_cast<float>(c_Size) * 0.5f + side * (halfPixels + 1.0f));
			CHECK(frame.At(inside, c_Size / 2).r == doctest::Approx(100.0f).epsilon(0.002));
			CHECK(frame.At(outside, c_Size / 2).r == 0.0f);
			CHECK(frame.At(c_Size / 2, inside).r == doctest::Approx(100.0f).epsilon(0.002));
			CHECK(frame.At(c_Size / 2, outside).r == 0.0f);
		}
		CHECK(frame.Stats.Effects.Instances == 1);
		CHECK(frame.Stats.Effects.DrawnInstances == 1);
		const SceneEffectStats counted = RenderUntilCounted(renderer, particles.SceneData, camera, 1);
		CHECK(counted.DrawnParticles == 1);
		CHECK(counted.AliveParticles == 1);
		CHECK(counted.CulledParticles == 0);

		// Mip streaming sees the texture once, at the size the instance's bounds cover (here the whole view): a unit of its
		// coordinates spans those pixels at a tiling of 1.
		const VisibleTextureUse* use = FindVisibleTexture(renderer, white);
		REQUIRE(use);
		CHECK(use->Size == 2);
		CHECK(use->MipCount == 1);
		CHECK(use->PixelSize == static_cast<float>(c_Size));
		CHECK(use->UVScale == 1.0f);
		CHECK(use->UVPixels == use->PixelSize);
		CHECK(std::count_if(renderer.GetVisibleTextures().begin(), renderer.GetVisibleTextures().end(),
			[&](const VisibleTextureUse& entry) { return entry.Texture == white; }) == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame's clip plane cuts particles as it cuts surfaces, and DrawEffects leaves them out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", 100.0 } }));
		particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f));
		ScopedSimulation simulation(particles.Simulation);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		// Four pixels to each side of the middle, within the quad's 5.5.
		const uint32_t left = c_Size / 2 - 4;
		const uint32_t right = c_Size / 2 + 4;
		SceneRenderOptions options;
		if (gpu.GetDevice().GetInfo().SupportsClipDistance)
		{
			options.ClipPlane = SceneClipPlane { .Point = glm::dvec3(0.0), .Normal = glm::vec3(1.0f, 0.0f, 0.0f) };
			// The first frame with a plane has the clipped pipeline compiled, before there is anything to draw with it.
			Scene empty;
			AddNeutralPostProcess(empty);
			RenderSettledHDR(renderer, empty, camera, options);
			const uint32_t pipelines = Renderer::GetPipelines().GetCreatedCounts().GraphicsPipelines;
			const HDRFrame cut = RenderSettledHDR(renderer, particles.SceneData, camera, options);
			CHECK(Renderer::GetPipelines().GetCreatedCounts().GraphicsPipelines == pipelines);
			CHECK(cut.At(left, c_Size / 2).r == 0.0f);
			CHECK(cut.At(right, c_Size / 2).r == doctest::Approx(100.0f).epsilon(0.002));
			options.ClipPlane.reset();
		}
		else
		{
			MESSAGE("skipped: the device has no clip distances");
		}
		const HDRFrame whole = RenderSettledHDR(renderer, particles.SceneData, camera, options);
		CHECK(whole.At(left, c_Size / 2).r == doctest::Approx(100.0f).epsilon(0.002));
		CHECK(whole.At(right, c_Size / 2).r == doctest::Approx(100.0f).epsilon(0.002));
		options.DrawEffects = false;
		const HDRFrame without = RenderSettledHDR(renderer, particles.SceneData, camera, options);
		CHECK(without.At(right, c_Size / 2).r == 0.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Additive and alpha-blended particles composite premultiplied in depth order")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		const glm::vec3 red(1.0f, 0.0f, 0.0f);
		const glm::vec3 green(0.0f, 1.0f, 0.0f);
		// One emitter goes from alpha blending to additive by its Blend; two effects, one of each, are sorted together.
		for (const bool additiveInFront : { true, false })
		{
			CAPTURE(additiveInFront);
			Scene scene;
			AddNeutralPostProcess(scene);
			ParticleWorld& world = ParticleWorld::Ensure(scene);
			const Ref<ParticleSystemAsset> alpha = CreateEffect(MakeEffect({ { "Texture", FormatHandle(white) }, { "Blend", 0.0 } }));
			const Ref<ParticleSystemAsset> additive = CreateEffect(MakeEffect({ { "Texture", FormatHandle(white) }, { "Blend", 1.0 } }));
			const AssetHandle c_Additive = UUID(0x7E57EFFEC7000002ull);
			alpha->Handle = c_Effect;
			additive->Handle = c_Additive;
			ParticleInstanceSettings settings;
			settings.Effect = c_Effect;
			REQUIRE(world.Create(settings, ParticlePose {}, true) != 0);
			settings.Effect = c_Additive;
			REQUIRE(world.Create(settings, ParticlePose {}, true) != 0);
			world.Step(1, c_FixtureStep, [&](AssetHandle handle) -> Ref<const ParticleSystemAsset> { return handle == c_Effect ? alpha : additive; });
			const std::vector<uint32_t> emitters = FindActiveEmitters(world);
			REQUIRE(emitters.size() == 2);
			FixtureSimulation simulation;
			simulation.Particles.resize(world.GetPoolSize());
			auto add = [&](uint32_t emitter, float z, const glm::vec4& color)
			{
				const ParticleGPU::GPUEmitter& gpuEmitter = world.GetEmitters()[emitter];
				ParticleGPU::GPUParticle& particle = simulation.Particles[gpuEmitter.FirstSlot];
				particle.Position = glm::vec3(0.0f, 0.0f, z);
				particle.PreviousPosition = particle.Position;
				particle.Lifetime = 1.0f;
				particle.Size = glm::packHalf2x16(glm::vec2(2.0f));
				particle.ColorRG = glm::packHalf2x16(glm::vec2(color.r, color.g));
				particle.ColorBA = glm::packHalf2x16(glm::vec2(color.b, color.a));
				particle.Emitter = emitter;
			};
			const bool alphaFirst = world.GetParams()[world.GetEmitters()[emitters[0]].Params].Renderer.Blend == 0.0f;
			const uint32_t alphaEmitter = alphaFirst ? emitters[0] : emitters[1];
			const uint32_t additiveEmitter = alphaFirst ? emitters[1] : emitters[0];
			add(alphaEmitter, additiveInFront ? -1.0f : 1.0f, glm::vec4(red, 0.5f));
			add(additiveEmitter, additiveInFront ? 1.0f : -1.0f, glm::vec4(green, 1.0f));
			ScopedSimulation scoped(simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			const HDRFrame frame = RenderSettledHDR(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f)));
			const glm::vec3 pixel = frame.At(c_Size / 2, c_Size / 2);
			// Far first: the additive adds its full light over the alpha one; the alpha one over the additive keeps half of it.
			const glm::vec3 expected = additiveInFront ? 100.0f * (0.5f * red + green) : 100.0f * (0.5f * red + 0.5f * green);
			CHECK(pixel.r == doctest::Approx(expected.r).epsilon(0.003));
			CHECK(pixel.g == doctest::Approx(expected.g).epsilon(0.003));
			CHECK(pixel.b == doctest::Approx(0.0f));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Soft particles fade in front of surfaces and the camera fade near the camera")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::QuadMesh));
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		const AssetHandle black = assets.AddMaterial(UnlitColor({ 0.0f, 0.0f, 0.0f, 1.0f }));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		auto render = [&](const nlohmann::json& fields, float z, bool wall)
		{
			ParticleScene particles(MakeEffect(fields));
			if (wall)
				AddMesh(particles.SceneData, BuiltinAssets::QuadMesh, black, glm::vec3(0.0f), "Wall").GetComponent<TransformComponent>().Scale = glm::vec3(20.0f);
			particles.Add(glm::vec3(0.0f, 0.0f, z), 1.0f, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			return RenderSettledHDR(renderer, particles.SceneData, camera).At(c_Size / 2, c_Size / 2).r;
		};
		const nlohmann::json texture = { { "Texture", FormatHandle(white) } };
		const float whole = render(texture, 0.2f, true);
		CHECK(whole == doctest::Approx(100.0f).epsilon(0.002));
		// 0.2 m in front of the wall with a soft distance of 0.4 m: half its coverage.
		nlohmann::json soft = texture;
		soft["SoftDistance"] = 0.4;
		CHECK(render(soft, 0.2f, true) == doctest::Approx(50.0f).epsilon(0.02));
		CHECK(render(soft, 0.2f, false) == doctest::Approx(100.0f).epsilon(0.002)); // Nothing behind: no fade
		// Invisible at 4 m from the camera, whole from 6 m: at 5 m half.
		nlohmann::json fade = texture;
		fade["CameraFade"] = { 4.0, 6.0 };
		CHECK(render(fade, 0.0f, false) == doctest::Approx(50.0f).epsilon(0.005));
		fade["CameraFade"] = { 5.5, 8.0 };
		CHECK(render(fade, 0.0f, false) == 0.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Stretched particles are as long as their speed times the stretch seconds")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Mode", "Stretched" }, { "StretchSeconds", 0.1 } }));
		// 20 m/s along x for 0.1 s: 2 m long, 0.2 m wide.
		particles.Add(glm::vec3(0.0f), 0.2f, glm::vec4(1.0f), glm::vec3(20.0f, 0.0f, 0.0f));
		ScopedSimulation simulation(particles.Simulation);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, camera);
		uint32_t across = 0;
		uint32_t down = 0;
		for (uint32_t index = 0; index < c_Size; index++)
		{
			across += frame.At(index, c_Size / 2).r > 50.0f ? 1u : 0u;
			down += frame.At(c_Size / 2, index).r > 50.0f ? 1u : 0u;
		}
		// 11.09 pixels a meter: 2 m centered on the image's middle covers the centers of 22 columns, 0.2 m those of 2 rows.
		CHECK(across == 22);
		CHECK(down == 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Flipbooks show the frame of the particle's age and blend to the next")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		// A 2 x 2 grid of frames: red, green, blue, white (counted across rows from the top left).
		const glm::u8vec4 colors[4] = { { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 }, { 255, 255, 255, 255 } };
		std::vector<uint8_t> pixels;
		for (uint32_t y = 0; y < 8; y++)
		{
			for (uint32_t x = 0; x < 8; x++)
			{
				const glm::u8vec4& color = colors[(y / 4) * 2 + x / 4];
				AppendPixel(pixels, color.r, color.g, color.b, color.a);
			}
		}
		const AssetHandle grid = assets.AddTexture(8, 8, pixels, TextureFormat::RGBA8);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		auto renderFrame = [&](bool blend, float age)
		{
			const nlohmann::json flipbook = nlohmann::json::array({ { { "Type", "Flipbook" }, { "Columns", 2 }, { "Rows", 2 }, { "Mode", "OverLife" },
				{ "Cycles", 1 }, { "Blend", blend } } });
			ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(grid) } }, flipbook));
			particles.Add(glm::vec3(0.0f), 2.0f, glm::vec4(1.0f), glm::vec3(0.0f), age, 1.0f);
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, camera);
			// A frame spans the quad: a unit of the texture's coordinates spans the cells times the quad's pixels.
			const VisibleTextureUse* use = FindVisibleTexture(renderer, grid);
			REQUIRE(use);
			CHECK(use->UVPixels == 2.0f * use->PixelSize);
			return frame;
		};
		auto render = [&](bool blend, float age) { return renderFrame(blend, age).At(c_Size / 2, c_Size / 2) / 100.0f; };
		// A third of its life: frame 1 (green) of four; with blending, 0.33 of the way to frame 2 (blue).
		const HDRFrame image = renderFrame(false, 0.3333f);
		const glm::vec3 frame = image.At(c_Size / 2, c_Size / 2) / 100.0f;
		CHECK(frame.r == doctest::Approx(0.0f));
		CHECK(frame.g == doctest::Approx(1.0f).epsilon(0.01));
		CHECK(frame.b == doctest::Approx(0.0f));
		// At the quad's left edge (column 21: 0.6 pixels in), the frame's edge texel alone: bilinear reads stay half a texel
		// inside the cell, where the red frame beside it would otherwise give 40%.
		const glm::vec3 edge = image.At(21, c_Size / 2) / 100.0f;
		CHECK(edge.r == doctest::Approx(0.0f));
		CHECK(edge.g == doctest::Approx(1.0f).epsilon(0.01));
		const glm::vec3 blended = render(true, 0.3333f);
		CHECK(blended.r == doctest::Approx(0.0f));
		CHECK(blended.g == doctest::Approx(1.0f - 0.3332f).epsilon(0.02));
		CHECK(blended.b == doctest::Approx(0.3332f).epsilon(0.03));
		// The last frame (white, unlike the first) holds to the end of life, blended or not: nothing wraps to red.
		for (const bool blend : { false, true })
		{
			CAPTURE(blend);
			const glm::vec3 last = render(blend, 0.999f);
			CHECK(last.r == doctest::Approx(1.0f).epsilon(0.01));
			CHECK(last.g == doctest::Approx(1.0f).epsilon(0.01));
			CHECK(last.b == doctest::Approx(1.0f).epsilon(0.01));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Particles draw alike at the origin, 20 km and 100 km out")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		std::vector<std::vector<uint8_t>> images;
		// Offsets exact in float, so that every scene stores the same particle offsets and camera offset from its effect.
		for (const float offset : { 0.0f, 20'480.0f, 100'352.0f })
		{
			CAPTURE(offset);
			const glm::vec3 origin(offset, 0.0f, -offset * 0.5f);
			ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) } }), origin);
			particles.AddRelative(glm::vec3(0.3f, 0.2f, 0.0f), 0.8f, glm::vec4(1.0f, 0.5f, 0.25f, 0.75f));
			particles.AddRelative(glm::vec3(-0.4f, -0.3f, -1.0f), 1.2f, glm::vec4(0.25f, 1.0f, 0.5f, 0.5f));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			const SceneCamera camera = LookAt(origin + glm::vec3(0.0f, 0.0f, 5.0f), origin);
			const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, camera);
			if (offset == 0.0f)
			{
				// The first image shows both particles, each alone at its center: color times coverage times 100 nits.
				const glm::vec3 near = frame.At(ProjectToPixel(camera, glm::vec3(0.3f, 0.2f, 0.0f), c_Size));
				CHECK(near.r == doctest::Approx(75.0f).epsilon(0.003));
				CHECK(near.g == doctest::Approx(37.5f).epsilon(0.003));
				CHECK(near.b == doctest::Approx(18.75f).epsilon(0.003));
				const glm::vec3 far = frame.At(ProjectToPixel(camera, glm::vec3(-0.4f, -0.3f, -1.0f), c_Size));
				CHECK(far.r == doctest::Approx(12.5f).epsilon(0.003));
				CHECK(far.g == doctest::Approx(50.0f).epsilon(0.003));
				CHECK(far.b == doctest::Approx(25.0f).epsilon(0.003));
			}
			images.push_back(frame.Image.Pixels);
		}
		CHECK(images[1] == images[0]);
		CHECK(images[2] == images[0]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Instances out of view or beyond their cull distance draw nothing")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		ParticleScene particles(MakeEffect(nlohmann::json::object()), glm::vec3(0.0f, 0.0f, -30.0f));
		particles.Add(glm::vec3(0.0f, 0.0f, -30.0f), 4.0f, glm::vec4(1.0f));
		ScopedSimulation simulation(particles.Simulation);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);

		// In view, without a texture: a soft dot, (1 - r^2)^2 of its coverage at r of its half size from its center. The quad
		// (4 m at 35 m: 6.33 pixels) is centered on the corner of four pixels, whose centers are half a pixel off in x and y.
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, -30.0f));
		HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, camera);
		CHECK(frame.Stats.Effects.DrawnInstances == 1);
		const float halfPixels = 2.0f / (35.0f * std::tan(glm::radians(30.0f))) * static_cast<float>(c_Size) * 0.5f;
		const float radiusSquared = 2.0f * (0.5f / halfPixels) * (0.5f / halfPixels);
		CHECK(frame.At(c_Size / 2, c_Size / 2).r == doctest::Approx(100.0f * (1.0f - radiusSquared) * (1.0f - radiusSquared)).epsilon(0.01));

		// Behind the camera.
		frame = RenderSettledHDR(renderer, particles.SceneData, LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, 10.0f)));
		CHECK(frame.Stats.Effects.Instances == 1);
		CHECK(frame.Stats.Effects.DrawnInstances == 0);

		// Beyond the component's cull distance: 35 m away, bounds of a radius of 4 * sqrt(3) m (6.93), drawn up to 28.07 m.
		ParticleInstanceSettings settings = *particles.World->GetInstanceSettings(particles.Instance);
		settings.CullDistance = 28.0f;
		REQUIRE(particles.World->SetSettings(particles.Instance, settings));
		frame = RenderSettledHDR(renderer, particles.SceneData, camera);
		CHECK(frame.Stats.Effects.DrawnInstances == 0);
		CHECK(frame.At(c_Size / 2, c_Size / 2).r == 0.0f);
		settings.CullDistance = 28.2f;
		REQUIRE(particles.World->SetSettings(particles.Instance, settings));
		frame = RenderSettledHDR(renderer, particles.SceneData, camera);
		CHECK(frame.Stats.Effects.DrawnInstances == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A scene without effects runs no particle work")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		const FrameStageID simulateStage = FrameProfiler::Get().FindStage("GPU.EffectsSimulate");
		const FrameStageID effectsStage = FrameProfiler::Get().FindStage("GPU.Effects");
		const FrameStageID drawStage = FrameProfiler::Get().FindStage("GPU.EffectsDraw");
		REQUIRE(simulateStage != c_InvalidFrameStage);
		REQUIRE(effectsStage != c_InvalidFrameStage);
		REQUIRE(drawStage != c_InvalidFrameStage);
		const bool timed = Renderer::GetGPUProfiler().IsEnabled();
		if (!timed)
			MESSAGE("The device writes no timestamps: the stages' absence is not checked");
		// Frames as an application runs them, so the profiler resolves their timestamps (two: the first one's slot is closed by
		// the second's frame); then which of the effects' stages they timed.
		struct TimedStages
		{
			bool Simulate = false;
			bool Effects = false;
			bool Draw = false;
		};
		const auto renderTimed = [&](SceneRenderer& renderer, Scene& scene, const SceneCamera& view)
		{
			TimedStages stages;
			for (int frame = 0; frame < 2; frame++)
			{
				REQUIRE(gpu.GetDevice().BeginFrame());
				Renderer::BeginFrame();
				REQUIRE(renderer.Render(scene, view));
				gpu.GetDevice().EndFrame();
			}
			if (!timed)
				return stages;
			renderer.ResolveGPUStats(true);
			const SceneRendererGPUStats& gpuStats = renderer.GetGPUStats();
			REQUIRE(gpuStats.HasTimes);
			for (const GPUStageTime& time : gpuStats.StageMs)
			{
				stages.Simulate = stages.Simulate || time.Stage == simulateStage;
				stages.Effects = stages.Effects || time.Stage == effectsStage;
				stages.Draw = stages.Draw || time.Stage == drawStage;
			}
			return stages;
		};

		// The registered pass in a scene without effects: no simulation call, no statistics, no GPU interval of any stage.
		FixtureSimulation fixture;
		ScopedSimulation emptySimulation(fixture);
		Scene scene;
		AddNeutralPostProcess(scene);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const TimedStages empty = renderTimed(renderer, scene, camera);
		CHECK(fixture.Calls == 0);
		CHECK(renderer.GetStats().Effects == SceneEffectStats {});
		CHECK_FALSE(empty.Simulate);
		CHECK_FALSE(empty.Effects);
		CHECK_FALSE(empty.Draw);

		// The same checks would pass on a renderer that never times them: one drawing a particle times each stage.
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", 100.0 } }));
		particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f));
		ScopedSimulation simulation(particles.Simulation);
		SceneRenderer drawing(ExactSpecification());
		drawing.SetViewportSize(c_Size, c_Size);
		const TimedStages drawn = renderTimed(drawing, particles.SceneData, camera);
		CHECK(drawing.GetStats().Effects.DrawnInstances == 1);
		CHECK(drawn.Simulate == timed);
		CHECK(drawn.Effects == timed);
		CHECK(drawn.Draw == timed);

		// Its effect out of view (behind a camera beyond its bounds, extents of 4 m): the scene's particles are still simulated
		// (in GPU.EffectsSimulate), but nothing is compacted, lit or drawn, so neither of the other stages gets an interval.
		SceneRenderer away(ExactSpecification());
		away.SetViewportSize(c_Size, c_Size);
		const TimedStages offScreen = renderTimed(away, particles.SceneData, LookAt(glm::vec3(0.0f, 0.0f, 12.0f), glm::vec3(0.0f, 0.0f, 20.0f)));
		CHECK(away.GetStats().Effects.DrawnInstances == 0);
		CHECK(offScreen.Simulate == timed);
		CHECK_FALSE(offScreen.Effects);
		CHECK_FALSE(offScreen.Draw);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Lit particles take the sky, the sun with its shadow and point lights")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		const nlohmann::json lit = { { "Texture", FormatHandle(white) }, { "Lighting", "Lit" }, { "Albedo", { 1.0, 1.0, 1.0 } }, { "Emission", 0.0 },
			{ "Curvature", 0.0 } };

		SUBCASE("White furnace: an albedo of 1 under a uniform sky of L nits shows L")
		{
			ParticleScene particles(MakeEffect(lit));
			particles.SceneData.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(3.0f);
			particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			const glm::vec3 pixel = RenderSettledHDR(renderer, particles.SceneData, camera).At(c_Size / 2, c_Size / 2);
			CHECK(pixel.r == doctest::Approx(3.0f).epsilon(0.01));
			CHECK(pixel.g == doctest::Approx(3.0f).epsilon(0.01));
		}

		SUBCASE("A point light falls off as surfaces' lights do")
		{
			// The light between the camera and the particle, on its axis: the flat particle faces it head-on.
			for (const float distance : { 1.0f, 2.0f, 3.0f })
			{
				CAPTURE(distance);
				ParticleScene particles(MakeEffect(lit));
				AddPointLight(particles.SceneData, glm::vec3(0.0f, 0.0f, distance), glm::vec3(1.0f), 100.0f, 10.0f);
				particles.Add(glm::vec3(0.0f), 0.5f, glm::vec4(1.0f));
				ScopedSimulation simulation(particles.Simulation);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_Size, c_Size);
				const float pixel = RenderSettledHDR(renderer, particles.SceneData, camera).At(c_Size / 2, c_Size / 2).r;
				// Lambert's 1/pi of the light's intensity times its falloff (PBR.slang's DistanceAttenuation over the range).
				const float distanceSquared = distance * distance;
				const float window = std::clamp(1.0f - (distanceSquared / 100.0f) * (distanceSquared / 100.0f), 0.0f, 1.0f);
				const float expected = 100.0f / glm::pi<float>() * window * window / std::max(distanceSquared, 1e-4f);
				CHECK(pixel == doctest::Approx(expected).epsilon(0.03));
			}
		}

		SUBCASE("The sun lights a particle in the open and not one in a box's shadow")
		{
			const glm::vec3 sunDirection = glm::normalize(glm::vec3(0.0f, -1.0f, -0.2f));
			auto render = [&](const glm::vec3& position)
			{
				ParticleScene particles(MakeEffect(lit));
				AddSun(particles.SceneData, sunDirection, 10.0f, true);
				Entity roof = AddMesh(particles.SceneData, BuiltinAssets::CubeMesh, assets.AddMaterial(MaterialProperties()), glm::vec3(-3.0f, 2.0f, 0.0f), "Roof");
				roof.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 0.2f, 2.0f);
				particles.Add(position, 0.3f, glm::vec4(1.0f));
				ScopedSimulation simulation(particles.Simulation);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_Size, c_Size);
				const SceneCamera view = LookAt(glm::vec3(position.x, 0.0f, 5.0f), glm::vec3(position.x, 0.0f, 0.0f));
				return RenderSettledHDR(renderer, particles.SceneData, view).At(ProjectToPixel(view, position, c_Size)).r;
			};
			const float open = render(glm::vec3(2.0f, 0.0f, 0.0f));
			const float shadowed = render(glm::vec3(-3.0f, 0.0f, 0.0f));
			CHECK(open > 1.0f);
			CHECK(shadowed < 0.05f * open);
		}

		SUBCASE("A particle larger than the roof over it takes no sun past the roof's edges")
		{
			// Smoke in a hut: a 3 m quad under a 2 m roof 1.1 m above its center. Its corners lie outside the roof's shadow, so
			// visibility sampled there would light the particle through the walls; what is seen of it lies under the roof.
			const glm::vec3 sunDirection = glm::normalize(glm::vec3(0.0f, -1.0f, -0.2f));
			auto render = [&](bool roofed)
			{
				ParticleScene particles(MakeEffect(lit));
				AddSun(particles.SceneData, sunDirection, 10.0f, true);
				if (roofed)
				{
					Entity roof = AddMesh(particles.SceneData, BuiltinAssets::CubeMesh, assets.AddMaterial(MaterialProperties()), glm::vec3(0.0f, 1.2f, 0.0f), "Roof");
					roof.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 0.2f, 2.0f);
					roof.MarkModified<TransformComponent>();
				}
				particles.Add(glm::vec3(0.0f), 3.0f, glm::vec4(1.0f));
				ScopedSimulation simulation(particles.Simulation);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_Size, c_Size);
				const SceneCamera view = LookAt(glm::vec3(0.0f, 0.0f, 6.0f), glm::vec3(0.0f));
				return RenderSettledHDR(renderer, particles.SceneData, view).At(c_Size / 2, c_Size / 2).r;
			};
			const float open = render(false);
			const float roofed = render(true);
			CHECK(open > 1.0f);
			CHECK(roofed < 0.05f * open);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Sparks smaller than a pixel keep their light without temporal anti-aliasing, and settle to it with TAA")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		const float pixelsPerMeter = static_cast<float>(c_Size) * 0.5f / (5.0f * std::tan(glm::radians(30.0f)));
		// An additive spark of 2 cm (a fifth of a pixel) at 10,000 nits: its light is its area in pixels times its luminance.
		constexpr float c_Spark = 0.02f;
		const float expected = 10'000.0f * (c_Spark * pixelsPerMeter) * (c_Spark * pixelsPerMeter);
		const nlohmann::json spark = { { "Texture", FormatHandle(white) }, { "Blend", 1.0 }, { "Emission", 10'000.0 } };
		auto totalLight = [](const HDRFrame& frame)
		{
			double sum = 0.0;
			for (uint32_t y = 0; y < c_Size; y++)
			{
				for (uint32_t x = 0; x < c_Size; x++)
					sum += frame.At(x, y).r;
			}
			return static_cast<float>(sum);
		};

		// Without TAA, at sixteen places across a pixel: it is never lost, and on average it keeps its light.
		double average = 0.0;
		for (uint32_t place = 0; place < 16; place++)
		{
			CAPTURE(place);
			const glm::vec2 offset = glm::vec2(static_cast<float>(place % 4), static_cast<float>(place / 4)) * (0.25f / pixelsPerMeter);
			ParticleScene particles(MakeEffect(spark));
			particles.Add(glm::vec3(offset, 0.0f), c_Spark, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			const float light = totalLight(RenderSettledHDR(renderer, particles.SceneData, camera));
			CHECK(light > 0.0f);
			average += light / 16.0;
		}
		CHECK(average == doctest::Approx(expected).epsilon(0.05));

		// With TAA (the templates' Sharp), a still spark and a still puff of thin smoke settle where they are without it.
		const nlohmann::json smoke = { { "Texture", FormatHandle(white) }, { "Emission", 100.0 } };
		auto render = [&](const nlohmann::json& fields, float size, float alpha, bool temporal)
		{
			ParticleScene particles(MakeEffect(fields), glm::vec3(0.0f), false);
			if (temporal)
				AddTemporalPostProcess(particles.SceneData, TemporalAntiAliasingPreset::Sharp);
			else
				AddNeutralPostProcess(particles.SceneData);
			particles.Add(glm::vec3(0.0f), size, glm::vec4(1.0f, 1.0f, 1.0f, alpha));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			for (int frame = 0; frame < 32; frame++)
				REQUIRE(renderer.Render(particles.SceneData, camera));
			HDRFrame result;
			REQUIRE(Renderer::ReadTexture(renderer.GetResolvedHDRTexture(), result.Image));
			result.PreExposure = renderer.GetStats().PreExposure;
			CHECK(renderer.GetStats().TemporalAntiAliasing == temporal);
			return result;
		};
		// Particles are drawn without the jitter, so a still spark covers the same pixels in every frame.
		const float sparkWithout = totalLight(render(spark, c_Spark, 1.0f, false));
		const float sparkWith = totalLight(render(spark, c_Spark, 1.0f, true));
		CHECK(sparkWith == doctest::Approx(sparkWithout).epsilon(0.02));
		const float smokeWithout = render(smoke, 1.0f, 0.2f, false).At(c_Size / 2, c_Size / 2).r;
		const float smokeWith = render(smoke, 1.0f, 0.2f, true).At(c_Size / 2, c_Size / 2).r;
		CHECK(smokeWithout == doctest::Approx(20.0f).epsilon(0.002));
		CHECK(smokeWith == doctest::Approx(smokeWithout).epsilon(0.03));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A moving spark keeps its light under TAA and leaves no trail")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		const float pixelsPerMeter = static_cast<float>(c_Size) * 0.5f / (5.0f * std::tan(glm::radians(30.0f)));
		// A 2 cm spark of 10,000 nits crossing the view at 1.7 pixels a frame, as the reactive mask must show it: from the frame
		// alone where it is, and nothing of it where it was.
		const nlohmann::json spark = { { "Texture", FormatHandle(white) }, { "Blend", 1.0 }, { "Emission", 10'000.0 } };
		struct Result
		{
			HDRFrame Frame;
			glm::uvec2 Pixel { 0 };
		};
		auto render = [&](bool temporal)
		{
			ParticleScene particles(MakeEffect(spark), glm::vec3(0.0f), false);
			if (temporal)
				AddTemporalPostProcess(particles.SceneData, TemporalAntiAliasingPreset::Sharp);
			else
				AddNeutralPostProcess(particles.SceneData);
			const uint32_t slot = particles.Add(glm::vec3(0.0f), 0.02f, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			constexpr int c_Frames = 24;
			glm::vec3 position(0.0f);
			for (int frame = 0; frame < c_Frames; frame++)
			{
				position = glm::vec3((static_cast<float>(frame) - c_Frames * 0.5f) * 1.7f / pixelsPerMeter, 0.0f, 0.0f);
				particles.Simulation.Particles[slot].Position = position;
				particles.Simulation.Particles[slot].PreviousPosition = position;
				REQUIRE(renderer.Render(particles.SceneData, camera));
			}
			CHECK(renderer.GetStats().TemporalAntiAliasing == temporal);
			Result result;
			REQUIRE(Renderer::ReadTexture(renderer.GetResolvedHDRTexture(), result.Frame.Image));
			result.Frame.PreExposure = renderer.GetStats().PreExposure;
			result.Pixel = ProjectToPixel(camera, position, c_Size);
			return result;
		};
		const Result without = render(false);
		const Result with = render(true);
		REQUIRE(without.Pixel == with.Pixel);
		const glm::uvec2 at = with.Pixel;
		double lightWithout = 0.0;
		double lightWith = 0.0;
		float trail = 0.0f;
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
			{
				lightWithout += without.Frame.At(x, y).r;
				lightWith += with.Frame.At(x, y).r;
				// Two pixels and more behind it: where it was.
				if (y + 2 >= at.y && y <= at.y + 2 && x + 2 < at.x)
					trail = std::max(trail, with.Frame.At(x, y).r);
			}
		}
		CHECK(lightWithout > 0.0);
		CHECK(lightWith >= 0.8 * lightWithout);
		CHECK(lightWith <= 1.2 * lightWithout);
		CHECK(trail <= 0.05f * static_cast<float>(lightWithout));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Local-space particles are drawn in their effect's frame at its drawn pose")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) } }, nlohmann::json::array(), "Local"));
		particles.AddRelative(glm::vec3(1.0f, 0.0f, 0.0f), 0.5f, glm::vec4(1.0f));
		// Moved after it was made: up 1 m, turned a quarter about Z, scaled twice. Its particle at 1 m along its X is then
		// 2 m along the world's Y from its position.
		ParticlePose pose;
		pose.Position = glm::vec3(0.0f, 1.0f, 0.0f);
		pose.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		pose.Scale = glm::vec3(2.0f);
		REQUIRE(particles.World->SetPose(particles.Instance, pose));
		particles.World->Step(2, c_FixtureStep, ResolveOnly(c_FixtureEffect, particles.Asset));
		ScopedSimulation simulation(particles.Simulation);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 8.0f), glm::vec3(0.0f, 1.5f, 0.0f));
		const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, camera);
		CHECK(frame.At(ProjectToPixel(camera, glm::vec3(0.0f, 3.0f, 0.0f), c_Size)).r == doctest::Approx(100.0f).epsilon(0.002));
		CHECK(frame.At(ProjectToPixel(camera, glm::vec3(1.0f, 0.0f, 0.0f), c_Size)).r == 0.0f); // Where it was made
		CHECK(frame.At(ProjectToPixel(camera, glm::vec3(1.0f, 1.0f, 0.0f), c_Size)).r == 0.0f); // Moved, not turned
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A world-space trail stays drawn after its effect moved out of view")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) } }));
		// 60 m away in six steps: its bounds there are far out of the view, its particle still in the middle of it.
		for (uint64_t step = 2; step <= 7; step++)
		{
			ParticlePose pose;
			pose.Position = glm::vec3(10.0f * static_cast<float>(step - 1), 0.0f, 0.0f);
			REQUIRE(particles.World->SetPose(particles.Instance, pose));
			particles.World->Step(step, c_FixtureStep, ResolveOnly(c_FixtureEffect, particles.Asset));
		}
		// Added after the moves: world-space particles are kept relative to the instance's origin, which follows the effect
		// (the simulation shifts them by GPUInstance::OriginShift every step), so the particle left at the world's origin is
		// 60 m behind the latest origin.
		particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f));
		ScopedSimulation simulation(particles.Simulation);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f)));
		CHECK(frame.Stats.Effects.DrawnInstances == 1);
		CHECK(frame.At(c_Size / 2, c_Size / 2).r == doctest::Approx(100.0f).epsilon(0.002));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Particles out of view are culled one by one, and only the lit image and its luminance draw them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) } }));
		particles.Add(glm::vec3(0.0f), 0.5f, glm::vec4(1.0f));
		particles.Add(glm::vec3(-3.9f, 0.0f, 0.0f), 0.5f, glm::vec4(1.0f)); // In the bounds, out of the view (2.9 m half wide)
		ScopedSimulation simulation(particles.Simulation);
		SceneRenderer renderer(ExactSpecification());
		renderer.SetViewportSize(c_Size, c_Size);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		const SceneEffectStats counted = RenderUntilCounted(renderer, particles.SceneData, camera, 1);
		CHECK(counted.AliveParticles == 2);
		CHECK(counted.CulledParticles == 1);

		for (const SceneLightingView view : { SceneLightingView::Albedo, SceneLightingView::Lighting, SceneLightingView::Luminance })
		{
			CAPTURE(static_cast<int>(view));
			SceneRenderOptions options;
			options.LightingView = view;
			REQUIRE(renderer.Render(particles.SceneData, camera, nullptr, options));
			CHECK(renderer.GetStats().Effects.Instances == 1);
			CHECK(renderer.GetStats().Effects.DrawnInstances == (view == SceneLightingView::Luminance ? 1u : 0u));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Fog hides a particle only over the way outside the scene's rooms, as it hides surfaces")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		// 5 m from the camera in fog that lets half through on the way; the light it scatters is its color, 1 nit.
		const float density = std::log(2.0f) / 5.0f;
		const auto render = [&](float roomDepth)
		{
			ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", 100.0 } }));
			particles.Add(glm::vec3(0.0f), 2.0f, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			HeightFogComponent& fog = particles.SceneData.CreateEntity("Fog").AddComponent<HeightFogComponent>();
			fog.Density = density;
			fog.HeightFalloff = HeightFogComponent::c_MinHeightFalloff;
			fog.ColorFromSky = false;
			fog.SunScattering = 0.0f;
			fog.Color = glm::vec3(1.0f);
			if (roomDepth > 0.0f)
			{
				// Around the particle, reaching `roomDepth` from it toward the camera.
				Entity room = particles.SceneData.CreateEntity("Room");
				ReflectionProbeComponent& probe = room.AddComponent<ReflectionProbeComponent>();
				probe.Extents = glm::vec3(20.0f, 20.0f, roomDepth);
				probe.Room = true;
			}
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			return RenderSettledHDR(renderer, particles.SceneData, LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f))).At(c_Size / 2, c_Size / 2).r;
		};
		CHECK(render(0.0f) == doctest::Approx(50.5f).epsilon(0.01));
		const float share = std::exp(-density * 2.0f); // The 2 m before the room
		CHECK(render(3.0f) == doctest::Approx(100.0f * share + (1.0f - share)).epsilon(0.01));
		CHECK(render(6.0f) == doctest::Approx(100.0f).epsilon(0.01)); // The camera stands in the room too

		// The atmosphere's haze stops at a room as the fog does: a black particle shows the light scattered before it.
		const auto renderHaze = [&](bool haze, bool room)
		{
			ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(white) }, { "Emission", 0.0 } }));
			particles.Add(glm::vec3(0.0f), 2.0f, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			Scene& scene = particles.SceneData;
			Entity sun = scene.CreateEntity("Sun");
			sun.AddComponent<DirectionalLightComponent>().Intensity = 3000.0f;
			SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
			sky.Source = SkyLightSource::Atmosphere;
			sky.AerialPerspective = haze;
			sky.AerialPerspectiveScale = SkyLightComponent::c_MaxAerialPerspectiveScale;
			if (room)
			{
				ReflectionProbeComponent& probe = scene.CreateEntity("Room").AddComponent<ReflectionProbeComponent>();
				probe.Extents = glm::vec3(20.0f);
				probe.Room = true;
			}
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			return RenderSettledHDR(renderer, scene, LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f))).At(c_Size / 2, c_Size / 2).b;
		};
		const float clear = renderHaze(false, false);
		CHECK(renderHaze(true, false) > clear + 1.0e-3f);
		CHECK(renderHaze(true, true) == doctest::Approx(clear).epsilon(0.001));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Missing textures draw soft dots")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		{
			// A handle nothing knows: the emitter is drawn as the soft dot (its center pixel half a pixel from the quad's
			// center, 5.5 pixels across), never counted pending.
			ParticleScene particles(MakeEffect({ { "Texture", FormatHandle(UUID(0x7E57AB5E17000001ull)) } }));
			particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			const HDRFrame frame = RenderSettledHDR(renderer, particles.SceneData, camera);
			CHECK(frame.Stats.Effects.PendingAssets == 0);
			CHECK(frame.Stats.Effects.DrawnInstances == 1);
			const float halfPixels = 0.5f / (5.0f * std::tan(glm::radians(30.0f))) * static_cast<float>(c_Size) * 0.5f;
			const float radiusSquared = 2.0f * (0.5f / halfPixels) * (0.5f / halfPixels);
			CHECK(frame.At(c_Size / 2, c_Size / 2).r == doctest::Approx(100.0f * (1.0f - radiusSquared) * (1.0f - radiusSquared)).epsilon(0.01));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Without a texture, Shape Puff breaks a large particle's dot into an uneven cloud and leaves a small one the dot")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		const auto render = [&](const char* shape, float size)
		{
			ParticleScene particles(MakeEffect({ { "Shape", shape } }));
			particles.Add(glm::vec3(0.0f), size, glm::vec4(1.0f));
			ScopedSimulation simulation(particles.Simulation);
			SceneRenderer renderer(ExactSpecification());
			renderer.SetViewportSize(c_Size, c_Size);
			return RenderSettledHDR(renderer, particles.SceneData, camera);
		};
		// About 33 pixels across: past c_PuffFullPixels, the whole puff.
		const HDRFrame dot = render("Dot", 3.0f);
		const HDRFrame puff = render("Puff", 3.0f);
		// The dot's pixels at one distance from its center are alike; the puff's differ (its noise), and it covers no pixel
		// the dot leaves dark (the noise only erodes the dot's falloff).
		const float pixelsPerMeter = static_cast<float>(c_Size) * 0.5f / (5.0f * std::tan(glm::radians(30.0f)));
		float dotLowest = 1e9f, dotHighest = 0.0f, puffLowest = 1e9f, puffHighest = 0.0f;
		for (int angle = 0; angle < 16; angle++)
		{
			const float radians = glm::two_pi<float>() * static_cast<float>(angle) / 16.0f;
			// 0.9 m out: 0.6 of the particle's radius, where the dot's coverage is about 0.4.
			const glm::vec2 at = glm::vec2(c_Size * 0.5f) + 0.9f * pixelsPerMeter * glm::vec2(std::cos(radians), std::sin(radians));
			const uint32_t x = static_cast<uint32_t>(at.x);
			const uint32_t y = static_cast<uint32_t>(at.y);
			dotLowest = std::min(dotLowest, dot.At(x, y).r);
			dotHighest = std::max(dotHighest, dot.At(x, y).r);
			puffLowest = std::min(puffLowest, puff.At(x, y).r);
			puffHighest = std::max(puffHighest, puff.At(x, y).r);
		}
		CAPTURE(dotLowest);
		CAPTURE(dotHighest);
		CAPTURE(puffLowest);
		CAPTURE(puffHighest);
		CHECK(dotLowest > 0.0f);
		CHECK(puffHighest - puffLowest > 3.0f * (dotHighest - dotLowest) + 2.0f);
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
			{
				if (dot.At(x, y).r == 0.0f)
					CHECK(puff.At(x, y).r == 0.0f);
			}
		}
		// About 3 pixels across: below c_PuffMinPixels a puff is the dot, bit for bit (noise would only shimmer there).
		CHECK(render("Puff", 0.3f).Image.Pixels == render("Dot", 0.3f).Image.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Lit particles take rect lights by their area toward their face, and the sun's forward lobe")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle white = assets.AddSolidTexture({ 255, 255, 255, 255 }, TextureFormat::RGBA8);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		const nlohmann::json lit = { { "Texture", FormatHandle(white) }, { "Lighting", "Lit" }, { "Albedo", { 1.0, 1.0, 1.0 } }, { "Emission", 0.0 },
			{ "Curvature", 0.0 } };

		SUBCASE("A rect light counts as a point of its luminance times its area, on the side its face lights")
		{
			// 1 x 0.5 m of 200 nits 3 m in front of the particle: 100 of intensity toward it when it faces it, none turned away
			// unless two-sided.
			struct LightCase
			{
				bool Facing;
				bool TwoSided;
				float Expected;
			};
			const float facing = ExpectPointLight(100.0f, 3.0f, 10.0f);
			// What the particle shows without the light (the scene's default ambient), which the light adds to.
			float baseline = 0.0f;
			{
				ParticleScene particles(MakeEffect(lit));
				particles.Add(glm::vec3(0.0f), 0.5f, glm::vec4(1.0f));
				ScopedSimulation simulation(particles.Simulation);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_Size, c_Size);
				baseline = RenderSettledHDR(renderer, particles.SceneData, camera).At(c_Size / 2, c_Size / 2).r;
			}
			for (const LightCase& lightCase : { LightCase { true, false, facing }, LightCase { false, false, 0.0f }, LightCase { false, true, facing } })
			{
				CAPTURE(lightCase.Facing);
				CAPTURE(lightCase.TwoSided);
				ParticleScene particles(MakeEffect(lit));
				Entity entity = particles.SceneData.CreateEntity("Rect Light");
				TransformComponent& transform = entity.GetComponent<TransformComponent>();
				transform.Translation = glm::vec3(0.0f, 0.0f, 3.0f);
				// Rect lights shine along their -Z; turned half about Y they shine away from the particle.
				if (!lightCase.Facing)
					transform.Rotation = glm::angleAxis(glm::pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
				RectLightComponent& light = entity.AddComponent<RectLightComponent>();
				light.Width = 1.0f;
				light.Height = 0.5f;
				light.Intensity = 200.0f;
				light.Range = 10.0f;
				light.TwoSided = lightCase.TwoSided;
				particles.Add(glm::vec3(0.0f), 0.5f, glm::vec4(1.0f));
				ScopedSimulation simulation(particles.Simulation);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_Size, c_Size);
				const float added = RenderSettledHDR(renderer, particles.SceneData, camera).At(c_Size / 2, c_Size / 2).r - baseline;
				if (lightCase.Expected == 0.0f)
					CHECK(std::abs(added) < 1e-4f);
				else
					CHECK(added == doctest::Approx(lightCase.Expected).epsilon(0.01));
			}
		}

		SUBCASE("Backlit by the sun, a particle glows through the forward lobe")
		{
			// A flat particle facing the camera: with the sun behind it (the camera looks toward the sun) only the lobe's peak
			// reaches the camera; with the sun behind the camera, the wrapped diffuse and the lobe's back (Include/
			// ParticleLighting.slang's constants).
			constexpr float c_Sun = 10.0f;
			constexpr float c_Asymmetry = 0.6f;
			constexpr float c_Forward = 0.3f;
			auto phase = [](float cosTheta)
			{
				const float denominator = 1.0f + c_Asymmetry * c_Asymmetry - 2.0f * c_Asymmetry * cosTheta;
				return (1.0f - c_Asymmetry * c_Asymmetry) / (4.0f * glm::pi<float>() * denominator * std::sqrt(denominator));
			};
			auto render = [&](const glm::vec3& sunTravels)
			{
				ParticleScene particles(MakeEffect(lit));
				AddSun(particles.SceneData, sunTravels, c_Sun, false);
				particles.Add(glm::vec3(0.0f), 0.5f, glm::vec4(1.0f));
				ScopedSimulation simulation(particles.Simulation);
				SceneRenderer renderer(ExactSpecification());
				renderer.SetViewportSize(c_Size, c_Size);
				return RenderSettledHDR(renderer, particles.SceneData, camera).At(c_Size / 2, c_Size / 2).r;
			};
			const float backlit = render(glm::vec3(0.0f, 0.0f, 1.0f));
			const float frontLit = render(glm::vec3(0.0f, 0.0f, -1.0f));
			CHECK(backlit == doctest::Approx(c_Sun * c_Forward * phase(1.0f)).epsilon(0.03));
			CHECK(frontLit == doctest::Approx(c_Sun * ((1.0f - c_Forward) / glm::pi<float>() + c_Forward * phase(-1.0f))).epsilon(0.03));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The renderer's effects density reaches the scene's effects")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		ParticleScene particles(MakeEffect(nlohmann::json::object()));
		particles.Add(glm::vec3(0.0f), 1.0f, glm::vec4(1.0f));
		ScopedSimulation simulation(particles.Simulation);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f));
		for (const auto& [preset, density] : { std::pair { RendererQualityPreset::Low, 0.5f }, std::pair { RendererQualityPreset::High, 1.0f } })
		{
			CAPTURE(static_cast<int>(preset));
			SceneRendererSpecification specification = ExactSpecification();
			specification.Quality = RendererQuality::GetPreset(preset);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(particles.SceneData, camera));
			CHECK(particles.World->GetDensity() == density);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
