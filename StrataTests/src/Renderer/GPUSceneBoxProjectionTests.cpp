#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"

#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <vector>

// Box-projected texture coordinates (MaterialUVProjection, Include/MaterialTextures.slang's GetMaterialUV): textures laid in
// meters along the axis a face looks along, so they keep their size on shaped blocks, continue across blocks in world space and
// keep their precision far from the origin; every pass that reads materials (the view, the prepass, the shadows) reads them
// alike, on both draw paths.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint32_t c_Size = 128;
	// The share of pixels a rounding of interpolated positions may put on the other side of a texel's edge (8 pixels).
	constexpr double c_RoundingShare = 8.0 / (c_Size * c_Size);

	struct Face
	{
		glm::vec3 Normal;
		glm::vec3 Right;
		glm::vec3 Up;
	};

	// The built-in cube's faces as MeshFactory::CreateCube lays their texture coordinates.
	constexpr std::array<Face, 6> c_CubeFaces = { {
		{ { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } },
		{ { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } },
		{ { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } },
		{ { -1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } },
		{ { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } },
		{ { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } } } };

	// The rotation that turns a face toward +Z (the camera) with its right along +X and its up along +Y.
	glm::quat FaceTowardCamera(const Face& face)
	{
		return glm::quat_cast(glm::transpose(glm::mat3(face.Right, face.Up, face.Normal)));
	}

	// A tile of four colors, sampled nearest: red top left, green top right, blue bottom left, white bottom right. Which
	// quadrant a pixel shows says where it lies in its tile, and whether its face mirrors the texture.
	AssetHandle AddQuadrantTexture(SceneTestAssets& assets)
	{
		std::vector<uint8_t> pixels;
		AppendPixel(pixels, 255, 0, 0, 255);
		AppendPixel(pixels, 0, 255, 0, 255);
		AppendPixel(pixels, 0, 0, 255, 255);
		AppendPixel(pixels, 255, 255, 255, 255);
		return assets.AddTexture(2, 2, pixels, TextureFormat::RGBA8);
	}

	AssetHandle AddUnlitMaterial(SceneTestAssets& assets, AssetHandle texture, MaterialUVProjection projection, const glm::vec2& tiling = glm::vec2(1.0f))
	{
		MaterialProperties properties;
		properties.Unlit = true;
		properties.BaseColorMap = texture;
		properties.UVProjection = projection;
		properties.UVTiling = tiling;
		return assets.AddMaterial(properties);
	}

	Entity AddBox(Scene& scene, AssetHandle material, const glm::vec3& position, const glm::vec3& scale, const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
	{
		Entity entity = AddMesh(scene, BuiltinAssets::CubeMesh, material, position, "Box");
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Scale = scale;
		transform.Rotation = rotation;
		entity.MarkModified<TransformComponent>();
		return entity;
	}

	// The frames a renderer draws a still scene with before its image is taken: the GPU-driven path draws from its history.
	ReadbackImage Render(Scene& scene, const SceneCamera& camera, GPUDrivenMode mode = GPUDrivenMode::Auto)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.GPUDriven = mode;
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		ReadbackImage image;
		for (int frame = 0; frame < 3; frame++)
			image = RenderToImage(renderer, scene, camera);
		CHECK(renderer.GetStats().GPUDriven == (mode == GPUDrivenMode::Auto));
		return image;
	}

	glm::u8vec3 PixelAt(const ReadbackImage& image, uint32_t x, uint32_t y)
	{
		const size_t offset = (static_cast<size_t>(y) * image.Width + x) * 4;
		return glm::u8vec3(image.Pixels[offset], image.Pixels[offset + 1], image.Pixels[offset + 2]);
	}

	// The share of pixels whose channels differ by more than `tolerance`.
	double DifferingShare(const ReadbackImage& a, const ReadbackImage& b, int tolerance = 0)
	{
		REQUIRE(a.Pixels.size() == b.Pixels.size());
		size_t differing = 0;
		const size_t pixels = a.Pixels.size() / 4;
		for (size_t pixel = 0; pixel < pixels; pixel++)
		{
			for (size_t channel = 0; channel < 3; channel++)
			{
				if (std::abs(int(a.Pixels[pixel * 4 + channel]) - int(b.Pixels[pixel * 4 + channel])) > tolerance)
				{
					differing++;
					break;
				}
			}
		}
		return static_cast<double>(differing) / static_cast<double>(pixels);
	}

	enum class Quadrant : uint8_t
	{
		Other = 0,
		Red,
		Green,
		Blue,
		White
	};

	Quadrant Classify(const glm::u8vec3& color)
	{
		const bool r = color.r > 200;
		const bool g = color.g > 200;
		const bool b = color.b > 200;
		if (r && g && b)
			return Quadrant::White;
		if (r && !g && !b)
			return Quadrant::Red;
		if (!r && g && !b)
			return Quadrant::Green;
		if (!r && !g && b)
			return Quadrant::Blue;
		return Quadrant::Other;
	}

	// The runs of quadrant colors along a row (background and edge pixels left out), and their mean width in pixels.
	struct Runs
	{
		uint32_t Count = 0;
		double MeanWidth = 0.0;
	};

	Runs CountRuns(const ReadbackImage& image, uint32_t row)
	{
		Runs runs;
		Quadrant current = Quadrant::Other;
		uint32_t covered = 0;
		for (uint32_t x = 0; x < image.Width; x++)
		{
			const Quadrant quadrant = Classify(PixelAt(image, x, row));
			if (quadrant == Quadrant::Other)
				continue;
			covered++;
			if (quadrant != current)
				runs.Count++;
			current = quadrant;
		}
		runs.MeanWidth = runs.Count > 0 ? static_cast<double>(covered) / runs.Count : 0.0;
		return runs;
	}

	// The camera at +Z looking along -Z, `height` meters of the scene in view.
	SceneCamera FrontView(float height)
	{
		return OrthographicLookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f), height);
	}

	// The pixel of a point of the plane z = 0 in FrontView.
	glm::uvec2 FrontPixel(float height, float x, float y)
	{
		const float pixelsPerMeter = static_cast<float>(c_Size) / height;
		return glm::uvec2(static_cast<uint32_t>(c_Size * 0.5f + x * pixelsPerMeter), static_cast<uint32_t>(c_Size * 0.5f - y * pixelsPerMeter));
	}

}

TEST_SUITE("GPU.SceneRenderer.BoxProjection")
{
	TEST_CASE("Box object on the built-in cube reads every face's own texture coordinates, upright and never mirrored")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle texture = AddQuadrantTexture(assets);
		const AssetHandle meshMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::Mesh);
		const AssetHandle boxMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::BoxObject);
		constexpr float c_Height = 1.5f;
		const SceneCamera camera = FrontView(c_Height);

		// Each face turned toward the camera shows the same tile, as the cube's own coordinates lay it.
		std::vector<ReadbackImage> boxImages;
		for (size_t index = 0; index < c_CubeFaces.size(); index++)
		{
			CAPTURE(index);
			const glm::quat rotation = FaceTowardCamera(c_CubeFaces[index]);
			Scene meshScene;
			AddNeutralPostProcess(meshScene);
			AddBox(meshScene, meshMaterial, glm::vec3(0.0f), glm::vec3(1.0f), rotation);
			Scene boxScene;
			AddNeutralPostProcess(boxScene);
			AddBox(boxScene, boxMaterial, glm::vec3(0.0f), glm::vec3(1.0f), rotation);
			const ReadbackImage meshImage = Render(meshScene, camera);
			const ReadbackImage boxImage = Render(boxScene, camera);
			// Pixels on a quadrant's edge may round to either side.
			CHECK(DifferingShare(meshImage, boxImage) < 0.02);
			const glm::uvec2 topLeft = FrontPixel(c_Height, -0.25f, 0.25f);
			const glm::uvec2 bottomRight = FrontPixel(c_Height, 0.25f, -0.25f);
			CHECK(Classify(PixelAt(boxImage, topLeft.x, topLeft.y)) == Quadrant::Red);
			CHECK(Classify(PixelAt(boxImage, bottomRight.x, topLeft.y)) == Quadrant::Green);
			CHECK(Classify(PixelAt(boxImage, topLeft.x, bottomRight.y)) == Quadrant::Blue);
			CHECK(Classify(PixelAt(boxImage, bottomRight.x, bottomRight.y)) == Quadrant::White);
			boxImages.push_back(boxImage);
		}
		for (size_t index = 1; index < boxImages.size(); index++)
			CHECK(DifferingShare(boxImages[0], boxImages[index]) < 0.02);

		// A mirrored cube (negative scale) shows its mesh coordinates mirrored, the box projection upright.
		Scene mirrored;
		AddNeutralPostProcess(mirrored);
		AddBox(mirrored, boxMaterial, glm::vec3(0.0f), glm::vec3(-1.0f, 1.0f, 1.0f));
		const ReadbackImage mirroredImage = Render(mirrored, camera);
		const glm::uvec2 topLeft = FrontPixel(c_Height, -0.25f, 0.25f);
		CHECK(Classify(PixelAt(mirroredImage, topLeft.x, topLeft.y)) == Quadrant::Red);
		CHECK(DifferingShare(boxImages[0], mirroredImage) < 0.02);
		Scene mirroredMesh;
		AddNeutralPostProcess(mirroredMesh);
		AddBox(mirroredMesh, meshMaterial, glm::vec3(0.0f), glm::vec3(-1.0f, 1.0f, 1.0f));
		CHECK(Classify(PixelAt(Render(mirroredMesh, camera), topLeft.x, topLeft.y)) == Quadrant::Green);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Box object keeps the texture's size on a stretched box, where the mesh's coordinates stretch it")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle texture = AddQuadrantTexture(assets);
		const AssetHandle meshMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::Mesh);
		const AssetHandle boxMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::BoxObject);
		constexpr float c_Height = 6.0f;
		const SceneCamera camera = FrontView(c_Height);
		// The row through the tiles' red and green halves.
		const uint32_t row = FrontPixel(c_Height, 0.0f, 0.25f).y;

		const auto runsOf = [&](AssetHandle material, const glm::vec3& scale, GPUDrivenMode mode)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddBox(scene, material, glm::vec3(0.0f), scale);
			return CountRuns(Render(scene, camera, mode), row);
		};
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(static_cast<int>(mode));
			// A tile per meter: a 1 m cube shows one tile (two halves), a 4 m box four.
			const Runs cube = runsOf(boxMaterial, glm::vec3(1.0f), mode);
			const Runs wall = runsOf(boxMaterial, glm::vec3(4.0f, 1.0f, 1.0f), mode);
			CHECK(cube.Count == 2);
			CHECK(wall.Count == 8);
			CHECK(std::abs(cube.MeanWidth - wall.MeanWidth) <= 1.0);
			// The mesh's coordinates stretch one tile over the 4 m.
			const Runs stretched = runsOf(meshMaterial, glm::vec3(4.0f, 1.0f, 1.0f), mode);
			CHECK(stretched.Count == 2);
			CHECK(stretched.MeanWidth > 3.0 * cube.MeanWidth);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Box world continues the texture across boxes side by side, and both draw paths agree")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle texture = AddQuadrantTexture(assets);
		// A tiling that does not divide a meter: the tiles straddle the boxes' seam.
		const glm::vec2 tiling(1.3f, 0.7f);
		const AssetHandle worldMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::BoxWorld, tiling);
		const AssetHandle objectMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::BoxObject, tiling);
		// Seen from the front and above, so the tops show as well; straight along the seam, so the split boxes' inner faces
		// (which meet there) are edge-on and draw nothing.
		SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 6.0f, 8.0f), glm::vec3(0.0f), 3.5f);

		const auto render = [&](AssetHandle material, bool split, GPUDrivenMode mode)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			if (split)
			{
				AddBox(scene, material, glm::vec3(-0.5f, 0.0f, 0.0f), glm::vec3(1.0f));
				AddBox(scene, material, glm::vec3(0.5f, 0.0f, 0.0f), glm::vec3(1.0f));
			}
			else
			{
				AddBox(scene, material, glm::vec3(0.0f), glm::vec3(2.0f, 1.0f, 1.0f));
			}
			return Render(scene, camera, mode);
		};
		const ReadbackImage whole = render(worldMaterial, false, GPUDrivenMode::Auto);
		const ReadbackImage split = render(worldMaterial, true, GPUDrivenMode::Auto);
		// The boxes' vertices differ from the long box's, so their interpolated positions may round differently: a pixel a
		// rounding error away from a texel's edge may fall on its other side.
		CHECK(DifferingShare(whole, split) <= c_RoundingShare);
		// The CPU path draws the same pixels.
		CHECK(DifferingShare(split, render(worldMaterial, true, GPUDrivenMode::Off)) == 0.0);
		CHECK(DifferingShare(whole, render(worldMaterial, false, GPUDrivenMode::Off)) == 0.0);
		// In the boxes' own axes each starts its tiles at its own center: the split boxes break the pattern.
		const ReadbackImage objectWhole = render(objectMaterial, false, GPUDrivenMode::Auto);
		const ReadbackImage objectSplit = render(objectMaterial, true, GPUDrivenMode::Auto);
		CHECK(DifferingShare(objectWhole, objectSplit) > 0.02);
		CHECK(DifferingShare(objectSplit, render(objectMaterial, true, GPUDrivenMode::Off)) == 0.0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Box world 20 kilometers from the origin looks as it does at the origin")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		// Fine noise of 32 x 32 texels, sampled nearest and magnified: a texel spans several pixels, so a shift of a small part
		// of a texel moves its edges by a pixel.
		std::mt19937 random(7);
		std::vector<uint8_t> pixels;
		for (uint32_t texel = 0; texel < 32 * 32; texel++)
		{
			const uint8_t value = static_cast<uint8_t>(random() & 0xFFu);
			AppendPixel(pixels, value, static_cast<uint8_t>(255 - value), static_cast<uint8_t>((value * 7) & 0xFF), 255);
		}
		const AssetHandle texture = assets.AddTexture(32, 32, pixels, TextureFormat::RGBA8);
		// Tilings exact in binary that put whole tiles in 20 km, so the pattern lies on the geometry as it does at the origin; at
		// 20 km a float holds positions to 2 mm, 0.15 of a texel here, so the camera's place in its tiles must come in double.
		MaterialProperties properties;
		properties.Unlit = true;
		properties.BaseColorMap = texture;
		properties.UVProjection = MaterialUVProjection::BoxWorld;
		properties.UVTiling = glm::vec2(1.25f, 2.5f);
		properties.UVOffset = glm::vec2(0.31f, 0.17f);
		const AssetHandle worldMaterial = assets.AddMaterial(properties);
		properties.UVProjection = MaterialUVProjection::BoxObject;
		const AssetHandle objectMaterial = assets.AddMaterial(properties);

		// A floor and a wall a little over a meter from the camera; every position exact as a float at 20 km too.
		const auto render = [&](const glm::vec3& offset, GPUDrivenMode mode)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddBox(scene, worldMaterial, offset + glm::vec3(0.0f, -0.5f, -1.0f), glm::vec3(4.0f, 1.0f, 4.0f));
			AddBox(scene, objectMaterial, offset + glm::vec3(0.75f, 0.5f, -2.0f), glm::vec3(1.5f, 2.0f, 0.5f));
			AddBox(scene, worldMaterial, offset + glm::vec3(-0.75f, 0.5f, -2.0f), glm::vec3(1.5f, 2.0f, 0.5f));
			SceneCamera camera = LookAt(offset + glm::vec3(0.125f, 0.875f, 0.375f), offset + glm::vec3(0.0f, 0.25f, -2.0f));
			return Render(scene, camera, mode);
		};
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(static_cast<int>(mode));
			const ReadbackImage origin = render(glm::vec3(0.0f), mode);
			const ReadbackImage farImage = render(glm::vec3(20'000.0f, 0.0f, -20'000.0f), mode);
			const double share = DifferingShare(origin, farImage);
			MESSAGE("20 km away: ", share * 100.0, "% of the pixels differ");
			CHECK(share <= c_RoundingShare);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A normal-mapped box lit from the side shades every face alike, as the cube's own tangents do")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		// Every texel's normal leans along the texture's u and v: a tangent frame with a wrong axis or sign turns it elsewhere, and
		// the face shades differently from the mesh's own frame.
		std::vector<uint8_t> pixels;
		for (int texel = 0; texel < 4; texel++)
			AppendPixel(pixels, 200, 56, 255, 255);
		const AssetHandle normalMap = assets.AddTexture(2, 2, pixels, TextureFormat::RGBA8, TextureFilter::Linear);
		std::vector<uint8_t> flatPixels;
		for (int texel = 0; texel < 4; texel++)
			AppendPixel(flatPixels, 128, 128, 255, 255);
		const AssetHandle flatMap = assets.AddTexture(2, 2, flatPixels, TextureFormat::RGBA8, TextureFilter::Linear);
		const auto addMaterial = [&](AssetHandle map, MaterialUVProjection projection)
		{
			MaterialProperties properties;
			properties.BaseColor = glm::vec4(0.6f, 0.6f, 0.6f, 1.0f);
			properties.Roughness = 1.0f;
			properties.NormalMap = map;
			properties.UVProjection = projection;
			return assets.AddMaterial(properties);
		};
		const AssetHandle boxMaterial = addMaterial(normalMap, MaterialUVProjection::BoxObject);
		const AssetHandle meshMaterial = addMaterial(normalMap, MaterialUVProjection::Mesh);
		const AssetHandle flatMaterial = addMaterial(flatMap, MaterialUVProjection::BoxObject);
		const SceneCamera camera = FrontView(1.5f);
		const glm::uvec2 center = FrontPixel(1.5f, 0.0f, 0.0f);

		// The light comes from the right and above the camera.
		const auto shade = [&](AssetHandle material, const glm::quat& rotation)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddSun(scene, glm::normalize(glm::vec3(-1.0f, -1.0f, -0.6f)), 2.0f, false);
			AddBox(scene, material, glm::vec3(0.0f), glm::vec3(1.0f), rotation);
			return PixelAt(Render(scene, camera), center.x, center.y);
		};
		const glm::u8vec3 first = shade(boxMaterial, FaceTowardCamera(c_CubeFaces[0]));
		for (size_t index = 0; index < c_CubeFaces.size(); index++)
		{
			CAPTURE(index);
			const glm::quat rotation = FaceTowardCamera(c_CubeFaces[index]);
			const glm::u8vec3 box = shade(boxMaterial, rotation);
			const glm::u8vec3 mesh = shade(meshMaterial, rotation);
			for (int channel = 0; channel < 3; channel++)
			{
				CHECK(std::abs(int(box[channel]) - int(first[channel])) <= 1);
				CHECK(std::abs(int(box[channel]) - int(mesh[channel])) <= 1);
			}
		}
		// The map's tilt shows: the face shades differently from its own normal.
		const glm::u8vec3 flat = shade(flatMaterial, FaceTowardCamera(c_CubeFaces[0]));
		CHECK(std::abs(int(first.r) - int(flat.r)) > 8);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Alpha-masked shadows follow the projection, and cached cascades are drawn again when it changes")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// The material in a pack, so that an edit can publish a new object of it (memory assets cannot be replaced); its mask, a
		// tile whose left half is cut out, in memory.
		constexpr AssetHandle c_Mask(0xE301);
		constexpr AssetHandle c_Plate(0xE302);
		MaterialProperties properties;
		properties.BaseColorMap = c_Mask;
		properties.AlphaMode = MaterialAlphaMode::Mask;
		properties.DoubleSided = true;
		const std::filesystem::path pack = WriteStreamingPack({
			StreamingPackAsset { c_Plate, AssetType::Material, "Materials/Plate.stmat", SerializeMaterial(properties) } });
		std::string error;
		const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack, &error);
		REQUIRE_MESSAGE(manager, error);
		AssetManager::SetActive(manager);
		for (const AssetHandle builtin : { BuiltinAssets::CubeMesh, BuiltinAssets::PlaneMesh, BuiltinAssets::DefaultMaterial })
			REQUIRE(manager->LoadAssetSync(builtin));
		TextureMip level0;
		level0.Width = 2;
		level0.Height = 1;
		AppendPixel(level0.Data, 255, 255, 255, 0);
		AppendPixel(level0.Data, 255, 255, 255, 255);
		TextureSpecification maskSpecification;
		maskSpecification.Format = TextureFormat::RGBA8;
		maskSpecification.Filter = TextureFilter::Nearest;
		maskSpecification.DebugName = "Mask";
		AssetMetadata maskMetadata;
		maskMetadata.Handle = c_Mask;
		maskMetadata.Name = "Mask";
		REQUIRE(manager->AddMemoryAsset(Texture::Create(maskSpecification, { level0 }), maskMetadata) == c_Mask);
		REQUIRE(manager->LoadAssetSync(c_Plate));

		// A thin plate 4 m long, 1 m over the ground; a sun from the front casts its shadow 1 m behind it (toward -Z).
		Scene scene;
		AddNeutralPostProcess(scene);
		AddSun(scene, glm::normalize(glm::vec3(0.0f, -1.0f, -1.0f)), 3.0f);
		Entity ground = AddMesh(scene, BuiltinAssets::PlaneMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ground");
		ground.GetComponent<TransformComponent>().Scale = glm::vec3(12.0f);
		ground.MarkModified<TransformComponent>();
		AddBox(scene, c_Plate, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(4.0f, 0.02f, 1.0f));
		// From straight above: the shadow lies beside the plate, from z = -0.5 to z = -1.5; the middle row runs through it.
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 10.0f, -1.0f), glm::vec3(0.0f, 0.0f, -1.0f), 6.0f);
		SceneRendererSpecification specification = ExactSpecification();
		REQUIRE(specification.CacheShadowCascades);
		SceneRenderer renderer(specification);
		renderer.SetViewportSize(c_Size, c_Size);
		const uint32_t row = c_Size / 2;
		const auto darkRuns = [&](const ReadbackImage& image)
		{
			uint32_t runs = 0;
			bool dark = false;
			// The row's first pixel lies on lit ground, beyond the plate's end.
			const int lit = PixelAt(image, 1, row).r;
			for (uint32_t x = 0; x < image.Width; x++)
			{
				const bool shadowed = PixelAt(image, x, row).r < lit / 2;
				if (shadowed && !dark)
					runs++;
				dark = shadowed;
			}
			return runs;
		};

		ReadbackImage image;
		for (int frame = 0; frame < 4; frame++)
			image = RenderToImage(renderer, scene, camera);
		// The mesh's coordinates lay one tile over the whole plate: half of it is cut out.
		CHECK(darkRuns(image) == 1);
		CHECK(renderer.GetStats().CachedCascadeMask != 0);

		// Box object lays a tile per meter: four shadow strips, from the first frame on. The cascades kept from the frames
		// before are drawn again, and kept again afterwards.
		properties.UVProjection = MaterialUVProjection::BoxObject;
		REQUIRE(manager->ReplaceLoadedAsset(c_Plate, Material::Create(properties)));
		image = RenderToImage(renderer, scene, camera);
		CHECK(darkRuns(image) == 4);
		for (int frame = 0; frame < 3; frame++)
			image = RenderToImage(renderer, scene, camera);
		CHECK(darkRuns(image) == 4);
		CHECK(renderer.GetStats().CachedCascadeMask != 0);

		AssetManager::SetActive(nullptr);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Box-projected draws take pipelines of their own, and opaque shadow casters stay together")
	{
		// The pixel shaders' box specialization keeps the box's code out of every other draw, which would cost them registers: a
		// box-projected cube and a mesh-projected one of the same mesh draw apart even where batches cross materials, on both
		// paths. Opaque casters run no pixel shader: their shadow draws stay one.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle texture = AddQuadrantTexture(assets);
		const AssetHandle meshMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::Mesh);
		const AssetHandle otherMeshMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::Mesh, glm::vec2(2.0f));
		const AssetHandle boxMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::BoxObject);

		const SceneCamera camera = LookAt(glm::vec3(0.0f, 3.0f, 8.0f), glm::vec3(0.0f, 0.0f, 0.0f));
		const auto counts = [&](AssetHandle secondMaterial, GPUDrivenMode mode)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			AddSun(scene, glm::normalize(glm::vec3(-0.3f, -1.0f, -0.4f)), 3.0f);
			AddBox(scene, meshMaterial, glm::vec3(-1.5f, 0.0f, 0.0f), glm::vec3(1.0f));
			AddBox(scene, secondMaterial, glm::vec3(1.5f, 0.0f, 0.0f), glm::vec3(1.0f));
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			specification.BatchAcrossMaterials = true;
			specification.CacheShadowCascades = false; // Every frame draws its cascades
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			for (int frame = 0; frame < 3; frame++)
				RenderToImage(renderer, scene, camera);
			REQUIRE(renderer.GetStats().GPUDriven == (mode == GPUDrivenMode::Auto));
			const DrawnCounts drawn = GetDrawnCounts(renderer);
			CHECK(drawn.Instances == 2);
			return drawn;
		};
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			const DrawnCounts meshOnly = counts(otherMeshMaterial, mode);
			const DrawnCounts withBox = counts(boxMaterial, mode);
			CHECK(meshOnly.Draws == 1);
			CHECK(withBox.Draws == 2);
			CHECK(meshOnly.ShadowDraws > 0);
			CHECK(withBox.ShadowDraws == meshOnly.ShadowDraws);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
