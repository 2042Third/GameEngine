#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"
#include "Renderer/TAATestUtils.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Temporal anti-aliasing of what mirrors show: a reflected image moves otherwise than the surface it is on, and must stay as sharp as
// the same things seen directly.

using namespace Strata;
using namespace Strata::Tests;
using PlanarState = PlanarReflectionOrder::State;

namespace
{

	constexpr uint32_t c_Size = 256;
	constexpr uint32_t c_Finer = 4;       // The reference's samples along each side of a pixel
	constexpr uint32_t c_MovingFrames = 40;
	constexpr float c_FrameSeconds = 1.0f / 60.0f;
	const glm::quat c_FacesFront = glm::angleAxis(glm::half_pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f)); // +Z

	// Values between 0 and 1 that vary smoothly over `cell` texels and repeat.
	float GetNoise(uint32_t x, uint32_t y, uint32_t cell, uint32_t size, uint32_t seed)
	{
		const auto corner = [&](uint32_t column, uint32_t row)
		{
			const uint32_t cells = size / cell;
			uint32_t hash = (column % cells) * 73856093u ^ (row % cells) * 19349663u ^ seed * 83492791u;
			hash = (hash ^ (hash >> 13)) * 1274126177u;
			return static_cast<float>((hash ^ (hash >> 16)) & 1023u) / 1023.0f;
		};
		const auto fraction = [cell](uint32_t value)
		{
			const float t = static_cast<float>(value % cell) / static_cast<float>(cell);
			return t * t * (3.0f - 2.0f * t);
		};
		const uint32_t column = x / cell;
		const uint32_t row = y / cell;
		return glm::mix(glm::mix(corner(column, row), corner(column + 1, row), fraction(x)), glm::mix(corner(column, row + 1), corner(column + 1, row + 1), fraction(x)),
			fraction(y));
	}

	// A picture with detail at every scale, as a photograph has.
	AssetHandle AddPicture(SceneTestAssets& assets)
	{
		constexpr uint32_t c_Texels = 256;
		std::vector<uint8_t> pixels;
		for (uint32_t y = 0; y < c_Texels; y++)
		{
			for (uint32_t x = 0; x < c_Texels; x++)
			{
				glm::vec3 color(0.0f);
				float amplitude = 0.5f;
				for (uint32_t cell = 64; cell >= 4; cell /= 2, amplitude *= 0.6f)
				{
					for (int channel = 0; channel < 3; channel++)
						color[channel] += amplitude * (GetNoise(x, y, cell, c_Texels, cell + static_cast<uint32_t>(channel)) - 0.5f);
				}
				color = glm::clamp((color * 1.6f + 0.5f) * 255.0f, 0.0f, 255.0f);
				AppendPixel(pixels, static_cast<uint8_t>(color.r), static_cast<uint8_t>(color.g), static_cast<uint8_t>(color.b), 255);
			}
		}
		return assets.AddTexture(c_Texels, c_Texels, pixels, TextureFormat::RGBA8, TextureFilter::Linear);
	}

	// Ripples a few degrees steep.
	AssetHandle AddRipples(SceneTestAssets& assets)
	{
		constexpr uint32_t c_Texels = 128;
		std::vector<uint8_t> pixels;
		const auto height = [](uint32_t x, uint32_t y) { return GetNoise(x % c_Texels, y % c_Texels, 32, c_Texels, 5); };
		for (uint32_t y = 0; y < c_Texels; y++)
		{
			for (uint32_t x = 0; x < c_Texels; x++)
			{
				const glm::vec3 normal = glm::normalize(glm::vec3(1.2f * (height(x, y) - height(x + 1, y)), 1.2f * (height(x, y) - height(x, y + 1)), 1.0f));
				const glm::vec3 stored = glm::round((normal * 0.5f + 0.5f) * 255.0f);
				AppendPixel(pixels, static_cast<uint8_t>(stored.x), static_cast<uint8_t>(stored.y), static_cast<uint8_t>(stored.z), 255);
			}
		}
		return assets.AddTexture(c_Texels, c_Texels, pixels, TextureFormat::RGBA8, TextureFilter::Linear);
	}

	double GetError(const ReadbackImage& image, const ReadbackImage& reference, const std::vector<glm::uvec2>& pixels)
	{
		double sum = 0.0;
		for (const glm::uvec2& pixel : pixels)
		{
			glm::vec3 exact(0.0f);
			for (uint32_t sample = 0; sample < c_Finer * c_Finer; sample++)
				exact += glm::vec3(ReadHalfTexel(reference, pixel.x * c_Finer + sample % c_Finer, pixel.y * c_Finer + sample / c_Finer));
			const glm::vec3 difference = glm::vec3(ReadHalfTexel(image, pixel.x, pixel.y)) - exact / static_cast<float>(c_Finer * c_Finer);
			sum += glm::dot(difference, difference) / 3.0;
		}
		return std::sqrt(sum / static_cast<double>(std::max<size_t>(pixels.size(), 1)));
	}

	// A scene of pictures before a mirror, and what moves in it.
	struct Smear
	{
		std::function<SceneCamera(float)> Camera;                                  // By the seconds since the start
		std::function<void(Scene&, Entity mirror, Entity surface, float)> Move;    // The mirror or the things before it
		glm::quat Rotation = c_FacesFront;
		bool Ripples = false;
	};

	struct SmearErrors
	{
		double Mirrored = 0.0;       // Of the image TAA resolved, against a finer picture without it
		double MirroredSingle = 0.0; // Of one frame without TAA
		double Direct = 0.0;         // The same, of the same things seen from the mirrored camera
		size_t Pixels = 0;
	};

	SmearErrors MeasureSmear(const Smear& smear, float scale)
	{
		SceneTestAssets assets;
		const AssetHandle picture = AddPicture(assets);
		const auto fill = [&](Scene& scene, bool temporal)
		{
			PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
			postProcess.AntiAliasing = temporal;
			postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
			MaterialProperties properties = UnlitColor(glm::vec4(1.0f));
			properties.BaseColorMap = picture;
			properties.UVTiling = glm::vec2(4.0f);
			const AssetHandle wall = assets.AddMaterial(properties);
			properties.UVTiling = glm::vec2(0.2f);
			const AssetHandle box = assets.AddMaterial(properties);
			AddMesh(scene, BuiltinAssets::CubeMesh, wall, glm::vec3(0.0f, 0.0f, 9.5f), "Wall").GetComponent<TransformComponent>().Scale = glm::vec3(24.0f, 24.0f, 1.0f);
			for (int index = 0; index < 5; index++)
			{
				Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, box, glm::vec3(-3.0f + 1.5f * static_cast<float>(index), index % 2 == 0 ? 0.9f : 2.4f, 6.5f), "Box " + std::to_string(index));
				entity.GetComponent<TransformComponent>().Rotation = glm::angleAxis(0.3f + static_cast<float>(index), glm::vec3(0.0f, 1.0f, 0.0f));
			}
		};
		const auto move = [&smear](Scene& scene, Entity mirror, Entity surface, float seconds)
		{
			if (smear.Move)
				smear.Move(scene, mirror, surface, seconds);
		};
		MaterialProperties polished = PerfectMirror();
		if (smear.Ripples)
			polished.NormalMap = AddRipples(assets);
		const auto addMirror = [&](Scene& scene)
		{
			Entity mirror = AddMirror(scene, glm::vec3(0.0f), smear.Rotation, glm::vec2(16.0f));
			mirror.GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
			Entity surface = AddMirrorSurface(assets, scene, glm::vec3(0.0f), smear.Rotation, glm::vec2(16.0f));
			surface.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(polished);
			return std::pair(mirror, surface);
		};
		Scene scene;
		fill(scene, true);
		const auto [mirror, surface] = addMirror(scene);
		Scene openScene;
		fill(openScene, true);
		Scene stillScene;
		fill(stillScene, false);
		const auto [stillMirror, stillSurface] = addMirror(stillScene);

		SceneRendererSpecification specification = MirrorSpecification();
		SceneRendererSpecification finer = specification;
		SceneRendererSpecification single = specification;
		single.PlanarReflectionScale = scale;
		specification.TemporalAntiAliasing = true;
		specification.PlanarReflectionScale = scale;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderer direct(specification);
		direct.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		float seconds = 0.0f;
		SceneCamera reflected;
		for (uint32_t frame = 0; frame < c_MovingFrames; frame++)
		{
			seconds = static_cast<float>(frame) * c_FrameSeconds;
			move(scene, mirror, surface, seconds);
			move(openScene, {}, {}, seconds);
			REQUIRE(renderer.Render(scene, smear.Camera(seconds), nullptr, options));
			REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
			reflected = FindReflection(renderer, mirror).Camera;
			REQUIRE(direct.Render(openScene, reflected, nullptr, options));
		}
		REQUIRE(renderer.GetStats().TemporalFrames == c_MovingFrames);
		REQUIRE(direct.GetStats().TemporalFrames == c_MovingFrames);

		SmearErrors errors;
		move(stillScene, stillMirror, stillSurface, seconds);
		SceneRenderer one(single);
		one.SetViewportSize(c_Size, c_Size);
		REQUIRE(one.Render(stillScene, smear.Camera(seconds), nullptr, options));
		// Away from the image's edge, where the history begins.
		std::vector<glm::uvec2> pixels = FindPixels(one, stillSurface);
		std::erase_if(pixels, [](const glm::uvec2& pixel) { return glm::any(glm::lessThan(pixel, glm::uvec2(16))) || glm::any(glm::greaterThanEqual(pixel, glm::uvec2(c_Size - 16))); });
		errors.Pixels = pixels.size();
		SceneRenderer large(finer);
		large.SetViewportSize(c_Size * c_Finer, c_Size * c_Finer);
		REQUIRE(large.Render(stillScene, smear.Camera(seconds), nullptr, options));
		const ReadbackImage reference = ReadColor(large.GetHDRTexture());
		errors.Mirrored = GetError(ReadColor(renderer.GetResolvedHDRTexture()), reference, pixels);
		errors.MirroredSingle = GetError(ReadColor(one.GetHDRTexture()), reference, pixels);
		for (glm::uvec2& pixel : pixels)
			pixel.x = c_Size - 1 - pixel.x;
		stillScene.DestroyEntity(stillMirror);
		stillScene.DestroyEntity(stillSurface);
		REQUIRE(large.Render(stillScene, reflected, nullptr, options));
		errors.Direct = GetError(ReadColor(direct.GetResolvedHDRTexture()), ReadColor(large.GetHDRTexture()), pixels);
		return errors;
	}

	double ReportSmear(const std::string& what, const Smear& smear, float scale)
	{
		const SmearErrors errors = MeasureSmear(smear, scale);
		const double ratio = errors.Mirrored / std::max(errors.Direct, 1.0e-6);
		MESSAGE(what, " at scale ", scale, ": error in ", errors.Pixels, " mirrored pixels ", errors.Mirrored, " (one frame without TAA ", errors.MirroredSingle, "), directly ",
			errors.Direct, ": ratio ", ratio);
		CHECK(errors.Pixels > 10000);
		return ratio;
	}

}

TEST_SUITE("GPU.SceneRenderer.PlanarReflections.Motion")
{
	TEST_CASE("What a mirror shows stays as sharp in motion as the same things seen directly")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		const auto strafe = [](float seconds) { return LookAt(glm::vec3(-0.6f + 2.0f * seconds, 1.5f, 3.0f), glm::vec3(-0.6f + 2.0f * seconds, 1.5f, 0.0f)); };
		const auto stand = [](float) { return LookAt(glm::vec3(0.0f, 1.5f, 3.0f), glm::vec3(0.0f, 1.5f, 0.0f)); };
		const auto overPuddle = [](float seconds) { return LookAt(glm::vec3(-0.6f + 2.0f * seconds, 1.6f, -3.0f), glm::vec3(-0.6f + 2.0f * seconds, 0.0f, 0.0f)); };
		const auto place = [](Entity entity, const glm::vec3& position, const glm::quat& rotation)
		{
			if (!entity)
				return;
			entity.GetComponent<TransformComponent>().Translation = position;
			entity.GetComponent<TransformComponent>().Rotation = rotation;
			entity.MarkModified<TransformComponent>();
		};
		const auto swing = [&place](Scene&, Entity mirror, Entity surface, float seconds)
		{
			const glm::quat rotation = glm::angleAxis(0.3f * (seconds - 0.3f), glm::vec3(0.0f, 1.0f, 0.0f)) * c_FacesFront;
			place(mirror, glm::vec3(0.0f, 0.0f, 0.5f * seconds), rotation);
			place(surface, glm::vec3(0.0f, 0.0f, 0.5f * seconds), rotation);
		};
		const auto walk = [](Scene& scene, Entity, Entity, float seconds)
		{
			for (int index = 0; index < 5; index++)
			{
				Entity entity = scene.FindEntityByName("Box " + std::to_string(index));
				REQUIRE(entity);
				entity.GetComponent<TransformComponent>().Translation.x = -3.0f + 1.5f * static_cast<float>(index) + 1.5f * seconds;
				entity.GetComponent<TransformComponent>().Translation.z = 4.0f;
				entity.MarkModified<TransformComponent>();
			}
		};
		const auto puddle = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		const auto stillOverPuddle = [&overPuddle](float) { return overPuddle(0.3f); };
		const auto toward = [](float seconds) { return LookAt(glm::vec3(0.0f, 1.6f, -3.0f + 2.0f * seconds), glm::vec3(0.0f, 0.0f, 2.0f * seconds)); };
		constexpr double c_Limit = 1.25;
		// At the frame's size a flat mirror is as sharp as what it shows, at rest and in motion.
		CHECK(ReportSmear("standing", { .Camera = stand }, 1.0f) <= c_Limit);
		CHECK(ReportSmear("strafing past a mirror", { .Camera = strafe }, 1.0f) <= c_Limit);
		CHECK(ReportSmear("strafing past a puddle", { .Camera = overPuddle, .Rotation = puddle }, 1.0f) <= c_Limit);
		CHECK(ReportSmear("a mirror that moves and turns", { .Camera = stand, .Move = swing }, 1.0f) <= c_Limit);
		CHECK(ReportSmear("things that move before a mirror", { .Camera = stand, .Move = walk }, 1.0f) <= c_Limit);
		// What ripples bend is drawn from between the picture's texels, and a picture of half the size holds less: softer than what it
		// shows already at rest. Motion adds no more to that than it does to what is seen directly.
		const double ripples = std::max(1.0, ReportSmear("standing before a rippled puddle", { .Camera = stillOverPuddle, .Rotation = puddle, .Ripples = true }, 1.0f));
		CHECK(ripples <= 2.0);
		CHECK(ReportSmear("strafing past a rippled puddle", { .Camera = overPuddle, .Rotation = puddle, .Ripples = true }, 1.0f) <= c_Limit * ripples);
		CHECK(ReportSmear("walking toward a rippled puddle", { .Camera = toward, .Rotation = puddle, .Ripples = true }, 1.0f) <= c_Limit * ripples);
		const double half = std::max(1.0, ReportSmear("standing", { .Camera = stand }, 0.5f));
		CHECK(half <= 3.0);
		CHECK(ReportSmear("strafing past a mirror", { .Camera = strafe }, 0.5f) <= c_Limit * half);
		CHECK(ReportSmear("strafing past a rippled puddle", { .Camera = overPuddle, .Rotation = puddle, .Ripples = true }, 0.5f) <= c_Limit * half);
		CHECK(ReportSmear("a mirror that moves and turns", { .Camera = stand, .Move = swing }, 0.5f) <= c_Limit * half);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
