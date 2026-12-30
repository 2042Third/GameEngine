#include "Renderer/AmbientOcclusionTestUtils.h"
#include "Renderer/FlickerMetrics.h"
#include "Renderer/GIScenes.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/AmbientOcclusionFit.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "TestHelpers.h"

#include <glm/gtc/packing.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr std::array<GPUDrivenMode, 2> c_Paths = { GPUDrivenMode::Off, GPUDrivenMode::Auto };
	constexpr std::array<AmbientOcclusionLevel, 4> c_Levels = { AmbientOcclusionLevel::Low, AmbientOcclusionLevel::Medium,
		AmbientOcclusionLevel::High, AmbientOcclusionLevel::Ultra };

	SceneRendererSpecification Specification(GPUDrivenMode path, AmbientOcclusionLevel level)
	{
		SceneRendererSpecification specification;
		specification.TextureStreaming = false;
		specification.TemporalAntiAliasing = false;
		specification.GPUDriven = path;
		specification.Quality.AmbientOcclusionQuality = level;
		return specification;
	}

	// The renderer's ambient occlusion texture as floats.
	std::vector<float> ReadOcclusion(SceneRenderer& renderer)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetAmbientOcclusionTexture(), image));
		// Whole pictures of up to 4 million texels: converted here, without ReadOcclusionTexel's checks of every texel.
		const size_t count = static_cast<size_t>(image.Width) * image.Height;
		std::vector<float> values(count);
		if (image.Format == nvrhi::Format::R32_FLOAT)
		{
			REQUIRE(image.Pixels.size() == count * sizeof(float));
			std::memcpy(values.data(), image.Pixels.data(), image.Pixels.size());
			return values;
		}
		REQUIRE(image.Format == nvrhi::Format::R16_FLOAT);
		REQUIRE(image.Pixels.size() == count * sizeof(uint16_t));
		std::vector<uint16_t> halves(count);
		std::memcpy(halves.data(), image.Pixels.data(), image.Pixels.size());
		std::transform(halves.begin(), halves.end(), values.begin(), [](uint16_t half) { return glm::unpackHalf1x16(half); });
		return values;
	}

	// A level of the depth the far samples read from Medium on (SceneRenderer::GetAmbientOcclusionDepthTexture).
	ReadbackImage ReadDepthLevel(SceneRenderer& renderer, uint32_t level)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetAmbientOcclusionDepthTexture(), image, level));
		return image;
	}

	// Effects/AODepthMips.comp's FilterDepths: the average of the depths that lie near the farthest, fading over the effect's
	// radius there.
	float FilterDepths(const std::array<float, 4>& depths, const SceneCamera& camera, float viewportHeight, float radiusMeters)
	{
		const float farthest = *std::min_element(depths.begin(), depths.end());
		if (farthest <= 0.0f)
			return 0.0f;
		const glm::mat4 toView = glm::inverse(camera.Projection);
		const auto linear = [&](float depth)
		{
			const glm::vec4 view = toView * glm::vec4(0.0f, 0.0f, depth, 1.0f);
			return -view.z / view.w;
		};
		const float distance = linear(farthest);
		const float pixelsPerUnit = camera.Projection[1][1] * 0.5f * viewportHeight / (camera.Orthographic ? 1.0f : distance);
		const float minimum = std::max(RenderData::c_AOMinRadiusFraction * viewportHeight, RenderData::c_AOMinRadiusPixels);
		const float maximum = std::max(RenderData::c_AOMaxRadiusFraction * viewportHeight, minimum);
		const float radius = std::clamp(radiusMeters * pixelsPerUnit, minimum, maximum) / pixelsPerUnit;
		float sum = 0.0f;
		float weights = 0.0f;
		for (const float depth : depths)
		{
			const float weight = std::clamp((0.75f * radius - (distance - linear(depth))) / (0.75f * 0.615f * radius), 0.0f, 1.0f);
			sum += weight * depth;
			weights += weight;
		}
		return sum / weights;
	}

	struct OcclusionDifference
	{
		double Mean = 0.0; // Signed: positive where `a` is lighter
		double RMS = 0.0;
		double P999 = 0.0; // 99.9% of the pixels differ by at most this
	};

	OcclusionDifference CompareOcclusion(const std::vector<float>& a, const std::vector<float>& b)
	{
		REQUIRE(a.size() == b.size());
		REQUIRE_FALSE(a.empty());
		OcclusionDifference difference;
		std::vector<float> errors(a.size());
		for (size_t index = 0; index < a.size(); index++)
		{
			const double value = static_cast<double>(a[index]) - b[index];
			difference.Mean += value;
			difference.RMS += value * value;
			errors[index] = static_cast<float>(std::abs(value));
		}
		difference.Mean /= static_cast<double>(a.size());
		difference.RMS = std::sqrt(difference.RMS / static_cast<double>(a.size()));
		const auto at = errors.begin() + static_cast<std::ptrdiff_t>(static_cast<double>(errors.size() - 1) * 0.999);
		std::nth_element(errors.begin(), at, errors.end());
		difference.P999 = *at;
		return difference;
	}

	// The occlusion's own flicker over a strafe (FlickerSequence on the occlusion texture), without anti-aliasing and at 2160 rows,
	// with the depth's levels against the full depth: at most a tenth more a pixel and `blocks` times as much in the worst
	// blocks, plus what no eye sees (0.01% of the mean per pixel, 0.05% of a block).
	FlickerResult MeasureOcclusionFlicker(Scene& scene, AmbientOcclusionLevel level, bool levels, const std::function<SceneCamera(uint32_t, float)>& cameraOf)
	{
		constexpr uint32_t c_Width = 1280;
		constexpr uint32_t c_Height = 2160;
		constexpr uint32_t c_Frames = 7;
		SceneRendererSpecification specification = Specification(GPUDrivenMode::Off, level);
		specification.AmbientOcclusionDepthLevels = levels;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width, c_Height);
		SceneRenderOptions options;
		options.HDROutput = true;
		options.PreExposure = 1.0f;
		FlickerSequence sequence;
		for (uint32_t frame = 0; frame < c_Frames; frame++)
		{
			const SceneCamera camera = cameraOf(frame, static_cast<float>(c_Width) / c_Height);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
			FlickerFrame measured = ReadFlickerFrame(renderer, camera);
			measured.Value = ReadOcclusion(renderer);
			sequence.Add(std::move(measured));
		}
		return sequence.GetResult();
	}

	void CheckCalmInMotion(const std::string& name, Scene& scene, AmbientOcclusionLevel level, const std::function<SceneCamera(uint32_t, float)>& cameraOf, double blocks)
	{
		const std::string levelName = RendererQuality::AmbientOcclusionLevelToString(level);
		CAPTURE(name);
		CAPTURE(levelName);
		const FlickerResult full = MeasureOcclusionFlicker(scene, level, false, cameraOf);
		const FlickerResult levels = MeasureOcclusionFlicker(scene, level, true, cameraOf);
		MESSAGE(fmt::format("{} at {}: the full depth {:.4f}% a pixel, {:.3f}% in the worst blocks; the levels {:.4f}%, {:.3f}%", name, levelName, full.Mean * 100.0,
			full.BlocksP99 * 100.0, levels.Mean * 100.0, levels.BlocksP99 * 100.0));
		REQUIRE(full.MeasuredShare > 0.5);
		REQUIRE(full.Mean > 0.0);
		CHECK(levels.Mean <= full.Mean * 1.1 + 0.0001);
		CHECK(levels.BlocksP99 <= full.BlocksP99 * blocks + 0.0005);
	}

	float ReadHDRRed(SceneRenderer& renderer, const glm::uvec2& pixel)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		return ReadHalfTexel(image, pixel.x, pixel.y).r;
	}

	// A wall facing +Z with its front at z = 0, 10 m wide and 5 m tall, and a camera 8 m in front of it: far enough that the
	// radius's cap of 12% of the view's height (1.1 m there) keeps the 1 m default whole.
	struct WallScene
	{
		Scene SceneData;
		SceneCamera Camera;

		WallScene()
		{
			PostProcessComponent& postProcess = AddNeutralPostProcess(SceneData);
			postProcess.AmbientOcclusion = true;
			Entity wall = AddMesh(SceneData, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f, 2.5f, -0.5f), "Wall");
			wall.GetComponent<TransformComponent>().Scale = glm::vec3(10.0f, 5.0f, 1.0f);
			SceneData.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.5f);
			Camera = LookAt(glm::vec3(0.0f, 1.5f, 8.0f), glm::vec3(0.0f, 1.5f, 0.0f));
		}
	};

}

TEST_SUITE("GPU.SceneRenderer.AmbientOcclusion")
{
	TEST_CASE("Ambient occlusion has no pattern without TAA at any quality")
	{
		// The 4x4 pattern of slice rotations, resolved within the frame. The camera faces the box's front squarely, so each row
		// of pixels on the floor in front of it lies at one distance from the box, where the occlusion is the same all along:
		// between 0.1 and 0.5 m in front of the box and within 0.3 m of its middle, the occlusion differs from its row's
		// straight-line fit (which takes the slight fall toward the box's ends) by at most 1% RMS, and from the mean of its two
		// neighbors in the row (what a pattern of pixels leaves) by at most 0.02% RMS: Strata 0.6.0's interleaved noise under
		// its blur left 0.11% at Medium (0.55% at Low's 1 x 4, 0.04% at High), the resolved pattern under 0.01%. With FXAA and
		// without anti-aliasing; and two frames of a still view are the same (nothing turns with the frame).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		CreaseScene crease;
		crease.Camera = LookAt(glm::vec3(0.0f, 1.2f, 2.2f), glm::vec3(0.0f, 0.0f, 0.5f));
		constexpr uint32_t c_Size = 512;
		const glm::uvec2 nearPixel = ProjectToPixel(crease.Camera, glm::vec3(0.0f, 0.0f, 0.6f), c_Size);
		const glm::uvec2 farPixel = ProjectToPixel(crease.Camera, glm::vec3(0.0f, 0.0f, 1.0f), c_Size);
		REQUIRE(farPixel.y > nearPixel.y + 10);
		for (const bool fxaa : { true, false })
		{
			crease.PostProcess->AntiAliasing = fxaa;
			crease.PostProcess->AntiAliasingMethod = AntiAliasingMode::FXAA;
			for (GPUDrivenMode path : c_Paths)
			{
				for (AmbientOcclusionLevel level : c_Levels)
				{
					CAPTURE(fxaa);
					CAPTURE(static_cast<int>(path));
					CAPTURE(static_cast<int>(level));
					SceneRenderer renderer(Specification(path, level));
					renderer.SetViewportSize(c_Size, c_Size);
					REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
					const std::vector<float> first = ReadOcclusion(renderer);
					REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
					const std::vector<float> second = ReadOcclusion(renderer);
					CHECK(first == second);

					double sum = 0.0;
					double patternSum = 0.0;
					uint32_t count = 0;
					for (uint32_t y = nearPixel.y + 2; y + 2 < farPixel.y; y++)
					{
						// The row's extent: the floor within 0.3 m of the box's middle at this row's distance.
						const float rowZ = 0.6f + 0.4f * static_cast<float>(y - nearPixel.y) / static_cast<float>(farPixel.y - nearPixel.y);
						const glm::uvec2 left = ProjectToPixel(crease.Camera, glm::vec3(-0.3f, 0.0f, rowZ), c_Size);
						const glm::uvec2 right = ProjectToPixel(crease.Camera, glm::vec3(0.3f, 0.0f, rowZ), c_Size);
						// Least squares line a + b x through the row, and the residue from it.
						double n = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
						for (uint32_t x = left.x; x <= right.x; x++)
						{
							const double value = first[static_cast<size_t>(y) * c_Size + x];
							n += 1.0;
							sx += x;
							sy += value;
							sxx += static_cast<double>(x) * x;
							sxy += x * value;
						}
						const double slope = (n * sxy - sx * sy) / (n * sxx - sx * sx);
						const double offset = (sy - slope * sx) / n;
						for (uint32_t x = left.x; x <= right.x; x++)
						{
							const double residue = first[static_cast<size_t>(y) * c_Size + x] - (offset + slope * x);
							sum += residue * residue;
							count++;
							const size_t at = static_cast<size_t>(y) * c_Size + x;
							const double curve = first[at] - 0.5 * (first[at - 1] + first[at + 1]);
							patternSum += curve * curve;
						}
					}
					REQUIRE(count > 1000u);
					const double rms = std::sqrt(sum / count);
					CAPTURE(rms);
					const double pattern = std::sqrt(patternSum / count);
					CAPTURE(pattern);
					CHECK(rms <= 0.01);
					CHECK(pattern <= 2e-4);
					// The floor there is occluded at all (the band is not empty).
					CHECK(first[static_cast<size_t>(nearPixel.y + 2) * c_Size + c_Size / 2] < 0.95f);
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The quality row sets the samples")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		CreaseScene crease;
		constexpr std::array<uint32_t, 4> c_Samples = { 8, 24, 48, 96 };
		for (size_t index = 0; index < c_Levels.size(); index++)
		{
			CAPTURE(index);
			SceneRenderer renderer(Specification(GPUDrivenMode::Off, c_Levels[index]));
			renderer.SetViewportSize(64, 64);
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			CHECK(renderer.GetStats().AmbientOcclusionSamples == c_Samples[index]);
			// A quality change takes effect in the next frame and starts nothing again.
			RendererQualitySettings quality = renderer.GetQuality();
			quality.AmbientOcclusionQuality = c_Levels[(index + 1) % c_Levels.size()];
			CHECK_FALSE(renderer.SetQuality(quality));
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			CHECK(renderer.GetStats().AmbientOcclusionSamples == c_Samples[(index + 1) % c_Levels.size()]);
		}
		// SceneRendererSpecification's default keeps Strata 0.6.0's 2 x 6; without ambient occlusion nothing is sampled.
		SceneRenderer renderer;
		renderer.SetViewportSize(64, 64);
		REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
		CHECK(renderer.GetStats().AmbientOcclusionSamples == 24u);
		crease.PostProcess->AmbientOcclusion = false;
		REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
		CHECK(renderer.GetStats().AmbientOcclusionSamples == 0u);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Every quality but Low makes and reads the depth's levels")
	{
		// Low reads the full depth: the same picture with the levels allowed and not, and no memory. The others make the levels with
		// the first frame that needs them (a scene with the occlusion, in a view tall enough for samples 64 pixels away, at Medium in
		// one of 2160 rows), and a quality without them or another size releases them.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		CreaseScene crease;
		constexpr uint32_t c_Width = 603;
		for (const AmbientOcclusionLevel level : c_Levels)
		{
			CAPTURE(static_cast<int>(level));
			const bool levels = level != AmbientOcclusionLevel::Low;
			const bool medium = level == AmbientOcclusionLevel::Medium;
			const uint32_t height = medium ? 2165 : 549; // The largest radius is 260 and 66 pixels
			const uint32_t fewestRows = medium ? 2160 : 523;
			const auto roundUp = [](uint32_t size) { return (size + RenderData::c_AODepthGroupSize - 1) / RenderData::c_AODepthGroupSize * RenderData::c_AODepthGroupSize; };
			crease.Camera = LookAt(glm::vec3(0.0f, 1.2f, 2.2f), glm::vec3(0.0f, 0.0f, 0.5f), static_cast<float>(c_Width) / static_cast<float>(height));
			CHECK(RendererQuality::GetAmbientOcclusionSamples(level).DepthLevels == levels);
			SceneRendererSpecification specification = Specification(GPUDrivenMode::Off, level);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width, height);
			CHECK(renderer.GetAmbientOcclusionDepthTexture() == nullptr);
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			specification.AmbientOcclusionDepthLevels = false;
			SceneRenderer full(specification);
			full.SetViewportSize(c_Width, height);
			REQUIRE(full.Render(crease.SceneData, crease.Camera));
			CHECK(full.GetAmbientOcclusionDepthTexture() == nullptr);
			// The samples 64 or 96 pixels and more away read other depths.
			CHECK((ReadOcclusion(renderer) == ReadOcclusion(full)) == !levels);
			nvrhi::ITexture* texture = renderer.GetAmbientOcclusionDepthTexture();
			REQUIRE((texture != nullptr) == levels);
			if (!texture)
				continue;
			CHECK(texture->getDesc().width == roundUp(c_Width));
			CHECK(texture->getDesc().height == roundUp(height));
			CHECK(texture->getDesc().mipLevels == RenderData::c_AODepthLevels);
			CHECK(texture->getDesc().format == nvrhi::Format::R32_FLOAT);

			// Another quality: kept by the ones that read them, released by the others, made again when wanted.
			RendererQualitySettings quality = renderer.GetQuality();
			quality.AmbientOcclusionQuality = level == AmbientOcclusionLevel::High ? AmbientOcclusionLevel::Ultra : AmbientOcclusionLevel::High;
			CHECK_FALSE(renderer.SetQuality(quality));
			CHECK(renderer.GetAmbientOcclusionDepthTexture() == texture);
			quality.AmbientOcclusionQuality = medium ? AmbientOcclusionLevel::Low : AmbientOcclusionLevel::Medium; // The view is too small for Medium's
			CHECK_FALSE(renderer.SetQuality(quality));
			CHECK(renderer.GetAmbientOcclusionDepthTexture() == nullptr);
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			CHECK(renderer.GetAmbientOcclusionDepthTexture() == nullptr);
			quality.AmbientOcclusionQuality = level;
			CHECK_FALSE(renderer.SetQuality(quality));
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			CHECK(renderer.GetAmbientOcclusionDepthTexture() != nullptr);

			// Another size makes them again with it, but one whose samples all lie nearer, or a smaller one at Medium, does not.
			renderer.SetViewportSize(64, fewestRows);
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			REQUIRE(renderer.GetAmbientOcclusionDepthTexture() != nullptr);
			CHECK(renderer.GetAmbientOcclusionDepthTexture()->getDesc().width == 64);
			CHECK(renderer.GetAmbientOcclusionDepthTexture()->getDesc().height == roundUp(fewestRows));
			renderer.SetViewportSize(64, fewestRows - 1);
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			CHECK(renderer.GetAmbientOcclusionDepthTexture() == nullptr);
			renderer.SetViewportSize(c_Width, height);
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			CHECK(renderer.GetAmbientOcclusionDepthTexture() != nullptr);
			renderer.SetViewportSize(0, 0);
			CHECK(renderer.GetAmbientOcclusionDepthTexture() == nullptr);
		}

		// A scene without the occlusion makes none.
		crease.PostProcess->AmbientOcclusion = false;
		SceneRenderer without(Specification(GPUDrivenMode::Off, AmbientOcclusionLevel::High));
		without.SetViewportSize(c_Width, 549);
		REQUIRE(without.Render(crease.SceneData, crease.Camera));
		CHECK(without.GetAmbientOcclusionDepthTexture() == nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Without the depth's levels High reads the full depth, reported once")
	{
		// The levels refused, as on a device short of memory: three frames log one error, and their picture is the full depth's.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		CreaseScene crease;
		constexpr uint32_t c_Width = 603;
		constexpr uint32_t c_Height = 549;
		crease.Camera = LookAt(glm::vec3(0.0f, 1.2f, 2.2f), glm::vec3(0.0f, 0.0f, 0.5f), static_cast<float>(c_Width) / c_Height);
		SceneRendererSpecification specification = Specification(GPUDrivenMode::Off, AmbientOcclusionLevel::High);
		specification.AmbientOcclusionDepthLevels = false;
		SceneRenderer full(specification);
		full.SetViewportSize(c_Width, c_Height);
		REQUIRE(full.Render(crease.SceneData, crease.Camera));
		const std::vector<float> reference = ReadOcclusion(full);
		specification.AmbientOcclusionDepthLevels = true;
		specification.RefuseAmbientOcclusionDepthLevels = true;
		for (const bool hdrOutput : { false, true })
		{
			CAPTURE(hdrOutput);
			SceneRenderer refused(specification);
			refused.SetViewportSize(c_Width, c_Height);
			SceneRenderOptions options;
			options.HDROutput = hdrOutput;
			size_t reports = 0;
			{
				const LogCapture log;
				for (int frame = 0; frame < 3; frame++)
				{
					REQUIRE(refused.Render(crease.SceneData, crease.Camera, nullptr, options));
					CHECK(refused.GetAmbientOcclusionDepthTexture() == nullptr);
					CHECK(refused.GetStats().AmbientOcclusionSamples == 48u);
				}
				for (const LogEntry& entry : log.GetEntries())
					reports += entry.Message.find("failed to create the ambient occlusion's depth levels") != std::string::npos ? 1u : 0u;
			}
			CHECK(reports == 1);
			CHECK(ReadOcclusion(refused) == reference);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The depth's levels hold the filtered depth")
	{
		// Level 0 is the prepass's depth, and every texel of the others Effects/AODepthMips.comp's average of the 2x2 below it
		// (FilterDepths above), with what lies past the viewport repeating its last row and column: seen by a perspective and an
		// orthographic camera, at a size no level divides, with sky, a box's edges and slanted ground in view. The ground's
		// texels lie on the ground, so it does not occlude itself.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		CreaseScene crease;
		constexpr uint32_t c_Width = 403;
		constexpr uint32_t c_Height = 549;
		for (const bool orthographic : { false, true })
		{
			CAPTURE(orthographic);
			const glm::vec3 position(0.7f, 1.2f, 3.0f);
			const glm::vec3 target(0.0f, 0.9f, 0.0f);
			const SceneCamera camera = orthographic ? OrthographicLookAt(position, target, 4.0f) : LookAt(position, target, static_cast<float>(c_Width) / c_Height);
			SceneRenderer renderer(Specification(GPUDrivenMode::Off, AmbientOcclusionLevel::High));
			renderer.SetViewportSize(c_Width, c_Height);
			REQUIRE(renderer.Render(crease.SceneData, camera));
			ReadbackImage depth;
			REQUIRE(Renderer::ReadTexture(renderer.GetDepthTexture(), depth));
			ReadbackImage below = ReadDepthLevel(renderer, 0);
			REQUIRE(below.Width == 416);
			REQUIRE(below.Height == 560);
			uint32_t wrong = 0;
			uint32_t edges = 0; // Texels that leave a nearer surface out
			for (uint32_t y = 0; y < below.Height; y++)
			{
				for (uint32_t x = 0; x < below.Width; x++)
					wrong += ReadFloatTexel(below, { x, y }) != ReadFloatTexel(depth, { std::min(x, c_Width - 1), std::min(y, c_Height - 1) }) ? 1 : 0;
			}
			CHECK(wrong == 0);
			for (uint32_t level = 1; level < RenderData::c_AODepthLevels; level++)
			{
				CAPTURE(level);
				const ReadbackImage image = ReadDepthLevel(renderer, level);
				REQUIRE(image.Width == below.Width / 2);
				REQUIRE(image.Height == below.Height / 2);
				wrong = 0;
				uint32_t background = 0;
				for (uint32_t y = 0; y < image.Height; y++)
				{
					for (uint32_t x = 0; x < image.Width; x++)
					{
						const std::array<float, 4> depths = { ReadFloatTexel(below, { x * 2, y * 2 }), ReadFloatTexel(below, { x * 2 + 1, y * 2 }),
							ReadFloatTexel(below, { x * 2, y * 2 + 1 }), ReadFloatTexel(below, { x * 2 + 1, y * 2 + 1 }) };
						const float expected = FilterDepths(depths, camera, static_cast<float>(c_Height), 1.0f);
						const float value = ReadFloatTexel(image, { x, y });
						wrong += std::abs(value - expected) > 1e-4f * expected ? 1 : 0;
						background += expected == 0.0f ? 1 : 0;
						const float mean = (depths[0] + depths[1] + depths[2] + depths[3]) * 0.25f;
						edges += expected > 0.0f && std::abs(expected - mean) > 0.01f * mean ? 1 : 0;
					}
				}
				CHECK(wrong == 0);
				CHECK(background > 0);
				below = image;
			}
			CHECK(edges > 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Medium's levels of the depth hold the first pixel each texel covers")
	{
		// Not an average: the texel stands for that pixel, where GTAO.comp rebuilds its position. A size no level divides, whose last
		// row and column are repeated past the viewport, with sky, edges and slanted ground in view.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		CreaseScene crease;
		constexpr uint32_t c_Width = 403;
		constexpr uint32_t c_Height = 2165;
		SceneRenderer renderer(Specification(GPUDrivenMode::Off, AmbientOcclusionLevel::Medium));
		renderer.SetViewportSize(c_Width, c_Height);
		REQUIRE(renderer.Render(crease.SceneData, LookAt(glm::vec3(0.7f, 1.2f, 3.0f), glm::vec3(0.0f, 0.9f, 0.0f), static_cast<float>(c_Width) / c_Height)));
		ReadbackImage depth;
		REQUIRE(Renderer::ReadTexture(renderer.GetDepthTexture(), depth));
		for (uint32_t level = 0; level < RenderData::c_AODepthLevels; level++)
		{
			CAPTURE(level);
			const ReadbackImage image = ReadDepthLevel(renderer, level);
			REQUIRE(image.Width == 416u >> level);
			REQUIRE(image.Height == 2176u >> level);
			uint32_t wrong = 0;
			uint32_t background = 0;
			uint32_t surface = 0;
			for (uint32_t y = 0; y < image.Height; y++)
			{
				for (uint32_t x = 0; x < image.Width; x++)
				{
					const float expected = ReadFloatTexel(depth, { std::min(x << level, c_Width - 1), std::min(y << level, c_Height - 1) });
					wrong += ReadFloatTexel(image, { x, y }) != expected ? 1 : 0;
					(expected > 0.0f ? surface : background)++;
				}
			}
			CHECK(wrong == 0);
			CHECK(background > 0);
			CHECK(surface > 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The full-precision ambient occlusion reads the depth's levels too")
	{
		// Devices without the extended storage formats write R32F (Effects/GTAODepthMips.comp): the half-precision picture,
		// but for its rounding in the target the denoiser reads and in the one it writes (a step of R16F from 0.5 to 1 is 1 / 2048,
		// and a device may cut it off).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		CreaseScene crease;
		constexpr uint32_t c_Width = 603;
		constexpr uint32_t c_Height = 549;
		crease.Camera = LookAt(glm::vec3(0.0f, 1.2f, 2.2f), glm::vec3(0.0f, 0.0f, 0.5f), static_cast<float>(c_Width) / c_Height);
		SceneRendererSpecification specification = Specification(GPUDrivenMode::Off, AmbientOcclusionLevel::High);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Width, c_Height);
		REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
		specification.ExtendedStorageFormats = false;
		SceneRenderer fallback(specification);
		fallback.SetViewportSize(c_Width, c_Height);
		REQUIRE(fallback.Render(crease.SceneData, crease.Camera));
		REQUIRE(fallback.GetAmbientOcclusionDepthTexture() != nullptr);
		CHECK(fallback.GetAmbientOcclusionTexture()->getDesc().format == nvrhi::Format::R32_FLOAT);
		const std::vector<float> a = ReadOcclusion(renderer);
		const std::vector<float> b = ReadOcclusion(fallback);
		REQUIRE(a.size() == b.size());
		float largest = 0.0f;
		for (size_t index = 0; index < a.size(); index++)
			largest = std::max(largest, std::abs(a[index] - b[index]));
		CHECK(largest <= 2.0f / 2048.0f);
		CHECK(*std::min_element(b.begin(), b.end()) < 0.9f); // There is occlusion to compare
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The depth's levels keep the occlusion")
	{
		// A yard with a fence and a car, a field of grass, a room's corners and a box on open ground, at 2160 rows, where the radius
		// reaches furthest (259 pixels, to level 2): the occlusion with the levels against the same samples of the full depth.
		// High's and Ultra's own errors against 16 x 48 samples there are 0.008 to 0.027 RMS (0.04 to 0.06 in grass).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		constexpr uint32_t c_Width = 1920; // Half the width of a 4K view: the radius follows the height
		constexpr uint32_t c_Height = 2160;
		constexpr float c_Aspect = static_cast<float>(c_Width) / c_Height;
		Scene yard;
		BuildYard(yard, assets);
		Scene grass;
		YardOptions grassOptions;
		grassOptions.GrassCards = 500;
		BuildYard(grass, assets, grassOptions);
		Scene room;
		BuildRoom(room, assets);
		for (Scene* scene : { &yard, &grass, &room })
			GetPostProcess(*scene).AmbientOcclusion = true;
		CreaseScene crease;
		crease.Camera = LookAt(glm::vec3(0.0f, 1.2f, 2.2f), glm::vec3(0.0f, 0.0f, 0.5f), c_Aspect);
		SceneCamera orthographic = OrthographicLookAt(glm::vec3(2.0f, 3.0f, 4.0f), glm::vec3(0.0f, 0.3f, 0.0f), 4.0f);
		struct View
		{
			std::string Name;
			Scene* SceneData;
			SceneCamera Camera;
			double RMS;  // At most
			double P999; // At most
			double Lighter; // The mean, at most (and no more than 0.0005 darker)
		};
		const std::array<View, 6> views = { {
			{ "Yard", &yard, YardStrafe(0, 1.0f, c_Aspect), 0.0018, 0.018, 0.0005 },
			{ "Fence", &yard, LookAt(glm::vec3(-3.5f, 1.6f, -8.6f), glm::vec3(-3.0f, 0.6f, -6.0f), c_Aspect), 0.0015, 0.015, 0.0005 },
			// A blade thinner than a texel partly drops out of the far samples: grass gets a little lighter, never darker.
			{ "Grass", &grass, YardStrafe(0, 1.0f, c_Aspect), 0.0125, 0.09, 0.004 },
			{ "Room", &room, RoomStrafe(0, c_Aspect), 0.001, 0.014, 0.0005 },
			{ "Box", &crease.SceneData, crease.Camera, 0.0004, 0.006, 0.0005 },
			{ "Box, orthographic", &crease.SceneData, orthographic, 0.0004, 0.006, 0.0005 },
		} };
		for (const AmbientOcclusionLevel level : { AmbientOcclusionLevel::Medium, AmbientOcclusionLevel::High, AmbientOcclusionLevel::Ultra })
		{
			SceneRendererSpecification specification = Specification(GPUDrivenMode::Off, level);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Width, c_Height);
			specification.AmbientOcclusionDepthLevels = false;
			SceneRenderer full(specification);
			full.SetViewportSize(c_Width, c_Height);
			for (const View& view : views)
			{
				CAPTURE(static_cast<int>(level));
				CAPTURE(view.Name);
				REQUIRE(renderer.Render(*view.SceneData, view.Camera));
				REQUIRE(full.Render(*view.SceneData, view.Camera));
				const std::vector<float> levels = ReadOcclusion(renderer);
				const std::vector<float> reference = ReadOcclusion(full);
				const OcclusionDifference difference = CompareOcclusion(levels, reference);
				MESSAGE(fmt::format("{} at {}: mean {:+.5f}, RMS {:.5f}, 99.9% within {:.4f}", view.Name, RendererQuality::AmbientOcclusionLevelToString(level),
					difference.Mean, difference.RMS, difference.P999));
				CHECK(difference.RMS > 0.0); // The levels are read
				CHECK(difference.RMS <= view.RMS);
				CHECK(difference.P999 <= view.P999);
				CHECK(difference.Mean >= -0.0005);
				// One pixel's depth a texel loses no blade, as Medium reads it.
				CHECK(difference.Mean <= (level == AmbientOcclusionLevel::Medium ? 0.0005 : view.Lighter));
			}
			// Open ground stays open: at the picture's corners, farther from the box than the radius.
			REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
			const std::vector<float> levels = ReadOcclusion(renderer);
			CHECK(levels[static_cast<size_t>(c_Height - 20) * c_Width + 20] >= 0.995f);
			CHECK(levels[static_cast<size_t>(c_Height - 20) * c_Width + c_Width - 20] >= 0.995f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The yard's occlusion stays as calm in motion with the depth's levels")
	{
		// The strafe past the whole fence, the lamp post and the car: of the measured views the one whose occlusion flickers more
		// with the levels, at Ultra most (a texel of the crate behind the thin post holds the post in one frame and not in the
		// next).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene yard;
		BuildYard(yard, assets);
		GetPostProcess(yard).AmbientOcclusion = true;
		for (const AmbientOcclusionLevel level : { AmbientOcclusionLevel::Medium, AmbientOcclusionLevel::High, AmbientOcclusionLevel::Ultra })
			CheckCalmInMotion("Yard", yard, level, [](uint32_t frame, float aspect) { return YardStrafe(frame, 1.0f, aspect); }, 1.35);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Thin things' occlusion stays as calm in motion with the depth's levels")
	{
		// A strafe along the yard's fence, close, and one past poles 1 to 4 cm thick in front of a wall.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene yard;
		BuildYard(yard, assets);
		GetPostProcess(yard).AmbientOcclusion = true;
		WallScene poles;
		for (int index = 0; index < 4; index++)
		{
			const float width = 0.01f * static_cast<float>(index + 1);
			Entity pole = AddMesh(poles.SceneData, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(-0.6f + 0.4f * index, 1.5f, 0.15f + 0.1f * index), "Pole");
			pole.GetComponent<TransformComponent>().Scale = glm::vec3(width, 3.0f, width);
		}
		for (const AmbientOcclusionLevel level : { AmbientOcclusionLevel::Medium, AmbientOcclusionLevel::High, AmbientOcclusionLevel::Ultra })
		{
			CheckCalmInMotion("Fence", yard, level, [](uint32_t frame, float aspect)
			{
				const float x = 0.02f * static_cast<float>(frame);
				return LookAt(glm::vec3(-3.5f + x, 1.6f, -8.6f), glm::vec3(-3.0f + x, 0.6f, -6.0f), aspect);
			}, 1.25);
			CheckCalmInMotion("Poles", poles.SceneData, level, [](uint32_t frame, float aspect)
			{
				const float x = 0.01f * static_cast<float>(frame);
				return LookAt(glm::vec3(x, 1.5f, 3.0f), glm::vec3(x, 1.5f, 0.0f), aspect);
			}, 1.25);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The radius stays within its screen fractions")
	{
		// At 1024 rows the radius on screen lies between 3.1 and 123 pixels: a 1 m box seen from 1 m (where the 1 m radius
		// would span 900 pixels) darkens a band of the floor at most 123 pixels deep, and a 50 m box 2 km away (where it spans
		// half a pixel) still darkens the floor at its base.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		constexpr uint32_t c_Size = 1024;
		{
			CreaseScene crease;
			const SceneCamera camera = LookAt(glm::vec3(0.0f, 0.6f, 1.5f), glm::vec3(0.0f, 0.0f, 0.5f));
			SceneRenderer renderer(Specification(GPUDrivenMode::Off, AmbientOcclusionLevel::Medium));
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(crease.SceneData, camera));
			const std::vector<float> occlusion = ReadOcclusion(renderer);
			const glm::uvec2 base = ProjectToPixel(camera, glm::vec3(0.0f, 0.0f, 0.5f), c_Size);
			uint32_t band = 0;
			for (uint32_t y = base.y + 1; y < c_Size && occlusion[static_cast<size_t>(y) * c_Size + base.x] < 0.95f; y++)
				band++;
			CAPTURE(band);
			CHECK(band > 3u);
			CHECK(band <= 123u);
		}
		{
			Scene scene;
			AddNeutralPostProcess(scene).AmbientOcclusion = true;
			AddMesh(scene, BuiltinAssets::PlaneMesh, UUID::Null(), glm::vec3(0.0f, 0.0f, -2000.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(8000.0f);
			Entity box = AddMesh(scene, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f, 25.0f, -2000.0f), "Box");
			box.GetComponent<TransformComponent>().Scale = glm::vec3(50.0f);
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(0.5f);
			SceneCamera camera = LookAt(glm::vec3(0.0f, 60.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1975.0f));
			camera.Projection = Math::PerspectiveReverseZ(glm::radians(60.0f), 1.0f, 0.5f, 5000.0f);
			camera.Near = 0.5f;
			camera.Far = 5000.0f;
			SceneRenderer renderer(Specification(GPUDrivenMode::Off, AmbientOcclusionLevel::Medium));
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(scene, camera));
			const std::vector<float> occlusion = ReadOcclusion(renderer);
			const glm::uvec2 base = ProjectToPixel(camera, glm::vec3(0.0f, 0.0f, -1975.0f), c_Size);
			float darkest = 1.0f;
			for (uint32_t y = base.y + 1; y <= base.y + 3; y++)
				darkest = std::min(darkest, occlusion[static_cast<size_t>(y) * c_Size + base.x]);
			CAPTURE(base);
			CHECK(darkest < 0.95f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Thin occluders darken less than thick ones")
	{
		// A 2 cm pole 0.3 m in front of a wall is seen by few of a slice's samples, after which the horizon relaxes: the wall
		// beside its silhouette keeps most of its light. A board 1 m wide in its place (thick on screen: a slice's later samples
		// stay on it, high) keeps the wall darkened. Screen-space occlusion sees only what the view shows: a block 1 m deep
		// would occlude by its front face, 1.3 m from the wall, beyond the radius.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		constexpr uint32_t c_Size = 1024; // The pole is 2.6 pixels wide
		const auto wallBeside = [&](const glm::vec3& scale)
		{
			WallScene wall;
			Entity occluder = AddMesh(wall.SceneData, BuiltinAssets::CubeMesh, UUID::Null(), glm::vec3(0.0f, 1.5f, 0.3f + scale.z * 0.5f), "Occluder");
			occluder.GetComponent<TransformComponent>().Scale = scale;
			SceneRenderer renderer(Specification(GPUDrivenMode::Off, AmbientOcclusionLevel::Medium));
			renderer.SetViewportSize(c_Size, c_Size);
			REQUIRE(renderer.Render(wall.SceneData, wall.Camera));
			const std::vector<float> occlusion = ReadOcclusion(renderer);
			// The wall a few pixels beside the occluder's silhouette, at its middle.
			const glm::uvec2 edge = ProjectToPixel(wall.Camera, glm::vec3(scale.x * 0.5f, 1.5f, 0.3f + scale.z), c_Size);
			return occlusion[static_cast<size_t>(edge.y) * c_Size + edge.x + 4];
		};
		const float thin = wallBeside(glm::vec3(0.02f, 3.0f, 0.02f));
		const float thick = wallBeside(glm::vec3(1.0f, 3.0f, 0.02f));
		CAPTURE(thin);
		CAPTURE(thick);
		CHECK(thin >= 0.9f);
		CHECK(thick < 0.85f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Multi-bounce lifts occlusion by the fit on bright albedo")
	{
		// Under the constant ambient the crease's light with ambient occlusion over without is the occlusion the forward pass
		// applies: the fit's multi-bounce of the AO texture's value for the floor's albedo, or the value itself with
		// multi-bounce off.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		for (const float albedo : { 0.8f, 0.1f })
		{
			MaterialProperties matte;
			matte.BaseColor = glm::vec4(albedo, albedo, albedo, 1.0f);
			matte.Roughness = 1.0f;
			CreaseScene crease(assets.AddMaterial(matte));
			for (GPUDrivenMode path : c_Paths)
			{
				for (const bool multiBounce : { true, false })
				{
					CAPTURE(albedo);
					CAPTURE(static_cast<int>(path));
					CAPTURE(multiBounce);
					crease.PostProcess->AmbientOcclusionMultiBounce = multiBounce;
					SceneRenderer renderer(Specification(path, AmbientOcclusionLevel::Medium));
					renderer.SetViewportSize(128, 128);
					const glm::uvec2 pixel = ProjectToPixel(crease.Camera, crease.CreasePoint(), 128);
					crease.PostProcess->AmbientOcclusion = true;
					REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
					const float occluded = ReadHDRRed(renderer, pixel);
					ReadbackImage texture;
					REQUIRE(Renderer::ReadTexture(renderer.GetAmbientOcclusionTexture(), texture));
					const float ao = ReadOcclusionTexel(texture, pixel);
					crease.PostProcess->AmbientOcclusion = false;
					REQUIRE(renderer.Render(crease.SceneData, crease.Camera));
					const float open = ReadHDRRed(renderer, pixel);
					REQUIRE(open > 0.0f);
					CAPTURE(ao);
					CHECK(ao < 0.8f);
					const float expected = multiBounce ? AOMultiBounce(ao, glm::vec3(albedo)).x : ao;
					CHECK(occluded / open == doctest::Approx(expected).epsilon(multiBounce ? 0.02 : 0.01));
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
