#pragma once

#include <doctest/doctest.h>

#include "Renderer/GPUTestUtils.h"
#include "Strata/Asset/AssetPackWriter.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Asset/RuntimeAssetManager.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/GPUSceneData.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/PipelineCache.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneWorkBudget.h"
#include "TestHelpers.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Helpers shared by the scene renderer GPU tests.
namespace Strata::Tests
{

	constexpr uint32_t c_SceneTestSize = 64;

	// An active asset manager holding only the built-in assets plus assets added by the test.
	struct SceneTestAssets
	{
		Ref<RuntimeAssetManager> Manager;

		SceneTestAssets()
		{
			const std::filesystem::path pack = CreateTemporaryDirectory("SceneRendererAssets") / "Empty.stpak";
			REQUIRE(AssetPackWriter::Write(pack, std::vector<AssetMetadata>(), [](const AssetMetadata&, std::vector<uint8_t>&, std::string*) { return true; }));
			Manager = RuntimeAssetManager::Create(pack);
			REQUIRE(Manager);
			AssetManager::SetActive(Manager);
		}

		~SceneTestAssets()
		{
			AssetManager::SetActive(nullptr);
		}

		SceneTestAssets(const SceneTestAssets&) = delete;
		SceneTestAssets& operator=(const SceneTestAssets&) = delete;

		AssetHandle Add(const Ref<Asset>& asset, const std::string& name)
		{
			REQUIRE(asset);
			AssetMetadata metadata;
			metadata.Name = name;
			return Manager->AddMemoryAsset(asset, metadata);
		}

		AssetHandle AddMaterial(const MaterialProperties& properties)
		{
			return Add(Material::Create(properties), "TestMaterial");
		}

		// A texture from tightly packed pixels (RGBA8 or RGBA8SRGB), uploaded through the asset manager.
		AssetHandle AddTexture(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba, TextureFormat format, TextureFilter filter = TextureFilter::Nearest,
			TextureWrap wrap = TextureWrap::Repeat)
		{
			TextureMip level0;
			level0.Width = width;
			level0.Height = height;
			level0.Data = rgba;
			TextureSpecification specification;
			specification.Format = format;
			specification.Filter = filter;
			specification.Wrap = wrap;
			specification.DebugName = "TestTexture";
			// One level: tests sample exact texels, mips would blend them at a distance.
			return Add(Texture::Create(specification, { level0 }), "TestTexture");
		}

		// A one-channel texture (R8) that stands for gray (TextureSpecification::Grayscale, sampled as (r, r, r, 1)), as the
		// importer stores a grayscale image used as data: one value per texel, nearest filtered, one level.
		AssetHandle AddGrayscaleTexture(uint32_t width, uint32_t height, const std::vector<uint8_t>& values)
		{
			TextureMip level0;
			level0.Width = width;
			level0.Height = height;
			level0.Data = values;
			TextureSpecification specification;
			specification.Format = TextureFormat::R8;
			specification.Filter = TextureFilter::Nearest;
			specification.Grayscale = true;
			specification.DebugName = "TestGrayscaleTexture";
			return Add(Texture::Create(specification, { level0 }), "TestGrayscaleTexture");
		}

		// A texture whose texels all have one color.
		AssetHandle AddSolidTexture(const glm::u8vec4& color, TextureFormat format)
		{
			std::vector<uint8_t> pixels;
			for (int texel = 0; texel < 4; texel++)
				AppendPixel(pixels, color.r, color.g, color.b, color.a);
			return AddTexture(2, 2, pixels, format);
		}

		// A tangent-space normal map of `size` x `size` texels with bumps two texels wide: each 2 x 2 block tilts its normal 30
		// degrees toward +X, -X, +Y or -Y in turn along a row, shifted by two blocks on the next, so neighbors always differ.
		// Filtered linearly, one level: what sparkles when the bumps are smaller than the pixels.
		AssetHandle AddBumpyNormalMap(uint32_t size)
		{
			constexpr uint8_t c_Tilts[4][2] = { { 191, 128 }, { 64, 128 }, { 128, 191 }, { 128, 64 } };
			std::vector<uint8_t> pixels;
			pixels.reserve(static_cast<size_t>(size) * size * 4);
			for (uint32_t y = 0; y < size; y++)
			{
				for (uint32_t x = 0; x < size; x++)
				{
					const uint32_t tilt = (x / 2 + 2 * (y / 2)) % 4;
					AppendPixel(pixels, c_Tilts[tilt][0], c_Tilts[tilt][1], 238, 255);
				}
			}
			return AddTexture(size, size, pixels, TextureFormat::RGBA8, TextureFilter::Linear);
		}
	};

	// The normal a target holds in two numbers (Include/Scene.slang's OctahedralDecode).
	inline glm::vec3 DecodeOctahedral(const glm::vec2& encoded)
	{
		glm::vec3 normal(encoded, 1.0f - std::abs(encoded.x) - std::abs(encoded.y));
		if (normal.z < 0.0f)
		{
			const glm::vec2 folded = (1.0f - glm::abs(glm::vec2(normal.y, normal.x))) * glm::vec2(normal.x >= 0.0f ? 1.0f : -1.0f, normal.y >= 0.0f ? 1.0f : -1.0f);
			normal = glm::vec3(folded, normal.z);
		}
		return glm::normalize(normal);
	}

	// A perspective camera at `position` looking at `target`, `verticalFovDegrees` high.
	inline SceneCamera LookAt(const glm::vec3& position, const glm::vec3& target, float aspectRatio = 1.0f, float verticalFovDegrees = 60.0f)
	{
		SceneCamera camera;
		const glm::vec3 forward = glm::normalize(target - position);
		const glm::vec3 up = std::abs(forward.y) > 0.999f ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
		camera.View = glm::lookAt(position, target, up);
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(verticalFovDegrees), aspectRatio, 0.1f, 100.0f);
		camera.Position = position;
		camera.Near = 0.1f;
		camera.Far = 100.0f;
		camera.VerticalFOV = glm::radians(verticalFovDegrees);
		camera.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
		return camera;
	}

	// Orthographic camera showing `height` world units vertically.
	inline SceneCamera OrthographicLookAt(const glm::vec3& position, const glm::vec3& target, float height)
	{
		SceneCamera camera = LookAt(position, target);
		camera.Projection = Math::OrthographicReverseZ(-height * 0.5f, height * 0.5f, -height * 0.5f, height * 0.5f, 0.1f, 100.0f);
		camera.Orthographic = true;
		camera.VerticalFOV = height;
		return camera;
	}

	// Direction a sun travels at an elevation above the horizon (degrees), coming from the given azimuth (degrees
	// around +Y, 0 = from +X).
	inline glm::vec3 SunDirection(float elevation, float azimuth)
	{
		const float e = glm::radians(elevation);
		const float a = glm::radians(azimuth);
		return -glm::vec3(std::cos(e) * std::cos(a), std::sin(e), std::cos(e) * std::sin(a));
	}

	// A camera at `position` looking along -Z, `pitch` degrees below the horizon, with a vertical field of view of `fov`
	// degrees: its rows see the floor (y = 0) each at one view depth.
	inline SceneCamera PitchedCamera(const glm::vec3& position, float pitch, float fov)
	{
		const float radians = glm::radians(pitch);
		SceneCamera camera = LookAt(position, position + glm::vec3(0.0f, -std::sin(radians), -std::cos(radians)));
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(fov), 1.0f, 0.1f, 500.0f);
		camera.VerticalFOV = glm::radians(fov);
		camera.Far = 500.0f;
		return camera;
	}

	// The view depth of the floor (y = 0) a row of a square image of the camera shows, or a negative value where it shows no
	// floor (along a row of a camera without roll, it does not change).
	inline float FloorRowDepth(const SceneCamera& camera, uint32_t row, uint32_t size)
	{
		const float ndcY = 1.0f - 2.0f * (static_cast<float>(row) + 0.5f) / static_cast<float>(size);
		const glm::vec3 viewRay(0.0f, ndcY * std::tan(camera.VerticalFOV * 0.5f), -1.0f); // One unit of view depth
		const glm::vec3 worldRay = glm::mat3(glm::inverse(camera.View)) * viewRay;
		if (!(worldRay.y < 0.0f))
			return -1.0f;
		return camera.Position.y / -worldRay.y;
	}

	// How much of the sun reaches each pixel's surface (1 lit, 0 in full shadow; -1 where the sun lights nothing), from the
	// HDR images (red) of the scene as it is, with the sun's shadows off (lit) and without the sun (dark): the scene's
	// lighting is linear in the sun's. Square images. Stats are the shadowed frame's.
	struct SunlightImage
	{
		uint32_t Size = 0;
		std::vector<float> Fraction;
		SceneRendererStats Stats;

		float At(uint32_t x, uint32_t y) const { return Fraction[static_cast<size_t>(y) * Size + x]; }
	};

	inline SunlightImage RenderSunlight(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, Entity sun)
	{
		const auto renderHDR = [&]()
		{
			REQUIRE(renderer.Render(scene, camera));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			return image;
		};
		DirectionalLightComponent& light = sun.GetComponent<DirectionalLightComponent>();
		const ReadbackImage shadowed = renderHDR();
		const SceneRendererStats shadowedStats = renderer.GetStats();
		const bool castShadows = light.CastShadows;
		light.CastShadows = false;
		sun.MarkModified<DirectionalLightComponent>();
		const ReadbackImage lit = renderHDR();
		const float intensity = light.Intensity;
		light.Intensity = 0.0f;
		sun.MarkModified<DirectionalLightComponent>();
		const ReadbackImage dark = renderHDR();
		light.CastShadows = castShadows;
		light.Intensity = intensity;
		sun.MarkModified<DirectionalLightComponent>();

		for (const ReadbackImage* image : { &shadowed, &lit, &dark })
		{
			REQUIRE(image->Format == nvrhi::Format::RGBA16_FLOAT);
			REQUIRE(image->Width == shadowed.Width);
			REQUIRE(image->Height == shadowed.Width);
		}
		const auto red = [](const ReadbackImage& image, size_t pixel)
		{
			uint16_t value = 0;
			std::memcpy(&value, image.Pixels.data() + pixel * image.BytesPerPixel, sizeof(value));
			return glm::unpackHalf1x16(value);
		};
		SunlightImage result;
		result.Stats = shadowedStats;
		result.Size = shadowed.Width;
		result.Fraction.resize(static_cast<size_t>(shadowed.Width) * shadowed.Height);
		for (size_t pixel = 0; pixel < result.Fraction.size(); pixel++)
		{
			const float direct = red(lit, pixel) - red(dark, pixel);
			const float reaching = red(shadowed, pixel) - red(dark, pixel);
			result.Fraction[pixel] = direct > 1e-3f ? reaching / direct : -1.0f;
		}
		return result;
	}

	// The specification of renderers whose pixels tests compare with exact values: textures resident at full resolution
	// (no streaming) and an undithered output (SceneRendererSpecification::DitherOutput). Comparisons of two renderers of one
	// specification need neither (the dither is the same every frame).
	inline SceneRendererSpecification ExactSpecification()
	{
		SceneRendererSpecification specification;
		specification.TextureStreaming = false;
		specification.DitherOutput = false;
		return specification;
	}

	// Plain output: no tone curve, no vignette, no bloom, ambient occlusion (nor its multi-bounce, which applies to materials'
	// occlusion too) or anti-aliasing, so unlit colors come out unchanged (up to the output's dither: renderers of exact
	// colors also take ExactSpecification).
	inline PostProcessComponent& AddNeutralPostProcess(Scene& scene)
	{
		PostProcessComponent& postProcess = scene.CreateEntity("PostProcess").AddComponent<PostProcessComponent>();
		postProcess.Tonemapper = TonemapOperator::None;
		postProcess.AutoExposure = false;
		postProcess.Exposure = 0.0f;
		// Tests that turn automatic exposure on meter as 0.6.0 did: every pixel alike, one speed both ways, no key.
		postProcess.AutoExposureMetering = ExposureMetering::Average;
		postProcess.AutoExposureLightSpeed = postProcess.AutoExposureSpeed;
		postProcess.AutoExposureKey = 0.0f;
		postProcess.Vignette = 0.0f;
		postProcess.Bloom = false;
		postProcess.AmbientOcclusion = false;
		postProcess.AmbientOcclusionMultiBounce = false;
		postProcess.AntiAliasing = false;
		return postProcess;
	}

	// The neutral post-processing (exact colors) with temporal anti-aliasing of the given look.
	inline PostProcessComponent& AddTemporalPostProcess(Scene& scene, TemporalAntiAliasingPreset preset)
	{
		PostProcessComponent& postProcess = AddNeutralPostProcess(scene);
		postProcess.AntiAliasing = true;
		postProcess.AntiAliasingMethod = AntiAliasingMode::TAA;
		postProcess.TAAPreset = preset;
		return postProcess;
	}

	// The scene's PostProcess component (the first).
	inline PostProcessComponent& GetPostProcess(Scene& scene)
	{
		auto view = scene.GetRegistry().view<PostProcessComponent>();
		REQUIRE(view.begin() != view.end());
		return scene.GetRegistry().get<PostProcessComponent>(view.front());
	}

	inline Entity AddMesh(Scene& scene, AssetHandle mesh, AssetHandle material, const glm::vec3& position, const std::string& name)
	{
		Entity entity = scene.CreateEntity(name);
		entity.GetComponent<TransformComponent>().Translation = position;
		MeshRendererComponent& renderer = entity.AddComponent<MeshRendererComponent>();
		renderer.Mesh = mesh;
		renderer.Material = material;
		return entity;
	}

	// Mesh renderers of `mesh`, a mesh of `parts` submeshes (CreateCubeOfParts), at `position`, `scale` times its size and
	// casting no shadows: more than a scene's GPU copy takes in two frames (SceneRendererSpecification::NewInstanceBytesPerFrame),
	// so some of the scene's new mesh renderers reach the GPU only three or more frames later.
	inline std::vector<Entity> AddUploadBacklog(Scene& scene, AssetHandle mesh, uint32_t parts, const glm::vec3& position, float scale = 1.0f)
	{
		const uint64_t proxyBytes = sizeof(RenderData::GPUProxy) + static_cast<uint64_t>(parts) * sizeof(RenderData::InstanceData);
		const uint64_t count = 2 * SceneRendererSpecification {}.NewInstanceBytesPerFrame / proxyBytes + 1;
		std::vector<Entity> entities;
		for (uint64_t index = 0; index < count; index++)
		{
			entities.push_back(AddMesh(scene, mesh, UUID::Null(), position, "Backlog"));
			entities.back().GetComponent<TransformComponent>().Scale = glm::vec3(scale);
			entities.back().GetComponent<MeshRendererComponent>().CastShadows = false;
		}
		return entities;
	}

	// Mesh renderers of `mesh`, a mesh of `parts` submeshes (CreateCubeOfParts), on a 4 x 2 x 4 m grid around `center`, small and
	// casting no shadows: enough that global illumination's voxelizer passes its per-frame limit of work items in its finest
	// level alone (RenderData::c_GIMaxWorkItems; a submesh, of which it takes a mesh's first c_VoxelItemMaxSubmesh + 1, is an
	// item in each region of each voxel level it reaches), so its first frame with them leaves work for later ones even without
	// a triangle budget (the capture renderer's); High's four levels take a few frames. `center` lies within about 3 m of the camera
	// on each axis (level 0 holds the grid). Spread out, so the regions halved to fit a frame part them.
	inline std::vector<Entity> AddVoxelizerBacklog(Scene& scene, AssetHandle mesh, uint32_t parts, const glm::vec3& center)
	{
		REQUIRE(parts > 0);
		const uint32_t voxelized = std::min(parts, RenderData::c_VoxelItemMaxSubmesh + 1);
		const uint32_t count = RenderData::c_GIMaxWorkItems / voxelized + 1;
		const uint32_t side = static_cast<uint32_t>(std::ceil(std::cbrt(static_cast<double>(count))));
		std::vector<Entity> entities;
		for (uint32_t index = 0; index < count; index++)
		{
			const glm::vec3 cell(static_cast<float>(index % side), static_cast<float>((index / side) % side), static_cast<float>(index / (side * side)));
			const glm::vec3 position = center + (cell / static_cast<float>(side - 1) - 0.5f) * glm::vec3(4.0f, 2.0f, 4.0f);
			entities.push_back(AddMesh(scene, mesh, UUID::Null(), position, "Voxel backlog"));
			entities.back().GetComponent<TransformComponent>().Scale = glm::vec3(0.2f);
			entities.back().GetComponent<MeshRendererComponent>().CastShadows = false;
		}
		return entities;
	}

	// A directional light travelling along `direction`.
	inline Entity AddSun(Scene& scene, const glm::vec3& direction, float intensity, bool castShadows = true)
	{
		Entity sun = scene.CreateEntity("Sun");
		sun.GetComponent<TransformComponent>().Rotation = Math::LookRotation(direction);
		DirectionalLightComponent& light = sun.AddComponent<DirectionalLightComponent>();
		light.Intensity = intensity;
		light.CastShadows = castShadows;
		return sun;
	}

	inline ReadbackImage RenderToImage(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options)
	{
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetOutputTexture(), image));
		REQUIRE(image.Width == renderer.GetViewportSize().x);
		return image;
	}

	inline ReadbackImage RenderToImage(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera)
	{
		return RenderToImage(renderer, scene, camera, SceneRenderOptions {});
	}

	// What a renderer's latest frame drew, whichever path drew it (SceneRendererStats::GPUDriven): the CPU path's
	// statistics, or the GPU's counts of that frame (waited for) with what the CPU drew itself (transparent surfaces) added.
	struct DrawnCounts
	{
		uint32_t Instances = 0;     // View instances
		uint32_t Draws = 0;         // Instanced draws of the view (batches, or the GPU's draws with instances)
		uint64_t Triangles = 0;
		std::array<uint32_t, SceneRendererStats::c_LODStatCount> InstancesPerLOD = {};
		uint32_t SkinnedInstances = 0;
		uint32_t ShadowCasters = 0; // Instances drawn into cascades, summed over cascades
		uint32_t ShadowDraws = 0;
		uint32_t SubTexelCasters = 0;
		uint32_t VisibleProxies = 0; // Mesh renderers in the view frustum (also those too small to draw)
		uint32_t LocalShadowCasters = 0; // Instances drawn into point and spot lights' shadow views, summed over views
		uint32_t LocalShadowDraws = 0;
	};

	inline DrawnCounts GetDrawnCounts(SceneRenderer& renderer)
	{
		const SceneRendererStats stats = renderer.GetStats();
		DrawnCounts counts;
		counts.Instances = stats.Instances;
		counts.Draws = stats.DrawCalls;
		counts.Triangles = stats.Triangles;
		counts.InstancesPerLOD = stats.InstancesPerLOD;
		counts.SkinnedInstances = stats.SkinnedInstances;
		counts.ShadowCasters = stats.ShadowCasters;
		counts.ShadowDraws = stats.ShadowDrawCalls;
		counts.SubTexelCasters = stats.SubTexelCasters;
		counts.VisibleProxies = stats.VisibleProxies;
		counts.LocalShadowCasters = stats.LocalShadowCasters;
		counts.LocalShadowDraws = stats.LocalShadowDrawCalls;
		if (!stats.GPUDriven)
			return counts;
		renderer.ResolveGPUStats(true);
		const SceneRendererGPUStats& gpu = renderer.GetGPUStats();
		REQUIRE(gpu.HasCounters);
		REQUIRE(gpu.CountersRender == renderer.GetRenderCount());
		CHECK(gpu.Overflow == 0);
		counts.Instances += gpu.Instances;
		counts.Draws += gpu.Draws;
		counts.Triangles += gpu.Triangles;
		for (size_t lod = 0; lod < counts.InstancesPerLOD.size(); lod++)
			counts.InstancesPerLOD[lod] += gpu.InstancesPerLOD[lod];
		counts.SkinnedInstances += gpu.SkinnedInstances;
		counts.ShadowCasters = gpu.ShadowInstances;
		counts.ShadowDraws = gpu.ShadowDraws;
		counts.SubTexelCasters = gpu.SubTexelCasters;
		counts.LocalShadowCasters = gpu.LocalShadowInstances;
		counts.LocalShadowDraws = gpu.LocalShadowDraws;
		// The GPU counts every drawable proxy in view (a feedback frame's CPU looked at some of them only).
		counts.VisibleProxies = gpu.VisibleProxies + gpu.SizeCulledProxies;
		return counts;
	}

	// A point light entity at `position`.
	inline Entity AddPointLight(Scene& scene, const glm::vec3& position, const glm::vec3& color, float intensity, float range)
	{
		Entity lamp = scene.CreateEntity("Lamp");
		lamp.GetComponent<TransformComponent>().Translation = position;
		PointLightComponent& light = lamp.AddComponent<PointLightComponent>();
		light.Color = color;
		light.Intensity = intensity;
		light.Range = range;
		return lamp;
	}

	// The lights the renderer's latest frame drew, culled and dropped (the GPU-driven path counts its point and spot lights on
	// the GPU, frames later: waits for that frame's counts).
	struct LightCounts
	{
		uint32_t Lights = 0;        // The directional light plus the point, spot and rect lights in view
		uint32_t CulledLights = 0;  // Point, spot and rect lights outside the view
		uint32_t DroppedLights = 0; // Beyond SceneRendererSpecification::MaxLights (the CPU path's cap)
		uint32_t AreaLights = 0;    // Of Lights, the rect lights
	};

	inline LightCounts GetLightCounts(SceneRenderer& renderer)
	{
		SceneRendererStats stats = renderer.GetStats();
		if (stats.GPUDriven)
		{
			renderer.ResolveGPUStats(true);
			const SceneRendererGPUStats& gpu = renderer.GetGPUStats();
			REQUIRE(gpu.HasCounters);
			REQUIRE(gpu.CountersRender == renderer.GetRenderCount());
			stats = AddGPUCounts(stats, gpu);
		}
		return LightCounts { stats.Lights, stats.CulledLights, stats.DroppedLights, stats.AreaLights };
	}

	inline MaterialProperties UnlitColor(const glm::vec4& color)
	{
		MaterialProperties properties;
		properties.BaseColor = color;
		properties.Unlit = true;
		return properties;
	}

	// An unlit surface of the given (HDR) luminance.
	inline MaterialProperties Emitting(float luminance)
	{
		MaterialProperties properties = UnlitColor({ 0.0f, 0.0f, 0.0f, 1.0f });
		properties.EmissiveColor = glm::vec3(1.0f);
		properties.EmissiveIntensity = luminance;
		return properties;
	}

	inline glm::uvec2 ProjectToPixel(const SceneCamera& camera, const glm::vec3& point, uint32_t width, uint32_t height)
	{
		const glm::vec4 clip = camera.Projection * camera.View * glm::vec4(point, 1.0f);
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		return glm::uvec2(static_cast<uint32_t>((ndc.x * 0.5f + 0.5f) * static_cast<float>(width)),
			static_cast<uint32_t>((0.5f - ndc.y * 0.5f) * static_cast<float>(height)));
	}

	inline glm::uvec2 ProjectToPixel(const SceneCamera& camera, const glm::vec3& point, uint32_t size)
	{
		return ProjectToPixel(camera, point, size, size);
	}

	// The pixel a point projects to as ProjectToPixel finds it, or nothing where the point lies behind the camera or outside the
	// image: ProjectToPixel converts a coordinate left of or above the image to an unsigned integer, which is undefined.
	inline std::optional<glm::uvec2> FindPixel(const SceneCamera& camera, const glm::vec3& point, uint32_t width, uint32_t height)
	{
		const glm::vec4 clip = camera.Projection * camera.View * glm::vec4(point, 1.0f);
		if (!(clip.w > 0.0f))
			return std::nullopt;
		const glm::vec2 ndc = glm::vec2(clip) / clip.w;
		const float x = (ndc.x * 0.5f + 0.5f) * static_cast<float>(width);
		const float y = (0.5f - ndc.y * 0.5f) * static_cast<float>(height);
		if (!(x >= 0.0f && x < static_cast<float>(width) && y >= 0.0f && y < static_cast<float>(height)))
			return std::nullopt;
		return glm::uvec2(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
	}

	inline int Red(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		REQUIRE(x < image.Width);
		REQUIRE(y < image.Height);
		return static_cast<int>(GetPixelRGBA8(image, x, y).r);
	}

	inline int Red(const ReadbackImage& image, const glm::uvec2& pixel)
	{
		return Red(image, pixel.x, pixel.y);
	}

	// Largest per-channel difference between two RGBA8 images of the same size.
	inline int MaxDifference(const ReadbackImage& a, const ReadbackImage& b)
	{
		REQUIRE(a.Width == b.Width);
		REQUIRE(a.Height == b.Height);
		REQUIRE(a.Pixels.size() == b.Pixels.size());
		int difference = 0;
		for (size_t index = 0; index < a.Pixels.size(); index++)
			difference = std::max(difference, std::abs(static_cast<int>(a.Pixels[index]) - static_cast<int>(b.Pixels[index])));
		return difference;
	}

	inline glm::vec4 ReadHalfTexel(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		// One comparison, not two assertions: cases read millions of texels, and in Debug doctest took most of that time.
		if (x >= image.Width || y >= image.Height)
			FAIL("texel (" << x << ", " << y << ") is outside the picture of " << image.Width << " x " << image.Height);
		uint16_t texel[4];
		std::memcpy(texel, image.Pixels.data() + (static_cast<size_t>(y) * image.Width + x) * image.BytesPerPixel, sizeof(texel));
		return glm::vec4(glm::unpackHalf1x16(texel[0]), glm::unpackHalf1x16(texel[1]), glm::unpackHalf1x16(texel[2]), glm::unpackHalf1x16(texel[3]));
	}

	inline float ReadFloatTexel(const ReadbackImage& image, const glm::uvec2& pixel)
	{
		REQUIRE(pixel.x < image.Width);
		REQUIRE(pixel.y < image.Height);
		float value = 0.0f;
		std::memcpy(&value, image.Pixels.data() + (static_cast<size_t>(pixel.y) * image.Width + pixel.x) * sizeof(float), sizeof(float));
		return value;
	}

	// A texel of the renderer's ambient occlusion (SceneRenderer::GetAmbientOcclusionTexture): R16_FLOAT where the device
	// stores half-precision images, R32_FLOAT otherwise.
	inline float ReadOcclusionTexel(const ReadbackImage& image, const glm::uvec2& pixel)
	{
		REQUIRE((image.Format == nvrhi::Format::R16_FLOAT || image.Format == nvrhi::Format::R32_FLOAT));
		if (image.Format == nvrhi::Format::R32_FLOAT)
			return ReadFloatTexel(image, pixel);
		REQUIRE(pixel.x < image.Width);
		REQUIRE(pixel.y < image.Height);
		uint16_t value = 0;
		std::memcpy(&value, image.Pixels.data() + (static_cast<size_t>(pixel.y) * image.Width + pixel.x) * sizeof(uint16_t), sizeof(uint16_t));
		return glm::unpackHalf1x16(value);
	}

	// Equirectangular HDR texture: `top` above the horizon, `bottom` below it.
	inline Ref<Texture> CreateEnvironmentTexture(const glm::vec3& top, const glm::vec3& bottom)
	{
		TextureMip level0;
		level0.Width = 64;
		level0.Height = 32;
		level0.Data.resize(64 * 32 * 8);
		for (uint32_t y = 0; y < 32; y++)
		{
			const glm::vec3 color = y < 16 ? top : bottom;
			for (uint32_t x = 0; x < 64; x++)
			{
				const uint16_t texel[4] = { glm::packHalf1x16(color.r), glm::packHalf1x16(color.g), glm::packHalf1x16(color.b), glm::packHalf1x16(1.0f) };
				std::memcpy(level0.Data.data() + (static_cast<size_t>(y) * 64 + x) * sizeof(texel), texel, sizeof(texel));
			}
		}
		std::vector<TextureMip> mips = { level0 };
		REQUIRE(TextureUtils::GenerateMips(mips, TextureFormat::RGBA16F, false));
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA16F;
		specification.Wrap = TextureWrap::Clamp;
		Ref<Texture> texture = Texture::Create(specification, std::move(mips));
		REQUIRE(texture);
		return texture;
	}

	// A room's baked light by place (ReflectionProbeComponent::RoomLight; its layout: IBL/RoomLight.comp.slang) of light(place, axis),
	// the irradiance over pi at a place of the box (-1 to 1 along each axis) facing the way `axis` counts (+X, -X, +Y, -Y, +Z, -Z).
	template<typename TLight>
	Ref<Texture> CreateRoomLight(const TLight& light)
	{
		const glm::uvec3 grid = RenderData::c_RoomLightGrid;
		TextureMip level;
		level.Width = RenderData::c_RoomLightWidth;
		level.Height = RenderData::c_RoomLightHeight;
		level.Data.resize(static_cast<size_t>(level.Width) * level.Height * 8);
		for (uint32_t row = 0; row < level.Height; row++)
		{
			for (uint32_t column = 0; column < level.Width; column++)
			{
				const glm::uvec3 cell(column % grid.x, row % grid.y, row / grid.y);
				const glm::vec3 place = cell.z == grid.z ? glm::vec3(0.0f) : (glm::vec3(cell) + 0.5f) / glm::vec3(grid) * 2.0f - 1.0f;
				const glm::vec3 value = light(place, column / grid.x);
				const uint16_t half[4] = { glm::packHalf1x16(value.r), glm::packHalf1x16(value.g), glm::packHalf1x16(value.b), glm::packHalf1x16(1.0f) };
				std::memcpy(level.Data.data() + (static_cast<size_t>(row) * level.Width + column) * sizeof(half), half, sizeof(half));
			}
		}
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA16F;
		specification.Wrap = TextureWrap::Clamp;
		specification.DebugName = "RoomLight";
		std::vector<TextureMip> levels;
		levels.push_back(std::move(level));
		Ref<Texture> texture = Texture::Create(specification, std::move(levels));
		REQUIRE(texture);
		return texture;
	}

	// Has a loaded scene prepared as the program that loads it does, call after call until everything is there: `prepare` answers
	// for what will draw it (SceneRenderer::PreparePipelines, or what calls it) and runs what a frame of the program would.
	template<typename Prepare>
	void PrepareLoadedScene(Scene& scene, const Prepare& prepare)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
		bool ready = false;
		while (!ready && std::chrono::steady_clock::now() < deadline)
		{
			SceneWorkBudget budget = SceneWorkBudget::ForFrame(scene.GetSettings());
			const bool complete = RenderScene::PrepareLoadedScene(scene, budget);
			ready = prepare() && complete;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		REQUIRE(ready);
	}

	// The pipelines the main thread waited for since there were `count` of them (PipelineCache::GetWaits), as one text: empty where a
	// scene was prepared for all its frames drew.
	inline std::string DescribeWaitsSince(size_t count)
	{
		std::string names;
		const std::vector<std::string>& waits = Renderer::GetPipelines().GetWaits();
		for (size_t index = count; index < waits.size(); index++)
			names += (names.empty() ? "" : ", ") + waits[index];
		return names;
	}

}
