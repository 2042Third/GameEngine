#pragma once

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/PlanarReflectionOrder.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

// Helpers of the tests that draw mirrors (GPU.SceneRenderer.PlanarReflections).
namespace Strata::Tests
{

	// A renderer that draws `planes` mirrors at the view's own size, all in its first frame.
	inline SceneRendererSpecification MirrorSpecification(uint32_t planes = 1)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.MaxPlanarReflections = planes;
		specification.PlanarReflectionScale = 1.0f;
		specification.Quality.PlanarReflections = PlanarReflectionsLevel::TwoFull;
		specification.SpreadLightingUpdates = false;
		specification.FadeLevelsOfDetail = false;
		return specification;
	}

	inline Entity AddMirror(Scene& scene, const glm::vec3& position, const glm::quat& rotation, const glm::vec2& size)
	{
		Entity mirror = scene.CreateEntity("Mirror");
		TransformComponent& transform = mirror.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = rotation;
		mirror.AddComponent<PlanarReflectionComponent>().Size = size;
		return mirror;
	}

	inline void SetMaterial(Entity entity, AssetHandle material)
	{
		entity.GetComponent<MeshRendererComponent>().Material = material;
		entity.MarkModified<MeshRendererComponent>();
	}

	inline const PlanarReflection& FindReflection(const SceneRenderer& renderer, Entity mirror)
	{
		for (const PlanarReflection& reflection : renderer.GetPlanarReflections())
		{
			if (reflection.Entity == mirror.GetHandle())
				return reflection;
		}
		FAIL("the renderer has no record of the mirror");
		return renderer.GetPlanarReflections().front();
	}

	inline ReadbackImage ReadColor(nvrhi::ITexture* texture)
	{
		ReadbackImage image;
		REQUIRE(texture);
		REQUIRE(Renderer::ReadTexture(texture, image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		return image;
	}

	// The 8-bit code a display shows of a channel at an exposure of 1.
	inline int GetCode(float value)
	{
		const float clamped = std::clamp(value, 0.0f, 1.0f);
		const float encoded = clamped <= 0.0031308f ? clamped * 12.92f : 1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f;
		return static_cast<int>(std::lround(encoded * 255.0f));
	}

	// The largest difference of two HDR images in codes, how many codes the brighter image spans, and the largest difference above
	// what a code holds, as a share of the brighter value.
	struct ImageDifference
	{
		int Codes = 0;
		int Brightest = 0;
		float Relative = 0.0f;
	};
	inline ImageDifference Compare(const ReadbackImage& a, const ReadbackImage& b)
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
				REQUIRE(std::isfinite(first.x + first.y + first.z));
				REQUIRE(std::isfinite(second.x + second.y + second.z));
				for (int channel = 0; channel < 3; channel++)
				{
					difference.Codes = std::max(difference.Codes, std::abs(GetCode(first[channel]) - GetCode(second[channel])));
					difference.Brightest = std::max(difference.Brightest, GetCode(first[channel]));
					const float larger = std::max(first[channel], second[channel]);
					if (larger > 1.0f)
						difference.Relative = std::max(difference.Relative, std::abs(first[channel] - second[channel]) / larger);
				}
			}
		}
		return difference;
	}

	// What a mirror can show, placed on its shown side in its own axes (`frame`: the mirror's position and rotation): cubes of every
	// kind of material (glass and its copy of the image too), one mirrored by its scale, one with uneven scale, a posed skinned tube, a
	// sun with shadows, a lamp, a rect light and, where `decal`, a decal on one of the cubes.
	// Returns what stands behind the mirror and must not show.
	inline std::vector<Entity> FillMirrorScene(SceneTestAssets& assets, Scene& scene, TestSkinningPoses& poses, const glm::vec3& position, const glm::quat& rotation,
		bool decal = true)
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
		surface.BaseColor = glm::vec4(0.9f, 0.95f, 1.0f, 1.0f);
		surface.Roughness = 0.1f;
		surface.Transmission = 0.8f;
		place(BuiltinAssets::CubeMesh, assets.AddMaterial(surface), glm::vec3(-0.9f, 0.5f, 0.8f), glm::vec3(0.4f), "Glass");
		surface.Transmission = 0.0f;
		surface.Roughness = 0.8f;
		if (decal)
		{
			MaterialProperties paint;
			paint.BaseColor = glm::vec4(0.1f, 0.2f, 0.9f, 1.0f);
			Entity stain = scene.CreateEntity("Stain");
			TransformComponent& transform = stain.GetComponent<TransformComponent>();
			transform.Translation = position + rotation * glm::vec3(-1.2f, 0.6f, -0.8f);
			transform.Rotation = rotation;
			DecalComponent& component = stain.AddComponent<DecalComponent>();
			component.Material = assets.AddMaterial(paint);
			component.Size = glm::vec3(0.7f, 1.4f, 0.4f);
			component.NormalFade = 89.0f; // It paints the cube's sides too, which the mirror sees
		}
		surface.BaseColor = glm::vec4(0.8f, 0.6f, 0.8f, 1.0f);
		const AssetHandle tube = assets.Add(CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 0.5f, .Radius = 0.15f }), "Tube");
		Entity arm = place(tube, assets.AddMaterial(surface), glm::vec3(-0.2f, 0.1f, 1.2f), glm::vec3(1.0f), "Arm");
		arm.AddComponent<SkinComponent>().Animator = arm.GetComponent<IDComponent>().ID;
		poses.Poses[arm.GetHandle()] = BentChain(3, 1, 0.5f);
		REQUIRE(scene.RegisterService<ISkinningPoses>(poses));

		Entity lamp = AddPointLight(scene, position + rotation * glm::vec3(0.5f, 1.5f, 0.8f), glm::vec3(1.0f, 0.8f, 0.6f), 6.0f, 6.0f);
		REQUIRE(lamp);
		Entity panel = scene.CreateEntity("Panel");
		panel.GetComponent<TransformComponent>().Translation = position + rotation * glm::vec3(1.6f, 0.4f, 1.4f);
		panel.GetComponent<TransformComponent>().Rotation = rotation * glm::angleAxis(glm::radians(60.0f), glm::vec3(1.0f, 0.0f, 0.0f)); // Up and to the back
		RectLightComponent& rect = panel.AddComponent<RectLightComponent>();
		rect.Intensity = 8.0f;
		rect.Width = 0.6f;
		rect.Height = 0.4f;
		rect.Range = 5.0f;

		// Behind the mirror: bright walls the mirrored camera looks straight through.
		const AssetHandle glowing = assets.AddMaterial(UnlitColor(glm::vec4(1.0f)));
		std::vector<Entity> hidden = { place(BuiltinAssets::CubeMesh, glowing, glm::vec3(0.0f, -0.6f, 0.0f), glm::vec3(6.0f, 1.0f, 6.0f), "Behind"),
			place(BuiltinAssets::CubeMesh, glowing, glm::vec3(0.0f, -2.5f, 0.0f), glm::vec3(1.0f), "Farther behind") };
		for (Entity entity : hidden)
			entity.GetComponent<MeshRendererComponent>().CastShadows = false;
		return hidden;
	}

	// The picture a view of its own gives of what a drawn plane saw.
	inline ReadbackImage RenderDirect(const SceneRendererSpecification& view, Scene& scene, const PlanarReflection& reflection, SceneRenderOptions options)
	{
		SceneRenderer direct(SceneRendererSpecification::ForReflection(view));
		direct.SetViewportSize(reflection.Size.x, reflection.Size.y);
		options.HDROutput = true;
		options.ClipPlane = SceneClipPlane { .Point = reflection.Plane.Center + glm::dvec3(reflection.Plane.Normal) * PlanarReflectionOrder::GetClipOffset(reflection.Plane),
			.Normal = reflection.Plane.Normal };
		options.LightSources = false;
		REQUIRE(direct.Render(scene, reflection.Camera, nullptr, options));
		return ReadColor(direct.GetHDRTexture());
	}

	// A surface that reflects everything unchanged.
	inline MaterialProperties PerfectMirror()
	{
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(1.0f);
		properties.Metallic = 1.0f;
		properties.Roughness = 0.0f;
		return properties;
	}

	// A flat perfect mirror for a plane to lie on.
	inline Entity AddMirrorSurface(SceneTestAssets& assets, Scene& scene, const glm::vec3& position, const glm::quat& rotation, const glm::vec2& size)
	{
		Entity surface = AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(PerfectMirror()), position, "Surface");
		TransformComponent& transform = surface.GetComponent<TransformComponent>();
		transform.Rotation = rotation;
		transform.Scale = glm::vec3(size.x, 1.0f, size.y);
		surface.GetComponent<MeshRendererComponent>().CastShadows = false;
		return surface;
	}

	// The pixels in which the renderer's latest frame shows an entity with nothing blended over it.
	inline std::vector<glm::uvec2> FindPixels(SceneRenderer& renderer, Entity entity)
	{
		ReadbackImage ids;
		REQUIRE(Renderer::ReadTexture(renderer.GetEntityIDTexture(), ids));
		REQUIRE(ids.BytesPerPixel == sizeof(uint32_t));
		const ReadbackImage color = ReadColor(renderer.GetHDRTexture());
		std::vector<glm::uvec2> pixels;
		for (uint32_t y = 0; y < ids.Height; y++)
		{
			for (uint32_t x = 0; x < ids.Width; x++)
			{
				uint32_t id = 0;
				std::memcpy(&id, ids.Pixels.data() + (static_cast<size_t>(y) * ids.Width + x) * sizeof(id), sizeof(id));
				if (id == static_cast<uint32_t>(entity.GetHandle()) + 1 && ReadHalfTexel(color, x, y).w == 1.0f)
					pixels.emplace_back(x, y);
			}
		}
		return pixels;
	}

	inline bool SkipWithoutClipDistances(GPUContext& gpu)
	{
		if (gpu.GetDevice().GetInfo().SupportsClipDistance)
			return false;
		MESSAGE("skipped: the device has no clip distances");
		return true;
	}

	// Where a pixel of a camera's picture lies in the world by its depth (scenes near the origin).
	inline glm::vec3 GetWorldPosition(const SceneCamera& camera, const glm::uvec2& pixel, const glm::uvec2& size, float depth)
	{
		const glm::vec2 uv = (glm::vec2(pixel) + 0.5f) / glm::vec2(size);
		const glm::vec4 position = glm::inverse(camera.Projection * camera.View) * glm::vec4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f);
		return glm::vec3(position) / position.w;
	}

}
