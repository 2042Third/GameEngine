#include "Renderer/SceneRendererTestUtils.h"

#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"

#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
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

	SceneRendererSpecification MakeSpecification(GPUDrivenMode mode)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.GPUDriven = mode;
		return specification;
	}

	// The frames a renderer draws a still scene with before its image is taken (the GPU-driven path draws from its history).
	Frame RenderFrames(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, GPUDrivenMode mode, const SceneRenderOptions& options = {})
	{
		Frame frame;
		for (int index = 0; index < 3; index++)
			frame.Image = RenderToImage(renderer, scene, camera, options);
		frame.Stats = renderer.GetStats();
		CHECK(frame.Stats.GPUDriven == (mode == GPUDrivenMode::Auto));
		return frame;
	}

	// A new renderer's frames.
	Frame Render(Scene& scene, const SceneCamera& camera, GPUDrivenMode mode, const SceneRenderOptions& options)
	{
		SceneRenderer renderer(MakeSpecification(mode));
		renderer.SetViewportSize(c_Size, c_Size);
		return RenderFrames(renderer, scene, camera, mode, options);
	}

	Frame Render(Scene& scene, const SceneCamera& camera, GPUDrivenMode mode, SceneLightingView view = SceneLightingView::Albedo)
	{
		SceneRenderOptions options;
		options.LightingView = view;
		return Render(scene, camera, mode, options);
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

	// An 8-bit channel of the image (display encoded, sRGB) as linear light.
	float ToLinear(int value)
	{
		const float encoded = static_cast<float>(value) / 255.0f;
		return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
	}

	// How far a pixel lies from the wall's color toward the red decal's, by its green channel in linear light, where the decal
	// is laid over the surface (0: the wall, 1: the decal; a coverage of 0.5 reads 0.5).
	float RedShare(const glm::ivec3& wall, const glm::ivec3& red, const glm::ivec3& pixel)
	{
		return (ToLinear(wall.g) - ToLinear(pixel.g)) / std::max(ToLinear(wall.g) - ToLinear(red.g), 1e-4f);
	}

	// A fade the test expects at `expected`: within 0.08 of it (8-bit steps and the shading's rounding).
	void CheckShare(float share, float expected)
	{
		CAPTURE(share);
		CHECK(std::abs(share - expected) <= 0.08f);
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
			CheckShare(RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center)), 0.5f);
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
			CheckShare(RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center)), 0.5f); // cos 60 / cos 0
			decal.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			decal.MarkModified<TransformComponent>();
			EditDecal(decal, [](DecalComponent& component) { component.NormalFade = 60.0f; });

			// The wall 0.45 m from the box's center along its depth (1 m): whole without an edge fade, half with a fade over a fifth of
			// the half depth (0.05 m left before the face).
			decal.GetComponent<TransformComponent>().Translation.z = 0.45f;
			decal.MarkModified<TransformComponent>();
			EditDecal(decal, [](DecalComponent& component) { component.EdgeFade = 0.0f; });
			CHECK(RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center)) > 0.95f);
			// (0.5 - 0.45) box units at a rate of 2 / 0.2: half.
			EditDecal(decal, [](DecalComponent& component) { component.EdgeFade = 0.2f; });
			CheckShare(RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center)), 0.5f);
			decal.GetComponent<TransformComponent>().Translation.z = 0.0f;
			decal.MarkModified<TransformComponent>();
			EditDecal(decal, [](DecalComponent& component) { component.EdgeFade = 0.1f; });

			// The wall 10 m from the camera: half between 5 and 15 m, gone (and not drawn) before 8 m.
			EditDecal(decal, [](DecalComponent& component) { component.FadeStart = 5.0f; component.FadeEnd = 15.0f; });
			CheckShare(RedShare(wall, full, PixelAt(Render(scene, camera, mode).Image, center)), 0.5f); // (15 - 10) / (15 - 5)
			EditDecal(decal, [](DecalComponent& component) { component.FadeStart = 2.0f; component.FadeEnd = 8.0f; });
			const Frame faded = Render(scene, camera, mode);
			CHECK(faded.Stats.Decals == 0);
			CHECK_FALSE(faded.Stats.DecalShading);
			CHECK(PixelAt(faded.Image, center) == wall);
			EditDecal(decal, [](DecalComponent& component) { component.FadeStart = 0.0f; component.FadeEnd = 0.0f; });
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
		// Normals tilted 30 degrees toward +X, a smooth metal and an orange glow, and a red base color that only AffectsColor lays.
		MaterialProperties decalProperties;
		decalProperties.BaseColor = c_RedDecal;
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
		const auto setSwitches = [&](bool normal, bool surface, bool emission, bool color = false)
		{
			EditDecal(decal, [&](DecalComponent& component)
			{
				component.AffectsColor = color;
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
			// Nothing to lay: not drawn, the frame keeps the shaders of before decals.
			CHECK(none.Stats.Decals == 0);
			CHECK_FALSE(none.Stats.DecalShading);
			const glm::ivec3 plain = PixelAt(none.Image, center);
			// Nothing replaced: the wall's own shading, as beside the decal.
			CHECK(Largest(plain - PixelAt(none.Image, FrontPixel(3.0f, 0.0f))) <= 1);

			setSwitches(false, false, false, true);
			const glm::ivec3 colored = PixelAt(Render(scene, camera, mode, SceneLightingView::None).Image, center);
			CHECK(colored.r > colored.g + 20); // The red base color, lit as the wall is

			setSwitches(true, false, false);
			const glm::ivec3 tilted = PixelAt(Render(scene, camera, mode, SceneLightingView::None).Image, center);
			CHECK(tilted.g > plain.g + 4); // Turned toward the sun
			setSwitches(false, true, false);
			const Frame metalFrame = Render(scene, camera, mode, SceneLightingView::None);
			CHECK(metalFrame.Stats.DecalShading);
			const glm::ivec3 metal = PixelAt(metalFrame.Image, center);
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
			// Its only switch left with nothing to lay: the decal changes nothing and is not drawn at all.
			CHECK(flat.Stats.Decals == 0);
			CHECK(Largest(PixelAt(flat.Image, center) - PixelAt(flat.Image, aside)) <= 1);
			// With its color laid too, the surface's normal still shows through.
			EditDecal(decal, [&](DecalComponent& component) { component.AffectsColor = true; });
			const Frame painted = Render(scene, camera, mode, SceneLightingView::None);
			CHECK(painted.Stats.DecalShading);
			CHECK(Largest(PixelAt(painted.Image, center) - PixelAt(painted.Image, aside)) <= 1);
			EditDecal(decal, [&](DecalComponent& component) { component.AffectsColor = false; });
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

	TEST_CASE("Decals follow the view's visibility bits: hidden for editing or outside a local view, they paint nothing there")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		Scene scene;
		AddNeutralPostProcess(scene);
		AddWall(scene, AddColorMaterial(assets, glm::vec4(c_WallColor, 1.0f)));
		Entity decal = AddDecal(scene, AddColorMaterial(assets, c_RedDecal), glm::vec3(0.0f));
		RenderScene::Get(scene).SetVisibilityBits(decal.GetHandle(), ProxyVisibilityBits::EditorHidden);
		const SceneCamera camera = FrontView();
		const glm::uvec2 center = FrontPixel(0.0f, 0.0f);
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			SceneRenderOptions sceneView;
			sceneView.LightingView = SceneLightingView::Albedo;
			sceneView.ExcludeProxyBits = ProxyVisibilityBits::EditorHidden;
			const Frame hidden = Render(scene, camera, mode, sceneView);
			CHECK(hidden.Stats.Decals == 0);
			CHECK_FALSE(hidden.Stats.DecalShading);
			CHECK(IsGray(PixelAt(hidden.Image, center)));
			// A view that leaves nothing out (a Game view) shows it.
			SceneRenderOptions gameView;
			gameView.LightingView = SceneLightingView::Albedo;
			const Frame shown = Render(scene, camera, mode, gameView);
			CHECK(shown.Stats.Decals == 1);
			CHECK(IsRed(PixelAt(shown.Image, center)));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The surface's occlusion stays under a decal, which only darkens it with its own")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		// The wall's cavities at half occlusion (cracks under paint), a smooth decal without an occlusion map, and one with.
		MaterialProperties wallProperties;
		wallProperties.BaseColor = glm::vec4(c_WallColor, 1.0f);
		wallProperties.OcclusionMap = assets.AddSolidTexture(glm::u8vec4(128, 128, 128, 255), TextureFormat::RGBA8);
		const AssetHandle wallMaterial = assets.AddMaterial(wallProperties);
		MaterialProperties smooth;
		smooth.BaseColor = c_RedDecal;
		smooth.Roughness = 0.2f;
		const AssetHandle smoothMaterial = assets.AddMaterial(smooth);
		MaterialProperties occluding = smooth;
		occluding.OcclusionMap = assets.AddSolidTexture(glm::u8vec4(128, 128, 128, 255), TextureFormat::RGBA8);
		const AssetHandle occludingMaterial = assets.AddMaterial(occluding);

		Scene scene;
		AddNeutralPostProcess(scene);
		AddWall(scene, wallMaterial);
		Entity decal = AddDecal(scene, smoothMaterial, glm::vec3(0.0f));
		const SceneCamera camera = FrontView();
		const glm::uvec2 center = FrontPixel(0.0f, 0.0f);
		const glm::uvec2 aside = FrontPixel(3.0f, 0.0f);
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			EditDecal(decal, [&](DecalComponent& component) { component.Material = smoothMaterial; });
			const Frame kept = Render(scene, camera, mode, SceneLightingView::AmbientOcclusion);
			REQUIRE(kept.Stats.DecalShading);
			const glm::ivec3 wall = PixelAt(kept.Image, aside);
			CHECK(wall.g < 220); // The wall's own occlusion shows
			CHECK(Largest(PixelAt(kept.Image, center) - wall) <= 1);
			EditDecal(decal, [&](DecalComponent& component) { component.Material = occludingMaterial; });
			const glm::ivec3 darker = PixelAt(Render(scene, camera, mode, SceneLightingView::AmbientOcclusion).Image, center);
			CHECK(darker.g + 10 < wall.g);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A decal lies on an alpha-masked surface where it stays and leaves its holes empty")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		// A masked wall whose left half is cut away (alpha 0), in front of a green backdrop.
		std::vector<uint8_t> texels;
		for (int texel = 0; texel < 2; texel++)
			AppendPixel(texels, 128, 128, 128, texel == 0 ? 0 : 255);
		MaterialProperties maskedProperties;
		maskedProperties.BaseColorMap = assets.AddTexture(2, 1, texels, TextureFormat::RGBA8, TextureFilter::Nearest);
		maskedProperties.AlphaMode = MaterialAlphaMode::Mask;
		Scene scene;
		AddNeutralPostProcess(scene);
		AddWall(scene, assets.AddMaterial(maskedProperties));
		AddWall(scene, AddColorMaterial(assets, c_GreenDecal), glm::vec3(0.0f, 0.0f, -2.0f));
		AddDecal(scene, AddColorMaterial(assets, c_RedDecal), glm::vec3(0.0f), glm::vec3(4.0f, 1.0f, 2.0f));
		const SceneCamera camera = FrontView();
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			const Frame frame = Render(scene, camera, mode);
			CHECK(frame.Stats.DecalShading);
			CHECK(IsRed(PixelAt(frame.Image, FrontPixel(1.0f, 0.0f))));  // On the wall's kept half
			CHECK(IsGray(PixelAt(frame.Image, FrontPixel(3.0f, 0.0f)))); // The wall beside the decal
			// Through the hole: the backdrop, 1.5 m behind the decal's box (which reaches 0.5 m), untouched.
			CHECK(IsGreen(PixelAt(frame.Image, FrontPixel(-1.0f, 0.0f))));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A cluster keeps the 32 topmost of the decals that reach it, and lists of more than 64 decals keep their order")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle wallMaterial = AddColorMaterial(assets, glm::vec4(c_WallColor, 1.0f));
		const AssetHandle red = AddColorMaterial(assets, c_RedDecal);
		const AssetHandle green = AddColorMaterial(assets, c_GreenDecal);
		const SceneCamera camera = FrontView();

		// 40 decals over one spot: the topmost green, the 39 below red.
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddWall(scene, wallMaterial);
			Entity top;
			for (int32_t order = 0; order < 40; order++)
			{
				Entity decal = AddDecal(scene, order == 39 ? green : red, glm::vec3(0.0f));
				EditDecal(decal, [order](DecalComponent& component) { component.SortOrder = order; });
				if (order == 39)
					top = decal;
			}
			for (const GPUDrivenMode mode : c_Paths)
			{
				CAPTURE(static_cast<int>(mode));
				EditDecal(top, [](DecalComponent& component) { component.SortOrder = 39; });
				const Frame full = Render(scene, camera, mode);
				CHECK(full.Stats.Decals == 40);
				CHECK(IsGreen(PixelAt(full.Image, FrontPixel(0.0f, 0.0f)))); // The topmost is among the 32 kept
				// Now the lowest: beyond the 32 a cluster keeps, under red ones anyway.
				EditDecal(top, [](DecalComponent& component) { component.SortOrder = -1; });
				CHECK(IsRed(PixelAt(Render(scene, camera, mode).Image, FrontPixel(0.0f, 0.0f))));
			}
		}

		// 70 small decals on a grid, each alone on its pixels, red and green by their drawing index: the clusters are built 64
		// decals at a time from the top, so indices 69 to 6 are the first batch and 5 to 0 the second.
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddWall(scene, wallMaterial);
			const auto place = [](int32_t index) { return glm::vec2(-2.25f + 0.5f * static_cast<float>(index % 10), 1.5f - 0.5f * static_cast<float>(index / 10)); };
			for (int32_t index = 0; index < 70; index++)
			{
				const glm::vec2 at = place(index);
				Entity decal = AddDecal(scene, index % 2 == 0 ? red : green, glm::vec3(at, 0.0f), glm::vec3(0.25f, 1.0f, 0.25f));
				EditDecal(decal, [index](DecalComponent& component) { component.SortOrder = index; });
			}
			for (const GPUDrivenMode mode : c_Paths)
			{
				CAPTURE(static_cast<int>(mode));
				const Frame frame = Render(scene, camera, mode);
				CHECK(frame.Stats.Decals == 70);
				for (const int32_t index : { 0, 1, 5, 6, 7, 63, 64, 69 })
				{
					CAPTURE(index);
					const glm::vec2 at = place(index);
					const glm::ivec3 pixel = PixelAt(frame.Image, FrontPixel(at.x, at.y));
					CHECK((index % 2 == 0 ? IsRed(pixel) : IsGreen(pixel)));
				}
				// Between them the wall.
				CHECK(IsGray(PixelAt(frame.Image, FrontPixel(-2.0f, 1.5f))));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("One renderer follows decals that come, move and go, and draws as before them once they are gone")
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
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::None;
		for (const GPUDrivenMode mode : c_Paths)
		{
			CAPTURE(static_cast<int>(mode));
			// One renderer for the whole case: its decal buffers and binding sets grow and stay (the editor's view).
			SceneRenderer renderer(MakeSpecification(mode));
			renderer.SetViewportSize(c_Size, c_Size);
			const Frame before = RenderFrames(renderer, scene, camera, mode, options);
			CHECK_FALSE(before.Stats.DecalShading);

			Entity decal = AddDecal(scene, red, glm::vec3(0.0f));
			const Frame with = RenderFrames(renderer, scene, camera, mode, options);
			CHECK(with.Stats.Decals == 1);
			const glm::ivec3 painted = PixelAt(with.Image, FrontPixel(0.0f, 0.0f));
			CHECK(painted.r > painted.g + 20);
			// Outside every decal the decal forms shade the lit wall as the plain forms do (the twins are compiled apart, so
			// within a rounding step; the normal is left as it is where no decal covers).
			for (const glm::vec2 at : { glm::vec2(-3.0f, 1.5f), glm::vec2(3.0f, -1.5f) })
				CHECK(Largest(PixelAt(with.Image, FrontPixel(at.x, at.y)) - PixelAt(before.Image, FrontPixel(at.x, at.y))) <= 1);
			// Moved between two frames: the paint follows at the next frame.
			decal.GetComponent<TransformComponent>().Translation.x = 2.0f;
			decal.MarkModified<TransformComponent>();
			const ReadbackImage moved = RenderToImage(renderer, scene, camera, options);
			const glm::ivec3 left = PixelAt(moved, FrontPixel(0.0f, 0.0f));
			const glm::ivec3 right = PixelAt(moved, FrontPixel(2.0f, 0.0f));
			CHECK(right.r > right.g + 20);
			CHECK_FALSE(left.r > left.g + 20);
			// A second decal grows the buffers that the first sized.
			Entity second = AddDecal(scene, red, glm::vec3(-2.0f, 0.0f, 0.0f));
			const Frame both = RenderFrames(renderer, scene, camera, mode, options);
			CHECK(both.Stats.Decals == 2);
			const glm::ivec3 secondPixel = PixelAt(both.Image, FrontPixel(-2.0f, 0.0f));
			CHECK(secondPixel.r > secondPixel.g + 20);

			// Gone: the same renderer draws the frame of before, to the bit.
			scene.DestroyEntity(decal);
			scene.DestroyEntity(second);
			const Frame after = RenderFrames(renderer, scene, camera, mode, options);
			CHECK_FALSE(after.Stats.DecalShading);
			CHECK(after.Stats.Decals == 0);
			CHECK(MaxDifference(before.Image, after.Image) == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A decal waits for its base color map, and draws with the stand-in when the map will never load")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// A pack with one texture, loaded only when asked for: red, opaque.
		std::vector<uint8_t> level0;
		for (int texel = 0; texel < 4; texel++)
			AppendPixel(level0, 200, 20, 20, 255);
		TextureMip mip;
		mip.Width = 2;
		mip.Height = 2;
		mip.Data = level0;
		TextureSpecification textureSpecification;
		textureSpecification.Format = TextureFormat::RGBA8;
		textureSpecification.Filter = TextureFilter::Nearest;
		const std::vector<uint8_t> textureData = Texture::Create(textureSpecification, { mip })->Serialize();
		AssetMetadata texture;
		texture.Handle = UUID(0xDEC0001);
		texture.Type = AssetType::Texture;
		texture.Path = "Red.png";
		const std::filesystem::path pack = CreateTemporaryDirectory("DecalTexture") / "Game.stpak";
		REQUIRE(AssetPackWriter::Write(pack, { texture }, [&textureData](const AssetMetadata&, std::vector<uint8_t>& outData, std::string*)
		{
			outData = textureData;
			return true;
		}));
		Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack);
		REQUIRE(manager);
		AssetManager::SetActive(manager);
		struct ActiveScope
		{
			~ActiveScope() { AssetManager::SetActive(nullptr); }
		} activeScope;
		REQUIRE(manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		MaterialProperties wallProperties;
		wallProperties.BaseColor = glm::vec4(c_WallColor, 1.0f);
		const AssetHandle wallMaterial = manager->AddMemoryAsset(Material::Create(wallProperties), AssetMetadata {});
		MaterialProperties streamed;
		streamed.BaseColorMap = texture.Handle;
		const AssetHandle streamedMaterial = manager->AddMemoryAsset(Material::Create(streamed), AssetMetadata {});
		MaterialProperties missing;
		missing.BaseColorMap = UUID(0xDEC0002); // No such texture in the project
		const AssetHandle missingMaterial = manager->AddMemoryAsset(Material::Create(missing), AssetMetadata {});

		Scene scene;
		AddNeutralPostProcess(scene);
		AddWall(scene, wallMaterial);
		Entity decal = AddDecal(scene, streamedMaterial, glm::vec3(0.0f));
		const SceneCamera camera = FrontView();
		const glm::uvec2 center = FrontPixel(0.0f, 0.0f);
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::Albedo;
		SceneRenderer renderer(MakeSpecification(GPUDrivenMode::Auto));
		renderer.SetViewportSize(c_Size, c_Size);
		// The first frame asks for the texture: until it is loaded the decal is not drawn (it would cover its whole box).
		const ReadbackImage first = RenderToImage(renderer, scene, camera, options);
		CHECK(manager->GetAssetState(texture.Handle) != AssetState::Ready);
		CHECK(renderer.GetStats().Decals == 0);
		CHECK(IsGray(PixelAt(first, center)));
		bool shown = false;
		const auto start = std::chrono::steady_clock::now();
		while (!shown && std::chrono::steady_clock::now() - start < std::chrono::seconds(30))
		{
			manager->Update();
			const ReadbackImage image = RenderToImage(renderer, scene, camera, options);
			shown = renderer.GetStats().Decals == 1 && IsRed(PixelAt(image, center));
		}
		CHECK(shown);

		// A map the project does not have will never load: the decal draws (with the stand-in, as meshes do) rather than vanish.
		EditDecal(decal, [&](DecalComponent& component) { component.Material = missingMaterial; });
		RenderToImage(renderer, scene, camera, options);
		CHECK(renderer.GetStats().Decals == 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
