#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TextureStreamingTestUtils.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/RendererComponents.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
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

	// A mask of one tile, sampled nearest: its left half cut out (alpha 0), its right half solid; or, `alongV`, its top half cut
	// out and its bottom half solid.
	Ref<Texture> CreateHalfMask(bool alongV = false)
	{
		TextureMip level0;
		level0.Width = alongV ? 1 : 2;
		level0.Height = alongV ? 2 : 1;
		AppendPixel(level0.Data, 255, 255, 255, 0);
		AppendPixel(level0.Data, 255, 255, 255, 255);
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA8;
		specification.Filter = TextureFilter::Nearest;
		specification.DebugName = "Mask";
		return Texture::Create(specification, { level0 });
	}

	AssetMetadata MaskMetadata(AssetHandle handle)
	{
		AssetMetadata metadata;
		metadata.Handle = handle;
		metadata.Name = "Mask";
		return metadata;
	}

	// Fine noise of `texels` x `texels`, sampled nearest: a texel's edge shows where a projection lays it to a pixel.
	AssetHandle AddNoiseTexture(SceneTestAssets& assets, uint32_t texels, uint32_t seed)
	{
		std::mt19937 random(seed);
		std::vector<uint8_t> pixels;
		for (uint32_t texel = 0; texel < texels * texels; texel++)
		{
			const uint8_t value = static_cast<uint8_t>(random() & 0xFFu);
			AppendPixel(pixels, value, static_cast<uint8_t>(255 - value), static_cast<uint8_t>((value * 7) & 0xFF), 255);
		}
		return assets.AddTexture(texels, texels, pixels, TextureFormat::RGBA8);
	}

	// The share of pixels in a region whose channels differ, `b` read `shift` pixels to the right of `a`.
	double DifferingShareShifted(const ReadbackImage& a, const ReadbackImage& b, int shift, const glm::uvec2& minimum, const glm::uvec2& maximum)
	{
		size_t differing = 0;
		size_t compared = 0;
		for (uint32_t y = minimum.y; y < maximum.y; y++)
		{
			for (uint32_t x = minimum.x; x < maximum.x; x++)
			{
				const glm::u8vec3 left = PixelAt(a, x, y);
				const glm::u8vec3 right = PixelAt(b, static_cast<uint32_t>(static_cast<int>(x) + shift), y);
				differing += left != right ? 1u : 0u;
				compared++;
			}
		}
		return static_cast<double>(differing) / static_cast<double>(std::max<size_t>(compared, 1));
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
			const double share = DifferingShare(meshImage, boxImage);
			MESSAGE("Face ", index, ": ", share * 100.0, "% of the pixels differ from the mesh's coordinates");
			CHECK(share <= c_RoundingShare);
			const glm::uvec2 topLeft = FrontPixel(c_Height, -0.25f, 0.25f);
			const glm::uvec2 bottomRight = FrontPixel(c_Height, 0.25f, -0.25f);
			CHECK(Classify(PixelAt(boxImage, topLeft.x, topLeft.y)) == Quadrant::Red);
			CHECK(Classify(PixelAt(boxImage, bottomRight.x, topLeft.y)) == Quadrant::Green);
			CHECK(Classify(PixelAt(boxImage, topLeft.x, bottomRight.y)) == Quadrant::Blue);
			CHECK(Classify(PixelAt(boxImage, bottomRight.x, bottomRight.y)) == Quadrant::White);
			boxImages.push_back(boxImage);
		}
		for (size_t index = 1; index < boxImages.size(); index++)
			CHECK(DifferingShare(boxImages[0], boxImages[index]) <= c_RoundingShare);

		// A mirrored cube (negative scale) shows its mesh coordinates mirrored, the box projection upright.
		Scene mirrored;
		AddNeutralPostProcess(mirrored);
		AddBox(mirrored, boxMaterial, glm::vec3(0.0f), glm::vec3(-1.0f, 1.0f, 1.0f));
		const ReadbackImage mirroredImage = Render(mirrored, camera);
		// The CPU path's mirrored pipelines carry the box key apart from the GPU-driven buckets.
		CHECK(DifferingShare(mirroredImage, Render(mirrored, camera, GPUDrivenMode::Off)) == 0.0);
		const glm::uvec2 topLeft = FrontPixel(c_Height, -0.25f, 0.25f);
		CHECK(Classify(PixelAt(mirroredImage, topLeft.x, topLeft.y)) == Quadrant::Red);
		CHECK(DifferingShare(boxImages[0], mirroredImage) <= c_RoundingShare);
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

	TEST_CASE("Alpha-masked shadows follow the projection, and cached sun and spot shadows are drawn again when it changes, on both paths")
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
		REQUIRE(manager->AddMemoryAsset(CreateHalfMask(), MaskMetadata(c_Mask)) == c_Mask);
		REQUIRE(manager->LoadAssetSync(c_Plate));

		enum class Light
		{
			Sun,
			Spot
		};
		for (const Light kind : { Light::Sun, Light::Spot })
		{
			for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
			{
				CAPTURE(kind == Light::Sun);
				CAPTURE(mode == GPUDrivenMode::Auto);
				properties.UVProjection = MaterialUVProjection::Mesh;
				REQUIRE(manager->ReplaceLoadedAsset(c_Plate, Material::Create(properties)));
				// A thin plate 3 m long, 1 m over the ground. The sun from the front casts its shadow 1 m behind it (toward -Z), the
				// spot light 2 m in front of it and 2 m higher behind it, half as large again: the shadow lies beside the plate, from
				// z = -0.5 to z = -1.5 (the sun's) or z = -0.25 to z = -1.75 (the spot's); the middle row runs through it.
				Scene scene;
				AddNeutralPostProcess(scene);
				if (kind == Light::Sun)
				{
					AddSun(scene, glm::normalize(glm::vec3(0.0f, -1.0f, -1.0f)), 3.0f);
				}
				else
				{
					Entity spot = scene.CreateEntity("Spot");
					spot.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 2.0f);
					spot.GetComponent<TransformComponent>().Rotation = Math::LookRotation(glm::normalize(glm::vec3(0.0f, -1.0f, -1.0f)));
					SpotLightComponent& light = spot.AddComponent<SpotLightComponent>();
					light.Intensity = 400.0f;
					light.Range = 20.0f;
					light.InnerConeAngle = 55.0f;
					light.OuterConeAngle = 60.0f;
					light.CastShadows = true;
				}
				Entity ground = AddMesh(scene, BuiltinAssets::PlaneMesh, BuiltinAssets::DefaultMaterial, glm::vec3(0.0f), "Ground");
				ground.GetComponent<TransformComponent>().Scale = glm::vec3(12.0f);
				ground.MarkModified<TransformComponent>();
				AddBox(scene, c_Plate, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(3.0f, 0.02f, 1.0f));
				const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 10.0f, -1.0f), glm::vec3(0.0f, 0.0f, -1.0f), 6.0f);
				SceneRendererSpecification specification = ExactSpecification();
				specification.GPUDriven = mode;
				REQUIRE(specification.CacheShadowCascades);
				SceneRenderer renderer(specification);
				renderer.SetViewportSize(c_Size, c_Size);
				SceneRenderOptions options;
				options.AdaptationSeconds = 1.0f / 30.0f; // A spot shadow fades in over frames this far apart
				const uint32_t row = c_Size / 2;
				const auto darkRuns = [&](const ReadbackImage& image)
				{
					uint32_t runs = 0;
					bool dark = false;
					// The brightest of the row is lit ground beyond the plate's ends.
					int lit = 0;
					for (uint32_t x = 0; x < image.Width; x++)
						lit = std::max(lit, int(PixelAt(image, x, row).r));
					for (uint32_t x = 0; x < image.Width; x++)
					{
						const bool shadowed = PixelAt(image, x, row).r < lit / 3;
						if (shadowed && !dark)
							runs++;
						dark = shadowed;
					}
					return runs;
				};
				const auto settle = [&]()
				{
					ReadbackImage image;
					for (int frame = 0; frame < static_cast<int>(SceneRenderer::c_LocalShadowFadeFrames) + 4; frame++)
						image = RenderToImage(renderer, scene, camera, options);
					return image;
				};
				// Whether the frame kept its shadows from the frame before: the sun's cascades on the GPU-driven path (the CPU path
				// draws them every frame), the spot's view on both.
				const auto kept = [&]()
				{
					const SceneRendererStats& stats = renderer.GetStats();
					if (kind == Light::Sun)
						return mode == GPUDrivenMode::Auto ? stats.CachedCascadeMask != 0 : stats.CachedCascadeMask == 0;
					return stats.LocalShadowViewsDrawn == 0;
				};

				// The mesh's coordinates lay one tile over the whole plate: half of it is cut out.
				CHECK(darkRuns(settle()) == 1);
				CHECK(kept());

				// Box object lays a tile per meter (from x = -1.5: the plate's halves at -1 to -0.5, 0 to 0.5 and 1 to 1.5 are
				// solid): three shadow strips, from the first frame on. The cached shadows of the frames before are drawn again, and
				// kept again afterwards.
				properties.UVProjection = MaterialUVProjection::BoxObject;
				REQUIRE(manager->ReplaceLoadedAsset(c_Plate, Material::Create(properties)));
				CHECK(darkRuns(RenderToImage(renderer, scene, camera, options)) == 3);
				CHECK(darkRuns(settle()) == 3);
				CHECK(kept());

				// Box world starts its tiles at the world's origin: the halves at -1.5 to -1, -0.5 to 0 and 0.5 to 1 are solid.
				properties.UVProjection = MaterialUVProjection::BoxWorld;
				REQUIRE(manager->ReplaceLoadedAsset(c_Plate, Material::Create(properties)));
				const ReadbackImage world = RenderToImage(renderer, scene, camera, options);
				CHECK(darkRuns(world) == 3);
				CHECK(darkRuns(settle()) == 3);

				// And back: the box buckets and pipelines go, and the shadows follow.
				properties.UVProjection = MaterialUVProjection::Mesh;
				REQUIRE(manager->ReplaceLoadedAsset(c_Plate, Material::Create(properties)));
				CHECK(darkRuns(RenderToImage(renderer, scene, camera, options)) == 1);
				CHECK(darkRuns(settle()) == 1);
				CHECK(kept());
			}
		}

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

	TEST_CASE("Box world lies fixed in the world: Box object's image at the origin, still as the camera moves, each renderer's own camera")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle texture = AddNoiseTexture(assets, 16, 11);
		const glm::vec2 tiling(1.3f, 0.7f);
		MaterialProperties properties;
		properties.Unlit = true;
		properties.BaseColorMap = texture;
		properties.UVTiling = tiling;
		properties.UVOffset = glm::vec2(0.2f, 0.1f);
		properties.UVProjection = MaterialUVProjection::BoxObject;
		const AssetHandle objectMaterial = assets.AddMaterial(properties);
		// Box object centers the texture on the entity: at the origin, unturned and unscaled, its coordinates are the world's plus
		// half a tile.
		properties.UVProjection = MaterialUVProjection::BoxWorld;
		properties.UVOffset += 0.5f * tiling;
		const AssetHandle worldMaterial = assets.AddMaterial(properties);

		// 1. From a camera a fraction of a tile away along every axis, Box world at the origin is Box object there: every part of
		// the camera's offset is applied, with its sign, to its axis.
		const SceneCamera oblique = LookAt(glm::vec3(3.3f, 2.7f, 5.1f), glm::vec3(0.0f));
		const auto cube = [&](Scene& scene, AssetHandle material)
		{
			AddNeutralPostProcess(scene);
			AddBox(scene, material, glm::vec3(0.0f), glm::vec3(1.0f));
		};
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			Scene objectScene;
			cube(objectScene, objectMaterial);
			Scene worldScene;
			cube(worldScene, worldMaterial);
			const double share = DifferingShare(Render(objectScene, oblique, mode), Render(worldScene, oblique, mode));
			MESSAGE("Box world against Box object at the origin: ", share * 100.0, "% of the pixels differ");
			CHECK(share <= c_RoundingShare);
		}

		// 2. A wall seen straight on by an orthographic camera that moves sideways by 7 pixels (a fraction of a tile): the pattern
		// stays on the wall, so the image moves by those 7 pixels; and the renderer that drew the first camera draws the second as
		// a new one does.
		Scene wall;
		AddNeutralPostProcess(wall);
		AddBox(wall, worldMaterial, glm::vec3(0.0f), glm::vec3(6.0f, 6.0f, 1.0f));
		constexpr float c_Height = 4.0f;
		constexpr int c_Shift = 7;
		const float shift = static_cast<float>(c_Shift) * c_Height / static_cast<float>(c_Size);
		const SceneCamera first = OrthographicLookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f), c_Height);
		const SceneCamera second = OrthographicLookAt(glm::vec3(shift, 0.0f, 10.0f), glm::vec3(shift, 0.0f, 0.0f), c_Height);
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			SceneRenderer moving(specification);
			moving.SetViewportSize(c_Size, c_Size);
			ReadbackImage before;
			for (int frame = 0; frame < 3; frame++)
				before = RenderToImage(moving, wall, first);
			ReadbackImage after;
			for (int frame = 0; frame < 3; frame++)
				after = RenderToImage(moving, wall, second);
			const double moved = DifferingShareShifted(after, before, c_Shift, glm::uvec2(0, 0), glm::uvec2(c_Size - c_Shift, c_Size));
			MESSAGE("The wall's pattern after the camera moved, against the first image ", c_Shift, " pixels on: ", moved * 100.0, "% differ");
			CHECK(moved <= c_RoundingShare);
			// Fixed to the screen instead, it would not move with the wall.
			CHECK(DifferingShare(after, before) > 0.5);
			CHECK(DifferingShare(after, Render(wall, second, mode)) == 0.0);

			// 3. Two renderers of the scene with cameras at different fractions of a tile, drawn in turn: each draws its own
			// camera's image.
			SceneRenderer left(specification);
			SceneRenderer right(specification);
			left.SetViewportSize(c_Size, c_Size);
			right.SetViewportSize(c_Size, c_Size);
			ReadbackImage leftImage;
			ReadbackImage rightImage;
			for (int frame = 0; frame < 3; frame++)
			{
				leftImage = RenderToImage(left, wall, first);
				rightImage = RenderToImage(right, wall, second);
			}
			CHECK(DifferingShare(leftImage, before) == 0.0);
			CHECK(DifferingShare(rightImage, after) == 0.0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Box projections pick their mip levels from their own derivatives, as the mesh's coordinates do")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		// 64 texels and their levels, each a color of its own, sampled nearest (between levels too): a pixel's color is the level
		// it read.
		constexpr std::array<glm::u8vec3, 7> c_LevelColors = { { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 0 }, { 255, 0, 255 },
			{ 0, 255, 255 }, { 255, 255, 255 } } };
		std::vector<TextureMip> mips;
		for (uint32_t level = 0; level < c_LevelColors.size(); level++)
		{
			TextureMip mip;
			mip.Width = 64u >> level;
			mip.Height = 64u >> level;
			for (uint32_t texel = 0; texel < mip.Width * mip.Height; texel++)
				AppendPixel(mip.Data, c_LevelColors[level].r, c_LevelColors[level].g, c_LevelColors[level].b, 255);
			mips.push_back(std::move(mip));
		}
		TextureSpecification specification;
		specification.Format = TextureFormat::RGBA8;
		specification.Filter = TextureFilter::Nearest;
		specification.DebugName = "Levels";
		const AssetHandle texture = assets.Add(Texture::Create(specification, std::move(mips)), "Levels");
		// Two tiles per meter: a 1 m face lays 128 texels over its pixels.
		const AssetHandle meshMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::Mesh, glm::vec2(2.0f));
		const AssetHandle boxMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::BoxObject, glm::vec2(2.0f));
		// 5 m in view: a 1 m face covers 25.6 pixels, 5 texels a pixel (level 2.3: level 2). Turned 45 degrees, each face's
		// texels crowd 7 to a pixel sideways (level 2.8: level 3).
		constexpr float c_Height = 5.0f;
		const SceneCamera camera = FrontView(c_Height);
		const glm::uvec2 center = FrontPixel(c_Height, 0.0f, 0.0f);
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			for (const float turn : { 0.0f, 45.0f })
			{
				CAPTURE(mode == GPUDrivenMode::Auto);
				CAPTURE(turn);
				const glm::quat rotation = glm::angleAxis(glm::radians(turn), glm::vec3(0.0f, 1.0f, 0.0f));
				Scene meshScene;
				AddNeutralPostProcess(meshScene);
				AddBox(meshScene, meshMaterial, glm::vec3(0.0f), glm::vec3(1.0f), rotation);
				Scene boxScene;
				AddNeutralPostProcess(boxScene);
				AddBox(boxScene, boxMaterial, glm::vec3(0.0f), glm::vec3(1.0f), rotation);
				const ReadbackImage meshImage = Render(meshScene, camera, mode);
				const ReadbackImage boxImage = Render(boxScene, camera, mode);
				// Off the center's edge between the turned cube's faces.
				const glm::uvec2 probe = turn == 0.0f ? center : center - glm::uvec2(4, 0);
				const auto level = [&](const ReadbackImage& image)
				{
					const glm::ivec3 color(PixelAt(image, probe.x, probe.y));
					size_t nearest = 0;
					int nearestDistance = std::numeric_limits<int>::max();
					for (size_t index = 0; index < c_LevelColors.size(); index++)
					{
						const glm::ivec3 difference = color - glm::ivec3(c_LevelColors[index]);
						const int distance = difference.x * difference.x + difference.y * difference.y + difference.z * difference.z;
						if (distance < nearestDistance)
						{
							nearest = index;
							nearestDistance = distance;
						}
					}
					return nearest;
				};
				CHECK(level(meshImage) == (turn == 0.0f ? 2u : 3u));
				CHECK(level(boxImage) == (turn == 0.0f ? 2u : 3u));
				CHECK(DifferingShare(meshImage, boxImage) <= c_RoundingShare);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Alpha-masked box surfaces cut out alike in the view, the entity ids and the selection outline, and blended ones lay their texture in meters")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const AssetHandle mask = assets.Add(CreateHalfMask(), "Mask");
		MaterialProperties masked;
		masked.Unlit = true;
		masked.BaseColorMap = mask;
		masked.AlphaMode = MaterialAlphaMode::Mask;
		masked.UVProjection = MaterialUVProjection::BoxObject;
		const AssetHandle maskedMaterial = assets.AddMaterial(masked);
		MaterialProperties blended;
		blended.Unlit = true;
		blended.BaseColorMap = AddQuadrantTexture(assets);
		blended.AlphaMode = MaterialAlphaMode::Blend;
		blended.UVProjection = MaterialUVProjection::BoxObject;
		const AssetHandle blendedMaterial = assets.AddMaterial(blended);

		// A plate 4 m long seen from above: a tile per meter from its center, so the halves at -1.5 to -1, -0.5 to 0, 0.5 to 1 and
		// 1.5 to 2 are solid (the mesh's coordinates would lay one tile over it, one solid half).
		Scene scene;
		AddNeutralPostProcess(scene);
		Entity plate = AddBox(scene, maskedMaterial, glm::vec3(0.0f), glm::vec3(4.0f, 0.02f, 1.0f));
		const SceneCamera above = OrthographicLookAt(glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f), 6.0f);
		const uint32_t row = c_Size / 2;
		const auto isPlate = [](const glm::u8vec3& color) { return color.r > 200 && color.g > 200 && color.b > 200; };
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			REQUIRE(specification.EntityIDs);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			ReadbackImage image;
			for (int frame = 0; frame < 3; frame++)
				image = RenderToImage(renderer, scene, above);
			// The view (prepass and forward pass discard alike: the forward pass tests depth for equality) shows four solid strips,
			// and the prepass writes the plate's id exactly where they are.
			uint32_t strips = 0;
			for (uint32_t x = 0; x < c_Size; x++)
				strips += isPlate(PixelAt(image, x, row)) && (x == 0 || !isPlate(PixelAt(image, x - 1, row))) ? 1u : 0u;
			CHECK(strips == 4);
			ReadbackImage ids;
			REQUIRE(Renderer::ReadTexture(renderer.GetEntityIDTexture(), ids));
			uint32_t plateIDs = 0;
			uint32_t mismatches = 0;
			for (uint32_t x = 0; x < c_Size; x++)
			{
				uint32_t id = 0;
				std::memcpy(&id, ids.Pixels.data() + (static_cast<size_t>(row) * ids.Width + x) * sizeof(uint32_t), sizeof(uint32_t));
				const bool idIsPlate = id == static_cast<uint32_t>(plate.GetHandle()) + 1;
				plateIDs += idIsPlate ? 1u : 0u;
				mismatches += idIsPlate != isPlate(PixelAt(image, x, row)) ? 1u : 0u;
			}
			CHECK(plateIDs > c_Size / 5);
			CHECK(mismatches == 0);

			// Selected, it is outlined around each strip: the outline's color lies in every gap between them.
			const Entity selection[] = { plate };
			SceneRenderOptions options;
			options.SelectedEntities = selection;
			options.SelectionColor = glm::vec4(1.0f, 0.0f, 1.0f, 1.0f);
			options.OutlineWidth = 2;
			const ReadbackImage outlined = RenderToImage(renderer, scene, above, options);
			CHECK(renderer.GetStats().OutlinedEntities == 1);
			std::vector<uint32_t> outlineInGaps;
			bool inPlate = false;
			bool seenPlate = false;
			uint32_t outline = 0;
			for (uint32_t x = 0; x < c_Size; x++)
			{
				const glm::u8vec3 color = PixelAt(outlined, x, row);
				if (isPlate(color))
				{
					if (!inPlate && seenPlate)
						outlineInGaps.push_back(outline);
					inPlate = true;
					seenPlate = true;
					outline = 0;
				}
				else
				{
					inPlate = false;
					outline += color.r > 200 && color.g < 60 && color.b > 200 ? 1u : 0u;
				}
			}
			REQUIRE(outlineInGaps.size() == 3);
			for (const uint32_t pixels : outlineInGaps)
				CHECK(pixels >= 2);
		}

		// A blended box stretched to 4 m keeps a tile per meter, as an opaque one does: eight halves along the row.
		const SceneCamera front = FrontView(6.0f);
		const uint32_t frontRow = FrontPixel(6.0f, 0.0f, 0.25f).y;
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			Scene blendedScene;
			AddNeutralPostProcess(blendedScene);
			AddBox(blendedScene, blendedMaterial, glm::vec3(0.0f), glm::vec3(4.0f, 1.0f, 1.0f));
			CHECK(CountRuns(Render(blendedScene, front, mode), frontRow).Count == 8);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A rect light's front and back shadow views of an alpha-masked box caster cut its holes where the view does")
	{
		// The back faces' views (Pass::LocalShadowBack*) cull the front faces: the box projection reads each face's own side, so
		// the back faces' holes lie under the front faces'. Box object on a plate cut from the built-in cube (1 m along X and Z)
		// reads the cube's own coordinates on its top and bottom: its views are the same plate's with the Mesh projection.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::PlaneMesh));
		// Cut out along v: on the plate's top and bottom v runs along Z, mirrored between the two when a face's side is wrong.
		const AssetHandle mask = assets.Add(CreateHalfMask(true), "Mask");
		const auto plateMaterial = [&](MaterialUVProjection projection, MaterialAlphaMode alpha)
		{
			MaterialProperties properties;
			properties.BaseColorMap = mask;
			properties.AlphaMode = alpha;
			properties.UVProjection = projection;
			return assets.AddMaterial(properties);
		};
		const AssetHandle boxMaterial = plateMaterial(MaterialUVProjection::BoxObject, MaterialAlphaMode::Mask);
		const AssetHandle meshMaterial = plateMaterial(MaterialUVProjection::Mesh, MaterialAlphaMode::Mask);
		const AssetHandle solidMaterial = plateMaterial(MaterialUVProjection::Mesh, MaterialAlphaMode::Opaque);
		MaterialProperties floorProperties;
		floorProperties.Roughness = 1.0f;
		const AssetHandle floorMaterial = assets.AddMaterial(floorProperties);
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 4.0f, 5.0f), glm::vec3(0.0f));

		struct Atlases
		{
			ReadbackImage Front;
			ReadbackImage Back;
		};
		const auto draw = [&](AssetHandle material, GPUDrivenMode mode)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			Entity floor = AddMesh(scene, BuiltinAssets::PlaneMesh, floorMaterial, glm::vec3(0.0f), "Floor");
			floor.GetComponent<TransformComponent>().Scale = glm::vec3(8.0f);
			floor.MarkModified<TransformComponent>();
			AddBox(scene, material, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.2f, 1.0f));
			Entity lamp = scene.CreateEntity("Panel");
			lamp.GetComponent<TransformComponent>().Translation = glm::vec3(0.2f, 2.5f, 0.1f);
			// Facing down (-Z, the way it shines, along -Y).
			lamp.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
			RectLightComponent& light = lamp.AddComponent<RectLightComponent>();
			light.Width = 0.5f;
			light.Height = 0.5f;
			light.Intensity = 1000.0f;
			light.Range = 10.0f;
			light.CastShadows = true;
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			SceneRenderOptions options;
			options.AdaptationSeconds = 1.0f / 30.0f;
			for (int frame = 0; frame < static_cast<int>(SceneRenderer::c_LocalShadowFadeFrames) + 4; frame++)
				RenderToImage(renderer, scene, camera, options);
			REQUIRE(renderer.GetStats().AreaShadowMasks == 1);
			REQUIRE(renderer.GetLocalShadowAtlas() != nullptr);
			REQUIRE(renderer.GetLocalShadowBackAtlas() != nullptr);
			Atlases atlases;
			REQUIRE(Renderer::ReadTexture(renderer.GetLocalShadowAtlas(), atlases.Front));
			REQUIRE(Renderer::ReadTexture(renderer.GetLocalShadowBackAtlas(), atlases.Back));
			return atlases;
		};
		// The texels of two atlases (of one layout) that differ.
		const auto differing = [](const ReadbackImage& a, const ReadbackImage& b)
		{
			REQUIRE(a.Pixels.size() == b.Pixels.size());
			size_t texels = 0;
			const size_t stride = std::max<size_t>(a.BytesPerPixel, 1);
			for (size_t offset = 0; offset < a.Pixels.size(); offset += stride)
				texels += std::memcmp(a.Pixels.data() + offset, b.Pixels.data() + offset, stride) != 0 ? 1u : 0u;
			return texels;
		};
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			const Atlases box = draw(boxMaterial, mode);
			const Atlases mesh = draw(meshMaterial, mode);
			const Atlases solid = draw(solidMaterial, mode);
			// The holes show in both views (the solid plate's differ)...
			CHECK(differing(mesh.Front, solid.Front) > 100);
			CHECK(differing(mesh.Back, solid.Back) > 100);
			// ...and lie alike for the box projection.
			const size_t front = differing(box.Front, mesh.Front);
			const size_t back = differing(box.Back, mesh.Back);
			MESSAGE("Box object's shadow views against the mesh's: ", front, " front and ", back, " back texels differ");
			CHECK(front <= 16);
			CHECK(back <= 16);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Box-projected materials stream by the world's pixels, on the CPU and in the GPU's feedback")
	{
		// A box projection lays one texture coordinate per meter whatever the mesh's coordinates: a 10 m box asks for its texture
		// at the pixels a meter covers, where the mesh's coordinates stretched over it ask for the levels of its sparsest faces.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		REQUIRE(assets.Manager->LoadAssetSync(BuiltinAssets::CubeMesh));
		const auto material = [&](MaterialUVProjection projection, uint8_t shade)
		{
			MaterialProperties properties;
			properties.Unlit = true;
			properties.BaseColorMap = assets.AddSolidTexture({ shade, 100, 50, 255 }, TextureFormat::RGBA8SRGB);
			properties.UVProjection = projection;
			return assets.AddMaterial(properties);
		};
		const AssetHandle unitMesh = material(MaterialUVProjection::Mesh, 10);
		const AssetHandle longMesh = material(MaterialUVProjection::Mesh, 20);
		const AssetHandle longObject = material(MaterialUVProjection::BoxObject, 30);
		const AssetHandle longWorld = material(MaterialUVProjection::BoxWorld, 40);
		Scene scene;
		AddNeutralPostProcess(scene);
		AddBox(scene, unitMesh, glm::vec3(0.0f, 3.0f, 0.0f), glm::vec3(1.0f));
		AddBox(scene, longMesh, glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(10.0f, 1.0f, 1.0f));
		AddBox(scene, longObject, glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(10.0f, 1.0f, 1.0f));
		AddBox(scene, longWorld, glm::vec3(0.0f, -3.0f, 0.0f), glm::vec3(10.0f, 1.0f, 1.0f));
		// Orthographic: a meter covers the same pixels everywhere in view.
		const SceneCamera camera = OrthographicLookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f), 12.0f);

		// Renderers that stream (the uses are what streaming reads).
		SceneRendererSpecification marksSpecification;
		marksSpecification.GPUDriven = GPUDrivenMode::Off;
		SceneRenderer marks(marksSpecification);
		marks.SetViewportSize(c_Size, c_Size);
		REQUIRE(marks.Render(scene, camera));
		std::map<AssetHandle, float> cpu;
		for (const VisibleMaterialUse& use : marks.GetVisibleMaterials())
			cpu[use.Material] = use.UVPixels;
		REQUIRE(cpu.size() == 4);
		CHECK(cpu[unitMesh] > 0.0f);
		CHECK(cpu[longObject] == doctest::Approx(cpu[unitMesh]).epsilon(1e-4));
		CHECK(cpu[longWorld] == doctest::Approx(cpu[unitMesh]).epsilon(1e-4));
		CHECK(cpu[longMesh] > 3.0f * cpu[unitMesh]);

		if (!Renderer::GetGraphicsDevice().GetInfo().SupportsDrawIndirectFirstInstance)
			return;
		SceneRendererSpecification feedbackSpecification;
		feedbackSpecification.VisibilityFeedback = true;
		SceneRenderer feedback(feedbackSpecification);
		feedback.SetViewportSize(c_Size, c_Size);
		bool fromFeedback = false;
		for (int frame = 0; frame < 60 && !fromFeedback; frame++)
		{
			REQUIRE(gpu.GetDevice().BeginFrame());
			Renderer::BeginFrame();
			assets.Manager->Update();
			REQUIRE(feedback.Render(scene, camera));
			gpu.GetDevice().EndFrame();
			feedback.ResolveGPUStats(true);
			fromFeedback = feedback.GetStats().FeedbackRequests;
		}
		REQUIRE(fromFeedback);
		std::map<AssetHandle, float> gpuUses;
		for (const VisibleMaterialUse& use : feedback.GetVisibleMaterials())
			gpuUses[use.Material] = use.UVPixels;
		REQUIRE(gpuUses.size() == 4);
		for (const AssetHandle handle : { unitMesh, longMesh, longObject, longWorld })
		{
			CAPTURE(handle);
			CHECK(gpuUses[handle] == doctest::Approx(cpu[handle]).epsilon(1e-4));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Posed skinned meshes keep their texture coordinates under a box projection, and stream by them")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Ref<Mesh> tube = CreateSkinnedTube({ .Joints = 3, .RingsPerJoint = 4, .Sides = 12, .JointLength = 1.0f, .Radius = 0.25f, .BlendWeights = false });
		// The bind pose (every palette entry the identity): the posed tube lies where the tube itself does.
		std::vector<glm::mat4> pose(3);
		for (uint32_t joint = 0; joint < 3; joint++)
			pose[joint] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, static_cast<float>(joint), 0.0f));
		const AssetHandle skinnedMesh = assets.Add(tube, "Tube");
		const AssetHandle texture = AddQuadrantTexture(assets);
		const AssetHandle meshMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::Mesh, glm::vec2(2.0f));
		const AssetHandle boxMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::BoxObject, glm::vec2(2.0f));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 1.5f, 5.0f), glm::vec3(0.0f, 1.5f, 0.0f));

		struct Drawn
		{
			ReadbackImage Image;
			float UVPixels = 0.0f;
		};
		const auto draw = [&](AssetHandle material, bool posed, GPUDrivenMode mode)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			Entity arm = AddMesh(scene, skinnedMesh, material, glm::vec3(0.0f), "Arm");
			TestSkinningPoses poses;
			if (posed)
			{
				arm.AddComponent<SkinComponent>().Animator = arm.GetUUID();
				poses.Poses[arm.GetHandle()] = pose;
				REQUIRE(scene.RegisterService<ISkinningPoses>(poses));
			}
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = mode;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			Drawn drawn;
			for (int frame = 0; frame < 3; frame++)
				drawn.Image = RenderToImage(renderer, scene, camera);
			CHECK(GetDrawnCounts(renderer).SkinnedInstances == (posed ? 1u : 0u));
			if (mode == GPUDrivenMode::Off)
			{
				const std::span<const VisibleMaterialUse> uses = renderer.GetVisibleMaterials();
				REQUIRE(uses.size() == 1);
				drawn.UVPixels = uses[0].UVPixels;
			}
			if (posed)
				scene.UnregisterService<ISkinningPoses>(poses);
			return drawn;
		};
		for (const GPUDrivenMode mode : { GPUDrivenMode::Auto, GPUDrivenMode::Off })
		{
			CAPTURE(mode == GPUDrivenMode::Auto);
			const Drawn posedMesh = draw(meshMaterial, true, mode);
			const Drawn posedBox = draw(boxMaterial, true, mode);
			CHECK(DifferingShare(posedMesh.Image, posedBox.Image) == 0.0);
			if (mode == GPUDrivenMode::Off)
				CHECK(posedBox.UVPixels == doctest::Approx(posedMesh.UVPixels).epsilon(1e-4));
			// The same tube unposed is a static mesh: the box lays its texture in meters (it would slide over a posed surface).
			const Drawn staticBox = draw(boxMaterial, false, mode);
			CHECK(DifferingShare(posedBox.Image, staticBox.Image) > 0.05);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("On the CPU path, box-projected and mesh-projected draws of many meshes take one pipeline state each")
	{
		// The sort key puts the box projection among the pipeline state, above the mesh: draws of one state stay together, and
		// each pass binds the box pipelines once, not once per mesh.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle texture = AddQuadrantTexture(assets);
		const AssetHandle meshMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::Mesh);
		const AssetHandle boxMaterial = AddUnlitMaterial(assets, texture, MaterialUVProjection::BoxObject);
		constexpr uint32_t c_Meshes = 6;
		std::vector<AssetHandle> meshes;
		for (uint32_t index = 0; index < c_Meshes; index++)
			meshes.push_back(assets.Add(MeshFactory::CreateCube(0.5f + 0.05f * static_cast<float>(index), UUID::Null()), "Cube"));
		const SceneCamera camera = LookAt(glm::vec3(0.0f, 2.0f, 9.0f), glm::vec3(0.0f));
		const auto drawCommands = [&](bool mixed)
		{
			Scene scene;
			AddNeutralPostProcess(scene);
			for (uint32_t index = 0; index < c_Meshes; index++)
			{
				const AssetHandle material = mixed && index % 2 == 1 ? boxMaterial : meshMaterial;
				AddMesh(scene, meshes[index], material, glm::vec3(static_cast<float>(index) - 2.5f, 0.0f, 0.0f), "Cube");
			}
			SceneRendererSpecification specification = ExactSpecification();
			specification.GPUDriven = GPUDrivenMode::Off;
			specification.BatchAcrossMaterials = true;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			for (int frame = 0; frame < 2; frame++)
				RenderToImage(renderer, scene, camera);
			CHECK(renderer.GetStats().DrawCalls == c_Meshes);
			return renderer.GetStats().DrawCommands;
		};
		const uint32_t meshOnly = drawCommands(false);
		const uint32_t mixed = drawCommands(true);
		MESSAGE("Draw commands: ", meshOnly, " with mesh-projected materials only, ", mixed, " with every other mesh box-projected");
		// One more state in the prepass and one in the forward pass.
		CHECK(mixed <= meshOnly + 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
