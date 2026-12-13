#include "Renderer/SceneRendererTestUtils.h"

#include "Strata/Renderer/RendererComponents.h"

#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <vector>

// Decals (DecalComponent; Include/Decals.slang): a material projected onto the opaque, lit surfaces inside a box, laid over
// their base color, normal, roughness, metallic, occlusion and emission as its switches say, faded by its opacity, the surface's
// angle, the box's faces and the distance, higher sort orders on top; both draw paths draw them alike, far from the origin as at
// it, and a frame without decals in view is drawn by the shaders of before them.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 64;
	constexpr float c_ViewHeight = 8.0f; // Meters the front view shows: 8 pixels per meter
	const glm::vec3 c_WallColor = glm::vec3(0.5f);
	const glm::vec4 c_RedDecal = glm::vec4(0.8f, 0.1f, 0.1f, 1.0f);
	const glm::vec4 c_GreenDecal = glm::vec4(0.1f, 0.6f, 0.1f, 1.0f);

	// A lit material of one color.
	AssetHandle AddColorMaterial(SceneTestAssets& assets, const glm::vec4& color)
	{
		MaterialProperties properties;
		properties.BaseColor = color;
		return assets.AddMaterial(properties);
	}

	// A wall facing +Z whose front face lies in the plane z = offset.z: an 8 x 8 m box 1 m deep.
	Entity AddWall(Scene& scene, AssetHandle material, const glm::vec3& offset = glm::vec3(0.0f))
	{
		Entity wall = AddMesh(scene, BuiltinAssets::CubeMesh, material, offset + glm::vec3(0.0f, 0.0f, -0.5f), "Wall");
		wall.GetComponent<TransformComponent>().Scale = glm::vec3(8.0f, 8.0f, 1.0f);
		wall.MarkModified<TransformComponent>();
		return wall;
	}

	// A decal projecting along -Z onto the wall (its -Y axis turned to -Z): its texture's u along +X, the image's top up.
	Entity AddDecal(Scene& scene, AssetHandle material, const glm::vec3& position, const glm::vec3& size = glm::vec3(2.0f, 1.0f, 2.0f))
	{
		Entity entity = scene.CreateEntity("Decal");
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = position;
		transform.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		DecalComponent& decal = entity.AddComponent<DecalComponent>();
		decal.Material = material;
		decal.Size = size;
		return entity;
	}

	void EditDecal(Entity entity, const std::function<void(DecalComponent&)>& edit)
	{
		edit(entity.GetComponent<DecalComponent>());
		entity.MarkModified<DecalComponent>();
	}

	// The camera at +Z looking at the wall, c_ViewHeight meters in view.
	SceneCamera FrontView(const glm::vec3& offset = glm::vec3(0.0f))
	{
		return OrthographicLookAt(offset + glm::vec3(0.0f, 0.0f, 10.0f), offset, c_ViewHeight);
	}

	glm::uvec2 FrontPixel(float x, float y)
	{
		const float pixelsPerMeter = static_cast<float>(c_Size) / c_ViewHeight;
		return glm::uvec2(static_cast<uint32_t>(c_Size * 0.5f + x * pixelsPerMeter), static_cast<uint32_t>(c_Size * 0.5f - y * pixelsPerMeter));
	}

	struct Frame
	{
		ReadbackImage Image;
		SceneRendererStats Stats;
	};

	// The frames a renderer draws a still scene with before its image is taken (the GPU-driven path draws from its history).
	Frame Render(Scene& scene, const SceneCamera& camera, GPUDrivenMode mode, SceneLightingView view = SceneLightingView::Albedo)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.GPUDriven = mode;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		SceneRenderOptions options;
		options.LightingView = view;
		Frame frame;
		for (int index = 0; index < 3; index++)
			frame.Image = RenderToImage(renderer, scene, camera, options);
		frame.Stats = renderer.GetStats();
		CHECK(frame.Stats.GPUDriven == (mode == GPUDrivenMode::Auto));
		return frame;
	}

	glm::ivec3 PixelAt(const ReadbackImage& image, const glm::uvec2& pixel)
	{
		const glm::u8vec4 value = GetPixelRGBA8(image, pixel.x, pixel.y);
		return glm::ivec3(value.r, value.g, value.b);
	}

	int Largest(const glm::ivec3& value)
	{
		return std::max(std::abs(value.x), std::max(std::abs(value.y), std::abs(value.z)));
	}

	// How far a pixel lies from the wall's color toward the red decal's, by its green channel (0: the wall, 1: the decal).
	float RedShare(const glm::ivec3& wall, const glm::ivec3& red, const glm::ivec3& pixel)
	{
		return static_cast<float>(wall.g - pixel.g) / static_cast<float>(std::max(wall.g - red.g, 1));
	}

	bool IsRed(const glm::ivec3& pixel)
	{
		return pixel.r > pixel.g + 60 && pixel.r > pixel.b + 60;
	}

	bool IsGreen(const glm::ivec3& pixel)
	{
		return pixel.g > pixel.r + 60 && pixel.g > pixel.b + 60;
	}

	bool IsGray(const glm::ivec3& pixel)
	{
		return std::abs(pixel.r - pixel.g) <= 2 && std::abs(pixel.g - pixel.b) <= 2 && pixel.g > 60;
	}

	// The share of pixels whose every channel lies within `tolerance` of the reference's.
	double MatchingShare(const ReadbackImage& reference, const ReadbackImage& image, int tolerance)
	{
		REQUIRE(reference.Pixels.size() == image.Pixels.size());
		size_t matching = 0;
		const size_t pixels = reference.Pixels.size() / 4;
		for (size_t pixel = 0; pixel < pixels; pixel++)
		{
			bool close = true;
			for (size_t channel = 0; channel < 3; channel++)
				close = close && std::abs(int(reference.Pixels[pixel * 4 + channel]) - int(image.Pixels[pixel * 4 + channel])) <= tolerance;
			matching += close ? 1u : 0u;
		}
		return static_cast<double>(matching) / static_cast<double>(pixels);
	}

	constexpr GPUDrivenMode c_Paths[] = { GPUDrivenMode::Auto, GPUDrivenMode::Off };

}

TEST_SUITE("GPU.SceneRenderer.Decals")
{
	TEST_CASE("A decal lays its texture upright inside its box and leaves the rest of the surface as it was, on both draw paths alike")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		// Four texels, sampled nearest: red top left, green top right, blue bottom left, gray bottom right.
		std::vector<uint8_t> pixels;
		AppendPixel(pixels, 200, 20, 20, 255);
		AppendPixel(pixels, 20, 200, 20, 255);
		AppendPixel(pixels, 20, 20, 200, 255);
		AppendPixel(pixels, 150, 150, 150, 255);
		MaterialProperties quadrants;
		quadrants.BaseColorMap = assets.AddTexture(2, 2, pixels, TextureFormat::RGBA8);
		const AssetHandle decalMaterial = assets.AddMaterial(quadrants);
		const AssetHandle wallMaterial = AddColorMaterial(assets, glm::vec4(c_WallColor, 1.0f));

		Scene scene;
		AddNeutralPostProcess(scene);
		Entity wall = AddWall(scene, wallMaterial);
		Entity decal = AddDecal(scene, decalMaterial, glm::vec3(0.0f));
		const SceneCamera camera = FrontView();
		std::optional<ReadbackImage> firstPath;
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			const Frame frame = Render(scene, camera, mode);
			CHECK(frame.Stats.Decals == 1);
			CHECK(frame.Stats.DecalShading);
			const ReadbackImage& image = frame.Image;
			const glm::ivec3 topLeft = PixelAt(image, FrontPixel(-0.5f, 0.5f));
			const glm::ivec3 topRight = PixelAt(image, FrontPixel(0.5f, 0.5f));
			const glm::ivec3 bottomLeft = PixelAt(image, FrontPixel(-0.5f, -0.5f));
			CHECK(IsRed(topLeft));
			CHECK(IsGreen(topRight));
			CHECK(bottomLeft.b > bottomLeft.r + 60);
			CHECK(IsGray(PixelAt(image, FrontPixel(0.5f, -0.5f))));
			// Outside the box (2 x 2 m around the origin) the wall shows its own color, as in its far corner.
			const glm::ivec3 wallColor = PixelAt(image, FrontPixel(3.5f, 3.5f));
			CHECK(IsGray(wallColor));
			for (const glm::vec2 outside : { glm::vec2(-1.5f, 0.0f), glm::vec2(1.5f, 0.0f), glm::vec2(0.0f, 1.5f), glm::vec2(0.0f, -1.5f) })
				CHECK(PixelAt(image, FrontPixel(outside.x, outside.y)) == wallColor);
			if (firstPath)
				CHECK(MaxDifference(*firstPath, image) == 0); // Both draw paths take one list of decals and shade alike
			else
				firstPath = image;
		}

		// A mirrored wall takes the decal as it is (the decal's frame is its own).
		wall.GetComponent<TransformComponent>().Scale.x = -8.0f;
		wall.MarkModified<TransformComponent>();
		const Frame mirroredWall = Render(scene, camera, GPUDrivenMode::Auto);
		CHECK(MaxDifference(*firstPath, mirroredWall.Image) == 0);
		wall.GetComponent<TransformComponent>().Scale.x = 8.0f;
		wall.MarkModified<TransformComponent>();
		// A decal mirrored along X shows its image unmirrored (the mirror is taken back off its X axis, as box projections do).
		decal.GetComponent<TransformComponent>().Scale.x = -1.0f;
		decal.MarkModified<TransformComponent>();
		CHECK(MaxDifference(*firstPath, Render(scene, camera, GPUDrivenMode::Off).Image) == 0);
		decal.GetComponent<TransformComponent>().Scale.x = 1.0f;
		decal.MarkModified<TransformComponent>();

		// A box that reaches no surface changes nothing, though the frame draws with the decal forms.
		decal.GetComponent<TransformComponent>().Translation.z = 3.0f;
		decal.MarkModified<TransformComponent>();
		const Frame away = Render(scene, camera, GPUDrivenMode::Auto);
		CHECK(away.Stats.DecalShading);
		CHECK(IsGray(PixelAt(away.Image, FrontPixel(-0.5f, 0.5f))));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Opacity, the surface's angle, the box's faces and the distance fade a decal")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle wallMaterial = AddColorMaterial(assets, glm::vec4(c_WallColor, 1.0f));
		const AssetHandle red = AddColorMaterial(assets, c_RedDecal);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddWall(scene, wallMaterial);
		Entity decal = AddDecal(scene, red, glm::vec3(0.0f));
		const SceneCamera camera = FrontView();
		const glm::uvec2 center = FrontPixel(0.0f, 0.0f);
		const glm::uvec2 aside = FrontPixel(3.0f, 3.0f);
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			// The defaults, but for the material and the size.
			EditDecal(decal, [](DecalComponent& component)
			{
				DecalComponent defaults;
				defaults.Material = component.Material;
				defaults.Size = component.Size;
				component = defaults;
			});
			const Frame fullFrame = Render(scene, camera, mode);
			const glm::ivec3 wall = PixelAt(fullFrame.Image, aside);
			const glm::ivec3 full = PixelAt(fullFrame.Image, center);
			REQUIRE(IsRed(full));

			EditDecal(decal, [](DecalComponent& component) { component.Opacity = 0.5f; });
			const float opacityShare = RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center));
			CHECK(opacityShare > 0.2f);
			CHECK(opacityShare < 0.8f);
			EditDecal(decal, [](DecalComponent& component) { component.Opacity = 0.0f; });
			CHECK(PixelAt(Render(scene, camera, mode).Image, center) == wall);
			EditDecal(decal, [](DecalComponent& component) { component.Opacity = 1.0f; });

			// Projected 60 degrees from the wall's normal: whole up to NormalFade 89, half at NormalFade 0 (cos 60 / cos 0).
			decal.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(60.0f), glm::vec3(0.0f, 1.0f, 0.0f))
				* glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			decal.MarkModified<TransformComponent>();
			EditDecal(decal, [](DecalComponent& component) { component.NormalFade = 89.0f; });
			CHECK(RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center)) > 0.95f);
			EditDecal(decal, [](DecalComponent& component) { component.NormalFade = 0.0f; });
			const float angleShare = RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center));
			CHECK(angleShare > 0.2f);
			CHECK(angleShare < 0.8f);
			decal.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			decal.MarkModified<TransformComponent>();
			EditDecal(decal, [](DecalComponent& component) { component.NormalFade = 60.0f; });

			// The wall 0.45 m from the box's center along its depth (1 m): whole without an edge fade, half with a fade over a fifth of
			// the half depth (0.05 m left before the face).
			decal.GetComponent<TransformComponent>().Translation.z = 0.45f;
			decal.MarkModified<TransformComponent>();
			EditDecal(decal, [](DecalComponent& component) { component.EdgeFade = 0.0f; });
			CHECK(RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center)) > 0.95f);
			EditDecal(decal, [](DecalComponent& component) { component.EdgeFade = 0.2f; });
			const float edgeShare = RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center));
			CHECK(edgeShare > 0.2f);
			CHECK(edgeShare < 0.8f);
			decal.GetComponent<TransformComponent>().Translation.z = 0.0f;
			decal.MarkModified<TransformComponent>();
			EditDecal(decal, [](DecalComponent& component) { component.EdgeFade = 0.1f; });

			// The wall 10 m from the camera: half between 5 and 15 m, gone (and not drawn) before 8 m.
			EditDecal(decal, [](DecalComponent& component) { component.FadeDistance = glm::vec2(5.0f, 15.0f); });
			const float distanceShare = RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center));
			CHECK(distanceShare > 0.2f);
			CHECK(distanceShare < 0.8f);
			EditDecal(decal, [](DecalComponent& component) { component.FadeDistance = glm::vec2(2.0f, 8.0f); });
			const Frame faded = Render(scene, camera, mode);
			CHECK(faded.Stats.Decals == 0);
			CHECK_FALSE(faded.Stats.DecalShading);
			CHECK(PixelAt(faded.Image, center) == wall);
			EditDecal(decal, [](DecalComponent& component) { component.FadeDistance = glm::vec2(0.0f); });
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Mesh renderers that receive no decals, unlit and transparent surfaces take none")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle wallMaterial = AddColorMaterial(assets, glm::vec4(c_WallColor, 1.0f));
		MaterialProperties unlit;
		unlit.BaseColor = glm::vec4(c_WallColor, 1.0f);
		unlit.Unlit = true;
		const AssetHandle unlitMaterial = assets.AddMaterial(unlit);
		MaterialProperties blended;
		blended.BaseColor = glm::vec4(c_WallColor, 0.5f);
		blended.AlphaMode = MaterialAlphaMode::Blend;
		const AssetHandle blendedMaterial = assets.AddMaterial(blended);
		const AssetHandle red = AddColorMaterial(assets, c_RedDecal);

		Scene scene;
		AddNeutralPostProcess(scene);
		Entity wall = AddWall(scene, wallMaterial);
		AddDecal(scene, red, glm::vec3(0.0f));
		const SceneCamera camera = FrontView();
		const glm::uvec2 center = FrontPixel(0.0f, 0.0f);
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			wall.GetComponent<MeshRendererComponent>().Material = wallMaterial;
			wall.GetComponent<MeshRendererComponent>().ReceiveDecals = true;
			wall.MarkModified<MeshRendererComponent>();
			REQUIRE(IsRed(PixelAt(Render(scene, camera, mode).Image, center)));

			wall.GetComponent<MeshRendererComponent>().ReceiveDecals = false;
			wall.MarkModified<MeshRendererComponent>();
			const Frame refused = Render(scene, camera, mode);
			CHECK(refused.Stats.Decals == 1); // In view: other surfaces could take it
			CHECK(IsGray(PixelAt(refused.Image, center)));

			wall.GetComponent<MeshRendererComponent>().ReceiveDecals = true;
			for (const AssetHandle material : { unlitMaterial, blendedMaterial })
			{
				wall.GetComponent<MeshRendererComponent>().Material = material;
				wall.MarkModified<MeshRendererComponent>();
				const glm::ivec3 pixel = PixelAt(Render(scene, camera, mode).Image, center);
				CHECK_FALSE(IsRed(pixel));
				CHECK(std::abs(pixel.r - pixel.g) <= 2);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Where decals overlap the higher sort order lies on top, then the higher entity ID")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle wallMaterial = AddColorMaterial(assets, glm::vec4(c_WallColor, 1.0f));
		Scene scene;
		AddNeutralPostProcess(scene);
		AddWall(scene, wallMaterial);
		Entity red = AddDecal(scene, AddColorMaterial(assets, c_RedDecal), glm::vec3(0.0f));
		Entity green = AddDecal(scene, AddColorMaterial(assets, c_GreenDecal), glm::vec3(0.5f, 0.0f, 0.0f));
		const SceneCamera camera = FrontView();
		const glm::uvec2 overlap = FrontPixel(0.25f, 0.0f);
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			EditDecal(red, [](DecalComponent& decal) { decal.SortOrder = 1; });
			EditDecal(green, [](DecalComponent& decal) { decal.SortOrder = 0; });
			const ReadbackImage redOnTop = Render(scene, camera, mode).Image;
			CHECK(IsRed(PixelAt(redOnTop, overlap)));
			CHECK(IsGreen(PixelAt(redOnTop, FrontPixel(1.25f, 0.0f)))); // Only the green one reaches there
			EditDecal(red, [](DecalComponent& decal) { decal.SortOrder = -1; });
			CHECK(IsGreen(PixelAt(Render(scene, camera, mode).Image, overlap)));
			EditDecal(red, [](DecalComponent& decal) { decal.SortOrder = 0; });
			const bool redHigher = static_cast<uint64_t>(red.GetUUID()) > static_cast<uint64_t>(green.GetUUID());
			const glm::ivec3 tie = PixelAt(Render(scene, camera, mode).Image, overlap);
			CHECK((redHigher ? IsRed(tie) : IsGreen(tie)));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A decal replaces the surface's normal, roughness and metallic, and emission, only as its switches say")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		MaterialProperties wallProperties;
		wallProperties.BaseColor = glm::vec4(c_WallColor, 1.0f);
		wallProperties.Roughness = 0.9f;
		wallProperties.Metallic = 0.0f;
		const AssetHandle wallMaterial = assets.AddMaterial(wallProperties);
		// Normals tilted 30 degrees toward +X, a smooth metal and an orange glow, over the wall's own base color.
		MaterialProperties decalProperties;
		decalProperties.BaseColor = glm::vec4(c_WallColor, 1.0f);
		decalProperties.NormalMap = assets.AddSolidTexture(glm::u8vec4(191, 128, 238, 255), TextureFormat::RGBA8);
		decalProperties.Roughness = 0.15f;
		decalProperties.Metallic = 1.0f;
		decalProperties.EmissiveColor = glm::vec3(1.0f, 0.5f, 0.0f);
		decalProperties.EmissiveIntensity = 2.0f;
		const AssetHandle decalMaterial = assets.AddMaterial(decalProperties);

		Scene scene;
		AddNeutralPostProcess(scene);
		// The sun from the right and in front, so a normal tilted toward +X is lit more.
		AddSun(scene, glm::normalize(glm::vec3(-1.0f, 0.0f, -1.0f)), 2.0f, false);
		AddWall(scene, wallMaterial);
		Entity decal = AddDecal(scene, decalMaterial, glm::vec3(0.0f));
		const SceneCamera camera = FrontView();
		const glm::uvec2 center = FrontPixel(0.0f, 0.0f);
		const auto setSwitches = [&](bool normal, bool surface, bool emission)
		{
			EditDecal(decal, [&](DecalComponent& component)
			{
				component.AffectsColor = false;
				component.AffectsNormal = normal;
				component.AffectsSurface = surface;
				component.AffectsEmission = emission;
			});
		};
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			setSwitches(false, false, false);
			const Frame none = Render(scene, camera, mode, SceneLightingView::None);
			CHECK(none.Stats.DecalShading);
			const glm::ivec3 plain = PixelAt(none.Image, center);
			// Nothing replaced: the wall's own shading, as beside the decal.
			CHECK(Largest(plain - PixelAt(none.Image, FrontPixel(3.0f, 0.0f))) <= 1);

			setSwitches(true, false, false);
			const glm::ivec3 tilted = PixelAt(Render(scene, camera, mode, SceneLightingView::None).Image, center);
			CHECK(tilted.g > plain.g + 4); // Turned toward the sun
			setSwitches(false, true, false);
			const glm::ivec3 metal = PixelAt(Render(scene, camera, mode, SceneLightingView::None).Image, center);
			CHECK(Largest(metal - plain) > 4); // A smooth metal has no diffuse light
			setSwitches(false, false, true);
			const glm::ivec3 glowing = PixelAt(Render(scene, camera, mode, SceneLightingView::None).Image, center);
			CHECK(glowing.r > plain.r + 20);
			CHECK(glowing.r > glowing.b + 20);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A decal whose material has no normal map leaves the surface's normal, as paint follows the bumps under it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		// The wall's normals tilted 30 degrees toward +X, lit from the right: the decal's flat normal would darken it.
		MaterialProperties wallProperties;
		wallProperties.BaseColor = glm::vec4(c_WallColor, 1.0f);
		wallProperties.NormalMap = assets.AddSolidTexture(glm::u8vec4(191, 128, 238, 255), TextureFormat::RGBA8);
		wallProperties.Roughness = 0.9f;
		const AssetHandle wallMaterial = assets.AddMaterial(wallProperties);
		MaterialProperties flatProperties;
		flatProperties.BaseColor = glm::vec4(c_WallColor, 1.0f);
		flatProperties.Roughness = 0.9f;
		const AssetHandle flatMaterial = assets.AddMaterial(flatProperties);
		MaterialProperties mappedProperties = flatProperties;
		mappedProperties.NormalMap = assets.AddSolidTexture(glm::u8vec4(128, 128, 255, 255), TextureFormat::RGBA8);
		const AssetHandle mappedMaterial = assets.AddMaterial(mappedProperties);

		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-1.0f, 0.0f, -1.0f)), 2.0f, false);
		AddWall(scene, wallMaterial);
		Entity decal = AddDecal(scene, flatMaterial, glm::vec3(0.0f));
		EditDecal(decal, [](DecalComponent& component)
		{
			component.AffectsColor = false;
			component.AffectsSurface = false;
			component.AffectsEmission = false;
		});
		const SceneCamera camera = FrontView();
		const glm::uvec2 center = FrontPixel(0.0f, 0.0f);
		const glm::uvec2 aside = FrontPixel(3.0f, 0.0f);
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			EditDecal(decal, [&](DecalComponent& component) { component.Material = flatMaterial; });
			const Frame flat = Render(scene, camera, mode, SceneLightingView::None);
			CHECK(flat.Stats.DecalShading);
			CHECK(Largest(PixelAt(flat.Image, center) - PixelAt(flat.Image, aside)) <= 1);
			// With a flat normal map the decal lays its own (flat) normal: the tilt toward the sun is gone.
			EditDecal(decal, [&](DecalComponent& component) { component.Material = mappedMaterial; });
			const Frame mapped = Render(scene, camera, mode, SceneLightingView::None);
			CHECK(PixelAt(mapped.Image, center).g + 4 < PixelAt(mapped.Image, aside).g);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A frame without decals in view draws as before decals, with the shaders of before them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle wallMaterial = AddColorMaterial(assets, glm::vec4(c_WallColor, 1.0f));
		const AssetHandle red = AddColorMaterial(assets, c_RedDecal);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(-1.0f, -1.0f, -1.0f)), 2.0f);
		AddWall(scene, wallMaterial);
		const SceneCamera camera = FrontView();
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			const Frame before = Render(scene, camera, mode, SceneLightingView::None);
			CHECK_FALSE(before.Stats.DecalShading);
			CHECK(before.Stats.Decals == 0);

			// Behind the camera, and one whose material never loads: no decal in view, the same bits.
			Entity behind = AddDecal(scene, red, glm::vec3(0.0f, 0.0f, 20.0f));
			Entity loading = AddDecal(scene, AssetHandle(), glm::vec3(0.0f));
			const Frame without = Render(scene, camera, mode, SceneLightingView::None);
			CHECK_FALSE(without.Stats.DecalShading);
			CHECK(without.Stats.Decals == 0);
			CHECK(MaxDifference(before.Image, without.Image) == 0);

			// One in view switches the opaque pass to the decal forms; gone again, the frame is the one of before.
			Entity shown = AddDecal(scene, red, glm::vec3(0.0f));
			const Frame with = Render(scene, camera, mode, SceneLightingView::None);
			CHECK(with.Stats.DecalShading);
			CHECK(MaxDifference(before.Image, with.Image) > 0);
			scene.DestroyEntity(shown);
			scene.DestroyEntity(behind);
			scene.DestroyEntity(loading);
			const Frame after = Render(scene, camera, mode, SceneLightingView::None);
			CHECK_FALSE(after.Stats.DecalShading);
			CHECK(MaxDifference(before.Image, after.Image) == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A decal 20 kilometers from the origin lies where it lies at the origin")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		// A checker of 4 x 4 texels, sampled nearest: a decal's place and size show to the pixel.
		std::vector<uint8_t> pixels;
		for (uint32_t texel = 0; texel < 16; texel++)
		{
			const bool dark = ((texel % 4) + (texel / 4)) % 2 == 0;
			AppendPixel(pixels, dark ? 40 : 200, dark ? 40 : 60, dark ? 40 : 60, 255);
		}
		MaterialProperties checker;
		checker.BaseColorMap = assets.AddTexture(4, 4, pixels, TextureFormat::RGBA8);
		const AssetHandle decalMaterial = assets.AddMaterial(checker);
		const AssetHandle wallMaterial = AddColorMaterial(assets, glm::vec4(c_WallColor, 1.0f));

		const auto renderAt = [&](const glm::vec3& offset, GPUDrivenMode mode)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddWall(scene, wallMaterial, offset);
			Entity decal = AddDecal(scene, decalMaterial, offset + glm::vec3(0.3f, -0.2f, 0.0f), glm::vec3(1.5f, 1.0f, 1.25f));
			decal.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(20.0f), glm::vec3(0.0f, 0.0f, 1.0f))
				* decal.GetComponent<TransformComponent>().Rotation;
			// Seen from 1.5 m at an angle, a pixel spans about 1.5 cm: far finer than a texel (0.3 m).
			SceneCamera camera = LookAt(offset + glm::vec3(0.6f, 0.4f, 1.5f), offset);
			return Render(scene, camera, mode).Image;
		};
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			const ReadbackImage origin = renderAt(glm::vec3(0.0f), mode);
			const ReadbackImage farImage = renderAt(glm::vec3(20'000.0f, 0.0f, 20'000.0f), mode);
			const double share = MatchingShare(origin, farImage, 2);
			MESSAGE("20 km away: ", share * 100.0, "% of the pixels within 2/255");
			CHECK(share >= 0.995);
			// The checker shows: both colors are in the image.
			uint32_t light = 0;
			uint32_t dark = 0;
			for (uint32_t y = 0; y < c_Size; y++)
			{
				for (uint32_t x = 0; x < c_Size; x++)
				{
					const glm::ivec3 pixel = PixelAt(farImage, glm::uvec2(x, y));
					light += pixel.r > pixel.g + 60 ? 1u : 0u;
					dark += pixel.r < 150 && std::abs(pixel.r - pixel.g) <= 2 ? 1u : 0u; // The wall's gray is lighter
				}
			}
			CHECK(light > 100);
			CHECK(dark > 100);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
