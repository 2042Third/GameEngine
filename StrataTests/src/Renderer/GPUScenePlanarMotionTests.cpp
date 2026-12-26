#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Renderer/PlanarReflectionTestUtils.h"
#include "Renderer/TAATestUtils.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <tuple>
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

	// `compressed`: as a display shows light above its white, which single glints of a sun on water exceed hundreds of times.
	double GetError(const ReadbackImage& image, const ReadbackImage& reference, const std::vector<glm::uvec2>& pixels, bool compressed = false)
	{
		const auto show = [compressed](const glm::vec3& light) { return compressed ? light / (1.0f + light) : light; };
		double sum = 0.0;
		for (const glm::uvec2& pixel : pixels)
		{
			glm::vec3 exact(0.0f);
			for (uint32_t sample = 0; sample < c_Finer * c_Finer; sample++)
				exact += glm::vec3(ReadHalfTexel(reference, pixel.x * c_Finer + sample % c_Finer, pixel.y * c_Finer + sample / c_Finer));
			const glm::vec3 difference = show(glm::vec3(ReadHalfTexel(image, pixel.x, pixel.y))) - show(exact / static_cast<float>(c_Finer * c_Finer));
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
		bool Ripples = false;      // Of a normal map
		float WaterSpeed = -1.0f;  // Of a breeze's ripples on the material (RippleSpeed), 0 or more; the scenes' time runs with the frames
		bool Dielectric = false;   // The water lighting.addWater makes, under a sun, in place of a perfect mirror
		bool Plane = true;         // False: without its Planar Reflection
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
		if (smear.WaterSpeed >= 0.0f)
		{
			if (smear.Dielectric)
			{
				polished = MaterialProperties {};
				polished.BaseColor = glm::vec4(0.012f, 0.03f, 0.032f, 1.0f);
				polished.Roughness = 0.03f;
				polished.IOR = 1.33f;
			}
			polished.Ripples = 0.2f;
			polished.RippleSize = 2.0f;
			polished.RippleSpeed = smear.WaterSpeed;
		}
		// A rippling material nothing shows comes first, so that the water's waves are not the scene's first.
		MaterialProperties unseen;
		unseen.Ripples = 1.0f;
		unseen.RippleSize = 5.0f;
		const AssetHandle other = assets.AddMaterial(unseen);
		const auto addMirror = [&](Scene& scene)
		{
			if (smear.WaterSpeed >= 0.0f)
				AddMesh(scene, BuiltinAssets::PlaneMesh, other, glm::vec3(0.0f, -50.0f, 0.0f), "Other water");
			if (smear.Dielectric)
			{
				scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().Source = SkyLightSource::Procedural;
				AddSun(scene, glm::normalize(glm::vec3(0.1f, -0.5f, -1.0f)), 3.0f, false);
			}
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

		SceneRendererSpecification specification = MirrorSpecification(smear.Plane ? 1 : 0);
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
		scene.OnRuntimeStart();
		stillScene.OnRuntimeStart();
		for (uint32_t frame = 0; frame < c_MovingFrames; frame++)
		{
			scene.OnUpdateRuntime(Timestep(c_FrameSeconds));
			stillScene.OnUpdateRuntime(Timestep(c_FrameSeconds));
			seconds = static_cast<float>(frame) * c_FrameSeconds;
			move(scene, mirror, surface, seconds);
			move(openScene, {}, {}, seconds);
			REQUIRE(renderer.Render(scene, smear.Camera(seconds), nullptr, options));
			REQUIRE(renderer.GetStats().PlanarReflections == (smear.Plane ? 1u : 0u));
			if (!smear.Plane)
				continue;
			REQUIRE(FindReflection(renderer, mirror).State == PlanarState::Drawn);
			reflected = FindReflection(renderer, mirror).Camera;
			REQUIRE(direct.Render(openScene, reflected, nullptr, options));
		}
		REQUIRE(renderer.GetStats().TemporalFrames == c_MovingFrames);
		REQUIRE((!smear.Plane || direct.GetStats().TemporalFrames == c_MovingFrames));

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
		errors.Mirrored = GetError(ReadColor(renderer.GetResolvedHDRTexture()), reference, pixels, smear.Dielectric);
		errors.MirroredSingle = GetError(ReadColor(one.GetHDRTexture()), reference, pixels, smear.Dielectric);
		if (!smear.Plane)
			return errors;
		for (glm::uvec2& pixel : pixels)
			pixel.x = c_Size - 1 - pixel.x;
		stillScene.DestroyEntity(stillMirror);
		stillScene.DestroyEntity(stillSurface);
		REQUIRE(large.Render(stillScene, reflected, nullptr, options));
		errors.Direct = GetError(ReadColor(direct.GetResolvedHDRTexture()), ReadColor(large.GetHDRTexture()), pixels);
		return errors;
	}

	SmearErrors ReportSmear(const std::string& what, const Smear& smear, float scale)
	{
		const SmearErrors errors = MeasureSmear(smear, scale);
		MESSAGE(what, " at scale ", scale, ": error in ", errors.Pixels, " mirrored pixels ", errors.Mirrored, " (one frame without TAA ", errors.MirroredSingle, "), directly ",
			errors.Direct, ": ratio ", errors.Mirrored / std::max(errors.Direct, 1.0e-6));
		CHECK(errors.Pixels > 10000);
		return errors;
	}

	void Place(Entity entity, const glm::vec3& position, const glm::quat& rotation)
	{
		if (!entity)
			return;
		entity.GetComponent<TransformComponent>().Translation = position;
		entity.GetComponent<TransformComponent>().Rotation = rotation;
		entity.MarkModified<TransformComponent>();
	}

	// The ways a mirror's image moves: the camera past a wall mirror (Strafe) or over a puddle, the mirror itself, the things before it.
	const glm::quat c_Puddle = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

	SceneCamera Stand(float)
	{
		return LookAt(glm::vec3(0.0f, 1.5f, 3.0f), glm::vec3(0.0f, 1.5f, 0.0f));
	}

	SceneCamera Strafe(float seconds)
	{
		return LookAt(glm::vec3(-0.6f + 2.0f * seconds, 1.5f, 3.0f), glm::vec3(-0.6f + 2.0f * seconds, 1.5f, 0.0f));
	}

	SceneCamera StrafeOverPuddle(float seconds)
	{
		return LookAt(glm::vec3(-0.6f + 2.0f * seconds, 1.6f, -3.0f), glm::vec3(-0.6f + 2.0f * seconds, 0.0f, 0.0f));
	}

	SceneCamera StandOverPuddle(float)
	{
		return StrafeOverPuddle(0.3f);
	}

	SceneCamera WalkTowardPuddle(float seconds)
	{
		return LookAt(glm::vec3(0.0f, 1.6f, -3.0f + 2.0f * seconds), glm::vec3(0.0f, 0.0f, 2.0f * seconds));
	}

	void SwingMirror(Scene&, Entity mirror, Entity surface, float seconds)
	{
		const glm::quat rotation = glm::angleAxis(0.3f * (seconds - 0.3f), glm::vec3(0.0f, 1.0f, 0.0f)) * c_FacesFront;
		Place(mirror, glm::vec3(0.0f, 0.0f, 0.5f * seconds), rotation);
		Place(surface, glm::vec3(0.0f, 0.0f, 0.5f * seconds), rotation);
	}

	void MoveThings(Scene& scene, Entity, Entity, float seconds)
	{
		for (int index = 0; index < 5; index++)
		{
			Entity entity = scene.FindEntityByName("Box " + std::to_string(index));
			REQUIRE(entity);
			Place(entity, glm::vec3(-3.0f + 1.5f * static_cast<float>(index) + 1.5f * seconds, entity.GetComponent<TransformComponent>().Translation.y, 4.0f),
				entity.GetComponent<TransformComponent>().Rotation);
		}
	}

	// A sequence of frames of one scene that anti-aliasing resolves, and which pixels of its last frame count.
	struct Passage
	{
		std::function<void(Scene&, SceneTestAssets&)> Fill;
		std::function<SceneCamera(float)> Camera; // By the seconds since the start
		uint32_t Planes = 1;
		std::function<std::vector<glm::uvec2>(const SceneRenderer&)> Pick; // From a frame without anti-aliasing
	};

	// The error of the pixels in the last frame against the scene drawn finer, without anti-aliasing.
	double MeasurePassage(const Passage& passage, const std::vector<glm::uvec2>* pixels = nullptr, std::vector<glm::uvec2>* picked = nullptr)
	{
		SceneTestAssets assets;
		Scene scene;
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		passage.Fill(scene, assets);
		SceneRendererSpecification specification = MirrorSpecification(passage.Planes);
		SceneRendererSpecification temporal = specification;
		temporal.TemporalAntiAliasing = true;
		SceneRenderer renderer(temporal);
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		for (uint32_t frame = 0; frame < c_MovingFrames; frame++)
			REQUIRE(renderer.Render(scene, passage.Camera(static_cast<float>(frame) * c_FrameSeconds), nullptr, options));
		REQUIRE(renderer.GetStats().TemporalFrames == c_MovingFrames);
		CHECK(renderer.GetStats().PlanarReflections == passage.Planes);
		const SceneCamera last = passage.Camera(static_cast<float>(c_MovingFrames - 1) * c_FrameSeconds);
		postProcess.AntiAliasing = false;
		std::vector<glm::uvec2> own;
		if (!pixels)
		{
			SceneRenderer one(specification);
			one.SetViewportSize(c_Size, c_Size);
			REQUIRE(one.Render(scene, last, nullptr, options));
			own = passage.Pick(one);
			std::erase_if(own, [](const glm::uvec2& pixel) { return glm::any(glm::lessThan(pixel, glm::uvec2(16))) || glm::any(glm::greaterThanEqual(pixel, glm::uvec2(c_Size - 16))); });
			if (picked)
				*picked = own;
			pixels = &own;
		}
		SceneRenderer large(specification);
		large.SetViewportSize(c_Size * c_Finer, c_Size * c_Finer);
		REQUIRE(large.Render(scene, last, nullptr, options));
		return GetError(ReadColor(renderer.GetResolvedHDRTexture()), ReadColor(large.GetHDRTexture()), *pixels);
	}

	Entity AddUnlitBox(Scene& scene, SceneTestAssets& assets, const glm::vec4& color, const glm::vec3& at, const glm::vec3& size, const std::string& name)
	{
		Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(UnlitColor(color)), at, name);
		entity.GetComponent<TransformComponent>().Scale = size;
		return entity;
	}

}

TEST_SUITE("GPU.SceneRenderer.PlanarReflections.Motion")
{
	// What a mirror shows may be 1.25 times as far from the finer picture, moving, as the same things seen directly.
	constexpr double c_Limit = 1.25;

	TEST_CASE("What a mirror shows at the frame's size stays as sharp in motion as the same things seen directly")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		const auto measure = [](const char* what, const Smear& smear)
		{
			const SmearErrors errors = ReportSmear(what, smear, 1.0f);
			return errors.Mirrored / errors.Direct;
		};
		CHECK(measure("standing", { .Camera = Stand }) <= c_Limit);
		CHECK(measure("strafing past a mirror", { .Camera = Strafe }) <= c_Limit);
		CHECK(measure("strafing past a puddle", { .Camera = StrafeOverPuddle, .Rotation = c_Puddle }) <= c_Limit);
		CHECK(measure("a mirror that moves and turns", { .Camera = Stand, .Move = SwingMirror }) <= c_Limit);
		CHECK(measure("things that move before a mirror", { .Camera = Stand, .Move = MoveThings }) <= c_Limit);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What a rippled puddle shows at the frame's size stays about as sharp in motion as at rest")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		// What ripples bend is drawn from between the picture's texels: softer than what it shows already at rest.
		const SmearErrors rest = ReportSmear("standing before a rippled puddle", { .Camera = StandOverPuddle, .Rotation = c_Puddle, .Ripples = true }, 1.0f);
		CHECK(rest.Mirrored <= 1.9 * rest.Direct);
		const SmearErrors strafing = ReportSmear("strafing past a rippled puddle", { .Camera = StrafeOverPuddle, .Rotation = c_Puddle, .Ripples = true }, 1.0f);
		CHECK(strafing.Mirrored <= c_Limit * strafing.Direct);
		// Toward them their own size changes too.
		const SmearErrors walking = ReportSmear("walking toward a rippled puddle", { .Camera = WalkTowardPuddle, .Rotation = c_Puddle, .Ripples = true }, 1.0f);
		CHECK(walking.Mirrored <= 1.35 * walking.Direct);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What water's ripples show stays about as sharp in motion, theirs or the camera's, as one frame of it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		// A breeze's ripples bend the picture so far that its texels are the limit, however many frames are gathered; what is asked is that
		// the history washes no more out: without its waves of a frame ago it takes 1.8 times a single frame's error, a color of everything near.
		for (const float speed : { 0.0f, 1.0f })
		{
			CAPTURE(speed);
			const std::string water = speed > 0.0f ? "moving water" : "still ripples";
			const SmearErrors standing = ReportSmear("standing before " + water, { .Camera = StandOverPuddle, .Rotation = c_Puddle, .WaterSpeed = speed }, 1.0f);
			CHECK(standing.Mirrored <= (speed > 0.0f ? 1.5 : 1.2) * standing.MirroredSingle);
			const SmearErrors strafing = ReportSmear("strafing past " + water, { .Camera = StrafeOverPuddle, .Rotation = c_Puddle, .WaterSpeed = speed }, 1.0f);
			CHECK(strafing.Mirrored <= 1.5 * strafing.MirroredSingle);
			const SmearErrors walking = ReportSmear("walking toward " + water, { .Camera = WalkTowardPuddle, .Rotation = c_Puddle, .WaterSpeed = speed }, 1.0f);
			CHECK(walking.Mirrored <= 1.5 * walking.MirroredSingle);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("At half the frame's size, too, and on the water a lake is made with, moving ripples stay about as sharp as one frame of them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		for (const bool made : { false, true })
		{
			CAPTURE(made);
			const std::string water = made ? "a made lake" : "moving water";
			using View = std::pair<const char*, SceneCamera (*)(float)>; // Written out: GCC cannot deduce a pair of functions
			for (const auto& [what, camera] : { View("standing before ", StandOverPuddle), View("strafing past ", StrafeOverPuddle), View("walking toward ", WalkTowardPuddle) })
			{
				const SmearErrors errors = ReportSmear(what + water, { .Camera = camera, .Rotation = c_Puddle, .WaterSpeed = 1.0f, .Dielectric = made }, 0.5f);
				CHECK(errors.Mirrored <= 1.5 * errors.MirroredSingle);
			}
		}
		const SmearErrors open = ReportSmear("standing before a made lake without its mirror",
			{ .Camera = StandOverPuddle, .Rotation = c_Puddle, .WaterSpeed = 1.0f, .Dielectric = true, .Plane = false }, 0.5f);
		CHECK(open.Mirrored <= 1.5 * open.MirroredSingle);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Moving water is drawn as still water is in the first frame after its time jumped, and settles while it is paused")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		SceneTestAssets assets;
		const AssetHandle picture = AddPicture(assets);
		// The lake's motion is taken back over a step of play alone (MaterialRipples::BuildTurns): the image's own motion is what it is without
		// waves that moved where the time stood still, went back (Stop, a level again) or jumped (a level that loaded).
		const auto fill = [&](Scene& scene, float speed)
		{
			PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
			postProcess.AntiAliasing = true;
			postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
			MaterialProperties wall = UnlitColor(glm::vec4(1.0f));
			wall.BaseColorMap = picture;
			wall.UVTiling = glm::vec2(4.0f);
			AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(wall), glm::vec3(0.0f, 0.0f, 9.5f), "Wall").GetComponent<TransformComponent>().Scale = glm::vec3(24.0f, 24.0f, 1.0f);
			AddMirror(scene, glm::vec3(0.0f), c_Puddle, glm::vec2(16.0f)).GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
			MaterialProperties water = PerfectMirror();
			water.Ripples = 0.2f;
			water.RippleSize = 2.0f;
			water.RippleSpeed = speed;
			SetMaterial(AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Puddle, glm::vec2(16.0f)), assets.AddMaterial(water));
		};
		SceneRendererSpecification specification = MirrorSpecification();
		specification.TemporalAntiAliasing = true;
		SceneRenderOptions options;
		options.PreExposure = 1.0f;
		// The share of the image's pixels that moved, by a tenth of a pixel or so far that they are lost.
		const auto getMoving = [](const SceneRenderer& renderer)
		{
			REQUIRE(renderer.GetPlanarMotionTexture());
			ReadbackImage motion;
			REQUIRE(Renderer::ReadTexture(renderer.GetPlanarMotionTexture(), motion));
			REQUIRE(motion.BytesPerPixel == 4);
			uint32_t moving = 0;
			for (size_t pixel = 0; pixel < motion.Pixels.size() / 4; pixel++)
			{
				uint32_t packed = 0;
				std::memcpy(&packed, motion.Pixels.data() + pixel * 4, sizeof(packed));
				const glm::vec2 moved = glm::unpackHalf2x16(packed);
				if (moved.x < 0.5f * RenderData::c_NoReflectedMotion && glm::length(moved) * static_cast<float>(c_Size) > 0.1f)
					moving++;
			}
			return static_cast<double>(moving) / static_cast<double>(motion.Pixels.size() / 4);
		};
		Scene scene;
		fill(scene, 1.0f);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		scene.OnRuntimeStart();
		const auto play = [&](float seconds)
		{
			if (seconds > 0.0f)
				scene.OnUpdateRuntime(Timestep(seconds));
			REQUIRE(renderer.Render(scene, StandOverPuddle(0.0f), nullptr, options));
			return getMoving(renderer);
		};
		for (int frame = 0; frame < 4; frame++)
			play(c_FrameSeconds);
		const double moving = play(c_FrameSeconds);
		const double paused = play(0.0f);
		play(c_FrameSeconds);
		scene.SetTimeScale(4.0f); // One frame of more than a quarter of a second
		const double jumped = play(0.2f);
		scene.SetTimeScale(1.0f);
		const double after = play(c_FrameSeconds);
		scene.OnRuntimeStop();
		scene.OnRuntimeStart(); // The time begins again
		const double restarted = play(0.0f);
		MESSAGE("moving pixels: playing ", moving, ", paused ", paused, ", after a jump ", jumped, ", playing on ", after, ", started again ", restarted);
		CHECK(moving > 0.5);
		CHECK(paused < 0.02);
		CHECK(jumped < 0.02);
		CHECK(after > 0.5);
		CHECK(restarted < 0.02);

		// Paused, the picture settles to what ripples that never moved show.
		for (int frame = 0; frame < 30; frame++)
			play(0.0f);
		Scene still;
		fill(still, 0.0f);
		SceneRenderer rest(specification);
		rest.SetViewportSize(c_Size, c_Size);
		still.OnRuntimeStart();
		for (uint64_t frame = 0; frame < renderer.GetStats().TemporalFrames; frame++)
			REQUIRE(rest.Render(still, StandOverPuddle(0.0f), nullptr, options));
		const ImageDifference difference = Compare(ReadColor(renderer.GetResolvedHDRTexture()), ReadColor(rest.GetResolvedHDRTexture()));
		MESSAGE("paused moving water settles to within ", difference.Codes, " codes of water that never moved");
		CHECK(difference.Codes <= 4);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A picture of half the frame's size, softer than what it shows, stays as sharp in motion as it is at rest")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		// Low, Medium and High draw this size. What the picture lacks no resolve gives back; motion must take no more than it takes of the
		// same things seen directly.
		constexpr double c_MoreInMotion = 1.1;
		const auto isAsSharp = [](const SmearErrors& moving, const SmearErrors& rest) { return moving.Mirrored <= c_MoreInMotion * std::hypot(rest.Mirrored, moving.Direct); };
		const SmearErrors wall = ReportSmear("standing", { .Camera = Stand }, 0.5f);
		CHECK(wall.Mirrored <= 3.0 * wall.Direct);
		CHECK(wall.Mirrored < wall.MirroredSingle);
		for (const auto& [what, smear] : { std::pair("strafing past a mirror", Smear { .Camera = Strafe }),
				 std::pair("a mirror that moves and turns", Smear { .Camera = Stand, .Move = SwingMirror }),
				 std::pair("things that move before a mirror", Smear { .Camera = Stand, .Move = MoveThings }) })
			CHECK(isAsSharp(ReportSmear(what, smear, 0.5f), wall));
		const SmearErrors puddle = ReportSmear("standing before a puddle", { .Camera = StandOverPuddle, .Rotation = c_Puddle }, 0.5f);
		CHECK(isAsSharp(ReportSmear("strafing past a puddle", { .Camera = StrafeOverPuddle, .Rotation = c_Puddle }, 0.5f), puddle));
		const SmearErrors ripples = ReportSmear("standing before a rippled puddle", { .Camera = StandOverPuddle, .Rotation = c_Puddle, .Ripples = true }, 0.5f);
		CHECK(isAsSharp(ReportSmear("strafing past a rippled puddle", { .Camera = StrafeOverPuddle, .Rotation = c_Puddle, .Ripples = true }, 0.5f), ripples));
		CHECK(isAsSharp(ReportSmear("walking toward a rippled puddle", { .Camera = WalkTowardPuddle, .Rotation = c_Puddle, .Ripples = true }, 0.5f), ripples));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("What stands before a mirror keeps its smooth edges as the camera moves")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		// Slats before a wall mirror in an even room; and the same picture without a mirror: their twins stand behind where it was.
		constexpr int c_Slats = 9;
		const auto fill = [](bool mirrored)
		{
			return [mirrored](Scene& scene, SceneTestAssets& assets)
			{
				const glm::vec4 room(0.1f, 0.12f, 0.16f, 1.0f);
				for (const float side : { 1.0f, -1.0f })
				{
					if (mirrored && side < 0.0f)
						continue;
					AddUnlitBox(scene, assets, room, glm::vec3(0.0f, 0.0f, side * 9.5f), glm::vec3(60.0f, 60.0f, 1.0f), "Back");
					for (int slat = 0; slat < c_Slats; slat++)
					{
						Entity entity = AddUnlitBox(scene, assets, glm::vec4(0.9f, 0.85f, 0.7f, 1.0f), glm::vec3(-2.0f + 0.5f * static_cast<float>(slat), 1.5f, side * 1.2f),
							glm::vec3(0.07f, 3.4f, 0.04f), side > 0.0f ? "Slat" : "Twin");
						entity.GetComponent<TransformComponent>().Rotation = glm::angleAxis(0.12f, glm::vec3(0.0f, 0.0f, 1.0f));
					}
				}
				if (!mirrored)
					return;
				AddMirror(scene, glm::vec3(0.0f), c_FacesFront, glm::vec2(20.0f)).GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
				AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_FacesFront, glm::vec2(20.0f));
			};
		};
		// The pixels where a slat ends before the mirror.
		const auto pick = [](const SceneRenderer& renderer)
		{
			ReadbackImage depths;
			REQUIRE(Renderer::ReadTexture(renderer.GetDepthTexture(), depths));
			const SceneCamera camera = Strafe(static_cast<float>(c_MovingFrames - 1) * c_FrameSeconds);
			const auto isNear = [&](uint32_t x, uint32_t y)
			{
				const float depth = ReadFloatTexel(depths, { x, y });
				return depth > 0.0f && GetWorldPosition(camera, { x, y }, glm::uvec2(c_Size), depth).z > 0.5f;
			};
			std::vector<glm::uvec2> pixels;
			for (uint32_t y = 1; y + 1 < c_Size; y++)
			{
				for (uint32_t x = 1; x + 1 < c_Size; x++)
				{
					if (isNear(x, y) != isNear(x - 1, y) || isNear(x, y) != isNear(x + 1, y))
						pixels.push_back({ x, y });
				}
			}
			return pixels;
		};
		std::vector<glm::uvec2> edges;
		const double mirrored = MeasurePassage({ fill(true), Strafe, 1, pick }, nullptr, &edges);
		CHECK(edges.size() > 1000);
		const double direct = MeasurePassage({ fill(false), Strafe, 0, pick }, &edges);
		MESSAGE("error in ", edges.size(), " pixels along the slats before the mirror ", mirrored, ", before their twins ", direct, ": ratio ", mirrored / direct);
		CHECK(mirrored <= 1.05 * direct); // 1.13 where the pixels along the edges follow the reflection
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A polished floor of a dark material keeps its own detail and its reflection sharp as the camera moves")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		// Not a metal: looked down on it reflects a twentieth of the light and shows its own picture, at a grazing angle it is a mirror.
		const auto allPixels = [](const SceneRenderer&)
		{
			std::vector<glm::uvec2> pixels;
			for (uint32_t y = 0; y < c_Size; y++)
			{
				for (uint32_t x = 0; x < c_Size; x++)
					pixels.push_back({ x, y });
			}
			return pixels;
		};
		const auto fill = [](bool plane)
		{
			return [plane](Scene& scene, SceneTestAssets& assets)
			{
				const AssetHandle picture = AddPicture(assets);
				scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = glm::vec3(1.0f);
				MaterialProperties properties = UnlitColor(glm::vec4(1.0f));
				properties.BaseColorMap = picture;
				properties.UVTiling = glm::vec2(8.0f);
				AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(properties), glm::vec3(0.0f, 0.0f, 9.5f), "Wall").GetComponent<TransformComponent>().Scale =
					glm::vec3(40.0f, 40.0f, 1.0f);
				MaterialProperties floor;
				floor.BaseColorMap = picture;
				floor.UVTiling = glm::vec2(8.0f);
				floor.Metallic = 0.0f;
				floor.Roughness = 0.05f;
				Entity surface = AddMirrorSurface(assets, scene, glm::vec3(0.0f), c_Puddle, glm::vec2(16.0f));
				surface.GetComponent<MeshRendererComponent>().Material = assets.AddMaterial(floor);
				if (plane)
					AddMirror(scene, glm::vec3(0.0f), c_Puddle, glm::vec2(16.0f)).GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
			};
		};
		const auto fromAbove = [](float seconds)
		{
			const glm::vec3 eye(-0.6f + 2.0f * seconds, 2.4f, -1.5f);
			return LookAt(eye, glm::vec3(eye.x, 0.0f, 0.0f));
		};
		const auto grazing = [](float seconds)
		{
			const glm::vec3 eye(-0.6f + 2.0f * seconds, 0.5f, -5.0f);
			return LookAt(eye, glm::vec3(eye.x, -0.6f, 0.0f));
		};
		for (const auto& [what, camera, limit] : { std::tuple("from above", std::function<SceneCamera(float)>(fromAbove), 1.8), std::tuple("at a grazing angle", std::function<SceneCamera(float)>(grazing), 1.55) })
		{
			// One history holds two images that move apart, so the fainter one softens: from above the twentieth of the light that is
			// reflected. The error of a resolve that follows the reflection alone is nine times the plain floor's there, and one that weighs
			// the two evenly by their share 2.3 times.
			const auto still = [&camera](float) { return camera(static_cast<float>(c_MovingFrames - 1) * c_FrameSeconds); };
			const double with = MeasurePassage({ fill(true), camera, 1, allPixels });
			const double withAtRest = MeasurePassage({ fill(true), still, 1, allPixels });
			const double without = MeasurePassage({ fill(false), camera, 0, allPixels });
			const double withoutAtRest = MeasurePassage({ fill(false), still, 0, allPixels });
			MESSAGE("the floor ", std::string(what), ": error with a plane ", with, " (at rest ", withAtRest, "), without ", without, " (at rest ", withoutAtRest, ")");
			CHECK(with <= limit * without);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Two mirrors of a view each move with their own image")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (SkipWithoutClipDistances(gpu))
			return;
		// A floor and a wall mirror in a corner: the camera's strafing turns their images differently.
		const auto fill = [](bool floor, bool wall)
		{
			return [floor, wall](Scene& scene, SceneTestAssets& assets)
			{
				MaterialProperties properties = UnlitColor(glm::vec4(1.0f));
				properties.BaseColorMap = AddPicture(assets);
				const AssetHandle picture = assets.AddMaterial(properties);
				for (int index = 0; index < 6; index++)
				{
					Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, picture, glm::vec3(-2.5f + static_cast<float>(index), 1.0f + 0.5f * static_cast<float>(index % 3), 1.0f +
						0.7f * static_cast<float>(index % 2)), "Box");
					entity.GetComponent<TransformComponent>().Rotation = glm::angleAxis(0.4f * static_cast<float>(index), glm::normalize(glm::vec3(0.3f, 1.0f, 0.1f)));
					entity.GetComponent<TransformComponent>().Scale = glm::vec3(0.6f);
				}
				const auto add = [&](bool planar, const glm::vec3& at, const glm::quat& rotation)
				{
					AddMirrorSurface(assets, scene, at, rotation, glm::vec2(6.0f, 4.0f));
					if (planar)
						AddMirror(scene, at, rotation, glm::vec2(6.0f, 4.0f)).GetComponent<PlanarReflectionComponent>().BlendDistance = 0.0f;
				};
				add(floor, glm::vec3(0.0f, 0.0f, 0.0f), c_Puddle);
				add(wall, glm::vec3(0.0f, 2.0f, -2.0f), c_FacesFront);
			};
		};
		const auto camera = [](float seconds)
		{
			const glm::vec3 eye(-0.6f + 2.0f * seconds, 2.2f, 5.0f);
			return LookAt(eye, glm::vec3(eye.x, 0.9f, -1.0f));
		};
		// By the plane a pixel lies in.
		const auto pick = [&camera](bool floor)
		{
			return [floor, &camera](const SceneRenderer& renderer)
			{
				ReadbackImage depths;
				REQUIRE(Renderer::ReadTexture(renderer.GetDepthTexture(), depths));
				std::vector<glm::uvec2> pixels;
				for (uint32_t y = 0; y < c_Size; y++)
				{
					for (uint32_t x = 0; x < c_Size; x++)
					{
						const float depth = ReadFloatTexel(depths, { x, y });
						const glm::vec3 position = GetWorldPosition(camera(static_cast<float>(c_MovingFrames - 1) * c_FrameSeconds), { x, y }, glm::uvec2(c_Size), depth);
						if (depth > 0.0f && std::abs(floor ? position.y : position.z + 2.0f) < 0.005f)
							pixels.push_back({ x, y });
					}
				}
				return pixels;
			};
		};
		for (const bool floor : { true, false })
		{
			std::vector<glm::uvec2> pixels;
			const double alone = MeasurePassage({ fill(floor, !floor), camera, 1, pick(floor) }, nullptr, &pixels);
			const double both = MeasurePassage({ fill(true, true), camera, 2, pick(floor) }, &pixels);
			MESSAGE(std::string(floor ? "the floor" : "the wall"), " in ", pixels.size(), " pixels: error of the only mirror ", alone, ", of one of two ", both);
			CHECK(pixels.size() > 3000);
			CHECK(both <= 1.1 * alone);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
