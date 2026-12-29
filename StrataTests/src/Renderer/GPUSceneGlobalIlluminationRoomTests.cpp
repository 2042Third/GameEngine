#include "Renderer/FlickerMetrics.h"
#include "Renderer/GIScenes.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TriangleTracer.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/DeferredReleaseQueue.h"
#include "Strata/Renderer/GPUProfiler.h"
#include "Strata/Renderer/GlobalIlluminationLayout.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/VoxelClipmap.h"

#include <glm/gtc/constants.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The owner's room experiments on global illumination's gi view (Docs/DeveloperGuide.md, "Global illumination"): the look-dev
// room lit by the sun through its window (BuildSunRoom), one bounce, against an independent CPU reference (SunRoomReference).
// The gi view shows the field's diffuse light on white surfaces: inside the field it is the field alone (neutral post-processing:
// no ambient occlusion), so its luminance at a surface point is the bounce the field gives there.

namespace
{

	constexpr float c_RoomPreExposure = 1.0f / 8192.0f;
	constexpr glm::uvec2 c_RoomSize { 960, 540 };
	constexpr glm::uvec2 c_FloorSize { 512, 512 };
	constexpr float c_SealedBound = 0.0017f; // erhe's leak between rooms
	// Frames the sun room's cases render with every bounce: its bounces settle in 12 (GISettleFrames of its plaster's 0.58;
	// "Bounces settle after a cut" checks it), and four more.
	constexpr uint32_t c_BounceFrames = 16;

	struct RoomPoint
	{
		std::string Name;
		glm::vec3 Point;
		glm::vec3 Normal;
	};

	const glm::vec3 c_Down(0.0f, -1.0f, 0.0f);
	const glm::vec3 c_Up(0.0f, 1.0f, 0.0f);
	const glm::vec3 c_East(1.0f, 0.0f, 0.0f);
	const glm::vec3 c_North(0.0f, 0.0f, -1.0f);

	// The ceiling and walls the room camera sees (the first seven are on walls: the red floor's case reads them).
	std::vector<RoomPoint> GetWallPoints(const glm::vec3& offset = glm::vec3(0.0f))
	{
		std::vector<RoomPoint> points = {
			{ "west wall low", { -13.0f, 1.0f, -0.5f }, c_East },
			{ "west wall high", { -13.0f, 2.0f, -1.5f }, c_East },
			{ "east wall low", { -7.0f, 1.0f, -0.5f }, -c_East },
			{ "east wall high", { -7.0f, 2.0f, -1.5f }, -c_East },
			{ "south wall west", { -12.0f, 1.5f, 1.0f }, c_North },
			{ "south wall east", { -8.0f, 1.5f, 1.0f }, c_North },
			{ "below the window", { -10.0f, 0.5f, 1.0f }, c_North },
			{ "ceiling over the window side", { -10.5f, 3.0f, -0.5f }, c_Down },
			{ "ceiling middle", { -10.0f, 3.0f, -1.5f }, c_Down }, // The stash's z -2.5 lies above the camera's view
			{ "ceiling east", { -8.0f, 3.0f, -1.0f }, c_Down },
		};
		for (RoomPoint& point : points)
			point.Point += offset;
		return points;
	}

	// The floor on a 3 x 3 grid inset 0.6 m, and its junctions with the walls (0.05 and 0.15 m from each, a three-wall corner).
	std::vector<RoomPoint> GetFloorPoints(const glm::vec3& offset = glm::vec3(0.0f), bool junctions = false)
	{
		std::vector<RoomPoint> points;
		for (float x : { -12.4f, -10.0f, -7.6f })
		{
			for (float z : { -4.4f, -2.0f, 0.4f })
				points.push_back({ "floor", { x, 0.1f, z }, c_Up });
		}
		if (junctions)
		{
			for (float inset : { 0.05f, 0.15f })
			{
				points.push_back({ "floor by the west wall", { -13.0f + inset, 0.1f, -2.0f }, c_Up });
				points.push_back({ "floor by the east wall", { -7.0f - inset, 0.1f, -2.0f }, c_Up });
				points.push_back({ "floor by the north wall", { -10.0f, 0.1f, -5.0f + inset }, c_Up });
				points.push_back({ "floor by the south wall", { -12.0f, 0.1f, 1.0f - inset }, c_Up });
			}
			points.push_back({ "floor in the north-west corner", { -12.95f, 0.1f, -4.95f }, c_Up });
		}
		for (RoomPoint& point : points)
			point.Point += offset;
		return points;
	}

	SceneCamera MakeCamera(const glm::vec3& position, const glm::vec3& target, float verticalDegrees, glm::uvec2 size)
	{
		const float aspectRatio = static_cast<float>(size.x) / static_cast<float>(size.y);
		SceneCamera camera = LookAt(position, target, aspectRatio);
		camera.Projection = Math::PerspectiveReverseZ(glm::radians(verticalDegrees), aspectRatio, 0.05f, 1000.0f);
		camera.Far = 1000.0f;
		camera.VerticalFOV = glm::radians(verticalDegrees);
		return camera;
	}

	// The stash's room camera: toward the window, 70 degrees.
	SceneCamera RoomCamera(const glm::vec3& offset = glm::vec3(0.0f))
	{
		return MakeCamera(glm::vec3(-9.0f, 1.5f, -4.5f) + offset, glm::vec3(-10.0f, 1.2f, 1.1f) + offset, 70.0f, c_RoomSize);
	}

	// Straight down at the floor from under the ceiling, 100 degrees.
	SceneCamera FloorCamera(const glm::vec3& offset = glm::vec3(0.0f))
	{
		return MakeCamera(glm::vec3(-10.0f, 2.9f, -2.0f) + offset, glm::vec3(-10.0f, 0.0f, -1.999f) + offset, 100.0f, c_FloorSize);
	}

	float Luminance(const glm::vec3& color)
	{
		return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
	}

	SceneRenderOptions GIViewOptions(SceneLightingView view = SceneLightingView::GlobalIllumination)
	{
		SceneRenderOptions options;
		options.LightingView = view;
		options.HDROutput = true;
		options.PreExposure = c_RoomPreExposure;
		return options;
	}

	// One bounce unless asked (`bounceGain` 1): the one-bounce reference (SunRoomReference) and the cases tuned against it.
	SceneRendererSpecification RoomSpecification(GlobalIlluminationLevel level = GlobalIlluminationLevel::High, float bounceGain = 0.0f)
	{
		SceneRendererSpecification specification = ExactSpecification();
		specification.Quality.GlobalIllumination = GetTracerLevel(level);
		specification.GlobalIllumination.VoxelizeTrianglesOnCut = 0; // The first frame is complete
		specification.GlobalIllumination.BounceGain = bounceGain;
		return specification;
	}

	// RoomSpecification for the cases that read the voxels' light, which only the march needs (rays light their hits themselves).
	SceneRendererSpecification MarchedRoomSpecification(GlobalIlluminationLevel level = GlobalIlluminationLevel::High)
	{
		SceneRendererSpecification specification = RoomSpecification(level);
		specification.Quality.GlobalIllumination = level;
		return specification;
	}

	// The gi view's luminance (rgb) at the points, a 3 x 3 pixel mean around each one's projection.
	std::vector<glm::vec3> ReadPoints(SceneRenderer& renderer, const SceneCamera& camera, const std::vector<RoomPoint>& points)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		std::vector<glm::vec3> values;
		for (const RoomPoint& point : points)
		{
			// Read just off the surface toward the camera, so the projection lands on the surface's own pixels.
			const glm::uvec2 pixel = ProjectToPixel(camera, point.Point + point.Normal * 0.01f, image.Width, image.Height);
			INFO(point.Name << " at " << pixel.x << ", " << pixel.y);
			REQUIRE(pixel.x > 2);
			REQUIRE(pixel.y > 2);
			REQUIRE(pixel.x + 3 < image.Width);
			REQUIRE(pixel.y + 3 < image.Height);
			glm::vec3 sum(0.0f);
			for (int dy = -1; dy <= 1; dy++)
			{
				for (int dx = -1; dx <= 1; dx++)
					sum += glm::vec3(ReadHalfTexel(image, pixel.x + dx, pixel.y + dy));
			}
			values.push_back(sum / 9.0f / c_RoomPreExposure);
		}
		return values;
	}

	// A sun room seen by a camera: renders until the GI settles (at most 8 frames) and reads the points. The renderer resolves
	// assets through the active asset manager: each render activates its own room's, so cases that hold several rooms at once read
	// each with its own materials (the last one made is active, and the others' materials would resolve to the default white).
	// The 32 x 32 pixel blocks' mean luminance of an RGBA16F image (the blocks wholly inside it).
	std::vector<float> BlockMeans(const ReadbackImage& image)
	{
		std::vector<float> means;
		for (uint32_t y = 0; y + 32 <= image.Height; y += 32)
		{
			for (uint32_t x = 0; x + 32 <= image.Width; x += 32)
			{
				double sum = 0.0;
				for (uint32_t dy = 0; dy < 32; dy++)
				{
					for (uint32_t dx = 0; dx < 32; dx++)
						sum += Luminance(glm::vec3(ReadHalfTexel(image, x + dx, y + dy)));
				}
				means.push_back(static_cast<float>(sum / 1024.0));
			}
		}
		return means;
	}

	// The largest change of a block's mean from one frame to the next, relative to it; blocks darker than a hundredth of the
	// image's mean are left out (their relative changes are noise around zero).
	float LargestBlockChange(const std::vector<float>& before, const std::vector<float>& after)
	{
		double total = 0.0;
		for (float mean : after)
			total += mean;
		const float darkest = 0.01f * static_cast<float>(total / static_cast<double>(std::max<size_t>(after.size(), 1)));
		float largest = 0.0f;
		for (size_t index = 0; index < before.size() && index < after.size(); index++)
		{
			if (after[index] < darkest)
				continue;
			largest = std::max(largest, std::abs(after[index] - before[index]) / after[index]);
		}
		return largest;
	}

	// The mean change of the blocks' means between two images, relative to each block (the dark ones left out, as above).
	float MeanBlockChange(const std::vector<float>& before, const std::vector<float>& after)
	{
		double total = 0.0;
		for (float mean : after)
			total += mean;
		const float darkest = 0.01f * static_cast<float>(total / static_cast<double>(std::max<size_t>(after.size(), 1)));
		double sum = 0.0;
		size_t count = 0;
		for (size_t index = 0; index < before.size() && index < after.size(); index++)
		{
			if (after[index] < darkest)
				continue;
			sum += std::abs(after[index] - before[index]) / after[index];
			count++;
		}
		return count == 0 ? 0.0f : static_cast<float>(sum / static_cast<double>(count));
	}

	// The 32 px blocks' means of a fresh renderer's gi view of a scene, c_GIMaxSettleFrames + 64 frames after its cut (settled, its
	// history long): what a view of the scene's light as it stands shows.
	std::vector<float> SettledBlockMeans(Scene& scene, const SceneCamera& camera, GlobalIlluminationLevel level = GlobalIlluminationLevel::High)
	{
		std::vector<float> means;
		{
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(level, 1.0f));
			renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			for (uint32_t frame = 0; frame < RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 64; frame++)
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
			CHECK(renderer->GetStats().GlobalIlluminationSettled);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
			means = BlockMeans(image);
		}
		Renderer::GetDeferredReleases().Collect();
		return means;
	}

	// The blotchiness of a flat surface's light in an RGBA16F image: the RMS of the luminance's residual after a least-squares
	// quadratic fit in the picture's x and y over a rectangle (fractions of the picture: x0, y0, x1, y1), every second pixel,
	// relative to the rectangle's mean (research/gi/blotch.py's measure). A smooth falloff fits; patches a probe spacing wide do
	// not.
	float QuadraticResidual(const ReadbackImage& image, const glm::vec4& rectangle)
	{
		const uint32_t x0 = static_cast<uint32_t>(rectangle.x * static_cast<float>(image.Width));
		const uint32_t y0 = static_cast<uint32_t>(rectangle.y * static_cast<float>(image.Height));
		const uint32_t x1 = static_cast<uint32_t>(rectangle.z * static_cast<float>(image.Width));
		const uint32_t y1 = static_cast<uint32_t>(rectangle.w * static_cast<float>(image.Height));
		REQUIRE(x1 > x0 + 4);
		REQUIRE(y1 > y0 + 4);
		std::vector<std::array<double, 6>> bases;
		std::vector<double> values;
		for (uint32_t y = y0; y < y1; y += 2)
		{
			for (uint32_t x = x0; x < x1; x += 2)
			{
				const double u = static_cast<double>(x - x0) / static_cast<double>(x1 - x0) * 2.0 - 1.0;
				const double v = static_cast<double>(y - y0) / static_cast<double>(y1 - y0) * 2.0 - 1.0;
				bases.push_back({ 1.0, u, v, u * u, u * v, v * v });
				values.push_back(static_cast<double>(Luminance(glm::vec3(ReadHalfTexel(image, x, y)))));
			}
		}
		// The normal equations, solved by Gauss-Jordan elimination with partial pivoting.
		std::array<std::array<double, 7>, 6> system {};
		for (size_t sample = 0; sample < values.size(); sample++)
		{
			for (size_t row = 0; row < 6; row++)
			{
				system[row][6] += bases[sample][row] * values[sample];
				for (size_t column = 0; column < 6; column++)
					system[row][column] += bases[sample][row] * bases[sample][column];
			}
		}
		for (size_t column = 0; column < 6; column++)
		{
			size_t pivot = column;
			for (size_t row = column + 1; row < 6; row++)
			{
				if (std::abs(system[row][column]) > std::abs(system[pivot][column]))
					pivot = row;
			}
			std::swap(system[column], system[pivot]);
			REQUIRE(std::abs(system[column][column]) > 1e-12);
			for (size_t row = 0; row < 6; row++)
			{
				if (row == column)
					continue;
				const double factor = system[row][column] / system[column][column];
				for (size_t k = column; k < 7; k++)
					system[row][k] -= factor * system[column][k];
			}
		}
		double squares = 0.0;
		double total = 0.0;
		for (size_t sample = 0; sample < values.size(); sample++)
		{
			double fit = 0.0;
			for (size_t index = 0; index < 6; index++)
				fit += system[index][6] / system[index][index] * bases[sample][index];
			squares += (values[sample] - fit) * (values[sample] - fit);
			total += values[sample];
		}
		const double count = static_cast<double>(values.size());
		return static_cast<float>(std::sqrt(squares / count) / std::max(total / count, 1e-9));
	}

	struct RoomRender
	{
		SceneTestAssets Assets;
		Scene SceneData;
		Scope<SceneRenderer> Renderer;
		glm::uvec2 Size { 0 };

		RoomRender(const SunRoomOptions& room, glm::uvec2 size, const SceneRendererSpecification& specification)
			: Size(size)
		{
			BuildSunRoom(SceneData, Assets, room);
			Renderer = CreateScope<SceneRenderer>(specification);
			Renderer->SetViewportSize(size.x, size.y);
		}

		std::vector<glm::vec3> Measure(const SceneCamera& camera, const std::vector<RoomPoint>& points, uint32_t frames = 3)
		{
			AssetManager::SetActive(Assets.Manager);
			for (uint32_t frame = 0; frame < frames; frame++)
				REQUIRE(RenderGIFrame(*Renderer, SceneData, camera, GIViewOptions()));
			REQUIRE(Renderer->GetStats().GlobalIllumination);
			REQUIRE_FALSE(Renderer->GetStats().GlobalIlluminationPending);
			return ReadPoints(*Renderer, camera, points);
		}

		void SetSun(const glm::vec3& direction)
		{
			for (auto [entity, light, transform] : SceneData.GetRegistry().view<DirectionalLightComponent, TransformComponent>().each())
			{
				transform.Rotation = Math::LookRotation(direction);
				SceneData.GetRegistry().patch<TransformComponent>(entity);
			}
		}
	};

	std::vector<glm::vec3> References(const SunRoomOptions& room, const std::vector<RoomPoint>& points)
	{
		std::vector<glm::vec3> references;
		for (const RoomPoint& point : points)
			references.push_back(SunRoomReference(room, point.Point, point.Normal));
		return references;
	}

	float MeanLuminance(const std::vector<glm::vec3>& values)
	{
		float sum = 0.0f;
		for (const glm::vec3& value : values)
			sum += Luminance(value);
		return values.empty() ? 0.0f : sum / static_cast<float>(values.size());
	}

	// The voxels of levels 0-2 lying wholly in a box (world) that hold light: injection's leaks, before any probe.
	uint32_t CountLitVoxels(const SceneRenderer& renderer, const glm::vec3& cameraPosition, const glm::vec3& minimum, const glm::vec3& maximum)
	{
		const RenderData::GIFieldConstants& field = renderer.GetGlobalIlluminationFieldConstants();
		const glm::ivec3 dimensions(field.VoxelDimensions);
		uint32_t lit = 0;
		for (uint32_t level = 0; level < 3; level++)
		{
			std::vector<uint8_t> radiance;
			REQUIRE(renderer.ReadGlobalIlluminationVoxels(level, SceneRenderer::GlobalIlluminationTexture::Radiance, radiance));
			const float voxel = field.VoxelOrigin[level].w;
			for (int z = field.VoxelValidMinimum[level].z; z < field.VoxelValidMaximum[level].z; z++)
			{
				for (int y = field.VoxelValidMinimum[level].y; y < field.VoxelValidMaximum[level].y; y++)
				{
					for (int x = field.VoxelValidMinimum[level].x; x < field.VoxelValidMaximum[level].x; x++)
					{
						const glm::vec3 center = cameraPosition + glm::vec3(field.VoxelOrigin[level]) + (glm::vec3(x, y, z) + 0.5f) * voxel;
						if (glm::any(glm::lessThan(center, minimum + 0.5f * voxel)) || glm::any(glm::greaterThan(center, maximum - 0.5f * voxel)))
							continue;
						const glm::ivec3 texel = ((glm::ivec3(x, y, z) + glm::ivec3(field.VoxelTexel[level])) % dimensions + dimensions) % dimensions;
						uint16_t value[4];
						std::memcpy(value, radiance.data() + (texel.x + dimensions.x * (texel.y + dimensions.y * texel.z)) * 8, sizeof(value));
						lit += glm::unpackHalf1x16(value[0]) + glm::unpackHalf1x16(value[1]) + glm::unpackHalf1x16(value[2]) > 0.0f ? 1u : 0u;
					}
				}
			}
		}
		return lit;
	}

	SunRoomOptions DefaultRoom()
	{
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-40.0f, 30.0f);
		return room;
	}

	// The index of a cascade's probe at a world position (the field's probes sit at its minimum corner plus (index + 0.5)
	// spacings), for a renderer whose last frame was seen from `camera`.
	glm::ivec3 FindProbe(const SceneRenderer& renderer, const SceneCamera& camera, uint32_t cascade, const glm::vec3& position)
	{
		const GlobalIlluminationLayout* layout = renderer.GetGlobalIlluminationLayout();
		REQUIRE(layout);
		REQUIRE(cascade < layout->Cascades.size());
		const ProbeCascadeLayout& probes = layout->Cascades[cascade];
		const glm::vec3 origin = camera.Position + glm::vec3(renderer.GetGlobalIlluminationFieldConstants().FieldOrigin);
		const glm::ivec3 index = glm::ivec3(glm::round((position - origin) / probes.Spacing - 0.5f));
		INFO("probe at " << position.x << ", " << position.y << ", " << position.z);
		REQUIRE(glm::all(glm::greaterThanEqual(index, glm::ivec3(0))));
		REQUIRE(glm::all(glm::lessThan(index, glm::ivec3(probes.Grid))));
		return index;
	}

	// A cascade-0 probe's ambient cube face (+X, -X, +Y, -Y, +Z, -Z) as the field holds it: the luminance of a white Lambertian
	// surface facing the face's axis there (nits).
	float ReadFieldFace(const SceneRenderer& renderer, const SceneCamera& camera, const std::vector<uint8_t>& field, const glm::vec3& position, uint32_t face)
	{
		const glm::ivec3 probe = FindProbe(renderer, camera, 0, position);
		const glm::ivec3 grid(renderer.GetGlobalIlluminationLayout()->Cascades.front().Grid);
		const size_t x = static_cast<size_t>(probe.x) * 3 + face % 3;
		const size_t y = static_cast<size_t>(probe.y) * 2 + face / 3;
		const size_t texel = x + static_cast<size_t>(3 * grid.x) * (y + static_cast<size_t>(2 * grid.y) * static_cast<size_t>(probe.z));
		REQUIRE((texel + 1) * 8 <= field.size());
		uint16_t value[4];
		std::memcpy(value, field.data() + texel * 8, sizeof(value));
		return Luminance(glm::vec3(glm::unpackHalf1x16(value[0]), glm::unpackHalf1x16(value[1]), glm::unpackHalf1x16(value[2]))) / RenderData::c_GIRadianceScale;
	}

	// The ceiling's junctions with the walls the room camera sees (0.1 m from each).
	std::vector<RoomPoint> GetCeilingJunctions(const glm::vec3& offset = glm::vec3(0.0f))
	{
		std::vector<RoomPoint> points = {
			{ "ceiling by the south wall", { -10.5f, 3.0f, 0.9f }, c_Down },
			{ "ceiling by the west wall", { -12.9f, 3.0f, -0.5f }, c_Down },
		};
		for (RoomPoint& point : points)
			point.Point += offset;
		return points;
	}

	// A table of the field's luminance at the points against the reference's, for MESSAGE; adds the points' absolute errors of
	// the ratio (field over reference, minus 1) to `error`.
	std::string FormatTable(const std::string& title, const std::vector<RoomPoint>& points, const std::vector<glm::vec3>& measured,
		const std::vector<glm::vec3>& references, float& error)
	{
		std::string table = title;
		for (size_t index = 0; index < points.size(); index++)
		{
			const float value = Luminance(measured[index]);
			const float reference = Luminance(references[index]);
			const float ratio = value / std::max(reference, 1e-6f);
			error += std::abs(ratio - 1.0f);
			table += fmt::format("\n  {:<34} field {:10.3f}  reference {:10.3f}  ratio {:7.3f}", points[index].Name, value, reference, ratio);
		}
		return table;
	}

	// The cascades' first spacing at a level.
	float FirstSpacing(GlobalIlluminationLevel level)
	{
		return GlobalIllumination::ComputeLayout(level)->Cascades.front().Spacing;
	}

	// Frees what released renderers left in the deferred release queue (nothing pumps it in a test): the GI's resources are
	// 116 MiB a renderer at High.
	void CollectReleases()
	{
		Renderer::GetDeferredReleases().Collect();
	}

	// The 16 m hall's camera, toward its window from 5 m inside, and the points it reads: the south wall around the window, the
	// floor before it and the ceiling.
	SceneCamera HallCamera(const glm::vec3& offset)
	{
		return MakeCamera(glm::vec3(-10.0f, 1.6f, -4.0f) + offset, glm::vec3(-10.0f, 1.2f, 1.0f) + offset, 70.0f, c_RoomSize);
	}

	std::vector<RoomPoint> GetHallPoints(const glm::vec3& offset)
	{
		std::vector<RoomPoint> points = {
			{ "south wall far west", { -13.5f, 1.0f, 1.0f }, c_North },
			{ "south wall far east", { -6.5f, 1.0f, 1.0f }, c_North },
			{ "south wall west", { -12.0f, 2.0f, 1.0f }, c_North },
			{ "south wall east", { -8.0f, 2.0f, 1.0f }, c_North },
			{ "below the window", { -10.0f, 0.5f, 1.0f }, c_North },
			{ "floor west", { -12.0f, 0.1f, -1.0f }, c_Up },
			{ "floor middle", { -10.0f, 0.1f, -1.0f }, c_Up },
			{ "floor east", { -8.0f, 0.1f, -1.0f }, c_Up },
			{ "floor by the window west", { -11.0f, 0.1f, 0.4f }, c_Up },
			{ "floor by the window east", { -9.0f, 0.1f, 0.4f }, c_Up },
			{ "ceiling west", { -11.0f, 3.0f, -1.0f }, c_Down },
			{ "ceiling east", { -9.0f, 3.0f, -1.0f }, c_Down },
		};
		for (RoomPoint& point : points)
			point.Point += offset;
		return points;
	}

	// The hall's floor and ceiling where they meet its south wall (inside face z 1) on both sides of the window (correction 4's
	// junctions: 0.05 and 0.15 m from the wall on the floor, 0.1 m on the ceiling).
	std::vector<RoomPoint> GetHallJunctions(const glm::vec3& offset)
	{
		std::vector<RoomPoint> points;
		for (const float x : { -12.0f, -8.0f })
		{
			const std::string side = x < -10.0f ? "west" : "east";
			for (const float inset : { 0.05f, 0.15f })
				points.push_back({ fmt::format("floor {} m from the south wall, {}", inset, side), { x, 0.1f, 1.0f - inset }, c_Up });
			points.push_back({ fmt::format("ceiling by the south wall, {}", side), { x, 3.0f, 0.9f }, c_Down });
		}
		for (RoomPoint& point : points)
			point.Point += offset;
		return points;
	}

	// The movers' ground (the dynamic occupancy layer's cases): a slab whose top is y 0 under a constant white sky, and when asked a
	// sun whose light travels (0.3, -0.7, 0.65), onto the top and the -z face of what stands there. The prop is a box of
	// c_MoverSize off the 0.1 m voxel grid on every axis but y's foot, sliding along +x c_MoverStep a frame (a fifth of a voxel)
	// from c_MoverStart; the points are a row on the ground 0.3 m before its -z face.
	constexpr float c_MoverFrameSeconds = 1.0f / 60.0f;
	// Frames a rested mover's probes take to forget its move: their histories, short while it moved, see the light steady
	// where it stopped and drop what they held of the move (FieldReduce.comp's drift test), then grow again.
	constexpr uint32_t c_HistoryFadeFrames = 64;
	const glm::vec3 c_MoverSize(0.5f, 0.55f, 0.5f);
	constexpr float c_MoverZ = 0.02f;
	constexpr float c_MoverStart = -0.37f;
	constexpr float c_MoverStep = 0.02f;
	constexpr uint32_t c_MoverFrames = 40;
	const glm::vec3 c_MoverSky(4000.0f);

	// Straight down at the ground before the prop, `x` along the prop's way.
	SceneCamera MoverCamera(float x = 0.0f)
	{
		return MakeCamera(glm::vec3(x, 2.9f, -1.2f), glm::vec3(x, 0.0f, -1.199f), 100.0f, c_FloorSize);
	}

	std::vector<RoomPoint> GetMoverPoints()
	{
		std::vector<RoomPoint> points;
		for (int index = -7; index <= 7; index++)
			points.push_back({ "ground before the prop", { 0.1f * static_cast<float>(index), 0.0f, c_MoverZ - 0.5f * c_MoverSize.z - 0.3f }, c_Up });
		return points;
	}

	struct MoverRender
	{
		SceneTestAssets Assets;
		Scene SceneData;
		Entity Prop;
		Scope<SceneRenderer> Renderer;
		float CameraX = 0.0f; // Where the camera stands along the prop's way (MoverCamera)

		// `propAlbedo` null: the ground alone.
		MoverRender(bool sun, const glm::vec3* propAlbedo, float propX, GlobalIlluminationLevel level = GlobalIlluminationLevel::High)
		{
			AddNeutralPostProcess(SceneData);
			MaterialProperties ground;
			ground.BaseColor = glm::vec4(0.6f, 0.6f, 0.6f, 1.0f);
			ground.Roughness = 0.9f;
			AddMesh(SceneData, BuiltinAssets::CubeMesh, Assets.AddMaterial(ground), glm::vec3(0.0f, -0.5f, 0.0f), "Ground").GetComponent<TransformComponent>().Scale =
				glm::vec3(40.0f, 1.0f, 40.0f);
			SceneData.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = c_MoverSky;
			if (sun)
				AddSun(SceneData, glm::normalize(glm::vec3(0.3f, -0.7f, 0.65f)), 100000.0f);
			if (propAlbedo)
			{
				MaterialProperties material;
				material.BaseColor = glm::vec4(*propAlbedo, 1.0f);
				material.Roughness = 0.9f;
				Prop = AddMesh(SceneData, BuiltinAssets::CubeMesh, Assets.AddMaterial(material), glm::vec3(propX, 0.5f * c_MoverSize.y, c_MoverZ), "Prop");
				Prop.GetComponent<TransformComponent>().Scale = c_MoverSize;
			}
			Renderer = CreateScope<SceneRenderer>(RoomSpecification(level));
			Renderer->SetViewportSize(c_FloorSize.x, c_FloorSize.y);
		}

		void MoveTo(float x)
		{
			Prop.GetComponent<TransformComponent>().Translation.x = x;
			Prop.MarkModified<TransformComponent>();
		}

		// A frame c_MoverFrameSeconds after the one before (the renderer's clock, not the machine's), and the points' light.
		std::vector<glm::vec3> Frame(const std::vector<RoomPoint>& points)
		{
			AssetManager::SetActive(Assets.Manager);
			SceneRenderOptions options = GIViewOptions();
			options.AdaptationSeconds = c_MoverFrameSeconds;
			REQUIRE(RenderGIFrame(*Renderer, SceneData, MoverCamera(CameraX), options));
			REQUIRE(Renderer->GetStats().GlobalIllumination);
			REQUIRE_FALSE(Renderer->GetStats().GlobalIlluminationPending);
			return ReadPoints(*Renderer, MoverCamera(CameraX), points);
		}

		std::vector<glm::vec3> Settle(const std::vector<RoomPoint>& points)
		{
			std::vector<glm::vec3> values;
			for (uint32_t frame = 0; frame < 3; frame++)
				values = Frame(points);
			return values;
		}
	};

	float SumLuminance(const std::vector<glm::vec3>& values)
	{
		float sum = 0.0f;
		for (const glm::vec3& value : values)
			sum += Luminance(value);
		return sum;
	}

	// The share of the sky a ground point sees past the prop standing with its center at x `propX`: cosine-weighted directions
	// (Malley's method over `strata` x `strata` cells) against the box.
	float GetMoverSkyShare(const glm::vec3& point, float propX, uint32_t strata = 96)
	{
		const glm::dvec3 minimum = glm::dvec3(propX, 0.0, c_MoverZ) - glm::dvec3(0.5 * c_MoverSize.x, 0.0, 0.5 * c_MoverSize.z);
		const glm::dvec3 maximum = glm::dvec3(propX, c_MoverSize.y, c_MoverZ) + glm::dvec3(0.5 * c_MoverSize.x, 0.0, 0.5 * c_MoverSize.z);
		const glm::dvec3 origin(point.x, 1e-6, point.z);
		uint32_t open = 0;
		for (uint32_t i = 0; i < strata; i++)
		{
			for (uint32_t j = 0; j < strata; j++)
			{
				const double u = (static_cast<double>(i) + 0.5) / strata;
				const double angle = glm::two_pi<double>() * (static_cast<double>(j) + 0.5) / strata;
				const glm::dvec3 direction(std::sqrt(u) * std::cos(angle), std::sqrt(1.0 - u), std::sqrt(u) * std::sin(angle));
				double enter = 0.0;
				double leave = std::numeric_limits<double>::max();
				for (int axis = 0; axis < 3; axis++)
				{
					const double inverse = 1.0 / (std::abs(direction[axis]) > 1e-12 ? direction[axis] : 1e-12);
					const double first = (minimum[axis] - origin[axis]) * inverse;
					const double second = (maximum[axis] - origin[axis]) * inverse;
					enter = std::max(enter, std::min(first, second));
					leave = std::min(leave, std::max(first, second));
				}
				open += enter > leave ? 1u : 0u;
			}
		}
		return static_cast<float>(open) / static_cast<float>(strata * strata);
	}

	float LargestComponent(const glm::vec3& value)
	{
		return std::max(value.x, std::max(value.y, value.z));
	}

	// The largest change of a point's light from one frame to the next, over its light (its largest channel).
	float GetLargestStep(const std::vector<glm::vec3>& before, const std::vector<glm::vec3>& after)
	{
		float largest = 0.0f;
		for (size_t point = 0; point < before.size(); point++)
			largest = std::max(largest, LargestComponent(glm::abs(after[point] - before[point])) / std::max(LargestComponent(before[point]), 1e-3f));
		return largest;
	}

	// How red the points' light is: the sum of red over the sum of green (1 under the white sky alone).
	float GetRedShare(const std::vector<glm::vec3>& values)
	{
		float red = 0.0f;
		float green = 0.0f;
		for (const glm::vec3& value : values)
		{
			red += value.r;
			green += value.g;
		}
		return red / std::max(green, 1e-6f);
	}

	// A renderer's voxels (the material, emission and normal textures of its `levelCount` levels, as stored).
	void ReadVoxels(SceneRenderer& renderer, uint32_t levelCount, std::vector<std::vector<uint8_t>>& outLevels)
	{
		outLevels.clear();
		for (uint32_t level = 0; level < levelCount; level++)
		{
			for (SceneRenderer::GlobalIlluminationTexture texture : { SceneRenderer::GlobalIlluminationTexture::Material, SceneRenderer::GlobalIlluminationTexture::Emission,
				SceneRenderer::GlobalIlluminationTexture::Normal })
			{
				REQUIRE(renderer.ReadGlobalIlluminationVoxels(level, texture, outLevels.emplace_back()));
			}
		}
	}

	// How far a point's light leaves the range between two states of it while it goes from the one to the other: the largest
	// excursion of any channel past both `from` and `to` over `frames`, over the point's light at `to` (its largest channel).
	// 0: every point's every channel stays between its two ends.
	float GetLargestExcursion(const std::vector<std::vector<glm::vec3>>& frames, size_t first, const std::vector<glm::vec3>& from, const std::vector<glm::vec3>& to)
	{
		float largest = 0.0f;
		for (size_t frame = first; frame < frames.size(); frame++)
		{
			for (size_t point = 0; point < to.size(); point++)
			{
				const glm::vec3 low = glm::min(from[point], to[point]);
				const glm::vec3 high = glm::max(from[point], to[point]);
				const glm::vec3 outside = glm::max(glm::max(frames[frame][point] - high, low - frames[frame][point]), glm::vec3(0.0f));
				largest = std::max(largest, LargestComponent(outside) / std::max(LargestComponent(to[point]), 1e-3f));
			}
		}
		return largest;
	}

	// The movers' closed room: the Cornell box (BuildCornellBox: lit by its ceiling panel alone, so every light in it is the
	// field's, with every bounce) and a blue box of 0.7 m off the voxel grid that slides c_ClosedStep a frame along +x across
	// the floor before the tall box, toward the sphere, and stops at c_ClosedEnd (the look-dev's shot of the unit).
	constexpr float c_ClosedSize = 0.7f;
	constexpr float c_ClosedZ = 0.83f;
	constexpr float c_ClosedEnd = -0.43f;
	constexpr float c_ClosedStep = 0.025f;

	// A reference for the owner's Cornell box (BuildCornellBox's geometry, change both): the luminance a white Lambertian surface
	// shows at a point, E / pi, with every bounce, by path tracing the analytic scene (its boxes, the tall box turned 18
	// degrees, the sphere, and a prop when given; faces hit from behind absorb). Cosine-weighted paths of up to 16 bounces from a fixed seed: 20,000
	// paths hold a point within about 2%.
	struct CornellHit
	{
		float Distance = std::numeric_limits<float>::infinity();
		glm::vec3 Normal { 0.0f };
		glm::vec3 Albedo { 0.0f };
		float Emission = 0.0f;
	};

	// The distance along a ray to an axis-aligned box's nearer face from outside (infinity when it misses or starts inside), and
	// that face's normal.
	float IntersectBox(const glm::vec3& origin, const glm::vec3& direction, const glm::vec3& minimum, const glm::vec3& maximum, glm::vec3& normal)
	{
		float enter = -std::numeric_limits<float>::infinity();
		float leave = std::numeric_limits<float>::infinity();
		int axis = 0;
		for (int a = 0; a < 3; a++)
		{
			const float inverse = 1.0f / (std::abs(direction[a]) < 1e-12f ? 1e-12f : direction[a]);
			float t0 = (minimum[a] - origin[a]) * inverse;
			float t1 = (maximum[a] - origin[a]) * inverse;
			if (t0 > t1)
				std::swap(t0, t1);
			if (t0 > enter)
			{
				enter = t0;
				axis = a;
			}
			leave = std::min(leave, t1);
		}
		if (leave < enter || enter <= 1e-5f)
			return std::numeric_limits<float>::infinity();
		normal = glm::vec3(0.0f);
		normal[axis] = direction[axis] > 0.0f ? -1.0f : 1.0f;
		return enter;
	}

	// A box added to the room (axis-aligned, Lambertian): the closed room's prop.
	struct CornellProp
	{
		glm::vec3 Minimum { 0.0f };
		glm::vec3 Maximum { 0.0f };
		glm::vec3 Albedo { 0.0f };
	};

	CornellHit TraceCornell(const glm::vec3& origin, const glm::vec3& direction, const CornellProp* prop)
	{
		struct Box
		{
			glm::vec3 Minimum;
			glm::vec3 Maximum;
			glm::vec3 Albedo;
			float Emission;
		};
		const Box boxes[] = {
			{ { -2.95f, -0.2f, -2.95f }, { 2.95f, 0.0f, 2.75f }, c_CornellWhite, 0.0f },
			{ { -2.95f, 5.5f, -2.95f }, { 2.95f, 5.7f, 2.75f }, c_CornellWhite, 0.0f },
			{ { -2.75f, 0.0f, -2.95f }, { 2.75f, 5.5f, -2.75f }, c_CornellWhite, 0.0f },
			{ { -2.95f, 0.0f, -2.95f }, { -2.75f, 5.5f, 2.75f }, c_CornellRed, 0.0f },
			{ { 2.75f, 0.0f, -2.95f }, { 2.95f, 5.5f, 2.75f }, c_CornellGreen, 0.0f },
			{ { -0.65f, 5.2f, -0.525f }, { 0.65f, 5.5f, 0.525f }, glm::vec3(0.0f), c_CornellPanelLuminance },
		};
		CornellHit hit;
		glm::vec3 normal(0.0f);
		for (const Box& box : boxes)
		{
			const float distance = IntersectBox(origin, direction, box.Minimum, box.Maximum, normal);
			if (distance < hit.Distance)
				hit = { distance, normal, box.Albedo, box.Emission };
		}
		if (prop)
		{
			const float distance = IntersectBox(origin, direction, prop->Minimum, prop->Maximum, normal);
			if (distance < hit.Distance)
				hit = { distance, normal, prop->Albedo, 0.0f };
		}
		// The tall box, in its own frame (turned 18 degrees about +y around its center).
		const float cosine = std::cos(glm::radians(18.0f));
		const float sine = std::sin(glm::radians(18.0f));
		const auto toLocal = [&](const glm::vec3& v) { return glm::vec3(cosine * v.x - sine * v.z, v.y, sine * v.x + cosine * v.z); };
		const auto toWorld = [&](const glm::vec3& v) { return glm::vec3(cosine * v.x + sine * v.z, v.y, -sine * v.x + cosine * v.z); };
		const float boxDistance = IntersectBox(toLocal(origin - glm::vec3(-1.05f, 1.6f, -1.0f)), toLocal(direction), glm::vec3(-0.8f, -1.6f, -0.8f),
			glm::vec3(0.8f, 1.6f, 0.8f), normal);
		if (boxDistance < hit.Distance)
			hit = { boxDistance, toWorld(normal), c_CornellWhite, 0.0f };
		const glm::vec3 center(1.15f, 0.9f, -0.3f);
		constexpr float c_Radius = 0.9f;
		const glm::vec3 offset = origin - center;
		const float b = glm::dot(offset, direction);
		const float discriminant = b * b - (glm::dot(offset, offset) - c_Radius * c_Radius);
		if (discriminant > 0.0f)
		{
			const float root = std::sqrt(discriminant);
			const float distance = -b - root > 1e-5f ? -b - root : (-b + root > 1e-5f ? -b + root : std::numeric_limits<float>::infinity());
			if (distance < hit.Distance)
				hit = { distance, (origin + direction * distance - center) / c_Radius, c_CornellWhite, 0.0f };
		}
		return hit;
	}

	float TraceCornellReference(const glm::vec3& point, const glm::vec3& normal, uint32_t paths, uint64_t seed, const CornellProp* prop = nullptr)
	{
		// A 64-bit linear congruential generator (Knuth's MMIX constants); its top 24 bits make the floats.
		uint64_t state = seed * 6364136223846793005ull + 1442695040888963407ull;
		const auto next = [&]()
		{
			state = state * 6364136223846793005ull + 1442695040888963407ull;
			return static_cast<float>((state >> 40) & 0xFFFFFFu) / 16777216.0f;
		};
		double sum = 0.0;
		for (uint32_t path = 0; path < paths; path++)
		{
			glm::vec3 origin = point + normal * 1e-4f;
			glm::vec3 surface = normal;
			glm::vec3 throughput(1.0f);
			for (uint32_t bounce = 0; bounce < 16; bounce++)
			{
				const float u1 = next();
				const float u2 = next();
				const float radius = std::sqrt(u1);
				const float angle = glm::two_pi<float>() * u2;
				const glm::vec3 helper = std::abs(surface.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
				const glm::vec3 tangent = glm::normalize(glm::cross(helper, surface));
				const glm::vec3 bitangent = glm::cross(surface, tangent);
				const glm::vec3 direction = glm::normalize(tangent * (radius * std::cos(angle)) + bitangent * (radius * std::sin(angle))
					+ surface * std::sqrt(std::max(0.0f, 1.0f - u1)));
				const CornellHit hit = TraceCornell(origin, direction, prop);
				if (!std::isfinite(hit.Distance) || glm::dot(hit.Normal, direction) >= 0.0f)
					break;
				if (hit.Emission > 0.0f)
				{
					sum += static_cast<double>(Luminance(throughput) * hit.Emission);
					break;
				}
				origin += direction * hit.Distance + hit.Normal * 1e-4f;
				surface = hit.Normal;
				throughput *= hit.Albedo;
			}
		}
		return static_cast<float>(sum / static_cast<double>(paths));
	}

	// What the box shades and tints where it stops: the floor beside and behind it, the tall box's face behind it and
	// the sphere's side toward it. Every point is in the camera's view past the stopped box.
	std::vector<RoomPoint> GetClosedRoomPoints()
	{
		const float left = c_ClosedEnd - 0.5f * c_ClosedSize;
		const float right = c_ClosedEnd + 0.5f * c_ClosedSize;
		const float back = c_ClosedZ - 0.5f * c_ClosedSize;
		// The tall box's face toward the camera: turned 18 degrees about y.
		const float angle = glm::radians(18.0f);
		const glm::vec3 faceNormal(std::sin(angle), 0.0f, std::cos(angle));
		const glm::vec3 faceAlong(std::cos(angle), 0.0f, -std::sin(angle));
		const glm::vec3 faceCenter = glm::vec3(-1.05f, 0.0f, -1.0f) + 0.8f * faceNormal;
		const glm::vec3 sphere(1.15f, 0.9f, -0.3f);
		const glm::vec3 sphereSide = glm::normalize(glm::vec3(-1.0f, 0.0f, 0.3f));
		const glm::vec3 sphereLow = glm::normalize(glm::vec3(-0.8f, -0.45f, 0.4f));
		return {
			{ "floor 0.2 m left of the box", { left - 0.2f, 0.0f, c_ClosedZ }, c_Up },
			{ "floor 0.5 m left of the box", { left - 0.5f, 0.0f, c_ClosedZ }, c_Up },
			{ "floor 0.2 m right of the box", { right + 0.2f, 0.0f, c_ClosedZ }, c_Up },
			{ "floor 0.5 m right of the box", { right + 0.5f, 0.0f, c_ClosedZ }, c_Up },
			{ "floor behind the box's left", { left - 0.3f, 0.0f, back - 0.05f }, c_Up },
			{ "floor behind the box's right", { right + 0.2f, 0.0f, back - 0.05f }, c_Up },
			{ "tall box low, left", faceCenter + glm::vec3(0.0f, 0.8f, 0.0f) - 0.3f * faceAlong, faceNormal },
			{ "tall box low, right", faceCenter + glm::vec3(0.0f, 0.8f, 0.0f) + 0.3f * faceAlong, faceNormal },
			{ "tall box middle, left", faceCenter + glm::vec3(0.0f, 1.3f, 0.0f) - 0.3f * faceAlong, faceNormal },
			{ "tall box middle, right", faceCenter + glm::vec3(0.0f, 1.3f, 0.0f) + 0.3f * faceAlong, faceNormal },
			{ "sphere toward the box", sphere + 0.9f * sphereSide, sphereSide },
			{ "sphere toward the box, low", sphere + 0.9f * sphereLow, sphereLow },
		};
	}

	struct ClosedRoomRender
	{
		SceneTestAssets Assets;
		Scene SceneData;
		Entity Prop;
		Scope<SceneRenderer> Renderer;
		SceneCamera Camera;

		// `prop` false: the room alone.
		ClosedRoomRender(bool prop, float propX)
		{
			BuildCornellBox(SceneData, Assets);
			if (prop)
			{
				MaterialProperties blue;
				blue.BaseColor = glm::vec4(0.08f, 0.2f, 0.8f, 1.0f);
				blue.Roughness = 0.9f;
				Prop = AddMesh(SceneData, BuiltinAssets::CubeMesh, Assets.AddMaterial(blue), glm::vec3(propX, 0.5f * c_ClosedSize, c_ClosedZ), "Prop");
				Prop.GetComponent<TransformComponent>().Scale = glm::vec3(c_ClosedSize);
			}
			Renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
			Renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			Camera = CornellCamera(static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		}

		void MoveTo(float x)
		{
			Prop.GetComponent<TransformComponent>().Translation.x = x;
			Prop.MarkModified<TransformComponent>();
		}

		// A frame c_MoverFrameSeconds after the one before by the renderer's clock, and the points' light.
		std::vector<glm::vec3> Frame(const std::vector<RoomPoint>& points)
		{
			AssetManager::SetActive(Assets.Manager);
			SceneRenderOptions options = GIViewOptions();
			options.AdaptationSeconds = c_MoverFrameSeconds;
			REQUIRE(RenderGIFrame(*Renderer, SceneData, Camera, options));
			REQUIRE(Renderer->GetStats().GlobalIllumination);
			REQUIRE_FALSE(Renderer->GetStats().GlobalIlluminationPending);
			return ReadPoints(*Renderer, Camera, points);
		}

		// Until every bounce has settled (the Cornell box's take 18 frames; twice that).
		std::vector<glm::vec3> Settle(const std::vector<RoomPoint>& points)
		{
			std::vector<glm::vec3> values;
			for (uint32_t frame = 0; frame < 36; frame++)
				values = Frame(points);
			return values;
		}
	};

}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationRoom")
{
	TEST_CASE("A red floor tints the walls")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SunRoomOptions white = DefaultRoom();
		SunRoomOptions red = white;
		red.FloorAlbedo = glm::vec3(0.62f, 0.09f, 0.07f);
		std::vector<RoomPoint> walls = GetWallPoints();
		walls.resize(7);
		const auto ratio = [](const glm::vec3& color) { return color.r / std::max(color.g, 1e-6f); };
		RoomRender whiteRender(white, c_RoomSize, RoomSpecification());
		RoomRender redRender(red, c_RoomSize, RoomSpecification());
		const std::vector<glm::vec3> whiteMeasured = whiteRender.Measure(RoomCamera(), walls);
		const std::vector<glm::vec3> redMeasured = redRender.Measure(RoomCamera(), walls);
		const std::vector<glm::vec3> whiteReferences = References(white, walls);
		const std::vector<glm::vec3> redReferences = References(red, walls);
		float measuredChange = 0.0f;
		float referenceChange = 0.0f;
		for (size_t index = 0; index < walls.size(); index++)
		{
			measuredChange += ratio(redMeasured[index]) - ratio(whiteMeasured[index]);
			referenceChange += ratio(redReferences[index]) - ratio(whiteReferences[index]);
		}
		MESSAGE("R/G change over the seven wall points: field " << measuredChange / 7.0f << ", reference " << referenceChange / 7.0f);
		CHECK(referenceChange > 0.0f);
		CHECK(measuredChange >= 0.7f * referenceChange);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Moving the sun moves the bounce in the same frame")
	{
		// A sun that jumps keeps the field's history going (its turns go on: GIHistoryFrames counts on) but holds the frame
		// alone in it (SettleGlobalIllumination: a history of one frame, growing to c_GIHistoryJumpFrames while the bounces
		// build up): the frame after a 40 degree move holds the new sun's first bounce and none of the old sun's light. Its
		// first bounce is a function of the frame's voxels and turn, so it is the first bounce of a renderer that settled at
		// the new sun, seen through the same turn, within that renderer's own history's averaging (c_SameTurn), and every
		// point lies nearer that renderer's light than the old sun's did, where the old and the new differ by more than 10%.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// With rays too, whose every ray is four in these frames (GetRayBoost): 0.31 of the way at most (0.69 without).
		constexpr float c_Nearer = 0.5f;
		const SunRoomOptions first = DefaultRoom();
		SunRoomOptions second = first;
		second.SunDirection = SunRoomDirection(-40.0f, 60.0f);
		const std::vector<RoomPoint> points = GetWallPoints();
		RoomRender moving(first, c_RoomSize, RoomSpecification());
		const std::vector<glm::vec3> before = moving.Measure(RoomCamera(), points, 6);
		moving.SetSun(second.SunDirection);
		const std::vector<glm::vec3> after = moving.Measure(RoomCamera(), points, 1);
		CHECK(moving.Renderer->GetStats().GIHistoryFrames == 7);
		RoomRender settled(second, c_RoomSize, RoomSpecification());
		const std::vector<glm::vec3> expected = settled.Measure(RoomCamera(), points, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()));
		uint32_t changed = 0;
		for (size_t index = 0; index < points.size(); index++)
		{
			INFO(points[index].Name);
			const float value = Luminance(after[index]);
			const float target = Luminance(expected[index]);
			const float old = Luminance(before[index]);
			if (std::abs(target - old) <= 0.1f * std::max(target, 1e-6f))
				continue;
			changed++;
			MESSAGE(points[index].Name << ": the old sun " << old << ", the frame after the jump " << value << ", the new sun settled " << target);
			CHECK(std::abs(value - target) <= c_Nearer * std::abs(old - target));
		}
		MESSAGE("points the jump changed by more than 10%: " << changed);
		CHECK(changed >= 3);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Paired rooms: the sealed one stays dark")
	{
		// Room B is room A moved 6.2 m east (sharing A's east wall), sealed. Room A's light is the nineteen points' mean, as the
		// sealed room's case takes it: one bounce leaves A's floor nearly dark (its reference is 0-60 nits), so a floor mean alone
		// made the bound a thousandth of a nit. Every point of B is checked, its floor's and ceiling's junctions with the walls
		// too (correction 4).
		// At High, at Ultra (High's field and the near probes, whose marches have their own compiled variants), within
		// c_SealedBound, and at Low within c_PairedLowBound: there room B's floor by its own east wall, sunlit outside, reads up to
		// 0.082 of room A's light in the third frame (main 0.082; 0.090 while the cell march stepped c_GICoarseStepVoxels from
		// level 1 on), Low's 0.2 m voxels holding the 0.2 m walls whole; about 1.1 times that.
		constexpr float c_PairedLowBound = 0.09f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SunRoomOptions room = DefaultRoom();
		room.PairedRoom = true;
		const glm::vec3 toB(6.2f, 0.0f, 0.0f);
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra, GlobalIlluminationLevel::Low })
		{
			const std::string levelName = level == GlobalIlluminationLevel::High ? "High" : level == GlobalIlluminationLevel::Ultra ? "Ultra" : "Low";
			CAPTURE(levelName);
			const float bound = level == GlobalIlluminationLevel::Low ? c_PairedLowBound : c_SealedBound;
			RoomRender wallsA(room, c_RoomSize, RoomSpecification(level));
			RoomRender floorA(room, c_FloorSize, RoomSpecification(level));
			const float meanA = 0.5f * (MeanLuminance(wallsA.Measure(RoomCamera(), GetWallPoints())) + MeanLuminance(floorA.Measure(FloorCamera(), GetFloorPoints())));
			std::vector<RoomPoint> wallPointsB = GetWallPoints(toB);
			const std::vector<RoomPoint> ceilingJunctionsB = GetCeilingJunctions(toB);
			wallPointsB.insert(wallPointsB.end(), ceilingJunctionsB.begin(), ceilingJunctionsB.end());
			std::vector<RoomPoint> floorPointsB = GetFloorPoints(toB, true);
			RoomRender wallsB(room, c_RoomSize, RoomSpecification(level));
			RoomRender floorB(room, c_FloorSize, RoomSpecification(level));
			const std::vector<glm::vec3> valuesB = wallsB.Measure(RoomCamera(toB), wallPointsB);
			const std::vector<glm::vec3> floorValuesB = floorB.Measure(FloorCamera(toB), floorPointsB);
			float largestB = 0.0f;
			for (const glm::vec3& value : valuesB)
				largestB = std::max(largestB, Luminance(value));
			for (const glm::vec3& value : floorValuesB)
				largestB = std::max(largestB, Luminance(value));
			MESSAGE(levelName << ": room A " << meanA << ", room B walls " << MeanLuminance(valuesB) << ", floor " << MeanLuminance(floorValuesB) << ", its brightest point "
				<< largestB / meanA << " of room A");
			CHECK(meanA > 0.0f);
			for (size_t index = 0; index < wallPointsB.size(); index++)
			{
				INFO("room B " << wallPointsB[index].Name);
				CHECK(Luminance(valuesB[index]) <= bound * meanA);
			}
			for (size_t index = 0; index < floorPointsB.size(); index++)
			{
				INFO("room B " << floorPointsB[index].Name << " " << floorPointsB[index].Point.x << ", " << floorPointsB[index].Point.z);
				CHECK(Luminance(floorValuesB[index]) <= bound * meanA);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The sunlit patch's voxels hold its power")
	{
		// Correction 8's split of a miss into geometry and probes: the floor's lit voxel layer (the layer above its top face, which
		// lies on the 0.1 m grid) at High, its radiance times its area against the reference's sunlit floor sampled at the same
		// columns. Marching the sun's shadow through filtered occupancy, and marking voxels solid that a box's edge only touches
		// from outside, closed the window by a voxel or more at each edge: 48% of the power.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SunRoomOptions room = DefaultRoom();
		RoomRender render(room, c_RoomSize, MarchedRoomSpecification());
		render.Measure(RoomCamera(), GetWallPoints());
		const RenderData::GIFieldConstants& field = render.Renderer->GetGlobalIlluminationFieldConstants();
		std::vector<uint8_t> radiance;
		REQUIRE(render.Renderer->ReadGlobalIlluminationVoxels(0, SceneRenderer::GlobalIlluminationTexture::Radiance, radiance));
		const glm::ivec3 dimensions(field.VoxelDimensions);
		const float voxel = field.VoxelOrigin[0].w;
		REQUIRE(voxel > 0.0f);
		// The renderer's origin is the camera's position.
		const glm::vec3 minimum = glm::vec3(-9.0f, 1.5f, -4.5f) + glm::vec3(field.VoxelOrigin[0]);
		const int layer = static_cast<int>(std::floor((0.15f - minimum.y) / voxel));
		REQUIRE(layer >= field.VoxelValidMinimum[0].y);
		REQUIRE(layer < field.VoxelValidMaximum[0].y);
		double power = 0.0;
		double reference = 0.0;
		glm::dvec2 powerCenter(0.0);
		glm::dvec2 referenceCenter(0.0);
		uint32_t columns = 0;
		for (int z = field.VoxelValidMinimum[0].z; z < field.VoxelValidMaximum[0].z; z++)
		{
			for (int x = field.VoxelValidMinimum[0].x; x < field.VoxelValidMaximum[0].x; x++)
			{
				const glm::vec3 center = minimum + (glm::vec3(x, layer, z) + 0.5f) * voxel;
				if (center.x < -13.0f || center.x > -7.0f || center.z < -5.0f || center.z > 1.0f)
					continue;
				columns++;
				const glm::ivec3 texel = ((glm::ivec3(x, layer, z) + glm::ivec3(field.VoxelTexel[0])) % dimensions + dimensions) % dimensions;
				uint16_t value[4];
				std::memcpy(value, radiance.data() + (texel.x + dimensions.x * (texel.y + dimensions.y * texel.z)) * 8, sizeof(value));
				const float alpha = glm::unpackHalf1x16(value[3]);
				if (alpha > 0.0f)
				{
					const glm::vec3 color(glm::unpackHalf1x16(value[0]), glm::unpackHalf1x16(value[1]), glm::unpackHalf1x16(value[2]));
					const double voxelPower = Luminance(color / alpha) / RenderData::c_GIRadianceScale * voxel * voxel;
					power += voxelPower;
					powerCenter += voxelPower * glm::dvec2(center.x, center.z);
				}
				const double referencePower = Luminance(SunRoomRadiance(room, glm::vec3(center.x, 0.1f, center.z), c_Up)) * voxel * voxel;
				reference += referencePower;
				referenceCenter += referencePower * glm::dvec2(center.x, center.z);
			}
		}
		MESSAGE("the floor's sunlit power: voxels " << power << ", reference " << reference << " (" << power / reference << ") over " << columns << " columns");
		// Where the power lies too: a patch of the right power in the wrong place would light the wrong walls.
		powerCenter /= std::max(power, 1e-9);
		referenceCenter /= std::max(reference, 1e-9);
		MESSAGE("the patch's center (x, z): voxels " << powerCenter.x << ", " << powerCenter.y << ", reference " << referenceCenter.x << ", "
			<< referenceCenter.y);
		CHECK(glm::length(powerCenter - referenceCenter) <= 0.05);
		CHECK(columns == 3600u);
		CHECK(power >= 0.9 * reference);
		CHECK(power <= 1.1 * reference);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The ceiling's voxels face up")
	{
		// The walls' inner faces end at the ceiling's underside, a voxel boundary: touching counts as overlap, so their top edges
		// marked the ceiling's layer above them, and their normals turned the ceiling's sunlit top toward the room (normals (0,
		// 0.71, 0.71) along the north wall, with the room moved off the grid at Low). A face's normal goes only to voxels it
		// covers part of or lies on, never to one it touches along an edge: the layer holds no surface, or the walls' hidden tops (up).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const glm::vec3 offset(0.25f * FirstSpacing(GlobalIlluminationLevel::Low), 0.0f, 0.25f * FirstSpacing(GlobalIlluminationLevel::Low));
		SunRoomOptions room = DefaultRoom();
		room.Offset = offset;
		RoomRender render(room, c_RoomSize, RoomSpecification(GlobalIlluminationLevel::Low));
		const SceneCamera camera = RoomCamera(offset);
		render.Measure(camera, {});
		const RenderData::GIFieldConstants& field = render.Renderer->GetGlobalIlluminationFieldConstants();
		const glm::ivec3 dimensions(field.VoxelDimensions);
		std::vector<uint8_t> normals;
		REQUIRE(render.Renderer->ReadGlobalIlluminationVoxels(0, SceneRenderer::GlobalIlluminationTexture::Normal, normals));
		const float voxel = field.VoxelOrigin[0].w;
		uint32_t checked = 0;
		for (int z = field.VoxelValidMinimum[0].z; z < field.VoxelValidMaximum[0].z; z++)
		{
			for (int y = field.VoxelValidMinimum[0].y; y < field.VoxelValidMaximum[0].y; y++)
			{
				for (int x = field.VoxelValidMinimum[0].x; x < field.VoxelValidMaximum[0].x; x++)
				{
					// The ceiling's layer (3.0-3.2 m) over the room and its walls' inner faces, short of the ceiling's own end faces.
					const glm::vec3 center = camera.Position + glm::vec3(field.VoxelOrigin[0]) + (glm::vec3(x, y, z) + 0.5f) * voxel;
					if (std::abs(center.y - 3.1f) > 0.01f || center.x < -13.0f + offset.x || center.x > -6.9f + offset.x || center.z < -5.0f + offset.z
						|| center.z > 1.1f + offset.z)
						continue;
					const glm::ivec3 texel = ((glm::ivec3(x, y, z) + glm::ivec3(field.VoxelTexel[0])) % dimensions + dimensions) % dimensions;
					const int8_t* normal = reinterpret_cast<const int8_t*>(normals.data() + (texel.x + dimensions.x * (texel.y + dimensions.y * texel.z)) * 4);
					INFO("voxel at " << center.x << ", " << center.y << ", " << center.z << ": normal " << normal[0] / 127.0f << ", " << normal[1] / 127.0f << ", "
						<< normal[2] / 127.0f << ", w " << normal[3] / 127.0f);
					CHECK(normal[3] >= 0); // No surface (under the ceiling's top) or the walls' tops under it, never two-sided
					CHECK(std::abs(normal[0]) <= 6);
					CHECK(std::abs(normal[2]) <= 6);
					checked++;
				}
			}
		}
		CHECK(checked == 31u * 31u);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The same frames give the same image")
	{
		// 6.2 with the field's history: the GI is a function of the scene, the camera and the renderer's count of frames (the
		// rotations and the lattices' offsets follow the history's frame, never the clock): two renderers that draw the same nine
		// frames of a still camera agree to the bit in the gi view of the last, at High and Low.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			CAPTURE(level == GlobalIlluminationLevel::High ? "High" : "Low");
			ReadbackImage frames[2];
			for (ReadbackImage& image : frames)
			{
				RoomRender render(DefaultRoom(), c_RoomSize, RoomSpecification(level));
				AssetManager::SetActive(render.Assets.Manager);
				const SceneCamera camera = RoomCamera();
				for (uint32_t frame = 1; frame <= 9; frame++)
					REQUIRE(RenderGIFrame(*render.Renderer, render.SceneData, camera, GIViewOptions()));
				REQUIRE(render.Renderer->GetStats().GlobalIllumination);
				CHECK(render.Renderer->GetStats().GIHistoryFrames == 9);
				REQUIRE(Renderer::ReadTexture(render.Renderer->GetHDRTexture(), image));
			}
			CollectReleases();
			REQUIRE(frames[0].Pixels.size() == frames[1].Pixels.size());
			REQUIRE_FALSE(frames[0].Pixels.empty());
			size_t differing = 0;
			for (size_t index = 0; index < frames[0].Pixels.size(); index++)
				differing += frames[0].Pixels[index] != frames[1].Pixels[index] ? 1 : 0;
			CHECK(differing == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Dead probes")
	{
		// 6.2: cascade 0's probes inside a 2 m closed block are dead (validity 0: no march, no gather takes them), those 0.05 m from
		// its faces partly valid (validity fades as a surface comes near), and GIDeadProbes counts exactly the dead probes (nothing
		// else is in the scene). The block's faces lie 0.05 m past the probe planes (0.25 m + 0.5 m k), so the probes 0.05 m inside
		// its faces at 2.3 m find open space within their cells and move out of it, live (relocation, D18.7: a probe inside an
		// object over a contact or beside a gap serves the gather from the open side); those deeper than half a spacing stay dead.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(glm::vec3(0.58f), 1.0f);
		const glm::vec3 minimum(0.3f);
		const glm::vec3 maximum(2.3f);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(properties), 0.5f * (minimum + maximum), "Block").GetComponent<TransformComponent>().Scale =
			maximum - minimum;
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification());
		renderer->SetViewportSize(c_FloorSize.x, c_FloorSize.y);
		AssetManager::SetActive(assets.Manager);
		const SceneCamera camera = MakeCamera(glm::vec3(1.3f, 1.3f, 4.5f), glm::vec3(1.3f), 70.0f, c_FloorSize);
		// The block's mesh resident first, then the frame that makes the GI and counts its dead probes.
		for (uint32_t frame = 0; frame < 100 && (frame < 2 || renderer->GetStats().PendingAssets > 0 || renderer->GetStats().DeferredProxies > 0); frame++)
			REQUIRE(RenderGIFrame(*renderer, scene, camera, SceneRenderOptions {}));
		// Without HDR output: the frame runs to its end, where the GI's counters are copied back.
		SceneRenderOptions options;
		options.LightingView = SceneLightingView::GlobalIllumination;
		REQUIRE(RenderGIFrame(*renderer, scene, camera, options));
		REQUIRE(renderer->GetStats().GlobalIllumination);
		REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
		renderer->ResolveGPUStats(true);
		const SceneRendererGPUStats& counts = renderer->GetGPUStats();
		REQUIRE(counts.HasGICounters);
		REQUIRE(counts.GICountersRender == renderer->GetRenderCount());

		std::vector<uint8_t> validity;
		REQUIRE(renderer->ReadGlobalIlluminationValidity(0, validity));
		const ProbeCascadeLayout& probes = renderer->GetGlobalIlluminationLayout()->Cascades.front();
		const glm::ivec3 grid(probes.Grid);
		REQUIRE(validity.size() == static_cast<size_t>(grid.x) * grid.y * grid.z * 4);
		const glm::vec3 origin = camera.Position + glm::vec3(renderer->GetGlobalIlluminationFieldConstants().FieldOrigin);
		uint32_t inside = 0;
		uint32_t dead = 0;
		uint32_t relocated = 0;
		uint32_t beside = 0;
		for (int z = 0; z < grid.z; z++)
		{
			for (int y = 0; y < grid.y; y++)
			{
				for (int x = 0; x < grid.x; x++)
				{
					const glm::vec3 position = origin + (glm::vec3(x, y, z) + 0.5f) * probes.Spacing;
					const uint8_t value = validity[(x + grid.x * (y + grid.y * static_cast<size_t>(z))) * 4];
					INFO("probe at " << position.x << ", " << position.y << ", " << position.z << ": validity " << value / 255.0f);
					if (glm::all(glm::greaterThan(position, minimum)) && glm::all(glm::lessThan(position, maximum)))
					{
						inside++;
						const glm::vec3 depth = glm::min(position - minimum, maximum - position);
						if (std::min({ depth.x, depth.y, depth.z }) < 0.5f * probes.Spacing - 0.1f)
						{
							// Moved out through the nearest face (GlobalIllumination.slang's DecodeProbeMove): live, outside the block.
							const size_t texel = (x + grid.x * (y + grid.y * static_cast<size_t>(z))) * 4;
							const glm::vec3 move = (glm::vec3(validity[texel + 1], validity[texel + 2], validity[texel + 3]) - 128.0f) / 127.0f * (0.5f * probes.Spacing);
							const glm::vec3 moved = position + move;
							CHECK(value > 0);
							CHECK_FALSE((glm::all(glm::greaterThan(moved, minimum)) && glm::all(glm::lessThan(moved, maximum))));
							relocated++;
						}
						else
						{
							CHECK(value == 0);
							dead++;
						}
						continue;
					}
					// 0.05 m outside one of the block's faces, level with its middle on the other axes.
					const glm::vec3 outside = glm::max(minimum - position, position - maximum);
					const int axes = (outside.x > 0.0f ? 1 : 0) + (outside.y > 0.0f ? 1 : 0) + (outside.z > 0.0f ? 1 : 0);
					if (axes == 1 && std::max({ outside.x, outside.y, outside.z }) < 0.06f)
					{
						CHECK(value > 0);
						CHECK(value < 255);
						beside++;
					}
				}
			}
		}
		CHECK(inside == 64u);
		CHECK(relocated == 64u - 27u); // Those with a coordinate at 2.25 m
		CHECK(dead == 27u);
		CHECK(beside == 3u * 16u); // The probes 0.05 m outside the three faces at 0.3 m
		CHECK(counts.GIDeadProbes == dead);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The sun lights no voxel inside a sealed room")
	{
		// The sun's walk from a voxel whose surface runs on under a wall (the floor under the walls' feet) went through the wall
		// when it skipped solid voxels holding its own face, or when it started a voxel and more along the ray: 22 floor voxels
		// along the sealed room's south wall were sunlit at Low.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const float spacing = GlobalIllumination::ComputeLayout(level)->Cascades.front().Spacing;
			for (const glm::vec3& offset : { glm::vec3(0.0f), glm::vec3(0.25f * spacing, 0.0f, 0.25f * spacing), glm::vec3(0.5f * spacing, 0.0f, 0.5f * spacing) })
			{
				SunRoomOptions room = DefaultRoom();
				room.SealWindow = true;
				room.Offset = offset;
				RoomRender render(room, c_RoomSize, MarchedRoomSpecification(level));
				render.Measure(RoomCamera(offset), GetWallPoints(offset));
				const uint32_t lit = CountLitVoxels(*render.Renderer, glm::vec3(-9.0f, 1.5f, -4.5f) + offset, glm::vec3(-13.0f, 0.1f, -5.0f) + offset,
					glm::vec3(-7.0f, 3.0f, 1.0f) + offset);
				INFO(std::string(level == GlobalIlluminationLevel::High ? "High" : "Low") << ", offset " << offset.x);
				CHECK(lit == 0u);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("No sky through misses")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SunRoomOptions room;
		room.SunIlluminance = 0.0f;
		room.SealWindow = true;
		room.AmbientColor = glm::vec3(1000.0f);
		const std::vector<RoomPoint> inside = GetFloorPoints(glm::vec3(0.0f), true);
		RoomRender interior(room, c_FloorSize, RoomSpecification());
		const std::vector<glm::vec3> values = interior.Measure(FloorCamera(), inside);
		// The open ground outside, south of the room, seen from above.
		const std::vector<RoomPoint> ground = { { "ground", { -10.0f, 0.0f, 6.0f }, c_Up } };
		RoomRender outside(room, c_FloorSize, RoomSpecification());
		const float groundValue = Luminance(outside.Measure(MakeCamera(glm::vec3(-10.0f, 2.0f, 6.0f), glm::vec3(-10.0f, 0.0f, 6.001f), 90.0f, c_FloorSize), ground)[0]);
		MESSAGE("open ground " << groundValue << ", sealed interior " << MeanLuminance(values));
		CHECK(groundValue > 0.0f);
		for (size_t index = 0; index < inside.size(); index++)
		{
			INFO(inside[index].Name << " " << inside[index].Point.x << ", " << inside[index].Point.z);
			CHECK(Luminance(values[index]) <= c_SealedBound * groundValue);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Probes on a wall's face move off it")
	{
		// The room's inner faces lie on cascade 2's probe planes (odd meters): those probes would die, half inside the walls, and
		// their children took one surviving parent's view from metres away (the north wall's probes read three times the patch's
		// light on the west and a fifth of it on the east). They move along the surface's normal by c_GIProbeMoveVoxels voxels of
		// level 1 and live; a probe in open air stays where it is. Read on the history's first frame, whose lattices lie at their
		// grid places (the frames after offset them: GetFrameLatticeOffset).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		RoomRender render(DefaultRoom(), c_RoomSize, RoomSpecification());
		const SceneCamera camera = RoomCamera();
		render.Measure(camera, {}, 1);
		REQUIRE(render.Renderer->GetStats().GIHistoryFrames == 1);
		const GlobalIlluminationLayout* layout = render.Renderer->GetGlobalIlluminationLayout();
		REQUIRE(layout);
		const float spacing = layout->Cascades[2].Spacing;
		const glm::ivec3 grid(layout->Cascades[2].Grid);
		const float move = RenderData::c_GIProbeMoveVoxels * layout->Levels[1].VoxelSize;
		std::vector<uint8_t> validity;
		REQUIRE(render.Renderer->ReadGlobalIlluminationValidity(2, validity));
		struct Expected
		{
			const char* Name;
			glm::vec3 Position;
			glm::vec3 Move;
		};
		const Expected expectations[] = {
			{ "on the west wall", { -13.0f, 1.0f, -3.0f }, { move, 0.0f, 0.0f } },
			{ "on the east wall", { -7.0f, 1.0f, -3.0f }, { -move, 0.0f, 0.0f } },
			{ "on the north wall", { -11.0f, 1.0f, -5.0f }, { 0.0f, 0.0f, move } },
			{ "on the ceiling", { -11.0f, 3.0f, -3.0f }, { 0.0f, -move, 0.0f } },
			{ "in the open", { -11.0f, 1.0f, -3.0f }, { 0.0f, 0.0f, 0.0f } },
		};
		for (const Expected& expected : expectations)
		{
			INFO(expected.Name);
			const glm::ivec3 probe = FindProbe(*render.Renderer, camera, 2, expected.Position);
			const uint8_t* texel = validity.data() + (static_cast<size_t>(probe.x) + grid.x * (static_cast<size_t>(probe.y) + static_cast<size_t>(grid.y) * probe.z)) * 4;
			const glm::vec3 decoded = (glm::vec3(texel[1], texel[2], texel[3]) - 128.0f) / 127.0f * (0.5f * spacing);
			MESSAGE(expected.Name << ": validity " << texel[0] / 255.0f << ", moved " << decoded.x << ", " << decoded.y << ", " << decoded.z);
			CHECK(texel[0] == 255);
			CHECK(glm::length(decoded - expected.Move) <= 0.02f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Orthographic cameras")
	{
		// An orthographic camera 5 m above the yard runs the GI, and its gi view equals a perspective camera's at the same point
		// within 2% at the image center (the field follows the camera's position, never its projection).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		AssetManager::SetActive(assets.Manager);
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification());
		renderer->SetViewportSize(256, 256);
		const glm::vec3 position(0.5f, 5.0f, -3.0f);
		const glm::vec3 target(0.5f, 0.0f, -2.9f);
		const SceneCamera cameras[] = { LookAt(position, target), OrthographicLookAt(position, target, 6.0f) };
		float centers[2] = {};
		for (int index = 0; index < 2; index++)
		{
			CAPTURE(index);
			for (uint32_t frame = 0; frame < 4; frame++)
				REQUIRE(RenderGIFrame(*renderer, scene, cameras[index], GIViewOptions()));
			REQUIRE(renderer->GetStats().GlobalIllumination);
			REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
			glm::vec3 sum(0.0f);
			for (uint32_t dy = 0; dy < 3; dy++)
			{
				for (uint32_t dx = 0; dx < 3; dx++)
					sum += glm::vec3(ReadHalfTexel(image, image.Width / 2 - 1 + dx, image.Height / 2 - 1 + dy));
			}
			centers[index] = Luminance(sum / 9.0f / c_RoomPreExposure);
		}
		MESSAGE("the image center: perspective " << centers[0] << ", orthographic " << centers[1]);
		CHECK(centers[0] > 0.0f);
		CHECK(centers[1] == doctest::Approx(centers[0]).epsilon(0.02));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe's move off a wall does not depend on the camera's distance")
	{
		// The move was c_GIProbeMoveVoxels voxels of the finest level holding the probe: a camera risen far enough above the room
		// that level 1 no longer holds the west wall's probe doubled it, from 0.3 m to 0.6 m (the probe's light and its
		// children's stepped in one frame). It is that many voxels of the cascade's minimum level from every camera.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		RoomRender render(DefaultRoom(), c_RoomSize, RoomSpecification());
		render.Measure(RoomCamera(), {});
		const GlobalIlluminationLayout* layout = render.Renderer->GetGlobalIlluminationLayout();
		REQUIRE(layout);
		REQUIRE(layout->Cascades[2].MinimumLevel == 1);
		const float spacing = layout->Cascades[2].Spacing;
		const glm::ivec3 grid(layout->Cascades[2].Grid);
		const float move = RenderData::c_GIProbeMoveVoxels * layout->Levels[1].VoxelSize;
		const glm::vec3 probePosition(-13.0f, 1.0f, -3.0f);
		// The room camera, and one 6 m above the probe: beyond level 1's weight (its window reaches 6.4 m up, less its scroll and
		// guard voxels), well within level 2's.
		const SceneCamera cameras[] = { RoomCamera(), LookAt(glm::vec3(-10.0f, 7.0f, -2.0f), glm::vec3(-10.5f, 0.0f, -2.5f), 16.0f / 9.0f) };
		for (const SceneCamera& camera : cameras)
		{
			CAPTURE(camera.Position.y);
			render.Measure(camera, {});
			const glm::vec3 relative = probePosition - camera.Position;
			MESSAGE("level 1's weight at the probe: " << GlobalIllumination::GetLevelWeight(layout->Levels[1], relative));
			std::vector<uint8_t> validity;
			REQUIRE(render.Renderer->ReadGlobalIlluminationValidity(2, validity));
			const glm::ivec3 probe = FindProbe(*render.Renderer, camera, 2, probePosition);
			const uint8_t* texel = validity.data() + (static_cast<size_t>(probe.x) + grid.x * (static_cast<size_t>(probe.y) + static_cast<size_t>(grid.y) * probe.z)) * 4;
			const glm::vec3 decoded = (glm::vec3(texel[1], texel[2], texel[3]) - 128.0f) / 127.0f * (0.5f * spacing);
			MESSAGE("validity " << texel[0] / 255.0f << ", moved " << decoded.x << ", " << decoded.y << ", " << decoded.z);
			CHECK(glm::length(decoded - glm::vec3(move, 0.0f, 0.0f)) <= 0.02f);
		}
		CHECK(GlobalIllumination::GetLevelWeight(layout->Levels[1], probePosition - cameras[1].Position) == 0.0f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Relocated probes move continuously as the camera walks through the voxel levels' blend")
	{
		// Relocation (D18.7) searched the occupancy blended over the voxel levels by the camera's distance, with a hard threshold
		// and a hard choice of the best candidate, so a probe crossing the blend of level 0 into level 1 (whose 0.2 m voxels make
		// surfaces fatter) flipped its choice and jumped 0.1-0.4 m in one frame: a ring of popping probes about 6 m around a
		// moving camera at High. Each level searches its own voxels (world data) and the moves blend by the levels' weights, so a
		// 2 cm step of the camera moves a probe and changes its validity by little. The block of "Dead probes": the probes 0.05 m
		// inside its faces relocate out of it; the camera walks along x so that those inside its +x face cross level 0's edge
		// (5.2 to 6 m away).
		constexpr uint32_t c_Steps = 40;
		constexpr float c_Step = 0.02f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(glm::vec3(0.58f), 1.0f);
		const glm::vec3 minimum(0.3f);
		const glm::vec3 maximum(2.3f);
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(properties), 0.5f * (minimum + maximum), "Block").GetComponent<TransformComponent>().Scale =
			maximum - minimum;
		constexpr glm::uvec2 c_Size { 256, 256 };
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification());
		renderer->SetViewportSize(c_Size.x, c_Size.y);
		AssetManager::SetActive(assets.Manager);
		// The 64 probes inside the block (0.75 to 2.25 m on each axis); the 37 with a coordinate at 2.25 m relocate.
		std::vector<glm::vec3> probePositions;
		for (int z = 0; z < 4; z++)
		{
			for (int y = 0; y < 4; y++)
			{
				for (int x = 0; x < 4; x++)
					probePositions.push_back(glm::vec3(0.75f) + 0.5f * glm::vec3(x, y, z));
			}
		}
		std::vector<glm::vec3> previousPositions;
		std::vector<float> previousValidity;
		float largestMove = 0.0f;
		float largestValidityChange = 0.0f;
		float largestJump = 0.0f;
		for (uint32_t step = 0; step <= c_Steps; step++)
		{
			const float distance = 5.2f + c_Step * static_cast<float>(step);
			const glm::vec3 eye(2.25f - distance, 1.3f, 1.3f);
			const SceneCamera camera = MakeCamera(eye, eye + glm::vec3(1.0f, 0.0f, 0.0f), 70.0f, c_Size);
			for (uint32_t frame = 0; frame < 100 && (frame < 2 || renderer->GetStats().PendingAssets > 0 || renderer->GetStats().DeferredProxies > 0); frame++)
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
			REQUIRE(renderer->GetStats().GlobalIllumination);
			REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
			std::vector<uint8_t> validity;
			REQUIRE(renderer->ReadGlobalIlluminationValidity(0, validity));
			const ProbeCascadeLayout& probes = renderer->GetGlobalIlluminationLayout()->Cascades.front();
			const glm::ivec3 grid(probes.Grid);
			std::vector<glm::vec3> positions;
			std::vector<float> values;
			for (const glm::vec3& position : probePositions)
			{
				const glm::ivec3 probe = FindProbe(*renderer, camera, 0, position);
				const uint8_t* texel = validity.data() + (static_cast<size_t>(probe.x) + grid.x * (static_cast<size_t>(probe.y) + static_cast<size_t>(grid.y) * probe.z)) * 4;
				positions.push_back(position + (glm::vec3(texel[1], texel[2], texel[3]) - 128.0f) / 127.0f * (0.5f * probes.Spacing));
				values.push_back(texel[0] / 255.0f);
			}
			if (!previousPositions.empty())
			{
				for (size_t index = 0; index < positions.size(); index++)
				{
					const float moved = glm::length(positions[index] - previousPositions[index]);
					const float changed = std::abs(values[index] - previousValidity[index]);
					if (moved > largestMove || changed > largestValidityChange)
					{
						const glm::vec3& probe = probePositions[index];
						MESSAGE("step " << step << " (" << distance << " m), probe at " << probe.x << ", " << probe.y << ", " << probe.z << ": moved " << moved
							<< " m, validity " << previousValidity[index] << " -> " << values[index]);
					}
					largestMove = std::max(largestMove, moved);
					largestValidityChange = std::max(largestValidityChange, changed);
				}
			}
			for (size_t index = 0; index < positions.size(); index++)
				largestJump = std::max(largestJump, glm::length(positions[index] - probePositions[index]));
			previousPositions = std::move(positions);
			previousValidity = std::move(values);
		}
		MESSAGE("per 2 cm step: a probe moved at most " << largestMove << " m, its validity changed at most " << largestValidityChange);
		CHECK(largestJump > 0.05f); // Probes relocated
		CHECK(largestMove <= 0.035f);
		CHECK(largestValidityChange <= 0.18f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A strafe's gi view is the same in every run, and a settled renderer's at its camera within bounds")
	{
		// The field is a function of world data, of where the camera stood and of the renderer's count of frames, never of the
		// clock: two renderers that settle at the yard's fence and strafe along it (13 frames, 0.02 m each, one bounce) agree to
		// the bit in the gi view, the field, the harmonics drawn surfaces read, cascade 0's validity and its depth moments. The
		// strafe's last frame keeps its history (each probe keeps its world place while the field scrolls), so it lies within
		// c_Largest (each 32 px block's mean) and c_Mean (the blocks' mean) of a renderer settled at the last camera (measured:
		// 3.75% and 0.090%, bounded at 1.5 times; the history's own wander between two settled frames is about as large:
		// "Bounces settle after a cut").
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr float c_Largest = 0.056f;
		constexpr float c_Mean = 0.00135f;
		const float aspect = static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y);
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		struct Reading
		{
			ReadbackImage Image;
			std::vector<uint8_t> Field;
			std::vector<uint8_t> Harmonics;
			std::vector<uint8_t> Validity;
			std::vector<uint8_t> Depth;
		};
		const auto read = [&](SceneRenderer& renderer)
		{
			Reading reading;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), reading.Image));
			REQUIRE(renderer.ReadGlobalIlluminationField(reading.Field));
			REQUIRE(renderer.ReadGlobalIlluminationFieldIrradiance(reading.Harmonics));
			REQUIRE(renderer.ReadGlobalIlluminationValidity(0, reading.Validity));
			REQUIRE(renderer.ReadGlobalIlluminationFieldDepth(reading.Depth));
			return reading;
		};
		const auto settle = [&](SceneRenderer& renderer, const SceneCamera& camera)
		{
			for (uint32_t frame = 0; frame < RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 8 && (frame == 0 || !renderer.GetStats().GlobalIlluminationSettled); frame++)
				REQUIRE(RenderGIFrame(renderer, scene, camera, GIViewOptions()));
			REQUIRE(renderer.GetStats().GlobalIlluminationSettled);
		};
		Reading strafes[2];
		for (Reading& reading : strafes)
		{
			Scope<SceneRenderer> strafe = CreateScope<SceneRenderer>(RoomSpecification());
			strafe->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			settle(*strafe, YardStrafe(0, 1.0f, aspect));
			for (uint32_t frame = 1; frame <= 13; frame++)
				REQUIRE(RenderGIFrame(*strafe, scene, YardStrafe(frame, 1.0f, aspect), GIViewOptions()));
			REQUIRE_FALSE(strafe->GetStats().GlobalIlluminationPending);
			CHECK(strafe->GetStats().GIHistoryFrames > 13);
			reading = read(*strafe);
			strafe.reset();
			CollectReleases();
		}
		CHECK(strafes[0].Image.Pixels == strafes[1].Image.Pixels);
		CHECK(strafes[0].Field == strafes[1].Field);
		CHECK(strafes[0].Harmonics == strafes[1].Harmonics);
		CHECK(strafes[0].Validity == strafes[1].Validity);
		CHECK(strafes[0].Depth == strafes[1].Depth);
		Scope<SceneRenderer> fresh = CreateScope<SceneRenderer>(RoomSpecification());
		fresh->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		settle(*fresh, YardStrafe(13, 1.0f, aspect));
		const Reading settled = read(*fresh);
		fresh.reset();
		CollectReleases();
		const std::vector<float> moved = BlockMeans(strafes[0].Image);
		const std::vector<float> still = BlockMeans(settled.Image);
		const float largest = LargestBlockChange(still, moved);
		const float mean = MeanBlockChange(still, moved);
		MESSAGE("the strafe's last gi view against a renderer settled there: the largest block " << 100.0f * largest << "%, the mean "
			<< 100.0f * mean << "%");
		CHECK(largest <= c_Largest);
		CHECK(mean <= c_Mean);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A still camera's field is the same in every run")
	{
		// The same frames give the same field, to the byte, frame by frame: the faces, the harmonics drawn surfaces read and the
		// depth moments of two renderers drawing a still camera's twelve frames. One driver (NVIDIA 621.1) ran the reduce's sums in
		// two ways from dispatch to dispatch, a unit in the last place apart (a face of one probe, the harmonics of some 180), in a
		// process that had drawn this suite's cases before on a busy machine: GI/FieldReduce.comp's sums are `precise` since.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const float aspect = static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y);
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		constexpr uint32_t c_Frames = 12;
		std::vector<std::vector<uint8_t>> fields[2];
		std::vector<std::vector<uint8_t>> harmonics[2];
		std::vector<std::vector<uint8_t>> depths[2];
		for (uint32_t run = 0; run < 2; run++)
		{
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification());
			renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			for (uint32_t frame = 0; frame < c_Frames; frame++)
			{
				REQUIRE(RenderGIFrame(*renderer, scene, YardStrafe(13, 1.0f, aspect), GIViewOptions()));
				REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
				fields[run].emplace_back();
				harmonics[run].emplace_back();
				depths[run].emplace_back();
				REQUIRE(renderer->ReadGlobalIlluminationField(fields[run].back()));
				REQUIRE(renderer->ReadGlobalIlluminationFieldIrradiance(harmonics[run].back()));
				REQUIRE(renderer->ReadGlobalIlluminationFieldDepth(depths[run].back()));
				REQUIRE_FALSE(fields[run].back().empty());
			}
			renderer.reset();
			CollectReleases();
		}
		uint32_t fieldChanges = 0;
		uint32_t harmonicsChanges = 0;
		uint32_t depthChanges = 0;
		uint32_t historyChanges = 0;
		for (uint32_t frame = 0; frame < c_Frames; frame++)
		{
			fieldChanges += fields[0][frame] != fields[1][frame] ? 1 : 0;
			harmonicsChanges += harmonics[0][frame] != harmonics[1][frame] ? 1 : 0;
			depthChanges += depths[0][frame] != depths[1][frame] ? 1 : 0;
			// The history moves the field from frame to frame: what is compared is not one frame's field twelve times.
			historyChanges += frame > 0 && fields[0][frame] != fields[0][frame - 1] ? 1 : 0;
		}
		MESSAGE("of " << c_Frames << " frames, the second run's faces differed in " << fieldChanges << ", the harmonics in " << harmonicsChanges
			<< ", the depth moments in " << depthChanges);
		CHECK(fieldChanges == 0);
		CHECK(harmonicsChanges == 0);
		CHECK(depthChanges == 0);
		CHECK(historyChanges == c_Frames - 1);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A sunlit floor's light is continuous across the voxel levels' blends")
	{
		// The sun's walk from a voxel where its level blends into the next (weight below one half) read the coarser level from
		// its start, inside that level's voxel holding the floor: the floor's lit layer went dark in a ring at each level's edge
		// (about 5.8 m and 11.6 m from the camera at High), and wholly under a camera 2.6 m above it. Every voxel a read takes
		// (weight above 0) holds the sunlit floor's light.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		MaterialProperties white;
		const AssetHandle material = assets.AddMaterial(white);
		// A 60 m floor whose top (y 0.1) lies on level 0's grid, in the middle of level 1's voxels.
		AddMesh(scene, BuiltinAssets::CubeMesh, material, glm::vec3(0.0f, -0.4f, 0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(60.0f, 1.0f, 60.0f);
		AddSun(scene, glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f)), 10.0f, false);
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(MarchedRoomSpecification());
		renderer->SetViewportSize(256, 256);
		AssetManager::SetActive(assets.Manager);
		for (const float height : { 1.7f, 2.7f })
		{
			CAPTURE(height);
			const SceneCamera camera = LookAt(glm::vec3(0.3f, height, 0.2f), glm::vec3(0.3f, 0.0f, 8.0f));
			bool settled = false;
			for (uint32_t frame = 0; frame < 100 && !settled; frame++)
			{
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
				settled = renderer->GetStats().GlobalIlluminationSettled;
			}
			REQUIRE(settled);
			const GlobalIlluminationLayout* layout = renderer->GetGlobalIlluminationLayout();
			REQUIRE(layout);
			const RenderData::GIFieldConstants& field = renderer->GetGlobalIlluminationFieldConstants();
			const glm::ivec3 dimensions(field.VoxelDimensions);
			for (uint32_t level = 0; level < 2; level++)
			{
				CAPTURE(level);
				std::vector<uint8_t> radiance;
				REQUIRE(renderer->ReadGlobalIlluminationVoxels(level, SceneRenderer::GlobalIlluminationTexture::Radiance, radiance));
				const float voxel = field.VoxelOrigin[level].w;
				REQUIRE(voxel > 0.0f);
				const glm::vec3 minimum = camera.Position + glm::vec3(field.VoxelOrigin[level]);
				// The layer holding the floor's light: level 0's lit layer above the top (y 0.1-0.2), level 1's voxels holding it.
				const int layer = static_cast<int>(std::floor((0.15f - minimum.y) / voxel));
				REQUIRE(layer >= field.VoxelValidMinimum[level].y);
				REQUIRE(layer < field.VoxelValidMaximum[level].y);
				float lowest = std::numeric_limits<float>::max();
				float highest = 0.0f;
				uint32_t taken = 0;
				uint32_t blended = 0;
				for (int z = field.VoxelValidMinimum[level].z; z < field.VoxelValidMaximum[level].z; z++)
				{
					for (int x = field.VoxelValidMinimum[level].x; x < field.VoxelValidMaximum[level].x; x++)
					{
						const glm::vec3 center = minimum + (glm::vec3(x, layer, z) + 0.5f) * voxel;
						const float weight = GlobalIllumination::GetLevelWeight(layout->Levels[level], center - camera.Position);
						if (weight <= 0.0f)
							continue;
						taken++;
						blended += weight < 0.5f ? 1u : 0u;
						const glm::ivec3 texel = ((glm::ivec3(x, layer, z) + glm::ivec3(field.VoxelTexel[level])) % dimensions + dimensions) % dimensions;
						uint16_t value[4];
						std::memcpy(value, radiance.data() + (texel.x + dimensions.x * (texel.y + dimensions.y * texel.z)) * 8, sizeof(value));
						const float alpha = glm::unpackHalf1x16(value[3]);
						const float light = alpha > 0.0f
							? Luminance(glm::vec3(glm::unpackHalf1x16(value[0]), glm::unpackHalf1x16(value[1]), glm::unpackHalf1x16(value[2])) / alpha) : 0.0f;
						lowest = std::min(lowest, light);
						highest = std::max(highest, light);
					}
				}
				MESSAGE("height " << height << ", level " << level << ": " << taken << " voxels taken (" << blended << " below half weight), light "
					<< lowest << " to " << highest);
				CHECK(blended > 0u);
				CHECK(highest > 0.0f);
				CHECK(lowest >= 0.99f * highest);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The probes beside the north wall see the patch's light")
	{
		// The twelve cascade-0 probes 0.25 m from the north wall, 1.25 m up: their +Z faces (toward the sunlit floor patch 4-5 m
		// away and the window) against the reference. The patch is half a texel of cascade 2 seen from there: one ray a texel caught
		// it whole for some probes and missed it for others (2-3 times the reference on the west, 0.14-0.4 on the east), and the
		// probes beside a wall took the view of one parent metres away. A guard against that defect, within half the reference
		// either way (measured 0.60-0.88: the voxels' floor layer, read up to a tenth full, lies above the floor and makes the patch
		// look smaller from this low; Gate W's bound is on the walls' light, 6.2 case 1).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SunRoomOptions room = DefaultRoom();
		RoomRender render(room, c_RoomSize, RoomSpecification());
		const SceneCamera camera = RoomCamera();
		render.Measure(camera, {});
		const auto check = [&](const char* when, float least, float most)
		{
			std::vector<uint8_t> field;
			REQUIRE(render.Renderer->ReadGlobalIlluminationField(field));
			std::string table = fmt::format("+Z faces 0.25 m from the north wall, {} (field / reference):", when);
			for (float x = -12.75f; x < -7.0f; x += 0.5f)
			{
				const glm::vec3 position(x, 1.25f, -4.75f);
				const float value = ReadFieldFace(*render.Renderer, camera, field, position, 4);
				const float reference = Luminance(SunRoomReference(room, position, glm::vec3(0.0f, 0.0f, 1.0f)));
				table += fmt::format("\n  x {:6.2f}: {:6.1f} / {:6.1f} ({:.2f})", x, value, reference, value / reference);
				INFO("x " << x << ": " << value << " against " << reference);
				CHECK(value >= least * reference);
				CHECK(value <= most * reference);
			}
			MESSAGE(table);
		};
		// Few rays of a probe meet the patch: exact, it is as bright as the sun makes it and not blurred over voxels, so the first
		// frames after a cut hold up to 1.54 times the reference, whose four rays for one they are (GetRayBoost; 2.4 without; the march
		// 0.60-0.88), and only a cycle of turns says what the probe sees.
		check("the first frames", 0.5f, PerTracer(1.5f, 1.7f));
		for (uint32_t frame = 0; IsGIRaysRun() && frame < 2 * RenderData::c_GIHistoryRayTurns; frame++)
			render.Measure(camera, {});
		if (IsGIRaysRun())
			check("two cycles of turns later", 0.5f, 1.5f);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The north wall's light does not depend on the camera")
	{
		// Correction 14a: camera A sees the floor's sunlit patch and the north wall, camera B (2 m from that wall) has the patch behind
		// it; the wall's light comes from world data either way, within 10% between the two (they read the clipmap's levels with
		// other weights). Both rooms are held at once: each render activates its own room's assets (RoomRender::Measure), else the
		// first read the second's and took the default white for its plaster (1.75 times the light).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SunRoomOptions room = DefaultRoom();
		std::vector<RoomPoint> points;
		for (float x : { -12.0f, -10.0f, -8.0f })
		{
			for (float y : { 1.0f, 2.0f })
				points.push_back({ fmt::format("north wall x {} y {}", x, y), { x, y, -5.0f }, -c_North });
		}
		const glm::vec3 target(-10.0f, 1.6f, -5.1f);
		RoomRender renderA(room, c_RoomSize, RoomSpecification());
		RoomRender renderB(room, c_RoomSize, RoomSpecification());
		const std::vector<glm::vec3> valuesA = renderA.Measure(MakeCamera(glm::vec3(-10.0f, 1.6f, 0.8f), target, 70.0f, c_RoomSize), points);
		const std::vector<glm::vec3> valuesB = renderB.Measure(MakeCamera(glm::vec3(-10.0f, 1.6f, -3.0f), target, 70.0f, c_RoomSize), points);
		for (size_t index = 0; index < points.size(); index++)
		{
			const float a = Luminance(valuesA[index]);
			const float b = Luminance(valuesB[index]);
			INFO(points[index].Name << ": camera A " << a << ", camera B " << b);
			CHECK(a > 0.0f);
			CHECK(std::abs(b - a) <= 0.1f * a);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The north wall keeps its light around the sun's patch on it")
	{
		// A sun 6 degrees above the horizon shines through the south window onto the north wall: its patch there (x -11 to -9, y 0.27
		// to 1.55) is some 18,000 nits, on a wall the room's bounces light to a few hundred. A point of the wall takes nothing from
		// the patch, which lies in its own plane, but the probes 0.25 m in front of the wall see the patch behind that plane. Their
		// ambient cubes' +Z faces leave it out (a face holds the light of its own hemisphere); a read that weighs light from behind
		// the normal's plane shows there as a glow or, where the weight is negative, as dark blotches (the harmonics alone, whose
		// kernel is negative from 104 to 145 degrees off the normal, read 0.48 to 0.67 of the faces on the patch and 0.74 above it).
		// So the gi view of the wall, at the points behind the probes of four rows, against those probes' +Z faces: on the patch,
		// beside it, above it and away from it. Measured with the cubes as the read's floor (Include/GIField.slang's
		// ReadProbeIrradiance): 0.999 to 1.085 (the harmonics weigh the light straight ahead 6% above the cosine, so a wall facing
		// a lit room reads a little over its face).
		constexpr float c_Below = 0.03f;
		constexpr float c_Above = 0.15f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-6.0f, 0.0f);
		std::vector<RoomPoint> points;
		for (float y : { 0.75f, 1.25f, 1.75f, 2.25f })
		{
			for (float x = -12.75f; x < -7.0f; x += 0.5f)
				points.push_back({ fmt::format("north wall x {} y {}", x, y), { x, y, -5.0f }, -c_North });
		}
		RoomRender render(room, c_RoomSize, RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
		const SceneCamera camera = MakeCamera(glm::vec3(-10.0f, 1.5f, -0.6f), glm::vec3(-10.0f, 1.0f, -5.0f), 70.0f, c_RoomSize);
		const std::vector<glm::vec3> values = render.Measure(camera, points, c_BounceFrames);
		std::vector<uint8_t> field;
		REQUIRE(render.Renderer->ReadGlobalIlluminationField(field));
		std::string table = "The north wall's gi view over its probes' +Z faces (rows y 0.75, 1.25, 1.75, 2.25; the patch: x -11 to -9, y 0.27 to 1.55):";
		float lowest = std::numeric_limits<float>::max();
		float highest = 0.0f;
		for (size_t index = 0; index < points.size(); index++)
		{
			const float value = Luminance(values[index]);
			const float face = ReadFieldFace(*render.Renderer, camera, field, points[index].Point + glm::vec3(0.0f, 0.0f, 0.25f), 4);
			if (index % 12 == 0)
				table += "\n ";
			table += fmt::format(" {:5.0f}/{:<5.0f}", value, face);
			INFO(points[index].Name << ": " << value << " against the face's " << face);
			REQUIRE(face > 0.0f);
			lowest = std::min(lowest, value / face);
			highest = std::max(highest, value / face);
			CHECK(value >= (1.0f - c_Below) * face);
			CHECK(value <= (1.0f + c_Above) * face);
		}
		MESSAGE(table);
		MESSAGE("gi view over the face: " << lowest << " to " << highest);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A wall between the axes keeps its light at the sun's patch on it")
	{
		// The same low sun onto a plaster panel that stands in the room turned 30 degrees about Y: the sun lights the panel's face
		// west of x -9 (y 0.5 to 1.8) and leaves the rest in the south wall's shadow. The room lights the whole face about evenly,
		// so its gi view on the patch against its gi view in the shadow, at two heights. The harmonics alone read 0.79 to 1.17 of
		// the shadowed part's mean there: the patch's light behind the plane took up to a fifth away (in a room that the patch
		// alone lights, the showcase's hut, the wall around it went black). With the probes' cubes as the read's floor
		// (Include/GIField.slang's ReadProbeIrradiance) the patch reads 2.2 to 2.7 times the shadowed part: between the axes a
		// cube blends the hemispheres of two axes, which hold some of the patch's own light. That is the read of the build before,
		// under sunlight hundreds of times as bright; 0.75 m into the shadow it is 3% above the harmonics', 1.25 m in 1%. So the
		// patch never reads below c_Lowest of the shadowed part (the blotches), nor above c_Highest of it (a read that takes more
		// from behind the plane than the cubes do).
		constexpr float c_Lowest = 0.9f;
		constexpr float c_Highest = 3.0f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SunRoomOptions room;
		room.SunDirection = SunRoomDirection(-6.0f, 0.0f);
		RoomRender render(room, c_RoomSize, RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
		const glm::quat turn = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::vec3 normal = turn * glm::vec3(0.0f, 0.0f, 1.0f);
		const glm::vec3 along = turn * glm::vec3(1.0f, 0.0f, 0.0f);
		const glm::vec3 faceCenter(-9.0f, 1.3f, -3.2f);
		MaterialProperties plaster;
		plaster.BaseColor = glm::vec4(glm::vec3(0.58f), 1.0f);
		plaster.Roughness = 1.0f;
		plaster.Metallic = 0.0f;
		Entity panel = AddMesh(render.SceneData, BuiltinAssets::CubeMesh, render.Assets.AddMaterial(plaster), faceCenter - 0.15f * normal, "Panel");
		TransformComponent& transform = panel.GetComponent<TransformComponent>();
		transform.Scale = glm::vec3(3.8f, 2.4f, 0.3f);
		transform.Rotation = turn;
		panel.MarkModified<TransformComponent>();
		std::vector<RoomPoint> points;
		constexpr size_t c_LitPoints = 6;
		for (float offset : { -1.5f, -1.0f, -0.5f, 0.75f, 1.25f })
		{
			for (float y : { 1.0f, 1.25f })
				points.push_back({ fmt::format("panel {} m along, y {}", offset, y), glm::vec3(faceCenter.x, y, faceCenter.z) + offset * along, normal });
		}
		const SceneCamera camera = MakeCamera(faceCenter + 2.4f * normal + glm::vec3(0.0f, 0.2f, 0.0f), faceCenter - glm::vec3(0.0f, 0.2f, 0.0f), 70.0f, c_RoomSize);
		const std::vector<glm::vec3> values = render.Measure(camera, points, c_BounceFrames);
		float shadow = 0.0f;
		for (size_t index = c_LitPoints; index < points.size(); index++)
			shadow += Luminance(values[index]) / static_cast<float>(points.size() - c_LitPoints);
		REQUIRE(shadow > 0.0f);
		std::string row;
		for (size_t index = 0; index < points.size(); index++)
		{
			const float value = Luminance(values[index]);
			row += fmt::format(" {:.0f}", value);
			if (index >= c_LitPoints)
				continue;
			INFO(points[index].Name << ": " << value << " against the shadowed part's " << shadow);
			CHECK(value >= c_Lowest * shadow);
			CHECK(value <= c_Highest * shadow);
		}
		MESSAGE("The panel's gi view (on the patch 1.5, 1.0 and 0.5 m from its edge, then 0.75 and 1.25 m into the shadow; y 1.0 and 1.25 each):"
			<< row << "; the shadowed part's mean " << shadow);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A sealed room stays dark")
	{
		// The window filled with plaster: the nineteen points' mean at most erhe's 0.0017 of the open room's, and every junction of
		// the floor and the ceiling with the walls (correction 4) too, at High and Low, with the room moved by a quarter and a half
		// of the first cascade's spacing along x and z (the probe planes cut its walls at three places); with one bounce, and with
		// the bounce's gain 1 too (6.4: re-injection must not carry a leak further), settled. Low bounces once whatever the gain
		// (GlobalIlluminationLayout::Bounces): with every bounce, at the quarter offset the walls' pixels in its north-west
		// three-wall corner took light through the walls in the gather (73 nits; 0.019 with one bounce, whose outside there is
		// dark), so its pass with the gain 1 guards that Low's default stays dark.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		for (const float bounceGain : { 0.0f, 1.0f })
		{
			for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low, GlobalIlluminationLevel::Ultra })
			{
				const float spacing = FirstSpacing(level);
				const uint32_t frames = bounceGain > 0.0f ? c_BounceFrames : 3;
				for (float share : { 0.0f, 0.25f, 0.5f })
				{
					// Ultra (High's field and the near probes, whose marches have their own compiled variants) with one bounce, on the grid.
					if (level == GlobalIlluminationLevel::Ultra && (bounceGain > 0.0f || share > 0.0f))
						continue;
					const glm::vec3 offset(share * spacing, 0.0f, share * spacing);
					const std::string name = fmt::format("{}, offset {} m, bounce gain {}", level == GlobalIlluminationLevel::High ? "High"
						: level == GlobalIlluminationLevel::Low ? "Low" : "Ultra", offset.x, bounceGain);
					CAPTURE(name);
					SunRoomOptions open = DefaultRoom();
					open.Offset = offset;
					SunRoomOptions sealed = open;
					sealed.SealWindow = true;
					std::vector<RoomPoint> walls = GetWallPoints(offset);
					const std::vector<RoomPoint> ceilingJunctions = GetCeilingJunctions(offset);
					walls.insert(walls.end(), ceilingJunctions.begin(), ceilingJunctions.end());
					const std::vector<RoomPoint> floors = GetFloorPoints(offset, true);
					const auto measure = [&](const SunRoomOptions& room, std::vector<glm::vec3>& wallValues, std::vector<glm::vec3>& floorValues)
					{
						RoomRender wallRender(room, c_RoomSize, RoomSpecification(level, bounceGain));
						wallValues = wallRender.Measure(RoomCamera(offset), walls, frames);
						RoomRender floorRender(room, c_FloorSize, RoomSpecification(level, bounceGain));
						floorValues = floorRender.Measure(FloorCamera(offset), floors, frames);
					};
					// The nineteen points: the ten on the walls and ceiling, the floor's nine.
					const auto nineteenMean = [](const std::vector<glm::vec3>& wallValues, const std::vector<glm::vec3>& floorValues)
					{
						float sum = 0.0f;
						for (size_t index = 0; index < 10; index++)
							sum += Luminance(wallValues[index]);
						for (size_t index = 0; index < 9; index++)
							sum += Luminance(floorValues[index]);
						return sum / 19.0f;
					};
					std::vector<glm::vec3> openWalls, openFloors, sealedWalls, sealedFloors;
					measure(open, openWalls, openFloors);
					measure(sealed, sealedWalls, sealedFloors);
					CollectReleases();
					const float openMean = nineteenMean(openWalls, openFloors);
					const float sealedMean = nineteenMean(sealedWalls, sealedFloors);
					float largest = 0.0f;
					std::string largestName;
					for (size_t index = 0; index < walls.size() + floors.size(); index++)
					{
						const bool wall = index < walls.size();
						const float value = Luminance(wall ? sealedWalls[index] : sealedFloors[index - walls.size()]);
						if (value > largest)
						{
							largest = value;
							largestName = wall ? walls[index].Name : floors[index - walls.size()].Name;
						}
					}
					MESSAGE(name << ": open room " << openMean << ", sealed " << sealedMean << " (" << sealedMean / openMean << "), its brightest point "
						<< largestName << " " << largest << " (" << largest / openMean << ")");
					CHECK(openMean > 0.0f);
					CHECK(sealedMean <= c_SealedBound * openMean);
					for (size_t index = 10; index < walls.size(); index++)
					{
						INFO(walls[index].Name);
						CHECK(Luminance(sealedWalls[index]) <= c_SealedBound * openMean);
					}
					for (size_t index = 9; index < floors.size(); index++)
					{
						INFO(floors[index].Name << " " << floors[index].Point.x << ", " << floors[index].Point.z);
						CHECK(Luminance(sealedFloors[index]) <= c_SealedBound * openMean);
					}
				}
			}
		}
		// Settled, every turn of the history's cycle taken (twice): some turns' rays found their way through the window's seal, so
		// the floor where the open room's sun patch lies lit up only then (wave 10, GI-4b: 0.00126 of the open floor's light at
		// High and 2.8e-5 at Low after 64 frames, none after 3; the look-dev shot's gi view showed it). Since the history averages
		// whole cycles of turns with main's merge (GI-4c) the floor reads 0 at both: its points, its junctions and the patch's
		// against the open floor's mean, within c_SettledSealedBound.
		constexpr float c_SettledSealedBound = 1.0e-5f;
		// The walls and the ceiling from the room camera (the look-dev shot's), every bounce, voxelized as the editor does (within
		// its budget a frame), each point on its own, and a grid of points over the south wall beside the seal, where Low's 0.2 m
		// voxels hold the 0.2 m wall whole (the look-dev's sealed room at Low glows there). High reads 0 everywhere (main up to
		// 1.4e-4 of the open floor); Low's largest point reads 0.0057 of the open floor and the wall west of the seal 0.0024 on
		// average, from the first settled frame on (main, whose rays turned frame by frame, 0.0005 to 0.0043 on average over the
		// frames 49 to 400, its largest point 0.0098): bounded at c_SealedLowWallBound, about 1.15 times the largest point.
		constexpr float c_SealedLowWallBound = 0.0065f;
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const std::string levelName = level == GlobalIlluminationLevel::High ? "High, settled" : "Low, settled";
			CAPTURE(levelName);
			const uint32_t c_SettledFrames = 2 * RenderData::GetGIHistoryTurns(IsGIRaysRun());
			SunRoomOptions open = DefaultRoom();
			SunRoomOptions sealed = open;
			sealed.SealWindow = true;
			std::vector<RoomPoint> floors = GetFloorPoints(glm::vec3(0.0f), true);
			for (const glm::vec3& point : { glm::vec3(-7.7f, 0.1f, -1.5f), glm::vec3(-8.1f, 0.1f, -0.9f), glm::vec3(-7.3f, 0.1f, -0.7f), glm::vec3(-8.4f, 0.1f, -2.0f) })
				floors.push_back({ "floor in the open room's sun patch", point, c_Up });
			RoomRender openRender(open, c_FloorSize, RoomSpecification(level));
			const std::vector<glm::vec3> openFloors = openRender.Measure(FloorCamera(), GetFloorPoints(), c_SettledFrames);
			RoomRender sealedRender(sealed, c_FloorSize, RoomSpecification(level));
			const std::vector<glm::vec3> sealedFloors = sealedRender.Measure(FloorCamera(), floors, c_SettledFrames);
			CollectReleases();
			const float openMean = MeanLuminance(openFloors);
			float largest = 0.0f;
			for (const glm::vec3& value : sealedFloors)
				largest = std::max(largest, Luminance(value));
			MESSAGE(levelName << ": the open floor " << openMean << ", the sealed floor's brightest point " << largest << " (" << largest / openMean << ")");
			CHECK(openMean > 0.0f);
			for (size_t index = 0; index < floors.size(); index++)
			{
				INFO(floors[index].Name << " " << floors[index].Point.x << ", " << floors[index].Point.z);
				CHECK(Luminance(sealedFloors[index]) <= c_SettledSealedBound * openMean);
			}
			std::vector<RoomPoint> walls = GetWallPoints();
			const std::vector<RoomPoint> ceilingJunctions = GetCeilingJunctions();
			walls.insert(walls.end(), ceilingJunctions.begin(), ceilingJunctions.end());
			const size_t sideStart = walls.size();
			for (int side = 0; side < 2; side++)
			{
				// 7 x 6 points from the corner to the seal's edge, 0.95 to 2.85 m up.
				for (int column = 0; column < 7; column++)
				{
					for (int row = 0; row < 6; row++)
					{
						const float x = side == 0 ? -12.9f + 0.3f * static_cast<float>(column) : -7.1f - 0.3f * static_cast<float>(column);
						walls.push_back({ side == 0 ? "south wall west of the seal" : "south wall east of the seal", { x, 0.95f + 0.38f * static_cast<float>(row), 1.0f }, c_North });
					}
				}
			}
			SceneRendererSpecification wallSpecification = RoomSpecification(level, 1.0f);
			wallSpecification.GlobalIllumination.VoxelizeTrianglesOnCut = GlobalIlluminationSettings {}.VoxelizeTrianglesOnCut;
			RoomRender sealedWallRender(sealed, c_RoomSize, wallSpecification);
			const std::vector<glm::vec3> sealedWalls = sealedWallRender.Measure(RoomCamera(), walls, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + c_SettledFrames);
			CollectReleases();
			const float wallBound = level == GlobalIlluminationLevel::High ? c_SettledSealedBound : c_SealedLowWallBound;
			std::string wallTable;
			size_t largestWall = 0;
			for (size_t index = 0; index < walls.size(); index++)
			{
				const float value = Luminance(sealedWalls[index]);
				if (value > Luminance(sealedWalls[largestWall]))
					largestWall = index;
				if (index < sideStart)
					wallTable += fmt::format(" {} {:.3g};", walls[index].Name, value / openMean);
				INFO(walls[index].Name << " " << walls[index].Point.x << ", " << walls[index].Point.y << ", " << walls[index].Point.z);
				CHECK(value <= wallBound * openMean);
			}
			for (size_t side = 0; side < 2; side++)
			{
				float sum = 0.0f;
				for (size_t index = sideStart + 42 * side; index < sideStart + 42 * (side + 1); index++)
					sum += Luminance(sealedWalls[index]);
				wallTable += fmt::format(" {} (mean) {:.3g};", walls[sideStart + 42 * side].Name, sum / 42.0f / openMean);
			}
			MESSAGE(levelName << ", every bounce: the sealed walls against the open floor:" << wallTable << " the largest " << walls[largestWall].Name << " ("
				<< walls[largestWall].Point.x << ", " << walls[largestWall].Point.y << ") " << Luminance(sealedWalls[largestWall]) / openMean);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The sealed room's cells keep its inside from the outside")
	{
		// The voxels' cells (4 x 4 x 4 a voxel) are watertight: in every level, at High and Low, with the room moved by a quarter
		// and a half of the first cascade's spacing (its faces in the cells' middles and on their boundaries), a flood through
		// the open cells from the room's middle (six neighbors: the path of a ray stepping from cell to cell) never leaves the
		// room's shell, the outer faces of its 0.2 m walls, 0.1 m floor and 0.2 m ceiling, and reaches every cell wholly inside
		// it; every cell wholly inside a wall, the floor, the ceiling or the window's seal is solid (the fill, not only the faces).
		// The cells are kept on request (GlobalIlluminationSettings::SubVoxelCells).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		for (GlobalIlluminationLevel quality : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			for (float share : { 0.0f, 0.25f, 0.5f })
			{
				const glm::vec3 offset(share * FirstSpacing(quality), 0.0f, share * FirstSpacing(quality));
				CAPTURE(quality == GlobalIlluminationLevel::High ? "High" : "Low");
				CAPTURE(offset.x);
				SunRoomOptions sealed = DefaultRoom();
				sealed.Offset = offset;
				sealed.SealWindow = true;
				SceneRendererSpecification specification = RoomSpecification(quality);
				specification.GlobalIllumination.SubVoxelCells = true;
				RoomRender render(sealed, c_RoomSize, specification);
				render.Measure(RoomCamera(offset), GetWallPoints(offset));
				const GlobalIlluminationLayout* layout = render.Renderer->GetGlobalIlluminationLayout();
				REQUIRE(layout);
				const glm::vec3 shellMinimum = glm::vec3(-13.2f, 0.0f, -5.2f) + offset;
				const glm::vec3 shellMaximum = glm::vec3(-6.8f, 3.2f, 1.2f) + offset;
				for (uint32_t level = 0; level < layout->Levels.size(); level++)
				{
					CAPTURE(level);
					const glm::uvec3 dimensions = layout->Levels[level].Dimensions;
					const float cellSize = layout->Levels[level].VoxelSize / static_cast<float>(RenderData::c_GICellsPerAxis);
					std::vector<uint8_t> cells;
					REQUIRE(render.Renderer->ReadGlobalIlluminationVoxels(level, SceneRenderer::GlobalIlluminationTexture::Cells, cells));
					const auto isSolid = [&](const glm::ivec3& cell)
					{
						const glm::ivec3 voxel = glm::ivec3(glm::floor(glm::vec3(cell) / static_cast<float>(RenderData::c_GICellsPerAxis)));
						const glm::uvec3 texel = GlobalIllumination::GetTexel(glm::i64vec3(voxel), dimensions);
						const size_t index = texel.x + dimensions.x * (static_cast<size_t>(texel.y) + static_cast<size_t>(dimensions.y) * texel.z);
						uint64_t value = 0;
						std::memcpy(&value, cells.data() + index * sizeof(value), sizeof(value));
						const glm::ivec3 inside = cell - voxel * static_cast<int>(RenderData::c_GICellsPerAxis);
						const int bit = inside.x + 4 * inside.y + 16 * inside.z;
						return ((value >> bit) & 1ull) != 0;
					};
					// The flood's box: the shell and a margin of a cell, whose cells count as outside.
					const glm::ivec3 first = glm::ivec3(glm::floor(shellMinimum / cellSize)) - 1;
					const glm::ivec3 last = glm::ivec3(glm::floor(shellMaximum / cellSize)) + 1;
					const glm::ivec3 size = last - first + 1;
					{
						const glm::i64vec3 firstVoxel = glm::i64vec3(glm::floor(glm::vec3(first) / static_cast<float>(RenderData::c_GICellsPerAxis)));
						const glm::i64vec3 lastVoxel = glm::i64vec3(glm::floor(glm::vec3(last) / static_cast<float>(RenderData::c_GICellsPerAxis)));
						REQUIRE(render.Renderer->GetVoxelClipmap()->GetLevel(level).Valid.Contains(VoxelBox { firstVoxel, lastVoxel + glm::i64vec3(1) }));
					}
					const auto indexOf = [&](const glm::ivec3& cell)
					{
						const glm::ivec3 local = cell - first;
						return static_cast<size_t>(local.x) + size.x * (static_cast<size_t>(local.y) + static_cast<size_t>(size.y) * local.z);
					};
					std::vector<uint8_t> seen(static_cast<size_t>(size.x) * size.y * size.z, 0);
					const glm::ivec3 middle = glm::ivec3(glm::floor((glm::vec3(-10.0f, 1.5f, -2.0f) + offset) / cellSize));
					REQUIRE_FALSE(isSolid(middle));
					std::vector<glm::ivec3> open { middle };
					seen[indexOf(middle)] = 1;
					uint64_t reached = 0;
					uint64_t escaped = 0;
					while (!open.empty())
					{
						const glm::ivec3 cell = open.back();
						open.pop_back();
						reached++;
						const glm::vec3 center = (glm::vec3(cell) + 0.5f) * cellSize;
						if (glm::any(glm::lessThan(center, shellMinimum)) || glm::any(glm::greaterThan(center, shellMaximum)))
						{
							escaped++;
							continue;
						}
						for (int axis = 0; axis < 3; axis++)
						{
							for (int side : { -1, 1 })
							{
								glm::ivec3 neighbor = cell;
								neighbor[axis] += side;
								if (glm::any(glm::lessThan(neighbor, first)) || glm::any(glm::greaterThan(neighbor, last)) || seen[indexOf(neighbor)] != 0
									|| isSolid(neighbor))
									continue;
								seen[indexOf(neighbor)] = 1;
								open.push_back(neighbor);
							}
						}
					}
					MESSAGE(fmt::format("{} offset {} m, level {}: {} open cells inside, {} outside", quality == GlobalIlluminationLevel::High ? "High" : "Low",
						offset.x, level, reached - escaped, escaped));
					// The room's inside (6 x 2.9 x 6 m) is open: the cells wholly within it, and no others (those its faces pass
					// through share the walls' volume). A face on the cells' grid (within a thousandth of a cell) leaves the cell
					// beyond it open.
					const auto countWithin = [&](double minimum, double maximum)
					{
						const double low = minimum / static_cast<double>(cellSize);
						const double high = maximum / static_cast<double>(cellSize);
						const double lowCell = std::abs(low - std::round(low)) < 1e-3 ? std::round(low) : std::ceil(low);
						const double highCell = std::abs(high - std::round(high)) < 1e-3 ? std::round(high) : std::floor(high);
						return static_cast<uint64_t>(std::max(highCell - lowCell, 0.0));
					};
					const glm::dvec3 insideMinimum = glm::dvec3(-13.0, 0.1, -5.0) + glm::dvec3(offset);
					const glm::dvec3 insideMaximum = glm::dvec3(-7.0, 3.0, 1.0) + glm::dvec3(offset);
					const uint64_t within = countWithin(insideMinimum.x, insideMaximum.x) * countWithin(insideMinimum.y, insideMaximum.y)
						* countWithin(insideMinimum.z, insideMaximum.z);
					CHECK(reached - escaped == within);
					CHECK(escaped == 0);
					// The solid boxes' cells (the ground is a plane: its top face's cells only).
					uint64_t openInBoxes = 0;
					for (const RoomBox& box : GetSunRoomBoxes(sealed))
					{
						if (box.Ground)
							continue;
						const glm::ivec3 boxFirst = glm::ivec3(glm::ceil(box.Minimum / static_cast<double>(cellSize) - 1e-3));
						const glm::ivec3 boxLast = glm::ivec3(glm::floor(box.Maximum / static_cast<double>(cellSize) + 1e-3));
						for (int z = boxFirst.z; z < boxLast.z; z++)
						{
							for (int y = boxFirst.y; y < boxLast.y; y++)
							{
								for (int x = boxFirst.x; x < boxLast.x; x++)
									openInBoxes += isSolid(glm::ivec3(x, y, z)) ? 0 : 1;
							}
						}
					}
					CHECK(openInBoxes == 0);
				}
				CollectReleases();
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A sealed hall stays dark")
	{
		// Correction 2: a 16 m hall, whose cascade-2 probes' 8 m rays end inside it, merges its parents' sunlit outside through the
		// wall unless the lead-in reaches back to the probe; and the top cascade's rays must cross its 0.2 m walls in voxels that
		// hold them (level 2's 0.4 m voxels let 0.0031 to 0.056 of the open hall's light in). The sealed hall's twelve points at
		// most 0.0017 of the same hall's with its 2 x 1.3 m window, at High, with the hall moved as the sealed room is, and each of
		// its junctions with the south wall too (correction 4).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const float spacing = FirstSpacing(GlobalIlluminationLevel::High);
		for (float share : { 0.0f, 0.25f, 0.5f })
		{
			const glm::vec3 offset(share * spacing, 0.0f, share * spacing);
			CAPTURE(offset.x);
			SunRoomOptions open = DefaultRoom();
			open.Hall = true;
			open.Offset = offset;
			SunRoomOptions sealed = open;
			sealed.SealWindow = true;
			const std::vector<RoomPoint> points = GetHallPoints(offset);
			const std::vector<RoomPoint> junctions = GetHallJunctions(offset);
			std::vector<glm::vec3> openValues;
			std::vector<glm::vec3> sealedValues;
			std::vector<glm::vec3> sealedJunctions;
			{
				RoomRender openRender(open, c_RoomSize, RoomSpecification());
				openValues = openRender.Measure(HallCamera(offset), points);
				RoomRender sealedRender(sealed, c_RoomSize, RoomSpecification());
				sealedValues = sealedRender.Measure(HallCamera(offset), points);
				sealedJunctions = ReadPoints(*sealedRender.Renderer, HallCamera(offset), junctions);
			}
			CollectReleases();
			float error = 0.0f;
			const std::string table = FormatTable(fmt::format("The open hall, offset {} m, against the reference:", offset.x), points, openValues,
				References(open, points), error);
			MESSAGE(table << "\n  open mean " << MeanLuminance(openValues) << ", sealed mean " << MeanLuminance(sealedValues) << " ("
				<< MeanLuminance(sealedValues) / MeanLuminance(openValues) << ")");
			CHECK(MeanLuminance(openValues) > 0.0f);
			CHECK(MeanLuminance(sealedValues) <= c_SealedBound * MeanLuminance(openValues));
			for (size_t index = 0; index < junctions.size(); index++)
			{
				INFO(junctions[index].Name);
				CHECK(Luminance(sealedJunctions[index]) <= c_SealedBound * MeanLuminance(openValues));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A moving prop occludes the ground beside it every frame, without a pop per voxel")
	{
		// 5b (R5): a box sliding a fifth of a voxel a frame across eight voxels, 0.3 m beside a row of ground points under a
		// constant sky, one bounce (the box sends nothing: what the points lose is the sky it hides). While it moves it takes
		// the share of their sky the box itself hides (GetMoverSkyShare, within 15%: 10.8% of the light for 9.8%, the field's
		// history behind it short; 10.1% without the history, 12.1% with a history four times as long; left out of the
		// voxels until it rested, it took none; its static voxels, off the grid here, take 7.9%), and the points' light changes
		// smoothly: the largest second difference over the frames, over the value, stays under 2% (the spec's flicker measure:
		// 1.1%, 0.53% without the history; whole voxels turning on gave the lab 15%, the box's plain share of each voxel 5.4% and 3.8% here: Docs/
		// DeveloperGuide.md, "Global illumination"). That is the move once the voxels it left have faded (c_GIMoverFadeSeconds,
		// the first 15 frames here, while the box crosses its first three voxels); from rest through the fade it stays under
		// c_StartSecond (2.9%: its triangles' voxels give way to the box, which without the fade is one frame's step and a
		// second difference of 15.8%).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::vector<RoomPoint> points = GetMoverPoints();
		const glm::vec3 white(0.7f);
		constexpr uint32_t c_Middle = c_MoverFrames / 2;
		float open = 0.0f;
		float restingOcclusion = 0.0f;
		{
			MoverRender empty(false, nullptr, 0.0f);
			open = SumLuminance(empty.Settle(points));
			MoverRender resting(false, &white, c_MoverStart + c_MoverStep * static_cast<float>(c_Middle));
			restingOcclusion = open - SumLuminance(resting.Settle(points));
		}
		CollectReleases();
		float reference = 0.0f;
		for (const RoomPoint& point : points)
			reference += 1.0f - GetMoverSkyShare(point.Point, c_MoverStart + c_MoverStep * static_cast<float>(c_Middle));
		reference *= open / static_cast<float>(points.size());
		MESSAGE("the open ground's light " << open / static_cast<float>(points.size()) << " nits per albedo; a resting prop takes " << 100.0f * restingOcclusion / open
			<< "% of the points' light, the box itself " << 100.0f * reference / open << "% of their sky");
		REQUIRE(restingOcclusion > 0.03f * open);

		MoverRender moving(false, &white, c_MoverStart);
		// frames[index]: the box index steps into the move (0: at rest).
		std::vector<std::vector<glm::vec3>> frames;
		frames.push_back(moving.Settle(points));
		float leastOcclusion = std::numeric_limits<float>::max();
		for (uint32_t frame = 1; frame <= c_MoverFrames; frame++)
		{
			moving.MoveTo(c_MoverStart + c_MoverStep * static_cast<float>(frame));
			frames.push_back(moving.Frame(points));
			CHECK(moving.Renderer->GetStats().GIMovingProxies == 1);
			leastOcclusion = std::min(leastOcclusion, open - SumLuminance(frames.back()));
		}
		const float movingOcclusion = open - SumLuminance(frames[c_Middle]);
		MESSAGE("moving through the same place it takes " << 100.0f * movingOcclusion / open << "%, at least " << 100.0f * leastOcclusion / open << "% in every frame");
		CHECK(movingOcclusion >= 0.85f * reference);
		CHECK(movingOcclusion <= 1.15f * reference);
		CHECK(leastOcclusion >= 0.5f * restingOcclusion);

		constexpr float c_StartSecond = 0.04f;
		// The fade lasts c_GIMoverFadeSeconds from the frame of the first step.
		const size_t fadeFrames = static_cast<size_t>(std::ceil(RenderData::c_GIMoverFadeSeconds / c_MoverFrameSeconds)) + 1;
		float largest = 0.0f;
		float largestStart = 0.0f;
		double sum = 0.0;
		uint32_t count = 0;
		for (size_t frame = 1; frame + 1 < frames.size(); frame++)
		{
			for (size_t point = 0; point < points.size(); point++)
			{
				const float value = Luminance(frames[frame][point]);
				const float second = std::abs(Luminance(frames[frame + 1][point]) - 2.0f * value + Luminance(frames[frame - 1][point])) / std::max(value, 1e-3f);
				if (frame <= fadeFrames)
				{
					largestStart = std::max(largestStart, second);
					continue;
				}
				largest = std::max(largest, second);
				sum += second;
				count++;
			}
		}
		MESSAGE("second difference over the value: largest " << 100.0f * largest << "%, mean " << 100.0 * sum / count << "%; while the voxels it left fade, largest "
			<< 100.0f * largestStart << "%");
		CHECK(largest <= 0.02f);
		CHECK(largestStart <= c_StartSecond);
		moving.Renderer.reset();
		CollectReleases();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A moving prop bounces its color while it moves")
	{
		// A red box in the sun: its sunlit face reddens the ground before it while it slides, as it does resting in the same place
		// (what it adds to the points' red over green: 0.229 moving for 0.227 resting, at least 0.213 in every frame; none before).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::vector<RoomPoint> points = GetMoverPoints();
		const glm::vec3 red(0.8f, 0.05f, 0.05f);
		constexpr uint32_t c_Middle = c_MoverFrames / 2;
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra })
		{
			const std::string levelName = RendererQuality::GlobalIlluminationLevelToString(level);
			CAPTURE(levelName);
			float open = 0.0f;
			float restingTint = 0.0f;
			{
				MoverRender empty(true, nullptr, 0.0f, level);
				open = GetRedShare(empty.Settle(points));
				MoverRender resting(true, &red, c_MoverStart + c_MoverStep * static_cast<float>(c_Middle), level);
				restingTint = GetRedShare(resting.Settle(points)) - open;
			}
			CollectReleases();
			MESSAGE(levelName << ", red over green: " << open << " on the open ground, " << open + restingTint << " before the resting prop");
			REQUIRE(restingTint > 0.1f);

			MoverRender moving(true, &red, c_MoverStart, level);
			moving.Settle(points);
			float leastTint = std::numeric_limits<float>::max();
			float movingTint = 0.0f;
			for (uint32_t frame = 1; frame <= c_MoverFrames; frame++)
			{
				moving.MoveTo(c_MoverStart + c_MoverStep * static_cast<float>(frame));
				const float tint = GetRedShare(moving.Frame(points)) - open;
				leastTint = std::min(leastTint, tint);
				if (frame == c_Middle)
					movingTint = tint;
			}
			MESSAGE("moving through the same place it adds " << movingTint << " (resting " << restingTint << "), at least " << leastTint << " in every frame");
			CHECK(movingTint >= 0.75f * restingTint);
			// With rays 0.264 moving and 0.288 resting: they start at the probes' own places, not where the resting box's voxels move
			// the probes beside it (GI/ProbeOriginRays.comp; from there it tinted the ground by 0.094).
			CHECK(movingTint <= 1.25f * restingTint);
			CHECK(leastTint >= 0.5f * restingTint);
			moving.Renderer.reset();
			CollectReleases();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A prop that stops keeps its light to within its two forms' difference")
	{
		// The red box in the sun rests, slides for longer than a fade lasts and stops off the voxel grid. The frame of its last
		// step holds its shadow on the sky and its bounce, but not yet the resting prop's light: it is within c_FormStep of a
		// fresh renderer's resting prop (20.7% at the worst point and channel here; it depends on where on the grid the box
		// stops), which is what the box's two forms differ by: its triangles' voxels are whole ones, fatter than the box with
		// soft edges the dynamic layer holds, and a probe the box covers finds its way out of the one elsewhere than out of the
		// other. So "its light is in place the frame it stops" (the owner's ruling) is met in part: the object's light is
		// there, and up to a fifth of a point's light still changes in the half second after (more in a closed room: "A box
		// that stops in a closed room", below).
		// Where one form takes the other's place, the frame it starts and the frame its triangles are voxelized again
		// (c_GIMoverRestSeconds after its last step by the renderer's clock, not frames), the voxels fade over
		// c_GIMoverFadeSeconds instead of changing in that frame, which stepped a point's light by 26.5% and 26.1% here (a
		// second difference of 4.9% over the run):
		// - the frame it starts changes nothing (c_StartStep), and the frames of the move step by at most c_MoveStep: 2.94% while
		//   the sun's walk lets go of the voxels that leave (it passes voxels under c_GITouchOccupancy), 3.16% once their fade is
		//   over (main 2.86% and 2.58%); about 1.1 times the largest. With the history's frames rounded down to whole ones (the
		//   history then took a frame near a mover at 1, 1/2 or 1/3 instead of its weight between) it read 4.26%;
		// - no frame after the last step changes a point's light by more than c_HandoverStep (2.37%: the steps left are probes
		//   whose way out of the box changes and voxels changing kind, a few a frame);
		// - the largest second difference of the points' light over the whole run stays under c_Second (0.55%; the spec's flicker
		//   measure, 2% for a steady move, which "A moving prop occludes the ground beside it" holds);
		// - through the hand-over a point's light stays between the box's (the wait's last frame) and the voxels' (faded) but
		//   for c_Excursion of its light (3.91%; main 4.01%).
		// Faded, it is within c_Rested of a fresh renderer's resting prop that drew as many frames (the field's history: what its
		// probes saw of the move has faded, and both histories turned alike).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr float c_Rested = 0.01f;
		constexpr float c_FormStep = 0.25f;
		constexpr float c_StartStep = 0.01f;
		// The rays' exact faces: a probe's ray that meets the box in one frame and passes it in the next steps farther (4.78%).
		const float c_MoveStep = PerTracer(0.035f, 0.055f);
		constexpr float c_HandoverStep = 0.06f;
		constexpr float c_Second = 0.04f;
		constexpr float c_Excursion = 0.045f;
		const std::vector<RoomPoint> points = GetMoverPoints();
		const glm::vec3 red(0.8f, 0.05f, 0.05f);
		constexpr uint32_t c_Steps = 22;
		const float end = c_MoverStart + c_MoverStep * static_cast<float>(c_Steps);
		constexpr uint32_t c_LaterFrames = 60 + c_HistoryFadeFrames;
		std::vector<glm::vec3> expected;
		std::vector<glm::vec3> expectedLater;
		{
			MoverRender fresh(true, &red, end);
			expected = fresh.Settle(points);
			for (uint32_t frame = 0; frame < c_Steps + c_LaterFrames; frame++)
				expectedLater = fresh.Frame(points);
		}
		CollectReleases();

		MoverRender moving(true, &red, c_MoverStart);
		std::vector<std::vector<glm::vec3>> frames;
		frames.push_back(moving.Settle(points));
		float largestStart = 0.0f;
		float largestMoving = 0.0f;
		float nextMoving = 0.0f; // The largest step of the move but one
		float largestSteady = 0.0f; // The largest once the voxels it left have faded
		for (uint32_t frame = 1; frame <= c_Steps; frame++)
		{
			moving.MoveTo(c_MoverStart + c_MoverStep * static_cast<float>(frame));
			frames.push_back(moving.Frame(points));
			const float step = GetLargestStep(frames[frames.size() - 2], frames.back());
			if (frame == 1)
			{
				// The frame it starts: its triangles' voxels leave, and fade into the box that takes their place.
				largestStart = step;
				CHECK(moving.Renderer->GetStats().GIMoverFades > 0);
			}
			if (moving.Renderer->GetStats().GIMoverFades == 0)
				largestSteady = std::max(largestSteady, step);
			nextMoving = std::max(nextMoving, std::min(step, largestMoving));
			largestMoving = std::max(largestMoving, step);
		}
		const std::vector<glm::vec3> stopped = frames.back();
		CHECK(moving.Renderer->GetStats().GIMovingProxies == 1);
		CHECK(moving.Renderer->GetStats().GIMoverFades == 0);
		float largestLater = 0.0f;
		float largestDrift = 0.0f;
		uint32_t restFrames = 0;
		uint32_t fadeFrames = 0;
		// A second of the renderer's clock: twice the rest and the fade.
		for (uint32_t frame = 1; frame <= c_LaterFrames; frame++)
		{
			frames.push_back(moving.Frame(points));
			if (moving.Renderer->GetStats().GIMovingProxies == 1)
				restFrames = frame;
			fadeFrames += moving.Renderer->GetStats().GIMoverFades > 0 ? 1u : 0u;
			largestLater = std::max(largestLater, GetLargestStep(frames[frames.size() - 2], frames.back()));
			largestDrift = std::max(largestDrift, GetLargestStep(stopped, frames.back()));
		}
		CHECK(moving.Renderer->GetStats().GIMovingProxies == 0);
		CHECK(moving.Renderer->GetStats().GIMoverBricks == 0);
		CHECK(moving.Renderer->GetStats().GIMoverDispatches == 0);
		float largestFresh = 0.0f;
		float largestRested = 0.0f;
		for (size_t point = 0; point < points.size(); point++)
		{
			const float scale = std::max(LargestComponent(expected[point]), 1e-3f);
			largestFresh = std::max(largestFresh, LargestComponent(glm::abs(stopped[point] - expected[point])) / scale);
			largestRested = std::max(largestRested, LargestComponent(glm::abs(frames.back()[point] - expectedLater[point])) / std::max(LargestComponent(expectedLater[point]), 1e-3f));
		}
		float largestSecond = 0.0f;
		for (size_t frame = 1; frame + 1 < frames.size(); frame++)
		{
			for (size_t point = 0; point < points.size(); point++)
			{
				const float value = Luminance(frames[frame][point]);
				largestSecond = std::max(largestSecond, std::abs(Luminance(frames[frame + 1][point]) - 2.0f * value + Luminance(frames[frame - 1][point])) / std::max(value, 1e-3f));
			}
		}
		// From the wait's last frame (the box alone) to the faded one (its triangles' voxels alone).
		const size_t waited = c_Steps + restFrames;
		const float largestOutside = GetLargestExcursion(frames, waited, frames[waited], frames.back());
		std::string stepCurve;
		for (size_t frame = 1; frame < frames.size(); frame++)
			stepCurve += fmt::format("{}{:.2f}", frame == c_Steps + 1 ? " | " : " ", 100.0f * GetLargestStep(frames[frame - 1], frames[frame]));
		MESSAGE("a point's largest step frame by frame (%; the move's " << c_Steps << " steps | after it stopped):" << stepCurve);
		MESSAGE("through the hand-over a point's light leaves the range between the box's and the voxels' by at most " << 100.0f * largestOutside << "%");
		MESSAGE("a frame steps at most " << 100.0f * largestStart << "% when it starts, " << 100.0f * largestMoving << "% while it moves (" << 100.0f * nextMoving
			<< "% but for that frame, " << 100.0f * largestSteady << "% once the voxels it left have faded) and " << 100.0f * largestLater
			<< "% after it stopped; second difference over the value at most " << 100.0f * largestSecond << "%");
		MESSAGE("the frame it stops is within " << 100.0f * largestFresh << "% of a fresh renderer's resting prop; later frames drift at most " << 100.0f * largestDrift
			<< "% from it; it waited " << restFrames << " frames (" << static_cast<float>(restFrames) * c_MoverFrameSeconds << " s) in the dynamic layer and faded for "
			<< fadeFrames << "; faded, within " << 100.0f * largestRested << "% of the fresh one");
		CHECK(largestStart <= c_StartStep);
		CHECK(largestMoving <= c_MoveStep);
		CHECK(largestLater <= c_HandoverStep);
		CHECK(largestSecond <= c_Second);
		CHECK(largestOutside <= c_Excursion);
		CHECK(largestFresh <= c_FormStep);
		CHECK(largestRested <= c_Rested);
		// The waits are the clock's: c_GIMoverRestSeconds and c_GIMoverFadeSeconds at 60 frames a second, whatever the frame rate.
		CHECK(static_cast<float>(restFrames) * c_MoverFrameSeconds <= RenderData::c_GIMoverRestSeconds + c_MoverFrameSeconds);
		CHECK(fadeFrames > 0);
		CHECK(static_cast<float>(fadeFrames) * c_MoverFrameSeconds <= RenderData::c_GIMoverFadeSeconds + c_MoverFrameSeconds);
		moving.Renderer.reset();
		CollectReleases();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A resting prop makes no mover work, and one that moved and rested leaves a fresh renderer's voxels")
	{
		// The dynamic layer is empty while nothing moves: no brick, no dispatch of its pass (GIMoverDispatches: the frames run
		// the passes they ran before the layer existed), the same voxels every frame. What a mover's bricks held is put back as
		// it was: once it has rested and its voxels have faded (three quarters of a second here for the half both take), every
		// level's textures are a fresh renderer's, to the byte, and the points' light, after as many frames of the field's
		// history, is the fresh renderer's within c_RestedLight of it: what the mover's probes remember of its move has faded.
		constexpr float c_RestedLight = 0.01f;
		constexpr uint32_t c_RestFrames = 45 + c_HistoryFadeFrames;
		constexpr uint32_t c_Frames = 3 + 11 + c_RestFrames; // The moved renderer's: settled, moving, resting
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::vector<RoomPoint> points = GetMoverPoints();
		const glm::vec3 red(0.8f, 0.05f, 0.05f);
		const float end = c_MoverStart + 0.03f * 11.0f;
		std::vector<std::vector<uint8_t>> freshLevels;
		std::vector<std::vector<uint8_t>> levels;
		std::vector<glm::vec3> freshLight;
		{
			MoverRender fresh(true, &red, end);
			for (uint32_t frame = 0; frame < c_Frames; frame++)
			{
				freshLight = fresh.Frame(points);
				CHECK(fresh.Renderer->GetStats().GIMovingProxies == 0);
				CHECK(fresh.Renderer->GetStats().GIMoverBricks == 0);
				CHECK(fresh.Renderer->GetStats().GIMoverDispatches == 0);
				if (frame == 2)
					ReadVoxels(*fresh.Renderer, 4, freshLevels);
				if (frame > 2 && frame < 6)
				{
					ReadVoxels(*fresh.Renderer, 4, levels);
					CHECK(levels == freshLevels);
				}
			}
		}
		CollectReleases();

		MoverRender moved(true, &red, c_MoverStart);
		std::vector<glm::vec3> movedLight = moved.Settle(points);
		uint32_t bricks = 0;
		for (uint32_t frame = 1; frame <= 11; frame++)
		{
			moved.MoveTo(c_MoverStart + 0.03f * static_cast<float>(frame));
			moved.Frame(points);
			bricks = std::max(bricks, moved.Renderer->GetStats().GIMoverBricks);
			CHECK(moved.Renderer->GetStats().GIMoverDispatches > 0);
		}
		CHECK(bricks > 0);
		for (uint32_t frame = 0; frame < c_RestFrames; frame++)
			movedLight = moved.Frame(points);
		CHECK(moved.Renderer->GetStats().GIHistoryFrames == c_Frames);
		CHECK(moved.Renderer->GetStats().GIMovingProxies == 0);
		CHECK(moved.Renderer->GetStats().GIMoverBricks == 0);
		CHECK(moved.Renderer->GetStats().GIMoverDispatches == 0);
		ReadVoxels(*moved.Renderer, 4, levels);
		REQUIRE(levels.size() == freshLevels.size());
		for (size_t index = 0; index < levels.size(); index++)
		{
			CAPTURE(index);
			CHECK(levels[index] == freshLevels[index]);
		}
		float largest = 0.0f;
		for (size_t point = 0; point < points.size(); point++)
			largest = std::max(largest, std::abs(Luminance(movedLight[point]) / std::max(Luminance(freshLight[point]), 1e-3f) - 1.0f));
		MESSAGE("the mover's points after its rest against the fresh renderer's: at most " << 100.0f * largest << "% apart");
		CHECK(largest <= c_RestedLight);
		moved.Renderer.reset();
		CollectReleases();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A prop that moves, pauses and moves on while the camera walks leaves a still prop's voxels")
	{
		// What the dynamic layer puts back holds while the levels' windows scroll under it, at both layouts. Two renderers walk
		// the same camera path (c_Walk a frame for c_WalkFrames: level 0's window scrolls every 0.4 m at High and 0.8 m at Low,
		// the coarser levels less often), one past a prop that stands at the path's end all along, the other past one that
		// slides there in two moves with a pause between them: long enough to rest (its triangles enter the voxels again and
		// the voxels around it fade) and short enough that it starts again while they still fade (the fade starts over from
		// what the voxels show). A second after both stopped, the mover's levels are the still prop's, to the byte (the backup
		// put back the right texels whichever way the windows went, and no brick or fade is left), and the points' light is
		// the still prop's within c_RestedLight (both renderers drew the same frames: their histories turned alike).
		constexpr float c_RestedLight = 0.01f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::vector<RoomPoint> points = GetMoverPoints();
		const glm::vec3 red(0.8f, 0.05f, 0.05f);
		constexpr float c_Walk = 0.06f;
		constexpr uint32_t c_WalkFrames = 40;
		constexpr uint32_t c_FirstMove = 8;   // The prop slides in frames 1 to 8
		constexpr uint32_t c_SecondMove = 31; // and in frames 31 to 40
		constexpr float c_Slide = 0.03f;
		const float end = c_MoverStart + c_Slide * static_cast<float>(c_FirstMove + c_WalkFrames - c_SecondMove + 1);
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			CAPTURE(static_cast<int>(level));
			const uint32_t levelCount = level == GlobalIlluminationLevel::High ? 4 : 3;
			std::vector<std::vector<uint8_t>> stillLevels;
			std::vector<glm::vec3> stillLight;
			{
				MoverRender still(true, &red, end, level);
				still.Settle(points);
				for (uint32_t frame = 1; frame <= c_WalkFrames + 60 + c_HistoryFadeFrames; frame++)
				{
					still.CameraX = c_Walk * static_cast<float>(std::min(frame, c_WalkFrames));
					stillLight = still.Frame(points);
					CHECK(still.Renderer->GetStats().GIMoverBricks == 0);
				}
				ReadVoxels(*still.Renderer, levelCount, stillLevels);
			}
			CollectReleases();

			MoverRender moved(true, &red, c_MoverStart, level);
			moved.Settle(points);
			uint32_t steps = 0;
			uint32_t bricks = 0;
			bool restedInPause = false;
			bool fadingAtRestart = false;
			std::vector<glm::vec3> movedLight;
			for (uint32_t frame = 1; frame <= c_WalkFrames + 60 + c_HistoryFadeFrames; frame++)
			{
				moved.CameraX = c_Walk * static_cast<float>(std::min(frame, c_WalkFrames));
				if (frame <= c_FirstMove || (frame >= c_SecondMove && frame <= c_WalkFrames))
					moved.MoveTo(c_MoverStart + c_Slide * static_cast<float>(++steps));
				movedLight = moved.Frame(points);
				const SceneRendererStats& stats = moved.Renderer->GetStats();
				bricks = std::max(bricks, stats.GIMoverBricks);
				if (frame + 1 == c_SecondMove)
					restedInPause = stats.GIMovingProxies == 0 && stats.GIMoverFades > 0;
				if (frame == c_SecondMove)
					fadingAtRestart = stats.GIMovingProxies == 1 && stats.GIMoverFades > 0;
			}
			CHECK(bricks > 0);
			CHECK(restedInPause);
			CHECK(fadingAtRestart);
			CHECK(moved.Renderer->GetStats().GIMovingProxies == 0);
			CHECK(moved.Renderer->GetStats().GIMoverBricks == 0);
			CHECK(moved.Renderer->GetStats().GIMoverFades == 0);
			std::vector<std::vector<uint8_t>> levels;
			ReadVoxels(*moved.Renderer, levelCount, levels);
			REQUIRE(levels.size() == stillLevels.size());
			for (size_t index = 0; index < levels.size(); index++)
			{
				CAPTURE(index);
				CHECK(levels[index] == stillLevels[index]);
			}
			float largest = 0.0f;
			for (size_t point = 0; point < points.size(); point++)
				largest = std::max(largest, std::abs(Luminance(movedLight[point]) / std::max(Luminance(stillLight[point]), 1e-3f) - 1.0f));
			MESSAGE("the mover's points a second after it stopped against the still prop's: at most " << 100.0f * largest << "% apart");
			CHECK(largest <= c_RestedLight);
			moved.Renderer.reset();
			CollectReleases();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A box that stops in a closed room holds most of its shade, and its hand-over stays within bounds")
	{
		// The Cornell box, every bounce, and a blue 0.7 m box that slides 2.5 cm a frame across the floor and stops off the voxel
		// grid (the look-dev's shot of the unit). Here every light is the field's, and what the box's two forms differ by shows
		// more than under an open sky ("A prop that stops keeps its light to within its two forms' difference"):
		// - While it moves steadily the light before its leading face is not smooth: the largest second difference over the
		//   value is c_MoveSecond, 1.5 times the 4.3% measured at the floor 0.2 m right of the box with the field's history
		//   (3.6% with movers' histories of at least 8 frames, measured and not kept: c_GIHistoryMoverFrames; 19.1% without the
		//   history, at the floor 0.2 to 0.45 m before the face, 8.7% beside its corner, 3.4% on the tall box, under 1.6%
		//   elsewhere; under the open sky, beside the box's way, 1.1%: "A moving prop occludes the ground beside it").
		//   Without the history the floor's light there darkened as the face nears a row of cascade 0's probes (116.6 to 99.7
		//   nits per albedo over six frames), rose for the four frames the face takes through the probes' voxel and fell when it
		//   left it (100.4, 101.7, 104.0, 110.5, then 97.1), and stepped on (102.2, 108.7, 106.1, 103.2): pops, above the 2%
		//   of the flicker measure. The cause is the probes' move, not the voxels (GI/ProbeValidity.comp reads the layer as
		//   it reads still surfaces: it pushes a probe the box covers along the face's normal, which only the one layer of
		//   voxels the face passes through carries, and then places it by its search among fixed candidates). With cascade
		//   0's probes kept in place (an experiment of the second fix round, not kept: still scenes need the move) this
		//   measure read 3.08% and no frame fell; with the box's way out written into all its voxels 9.7%. Not fixed in this
		//   unit: Known issues, and Docs/DeveloperGuide.md, "Global illumination": What it cannot do.
		// - The shade, the light a box takes from the points summed over them: a path-traced reference of the room with the
		//   resting box (TraceCornellReference with the prop, 20,000 paths a point) puts it at 86 nits per albedo (of 1028 open;
		//   the field's open room reads 1021). The field's resting box shades between c_RestingLeast and c_RestingMost times
		//   that: measured 118, 1.38 times (before the orphan rays about four times: probes beside the box whose parents it hid
		//   took the merge's dark).
		//   The frame of the last step the box takes at least c_ShadeLeast of the resting box's shade, and at most
		//   c_StoppedMost times the reference's: measured 1.85 times the resting box's, 2.54 times the reference's (none of it
		//   while it was out of the voxels until it rested), and a point is up to 25.4% of its light off the resting box's.
		//   That is the forms' difference: the box's soft edge against the whole voxels its triangles make. Written as whole
		//   voxels (every voxel the box overlaps full: an experiment, 2026-11-18, not kept, because whole voxels pop as the box
		//   crosses them), the wait's last frame was the resting box's within 2.3% of every point's red, where the soft box's
		//   was up to 73% off.
		// - While it waits (c_GIMoverRestSeconds) no frame steps a point by more than c_WaitStep (2.25%: the bounces of its last
		//   steps; 2.5% without the history).
		// - Through the hand-over (c_GIMoverFadeSeconds) a point's light is not between its two ends all the way: it leaves
		//   their range by up to c_Excursion of its light (14.8%: the blue on the tall box behind the box rises 11% before it
		//   falls to 27% under where it began), and one frame steps a point by up to c_HandoverStep (27.6%: the floor 0.3 m
		//   beside the box's back, two thirds into the fade). That step is one event: with the leaving form held until the
		//   arriving one stood (an experiment, not kept: it made the open ground's steps 7.4% for 4.3%) it came three frames
		//   earlier, 27.2% large. It is not cascade 0's relocation alone (GI/ProbeValidity.comp's search takes the lowest of
		//   some occupancies, a choice no blend of voxels divides): with those probes kept in place, the experiment above, a
		//   frame of the hand-over still stepped a point by 30.7%. Not traced further.
		//   Docs/DeveloperGuide.md, "Global illumination": What it cannot do.
		// - Faded, it is a fresh renderer's resting box that drew as many frames (every bounce settles toward it, and what the
		//   field's history saw of the move fades): within c_Rested c_HistoryFadeFrames after the fade, 1.5 times the 1.55%
		//   measured (0.45% before the orphan rays, whose own rays catch the panel in some turns and not in others). What stays is
		//   the turns' weights: the histories that started again where the box moved and was handed over hold fewer frames than
		//   the fresh renderer's, so the last cycle of turns, a part of one, weighs otherwise in them (1.97% while the hand-over
		//   was no region of the history, 1.23% while it was one for c_GIHistoryMoverRestFrames frames from the fade's start, not
		//   to its end, both before the orphan rays).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// With rays: 3.6% before the leading face, and 3.5% while it waits: the turns of the short histories beside it show the panel,
		// which some rays meet and some do not (23% where the box pushes the rays' starts and a probe forgot all it knew with each push).
		constexpr float c_MoveSecond = 0.064f;
		constexpr float c_ShadeLeast = 0.55f;
		constexpr float c_RestingLeast = 0.5f;
		constexpr float c_RestingMost = 2.0f;
		constexpr float c_StoppedMost = 3.5f;
		const float c_WaitStep = PerTracer(0.03f, 0.055f);
		constexpr float c_HandoverStep = 0.32f;
		constexpr float c_Excursion = 0.18f;
		constexpr float c_Rested = 0.023f;
		constexpr uint32_t c_Steps = 30;
		constexpr uint32_t c_LaterFrames = 90 + c_HistoryFadeFrames;
		const std::vector<RoomPoint> points = GetClosedRoomPoints();
		std::vector<glm::vec3> open;
		std::vector<glm::vec3> fresh;
		std::vector<glm::vec3> freshLater;
		{
			ClosedRoomRender empty(false, 0.0f);
			open = empty.Settle(points);
			ClosedRoomRender resting(true, c_ClosedEnd);
			fresh = resting.Settle(points);
			for (uint32_t frame = 0; frame < c_Steps + c_LaterFrames; frame++)
				freshLater = resting.Frame(points);
		}
		CollectReleases();
		const float restingShade = SumLuminance(open) - SumLuminance(fresh);
		REQUIRE(restingShade > 0.05f * SumLuminance(open));
		const CornellProp prop { glm::vec3(c_ClosedEnd - 0.5f * c_ClosedSize, 0.0f, c_ClosedZ - 0.5f * c_ClosedSize),
			glm::vec3(c_ClosedEnd + 0.5f * c_ClosedSize, c_ClosedSize, c_ClosedZ + 0.5f * c_ClosedSize), glm::vec3(0.08f, 0.2f, 0.8f) };
		float referenceOpen = 0.0f;
		float referenceShade = 0.0f;
		for (size_t point = 0; point < points.size(); point++)
		{
			const float lit = TraceCornellReference(points[point].Point, points[point].Normal, 20000, 1 + point);
			referenceOpen += lit;
			referenceShade += lit - TraceCornellReference(points[point].Point, points[point].Normal, 20000, 1 + point, &prop);
		}
		MESSAGE("the reference: " << referenceShade << " of " << referenceOpen << " nits per albedo; the field's resting box " << restingShade << " of "
			<< SumLuminance(open) << " (" << restingShade / referenceShade << " times)");
		CHECK(restingShade >= c_RestingLeast * referenceShade);
		CHECK(restingShade <= c_RestingMost * referenceShade);

		ClosedRoomRender moving(true, c_ClosedEnd - c_ClosedStep * static_cast<float>(c_Steps));
		moving.Settle(points);
		// steps[index]: the frame of step index + 1.
		std::vector<std::vector<glm::vec3>> steps;
		size_t steady = 0;
		for (uint32_t step = 1; step <= c_Steps; step++)
		{
			moving.MoveTo(c_ClosedEnd - c_ClosedStep * static_cast<float>(c_Steps - step));
			steps.push_back(moving.Frame(points));
			CHECK(moving.Renderer->GetStats().GIMovingProxies == 1);
			CHECK(moving.Renderer->GetStats().GIMoversLeftOut == 0);
			if (moving.Renderer->GetStats().GIMoverFades > 0)
				steady = steps.size();
		}
		CHECK(moving.Renderer->GetStats().GIMoverFades == 0);
		REQUIRE(steady + 3 < steps.size());
		// The steady move, once the voxels it left have faded: the second difference over the value, at the points the box
		// never covers on its way (all but the floor left of where it stops).
		float largestMoveSecond = 0.0f;
		std::string moveSecondPoint;
		for (size_t frame = steady + 1; frame + 1 < steps.size(); frame++)
		{
			for (size_t point = 0; point < points.size(); point++)
			{
				if (points[point].Normal == c_Up && points[point].Point.x < c_ClosedEnd)
					continue;
				const float value = Luminance(steps[frame][point]);
				const float second = std::abs(Luminance(steps[frame + 1][point]) - 2.0f * value + Luminance(steps[frame - 1][point])) / std::max(value, 1e-3f);
				if (second > largestMoveSecond)
				{
					largestMoveSecond = second;
					moveSecondPoint = points[point].Name;
				}
			}
		}
		MESSAGE("while it moves steadily (steps " << steady + 1 << " to " << steps.size() << ") the largest second difference over the value is " << 100.0f * largestMoveSecond
			<< "%, at: " << moveSecondPoint);
		CHECK(largestMoveSecond <= c_MoveSecond);
		// frames[index]: index frames after the last step.
		std::vector<std::vector<glm::vec3>> frames { steps.back() };
		const float stoppedShade = SumLuminance(open) - SumLuminance(frames.front());
		size_t waited = 0;
		size_t faded = 0;
		float largestWait = 0.0f;
		float largestHandover = 0.0f;
		// A second and a half of the renderer's clock: the wait, the fade and the bounces after it.
		for (size_t frame = 1; frame <= c_LaterFrames; frame++)
		{
			frames.push_back(moving.Frame(points));
			const SceneRendererStats& stats = moving.Renderer->GetStats();
			const float step = GetLargestStep(frames[frame - 1], frames[frame]);
			if (stats.GIMovingProxies == 1 && stats.GIMoverFades == 0)
			{
				waited = frame;
				largestWait = std::max(largestWait, step);
			}
			else
			{
				largestHandover = std::max(largestHandover, step);
			}
			if (stats.GIMoverFades > 0)
				faded = frame;
		}
		CHECK(moving.Renderer->GetStats().GIMovingProxies == 0);
		CHECK(moving.Renderer->GetStats().GIMoverBricks == 0);
		CHECK(moving.Renderer->GetStats().GIMoverDispatches == 0);
		REQUIRE(waited > 0);
		REQUIRE(faded > waited);
		const float largestOutside = GetLargestExcursion(frames, waited, frames[waited], frames.back());
		float largestRested = 0.0f;
		float largestForm = 0.0f;
		for (size_t point = 0; point < points.size(); point++)
		{
			const float scale = std::max(LargestComponent(fresh[point]), 1e-3f);
			largestRested = std::max(largestRested, LargestComponent(glm::abs(frames.back()[point] - freshLater[point])) / std::max(LargestComponent(freshLater[point]), 1e-3f));
			largestForm = std::max(largestForm, LargestComponent(glm::abs(frames.front()[point] - fresh[point])) / scale);
		}
		MESSAGE("the frame it stops the box takes " << 100.0f * stoppedShade / restingShade << "% of the light a resting box takes from the points (" << restingShade
			<< " of " << SumLuminance(open) << " nits per albedo), and a point is up to " << 100.0f * largestForm << "% of its light off the resting box's");
		MESSAGE("it waited " << waited << " frames, stepping at most " << 100.0f * largestWait << "%, and faded until frame " << faded << ": a frame steps a point by at most "
			<< 100.0f * largestHandover << "%, and a point leaves the range between the box's light and the voxels' by at most " << 100.0f * largestOutside
			<< "%; faded, within " << 100.0f * largestRested << "% of a fresh renderer's resting box");
		MESSAGE("the frame it stops: " << stoppedShade / referenceShade << " times the reference's shade");
		std::string stepCurve;
		for (size_t step = 1; step < steps.size(); step++)
			stepCurve += fmt::format(" {:.2f}", 100.0f * GetLargestStep(steps[step - 1], steps[step]));
		stepCurve += " |";
		for (size_t frame = 1; frame < frames.size(); frame++)
			stepCurve += fmt::format(" {:.2f}", 100.0f * GetLargestStep(frames[frame - 1], frames[frame]));
		MESSAGE("a point's largest step frame by frame (%; the move | after it stopped):" << stepCurve);
		CHECK(stoppedShade >= c_ShadeLeast * restingShade);
		CHECK(stoppedShade <= c_StoppedMost * referenceShade);
		CHECK(largestWait <= c_WaitStep);
		CHECK(largestHandover <= c_HandoverStep);
		CHECK(largestOutside <= c_Excursion);
		CHECK(largestRested <= c_Rested);
		// The waits are the clock's.
		CHECK(static_cast<float>(waited) * c_MoverFrameSeconds <= RenderData::c_GIMoverRestSeconds + c_MoverFrameSeconds);
		CHECK(static_cast<float>(faded - waited) * c_MoverFrameSeconds <= RenderData::c_GIMoverFadeSeconds + c_MoverFrameSeconds);
		moving.Renderer.reset();
		CollectReleases();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.SceneRenderer.GlobalIllumination")
{
	TEST_CASE("An emissive wall lights the floor")
	{
		// A 2 x 2 m wall of luminance 4 standing on a gray floor in the dark: the floor 0.5, 1 and 2 m in front of its foot within 20%
		// of L F, F the rectangle's form factor there.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		MaterialProperties gray;
		gray.BaseColor = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
		gray.Roughness = 1.0f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(gray), glm::vec3(0.0f), "Floor").GetComponent<TransformComponent>().Scale = glm::vec3(20.0f, 1.0f, 20.0f);
		constexpr float c_WallLuminance = 4.0f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(Emitting(c_WallLuminance)), glm::vec3(0.0f, 1.0f, -0.05f), "Wall")
			.GetComponent<TransformComponent>().Scale = glm::vec3(2.0f, 2.0f, 0.1f);
		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 1.6f, 4.5f), glm::vec3(0.0f, 0.4f, 0.0f), 60.0f, c_RoomSize);
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification());
		renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		SceneRenderOptions options = GIViewOptions();
		options.PreExposure = 1.0f;
		for (uint32_t frame = 0; frame < 3; frame++)
			REQUIRE(RenderGIFrame(*renderer, scene, camera, options));
		REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
		REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
		for (float distance : { 0.5f, 1.0f, 2.0f })
		{
			CAPTURE(distance);
			// The form factor of the rectangle at the floor point on its axis (cosines at both ends over r^2, over pi).
			constexpr int c_Steps = 400;
			double sum = 0.0;
			for (int i = 0; i < c_Steps; i++)
			{
				const double x = 2.0 * ((i + 0.5) / c_Steps - 0.5);
				for (int j = 0; j < c_Steps; j++)
				{
					const double y = 2.0 * (j + 0.5) / c_Steps;
					const double r2 = x * x + y * y + static_cast<double>(distance) * distance;
					sum += y * distance / (r2 * r2);
				}
			}
			const double expected = c_WallLuminance * sum * (2.0 / c_Steps) * (2.0 / c_Steps) / glm::pi<double>();
			const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(0.0f, 0.01f, distance), image.Width, image.Height);
			glm::vec3 value(0.0f);
			for (int dy = -1; dy <= 1; dy++)
			{
				for (int dx = -1; dx <= 1; dx++)
					value += glm::vec3(ReadHalfTexel(image, pixel.x + dx, pixel.y + dy)) / 9.0f;
			}
			MESSAGE("the floor " << distance << " m from the wall: " << Luminance(value) << " against L F = " << expected << " ("
				<< Luminance(value) / expected << ")");
			CHECK(std::abs(static_cast<double>(Luminance(value)) / expected - 1.0) <= 0.2);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

namespace
{
	ReadbackImage ReadImage(nvrhi::ITexture* texture)
	{
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(texture, image));
		return image;
	}

	// What a renderer made of global illumination: nothing at all, or a layout's resources.
	void CheckNoGlobalIllumination(SceneRenderer& renderer)
	{
		CHECK_FALSE(renderer.GetStats().GlobalIllumination);
		CHECK(renderer.GetStats().GlobalIlluminationSettled);
		CHECK(renderer.GetGlobalIlluminationMemoryBytes() == 0);
		CHECK(renderer.GetGlobalIlluminationLayout() == nullptr);
		renderer.ResolveGPUStats(true);
		for (const GPUStageTime& stage : renderer.GetGPUStats().StageMs)
			CHECK(stage.Stage != RendererGPUStages::Get().RadianceCascades);
	}

	// What a renderer holds of global illumination at a level (0 at Off): its layout's resources (the quality row's estimate) and
	// the scene's material table (its first 256 entries, all these scenes use).
	uint64_t LayoutBytes(GlobalIlluminationLevel level)
	{
		std::optional<GlobalIlluminationLayout> layout = GlobalIllumination::ComputeLayout(level);
		if (!layout)
			return 0;
		// The renderer keeps the cells by default (GlobalIlluminationSettings::SubVoxelCells).
		layout->Cells = GlobalIlluminationSettings {}.SubVoxelCells;
		return layout->GetMemoryBytes() + 256 * sizeof(RenderData::GIMaterial);
	}

	// The sun room's lit image, only its indirect light (the Indirect view), read at the points after three frames.
	std::vector<glm::vec3> MeasureIndirect(RoomRender& render, const std::vector<RoomPoint>& points, bool joined)
	{
		AssetManager::SetActive(render.Assets.Manager);
		for (uint32_t frame = 0; frame < 3; frame++)
			REQUIRE(RenderGIFrame(*render.Renderer, render.SceneData, RoomCamera(), GIViewOptions(SceneLightingView::Indirect)));
		CHECK(render.Renderer->GetStats().GlobalIllumination == joined);
		CHECK_FALSE(render.Renderer->GetStats().GlobalIlluminationPending);
		return ReadPoints(*render.Renderer, RoomCamera(), points);
	}

	// The sun room's indirect light at points, drawn by a renderer of its own that `configure` sets up: a frame's field depends on
	// the frames before it (the field's history), so configurations compared to the bit each draw the same frames from the first.
	template<typename Configure>
	std::vector<glm::vec3> MeasureIndirectAlone(const Configure& configure, const std::vector<RoomPoint>& points, bool joined)
	{
		std::vector<glm::vec3> values;
		{
			RoomRender render(DefaultRoom(), c_RoomSize, RoomSpecification());
			configure(render);
			values = MeasureIndirect(render, points, joined);
		}
		CollectReleases();
		return values;
	}

	float RedOverGreen(const glm::vec3& color)
	{
		return color.r / std::max(color.g, 1e-6f);
	}

	// Ground 60 x 60 m under the yard's procedural sky, with no sun: on open ground the field's light and today's (the sky's)
	// differ by a few percent, which the field's fade blends over 2 m.
	void BuildOpenGround(Scene& scene, SceneTestAssets& assets)
	{
		AddNeutralPostProcess(scene);
		MaterialProperties properties;
		properties.BaseColor = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f);
		properties.Roughness = 0.9f;
		AddMesh(scene, BuiltinAssets::PlaneMesh, assets.AddMaterial(properties), glm::vec3(0.0f), "Ground").GetComponent<TransformComponent>().Scale =
			glm::vec3(60.0f, 1.0f, 60.0f);
		SkyLightComponent& sky = scene.CreateEntity("Sky").AddComponent<SkyLightComponent>();
		sky.Source = SkyLightSource::Procedural;
		sky.ZenithColor = glm::vec3(0.30f, 0.50f, 1.0f);
		sky.HorizonColor = glm::vec3(0.95f, 1.0f, 1.08f);
		sky.GroundColor = glm::vec3(0.20f, 0.18f, 0.15f);
		sky.SunIntensity = 0.0f;
		sky.Intensity = 1.0f;
	}
}

// Not among the GlobalIllumination suites, which trace for hours on a processor: the one case of the light CI's second driver runs
// (StrataTests/SecondGPU.json).
TEST_SUITE("GPU.SceneRenderer.GISmoke")
{
	TEST_CASE("A glowing closed box lights itself at Low")
	{
		// The box of "A glowing closed box converges to the series of bounces" at the smallest layout for three frames of a small image:
		// every wall reads the light all of them give, which the voxelizer, the cascades and the field each have a part in.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr float c_Luminance = 100.0f;
		constexpr float c_PreExposure = 1.0f / 256.0f;
		constexpr glm::uvec2 c_Size(160, 90);
		const std::vector<RoomPoint> points = {
			{ "north wall", { 0.0f, 1.5f, -2.0f }, -c_North },
			{ "west wall", { -2.0f, 1.2f, -1.0f }, c_East },
			{ "floor", { 0.0f, 0.0f, -1.0f }, c_Up },
			{ "ceiling", { 0.0f, 3.0f, -1.2f }, c_Down },
		};
		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 1.5f, 1.6f), glm::vec3(0.0f, 1.5f, -2.0f), 75.0f, c_Size);
		SceneTestAssets assets;
		Scene scene;
		BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 3.0f, 2.0f), 0.5f, c_Luminance);
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::Low));
		renderer->SetViewportSize(c_Size.x, c_Size.y);
		SceneRenderOptions options = GIViewOptions();
		options.PreExposure = c_PreExposure;
		for (uint32_t frame = 0; frame < 3; frame++)
			REQUIRE(RenderGIFrame(*renderer, scene, camera, options));
		REQUIRE(renderer->GetStats().GlobalIllumination);
		REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
		const std::vector<glm::vec3> values = ReadPoints(*renderer, camera, points);
		for (size_t index = 0; index < points.size(); index++)
		{
			// ReadPoints takes the rooms' pre-exposure out.
			const float value = Luminance(values[index]) * c_RoomPreExposure / c_PreExposure;
			INFO(points[index].Name << ": " << value << " against " << c_Luminance);
			CHECK(std::abs(value / c_Luminance - 1.0f) <= 0.1f);
		}
		renderer.reset();
		CollectReleases();
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationJoin")
{
	TEST_CASE("The white furnace keeps its light with GI")
	{
		// A white rough dielectric sphere of the built-in mesh (radius 0.5) under a uniform sky, no sun, seen head-on through an
		// orthographic camera: its light with GI against today's (the sky's irradiance) at its center (NoV 1) and at 0.8 of its
		// radius (NoV 0.6).
		// The sphere is convex: every point of it sees the whole sky, and anything less is light the field lost.
		// - The probes' ambient cubes read the rim 7% dark (0.932, 0.952 with every bounce: a normal between the axes blends the axes'
		//   hemispheres, and takes what the probes beside the sphere see of it behind the normal's plane). Drawn surfaces read the probes'
		//   spherical harmonics, whose kernel is the cosine's about the normal itself: 0.979 at the center, 0.965 at the rim. (The
		//   read's floor, Include/GIField.slang's ReadProbeIrradiance, changes neither: the cube's face along the camera's axis
		//   reads the center no higher, and the rim's normal lies between the axes, where even light leaves the floor below.)
		// - Every bounce (what a renderer draws by default) does not close the rest (0.979 and 0.970): it is not light the
		//   sphere's voxels could return. A probe within two voxels of the sphere loses the rays that skim it to the voxels'
		//   layer about the surface, which absorbs them at a grazing angle and sends nothing back (measured: a probe 8 cm off
		//   the surface holds 0.81 of the sky along the normal, with one bounce and with every bounce).
		// - So the loss depends on where the sphere lies among the probes: moved by offGrid, which puts a probe 8 cm off its
		//   front, it read 0.902 at its center (0.901 with every bounce) and 0.971 at its rim (0.978) before the field kept a
		//   history.
		// - The field's history (the rays turn every frame: DeveloperGuide, "Global illumination", History) averages what every
		//   turn loses, where fixed rays read one turn's loss: the center reads 0.975 (0.977 with every bounce), the rim 0.963
		//   (0.970), and off the grid 0.892 (0.895) and 0.969 (0.975). Off the grid the probe 8 cm before the sphere loses the
		//   rays that skim it in every turn; the fixed rays lost a little less of them there (0.902). Kept within c_Tolerance
		//   and c_RimTolerance (3% is the goal: Known issues) and c_OffGridTolerance, the off-grid center's loss with the
		//   turns' (0.108) held to a tenth of a percent.
		// - Ultra's near probes (0.25 m apart) read the center 0.973 and the rim 0.971 with every bounce, and off the grid the center
		//   0.936 (closer than cascade 0's 0.895: fewer of their probes lie 8 cm before the sphere) but the rim 0.944: more of
		//   them lie within two voxels of the sphere's side, where they lose the skimming rays. A defect (Docs/DeveloperGuide.md,
		//   "Near probes"), held to c_UltraOffGridRimTolerance.
		constexpr float c_Tolerance = 0.03f;
		constexpr float c_RimTolerance = 0.04f;
		constexpr float c_OffGridTolerance = 0.109f;
		constexpr float c_UltraOffGridRimTolerance = 0.06f;
		const glm::vec3 offGrid(0.13f, 0.07f, 0.21f);
		constexpr uint32_t c_Size = 96;
		constexpr float c_View = 1.2f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		const AssetHandle sky = assets.Add(CreateEnvironmentTexture(glm::vec3(1.0f), glm::vec3(1.0f)), "Furnace");
		MaterialProperties dielectric;
		dielectric.BaseColor = glm::vec4(1.0f);
		dielectric.Roughness = 1.0f;
		const AssetHandle material = assets.AddMaterial(dielectric);
		// The sphere's light at its center (x) and rim (y): without GI, with one bounce and with every bounce, then both again
		// with the sphere (and the camera) moved off the probes' grid; then at Ultra, whose near probes hold the sphere (every
		// bounce, on the grid and off it); then with one bounce on and off the grid without the sub-voxel cells (the march through
		// the trilinear occupancy alone, GlobalIlluminationSettings::SubVoxelCells off), within the same tolerances.
		struct Furnace
		{
			bool Asked = false;
			float BounceGain = 0.0f;
			glm::vec3 Position { 0.0f };
			GlobalIlluminationLevel Level = GlobalIlluminationLevel::High;
			bool Cells = true;
			glm::vec2 Light { 0.0f };
		};
		Furnace furnaces[9] = { { false, 0.0f }, { true, 0.0f }, { true, 1.0f }, { true, 0.0f, offGrid }, { true, 1.0f, offGrid },
			{ true, 1.0f, glm::vec3(0.0f), GlobalIlluminationLevel::Ultra }, { true, 1.0f, offGrid, GlobalIlluminationLevel::Ultra },
			{ true, 0.0f, glm::vec3(0.0f), GlobalIlluminationLevel::High, false }, { true, 0.0f, offGrid, GlobalIlluminationLevel::High, false } };
		for (Furnace& furnace : furnaces)
		{
			Scene scene;
			AddNeutralPostProcess(scene).GlobalIllumination = furnace.Asked;
			scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().EnvironmentMap = sky;
			AddMesh(scene, BuiltinAssets::SphereMesh, material, furnace.Position, "Sphere");
			SceneRendererSpecification specification = RoomSpecification(furnace.Level, furnace.BounceGain);
			specification.TextureStreaming = false;
			specification.GlobalIllumination.SubVoxelCells = furnace.Cells;
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_Size, c_Size);
			const SceneCamera camera = OrthographicLookAt(furnace.Position + glm::vec3(0.0f, 0.0f, 3.0f), furnace.Position, c_View);
			// Until the sky is there and the field holds every bounce it will (by the clock, not a count of frames).
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			const auto waiting = [&]()
			{
				const SceneRendererStats& stats = renderer.GetStats();
				return !stats.EnvironmentLighting || stats.GlobalIlluminationPending || !stats.GlobalIlluminationSettled;
			};
			do
			{
				REQUIRE(RenderGIFrame(renderer, scene, camera, SceneRenderOptions {}));
			} while (waiting() && std::chrono::steady_clock::now() < deadline);
			REQUIRE(renderer.GetStats().EnvironmentLighting);
			CHECK(renderer.GetStats().GlobalIllumination == furnace.Asked);
			CHECK_FALSE(renderer.GetStats().GlobalIlluminationPending);
			CHECK(renderer.GetStats().GlobalIlluminationSettled);
			CHECK(renderer.GetStats().GINearProbesShaded == (furnace.Level == GlobalIlluminationLevel::Ultra));
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			const uint32_t center = c_Size / 2;
			const uint32_t rim = center + static_cast<uint32_t>(std::lround(0.8f * 0.5f / c_View * static_cast<float>(c_Size)));
			furnace.Light = glm::vec2(ReadHalfTexel(image, center, center).g, ReadHalfTexel(image, rim, center).g);
		}
		REQUIRE(furnaces[0].Light.x > 0.0f);
		REQUIRE(furnaces[0].Light.y > 0.0f);
		const glm::vec2 once = furnaces[1].Light / furnaces[0].Light;
		const glm::vec2 bounced = furnaces[2].Light / furnaces[0].Light;
		const glm::vec2 offGridOnce = furnaces[3].Light / furnaces[0].Light;
		const glm::vec2 offGridBounced = furnaces[4].Light / furnaces[0].Light;
		const glm::vec2 ultra = furnaces[5].Light / furnaces[0].Light;
		const glm::vec2 offGridUltra = furnaces[6].Light / furnaces[0].Light;
		const glm::vec2 withoutCells = furnaces[7].Light / furnaces[0].Light;
		const glm::vec2 offGridWithoutCells = furnaces[8].Light / furnaces[0].Light;
		MESSAGE("Furnace with GI: center " << once.x << ", rim " << once.y << " of today's with one bounce; center " << bounced.x << ", rim " << bounced.y
			<< " with every bounce");
		MESSAGE("Furnace with GI, the sphere off the probes' grid: center " << offGridOnce.x << ", rim " << offGridOnce.y << " with one bounce; center "
			<< offGridBounced.x << ", rim " << offGridBounced.y << " with every bounce");
		MESSAGE("Furnace with GI at Ultra, every bounce: center " << ultra.x << ", rim " << ultra.y << "; off the probes' grid: center " << offGridUltra.x
			<< ", rim " << offGridUltra.y);
		MESSAGE("Furnace with GI without the cells, one bounce: center " << withoutCells.x << ", rim " << withoutCells.y << "; off the probes' grid: center "
			<< offGridWithoutCells.x << ", rim " << offGridWithoutCells.y);
		CHECK(std::abs(once.x - 1.0f) <= c_Tolerance);
		CHECK(std::abs(once.y - 1.0f) <= c_RimTolerance);
		CHECK(std::abs(bounced.x - 1.0f) <= c_Tolerance);
		CHECK(std::abs(bounced.y - 1.0f) <= c_RimTolerance);
		CHECK(std::abs(offGridOnce.x - 1.0f) <= c_OffGridTolerance);
		CHECK(std::abs(offGridOnce.y - 1.0f) <= c_RimTolerance);
		CHECK(std::abs(offGridBounced.x - 1.0f) <= c_OffGridTolerance);
		CHECK(std::abs(offGridBounced.y - 1.0f) <= c_RimTolerance);
		CHECK(std::abs(ultra.x - 1.0f) <= c_Tolerance);
		CHECK(std::abs(ultra.y - 1.0f) <= c_RimTolerance);
		CHECK(std::abs(offGridUltra.x - 1.0f) <= c_OffGridTolerance);
		CHECK(std::abs(offGridUltra.y - 1.0f) <= c_UltraOffGridRimTolerance);
		CHECK(std::abs(withoutCells.x - 1.0f) <= c_Tolerance);
		CHECK(std::abs(withoutCells.y - 1.0f) <= c_RimTolerance);
		CHECK(std::abs(offGridWithoutCells.x - 1.0f) <= c_OffGridTolerance);
		CHECK(std::abs(offGridWithoutCells.y - 1.0f) <= c_RimTolerance);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Without GI asked, or at the row Off, nothing is made and the image is the same")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		const SceneCamera camera = YardStrafe(0, 0.0f, static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		const auto render = [&](const SceneRendererSpecification& specification, bool asked, uint64_t expectedBytes)
		{
			SetGlobalIllumination(scene, asked);
			SceneRenderer renderer(specification);
			renderer.SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			for (uint32_t frame = 0; frame < 4; frame++)
				REQUIRE(RenderGIFrame(renderer, scene, camera, SceneRenderOptions {}));
			if (expectedBytes == 0)
				CheckNoGlobalIllumination(renderer);
			else
				CHECK(renderer.GetGlobalIlluminationMemoryBytes() == expectedBytes);
			return ReadImage(renderer.GetOutputTexture());
		};
		// Not asked at High; asked at Off; neither (Medium's row is Off): the same image, and nothing of the GI.
		const ReadbackImage notAsked = render(RoomSpecification(GlobalIlluminationLevel::High), false, 0);
		const ReadbackImage rowOff = render(RoomSpecification(GlobalIlluminationLevel::Off), true, 0);
		const ReadbackImage plain = render(ExactSpecification(), false, 0);
		CHECK(rowOff.Pixels == notAsked.Pixels);
		CHECK(plain.Pixels == notAsked.Pixels);
		// Asked at High: the field lights the yard.
		const ReadbackImage joined = render(RoomSpecification(GlobalIlluminationLevel::High), true, LayoutBytes(GetTracerLevel(GlobalIlluminationLevel::High)));
		CHECK(joined.Pixels != notAsked.Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A pending frame is today's light")
	{
		// The first frame of a rebuild voxelizes one region (VoxelizeTrianglesOnCut 1): the field is not used, and the image is
		// the one without GI to the bit (the join is skipped, not weighted by 0).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		const SceneCamera camera = YardStrafe(0, 0.0f, static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		SceneRendererSpecification specification = RoomSpecification(GlobalIlluminationLevel::High);
		specification.GlobalIllumination.VoxelizeTrianglesOnCut = 1;
		SceneRenderer off(specification);
		off.SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		REQUIRE(RenderGIFrame(off, scene, camera, SceneRenderOptions {}));
		const ReadbackImage offImage = ReadImage(off.GetOutputTexture());

		SetGlobalIllumination(scene, true);
		SceneRenderer pending(specification);
		pending.SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		REQUIRE(RenderGIFrame(pending, scene, camera, SceneRenderOptions {}, false));
		CHECK(pending.GetStats().GlobalIllumination);
		CHECK(pending.GetStats().GlobalIlluminationPending);
		CHECK(!pending.GetStats().GlobalIlluminationShaded);
		CHECK(ReadImage(pending.GetOutputTexture()).Pixels == offImage.Pixels);
		// Ultra's near probes neither run nor are read in a pending frame, and run in the frames after it.
		SceneRendererSpecification ultra = RoomSpecification(GlobalIlluminationLevel::Ultra);
		ultra.GlobalIllumination.VoxelizeTrianglesOnCut = 1;
		SceneRenderer ultraPending(ultra);
		ultraPending.SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		REQUIRE(RenderGIFrame(ultraPending, scene, camera, SceneRenderOptions {}, false));
		CHECK(ultraPending.GetStats().GlobalIlluminationPending);
		CHECK(!ultraPending.GetStats().GINearProbesShaded);
		CHECK(ReadImage(ultraPending.GetOutputTexture()).Pixels == offImage.Pixels);
		for (uint32_t frame = 0; frame < 8 && ultraPending.GetStats().GlobalIlluminationPending; frame++)
			REQUIRE(RenderGIFrame(ultraPending, scene, camera, SceneRenderOptions {}));
		CHECK(!ultraPending.GetStats().GlobalIlluminationPending);
		CHECK(ultraPending.GetStats().GINearProbesShaded);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Only a frame that reads the field draws with the field's forward shaders")
	{
		// The forward shaders come in two forms (Scene/Forward.frag.slang's ST_FORWARD_FIELD): the frames without global
		// illumination draw with the ones that hold nothing of the field's gather, which, compiled in behind a branch they never
		// took, still cost their opaque pass 6-11% of its time at 3840 x 2160 ("Renderer.ShaderModules" checks what the shaders
		// hold; the statistic says which forms a frame drew with). The field's forms draw the join and the two views that sample
		// the field, which they do also where none ran (its weight 0: today's light); the voxels view lies over the lit image
		// and reads no field.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		const SceneCamera camera = YardStrafe(0, 0.0f, static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		const auto shaded = [&](GlobalIlluminationLevel level, bool asked, SceneLightingView view)
		{
			SetGlobalIllumination(scene, asked);
			SceneRenderer renderer(RoomSpecification(level));
			renderer.SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			SceneRenderOptions options;
			options.LightingView = view;
			for (uint32_t frame = 0; frame < 4; frame++)
				REQUIRE(RenderGIFrame(renderer, scene, camera, options));
			return renderer.GetStats().GlobalIlluminationShaded;
		};
		CHECK(!shaded(GlobalIlluminationLevel::High, false, SceneLightingView::None));
		CHECK(!shaded(GlobalIlluminationLevel::Off, true, SceneLightingView::None));
		CHECK(!shaded(GlobalIlluminationLevel::High, false, SceneLightingView::Voxels));
		CHECK(!shaded(GlobalIlluminationLevel::High, false, SceneLightingView::Indirect));
		CHECK(shaded(GlobalIlluminationLevel::High, true, SceneLightingView::None));
		CHECK(shaded(GlobalIlluminationLevel::High, false, SceneLightingView::GlobalIllumination));
		CHECK(shaded(GlobalIlluminationLevel::High, false, SceneLightingView::OpenShare));
		CHECK(shaded(GlobalIlluminationLevel::Off, true, SceneLightingView::GlobalIllumination));
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The owner's experiment in the lit image: a red floor tints the walls")
	{
		// The sun room's walls in the lit image's indirect light, with a red floor against a white one: redder by at least 0.7 of
		// the one-bounce reference's change of R/G with GI asked at High, and not at all without it (the room has no sky: its
		// walls' indirect light is then 0 with either floor, to the bit).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SunRoomOptions white = DefaultRoom();
		SunRoomOptions red = white;
		red.FloorAlbedo = glm::vec3(0.62f, 0.09f, 0.07f);
		std::vector<RoomPoint> walls = GetWallPoints();
		walls.resize(7);
		const std::vector<glm::vec3> whiteReferences = References(white, walls);
		const std::vector<glm::vec3> redReferences = References(red, walls);
		float referenceChange = 0.0f;
		for (size_t index = 0; index < walls.size(); index++)
			referenceChange += RedOverGreen(redReferences[index]) - RedOverGreen(whiteReferences[index]);
		referenceChange /= static_cast<float>(walls.size());
		CHECK(referenceChange > 0.0f);

		for (const bool asked : { true, false })
		{
			CAPTURE(asked);
			RoomRender whiteRender(white, c_RoomSize, RoomSpecification());
			RoomRender redRender(red, c_RoomSize, RoomSpecification());
			SetGlobalIllumination(whiteRender.SceneData, asked);
			SetGlobalIllumination(redRender.SceneData, asked);
			const std::vector<glm::vec3> whiteMeasured = MeasureIndirect(whiteRender, walls, asked);
			const std::vector<glm::vec3> redMeasured = MeasureIndirect(redRender, walls, asked);
			if (!asked)
			{
				for (size_t index = 0; index < walls.size(); index++)
				{
					CAPTURE(walls[index].Name);
					CHECK(redMeasured[index] == whiteMeasured[index]);
				}
				continue;
			}
			float change = 0.0f;
			for (size_t index = 0; index < walls.size(); index++)
			{
				CAPTURE(walls[index].Name);
				CHECK(Luminance(whiteMeasured[index]) > 0.0f);
				change += RedOverGreen(redMeasured[index]) - RedOverGreen(whiteMeasured[index]);
			}
			change /= static_cast<float>(walls.size());
			MESSAGE("The lit image's walls, mean R/G change with the red floor: " << change << " (reference " << referenceChange << "); R/G at the "
				<< walls[0].Name << ": white floor " << RedOverGreen(whiteMeasured[0]) << ", red floor " << RedOverGreen(redMeasured[0]));
			CHECK(change >= 0.7f * referenceChange);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Intensity scales the field")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::vector<RoomPoint> walls = GetWallPoints();
		walls.resize(7);
		const auto measure = [&](float intensity)
		{
			return MeasureIndirectAlone([&](RoomRender& render) { SetGlobalIllumination(render.SceneData, true, intensity); }, walls, true);
		};
		const std::vector<glm::vec3> single = measure(1.0f);
		const std::vector<glm::vec3> twice = measure(2.0f);
		const std::vector<glm::vec3> none = measure(0.0f);
		for (size_t index = 0; index < walls.size(); index++)
		{
			CAPTURE(walls[index].Name);
			REQUIRE(Luminance(single[index]) > 0.0f);
			CHECK(std::abs(Luminance(twice[index]) / (2.0f * Luminance(single[index])) - 1.0f) <= 0.01f);
			CHECK(none[index] == glm::vec3(0.0f));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The field's share takes no multi-bounce")
	{
		// Real bounce replaces the ambient occlusion's multi-bounce fit inside the field: with ambient occlusion on, the sun
		// room's indirect light inside the full field (all the field's there) is the same to the bit with the fit on and off, at
		// open walls and in the corners the occlusion darkens.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		std::vector<RoomPoint> points = GetWallPoints();
		points.push_back({ "south wall by the floor", { -11.0f, 0.12f, 1.0f }, c_North });
		points.push_back({ "east wall by the south wall", { -7.0f, 1.5f, 0.9f }, -c_East });
		const auto measure = [&](bool multiBounce)
		{
			return MeasureIndirectAlone([&](RoomRender& render)
			{
				SetGlobalIllumination(render.SceneData, true);
				GetPostProcess(render.SceneData).AmbientOcclusion = true;
				GetPostProcess(render.SceneData).AmbientOcclusionMultiBounce = multiBounce;
			}, points, true);
		};
		const std::vector<glm::vec3> with = measure(true);
		const std::vector<glm::vec3> without = measure(false);
		for (size_t index = 0; index < points.size(); index++)
		{
			CAPTURE(points[index].Name);
			CHECK(Luminance(with[index]) > 0.0f);
			CHECK(with[index] == without[index]);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The row follows SetQuality")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		RoomRender render(DefaultRoom(), c_RoomSize, RoomSpecification(GlobalIlluminationLevel::Off));
		SetGlobalIllumination(render.SceneData, true);
		AssetManager::SetActive(render.Assets.Manager);
		RendererQualitySettings quality = render.Renderer->GetSpecification().Quality;
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::Off, GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra,
			GlobalIlluminationLevel::Low, GlobalIlluminationLevel::Ultra, GlobalIlluminationLevel::Off })
		{
			CAPTURE(RendererQuality::GlobalIlluminationLevelToString(level));
			quality.GlobalIllumination = GetTracerLevel(level);
			render.Renderer->SetQuality(quality);
			// Released at once when the row changes, before any frame.
			CHECK(render.Renderer->GetGlobalIlluminationMemoryBytes() == 0);
			REQUIRE(RenderGIFrame(*render.Renderer, render.SceneData, RoomCamera(), SceneRenderOptions {}));
			CHECK(render.Renderer->GetStats().GlobalIllumination == (level != GlobalIlluminationLevel::Off));
			CHECK(render.Renderer->GetGlobalIlluminationMemoryBytes() == LayoutBytes(GetTracerLevel(level)));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Paths are equal in the lit image")
	{
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!gpu.GetDevice().GetInfo().SupportsDrawIndirectFirstInstance)
			return;
		const auto render = [](GPUDrivenMode mode)
		{
			RoomRender room(DefaultRoom(), c_RoomSize, [mode]()
			{
				SceneRendererSpecification specification = RoomSpecification();
				specification.GPUDriven = mode;
				return specification;
			}());
			SetGlobalIllumination(room.SceneData, true);
			AssetManager::SetActive(room.Assets.Manager);
			for (uint32_t frame = 0; frame < 3; frame++)
				REQUIRE(RenderGIFrame(*room.Renderer, room.SceneData, RoomCamera(), GIViewOptions(SceneLightingView::None)));
			CHECK(room.Renderer->GetStats().GlobalIllumination);
			CHECK(room.Renderer->GetStats().GPUDriven == (mode == GPUDrivenMode::Auto));
			return ReadImage(room.Renderer->GetHDRTexture());
		};
		CHECK(render(GPUDrivenMode::Auto).Pixels == render(GPUDrivenMode::Off).Pixels);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Inside the field the diffuse is the field's")
	{
		// The sun room's walls and ceiling lie inside the full field, and the room has no sky: their indirect light is the field's
		// alone, the gi view's (the field's light on a white surface) times the plaster's albedo.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SunRoomOptions room = DefaultRoom();
		const std::vector<RoomPoint> points = GetWallPoints();
		std::vector<glm::vec3> field;
		{
			RoomRender render(room, c_RoomSize, RoomSpecification());
			SetGlobalIllumination(render.SceneData, true);
			field = render.Measure(RoomCamera(), points);
		}
		CollectReleases();
		const std::vector<glm::vec3> indirect = MeasureIndirectAlone([](RoomRender& render) { SetGlobalIllumination(render.SceneData, true); }, points, true);
		for (size_t index = 0; index < points.size(); index++)
		{
			CAPTURE(points[index].Name);
			REQUIRE(Luminance(field[index]) > 0.0f);
			for (int channel = 0; channel < 3; channel++)
				CHECK(indirect[index][channel] == doctest::Approx(field[index][channel] * room.FloorAlbedo[channel]).epsilon(0.01));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Transparent surfaces take the field")
	{
		// A blended quad and a glass pane that scatters half its light lie flat under the sun room's ceiling, below a black box, so
		// the camera sees their undersides, which face the sunlit patch of the floor, and their pixels hold their own light alone.
		// In the open room the field lights them; in the sealed one they stay as dark as its walls (erhe's leak at most); without
		// GI they keep today's light, of which the room has next to none (no sky).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::vector<RoomPoint> panes = {
			{ "blended quad", { -10.8f, 2.5f, -0.6f }, c_Down },
			{ "glass pane", { -9.4f, 2.5f, -0.6f }, c_Down },
		};
		const auto measure = [&](bool sealed, bool asked)
		{
			SunRoomOptions options = DefaultRoom();
			options.SealWindow = sealed;
			RoomRender render(options, c_RoomSize, RoomSpecification());
			REQUIRE(render.Assets.Manager->LoadAssetSync(BuiltinAssets::QuadMesh));
			MaterialProperties black;
			black.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
			black.Roughness = 1.0f;
			AddMesh(render.SceneData, BuiltinAssets::CubeMesh, render.Assets.AddMaterial(black), { -10.1f, 2.7f, -0.6f }, "Backdrop")
				.GetComponent<TransformComponent>().Scale = glm::vec3(2.6f, 0.02f, 1.4f);
			MaterialProperties blended;
			blended.BaseColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.75f);
			blended.AlphaMode = MaterialAlphaMode::Blend;
			blended.Roughness = 1.0f;
			MaterialProperties glass;
			glass.BaseColor = glm::vec4(1.0f);
			glass.Roughness = 1.0f;
			glass.Transmission = 0.5f;
			for (size_t index = 0; index < panes.size(); index++)
			{
				const AssetHandle material = render.Assets.AddMaterial(index == 0 ? blended : glass);
				TransformComponent& transform = AddMesh(render.SceneData, BuiltinAssets::QuadMesh, material, panes[index].Point, panes[index].Name)
					.GetComponent<TransformComponent>();
				transform.Rotation = glm::angleAxis(glm::half_pi<float>(), c_East); // The quad faces +z: turned to face down
				transform.Scale = glm::vec3(0.6f, 1.0f, 1.0f);
			}
			SetGlobalIllumination(render.SceneData, asked);
			return MeasureIndirect(render, panes, asked);
		};
		const std::vector<glm::vec3> open = measure(false, true);
		const std::vector<glm::vec3> sealed = measure(true, true);
		const std::vector<glm::vec3> off = measure(false, false);
		for (size_t index = 0; index < panes.size(); index++)
		{
			CAPTURE(panes[index].Name);
			MESSAGE(panes[index].Name << ": open room " << Luminance(open[index]) << ", sealed " << Luminance(sealed[index]) << ", without GI "
				<< Luminance(off[index]));
			CHECK(Luminance(open[index]) > 0.0f);
			CHECK(Luminance(sealed[index]) <= c_SealedBound * Luminance(open[index]));
			CHECK(Luminance(off[index]) <= c_SealedBound * Luminance(open[index]));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The field meets today's light at its edge")
	{
		// Open ground under the sky, seen along +x: from 5 to 12 m out (across the fade, 7.5-9.5 m at High) neighboring pixels of the
		// lit image differ by at most 2%. Cameras every 0.5 m across one 4 m step of the field's snap, on x and on y (correction
		// 1): a fade without probes, or a field that ends before its fade does, shows as a dark band.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildOpenGround(scene, assets);
		SetGlobalIllumination(scene, true);
		SceneRenderer renderer(RoomSpecification());
		renderer.SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		SceneRenderOptions options;
		options.HDROutput = true;
		options.PreExposure = 1.0f;
		for (const int axis : { 0, 1 })
		{
			for (int step = 0; step < 8; step++)
			{
				glm::vec3 position(0.1f, 1.7f, 0.3f);
				position[axis] += 0.5f * static_cast<float>(step);
				CAPTURE(position);
				const SceneCamera camera = MakeCamera(position, glm::vec3(position.x + 10.0f, 0.0f, position.z), 55.0f, c_RoomSize);
				for (uint32_t frame = 0; frame < 2; frame++)
					REQUIRE(RenderGIFrame(renderer, scene, camera, options));
				REQUIRE(renderer.GetStats().GlobalIllumination);
				REQUIRE_FALSE(renderer.GetStats().GlobalIlluminationPending);
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
				REQUIRE(image.Format == nvrhi::Format::RGBA16_FLOAT);
				const glm::uvec2 closest = ProjectToPixel(camera, glm::vec3(position.x + 5.0f, 0.0f, position.z), image.Width, image.Height);
				const glm::uvec2 farthest = ProjectToPixel(camera, glm::vec3(position.x + 12.0f, 0.0f, position.z), image.Width, image.Height);
				REQUIRE(closest.y < image.Height);
				REQUIRE(farthest.y < closest.y);
				float largest = 0.0f;
				float previous = Luminance(glm::vec3(ReadHalfTexel(image, farthest.x, farthest.y)));
				for (uint32_t y = farthest.y + 1; y <= closest.y; y++)
				{
					const float value = Luminance(glm::vec3(ReadHalfTexel(image, farthest.x, y)));
					REQUIRE(value > 0.0f);
					largest = std::max(largest, std::abs(value - previous) / std::max(value, previous));
					previous = value;
				}
				CHECK(largest <= 0.02f);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Beyond the field the light is today's, bit for bit")
	{
		// The yard's ground and props: every pixel whose point lies beyond the field's reach on some axis (its weight 0), and the
		// sky, is the same 8-bit value with GI asked as without (x * 1 and + 0 are exact); inside, the field changes the light.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		const SceneCamera camera = YardStrafe(0, 0.0f, static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		SceneRenderer off(RoomSpecification());
		off.SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		SceneRenderer joined(RoomSpecification());
		joined.SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		for (uint32_t frame = 0; frame < 3; frame++)
			REQUIRE(RenderGIFrame(off, scene, camera, SceneRenderOptions {}));
		SetGlobalIllumination(scene, true);
		for (uint32_t frame = 0; frame < 3; frame++)
			REQUIRE(RenderGIFrame(joined, scene, camera, SceneRenderOptions {}));
		REQUIRE(joined.GetStats().GlobalIllumination);
		REQUIRE_FALSE(joined.GetStats().GlobalIlluminationPending);
		const glm::vec3 reach(joined.GetGlobalIlluminationFieldConstants().FieldFade);
		REQUIRE(reach.x > 0.0f);
		const ReadbackImage offImage = ReadImage(off.GetOutputTexture());
		const ReadbackImage joinedImage = ReadImage(joined.GetOutputTexture());
		REQUIRE(offImage.Pixels.size() == joinedImage.Pixels.size());
		const std::vector<std::optional<glm::vec3>> positions = ReadRelativePositions(joined, camera);
		REQUIRE(positions.size() * 4 == joinedImage.Pixels.size());
		uint32_t beyond = 0;
		uint32_t beyondChanged = 0;
		uint32_t insideChanged = 0;
		for (size_t pixel = 0; pixel < positions.size(); pixel++)
		{
			const bool changed = std::memcmp(offImage.Pixels.data() + pixel * 4, joinedImage.Pixels.data() + pixel * 4, 4) != 0;
			// A 5 cm margin keeps the depth's reconstruction off the reach's boundary.
			const std::optional<glm::vec3>& position = positions[pixel];
			if (!position || glm::any(glm::greaterThan(glm::abs(*position), reach + 0.05f)))
			{
				beyond++;
				beyondChanged += changed ? 1 : 0;
			}
			else
				insideChanged += changed ? 1 : 0;
		}
		MESSAGE("The yard: " << beyond << " of " << positions.size() << " pixels beyond the field, " << beyondChanged << " of them changed; "
			<< insideChanged << " changed inside");
		CHECK(beyond > positions.size() / 10);
		CHECK(beyondChanged == 0);
		CHECK(insideChanged > 0);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

namespace
{
	// A color's share of its sum: how red (x), green (y) and blue (z) it is whatever its brightness.
	glm::vec3 Chromaticity(const glm::vec3& color)
	{
		return color / std::max(color.r + color.g + color.b, 1e-6f);
	}

	// The irradiance over pi a point (normal `normal`) receives straight from the rectangle y = `height`, x and z within
	// `minimum` to `maximum`, of luminance `luminance`, facing it (no occluders): numeric integration over `steps` x `steps` cells.
	double RectangleLight(const glm::dvec3& point, const glm::dvec3& normal, double height, const glm::dvec2& minimum, const glm::dvec2& maximum,
		double luminance, int steps)
	{
		const glm::dvec2 cell = (maximum - minimum) / static_cast<double>(steps);
		const double facing = height > point.y ? -1.0 : 1.0; // The rectangle's normal: along y, toward the point
		double sum = 0.0;
		for (int i = 0; i < steps; i++)
		{
			for (int j = 0; j < steps; j++)
			{
				const glm::dvec3 sample(minimum.x + (i + 0.5) * cell.x, height, minimum.y + (j + 0.5) * cell.y);
				const glm::dvec3 toSample = sample - point;
				const double distance2 = glm::dot(toSample, toSample);
				const double distance = std::sqrt(distance2);
				const double cosine = glm::dot(normal, toSample) / distance;
				const double cosineThere = -facing * toSample.y / distance;
				if (cosine > 0.0 && cosineThere > 0.0)
					sum += cosine * cosineThere / distance2;
			}
		}
		return luminance * sum * cell.x * cell.y / glm::pi<double>();
	}


	// The points the Cornell box's camera reads: the ceiling away from the panel, the floor beside each colored wall, the sphere's
	// sides turned toward each wall (45 degrees toward the camera), the floor's middle and the back wall.
	std::vector<RoomPoint> GetCornellPoints()
	{
		const glm::vec3 sphere(1.15f, 0.9f, -0.3f);
		const glm::vec3 towardRed = glm::normalize(glm::vec3(-1.0f, 0.0f, 1.0f));
		const glm::vec3 towardGreen = glm::normalize(glm::vec3(1.0f, 0.0f, 1.0f));
		return {
			{ "ceiling left", { -1.8f, 5.5f, -1.8f }, c_Down },
			{ "ceiling right", { 1.8f, 5.5f, -1.8f }, c_Down },
			{ "ceiling back", { 0.0f, 5.5f, -2.0f }, c_Down },
			{ "floor by the red wall", { -2.45f, 0.0f, 0.8f }, c_Up },
			{ "floor by the green wall", { 2.45f, 0.0f, 0.8f }, c_Up },
			{ "sphere toward the red wall", sphere + 0.9f * towardRed, towardRed },
			{ "sphere toward the green wall", sphere + 0.9f * towardGreen, towardGreen },
			{ "floor middle", { 0.0f, 0.0f, 0.8f }, c_Up },
			{ "back wall", { 0.0f, 2.75f, -2.75f }, -c_North },
		};
	}

	// The field (the gi view) at the Cornell box's points, with one bounce or every bounce (settled); `outFrames` receives the
	// frames it took to settle.
	std::vector<glm::vec3> MeasureCornellBox(float bounceGain, GlobalIlluminationLevel level, uint32_t& outFrames)
	{
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(level, bounceGain));
		renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		const SceneCamera camera = CornellCamera(static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		outFrames = RenderUntilSettled(*renderer, scene, camera, GIViewOptions(), RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
		REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
		std::vector<glm::vec3> values = ReadPoints(*renderer, camera, GetCornellPoints());
		renderer.reset();
		CollectReleases();
		return values;
	}
}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationBounce")
{
	TEST_CASE("The Cornell box: bounces light the ceiling and carry the walls' colors")
	{
		// The owner's box (6.4), lit by its ceiling panel alone, at High (Low bounces once: its gain 1 gives one bounce's light).
		// One bounce leaves the ceiling dark (only the panel's sides reach it,
		// at a grazing angle) and the floor and sphere white. What every bounce adds to each ceiling point is at least half of what
		// the floor alone sends it (the floor's light straight from the panel's underside, integrated, times its albedo, seen from
		// the point: the box and sphere hide less than a quarter of it and the walls add about as much again, so half bounds a
		// field within Gate W's errors), and the floor and sphere beside each
		// colored wall take its color: redder by the red wall than by the green one, greener by the green one. The floor 0.3 m
		// from a wall sees it over nearly half its hemisphere, but the panel's white light dominates there: the walls' light
		// estimated from the panel and the floor puts its red share 9% above the other side's (0.356 against 0.327), so the case
		// asks 4%; the sphere's sides, lit far less by the panel, 10%. One bounce leaves both sides the panel's white.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::vector<RoomPoint> points = GetCornellPoints();
		const double whiteLuminance = Luminance(c_CornellWhite);
		std::vector<double> bounds(points.size(), 0.0);
		for (size_t index = 0; index < 3; index++)
		{
			constexpr int c_Cells = 22;
			const glm::dvec3 point(points[index].Point);
			double sum = 0.0;
			for (int i = 0; i < c_Cells; i++)
			{
				for (int j = 0; j < c_Cells; j++)
				{
					const glm::dvec3 cell(-2.75 + (i + 0.5) * 5.5 / c_Cells, 0.0, -2.75 + (j + 0.5) * 5.5 / c_Cells);
					const double floorLight = RectangleLight(cell, glm::dvec3(0.0, 1.0, 0.0), 5.2, { -0.65, -0.525 }, { 0.65, 0.525 }, c_CornellPanelLuminance, 12);
					const glm::dvec3 toCell = cell - point;
					const double distance2 = glm::dot(toCell, toCell);
					const double cosine = -toCell.y / std::sqrt(distance2); // At the ceiling point and at the floor cell alike
					sum += whiteLuminance * floorLight * cosine * cosine / distance2;
				}
			}
			bounds[index] = 0.5 * sum * (5.5 / c_Cells) * (5.5 / c_Cells) / glm::pi<double>();
		}
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const std::string levelName = level == GlobalIlluminationLevel::High ? "High" : "Low";
			CAPTURE(levelName);
			uint32_t oneFrames = 0;
			uint32_t everyFrames = 0;
			const std::vector<glm::vec3> one = MeasureCornellBox(0.0f, level, oneFrames);
			const std::vector<glm::vec3> every = MeasureCornellBox(1.0f, level, everyFrames);
			if (!GlobalIllumination::ComputeLayout(GetTracerLevel(level))->Bounces)
			{
				// Marched, Low bounces once whatever the gain (GlobalIlluminationLayout::Bounces): the same light, settled with the voxels.
				for (size_t index = 0; index < points.size(); index++)
				{
					INFO(points[index].Name);
					CHECK(every[index] == one[index]);
				}
				CHECK(everyFrames == oneFrames);
				continue;
			}
			std::string table = fmt::format("the Cornell box at {} (every bounce settled in {} frames), gi view (nits per albedo):", levelName, everyFrames);
			for (size_t index = 0; index < points.size(); index++)
			{
				const glm::vec3 chroma = Chromaticity(every[index]);
				table += fmt::format("\n  {:<30} one bounce {:9.3f}  every bounce {:9.3f} (r {:.3f} g {:.3f} b {:.3f})", points[index].Name,
					Luminance(one[index]), Luminance(every[index]), chroma.r, chroma.g, chroma.b);
				if (bounds[index] > 0.0)
					table += fmt::format("  bound {:.3f}", bounds[index]);
			}
			MESSAGE(table);
			for (size_t index = 0; index < 3; index++)
			{
				INFO(points[index].Name);
				CHECK(Luminance(every[index]) - Luminance(one[index]) >= bounds[index]);
			}
			// Beside each wall the floor and the sphere take its color; with one bounce both sides are the panel's white.
			const glm::vec3 redFloor = Chromaticity(every[3]);
			const glm::vec3 greenFloor = Chromaticity(every[4]);
			const glm::vec3 redSphere = Chromaticity(every[5]);
			const glm::vec3 greenSphere = Chromaticity(every[6]);
			CHECK(redFloor.r > 1.04f * greenFloor.r);
			CHECK(greenFloor.g > 1.04f * redFloor.g);
			CHECK(redSphere.r > 1.1f * greenSphere.r);
			CHECK(greenSphere.g > 1.1f * redSphere.g);
			CHECK(Chromaticity(one[3]).r <= 1.04f * Chromaticity(one[4]).r);
			for (size_t index = 0; index < points.size(); index++)
			{
				INFO(points[index].Name);
				CHECK(Luminance(every[index]) >= 0.999f * Luminance(one[index]));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A glowing closed box converges to the series of bounces")
	{
		// A closed 4 x 3 x 4 m box whose every face emits Le and reflects rho of its light: inside, the radiance is uniform, Le with
		// one bounce and Le (1 + rho + rho^2 + ...) = Le / (1 - rho) with every bounce, rho the albedo as the voxels hold it (8 bits).
		// The field reads Le within c_OneBounce with one bounce (the cascades' own error in a closed room: 8-14% low at High, the
		// average over the frames' turns and lattice places, 6-9% without the lattices' move: they bring the coarser probes
		// near the walls in some frames, where they lose the rays that skim them; Low, whose lattices stay, 0-7%). Each bounce gathers through the
		// same field, so with every bounce a point whose one-bounce field reads f_i Le reads f_i Le / (1 - rho f), f the room's
		// mean ratio (the six points' mean): re-injection adds no error of its own when every point is within c_Series of that
		// series (measured: within 3.1%, the history's spread over the frames) and the series is within 20% of Le / (1 - rho).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr float c_Luminance = 100.0f;
		constexpr float c_Albedo = 0.5f;
		constexpr float c_PreExposure = 1.0f / 256.0f;
		constexpr float c_OneBounce = 0.1f;
		constexpr float c_Series = 0.03f;
		const float storedAlbedo = std::round(c_Albedo * 255.0f) / 255.0f;
		const std::vector<RoomPoint> points = {
			{ "north wall", { 0.0f, 1.5f, -2.0f }, -c_North },
			{ "north wall high", { 0.8f, 2.2f, -2.0f }, -c_North },
			{ "west wall", { -2.0f, 1.2f, -1.0f }, c_East },
			{ "east wall", { 2.0f, 1.8f, -1.0f }, -c_East },
			{ "floor", { 0.0f, 0.0f, -1.0f }, c_Up },
			{ "ceiling", { 0.0f, 3.0f, -1.2f }, c_Down },
		};
		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 1.5f, 1.6f), glm::vec3(0.0f, 1.5f, -2.0f), 75.0f, c_RoomSize);
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			CAPTURE(level == GlobalIlluminationLevel::High ? "High" : "Low");
			// Marched, Low bounces once whatever the gain (GlobalIlluminationLayout::Bounces): its second pass reads the first's values.
			const bool bounces = GlobalIllumination::ComputeLayout(GetTracerLevel(level))->Bounces;
			std::vector<float> oneRatios(points.size(), 1.0f); // One bounce's field over Le at each point (the first pass)
			for (const float bounceGain : { 0.0f, 1.0f })
			{
				CAPTURE(bounceGain);
				SceneTestAssets assets;
				Scene scene;
				BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 3.0f, 2.0f), c_Albedo, c_Luminance);
				Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(level, bounceGain));
				renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
				SceneRenderOptions options = GIViewOptions();
				options.PreExposure = c_PreExposure;
				// Settled, then on until each further bounce adds less than a thousandth of Le (rho^12).
				const uint32_t settled = RenderUntilSettled(*renderer, scene, camera, options, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
				for (uint32_t frame = settled; frame < 14; frame++)
					REQUIRE(RenderGIFrame(*renderer, scene, camera, options));
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
				const bool everyBounce = bounces && bounceGain > 0.0f;
				const float expected = everyBounce ? c_Luminance / (1.0f - storedAlbedo) : c_Luminance;
				std::string table = fmt::format("{}: expected {:.3f}", everyBounce ? "every bounce" : "one bounce", expected);
				float meanRatio = 0.0f;
				for (const float ratio : oneRatios)
					meanRatio += ratio / static_cast<float>(oneRatios.size());
				for (size_t index = 0; index < points.size(); index++)
				{
					const RoomPoint& point = points[index];
					const glm::uvec2 pixel = ProjectToPixel(camera, point.Point + point.Normal * 0.01f, image.Width, image.Height);
					REQUIRE(pixel.x > 2);
					REQUIRE(pixel.y > 2);
					REQUIRE(pixel.x + 3 < image.Width);
					REQUIRE(pixel.y + 3 < image.Height);
					const float value = Luminance(glm::vec3(ReadHalfTexel(image, pixel.x, pixel.y))) / c_PreExposure;
					INFO(point.Name << ": " << value << " against " << expected);
					if (!everyBounce)
					{
						if (bounceGain > 0.0f)
							CHECK(value == doctest::Approx(oneRatios[index] * expected).epsilon(1e-6));
						oneRatios[index] = value / expected;
						table += fmt::format("\n  {:<16} {:9.3f} ({:.3f})", point.Name, value, value / expected);
						CHECK(std::abs(value / expected - 1.0f) <= c_OneBounce);
						continue;
					}
					const float series = oneRatios[index] * c_Luminance / (1.0f - storedAlbedo * meanRatio);
					table += fmt::format("\n  {:<16} {:9.3f} ({:.3f}; the one-bounce series {:.3f}: {:.3f})", point.Name, value, value / expected, series,
						value / series);
					CHECK(std::abs(value / series - 1.0f) <= c_Series);
					CHECK(std::abs(value / expected - 1.0f) <= 0.2f);
				}
				MESSAGE(table);
				renderer.reset();
				CollectReleases();
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A bright closed box keeps its harmonics in range")
	{
		// The box of the case above at 65,000 nits and an albedo of 0.95 (its bounces take 0.9, c_GIMaxBounceAlbedo): with every
		// bounce its radiance is about six times Le, 24,000 as the field holds it (times c_GIRadianceScale), under the voxels'
		// clamp (c_GIMaxRadiance). Band 0 of a probe's harmonics is 3.545 times its rays' mean: stored as the coefficient it
		// left RGBA16F's range (65,504) here. A driver may write that as the format's largest value or as infinity: this
		// machine's wrote 65,504, a band 0 22% under the light of the wall ahead (surfaces then read the probes' cubes, which
		// never held it wrong), and an infinity would be every pixel around the probe. Stored times its basis function it
		// is the mean itself: every texel is finite, the largest band 0 lies above what the coefficient's form could hold
		// (so this room is one that overflowed), under the clamp and at the room's light as the wall ahead shows it, and the
		// wall reads the bounces' series, not the image's limit.
		constexpr float c_Luminance = 65000.0f;
		constexpr float c_Albedo = 0.95f;
		constexpr uint32_t c_Frames = 24;
		// The largest mean a probe could hold while its band 0 was stored as the coefficient: RGBA16F's largest value times Y00.
		constexpr float c_CoefficientLimit = 65504.0f * 0.282095f;
		// The room's radiance is uniform but for the cascades' error (the case above: 4-9% at High); the largest band 0 of
		// all probes lies this near the wall's own light (measured: 1.16 times it).
		constexpr float c_MaxOverWall = 1.25f;
		constexpr float c_MinOverWall = 0.9f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 3.0f, 2.0f), c_Albedo, c_Luminance);
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
		renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 1.5f, 1.6f), glm::vec3(0.0f, 1.5f, -2.0f), 75.0f, c_RoomSize);
		const SceneRenderOptions options = GIViewOptions();
		// Settled, then on until the bounces have brought the room near its series.
		const uint32_t settled = RenderUntilSettled(*renderer, scene, camera, options, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
		for (uint32_t frame = settled; frame < c_Frames; frame++)
			REQUIRE(RenderGIFrame(*renderer, scene, camera, options));
		std::vector<uint8_t> harmonics;
		REQUIRE(renderer->ReadGlobalIlluminationFieldIrradiance(harmonics));
		const glm::uvec3 grid(glm::vec3(renderer->GetGlobalIlluminationFieldConstants().FieldSize));
		const size_t rowTexels = static_cast<size_t>(grid.x) * 3;
		const size_t texels = rowTexels * grid.y * 3 * grid.z;
		REQUIRE(texels > 0);
		REQUIRE(harmonics.size() == texels * 8);
		size_t unbounded = 0; // Halves that are infinite or not a number
		float largestMean = 0.0f;
		for (size_t texel = 0; texel < texels; texel++)
		{
			uint16_t halves[4];
			std::memcpy(halves, harmonics.data() + texel * 8, sizeof(halves));
			for (const uint16_t half : halves)
				unbounded += (half & 0x7C00u) == 0x7C00u ? 1 : 0;
			// Band 0 is the first texel of a probe's three by three.
			if (texel % rowTexels % 3 == 0 && texel / rowTexels % 3 == 0)
			{
				for (uint32_t channel = 0; channel < 3; channel++)
					largestMean = std::max(largestMean, glm::unpackHalf1x16(halves[channel]));
			}
		}
		ReadbackImage image;
		REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
		const glm::uvec2 pixel = ProjectToPixel(camera, glm::vec3(0.0f, 1.5f, -1.99f), image.Width, image.Height);
		REQUIRE(pixel.x < image.Width);
		REQUIRE(pixel.y < image.Height);
		const float wall = Luminance(glm::vec3(ReadHalfTexel(image, pixel.x, pixel.y))) / c_RoomPreExposure;
		const float wallStored = wall * RenderData::c_GIRadianceScale;
		MESSAGE("The largest band 0 " << largestMean << " (as a coefficient " << largestMean / 0.282095f << "), " << unbounded
			<< " values out of range, the wall ahead " << wall / c_Luminance << " times Le (" << wallStored << " as the field holds it)");
		CHECK(unbounded == 0);
		CHECK(largestMean > c_CoefficientLimit);
		CHECK(largestMean <= RenderData::c_GIMaxRadiance);
		CHECK(largestMean <= c_MaxOverWall * wallStored);
		CHECK(largestMean >= c_MinOverWall * wallStored);
		CHECK(wall >= 4.0f * c_Luminance);
		CHECK(wall <= 10.0f * c_Luminance);
		renderer.reset();
		CollectReleases();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Bounces fill the sun room")
	{
		// 6.4: with every bounce each point takes at least its one-bounce light and the ceiling over the patch at least 10% more.
		// What the bounces add is at most the series rho / (1 - rho) times the brightest one-bounce light the points read (each
		// bounce's field is at most rho times the brightest of the one before; the ceiling over the patch is the room's brightest
		// field). The spec's guess, at most 2.5 times the one-bounce reference, does not hold where one bounce is dim: what the
		// bounces add is about even across the room, so the east and south walls rise about threefold, and the floor, which one
		// bounce leaves dark (it sees no sunlit surface), far more.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SunRoomOptions room = DefaultRoom();
		const std::vector<RoomPoint> walls = GetWallPoints();
		const std::vector<RoomPoint> floors = GetFloorPoints();
		const auto measure = [&](float bounceGain, const SceneCamera& camera, glm::uvec2 size, const std::vector<RoomPoint>& points)
		{
			RoomRender render(room, size, RoomSpecification(GlobalIlluminationLevel::High, bounceGain));
			return render.Measure(camera, points, bounceGain > 0.0f ? c_BounceFrames : 3);
		};
		std::vector<RoomPoint> points = walls;
		points.insert(points.end(), floors.begin(), floors.end());
		std::vector<glm::vec3> one = measure(0.0f, RoomCamera(), c_RoomSize, walls);
		std::vector<glm::vec3> every = measure(1.0f, RoomCamera(), c_RoomSize, walls);
		const std::vector<glm::vec3> oneFloors = measure(0.0f, FloorCamera(), c_FloorSize, floors);
		const std::vector<glm::vec3> everyFloors = measure(1.0f, FloorCamera(), c_FloorSize, floors);
		CollectReleases();
		one.insert(one.end(), oneFloors.begin(), oneFloors.end());
		every.insert(every.end(), everyFloors.begin(), everyFloors.end());
		const std::vector<glm::vec3> references = References(room, points);
		std::string table = "the sun room at High, one bounce and every bounce against the one-bounce reference:";
		for (size_t index = 0; index < points.size(); index++)
		{
			const float oneValue = Luminance(one[index]);
			const float everyValue = Luminance(every[index]);
			table += fmt::format("\n  {:<30} one {:9.3f}  every {:9.3f} ({:.3f} of one, {:.3f} of the reference)", points[index].Name, oneValue, everyValue,
				everyValue / std::max(oneValue, 1e-6f), everyValue / std::max(Luminance(references[index]), 1e-6f));
		}
		float brightest = 0.0f;
		for (const glm::vec3& value : one)
			brightest = std::max(brightest, Luminance(value));
		const float albedo = std::min(room.FloorAlbedo.x, RenderData::c_GIMaxBounceAlbedo); // The plaster's, walls and floor alike
		const float addedBound = albedo / (1.0f - albedo) * brightest;
		table += fmt::format("\n  what the bounces add: at most {:.3f}", addedBound);
		MESSAGE(table);
		for (size_t index = 0; index < points.size(); index++)
		{
			INFO(points[index].Name);
			CHECK(Luminance(every[index]) >= 0.999f * Luminance(one[index]));
			CHECK(Luminance(every[index]) - Luminance(one[index]) <= addedBound);
		}
		// The ceiling over the patch: GetWallPoints' "ceiling over the window side" and "ceiling middle".
		for (const size_t index : { size_t { 7 }, size_t { 8 } })
		{
			INFO(points[index].Name);
			CHECK(Luminance(every[index]) >= 1.1f * Luminance(one[index]));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The high sun's bounce on the sun room's walls follows the one-bounce reference")
	{
		// The look-dev's high sun (-55, -25: its patch on the floor, the walls lit by its bounce alone), one bounce, settled, the
		// walls and the ceiling from the room camera against the one-bounce reference (SunRoomReference) at High: the mean |log2|
		// of the field over the reference at the points the reference lights. Measured 0.404 (main 0.409; with every bounce 0.662
		// and 0.659); bounded at c_MaxMeanAbsLog2, about 1.1 times that.
		constexpr float c_MaxMeanAbsLog2 = 0.45f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SunRoomOptions room = DefaultRoom();
		room.SunDirection = SunRoomDirection(-55.0f, -25.0f);
		const std::vector<RoomPoint> walls = GetWallPoints();
		const std::vector<glm::vec3> references = References(room, walls);
		std::vector<glm::vec3> measured;
		{
			RoomRender render(room, c_RoomSize, RoomSpecification(GlobalIlluminationLevel::High));
			measured = render.Measure(RoomCamera(), walls, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()));
		}
		CollectReleases();
		std::string table = "High, the high sun, one bounce, against the reference:";
		double sum = 0.0;
		uint32_t count = 0;
		for (size_t index = 0; index < walls.size(); index++)
		{
			const float value = Luminance(measured[index]);
			const float reference = Luminance(references[index]);
			table += fmt::format("\n  {:<30} field {:9.3f}  reference {:9.3f}  ratio {:6.3f}", walls[index].Name, value, reference, value / std::max(reference, 1e-6f));
			if (reference <= 1.0f)
				continue;
			sum += std::abs(std::log2(std::max(value, 1e-3f) / reference));
			count++;
		}
		REQUIRE(count > 0);
		const float meanAbsLog2 = static_cast<float>(sum / count);
		table += fmt::format("\n  mean |log2| over the {} points the reference lights: {:.3f}", count, meanAbsLog2);
		MESSAGE(table);
		CHECK(meanAbsLog2 <= c_MaxMeanAbsLog2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The field's history takes the blotches away")
	{
		// Flat surfaces of the sun room and the Cornell box in the gi view, settled: each region's light against a quadratic fit
		// over it (QuadraticResidual), the regions' mean, over the 8 frames after c_LaterFrames more (the history turns through
		// its cycle in them). One set of ray directions leaves clouds a probe spacing wide on the walls, which the history's
		// turning rays average away: measured at 960 x 540, High, the sun room's mean residual is 3.72% to 3.74% with the
		// history and 4.56% with every frame's rays unturned (the identity turn: the field before the history), the Cornell
		// box's 7.12% to 7.15% and 7.84% (7.04% to 7.08% with the orphan rays). What stays is not the rays' (the probes' places
		// and the gather's weights, and in the Cornell box the walls' color bleeding, which no quadratic fits). Bounded at
		// c_SunRoom and c_Cornell, about 1.03 times the measurements: the unturned field fails both.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_LaterFrames = 32;
		constexpr float c_SunRoom = 0.0385f;
		constexpr float c_Cornell = 0.073f;
		const float aspect = static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y);
		for (uint32_t sceneIndex = 0; sceneIndex < 2; sceneIndex++)
		{
			const std::string sceneName = sceneIndex == 0 ? "the sun room" : "the Cornell box";
			CAPTURE(sceneName);
			SceneTestAssets assets;
			Scene scene;
			SceneCamera camera;
			std::vector<glm::vec4> regions;
			if (sceneIndex == 0)
			{
				BuildSunRoom(scene, assets, DefaultRoom());
				camera = RoomCamera();
				// The left and right walls, the ceiling and the window wall beside the window.
				regions = { { 0.03f, 0.3f, 0.22f, 0.6f }, { 0.76f, 0.35f, 0.97f, 0.62f }, { 0.3f, 0.03f, 0.7f, 0.17f }, { 0.28f, 0.3f, 0.4f, 0.58f },
					{ 0.59f, 0.3f, 0.68f, 0.48f } };
			}
			else
			{
				BuildCornellBox(scene, assets);
				camera = CornellCamera(aspect);
				// The back wall above the boxes, the red and green walls and the ceiling beside the panel.
				regions = { { 0.37f, 0.19f, 0.63f, 0.34f }, { 0.04f, 0.25f, 0.28f, 0.7f }, { 0.7f, 0.25f, 0.95f, 0.7f }, { 0.37f, 0.1f, 0.43f, 0.16f } };
			}
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
			renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			uint32_t firstSettled = 0;
			std::vector<float> residuals;
			for (uint32_t frame = 1; frame <= RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + c_LaterFrames + 8 && residuals.size() < 8; frame++)
			{
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
				if (renderer->GetStats().GlobalIlluminationSettled && firstSettled == 0)
					firstSettled = frame;
				if (firstSettled == 0 || frame < firstSettled + c_LaterFrames)
					continue;
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
				float sum = 0.0f;
				for (const glm::vec4& region : regions)
					sum += QuadraticResidual(image, region);
				residuals.push_back(sum / static_cast<float>(regions.size()));
			}
			REQUIRE(residuals.size() == 8);
			const float largest = *std::max_element(residuals.begin(), residuals.end());
			const float smallest = *std::min_element(residuals.begin(), residuals.end());
			MESSAGE(sceneName << ": the regions' mean residual " << 100.0f * smallest << "% to " << 100.0f * largest << "% over 8 frames");
			CHECK(largest <= (sceneIndex == 0 ? c_SunRoom : c_Cornell));
			renderer.reset();
			CollectReleases();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A slowly turning sun's bounce follows it without popping")
	{
		// The sun room's sun turns around the vertical at 0.05 and 0.2 degrees a frame (a day's course sped up 10 and 50 times at
		// 60 frames a second, under GlobalIllumination::GetLightChange's jump), 90 frames each after the view settled. The
		// history follows it (it keeps at most c_GIHistoryJumpFrames jumps of the light's change: SettleGlobalIllumination):
		// at the end every block's mean lies within c_Largest, and the blocks' mean within c_Mean, of a fresh renderer settled
		// at the end's sun; a block never moves by more than c_Step from one frame to the next (the field before the history:
		// patches popped by up to 640% of a dark block's light as the sun turned, the blocks' steps of these frames measured
		// below). Measured: 0.05 degrees, the largest block 7.4% and the mean 1.75% against the settled renderer, the largest
		// step 2.67%; 0.2 degrees 13.5%, 2.34% and 4.18%. What lies between the two renderers is mostly the turns' own spread:
		// the sun's patch of this room seen through one turn differs from the cycle's mean by up to the whole of a dark block's
		// light, and a history of a few dozen frames keeps a share of that. Bounded at 1.5 times the measurements.
		// At High, then at Ultra (High's field and the near probes: their rays, one or 2 x 2 sub-rays a texel, decide how far the
		// near light steps while the sun turns; GlobalIlluminationLayout's near cascades).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra })
		{
			const bool ultra = level == GlobalIlluminationLevel::Ultra;
			for (const float degrees : { 0.05f, 0.2f })
			{
				CAPTURE(ultra);
				CAPTURE(degrees);
				const float c_Largest = degrees < 0.1f ? 0.11f : 0.2f;
				const float c_Mean = degrees < 0.1f ? 0.027f : 0.036f;
				// With rays 0.20% and 1.70%: 1.84% and 3.53% of mean, 6.8% and 11.3% of the largest block. Two turns in a row that catch
				// the patch's sharp edge took a probe's history for changed light and started it again, and a block stepped by 6.4%
				// (c_GIHistorySteadyTests).
				const float c_Step = degrees < 0.1f ? PerTracer(0.04f, 0.004f) : PerTracer(0.063f, 0.026f);
				SceneTestAssets assets;
				Scene scene;
				BuildSunRoom(scene, assets, DefaultRoom());
				const SceneCamera camera = RoomCamera();
				const auto setSun = [&](float yaw)
				{
					for (auto [entity, light, transform] : scene.GetRegistry().view<DirectionalLightComponent, TransformComponent>().each())
					{
						transform.Rotation = Math::LookRotation(SunRoomDirection(-40.0f, yaw));
						scene.GetRegistry().patch<TransformComponent>(entity);
					}
				};
				float yaw = 30.0f;
				setSun(yaw);
				Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(level, 1.0f));
				renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
				for (uint32_t frame = 0; frame < RenderData::GetGIMaxSettleFrames(IsGIRaysRun()); frame++)
					REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
				std::vector<float> previous;
				float largestStep = 0.0f;
				std::string stepCurve;
				for (uint32_t frame = 0; frame < 90; frame++)
				{
					yaw += degrees;
					setSun(yaw);
					REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
					ReadbackImage image;
					REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
					std::vector<float> means = BlockMeans(image);
					if (!previous.empty())
					{
						const float step = LargestBlockChange(previous, means);
						largestStep = std::max(largestStep, step);
						stepCurve += fmt::format(" {:.2f}", 100.0f * step);
					}
					previous = std::move(means);
				}
				renderer.reset();
				CollectReleases();
				const std::vector<float> settled = SettledBlockMeans(scene, camera, level);
				const float largest = LargestBlockChange(settled, previous);
				const float mean = MeanBlockChange(settled, previous);
				MESSAGE(std::string(ultra ? "Ultra, " : "High, ") << degrees << " degrees a frame: against a renderer settled at the end's sun, the largest block " << 100.0f * largest
					<< "%, the mean " << 100.0f * mean << "%; the largest block's step " << 100.0f * largestStep << "%");
				MESSAGE(std::string(ultra ? "Ultra, " : "High, ") << degrees << " degrees a frame: the largest block's step frame by frame (%):" << stepCurve);
				CHECK(largest <= c_Largest);
				CHECK(mean <= c_Mean);
				CHECK(largestStep <= c_Step);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A sun dragged frame after frame holds the rays' turn")
	{
		// The sun room's sun turns c_Degrees a frame for c_Frames frames after the view settled: each frame a jump of the light
		// (GlobalIllumination::GetLightChange over 1), so each holds that frame alone. Its rays then hold their turn
		// (SettleGlobalIllumination): the field shows one turn's blotches, which follow the light as fixed rays did, and none
		// crawl over the walls. The turn moves on in the first jump's frame and once the sun stands still. Every block's step
		// from frame to frame stays within c_Step: measured, the largest 33.8% with the turn held (the sun's patch moving) and
		// 78.6% with the rays turning every frame as well (the condition left out). Bounded at 1.5 times the measurement.
		// At High, then at Ultra (the near probes' rays).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr float c_Degrees = 1.0f;
		constexpr uint32_t c_Frames = 24;
		// With rays 21.4% and 16.3%, the blocks' mean step 2.07 and 1.90%: every ray is four while the histories are this short
		// (GetRayBoost; 77.1%, 3.26 and 2.89% without). The blocks' mean step tells a held turn from a free one best: 2.56 and 2.57%
		// marched (7.0 and 8.0% without the hold; with rays, not boosted, 10.2 and 9.7%).
		const float c_Step = PerTracer(0.5f, 0.33f);
		constexpr float c_MeanStep = 0.03f;
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra })
		{
			const bool ultra = level == GlobalIlluminationLevel::Ultra;
			CAPTURE(ultra);
			SceneTestAssets assets;
			Scene scene;
			BuildSunRoom(scene, assets, DefaultRoom());
			const SceneCamera camera = RoomCamera();
			float yaw = 30.0f;
			const auto setSun = [&](float degrees)
			{
				for (auto [entity, light, transform] : scene.GetRegistry().view<DirectionalLightComponent, TransformComponent>().each())
				{
					transform.Rotation = Math::LookRotation(SunRoomDirection(-40.0f, degrees));
					scene.GetRegistry().patch<TransformComponent>(entity);
				}
			};
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(level, 1.0f));
			renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			for (uint32_t frame = 0; frame < RenderData::GetGIMaxSettleFrames(IsGIRaysRun()); frame++)
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
			const uint32_t settledTurn = renderer->GetStats().GITurn;
			std::vector<float> previous;
			float largestStep = 0.0f;
			double stepSum = 0.0;
			std::string stepCurve;
			for (uint32_t frame = 0; frame < c_Frames; frame++)
			{
				CAPTURE(frame);
				yaw += c_Degrees;
				setSun(yaw);
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
				CHECK(renderer->GetStats().GITurn == settledTurn + 1);
				CHECK(renderer->GetStats().GIRayBoost == (IsGIRaysRun() ? RenderData::c_GIRayBoost : 1u));
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
				std::vector<float> means = BlockMeans(image);
				if (!previous.empty())
				{
					const float step = LargestBlockChange(previous, means);
					largestStep = std::max(largestStep, step);
					stepSum += MeanBlockChange(previous, means);
					stepCurve += fmt::format(" {:.1f}", 100.0f * step);
				}
				previous = std::move(means);
			}
			// Standing still, the turns go on.
			REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
			CHECK(renderer->GetStats().GITurn == settledTurn + 2);
			REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
			CHECK(renderer->GetStats().GITurn == settledTurn + 3);
			MESSAGE(std::string(ultra ? "Ultra" : "High") << ": the largest block's step " << 100.0f * largestStep << "%, the blocks' mean step " << 100.0 * stepSum / (c_Frames - 1)
				<< "%; frame by frame (%):" << stepCurve);
			CHECK(largestStep <= c_Step);
			CHECK(stepSum / (c_Frames - 1) <= c_MeanStep);
			renderer.reset();
			CollectReleases();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The field's history goes on and starts again where it should")
	{
		// SceneRendererStats::GIHistoryFrames counts the frames the history holds. It goes on through ResetHistory (TAA's: the
		// light it holds is the world's) and a camera's walk across the field's snaps (a scroll keeps the probes both grids
		// share), and starts again (1) after a cut beyond the field's window and in the first frame of another render scene.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildSunRoom(scene, assets, DefaultRoom());
		Scene other;
		BuildSunRoom(other, assets, DefaultRoom());
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
		renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		const auto frame = [&](Scene& drawn, const SceneCamera& camera)
		{
			REQUIRE(RenderGIFrame(*renderer, drawn, camera, GIViewOptions()));
			REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
			return renderer->GetStats().GIHistoryFrames;
		};
		uint32_t frames = 0;
		for (uint32_t i = 0; i < 8; i++)
			frames = frame(scene, RoomCamera());
		REQUIRE(frames >= 2);
		renderer->ResetHistory();
		CHECK(frame(scene, RoomCamera()) == frames + 1);
		frames++;
		// 2 m in steps of 0.1 m: four of cascade 0's 0.5 m snaps.
		for (uint32_t step = 1; step <= 20; step++)
		{
			CAPTURE(step);
			CHECK(frame(scene, RoomCamera(glm::vec3(0.1f * static_cast<float>(step), 0.0f, 0.0f))) == frames + 1);
			frames++;
		}
		CHECK(frame(scene, RoomCamera(glm::vec3(500.0f, 0.0f, 0.0f))) == 1);
		for (uint32_t i = 0; i < 4; i++)
			frames = frame(scene, RoomCamera());
		REQUIRE(frames >= 2);
		CHECK(frame(other, RoomCamera()) == 1);
		renderer.reset();
		CollectReleases();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Movers' history regions keep the boxes where movers are")
	{
		// The field's history regions (RenderData::GIHistoryRegion) hold where movers are, where they were and the hand-overs to
		// the static layer, in that order, up to c_GIMaxHistoryRegions (three times c_GIMaxMoverBoxes: all of each). 64 cubes
		// move and come to rest until they leave the movers' layer, handed over; the frame after, 64 others start to move, and
		// the frame after that the list holds all three kinds, 64 of each: none left out. (With room for two kinds and the
		// hand-overs before the movers, the 64 moving cubes' boxes were the ones left out: their probes kept a long history
		// where the light moved.)
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_Group = RenderData::c_GIMaxMoverBoxes;
		constexpr float c_Size = 0.2f;
		SceneTestAssets assets;
		Scene scene;
		AddNeutralPostProcess(scene);
		MaterialProperties ground;
		ground.BaseColor = glm::vec4(0.6f, 0.6f, 0.6f, 1.0f);
		ground.Roughness = 0.9f;
		AddMesh(scene, BuiltinAssets::CubeMesh, assets.AddMaterial(ground), glm::vec3(0.0f, -0.5f, 0.0f), "Ground").GetComponent<TransformComponent>().Scale =
			glm::vec3(40.0f, 1.0f, 40.0f);
		scene.CreateEntity("Sky").AddComponent<SkyLightComponent>().AmbientColor = c_MoverSky;
		MaterialProperties white;
		white.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
		const AssetHandle cubeMaterial = assets.AddMaterial(white);
		// Two groups of 64 cubes on a grid of 0.5 m: group 0 at z within -4..-0.5 m, group 1 at z within 0.5..4 m.
		std::vector<Entity> cubes;
		for (uint32_t group = 0; group < 2; group++)
		{
			for (uint32_t i = 0; i < c_Group; i++)
			{
				const glm::vec3 position(-1.75f + 0.5f * static_cast<float>(i % 8), 0.5f * c_Size,
					(group == 0 ? -4.0f : 0.5f) + 0.5f * static_cast<float>(i / 8));
				Entity cube = AddMesh(scene, BuiltinAssets::CubeMesh, cubeMaterial, position, fmt::format("Cube {} {}", group, i));
				cube.GetComponent<TransformComponent>().Scale = glm::vec3(c_Size);
				cubes.push_back(cube);
			}
		}
		const auto nudge = [&](uint32_t group, float x)
		{
			for (uint32_t i = 0; i < c_Group; i++)
			{
				Entity cube = cubes[group * c_Group + i];
				cube.GetComponent<TransformComponent>().Translation.x += x;
				cube.MarkModified<TransformComponent>();
			}
		};
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High));
		renderer->SetViewportSize(c_FloorSize.x, c_FloorSize.y);
		SceneRenderOptions options = GIViewOptions();
		options.AdaptationSeconds = c_MoverFrameSeconds;
		const SceneCamera camera = MakeCamera(glm::vec3(0.0f, 6.0f, -0.2f), glm::vec3(0.0f, 0.0f, -0.199f), 100.0f, c_FloorSize);
		const auto frame = [&]()
		{
			REQUIRE(RenderGIFrame(*renderer, scene, camera, options));
			REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
			return renderer->GetStats();
		};
		for (uint32_t i = 0; i < RenderData::GetGIMaxSettleFrames(IsGIRaysRun()); i++)
			frame();
		for (uint32_t i = 0; i < 4; i++)
		{
			nudge(0, 0.02f);
			const SceneRendererStats stats = frame();
			REQUIRE(stats.GIMovingProxies == c_Group);
			REQUIRE(stats.GIMoversLeftOut == 0);
		}
		uint32_t restFrames = 0;
		while (frame().GIMovingProxies != 0)
			REQUIRE(++restFrames < 120);
		nudge(1, 0.02f);
		SceneRendererStats stats = frame();
		REQUIRE(stats.GIMovingProxies == c_Group);
		REQUIRE(stats.GIMoversLeftOut == 0);
		nudge(1, 0.02f);
		stats = frame();
		REQUIRE(stats.GIMovingProxies == c_Group);
		MESSAGE("regions " << stats.GIHistoryRegions << ", left out " << stats.GIHistoryRegionsLeftOut);
		CHECK(stats.GIHistoryRegions == 3 * c_Group);
		CHECK(stats.GIHistoryRegionsLeftOut == 0);
		renderer.reset();
		CollectReleases();
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("An emissive panel switched off and on")
	{
		// The Cornell box's panel (its only light) turns black, then glows again, each c_Frames frames after the view settled.
		// Switched off, the box goes dark with the bounces' tail (each bounce a frame: the light it holds then is below c_Dark
		// of what it held lit); switched on, the history's change test shortens every probe's history within two frames, and
		// c_Frames frames later every block lies within c_Largest, and the blocks' mean within c_Mean, of a fresh renderer
		// settled with the panel on. Measured: 0.0085% of the light stays dark; on, the largest block 6.4% and the mean 0.59%
		// (2.9% and 0.52% before the orphan rays: the fresh renderer's history and this one's weigh the turns of the cycle
		// differently, and the orphan rays of the probes beside the panel catch it in some turns only: "Bounces settle after a
		// cut"). Bounded at 1.5 times the measurements.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// Rays' history takes its longer cycle to settle.
		const uint32_t c_Frames = 12 + RenderData::GetGIHistorySettleFrames(IsGIRaysRun());
		constexpr float c_Dark = 0.00013f;
		constexpr float c_Largest = 0.097f;
		constexpr float c_Mean = 0.0089f;
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		Entity panel = scene.FindEntityByName("Cornell Panel");
		REQUIRE(panel);
		const AssetHandle glowing = panel.GetComponent<MeshRendererComponent>().Material;
		MaterialProperties black;
		black.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		const AssetHandle dark = assets.AddMaterial(black);
		const SceneCamera camera = CornellCamera(static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		const auto setPanel = [&](AssetHandle material)
		{
			panel.GetComponent<MeshRendererComponent>().Material = material;
			panel.MarkModified<MeshRendererComponent>();
		};
		const auto total = [](const std::vector<float>& means)
		{
			double sum = 0.0;
			for (float mean : means)
				sum += mean;
			return static_cast<float>(sum);
		};
		std::vector<float> lit;
		std::vector<float> off;
		std::vector<float> on;
		{
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
			renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			const auto render = [&](uint32_t frames)
			{
				for (uint32_t frame = 0; frame < frames; frame++)
					REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
				return BlockMeans(image);
			};
			lit = render(RenderData::GetGIMaxSettleFrames(IsGIRaysRun()));
			setPanel(dark);
			off = render(c_Frames);
			setPanel(glowing);
			on = render(c_Frames);
		}
		CollectReleases();
		const std::vector<float> settled = SettledBlockMeans(scene, camera);
		const float darkShare = total(off) / std::max(total(lit), 1e-9f);
		const float largest = LargestBlockChange(settled, on);
		const float mean = MeanBlockChange(settled, on);
		MESSAGE("off: " << 100.0f * darkShare << "% of the lit light; on: the largest block " << 100.0f * largest << "%, the mean " << 100.0f * mean << "%");
		CHECK(darkShare <= c_Dark);
		CHECK(largest <= c_Largest);
		CHECK(mean <= c_Mean);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Bounces settle after a cut")
	{
		// 6.4 with the field's history: a still camera's gi view from its first frame (a cut). The GI says it settled
		// GISettleFrames + GetGIHistorySettleFrames frames after the cut (GlobalIllumination::GetSettleFrames of the scene's
		// brightest albedo: the bounces' series, then the history taking in the settled light) and stays settled. The image has
		// come to rest by then: the first frame K from which every 32 px block's mean changes by less than c_Change for four
		// frames comes at least c_GISettleMarginFrames before it, and no frame after it changes a block by more than c_Change
		// (the turns repeat every GetGIHistoryTurns frames, and the running means average them over and over). Over the
		// c_LaterFrames after it, what the image settled at stays within c_Largest (each block's mean) and c_Mean (the blocks'
		// mean) of what it shows then. The sun room, the yard, the Cornell box and a closed box glowing at the albedo clamp (0.95,
		// kept as 0.9: the slowest series, c_GIMaxSettleFrames), at High. c_Change is c_GISettleChange but in the Cornell box,
		// whose probes beside the panel catch it with one ray in some turns and not in others: a frame of those turns moves its
		// blocks by up to 0.27% (the sun room 0.11%, the yard 0.07%, the glowing box 0.08%), and 64 frames move them by up to
		// 2.33% and 0.25% in the mean (1.26% and 0.24% before the orphan rays, which catch the panel in some turns only; the
		// sun room 0.45% and 0.09%, the yard 0.11% and 0.013%, the glowing box 0.09% and 0.016%); the bounds are 1.5 times those.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_LaterFrames = 64;
		// The rays' hits take their bounce from one probe of the eight about them (Include/GIRays.slang), so what the glowing box, whose
		// light is all bounces, settles at still moves a little: 0.05% a frame, 0.05% and 0.017% over 64 (0.26% each with 32 turns).
		const float c_Changes[4] = { RenderData::c_GISettleChange, RenderData::c_GISettleChange, 0.004f, RenderData::c_GISettleChange };
		const float c_Largests[4] = { 0.007f, 0.0017f, 0.035f, 0.0014f };
		const float c_Means[4] = { 0.0014f, 0.0002f, 0.0036f, 0.00025f };
		const float aspect = static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y);
		for (uint32_t sceneIndex = 0; sceneIndex < 4; sceneIndex++)
		{
			const std::string sceneName = sceneIndex == 0 ? "the sun room" : sceneIndex == 1 ? "the yard" : sceneIndex == 2 ? "the Cornell box"
				: "a glowing closed box at the clamp";
			CAPTURE(sceneName);
			SceneTestAssets assets;
			Scene scene;
			SceneCamera camera;
			if (sceneIndex == 0)
			{
				BuildSunRoom(scene, assets, DefaultRoom());
				camera = RoomCamera();
			}
			else if (sceneIndex == 1)
			{
				BuildYard(scene, assets);
				camera = YardStrafe(0, 0.0f, aspect);
			}
			else if (sceneIndex == 2)
			{
				BuildCornellBox(scene, assets);
				camera = CornellCamera(aspect);
			}
			else
			{
				BuildGlowingBox(scene, assets, glm::vec3(-2.0f, 0.0f, -2.0f), glm::vec3(2.0f, 3.0f, 2.0f), 0.95f, 100.0f);
				camera = MakeCamera(glm::vec3(0.0f, 1.5f, 1.6f), glm::vec3(0.0f, 1.5f, -2.0f), 75.0f, c_RoomSize);
			}
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
			renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			uint32_t firstSettled = 0;
			uint32_t settleFrames = 0;
			std::vector<std::vector<float>> means;
			for (uint32_t frame = 1; frame <= RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 8 + c_LaterFrames; frame++)
			{
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
				REQUIRE(renderer->GetStats().GlobalIllumination);
				REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
				settleFrames = renderer->GetStats().GISettleFrames;
				if (renderer->GetStats().GlobalIlluminationSettled && firstSettled == 0)
					firstSettled = frame;
				if (firstSettled != 0)
				{
					CHECK(renderer->GetStats().GlobalIlluminationSettled);
					CHECK(renderer->GetStats().GIRayBoost == 1);
				}
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
				means.push_back(BlockMeans(image));
				if (firstSettled != 0 && frame == firstSettled + c_LaterFrames)
					break;
			}
			REQUIRE(firstSettled != 0);
			REQUIRE(means.size() == firstSettled + c_LaterFrames);
			// changes[k] is the change from frame k + 1 to frame k + 2 (frames counted from 1).
			const float c_Change = c_Changes[sceneIndex];
			const float c_Largest = c_Largests[sceneIndex];
			const float c_Mean = c_Means[sceneIndex];
			std::vector<float> changes;
			for (size_t index = 1; index < means.size(); index++)
				changes.push_back(LargestBlockChange(means[index - 1], means[index]));
			uint32_t settledImage = 0;
			for (uint32_t frame = 1; frame + 4 <= firstSettled + c_LaterFrames && settledImage == 0; frame++)
			{
				bool still = true;
				for (uint32_t step = 0; step < 4; step++)
					still = still && changes[frame - 1 + step] < c_Change;
				if (still)
					settledImage = frame;
			}
			float largestAfter = 0.0f;
			for (size_t index = firstSettled - 1; index < changes.size(); index++)
				largestAfter = std::max(largestAfter, changes[index]);
			const float largest = LargestBlockChange(means.back(), means[firstSettled - 1]);
			const float mean = MeanBlockChange(means.back(), means[firstSettled - 1]);
			std::string list;
			for (size_t index = 0; index < changes.size(); index++)
				list += fmt::format("{}{:.3f}%", index == 0 ? "" : " ", 100.0f * changes[index]);
			MESSAGE(sceneName << ": the image settles (K) at frame " << settledImage << ", the GI says settled at frame " << firstSettled
				<< " (GISettleFrames " << settleFrames << "); the largest block change frame to frame after it " << 100.0f * largestAfter
				<< "%; against " << c_LaterFrames << " frames later the largest block " << 100.0f * largest << "%, the mean " << 100.0f * mean
				<< "%; the largest block change frame to frame: " << list);
			CHECK(firstSettled == settleFrames + RenderData::GetGIHistorySettleFrames(IsGIRaysRun()) + 1);
			CHECK(settledImage > 0);
			CHECK(settledImage + RenderData::c_GISettleMarginFrames <= firstSettled);
			CHECK(largestAfter < c_Change);
			CHECK(largest <= c_Largest);
			CHECK(mean <= c_Mean);
			if (sceneIndex == 0)
				CHECK(settleFrames + 4 <= c_BounceFrames);
			if (sceneIndex == 3)
				CHECK(settleFrames == RenderData::c_GIMaxBounceSettleFrames);
			renderer.reset();
			CollectReleases();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A move takes each voxel's bounce from its own place")
	{
		// Re-injection reads the field the frame before left relative to that frame's camera (Bounce.yzw, this camera minus that
		// one, and PreviousField's voxel origins): the sun room settled under the floor camera 1 m west of its middle, which then
		// moves 2 m east in one frame (less than a window: no cut, the bounces go on). In the frame after the move the floor,
		// lit almost only by the walls' and the ceiling's re-injected light, reads as a renderer settled at the new camera does
		// (as many frames: the field's histories turned alike), within 1% at each of nine points (measured without the history:
		// within 0.02%; with Bounce.yzw 0, which takes each voxel's bounce from 2 m west, 11% to four times as bright).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr float c_Tolerance = 0.01f;
		const glm::vec3 before(-1.0f, 0.0f, 0.0f);
		const glm::vec3 after(1.0f, 0.0f, 0.0f);
		std::vector<RoomPoint> points;
		for (float x : { -11.6f, -10.0f, -8.4f })
		{
			for (float z : { -4.4f, -2.0f, 0.4f })
				points.push_back({ fmt::format("floor at {}, {}", x, z), { x, 0.1f, z }, c_Up });
		}
		std::vector<glm::vec3> moved;
		{
			RoomRender render(DefaultRoom(), c_FloorSize, RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
			render.Measure(FloorCamera(before), points, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()));
			REQUIRE(render.Renderer->GetStats().GlobalIlluminationSettled);
			moved = render.Measure(FloorCamera(after), points, 1);
		}
		CollectReleases();
		std::vector<glm::vec3> settled;
		{
			RoomRender render(DefaultRoom(), c_FloorSize, RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
			settled = render.Measure(FloorCamera(after), points, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 1);
		}
		CollectReleases();
		std::string table = "the floor in the frame after a 2 m move against settled there (gi view, nits per albedo):";
		for (size_t index = 0; index < points.size(); index++)
		{
			const float ratio = Luminance(moved[index]) / std::max(Luminance(settled[index]), 1e-6f);
			table += fmt::format("\n  {:<22} {:9.3f} against {:9.3f} ({:.4f})", points[index].Name, Luminance(moved[index]), Luminance(settled[index]), ratio);
			INFO(points[index].Name);
			CHECK(Luminance(settled[index]) > 1.0f);
			CHECK(std::abs(ratio - 1.0f) <= c_Tolerance);
		}
		MESSAGE(table);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The same frames with bounces give the same image")
	{
		// 6.4 with the field's history: re-injection feeds the field back through the voxels, yet two renderers that draw a still
		// camera's 31 frames agree to the bit in the last one's gi view (no rounding cycle, nothing from the clock), in the sun room
		// and the Cornell box at High (Low bounces once: "The same frames give the same image").
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		REQUIRE(GlobalIllumination::ComputeLayout(GlobalIlluminationLevel::High)->Bounces);
		for (uint32_t sceneIndex = 0; sceneIndex < 2; sceneIndex++)
		{
			CAPTURE(sceneIndex);
			SceneTestAssets assets;
			Scene scene;
			SceneCamera camera;
			if (sceneIndex == 0)
			{
				BuildSunRoom(scene, assets, DefaultRoom());
				camera = RoomCamera();
			}
			else
			{
				BuildCornellBox(scene, assets);
				camera = CornellCamera(static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
			}
			ReadbackImage frames[2];
			for (ReadbackImage& image : frames)
			{
				Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High, 1.0f));
				renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
				for (uint32_t frame = 1; frame <= 31; frame++)
					REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
				REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
				renderer.reset();
				CollectReleases();
			}
			REQUIRE(frames[0].Pixels.size() == frames[1].Pixels.size());
			REQUIRE_FALSE(frames[0].Pixels.empty());
			size_t differing = 0;
			for (size_t index = 0; index < frames[0].Pixels.size(); index++)
				differing += frames[0].Pixels[index] != frames[1].Pixels[index] ? 1 : 0;
			CHECK(differing == 0);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("An emissive panel lights a dark room by bounces")
	{
		// 6.4: the sealed room without a sun, lit only by a 1 x 0.6 m panel of 2,000 nits on its west wall: the far (east) wall is
		// brighter with every bounce than with one, and the room sees no sky (its open share 0).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SunRoomOptions dark;
		dark.SunIlluminance = 0.0f;
		dark.SealWindow = true;
		const std::vector<RoomPoint> points = {
			{ "east wall low", { -7.0f, 1.0f, -0.5f }, -c_East },
			{ "east wall high", { -7.0f, 2.0f, -1.5f }, -c_East },
		};
		float values[2] = {};
		for (uint32_t pass = 0; pass < 2; pass++)
		{
			const float bounceGain = pass == 0 ? 0.0f : 1.0f;
			RoomRender render(dark, c_RoomSize, RoomSpecification(GlobalIlluminationLevel::High, bounceGain));
			AddMesh(render.SceneData, BuiltinAssets::CubeMesh, render.Assets.AddMaterial(Emitting(2000.0f)), glm::vec3(-12.95f, 1.5f, -2.0f), "Panel")
				.GetComponent<TransformComponent>().Scale = glm::vec3(0.1f, 0.6f, 1.0f);
			values[pass] = MeanLuminance(render.Measure(RoomCamera(), points, bounceGain > 0.0f ? c_BounceFrames : 3));
			if (pass == 1)
			{
				REQUIRE(RenderGIFrame(*render.Renderer, render.SceneData, RoomCamera(), GIViewOptions(SceneLightingView::OpenShare)));
				const std::vector<glm::vec3> open = ReadPoints(*render.Renderer, RoomCamera(), points);
				for (size_t index = 0; index < points.size(); index++)
				{
					INFO(points[index].Name);
					CHECK(Luminance(open[index]) == 0.0f);
				}
			}
		}
		CollectReleases();
		MESSAGE("the east wall's light from the panel: one bounce " << values[0] << ", every bounce " << values[1] << " (" << values[1] / values[0] << ")");
		CHECK(values[0] > 0.0f);
		CHECK(values[1] > 1.05f * values[0]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("Bounces add no flicker in motion")
	{
		// 6.4: the strafes again with every bounce. Moving the camera scrolls the voxel levels and moves the field, and each frame's
		// bounce takes last frame's field from the same world place (Bounce.yzw), so a strafe's gi view flickers about as much with
		// every bounce as with one: the yard's fence strafe (0.02 m a frame) and a strafe across the sun room (0.06 m a frame: probe
		// cells and voxel scrolls crossed). Each renderer first settles at the strafe's first camera, so the series' approach is not
		// measured as change. Each statistic with every bounce is at most half again one bounce's, or 0.01% above it where one
		// bounce barely flickers (measured: the yard 0.0064% mean against 0.0055%, the sun room 0.031% against 0.048%).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_StrafeFrames = 12;
		const float aspect = static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y);
		for (uint32_t sceneIndex = 0; sceneIndex < 2; sceneIndex++)
		{
			const std::string sceneName = sceneIndex == 0 ? "the yard's fence strafe" : "the sun room strafe";
			CAPTURE(sceneName);
			const auto path = [&](uint32_t frame)
			{
				return sceneIndex == 0 ? YardStrafe(frame, 1.0f, aspect) : RoomCamera(glm::vec3(0.06f * static_cast<float>(frame), 0.0f, 0.0f));
			};
			FlickerResult results[2];
			for (uint32_t pass = 0; pass < 2; pass++)
			{
				SceneTestAssets assets;
				Scene scene;
				if (sceneIndex == 0)
					BuildYard(scene, assets);
				else
					BuildSunRoom(scene, assets, DefaultRoom());
				Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(GlobalIlluminationLevel::High, pass == 0 ? 0.0f : 1.0f));
				renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
				RenderUntilSettled(*renderer, scene, path(0), GIViewOptions(), RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
				REQUIRE(renderer->GetStats().GlobalIlluminationSettled);
				FlickerSequence sequence(3);
				for (uint32_t frame = 0; frame < c_StrafeFrames; frame++)
				{
					const SceneCamera camera = path(frame);
					REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
					REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
					sequence.Add(ReadFlickerFrame(*renderer, camera));
				}
				results[pass] = sequence.GetResult();
				renderer.reset();
				CollectReleases();
			}
			for (uint32_t pass = 0; pass < 2; pass++)
			{
				const FlickerResult& result = results[pass];
				MESSAGE(sceneName << ", " << std::string(pass == 0 ? "one bounce" : "every bounce") << ": mean " << result.Mean * 100.0 << "%, p99 " << result.P99 * 100.0
					<< "%, blocks " << result.Blocks * 100.0 << "%, blocks p99 " << result.BlocksP99 * 100.0 << "%, measured "
					<< result.MeasuredShare * 100.0 << "% over " << result.Frames << " triples");
				CHECK(std::isfinite(result.Mean));
				CHECK(std::isfinite(result.Blocks));
				CHECK(result.MeasuredShare > 0.3);
				CHECK(result.Frames == c_StrafeFrames - 3);
			}
			const auto bound = [](double one) { return std::max(1.5 * one, one + 0.0001); };
			CHECK(results[1].Mean <= bound(results[0].Mean));
			CHECK(results[1].P99 <= bound(results[0].P99));
			CHECK(results[1].Blocks <= bound(results[0].Blocks));
			CHECK(results[1].BlocksP99 <= bound(results[0].BlocksP99));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

namespace
{
	// The Cornell box's gi view with every bounce, settled, each pixel's world position (none where nothing is drawn) and the field's
	// probe planes: cascade 0's probes lie at Origin + (i + 0.5) Spacing.
	struct CornellView
	{
		ReadbackImage Image;
		std::vector<std::optional<glm::vec3>> Positions;
		SceneCamera Camera;
		glm::vec3 Origin { 0.0f };
		float Spacing = 0.0f;

		float GetLuminance(uint32_t x, uint32_t y) const
		{
			return Luminance(glm::vec3(ReadHalfTexel(Image, x, y))) / c_RoomPreExposure;
		}

		// The gi view's luminance at a world point: the pixel it projects to, when that pixel shows the point (its position within
		// 1.5 cm of it).
		std::optional<float> Read(const glm::vec3& point) const
		{
			const glm::vec4 clip = Camera.Projection * Camera.View * glm::vec4(point, 1.0f);
			if (clip.w <= 0.0f || std::abs(clip.x) >= clip.w || std::abs(clip.y) >= clip.w)
				return std::nullopt;
			const glm::uvec2 pixel = ProjectToPixel(Camera, point, Image.Width, Image.Height);
			if (pixel.x >= Image.Width || pixel.y >= Image.Height)
				return std::nullopt;
			const std::optional<glm::vec3>& position = Positions[static_cast<size_t>(pixel.y) * Image.Width + pixel.x];
			if (!position || glm::distance(*position, point) > 0.015f)
				return std::nullopt;
			return GetLuminance(pixel.x, pixel.y);
		}
	};

	// gapLight false is the gather without the thin gaps' light (GlobalIlluminationSettings::GapLight), neverBlack false the join
	// without the never-black floor (NeverBlack); camera null: CornellCamera.
	CornellView RenderCornellView(GlobalIlluminationLevel level, bool gapLight = true, const SceneCamera* camera = nullptr, bool neverBlack = true)
	{
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		SceneRendererSpecification specification = RoomSpecification(level, 1.0f);
		specification.GlobalIllumination.GapLight = gapLight;
		specification.GlobalIllumination.NeverBlack = neverBlack;
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(specification);
		renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		CornellView view;
		view.Camera = camera ? *camera : CornellCamera(static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		RenderUntilSettled(*renderer, scene, view.Camera, GIViewOptions(), RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
		REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
		REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), view.Image));
		REQUIRE(view.Image.Format == nvrhi::Format::RGBA16_FLOAT);
		view.Positions = ReadRelativePositions(*renderer, view.Camera);
		for (std::optional<glm::vec3>& position : view.Positions)
		{
			if (position)
				*position += view.Camera.Position;
		}
		view.Origin = view.Camera.Position + glm::vec3(renderer->GetGlobalIlluminationFieldConstants().FieldOrigin);
		view.Spacing = FirstSpacing(level);
		renderer.reset();
		CollectReleases();
		return view;
	}

	// One of the Cornell box's inside faces: the plane where coordinate `Axis` is `Value`, within `Minimum` to `Maximum` along
	// the other two axes (in x, y, z order).
	struct CornellFace
	{
		const char* Name = "";
		int Axis = 0;
		float Value = 0.0f;
		glm::vec2 Minimum { 0.0f };
		glm::vec2 Maximum { 0.0f };
	};

	// How far outside the Cornell box's sphere and tall box a floor point (x, z) lies (negative under them): the sphere's footprint is
	// its radius around its foot, the box's its 1.6 m square turned 18 degrees, measured along its own axes.
	float GetCornellClearance(const glm::vec2& point)
	{
		const glm::vec2 sphere(1.15f, -0.3f);
		const glm::vec2 d = point - glm::vec2(-1.05f, -1.0f);
		const float angle = glm::radians(18.0f);
		const glm::vec2 local(std::cos(angle) * d.x - std::sin(angle) * d.y, std::sin(angle) * d.x + std::cos(angle) * d.y);
		return std::min(glm::distance(point, sphere) - 0.9f, std::max(std::abs(local.x), std::abs(local.y)) - 0.8f);
	}

	// The median of some values (0 for none).
	float Median(std::vector<float> values)
	{
		if (values.empty())
			return 0.0f;
		std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2), values.end());
		return values[values.size() / 2];
	}

	// The interior texel a texel of a probe's depth tile repeats (Include/GlobalIllumination.slang's GetDepthTileSource): itself
	// inside, and on the one-texel border the interior texel across the octahedron's edge.
	glm::ivec2 GetDepthTileSource(const glm::ivec2& texel)
	{
		constexpr int c_Last = static_cast<int>(RenderData::c_GIFieldDepthTexels) - 1;
		const bool column = texel.x == 0 || texel.x == c_Last;
		const bool row = texel.y == 0 || texel.y == c_Last;
		if (column && row)
			return glm::ivec2(texel.x == 0 ? c_Last - 1 : 1, texel.y == 0 ? c_Last - 1 : 1);
		if (column)
			return glm::ivec2(texel.x == 0 ? 1 : c_Last - 1, c_Last - texel.y);
		if (row)
			return glm::ivec2(c_Last - texel.x, texel.y == 0 ? 1 : c_Last - 1);
		return texel;
	}

	// A cascade-0 probe's depth moments toward a direction, bilinear between the four texels of its tile around the direction's
	// octahedral point (the texels Include/GIField.slang's LiesBeforeProbeHits reads), as their mixture: the mean distance to the
	// first hit and its variance.
	glm::vec2 ReadProbeDepth(const SceneRenderer& renderer, const std::vector<uint8_t>& depth, const glm::ivec3& probe, const glm::vec3& direction)
	{
		const glm::ivec3 grid(renderer.GetGlobalIlluminationLayout()->Cascades.front().Grid);
		constexpr int c_Texels = static_cast<int>(RenderData::c_GIFieldDepthTexels);
		const glm::vec3 n = direction / (std::abs(direction.x) + std::abs(direction.y) + std::abs(direction.z));
		const glm::vec2 encoded = n.z >= 0.0f ? glm::vec2(n.x, n.y)
			: glm::vec2((1.0f - std::abs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f), (1.0f - std::abs(n.x)) * (n.y >= 0.0f ? 1.0f : -1.0f));
		const glm::vec2 coordinate = (encoded * 0.5f + 0.5f) * static_cast<float>(c_Texels - 2) + 0.5f;
		const glm::ivec2 first = glm::clamp(glm::ivec2(glm::floor(coordinate)), glm::ivec2(0), glm::ivec2(c_Texels - 2));
		const glm::vec2 fraction = glm::clamp(coordinate - glm::vec2(first), 0.0f, 1.0f);
		glm::vec2 texels[4];
		for (int corner = 0; corner < 4; corner++)
		{
			const size_t x = static_cast<size_t>(probe.x * c_Texels + first.x + (corner & 1));
			const size_t y = static_cast<size_t>(probe.y * c_Texels + first.y + (corner >> 1));
			const size_t index = x + static_cast<size_t>(grid.x * c_Texels) * (y + static_cast<size_t>(grid.y * c_Texels) * static_cast<size_t>(probe.z));
			REQUIRE((index + 1) * 4 <= depth.size());
			uint16_t value[2];
			std::memcpy(value, depth.data() + index * 4, sizeof(value));
			texels[corner] = glm::vec2(glm::unpackHalf1x16(value[0]), glm::unpackHalf1x16(value[1]));
		}
		const float weights[4] = { (1.0f - fraction.x) * (1.0f - fraction.y), fraction.x * (1.0f - fraction.y), (1.0f - fraction.x) * fraction.y,
			fraction.x * fraction.y };
		float mean = 0.0f;
		for (int corner = 0; corner < 4; corner++)
			mean += weights[corner] * texels[corner].x;
		float variance = 0.0f;
		for (int corner = 0; corner < 4; corner++)
			variance += weights[corner] * (texels[corner].y + (texels[corner].x - mean) * (texels[corner].x - mean));
		return glm::vec2(mean, variance);
	}

	// The gi view of a scene with every bounce, settled, and the world position each of its pixels shows: what the thin gaps'
	// tests read. gapLight false is the gather without the gaps' light (GlobalIlluminationSettings::GapLight), neverBlack false the
	// join without the never-black floor (NeverBlack).
	struct GapView
	{
		ReadbackImage Image;
		std::vector<std::optional<glm::vec3>> Positions;

		float GetLuminance(uint32_t x, uint32_t y) const
		{
			return Luminance(glm::vec3(ReadHalfTexel(Image, x, y))) / c_RoomPreExposure;
		}
	};

	GapView RenderGapView(Scene& scene, const SceneCamera& camera, GlobalIlluminationLevel level, bool gapLight = true, bool neverBlack = true)
	{
		SceneRendererSpecification specification = RoomSpecification(level, 1.0f);
		specification.GlobalIllumination.GapLight = gapLight;
		specification.GlobalIllumination.NeverBlack = neverBlack;
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(specification);
		renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		RenderUntilSettled(*renderer, scene, camera, GIViewOptions(), RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 4);
		REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
		GapView view;
		REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), view.Image));
		REQUIRE(view.Image.Format == nvrhi::Format::RGBA16_FLOAT);
		view.Positions = ReadRelativePositions(*renderer, camera);
		for (std::optional<glm::vec3>& position : view.Positions)
		{
			if (position)
				*position += camera.Position;
		}
		renderer.reset();
		CollectReleases();
		return view;
	}

	// The camera of the thin gaps' tests: it looks at the ground under the near edge of the yard's covered car from `distance`
	// in front of it.
	SceneCamera YardCarCamera(float distance)
	{
		return MakeCamera(glm::vec3(-3.0f, 0.5f, -4.0f - distance), glm::vec3(-3.0f, 0.05f, -4.0f), 30.0f, c_RoomSize);
	}

	// The Cornell grid (Docs/DeveloperGuide.md, "Global illumination": Measures and references): the inside faces on a 0.25 m grid,
	// the back wall, the red and green walls, the floor 0.3 m clear of the tall box and the sphere, and the ceiling clear of the
	// panel (the wave 10 study's measure, research/gi-wave10.md section 4).
	enum class CornellGridFace : uint8_t
	{
		Back = 0,
		Floor,
		Ceiling,
		Red,
		Green
	};
	constexpr const char* c_CornellGridFaceNames[] = { "back wall", "floor", "ceiling", "red wall", "green wall" };

	struct CornellGridPoint
	{
		glm::vec3 Point { 0.0f };
		glm::vec3 Normal { 0.0f };
		CornellGridFace Face = CornellGridFace::Back;
	};

	std::vector<CornellGridPoint> GetCornellGrid()
	{
		constexpr float c_Step = 0.25f;
		std::vector<CornellGridPoint> points;
		for (int i = 0; i <= 20; i++)
		{
			const float a = -2.5f + c_Step * static_cast<float>(i);
			for (int j = 0; j <= 20; j++)
			{
				const float b = 0.25f + c_Step * static_cast<float>(j);
				points.push_back({ { a, b, -2.75f }, { 0.0f, 0.0f, 1.0f }, CornellGridFace::Back });
				points.push_back({ { -2.75f, b, a }, { 1.0f, 0.0f, 0.0f }, CornellGridFace::Red });
				points.push_back({ { 2.75f, b, a }, { -1.0f, 0.0f, 0.0f }, CornellGridFace::Green });
			}
			for (int j = 0; j <= 20; j++)
			{
				const float c = -2.5f + c_Step * static_cast<float>(j);
				if (GetCornellClearance(glm::vec2(a, c)) > 0.3f)
					points.push_back({ { a, 0.0f, c }, { 0.0f, 1.0f, 0.0f }, CornellGridFace::Floor });
				if (std::abs(a) > 0.95f || std::abs(c) > 0.85f)
					points.push_back({ { a, 5.5f, c }, { 0.0f, -1.0f, 0.0f }, CornellGridFace::Ceiling });
			}
		}
		return points;
	}
}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationStitching")
{
	TEST_CASE("The Cornell box's GI has no steps at probe-cell borders")
	{
		// The owner's Cornell box (every bounce, settled): where a face crosses a probe plane, the gather's eight probes change, and
		// a gather that switches probes on and off (a visibility march's verdict, a renormalized weight that reaches 0) changes its
		// light there in a step: the bands on the walls and the blocks on the floor. Across every probe plane crossing the floor,
		// the ceiling and the three walls (lines 5 cm apart, 15 cm inside the face's edges), the change between the points c_Near
		// on either side of the plane exceeds what the light's slope just beside it (the changes from c_Near to 3 c_Near on each
		// side) predicts by at most c_MaxStep of the light there (or of a twentieth of the faces' median where darker). A smooth
		// gradient passes however steep; a step of a probe's weight does not. The floor within 0.3 m of the sphere and the box is
		// the contact case's (below). At High (the owner's look) at most c_MaxStep (8.9% measured, on the red wall). Low's 1 m
		// probes at most c_LowMaxStep: next to the box and the sphere whole cells of them lie in the coarse voxels' solids, and the
		// floor and walls there still step (34% on the floor and 77% on the red wall measured; DeveloperGuide, "Global
		// illumination").
		constexpr float c_Near = 0.02f;
		constexpr float c_MaxStep = 0.1f;
		constexpr float c_LowMaxStep = 0.85f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const std::vector<CornellFace> faces = {
			{ "floor", 1, 0.0f, { -2.75f, -2.75f }, { 2.75f, 2.75f } },
			{ "ceiling", 1, 5.5f, { -2.75f, -2.75f }, { 2.75f, 2.75f } },
			{ "back wall", 2, -2.75f, { -2.75f, 0.0f }, { 2.75f, 5.5f } },
			{ "red wall", 0, -2.75f, { 0.0f, -2.75f }, { 5.5f, 2.75f } },
			{ "green wall", 0, 2.75f, { 0.0f, -2.75f }, { 5.5f, 2.75f } },
		};
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const std::string levelName = level == GlobalIlluminationLevel::High ? "High" : "Low";
			CAPTURE(levelName);
			const CornellView view = RenderCornellView(level);
			for (const CornellFace& face : faces)
			{
				INFO(face.Name);
				// The face's two tangent axes, in x, y, z order (CornellFace's Minimum and Maximum).
				const int axes[2] = { face.Axis == 0 ? 1 : 0, face.Axis == 2 ? 1 : 2 };
				const auto pointOn = [&](float a, float b)
				{
					glm::vec3 point(0.0f);
					point[face.Axis] = face.Value;
					point[axes[0]] = a;
					point[axes[1]] = b;
					return point;
				};
				std::vector<float> values;
				for (float a = face.Minimum.x + 0.15f; a <= face.Maximum.x - 0.15f; a += 0.1f)
				{
					for (float b = face.Minimum.y + 0.15f; b <= face.Maximum.y - 0.15f; b += 0.1f)
					{
						if (const std::optional<float> value = view.Read(pointOn(a, b)))
							values.push_back(*value);
					}
				}
				const float floorLevel = 0.05f * Median(values);
				float largest = 0.0f;
				glm::vec3 where(0.0f);
				uint32_t crossings = 0;
				for (int across = 0; across < 2; across++)
				{
					const int axis = axes[across];
					const float low = across == 0 ? face.Minimum.x + 0.15f : face.Minimum.y + 0.15f;
					const float high = across == 0 ? face.Maximum.x - 0.15f : face.Maximum.y - 0.15f;
					const float otherLow = across == 0 ? face.Minimum.y + 0.15f : face.Minimum.x + 0.15f;
					const float otherHigh = across == 0 ? face.Maximum.y - 0.15f : face.Maximum.x - 0.15f;
					const float first = std::ceil((low - view.Origin[axis]) / view.Spacing - 0.5f);
					for (float k = first; view.Origin[axis] + (k + 0.5f) * view.Spacing <= high; k += 1.0f)
					{
						const float plane = view.Origin[axis] + (k + 0.5f) * view.Spacing;
						for (float other = otherLow; other <= otherHigh; other += 0.05f)
						{
							const auto at = [&](float offset)
							{
								return across == 0 ? view.Read(pointOn(plane + offset, other)) : view.Read(pointOn(other, plane + offset));
							};
							const glm::vec3 center = across == 0 ? pointOn(plane, other) : pointOn(other, plane);
							if (face.Axis == 1 && face.Value == 0.0f && GetCornellClearance(glm::vec2(center.x, center.z)) < 0.3f)
								continue;
							const std::optional<float> farBefore = at(-3.0f * c_Near);
							const std::optional<float> before = at(-c_Near);
							const std::optional<float> after = at(c_Near);
							const std::optional<float> farAfter = at(3.0f * c_Near);
							if (!farBefore || !before || !after || !farAfter)
								continue;
							crossings++;
							const float slope = 0.5f * (std::abs(*before - *farBefore) + std::abs(*farAfter - *after));
							const float step = (std::abs(*after - *before) - slope) / std::max(0.5f * (*before + *after), floorLevel);
							if (step > largest)
							{
								largest = step;
								where = across == 0 ? pointOn(plane, other) : pointOn(other, plane);
							}
						}
					}
				}
				MESSAGE(levelName << ", " << std::string(face.Name) << ": " << crossings << " crossings of probe planes, the largest step "
					<< largest * 100.0f << "% at (" << where.x << ", " << where.y << ", " << where.z << ")");
				CHECK(crossings > 100);
				CHECK(largest <= (level == GlobalIlluminationLevel::High ? c_MaxStep : c_LowMaxStep));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Cornell box's floor darkens smoothly toward the sphere's and the box's feet")
	{
		// Around the sphere's and the tall box's feet (every bounce, settled), outside what they cover, the floor's GI may fall
		// toward them, but no floor point is darker than c_MinRatio of the brightest of its neighbours a voxel (0.1 m) away along x
		// and z: a gather whose probes each pass or fail a march through the voxels left a staircase of black cells there. The floor
		// the sphere overhangs counts where the camera sees it, down to c_ContactGap from its contact point (a gap of 0.23 m under
		// it, two voxels: closer in, no visibility point fits between the floor's and the sphere's voxels). Points the camera does
		// not see and neighbours under the objects are left out, and so are points whose brightest neighbour is darker than a
		// fiftieth of the floor's median. At High around the sphere's footprint and under its overhang (0.083 while the floor, 2.75 m
		// below the camera, lay beyond voxel level 0's weights: level 1's 0.2 m voxels closed the gap and the probe relocated there
		// read a fortieth of its open neighbour's light; the finest level's window now lies c_GIFinestLevelDrop below the camera).
		// The tall box's foot (the gap between its back-left corner and the red wall) still falls faster than c_MinRatio a voxel:
		// there the darkest point keeps at least c_MinBoxFootRatio of its brightest neighbour (0.10 before probe relocation and the
		// gather's guard visibility). That gap is in the box's full shadow from the panel, but the probes in front of it read the
		// panel through the cascades' merge (parents beside the box see past it), 17 times their neighbours in the shadow, which
		// the trilinear weights blend in linearly: c_MinRatio there is a goal not met yet (DeveloperGuide, "Global
		// illumination"). Low is exempt: its 1 m probes have whole cells in the coarse voxels' solids beside the box and the
		// sphere, where the floor is black next to lit floor (0 of the brightest neighbour measured in all three areas; the
		// stitching tests bound Low by its steps and its corners). Under the overhang, where the gap is two voxels, the field's
		// history averages the frames' turns, some of which catch the panel past the sphere from the probes beside it (light the
		// fixed rays never saw there): the darkest point keeps c_MinOverhangRatio of its brightest neighbour. By the view factor
		// of the room past the sphere, a floor point there should keep about 0.83 of its neighbour a voxel farther out (the
		// view factor's estimate, without bounces under the sphere): the field's 0.492 is a defect still to fix, and the bound
		// stays where it was (never lowered to make room).
		// Measured at High, converged: the sphere's foot 0.734, the overhang 0.492, the tall box's foot 0.356; the feet's bounds
		// are about 0.9 of theirs.
		constexpr float c_MinRatio = 0.66f;
		constexpr float c_MinOverhangRatio = 0.49f;
		constexpr float c_MinBoxFootRatio = 0.32f;
		constexpr float c_ContactGap = 0.6f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const glm::vec2 sphere(1.15f, -0.3f);
		constexpr float c_SphereRadius = 0.9f;
		const glm::vec2 box(-1.05f, -1.0f);
		constexpr float c_BoxHalf = 0.8f;
		const float boxAngle = glm::radians(18.0f);
		// The distance outside the tall box's footprint along its own axes (negative inside): (x, z) turned back by its 18 degrees.
		const auto outsideBox = [&](const glm::vec2& point)
		{
			const glm::vec2 d = point - box;
			const glm::vec2 local(std::cos(boxAngle) * d.x - std::sin(boxAngle) * d.y, std::sin(boxAngle) * d.x + std::cos(boxAngle) * d.y);
			return std::max(std::abs(local.x), std::abs(local.y)) - c_BoxHalf;
		};
		const auto covered = [&](const glm::vec2& point) { return glm::distance(point, sphere) < c_ContactGap || outsideBox(point) < 0.0f; };
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const std::string levelName = level == GlobalIlluminationLevel::High ? "High" : "Low";
			CAPTURE(levelName);
			const CornellView view = RenderCornellView(level);
			std::vector<float> floorValues;
			for (int i = 0; i <= 52; i++)
			{
				for (int j = 0; j <= 52; j++)
				{
					if (const std::optional<float> value = view.Read(glm::vec3(-2.6f + 0.1f * static_cast<float>(i), 0.0f, -2.6f + 0.1f * static_cast<float>(j))))
						floorValues.push_back(*value);
				}
			}
			const float floorMedian = Median(floorValues);
			REQUIRE(floorMedian > 0.0f);
			// 0: the floor around the sphere's footprint, 1: the rim it overhangs, 2: around the tall box's footprint.
			for (uint32_t area = 0; area < 3; area++)
			{
				const std::string name = area == 0 ? "the sphere's foot" : area == 1 ? "the floor the sphere overhangs" : "the tall box's foot";
				INFO(name);
				float lowest = std::numeric_limits<float>::max();
				glm::vec2 lowestAt(0.0f);
				uint32_t measured = 0;
				for (int i = 0; i <= 208; i++)
				{
					for (int j = 0; j <= 208; j++)
					{
						const glm::vec2 point(-2.6f + 0.025f * static_cast<float>(i), -2.6f + 0.025f * static_cast<float>(j));
						const float fromSphere = glm::distance(point, sphere);
						const bool inArea = area == 0 ? fromSphere >= c_SphereRadius && fromSphere <= c_SphereRadius + 0.6f
							: area == 1 ? fromSphere < c_SphereRadius : fromSphere >= c_SphereRadius && outsideBox(point) <= 0.8f;
						if (!inArea || covered(point))
							continue;
						const std::optional<float> value = view.Read(glm::vec3(point.x, 0.0f, point.y));
						if (!value)
							continue;
						float brightest = 0.0f;
						for (const glm::vec2 offset : { glm::vec2(0.1f, 0.0f), glm::vec2(-0.1f, 0.0f), glm::vec2(0.0f, 0.1f), glm::vec2(0.0f, -0.1f) })
						{
							const glm::vec2 neighbour = point + offset;
							if (covered(neighbour) || std::abs(neighbour.x) > 2.7f || std::abs(neighbour.y) > 2.7f)
								continue;
							if (const std::optional<float> other = view.Read(glm::vec3(neighbour.x, 0.0f, neighbour.y)))
								brightest = std::max(brightest, *other);
						}
						if (brightest < 0.02f * floorMedian)
							continue;
						measured++;
						const float ratio = *value / brightest;
						if (ratio < lowest)
						{
							lowest = ratio;
							lowestAt = point;
						}
					}
				}
				MESSAGE(levelName << ", " << name << ": " << measured << " floor points, the darkest against its neighbours " << lowest
					<< " of the brightest, at (" << lowestAt.x << ", 0, " << lowestAt.y << "); the floor's median " << floorMedian);
				CHECK(measured > (area == 1 ? 50u : 200u));
				if (level == GlobalIlluminationLevel::High)
					CHECK(lowest >= (area == 2 ? c_MinBoxFootRatio : area == 1 ? c_MinOverhangRatio : c_MinRatio));
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Cornell box's far corners darken smoothly")
	{
		// Where the back wall meets the side walls and the ceiling, and the ceiling the side walls (every bounce, settled), the light
		// on either face may fall toward the junction, but no point within c_Reach of it is darker than c_MinRatio of the point a
		// voxel (0.1 m) farther from it: a gather whose visibility point lay in the perpendicular face's voxels drew a black line
		// a voxel wide along every concave corner, beaded at voxel spacing. Points the camera does not see are left out. At High and
		// Ultra (the back wall lies 7.35 m from the camera, beyond the near probes: Ultra's corners are cascade 0's, the same as
		// High's), at least c_MinRatio; at Low at least c_LowMinRatio (its 1 m probes darken the side walls' top 0.1 m to a twentieth).
		// Measured, the darkest of the ten junctions: 0.586 at High and Ultra (the red wall by the back wall), 0.052 at Low (the
		// red wall by the ceiling); the bounds are about 0.9 of these.
		// The crease: every junction's light, averaged along it, at each distance from the corner against the light 0.1 m farther;
		// at High and Ultra its deepest point keeps at least c_MinCrease of the light farther out. Measured at High: the side walls
		// by the back wall are darkest 1 cm from the corner (0.907 and 0.920 by the red wall, 0.976 and 0.966 by the green: the
		// narrow crease, a few centimetres wide), the ceiling's junctions 2-3 cm from it (0.95-0.98), and the walls by the ceiling
		// fall evenly over the whole 0.2 m toward it (0.862 at the back wall's 20 cm, the deepest), with no crease. The bound is
		// about 0.9 of the deepest. Low is reported (0.36 by the ceiling, 1 cm from it).
		// With rays 0.363 at High (the red wall by the ceiling, a few pixels: the crease's average holds the march's bound) and 0.274
		// at Low, which bounces on (the green wall by the ceiling). High's is within a hundredth of its bound: a failure by that much on
		// another driver is rounding, more is not.
		const float c_MinRatio = PerTracer(0.52f, 0.36f);
		const float c_LowMinRatio = PerTracer(0.045f, 0.24f);
		constexpr float c_MinCrease = 0.77f;
		constexpr float c_Reach = 0.2f;
		constexpr float c_Edge = 2.75f;
		constexpr float c_Height = 5.5f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// A junction: the face a point lies on is where coordinate FaceAxis is FaceValue; it moves away from the junction along
		// AwayAxis in direction AwaySign from AwayStart, and along it along AlongAxis from AlongMinimum to AlongMaximum.
		struct Junction
		{
			const char* Name = "";
			int FaceAxis = 0;
			float FaceValue = 0.0f;
			int AwayAxis = 0;
			float AwayStart = 0.0f;
			float AwaySign = 1.0f;
			int AlongAxis = 0;
			float AlongMinimum = 0.0f;
			float AlongMaximum = 0.0f;
		};
		const std::vector<Junction> junctions = {
			{ "back wall by the red wall", 2, -c_Edge, 0, -c_Edge, 1.0f, 1, 0.3f, c_Height - 0.3f },
			{ "red wall by the back wall", 0, -c_Edge, 2, -c_Edge, 1.0f, 1, 0.3f, c_Height - 0.3f },
			{ "back wall by the green wall", 2, -c_Edge, 0, c_Edge, -1.0f, 1, 0.3f, c_Height - 0.3f },
			{ "green wall by the back wall", 0, c_Edge, 2, -c_Edge, 1.0f, 1, 0.3f, c_Height - 0.3f },
			{ "back wall by the ceiling", 2, -c_Edge, 1, c_Height, -1.0f, 0, -c_Edge + 0.3f, c_Edge - 0.3f },
			{ "ceiling by the back wall", 1, c_Height, 2, -c_Edge, 1.0f, 0, -c_Edge + 0.3f, c_Edge - 0.3f },
			{ "ceiling by the red wall", 1, c_Height, 0, -c_Edge, 1.0f, 2, -c_Edge + 0.3f, c_Edge - 0.3f },
			{ "red wall by the ceiling", 0, -c_Edge, 1, c_Height, -1.0f, 2, -c_Edge + 0.3f, c_Edge - 0.3f },
			{ "ceiling by the green wall", 1, c_Height, 0, c_Edge, -1.0f, 2, -c_Edge + 0.3f, c_Edge - 0.3f },
			{ "green wall by the ceiling", 0, c_Edge, 1, c_Height, -1.0f, 2, -c_Edge + 0.3f, c_Edge - 0.3f },
		};
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Ultra, GlobalIlluminationLevel::Low })
		{
			const std::string levelName = RendererQuality::GlobalIlluminationLevelToString(level);
			CAPTURE(levelName);
			const CornellView view = RenderCornellView(level);
			for (const Junction& junction : junctions)
			{
				INFO(std::string(junction.Name));
				const auto pointAt = [&](float away, float along)
				{
					glm::vec3 point(0.0f);
					point[junction.FaceAxis] = junction.FaceValue;
					point[junction.AwayAxis] = junction.AwayStart + junction.AwaySign * away;
					point[junction.AlongAxis] = along;
					return point;
				};
				float lowest = std::numeric_limits<float>::max();
				glm::vec3 lowestAt(0.0f);
				uint32_t measured = 0;
				// The crease's profile: per centimetre from the corner, the sums of the light there and 0.1 m farther along the junction.
				constexpr uint32_t c_Steps = static_cast<uint32_t>(c_Reach * 100.0f + 0.5f);
				float profileValues[c_Steps] = {};
				float profileFarther[c_Steps] = {};
				for (float along = junction.AlongMinimum; along <= junction.AlongMaximum; along += 0.025f)
				{
					for (uint32_t step = 0; step < c_Steps; step++)
					{
						const float away = 0.01f * static_cast<float>(step + 1);
						const std::optional<float> value = view.Read(pointAt(away, along));
						const std::optional<float> farther = view.Read(pointAt(away + 0.1f, along));
						if (!value || !farther || *farther <= 0.0f)
							continue;
						measured++;
						profileValues[step] += *value;
						profileFarther[step] += *farther;
						const float ratio = *value / *farther;
						if (ratio < lowest)
						{
							lowest = ratio;
							lowestAt = pointAt(away, along);
						}
					}
				}
				float crease = std::numeric_limits<float>::max();
				uint32_t creaseStep = 0;
				for (uint32_t step = 0; step < c_Steps; step++)
				{
					if (profileFarther[step] > 0.0f && profileValues[step] / profileFarther[step] < crease)
					{
						crease = profileValues[step] / profileFarther[step];
						creaseStep = step;
					}
				}
				MESSAGE(levelName << ", " << std::string(junction.Name) << ": " << measured << " points, the darkest against the point 0.1 m "
					<< "farther from the corner " << lowest << " of it, at (" << lowestAt.x << ", " << lowestAt.y << ", " << lowestAt.z
					<< "); the crease deepest " << crease << " at " << creaseStep + 1 << " cm");
				CHECK(measured > 200);
				if (level == GlobalIlluminationLevel::Low)
				{
					CHECK(lowest >= c_LowMinRatio);
				}
				else
				{
					CHECK(lowest >= c_MinRatio);
					CHECK(crease >= c_MinCrease);
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("No surface of the Cornell box is black in its gi view")
	{
		// Every surface the camera sees in the owner's Cornell box (every bounce, settled) takes light from the room: its walls, its
		// bright ceiling and its floor see each other, so even in the panel's full shadow (the back wall and the red wall behind
		// the tall box) a diffuse point keeps a share of the room's light, and pure black there is a fault (what GI on by default
		// waits for). Only the floor where it meets the sphere and the box (within c_Contact of their footprints, or under the
		// sphere) may fall to black. Measured per pixel of the room's surfaces (the panel's own face, which the gi view shows
		// unlit, left out): the pixels darker than c_Black of the room's median, at contacts and elsewhere.
		// High and Ultra meet it. The nook between the tall box, the red wall and the back wall, 7 m from the camera, lies in
		// coarse voxels (0.2 m and more) whose merge parents behind its walls see nothing: its probes went black there (3138
		// pixels at High, 3608 at Ultra) until rays whose parents see too little march on through the coarse voxels (the orphan
		// rays, Include/GIMerge.slang's MarchOrphanRay): measured, none at High and Ultra (131 and 137 pixels at contacts). Low's coarser
		// probes still lie in solids along every wall: 21254 pixels (1188 at contacts).
		// The join's never-black floor (Include/GIField.slang's ApplyNeverBlack: at least a twentieth of the light of the probes
		// toward the viewer, as far as they see) lifts the contacts too: none at High and Ultra, and at Low 6776 pixels
		// elsewhere and 5 at contacts. High and Ultra keep none at contacts (c_MaxContactBlack); Low is bounded at the
		// measurement over 0.9 (c_LowMaxBlack, c_LowMaxContactBlack). Without the floor (NeverBlack off) High keeps 131 at
		// contacts: more than c_MinContactBlackWithout, so the case sees the floor go.
		constexpr float c_Black = 0.02f;
		constexpr float c_Contact = 0.25f;
		constexpr size_t c_MaxBlack = 0;
		constexpr size_t c_MaxContactBlack = 0;
		// With rays, which bounce on at Low too and light a contact's surfaces: 1.
		const size_t c_LowMaxBlack = PerTracer<size_t>(7530, 10);
		constexpr size_t c_LowMaxContactBlack = 6;
		// Traced probes tell a contact their voxels close from what is hidden (GatherProbesByRays): none is black without the floor.
		constexpr size_t c_MinContactBlackWithout = 100;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		for (uint32_t run = 0; run < 4; run++)
		{
			const GlobalIlluminationLevel level = run == 1 ? GlobalIlluminationLevel::Ultra : run == 2 ? GlobalIlluminationLevel::Low
				: GlobalIlluminationLevel::High;
			const bool neverBlack = run != 3;
			const std::string levelName = std::string(RendererQuality::GlobalIlluminationLevelToString(level)) + (neverBlack ? "" : " without the floor");
			CAPTURE(levelName);
			const CornellView view = RenderCornellView(level, true, nullptr, neverBlack);
			std::vector<float> values;
			std::vector<glm::vec3> points;
			for (uint32_t y = 0; y < view.Image.Height; y++)
			{
				for (uint32_t x = 0; x < view.Image.Width; x++)
				{
					const std::optional<glm::vec3>& position = view.Positions[static_cast<size_t>(y) * view.Image.Width + x];
					// The room's inside: no background, nothing on or above the panel's bottom face (5.2 m) within its footprint.
					if (!position || std::abs(position->x) > 2.76f || position->z < -2.76f || position->y < -0.01f || position->y > 5.51f)
						continue;
					if (position->y > 5.19f && std::abs(position->x) < 0.66f && std::abs(position->z) < 0.54f)
						continue;
					values.push_back(view.GetLuminance(x, y));
					points.push_back(*position);
				}
			}
			REQUIRE(values.size() > 10000);
			const float median = Median(values);
			REQUIRE(median > 0.0f);
			size_t contacts = 0;
			size_t elsewhere = 0;
			glm::vec3 minimum(std::numeric_limits<float>::max());
			glm::vec3 maximum(std::numeric_limits<float>::lowest());
			for (size_t i = 0; i < values.size(); i++)
			{
				if (values[i] >= c_Black * median)
					continue;
				const glm::vec3& point = points[i];
				if (point.y < 0.01f && GetCornellClearance(glm::vec2(point.x, point.z)) < c_Contact)
				{
					contacts++;
					continue;
				}
				elsewhere++;
				minimum = glm::min(minimum, point);
				maximum = glm::max(maximum, point);
			}
			MESSAGE(levelName << ": of " << values.size() << " pixels, " << contacts << " at contacts and " << elsewhere << " elsewhere darker than "
				<< c_Black << " of the room's median " << median << " (elsewhere within " << minimum.x << ", " << minimum.y << ", " << minimum.z
				<< " to " << maximum.x << ", " << maximum.y << ", " << maximum.z << ")");
			if (!neverBlack)
			{
				if (IsGIRaysRun())
					CHECK(contacts == 0);
				else
					CHECK(contacts > c_MinContactBlackWithout);
				continue;
			}
			CHECK(elsewhere <= (level == GlobalIlluminationLevel::Low ? c_LowMaxBlack : c_MaxBlack));
			CHECK(contacts <= (level == GlobalIlluminationLevel::Low ? c_LowMaxContactBlack : c_MaxContactBlack));
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Cornell box's gaps against the path-traced reference")
	{
		// Research P1's and gate line 1's points of the Cornell box (High, every bounce, settled) against the path-traced reference
		// (TraceCornellReference, 6,000 paths a point): the floor around the sphere's contact where the camera sees it through
		// the gap under the sphere (0.4-0.75 m from the contact, the gap 0.09-0.4 m tall: the notches' place), the tall box's
		// left face (0.1-2 m up) and the floor at that face's foot (0.05-0.3 m out). Gate line 1 asks no point under a quarter of
		// the reference. Measured with the never-black floor and without it (NeverBlack), the tenth percentile and the points
		// under a quarter: the contact's 53 points 0.43 and none (0.35 and 2 without the floor), the left face's 20 points 0.39
		// and none, the foot's 12 points 0.76 and none (the floor changes neither: their light is above it; the foot reads 1.82
		// of the reference at its median, too bright). Bounded at the measure with the floor (none under a quarter, the tenth
		// percentile at least about 0.9 of it).
		// The look-dev's camera sees the floor; the tall box's left face looks toward the red wall, so a camera by that wall reads
		// it (70 degrees).
		struct Group
		{
			const char* Name;
			uint32_t Camera;
			uint32_t MaxUnderQuarter;
			float MinP10;
		};
		const Group groups[] = { { "the sphere's contact", 0, 0, 0.38f }, { "the tall box's left face", 1, 0, 0.35f },
			{ "the floor at its foot", 0, 0, 0.68f } };
		const glm::vec3 sidePosition(-2.5f, 1.6f, 2.0f);
		std::vector<CornellGridPoint> points[3];
		for (const float radius : { 0.4f, 0.5f, 0.6f, 0.75f })
		{
			for (int degrees = 0; degrees < 360; degrees += 15)
			{
				const float angle = glm::radians(static_cast<float>(degrees));
				points[0].push_back({ { 1.15f + radius * std::cos(angle), 0.0f, -0.3f + radius * std::sin(angle) }, { 0.0f, 1.0f, 0.0f } });
			}
		}
		// The tall box in its own frame: turned 18 degrees about +y around (-1.05, 1.6, -1.0), half extents 0.8, 1.6, 0.8.
		const float cosine = std::cos(glm::radians(18.0f));
		const float sine = std::sin(glm::radians(18.0f));
		const auto toWorld = [&](const glm::vec3& v) { return glm::vec3(cosine * v.x + sine * v.z, v.y, -sine * v.x + cosine * v.z); };
		const glm::vec3 boxCenter(-1.05f, 1.6f, -1.0f);
		const glm::vec3 leftNormal = toWorld(glm::vec3(-1.0f, 0.0f, 0.0f));
		for (const float along : { -0.6f, -0.3f, 0.0f, 0.3f, 0.6f })
		{
			for (const float height : { 0.1f, 0.4f, 1.0f, 2.0f })
				points[1].push_back({ boxCenter + toWorld(glm::vec3(-0.8f, height - 1.6f, along)), leftNormal });
			for (const float out : { 0.05f, 0.15f, 0.3f })
				points[2].push_back({ boxCenter + toWorld(glm::vec3(-0.8f - out, -1.6f, along)), { 0.0f, 1.0f, 0.0f } });
		}
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SceneCamera side = MakeCamera(sidePosition, boxCenter + toWorld(glm::vec3(-0.8f, -0.6f, 0.0f)), 70.0f, c_RoomSize);
		// Per camera, with the floor and without it.
		const CornellView views[2][2] = {
			{ RenderCornellView(GlobalIlluminationLevel::High), RenderCornellView(GlobalIlluminationLevel::High, true, nullptr, false) },
			{ RenderCornellView(GlobalIlluminationLevel::High, true, &side), RenderCornellView(GlobalIlluminationLevel::High, true, &side, false) },
		};
		std::string text;
		for (size_t group = 0; group < 3; group++)
		{
			CAPTURE(groups[group].Name);
			std::vector<CornellGridPoint> visible;
			std::vector<float> values[2];
			for (const CornellGridPoint& point : points[group])
			{
				const std::optional<float> with = views[groups[group].Camera][0].Read(point.Point);
				const std::optional<float> without = views[groups[group].Camera][1].Read(point.Point);
				if (!with || !without)
					continue;
				visible.push_back(point);
				values[0].push_back(*with);
				values[1].push_back(*without);
			}
			std::vector<float> references(visible.size());
			ParallelFor(visible.size(), [&](size_t index) { references[index] = TraceCornellReference(visible[index].Point, visible[index].Normal, 6000, 1 + index); });
			std::vector<float> ratios[2];
			for (size_t index = 0; index < visible.size(); index++)
			{
				REQUIRE(references[index] > 0.0f);
				for (size_t view = 0; view < 2; view++)
					ratios[view].push_back(values[view][index] / references[index]);
			}
			const RatioStatistics with = GetRatioStatistics(ratios[0]);
			text += "\n" + FormatRatioStatistics(std::string(groups[group].Name) + ", with the floor", with);
			text += "\n" + FormatRatioStatistics(std::string(groups[group].Name) + ", without it", GetRatioStatistics(ratios[1]));
			CHECK(with.Count >= 10);
			CHECK(with.UnderQuarter <= groups[group].MaxUnderQuarter);
			CHECK(with.P10 >= groups[group].MinP10);
		}
		MESSAGE(text);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Cornell box's whole room against the path-traced reference")
	{
		// Every point of the Cornell grid that the look-dev camera sees (High, every bounce, settled) against the path-traced
		// reference (TraceCornellReference, 6,000 paths a point: a few percent of noise, the same for every build). The bounds hold
		// 0.9.0's merge where it stands, measured: mean |log2| 0.434, 77.4% of the points within 1.5 times, 36 under a quarter,
		// the back band's (z under -1.5 m) worst tenth 0.31, faces' medians 0.85 (back wall) to 1.18 (floor), none black; the bounds
		// leave a little room for other GPUs' rounding. The
		// merge's parallax is most of the error (the back of the room too dark). Gate line 2 (every face within 0.8-1.25, mean at
		// most 0.25, 90% within 1.5 times) is still open: wave 10's bent merge met most of it and was not kept
		// (Docs/DeveloperGuide.md, "Global illumination": The bent merge, tried and not kept).
		constexpr size_t c_MinPoints = 1100;
		// With rays (measured: 0.194, 95.3%, 0, 0.82, the median of all points 0.92) gate line 2 is met.
		const float c_MaxMeanAbsLog2 = PerTracer(0.45f, 0.25f);
		const float c_MinWithin15 = PerTracer(0.76f, 0.9f);
		const uint32_t c_MaxUnderQuarter = PerTracer(40u, 6u);
		const float c_MinBackP10 = PerTracer(0.29f, 0.72f);
		constexpr float c_MinFaceMedian = 0.8f;
		constexpr float c_MaxFaceMedian = 1.25f;
		const float c_MinMedian = PerTracer(0.8f, 0.9f);
		const float c_MaxMedian = PerTracer(1.25f, 1.1f);
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const CornellView view = RenderCornellView(GlobalIlluminationLevel::High);
		std::vector<CornellGridPoint> visible;
		std::vector<float> values;
		for (const CornellGridPoint& point : GetCornellGrid())
		{
			const std::optional<float> value = view.Read(point.Point);
			if (!value)
				continue;
			visible.push_back(point);
			values.push_back(*value);
		}
		std::vector<float> references(visible.size());
		ParallelFor(visible.size(), [&](size_t index) { references[index] = TraceCornellReference(visible[index].Point, visible[index].Normal, 6000, 1 + index); });
		std::vector<float> all;
		std::vector<float> byFace[5];
		std::vector<float> back;
		std::vector<float> front;
		uint32_t black = 0;
		for (size_t index = 0; index < visible.size(); index++)
		{
			REQUIRE(references[index] > 0.0f);
			const float ratio = values[index] / references[index];
			all.push_back(ratio);
			byFace[static_cast<size_t>(visible[index].Face)].push_back(ratio);
			if (visible[index].Point.z < -1.5f)
				back.push_back(ratio);
			else if (visible[index].Point.z > 1.0f)
				front.push_back(ratio);
			black += ratio < 0.02f ? 1u : 0u;
		}
		const RatioStatistics statistics = GetRatioStatistics(all);
		std::string text = FormatRatioStatistics("all", statistics);
		for (size_t face = 0; face < 5; face++)
			text += "\n" + FormatRatioStatistics(c_CornellGridFaceNames[face], GetRatioStatistics(byFace[face]));
		const RatioStatistics backStatistics = GetRatioStatistics(back);
		text += "\n" + FormatRatioStatistics("back band", backStatistics) + "\n" + FormatRatioStatistics("front band", GetRatioStatistics(front));
		text += fmt::format("\nblack (under 0.02 of the reference): {}", black);
		MESSAGE(text);
		CHECK(statistics.Count >= c_MinPoints);
		CHECK(statistics.MeanAbsLog2 <= c_MaxMeanAbsLog2);
		CHECK(statistics.Within15 >= c_MinWithin15);
		CHECK(statistics.UnderQuarter <= c_MaxUnderQuarter);
		CHECK(statistics.Median >= c_MinMedian);
		CHECK(statistics.Median <= c_MaxMedian);
		CHECK(backStatistics.P10 >= c_MinBackP10);
		CHECK(black == 0);
		for (size_t face = 0; face < 5; face++)
		{
			CAPTURE(c_CornellGridFaceNames[face]);
			const RatioStatistics faceStatistics = GetRatioStatistics(byFace[face]);
			CHECK(faceStatistics.Count > 0);
			CHECK(faceStatistics.Median >= c_MinFaceMedian);
			CHECK(faceStatistics.Median <= c_MaxFaceMedian);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The Cornell box's nook keeps its light as the camera walks up to it")
	{
		// The nook between the tall box, the red wall and the back wall (High), seen down the channel between the box and the red
		// wall from cameras 7.35, 5.75 and 4.25 m in front of the back wall: the finest voxels' and probes' windows follow the
		// camera, so the nook's light comes from coarse voxels at the first and finer ones closer. Its back wall 0.3-0.45 m from
		// the red wall, at 1.0, 1.7 and 2.5 m, against a path-traced reference (TraceCornellReference): at every camera each point
		// keeps at least c_MinShare of the reference, and from one camera to the next it changes by at most c_MaxChange times.
		// Measured against the reference's 18.6, 35.9 and 89.8: 5.36, 15.5 and 37.2 from the first camera (a share of 0.29 at
		// least), 9.28, 21.2 and 44.8 from the second (a change of 1.73 at most), 9.38, 21.5 and 45.1 from the third; without
		// the orphan rays (Include/GIMerge.slang's MarchOrphanRay) 1.29, 2.04 and 6.93, then 2.58, 3.46 and 8.37 (shares of 0.07 to
		// 0.14): the nook went black. What stays is the merge's parallax (Docs/DeveloperGuide.md, "Global illumination": What
		// it cannot do; The bent merge, tried and not kept).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr float c_MinShare = 0.25f;
		constexpr float c_MaxChange = 2.0f;
		const glm::vec3 c_Points[] = { { -2.45f, 1.0f, -2.75f }, { -2.45f, 1.7f, -2.75f }, { -2.3f, 2.5f, -2.75f } };
		float reference[3];
		for (uint32_t i = 0; i < 3; i++)
			reference[i] = TraceCornellReference(c_Points[i], glm::vec3(0.0f, 0.0f, 1.0f), 20000, 1 + i);
		std::vector<std::array<float, 3>> values;
		std::string text = fmt::format("the reference {:.1f}, {:.1f}, {:.1f}", reference[0], reference[1], reference[2]);
		for (const float cameraZ : { 4.6f, 3.0f, 1.5f })
		{
			CAPTURE(cameraZ);
			const SceneCamera camera = MakeCamera(glm::vec3(-2.4f, 1.75f, cameraZ), glm::vec3(-2.4f, 1.5f, -2.75f), 70.0f, c_RoomSize);
			const CornellView view = RenderCornellView(GlobalIlluminationLevel::High, true, &camera);
			std::array<float, 3> read {};
			text += fmt::format("; camera {:.2f} m from the back wall:", cameraZ + 2.75f);
			for (uint32_t i = 0; i < 3; i++)
			{
				CAPTURE(i);
				const std::optional<float> value = view.Read(c_Points[i]);
				REQUIRE(value.has_value());
				read[i] = *value;
				text += fmt::format(" {:.2f}", read[i]);
				CHECK(read[i] >= c_MinShare * reference[i]);
			}
			values.push_back(read);
		}
		MESSAGE(text);
		for (size_t camera = 1; camera < values.size(); camera++)
		{
			for (uint32_t i = 0; i < 3; i++)
			{
				const float change = std::max(values[camera][i], values[camera - 1][i]) / std::max(std::min(values[camera][i], values[camera - 1][i]), 1e-6f);
				CAPTURE(camera);
				CAPTURE(i);
				CHECK(change <= c_MaxChange);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A probe's depth moments hold its distances to the surfaces around it")
	{
		// Cascade 0's probes keep each direction's distance to the first hit (FieldReduce.comp); the gather reads them only to
		// skip its guard where a point lies before every ray around it hit anything (LiesBeforeProbeHits).
		// In the Cornell box, a probe a known height over the open floor finds the floor straight down within a voxel and a half
		// (the voxels' soft surface and the filter over neighbouring rays), its spread within two voxels, and nothing up to the
		// march's end straight up (the ceiling lies farther): the distances are the march's, in meters.
		// Every tile's border holds the bits of the interior texels across the octahedron's edges (the reduce copies them instead
		// of filtering the rays again), which is what makes the gather's bilinear read seamless there: every border texel of
		// every probe is compared with its source, and the tiles are not all empty or flat.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const std::string levelName = level == GlobalIlluminationLevel::High ? "High" : "Low";
			CAPTURE(levelName);
			SceneTestAssets assets;
			Scene scene;
			BuildCornellBox(scene, assets);
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(RoomSpecification(level));
			renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			const SceneCamera camera = CornellCamera(static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
			for (uint32_t frame = 0; frame < 3; frame++)
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
			REQUIRE_FALSE(renderer->GetStats().GlobalIlluminationPending);
			std::vector<uint8_t> depth;
			REQUIRE(renderer->ReadGlobalIlluminationFieldDepth(depth));
			const float spacing = FirstSpacing(level);
			const float voxel = renderer->GetGlobalIlluminationLayout()->Levels.front().VoxelSize;
			// Probes lie at (i + 0.5) spacings from a corner snapped to whole top-cascade spacings: half a spacing over the floor, and
			// this one toward the open front, beside the middle, far from every other surface.
			const glm::vec3 position(0.5f * spacing, 0.5f * spacing, 1.5f);
			const glm::ivec3 probe = FindProbe(*renderer, camera, 0, position);
			const glm::vec3 center = camera.Position + glm::vec3(renderer->GetGlobalIlluminationFieldConstants().FieldOrigin)
				+ (glm::vec3(probe) + 0.5f) * spacing;
			const float missDistance = 2.0f * spacing;
			const glm::vec2 down = ReadProbeDepth(*renderer, depth, probe, glm::vec3(0.0f, -1.0f, 0.0f));
			const glm::vec2 up = ReadProbeDepth(*renderer, depth, probe, glm::vec3(0.0f, 1.0f, 0.0f));
			MESSAGE(levelName << ": the probe at (" << center.x << ", " << center.y << ", " << center.z << ") finds the floor at " << down.x
				<< " m (spread " << std::sqrt(down.y) << "), up " << up.x << " m (spread " << std::sqrt(up.y) << ")");
			CHECK(std::abs(down.x - center.y) <= 1.5f * voxel);
			CHECK(std::sqrt(down.y) <= 2.0f * voxel);
			CHECK(up.x >= 0.95f * missDistance);
			const glm::ivec3 grid(renderer->GetGlobalIlluminationLayout()->Cascades.front().Grid);
			constexpr int c_Texels = static_cast<int>(RenderData::c_GIFieldDepthTexels);
			const size_t width = static_cast<size_t>(grid.x * c_Texels);
			const size_t height = static_cast<size_t>(grid.y * c_Texels);
			REQUIRE(depth.size() == width * height * static_cast<size_t>(grid.z) * 4);
			const auto readTexel = [&](const glm::ivec3& tile, const glm::ivec2& texel)
			{
				const size_t x = static_cast<size_t>(tile.x * c_Texels + texel.x);
				const size_t y = static_cast<size_t>(tile.y * c_Texels + texel.y);
				const size_t index = x + width * (y + height * static_cast<size_t>(tile.z));
				uint32_t value = 0;
				std::memcpy(&value, depth.data() + index * 4, sizeof(value));
				return value;
			};
			size_t borderTexels = 0;
			size_t differentFromSource = 0;
			size_t differentFromNeighbour = 0;
			for (int z = 0; z < grid.z; z++)
			{
				for (int y = 0; y < grid.y; y++)
				{
					for (int x = 0; x < grid.x; x++)
					{
						const glm::ivec3 tile(x, y, z);
						for (int index = 0; index < c_Texels * c_Texels; index++)
						{
							const glm::ivec2 texel(index % c_Texels, index / c_Texels);
							const glm::ivec2 source = GetDepthTileSource(texel);
							if (source == texel)
								continue;
							borderTexels++;
							const uint32_t value = readTexel(tile, texel);
							if (value != readTexel(tile, source))
								differentFromSource++;
							// The next border texel along the row or column repeats another interior texel: where the two differ, a
							// border copied from the wrong place would show.
							const bool onRow = texel.y == 0 || texel.y == c_Texels - 1;
							const glm::ivec2 next = onRow && texel.x + 1 < c_Texels ? texel + glm::ivec2(1, 0)
								: texel.y + 1 < c_Texels ? texel + glm::ivec2(0, 1) : texel;
							if (value != readTexel(tile, next))
								differentFromNeighbour++;
						}
					}
				}
			}
			MESSAGE(levelName << ": " << borderTexels << " border texels, " << differentFromSource << " differ from their source, "
				<< differentFromNeighbour << " from the next border texel");
			const size_t probes = static_cast<size_t>(grid.x) * static_cast<size_t>(grid.y) * static_cast<size_t>(grid.z);
			CHECK(borderTexels == probes * static_cast<size_t>(4 * c_Texels - 4));
			CHECK(differentFromSource == 0);
			// Most probes lie in the open or are dead and hold flat tiles: with this room 13.7% of the border texels differ from the
			// next one at High and 17.6% at Low, and a twentieth shows the comparison above had something to compare.
			CHECK(differentFromNeighbour * 20 >= borderTexels);
			renderer.reset();
			CollectReleases();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A thin gap takes field light beyond the finest voxels")
	{
		// The yard's covered car stands 0.15 m off the ground. Seen from 4 m at High, voxel level 0 (0.1 m) holds its gap and
		// probes relocate into it; from 6 m (beyond level 0's relocation, 5.35 m, within the field's full reach, 7.5 m) only
		// level 1's 0.2 m voxels do, which close the gap: no probe lives there and none sees the ground more than 0.25 m under
		// the car. The gi view of the ground the camera sees under the car's near edge, in bands of depth under it (0.02-0.2,
		// 0.2-0.5 and 0.5-1 m), each band's median against the open ground's in front of the car.
		// From below: from 4 m each band keeps at least c_MinNear of the open ground's light, from 6 m the first band at least
		// c_MinEdge, and every band from 6 m at least c_MinShare of what it keeps from 4 m (without the gaps' light the two inner
		// bands are black from 6 m). The lower bounds are about 0.9 of the converged light measured below.
		// From above: no band is brighter than the open ground (c_MaxEdge), and the inner bands keep at most c_MaxReference times
		// the triangle tracer's light there (every bounce, at the bands' middles: 0.30, 0.093 and 0.053 of the open ground's),
		// from either distance. The gap's light not darkened by the way in reads 0.91 in both inner bands from 6 m and fails.
		// (These bounds were 3 times the view factor of the gap's opening, 0.04 and 0.01 of the open ground's light, until the
		// tracer showed the light deep in the gap five times the view factor's: bounces between the ground and the car's floor.)
		// From either distance the inner bands keep at least c_MinReference of the tracer's: the join's never-black floor
		// (Include/GIField.slang's ApplyNeverBlack: the probes toward the viewer) holds the band 0.5-1 m in, which the gap's light
		// alone left at 0.28 of it from 6 m and 0.09 from 4 m.
		// Measured at High: 0.411, 0.0587 and 0.0533 from 4 m (0.00478 without the floor, where level 0's probes in the gap see
		// it dark); 0.906, 0.0666 and 0.0562 from 6 m (0.0149 in the last band with the gap's light alone, 0.057 and 0.012 in
		// the inner bands while the way out was counted in whole steps).
		// At Low (0.2 m voxels, probes 1 m apart) the probes beside the car light the first 0.5 m under its edge as they light
		// the open ground, with the gaps' light or without (0.97-0.99 from both distances); the band 0.5-1 m in, black without
		// the gaps' light, keeps 0.0567 from 4 m and 0.0611 from 6 m (0.016 and 0.048 before the never-black floor), where the
		// voxels are 0.4 m and the gap they stand for twice as tall: between c_LowMinimum and c_LowMaximum (undarkened: 0.95 and
		// 0.96).
		// Every bounce, settled.
		constexpr float c_MinNear[] = { 0.37f, 0.053f, 0.048f };
		constexpr float c_MinEdge = 0.8f;
		const float c_MinShare = PerTracer(0.5f, 0.15f);
		constexpr float c_MaxEdge = 1.05f;
		// With rays the probes in the gap see the sunlit ground outside it exactly, just below their horizon, where their harmonics' lobe
		// still takes a twentieth of it: 0.415 and 0.184 in the inner bands from 4 m, 4.5 and 3.4 times the tracer's. From 6 m, where no
		// probe lives in the gap, 0.0702 and 0.0546, as marched.
		const float c_MaxReference = PerTracer(1.25f, 4.9f);
		constexpr float c_MinReference = 0.5f;
		constexpr float c_LowMinimum = 0.051f;
		constexpr float c_LowMaximum = 0.1f;
		constexpr uint32_t c_Bands = 3;
		const float bandDepths[c_Bands + 1] = { 0.02f, 0.2f, 0.5f, 1.0f };
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		// The triangle tracer's light (every bounce) at the bands' middles and on the open ground, along the car's near edge.
		float referenceShares[c_Bands] = {};
		{
			std::string error;
			const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
			INFO(error);
			REQUIRE(tracer.has_value());
			std::vector<TracePoint> points;
			for (const float x : { -4.0f, -3.5f, -3.0f, -2.5f, -2.0f })
			{
				points.push_back({ { x, 0.0f, -4.5f }, { 0.0f, 1.0f, 0.0f } });
				for (uint32_t band = 0; band < c_Bands; band++)
					points.push_back({ { x, 0.0f, -4.0f + 0.5f * (bandDepths[band] + bandDepths[band + 1]) }, { 0.0f, 1.0f, 0.0f } });
			}
			const std::vector<glm::vec3> references = tracer->TraceAll(points, TriangleTracer::c_EveryBounce, 16384, 3);
			float open = 0.0f;
			float bands[c_Bands] = {};
			for (size_t index = 0; index < points.size(); index++)
			{
				const size_t kind = index % (c_Bands + 1);
				const float value = Luminance(references[index]);
				if (kind == 0)
					open += value;
				else
					bands[kind - 1] += value;
			}
			REQUIRE(open > 0.0f);
			for (uint32_t band = 0; band < c_Bands; band++)
			{
				referenceShares[band] = bands[band] / open;
				MESSAGE("the tracer, " << bandDepths[band] << "-" << bandDepths[band + 1] << " m under the car: " << referenceShares[band] << " of the open ground's");
			}
		}
		for (GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::Low })
		{
			const bool high = level == GlobalIlluminationLevel::High;
			const std::string levelName = high ? "High" : "Low";
			CAPTURE(levelName);
			float shares[2][c_Bands] = {};
			for (uint32_t view = 0; view < 2; view++)
			{
				const float distance = view == 0 ? 4.0f : 6.0f;
				CAPTURE(distance);
				const GapView gap = RenderGapView(scene, YardCarCamera(distance), level);
				std::vector<float> bands[c_Bands];
				std::vector<float> open;
				for (uint32_t y = 0; y < gap.Image.Height; y++)
				{
					for (uint32_t x = 0; x < gap.Image.Width; x++)
					{
						const std::optional<glm::vec3>& point = gap.Positions[static_cast<size_t>(y) * gap.Image.Width + x];
						if (!point || point->y > 0.02f || point->x < -4.6f || point->x > -1.4f)
							continue;
						const float value = gap.GetLuminance(x, y);
						if (point->z > -4.7f && point->z < -4.3f)
							open.push_back(value);
						const float depth = point->z + 4.0f;
						for (uint32_t band = 0; band < c_Bands; band++)
						{
							if (depth >= bandDepths[band] && depth < bandDepths[band + 1])
								bands[band].push_back(value);
						}
					}
				}
				REQUIRE(open.size() > 50);
				const float openMedian = Median(open);
				REQUIRE(openMedian > 0.0f);
				for (uint32_t band = 0; band < c_Bands; band++)
				{
					INFO("band " << band);
					REQUIRE(bands[band].size() > 20);
					shares[view][band] = Median(bands[band]) / openMedian;
					MESSAGE(levelName << " from " << distance << " m, " << bandDepths[band] << "-" << bandDepths[band + 1] << " m under the car: "
						<< bands[band].size() << " points, their median " << shares[view][band] << " of the open ground's " << openMedian);
					CHECK(shares[view][band] <= c_MaxEdge);
					if (high && band > 0)
						CHECK(shares[view][band] <= c_MaxReference * referenceShares[band]);
					if (high && band > 0)
						CHECK(shares[view][band] >= c_MinReference * referenceShares[band]);
					if (high && view == 0)
						CHECK(shares[view][band] >= c_MinNear[band]);
				}
				if (!high)
				{
					CHECK(shares[view][c_Bands - 1] >= c_LowMinimum);
					CHECK(shares[view][c_Bands - 1] <= c_LowMaximum);
				}
			}
			if (high)
			{
				CHECK(shares[1][0] >= c_MinEdge);
				for (uint32_t band = 0; band < c_Bands; band++)
				{
					INFO("band " << band);
					CHECK(shares[1][band] >= c_MinShare * shares[0][band]);
				}
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The light of a thin gap falls off without bands")
	{
		// The gap's light falls with the way from the point to the gap's opening, and the way ends where the voxels' occupancy
		// crosses the threshold between two samples half a voxel apart. Counted in whole steps the light fell in bands, with a
		// step of up to 1.5 times between two neighboring pixels at each. The yard's car from 6.5 m through a 4 degree lens (a
		// pixel 0.9 mm wide and 13 mm deep on the ground), at High: among the pixels of the ground 0.02-0.9 m under its edge that
		// take their light from the gap (the probes alone give at most c_ProbesShare of it) and at least c_Darkest of the open
		// ground's, no two neighbors differ by more than c_MaxStep (1.06; the light falls by 1.04 a pixel on average there;
		// the join's never-black floor, a share of the light of the probes toward the viewer that falls as the drawn light rises
		// to it, adds no step; a floor of the share the probes do not see alone stepped by 5.5 there).
		// The probes' own light ends 0.25 m under the edge in a hard line, with the gaps' light or without (the release notes'
		// known issues): its pixels do not count here.
		constexpr float c_MaxStep = 1.25f;
		constexpr float c_Darkest = 0.003f;
		constexpr float c_ProbesShare = 0.1f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		YardOptions options;
		options.Fence = false;
		BuildYard(scene, assets, options);
		const SceneCamera camera = MakeCamera(glm::vec3(-3.0f, 0.5f, -10.5f), glm::vec3(-3.0f, 0.0f, -3.55f), 4.0f, c_RoomSize);
		const GapView gap = RenderGapView(scene, camera, GlobalIlluminationLevel::High);
		const GapView plain = RenderGapView(scene, camera, GlobalIlluminationLevel::High, false, false);
		REQUIRE(plain.Image.Width == gap.Image.Width);
		REQUIRE(plain.Image.Height == gap.Image.Height);
		const uint32_t width = gap.Image.Width;
		const uint32_t height = gap.Image.Height;
		// The gap's light on the ground under the car, 0 where a pixel shows something else or the probes' light.
		std::vector<float> under(static_cast<size_t>(width) * height, 0.0f);
		std::vector<float> open;
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const size_t index = static_cast<size_t>(y) * width + x;
				const std::optional<glm::vec3>& point = gap.Positions[index];
				if (!point || point->y > 0.02f || point->x < -4.6f || point->x > -1.4f)
					continue;
				const float value = gap.GetLuminance(x, y);
				if (point->z > -4.7f && point->z < -4.3f)
					open.push_back(value);
				if (point->z >= -3.98f && point->z <= -3.1f && plain.GetLuminance(x, y) <= c_ProbesShare * value)
					under[index] = value;
			}
		}
		REQUIRE(open.size() > 50);
		const float openMedian = Median(open);
		REQUIRE(openMedian > 0.0f);
		const float darkest = c_Darkest * openMedian;
		uint32_t pairs = 0;
		float largest = 1.0f;
		glm::uvec2 largestAt(0);
		for (uint32_t y = 0; y < height; y++)
		{
			for (uint32_t x = 0; x < width; x++)
			{
				const float value = under[static_cast<size_t>(y) * width + x];
				if (value < darkest)
					continue;
				// The pixel to the right and the one below.
				for (uint32_t neighbor = 0; neighbor < 2; neighbor++)
				{
					const uint32_t otherX = x + (neighbor == 0 ? 1u : 0u);
					const uint32_t otherY = y + (neighbor == 0 ? 0u : 1u);
					if (otherX >= width || otherY >= height)
						continue;
					const float other = under[static_cast<size_t>(otherY) * width + otherX];
					if (other < darkest)
						continue;
					pairs++;
					const float step = std::max(value, other) / std::min(value, other);
					if (step > largest)
					{
						largest = step;
						largestAt = glm::uvec2(x, y);
					}
				}
			}
		}
		const std::optional<glm::vec3>& where = gap.Positions[static_cast<size_t>(largestAt.y) * width + largestAt.x];
		MESSAGE(pairs << " pairs of neighboring pixels in the gap's light under the car, the largest step " << largest << " at " << largestAt.x << ", "
			<< largestAt.y << " (z " << (where ? where->z : 0.0f) << "), the open ground " << openMedian);
		REQUIRE(pairs > 50000);
		CHECK(largest <= c_MaxStep);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The light of a thin gap darkens no point")
	{
		// A point takes the gap's light for the share of it its probes do not see; their own light, faded already by what they
		// see, stays whole. Blended toward the gap's light it was faded twice, and a point its probes see in part was darker
		// with the gaps' light than without it (a fold of the ground, a contact). The gi view with the gaps' light and the
		// never-black floor against the one with neither (GlobalIlluminationSettings::GapLight and NeverBlack; the field is the
		// same, only drawn points take the gaps' light, and the floor only adds light): no
		// pixel with at least c_Darkest of the picture's median falls below c_Tolerance of itself, in the yard's car from 4 and
		// 6 m and in the Cornell box (blended: 42 pixels from 6 m, the darkest at 0.18 of itself, and one in the box at 0.78).
		// From 6 m, where the voxels close the gap, more than c_MinLighter pixels are lighter by c_Lighter (6,543; 16,810 from
		// 4 m and 504 in the box, where the floor lifts the light under the car and at the contacts).
		constexpr float c_Tolerance = 0.98f;
		constexpr float c_Lighter = 1.05f;
		constexpr float c_Darkest = 0.01f;
		constexpr uint32_t c_MinLighter = 1000;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const auto read = [](const ReadbackImage& image, uint32_t x, uint32_t y)
		{
			return Luminance(glm::vec3(ReadHalfTexel(image, x, y))) / c_RoomPreExposure;
		};
		// Checks that no pixel is darker with the gaps' light; returns how many are lighter.
		const auto compare = [&](const std::string& name, const ReadbackImage& with, const ReadbackImage& without)
		{
			INFO(name);
			REQUIRE(with.Width == without.Width);
			REQUIRE(with.Height == without.Height);
			std::vector<float> lit;
			for (uint32_t y = 0; y < without.Height; y++)
			{
				for (uint32_t x = 0; x < without.Width; x++)
				{
					const float value = read(without, x, y);
					if (value > 0.0f)
						lit.push_back(value);
				}
			}
			REQUIRE(!lit.empty());
			const float darkest = c_Darkest * Median(lit);
			uint32_t darker = 0;
			uint32_t lighter = 0;
			float smallest = 1.0f;
			glm::uvec2 smallestAt(0);
			for (uint32_t y = 0; y < without.Height; y++)
			{
				for (uint32_t x = 0; x < without.Width; x++)
				{
					const float off = read(without, x, y);
					const float on = read(with, x, y);
					if (on > c_Lighter * std::max(off, darkest))
						lighter++;
					if (off < darkest)
						continue;
					if (on < c_Tolerance * off)
						darker++;
					if (on / off < smallest)
					{
						smallest = on / off;
						smallestAt = glm::uvec2(x, y);
					}
				}
			}
			MESSAGE(name << ": " << darker << " pixels darker with the gaps' light, the smallest share " << smallest << " at " << smallestAt.x << ", "
				<< smallestAt.y << "; " << lighter << " lighter");
			CHECK(darker == 0);
			return lighter;
		};
		{
			SceneTestAssets assets;
			Scene scene;
			BuildYard(scene, assets);
			for (float distance : { 4.0f, 6.0f })
			{
				const SceneCamera camera = YardCarCamera(distance);
				const GapView with = RenderGapView(scene, camera, GlobalIlluminationLevel::High, true);
				const GapView without = RenderGapView(scene, camera, GlobalIlluminationLevel::High, false, false);
				const uint32_t lighter = compare("the yard's car from " + std::to_string(static_cast<int>(distance)) + " m", with.Image, without.Image);
				if (distance > 5.0f)
					CHECK(lighter > c_MinLighter);
			}
		}
		{
			const CornellView with = RenderCornellView(GlobalIlluminationLevel::High, true);
			const CornellView without = RenderCornellView(GlobalIlluminationLevel::High, false, nullptr, false);
			compare("the Cornell box", with.Image, without.Image);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The ground under the yard's car is never black under the screen's ambient occlusion")
	{
		// The look-dev's yard draws its Post Process' screen-space ambient occlusion, which takes a 15 cm gap close to black. The
		// never-black floor stands for the light bounces leave in the gap, occlusion and all (the triangle tracer's), so the join
		// applies it after the screen's occlusion: applied before, the occlusion took it away again and the strip under the car
		// stayed black in the lit frame (the review of GI-1: 3,620 pixels under 10/255 of the look-dev's 1280 x 720 gi view,
		// 371 with the occlusion off). The gi view (as the join draws it) from 4 and 6 m in front of the car and from the
		// look-dev's camera (1.7 m up, 55 degrees, which sees the car's body above the gap: there the occlusion is deep) at High:
		// the pixels of the ground 0.02-1 m under the car's near edge darker than c_Black of the open ground's median (gate line
		// 1's black), with the floor and without it (NeverBlack), and the darkest hundredth of them with the floor, with the
		// occlusion and without it. Measured: none of 15,864, 5,142 and 4,925 pixels with the floor, 5,790, 2,030 and 2,501
		// without it; the darkest hundredth under the occlusion 1.05, 1.05 and 1.03 of itself without the occlusion (0.98,
		// 0.95 and 0.58 with the floor applied before the occlusion). With the floor at most c_MaxBlack; without it more than
		// c_MinBlackWithout, so the case sees the floor go; the darkest hundredth keeps c_MinOcclusionKeep of itself.
		constexpr float c_Black = 0.02f;
		constexpr uint32_t c_MaxBlack = 0;
		constexpr uint32_t c_MinBlackWithout = 1000;
		constexpr float c_MinOcclusionKeep = 0.9f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		auto postProcesses = scene.GetRegistry().view<PostProcessComponent>();
		const auto setOcclusion = [&](bool enabled)
		{
			for (const entt::entity handle : postProcesses)
				postProcesses.get<PostProcessComponent>(handle).AmbientOcclusion = enabled;
		};
		std::string text;
		struct View
		{
			std::string Name;
			SceneCamera Camera;
		};
		const View views[] = {
			{ "from 4 m", YardCarCamera(4.0f) },
			{ "from 6 m", YardCarCamera(6.0f) },
			{ "from the look-dev's camera", MakeCamera(glm::vec3(-3.5f, 1.7f, -9.5f), glm::vec3(2.5f, 1.0f, -0.5f), 55.0f, c_RoomSize) },
		};
		for (const View& view : views)
		{
			CAPTURE(view.Name);
			// Runs: the floor under the occlusion, no floor under the occlusion, the floor without the occlusion.
			const char* runNames[] = { "with the floor", "without it", "with the floor, no occlusion" };
			uint32_t black[3] = {};
			float darkest[3] = {};
			for (uint32_t run = 0; run < 3; run++)
			{
				setOcclusion(run != 2);
				const GapView gap = RenderGapView(scene, view.Camera, GlobalIlluminationLevel::High, true, run != 1);
				std::vector<float> open;
				std::vector<float> under;
				for (uint32_t y = 0; y < gap.Image.Height; y++)
				{
					for (uint32_t x = 0; x < gap.Image.Width; x++)
					{
						const std::optional<glm::vec3>& point = gap.Positions[static_cast<size_t>(y) * gap.Image.Width + x];
						if (!point || point->y > 0.02f || point->x < -4.6f || point->x > -1.4f)
							continue;
						const float value = gap.GetLuminance(x, y);
						if (point->z > -4.7f && point->z < -4.3f)
							open.push_back(value);
						const float depth = point->z + 4.0f;
						if (depth >= 0.02f && depth < 1.0f)
							under.push_back(value);
					}
				}
				REQUIRE(open.size() > 50);
				REQUIRE(under.size() > 100);
				const float openMedian = Median(open);
				REQUIRE(openMedian > 0.0f);
				for (const float value : under)
					black[run] += value < c_Black * openMedian ? 1u : 0u;
				// The darkest hundredth of the ground under the car, against the open ground's median.
				std::sort(under.begin(), under.end());
				darkest[run] = under[under.size() / 100] / openMedian;
				text += fmt::format("\n{} {}: {} of {} pixels under the car darker than {} of the open ground's {:.3g}, the darkest "
					"hundredth {:.4f} of it", view.Name, runNames[run], black[run], under.size(), c_Black, openMedian, darkest[run]);
			}
			CHECK(black[0] <= c_MaxBlack);
			// The probes the rays light in the gap leave no black there from 4 m without the floor either: it has nothing to do in
			// that view (1,525 and 1,974 pixels in the others).
			if (IsGIRaysRun() && &view == &views[0])
				CHECK(black[1] == 0);
			else
				CHECK(black[1] > c_MinBlackWithout);
			CHECK(darkest[0] >= c_MinOcclusionKeep * darkest[2]);
		}
		setOcclusion(true);
		MESSAGE(text);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("A point under the yard's car keeps its light as the camera walks up to the car")
	{
		// The never-black floor reads the probes about the point 2 m toward the viewer, but never past the camera: a camera near a
		// gap moves that point into the gap. The ground 0.2-0.3 m and 0.7-0.8 m under the car's near edge (High, every bounce,
		// settled, the gi view) seen from a camera 0.1 m up (low enough to see under the car's 0.15 m gap) at 0.5, 1, 2, 4 and
		// 6 m in front of the edge, its lens narrowing with the distance (30 degrees over the distance, at least 5) so the
		// grazing ground keeps rows of pixels, against the triangle tracer's light there. Measured: 0.25 m in 0.74, 0.53, 0.66,
		// 0.59 and 0.49 of the tracer's from 0.5 to 6 m (the largest over the smallest 1.51), 0.75 m in 0.95, 1.03, 1.05, 1.05
		// and 1.04 (1.10). The largest reading over the smallest stays within c_MaxSpread for each depth.
		constexpr float c_Distances[] = { 0.5f, 1.0f, 2.0f, 4.0f, 6.0f };
		constexpr float c_Depths[] = { 0.25f, 0.75f };
		// With rays the near views' probes in the gap read too bright ("A thin gap takes field light beyond the finest voxels"): the
		// largest 6.30 and 3.11 times the smallest.
		const float c_MaxSpread[] = { PerTracer(1.7f, 7.0f), PerTracer(1.25f, 3.5f) };
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildYard(scene, assets);
		float references[2] = {};
		{
			std::string error;
			const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
			INFO(error);
			REQUIRE(tracer.has_value());
			std::vector<TracePoint> points;
			for (const float depth : c_Depths)
			{
				for (const float x : { -3.5f, -3.0f, -2.5f })
					points.push_back({ { x, 0.0f, -4.0f + depth }, { 0.0f, 1.0f, 0.0f } });
			}
			const std::vector<glm::vec3> values = tracer->TraceAll(points, TriangleTracer::c_EveryBounce, 16384, 5);
			for (size_t index = 0; index < values.size(); index++)
				references[index / 3] += Luminance(values[index]) / 3.0f;
		}
		std::string text;
		float smallest[2] = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
		float largest[2] = {};
		for (const float distance : c_Distances)
		{
			CAPTURE(distance);
			const float lens = std::clamp(30.0f / distance, 5.0f, 30.0f);
			const SceneCamera camera = MakeCamera(glm::vec3(-3.0f, 0.1f, -4.0f - distance), glm::vec3(-3.0f, 0.0f, -3.5f), lens, c_RoomSize);
			const GapView gap = RenderGapView(scene, camera, GlobalIlluminationLevel::High);
			text += fmt::format("\nfrom {} m:", distance);
			for (size_t depth = 0; depth < 2; depth++)
			{
				std::vector<float> values;
				for (uint32_t y = 0; y < gap.Image.Height; y++)
				{
					for (uint32_t x = 0; x < gap.Image.Width; x++)
					{
						const std::optional<glm::vec3>& point = gap.Positions[static_cast<size_t>(y) * gap.Image.Width + x];
						if (point && point->y < 0.02f && std::abs(point->x + 3.0f) < 0.6f && std::abs(point->z + 4.0f - c_Depths[depth]) < 0.1f)
							values.push_back(gap.GetLuminance(x, y));
					}
				}
				REQUIRE(values.size() > 20);
				REQUIRE(references[depth] > 0.0f);
				const float ratio = Median(values) / references[depth];
				smallest[depth] = std::min(smallest[depth], ratio);
				largest[depth] = std::max(largest[depth], ratio);
				text += fmt::format(" {} m under the car {:.3f} of the tracer's {:.3g} nits ({} pixels);", c_Depths[depth], ratio, references[depth], values.size());
			}
		}
		MESSAGE(text);
		for (size_t depth = 0; depth < 2; depth++)
		{
			CAPTURE(c_Depths[depth]);
			REQUIRE(smallest[depth] > 0.0f);
			CHECK(largest[depth] / smallest[depth] <= c_MaxSpread[depth]);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

namespace
{
	// A scene's gi view with every bounce after `frames` frames (the same frames for each renderer: their fields are the same),
	// with the near probes or without them (Ultra or High: NearLevel): the view as the Cornell box's, where the near
	// probes' weight reaches 0 per axis from the center of their reach (Center, relative to the camera: level 0's window's), and
	// whether the gather read them.
	struct NearView
	{
		CornellView View;
		glm::vec3 Reach { 0.0f };
		glm::vec3 Center { 0.0f };
		bool Used = false;
	};

	// Ultra, whose layout is High's and the near probes, or High: the same field with the near probes or without.
	GlobalIlluminationLevel NearLevel(bool nearProbes)
	{
		return nearProbes ? GlobalIlluminationLevel::Ultra : GlobalIlluminationLevel::High;
	}

	NearView RenderNearView(Scene& scene, const SceneCamera& camera, bool nearProbes, uint32_t frames)
	{
		const SceneRendererSpecification specification = RoomSpecification(NearLevel(nearProbes), 1.0f);
		Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(specification);
		renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
		NearView nearView;
		CornellView& view = nearView.View;
		view.Camera = camera;
		for (uint32_t frame = 0; frame < frames; frame++)
			REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
		REQUIRE(renderer->GetStats().GlobalIlluminationSettled);
		REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), view.Image));
		REQUIRE(view.Image.Format == nvrhi::Format::RGBA16_FLOAT);
		view.Positions = ReadRelativePositions(*renderer, view.Camera);
		for (std::optional<glm::vec3>& position : view.Positions)
		{
			if (position)
				*position += view.Camera.Position;
		}
		view.Origin = view.Camera.Position + glm::vec3(renderer->GetGlobalIlluminationFieldConstants().FieldOrigin);
		view.Spacing = FirstSpacing(GlobalIlluminationLevel::High);
		nearView.Reach = glm::vec3(renderer->GetGlobalIlluminationFieldConstants().NearFade);
		nearView.Center = glm::vec3(0.0f, renderer->GetGlobalIlluminationFieldConstants().NearBias.z, 0.0f);
		nearView.Used = renderer->GetGlobalIlluminationFieldConstants().NearSize.w > 0.0f;
		renderer.reset();
		CollectReleases();
		return nearView;
	}

	// The room camera moved up and toward the window (to -9, 2.2, -3.5) so that the sun room's walls, its ceiling and its window
	// wall lie within the near probes' full weight, 1.6 m above the camera and 4.8 m across from the center of their reach
	// (GlobalIlluminationLayout::NearProbes): from the room camera the window wall (5.5 m off) and the ceiling (1.5 m above it)
	// lie in their fade, at about an eighth of their weight.
	SceneCamera NearRoomCamera()
	{
		return RoomCamera(glm::vec3(0.0f, 0.7f, 1.0f));
	}
}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationNear")
{
	TEST_CASE("Beyond the near probes' reach the light is cascade 0's, bit for bit")
	{
		// Ultra's near probes (GlobalIlluminationLayout::NearProbes) write only their own textures, and the gather blends them in
		// by a weight that is 0 beyond their reach (around voxel level 0's window's center, below the camera): there the Cornell
		// box's gi view (its back wall 7.35 m from the camera, its ceiling 3.3 m above it) is High's to the bit, and within it they
		// change the light.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		const SceneCamera camera = CornellCamera(static_cast<float>(c_RoomSize.x) / static_cast<float>(c_RoomSize.y));
		const NearView nearWith = RenderNearView(scene, camera, true, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 8);
		const NearView nearWithout = RenderNearView(scene, camera, false, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 8);
		CHECK(nearWith.Used);
		CHECK_FALSE(nearWithout.Used);
		const CornellView& with = nearWith.View;
		const CornellView& without = nearWithout.View;
		const glm::vec3 reach = nearWith.Reach;
		REQUIRE(reach.x > 0.0f);
		uint32_t beyond = 0;
		uint32_t beyondDiffering = 0;
		uint32_t within = 0;
		uint32_t withinDiffering = 0;
		for (uint32_t y = 0; y < with.Image.Height; y++)
		{
			for (uint32_t x = 0; x < with.Image.Width; x++)
			{
				const std::optional<glm::vec3>& position = with.Positions[static_cast<size_t>(y) * with.Image.Width + x];
				if (!position)
					continue;
				const glm::vec3 relative = glm::abs(*position - camera.Position - nearWith.Center);
				const size_t offset = (static_cast<size_t>(y) * with.Image.Width + x) * 4 * sizeof(uint16_t);
				const bool differs = std::memcmp(with.Image.Pixels.data() + offset, without.Image.Pixels.data() + offset, 4 * sizeof(uint16_t)) != 0;
				// A margin of a centimetre around the edge of their reach: positions from depth are not exact.
				if (relative.x >= reach.x + 0.01f || relative.y >= reach.y + 0.01f || relative.z >= reach.z + 0.01f)
				{
					beyond++;
					beyondDiffering += differs ? 1 : 0;
				}
				else if (relative.x < reach.x - 1.0f && relative.y < reach.y - 1.0f && relative.z < reach.z - 1.0f)
				{
					within++;
					withinDiffering += differs ? 1 : 0;
				}
			}
		}
		MESSAGE("beyond their reach " << beyondDiffering << " of " << beyond << " pixels differ, within it " << withinDiffering << " of " << within);
		CHECK(beyond > 50000);
		CHECK(beyondDiffering == 0);
		CHECK(within > 50000);
		CHECK(withinDiffering > within / 2);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The near probes take the blotches off the sun room's walls")
	{
		// The sun room's walls, ceiling and window wall (all within the near probes' full weight: NearRoomCamera) in the gi view,
		// settled: each
		// region's light against a quadratic fit over it (QuadraticResidual), the regions' mean, over 8 frames after 32 more (as
		// "The field's history takes the blotches away"). Cascade 0's probes, 0.5 m apart, leave clouds and patches a spacing
		// wide that no history removes (their places and the gather's weights); the near probes, 0.25 m apart and continued by
		// parents twice as fine, leave at most c_Gain of them (measured: 1.83% against 2.53%, Ultra against High).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		constexpr uint32_t c_LaterFrames = 32;
		constexpr float c_Bound = 0.02f;
		// Ultra's residual at most this share of High's (measured 0.72; with rays 0.64: 1.16% against 1.82%)
		constexpr float c_Gain = 0.8f;
		SceneTestAssets assets;
		Scene scene;
		BuildSunRoom(scene, assets, DefaultRoom());
		const SceneCamera camera = NearRoomCamera();
		// The east wall, the west wall, the ceiling and the window wall left and right of the window.
		const std::vector<glm::vec4> regions = { { 0.03f, 0.35f, 0.2f, 0.7f }, { 0.8f, 0.4f, 0.97f, 0.7f }, { 0.3f, 0.03f, 0.7f, 0.2f },
			{ 0.26f, 0.38f, 0.4f, 0.7f }, { 0.62f, 0.38f, 0.72f, 0.62f } };
		std::array<float, 2> largest = {};
		for (const bool nearProbes : { true, false })
		{
			CAPTURE(nearProbes);
			const SceneRendererSpecification specification = RoomSpecification(NearLevel(nearProbes), 1.0f);
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(specification);
			renderer->SetViewportSize(c_RoomSize.x, c_RoomSize.y);
			uint32_t firstSettled = 0;
			std::vector<float> residuals;
			for (uint32_t frame = 1; frame <= RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + c_LaterFrames + 8 && residuals.size() < 8; frame++)
			{
				REQUIRE(RenderGIFrame(*renderer, scene, camera, GIViewOptions()));
				if (renderer->GetStats().GlobalIlluminationSettled && firstSettled == 0)
					firstSettled = frame;
				if (firstSettled == 0 || frame < firstSettled + c_LaterFrames)
					continue;
				ReadbackImage image;
				REQUIRE(Renderer::ReadTexture(renderer->GetHDRTexture(), image));
				float sum = 0.0f;
				for (const glm::vec4& region : regions)
					sum += QuadraticResidual(image, region);
				residuals.push_back(sum / static_cast<float>(regions.size()));
			}
			REQUIRE(residuals.size() == 8);
			largest[nearProbes ? 0 : 1] = *std::max_element(residuals.begin(), residuals.end());
			MESSAGE(std::string(nearProbes ? "with" : "without") << " the near probes: the regions' mean residual " << 100.0f * *std::min_element(residuals.begin(),
				residuals.end()) << "% to " << 100.0f * largest[nearProbes ? 0 : 1] << "% over 8 frames");
			renderer.reset();
			CollectReleases();
		}
		CHECK(largest[0] <= c_Bound);
		CHECK(largest[0] <= c_Gain * largest[1]);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The near probes follow the one-bounce reference into the sun room's corners")
	{
		// One bounce, settled, from NearRoomCamera: the light on the walls, the ceiling and the floor along lines running into the
		// window wall's corners (and on the window wall into the side walls' corners), 0.05 m to 1 m from them, against
		// SunRoomReference (exact). Reported per line with and without the near probes (Ultra and High); the near probes' mean
		// error in log2 over the lines stays within c_Gain of the error without them and below c_Bound (measured: 0.187 against
		// 0.395).
		// With rays High's own error is 0.226, and the near probes' the march's 0.186.
		const double c_Gain = PerTracer(0.55, 0.93);
		constexpr double c_Bound = 0.21;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		const SunRoomOptions room = DefaultRoom();
		struct Line
		{
			const char* Name;
			glm::vec3 Corner;
			glm::vec3 Away;
			glm::vec3 Normal;
		};
		const std::vector<Line> lines = {
			{ "east wall into the window wall", { -7.0f, 1.5f, 1.0f }, { 0.0f, 0.0f, -1.0f }, { -1.0f, 0.0f, 0.0f } },
			{ "west wall into the window wall", { -13.0f, 1.5f, 1.0f }, { 0.0f, 0.0f, -1.0f }, { 1.0f, 0.0f, 0.0f } },
			{ "window wall into the west wall", { -13.0f, 1.5f, 1.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f } },
			{ "window wall into the east wall", { -7.0f, 1.5f, 1.0f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f } },
			{ "ceiling into the window wall", { -10.0f, 3.0f, 1.0f }, { 0.0f, 0.0f, -1.0f }, { 0.0f, -1.0f, 0.0f } },
			{ "window wall into the ceiling", { -11.5f, 3.0f, 1.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, -1.0f } },
			{ "east wall into the ceiling", { -7.0f, 3.0f, -1.0f }, { 0.0f, -1.0f, 0.0f }, { -1.0f, 0.0f, 0.0f } },
			{ "west wall into the floor", { -13.0f, 0.1f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f } },
		};
		const std::array<float, 9> distances = { 0.05f, 0.1f, 0.15f, 0.2f, 0.3f, 0.4f, 0.5f, 0.7f, 1.0f };
		std::vector<RoomPoint> points;
		for (const Line& line : lines)
		{
			for (const float distance : distances)
				points.push_back({ fmt::format("{} {:.2f} m", line.Name, distance), line.Corner + line.Away * distance, line.Normal });
		}
		const std::vector<glm::vec3> references = References(room, points);
		std::array<std::vector<glm::vec3>, 2> measured;
		for (const bool nearProbes : { true, false })
		{
			const SceneRendererSpecification specification = RoomSpecification(NearLevel(nearProbes), 0.0f);
			RoomRender render(room, c_RoomSize, specification);
			measured[nearProbes ? 0 : 1] = render.Measure(NearRoomCamera(), points, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 8);
		}
		CollectReleases();
		std::array<double, 2> error = {};
		std::string table = "the sun room's lines into its corners, one bounce: reference, with the near probes, without (log2 errors)";
		for (size_t index = 0; index < points.size(); index++)
		{
			const float reference = std::max(Luminance(references[index]), 1e-6f);
			const float with = std::max(Luminance(measured[0][index]), 1e-6f);
			const float without = std::max(Luminance(measured[1][index]), 1e-6f);
			const double withError = std::log2(static_cast<double>(with) / reference);
			const double withoutError = std::log2(static_cast<double>(without) / reference);
			error[0] += std::abs(withError);
			error[1] += std::abs(withoutError);
			table += fmt::format("\n  {:<44} {:9.3f} {:9.3f} ({:+.3f}) {:9.3f} ({:+.3f})", points[index].Name, reference, with, withError, without, withoutError);
		}
		error[0] /= static_cast<double>(points.size());
		error[1] /= static_cast<double>(points.size());
		table += fmt::format("\n  mean |log2 error|: with {:.4f}, without {:.4f}", error[0], error[1]);
		MESSAGE(table);
		CHECK(error[0] <= c_Gain * error[1]);
		CHECK(error[0] <= c_Bound);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The near probes draw no dark line along the sun room's concave corners")
	{
		// Probes half as far apart with the gather's biases in their spacings put the lookup and visibility points of a point
		// 0.1-0.2 m off a junction inside the perpendicular face's voxels, and a dark line ran along every concave corner. The
		// biases are in voxels (as many meters as cascade 0's): where the window wall meets the side walls, the ceiling and the
		// floor, and the side walls the ceiling and the floor (every bounce, settled), no point within c_Reach of the junction is
		// darker than c_MinRatio of the point a voxel (0.1 m) farther from it (as the Cornell box's far corners, which check Ultra
		// too). Without the near probes (High) is measured and reported. Measured: 0.627 at the darkest (the ceiling by the window
		// wall; High 0.522).
		constexpr float c_MinRatio = 0.56f;
		constexpr float c_Reach = 0.2f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		// The room's inside: x -13 to -7, y 0.1 to 3, z -5 to 1 (the window wall). See "The Cornell box's far corners darken
		// smoothly" for the fields.
		struct Junction
		{
			const char* Name = "";
			int FaceAxis = 0;
			float FaceValue = 0.0f;
			int AwayAxis = 0;
			float AwayStart = 0.0f;
			float AwaySign = 1.0f;
			int AlongAxis = 0;
			float AlongMinimum = 0.0f;
			float AlongMaximum = 0.0f;
		};
		const std::vector<Junction> junctions = {
			{ "window wall by the west wall", 2, 1.0f, 0, -13.0f, 1.0f, 1, 0.4f, 2.7f },
			{ "west wall by the window wall", 0, -13.0f, 2, 1.0f, -1.0f, 1, 0.4f, 2.7f },
			{ "window wall by the east wall", 2, 1.0f, 0, -7.0f, -1.0f, 1, 0.4f, 2.7f },
			{ "east wall by the window wall", 0, -7.0f, 2, 1.0f, -1.0f, 1, 0.4f, 2.7f },
			{ "window wall by the ceiling", 2, 1.0f, 1, 3.0f, -1.0f, 0, -12.7f, -7.3f },
			{ "ceiling by the window wall", 1, 3.0f, 2, 1.0f, -1.0f, 0, -12.7f, -7.3f },
			{ "window wall by the floor", 2, 1.0f, 1, 0.1f, 1.0f, 0, -12.7f, -7.3f },
			{ "west wall by the ceiling", 0, -13.0f, 1, 3.0f, -1.0f, 2, -3.0f, 0.7f },
			{ "ceiling by the west wall", 1, 3.0f, 0, -13.0f, 1.0f, 2, -3.0f, 0.7f },
			{ "east wall by the ceiling", 0, -7.0f, 1, 3.0f, -1.0f, 2, -3.0f, 0.7f },
			{ "ceiling by the east wall", 1, 3.0f, 0, -7.0f, -1.0f, 2, -3.0f, 0.7f },
			{ "west wall by the floor", 0, -13.0f, 1, 0.1f, 1.0f, 2, -3.0f, 0.7f },
			{ "east wall by the floor", 0, -7.0f, 1, 0.1f, 1.0f, 2, -3.0f, 0.7f },
		};
		SceneTestAssets assets;
		Scene scene;
		BuildSunRoom(scene, assets, DefaultRoom());
		const SceneCamera camera = NearRoomCamera();
		for (const bool nearProbes : { true, false })
		{
			CAPTURE(nearProbes);
			const CornellView view = RenderNearView(scene, camera, nearProbes, RenderData::GetGIMaxSettleFrames(IsGIRaysRun()) + 8).View;
			for (const Junction& junction : junctions)
			{
				INFO(std::string(junction.Name));
				const auto pointAt = [&](float away, float along)
				{
					glm::vec3 point(0.0f);
					point[junction.FaceAxis] = junction.FaceValue;
					point[junction.AwayAxis] = junction.AwayStart + junction.AwaySign * away;
					point[junction.AlongAxis] = along;
					return point;
				};
				float lowest = std::numeric_limits<float>::max();
				glm::vec3 lowestAt(0.0f);
				uint32_t measured = 0;
				for (float along = junction.AlongMinimum; along <= junction.AlongMaximum; along += 0.025f)
				{
					for (float away = 0.01f; away <= c_Reach; away += 0.01f)
					{
						const std::optional<float> value = view.Read(pointAt(away, along));
						const std::optional<float> farther = view.Read(pointAt(away + 0.1f, along));
						if (!value || !farther || *farther <= 0.0f)
							continue;
						measured++;
						const float ratio = *value / *farther;
						if (ratio < lowest)
						{
							lowest = ratio;
							lowestAt = pointAt(away, along);
						}
					}
				}
				MESSAGE(std::string(nearProbes ? "with" : "without") << " the near probes, " << std::string(junction.Name) << ": " << measured
					<< " points, the darkest against the point 0.1 m farther from the corner " << lowest << " of it, at (" << lowestAt.x << ", "
					<< lowestAt.y << ", " << lowestAt.z << ")");
				CHECK(measured > 200);
				if (nearProbes)
					CHECK(lowest >= c_MinRatio);
			}
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}

// The triangle tracer (TriangleTracer.h), the reference for scenes no analytic reference covers, checked against the two
// analytic ones: the Cornell box (TraceCornellReference, every bounce) and the sun room (SunRoomReference, one bounce).
TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationReference")
{
	TEST_CASE("The triangle tracer agrees with the Cornell box's path-traced reference")
	{
		// The same scene built from meshes (BuildCornellBox: the box's slabs, the turned tall box, the built-in sphere's triangles
		// and the emissive panel) against the analytic scene, every bounce, at every 24th point of the Cornell grid with 20,000
		// paths each: within their noise. Neither aims at the small panel (paths find it by chance), so a point's ratio scatters by
		// about 8% (both noisy): the mean ratio within c_MeanTolerance of 1, the ratios' root mean square difference from 1 within
		// c_RootMeanSquareTolerance and every point within c_PointTolerance (the sphere's facets move its surface by up to 1.5 cm).
		constexpr float c_MeanTolerance = 0.02f;
		constexpr float c_RootMeanSquareTolerance = 0.1f;
		constexpr float c_PointTolerance = 0.3f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		BuildCornellBox(scene, assets);
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		INFO(error);
		REQUIRE(tracer.has_value());
		std::vector<TracePoint> points;
		const std::vector<CornellGridPoint> grid = GetCornellGrid();
		for (size_t index = 0; index < grid.size(); index += 24)
			points.push_back({ grid[index].Point, grid[index].Normal });
		const std::vector<glm::vec3> traced = tracer->TraceAll(points, TriangleTracer::c_EveryBounce, 20000, 7);
		std::vector<float> analytic(points.size());
		ParallelFor(points.size(), [&](size_t index) { analytic[index] = TraceCornellReference(points[index].Point, points[index].Normal, 20000, 1001 + index); });
		double sum = 0.0;
		double squares = 0.0;
		float largest = 0.0f;
		std::string text;
		for (size_t index = 0; index < points.size(); index++)
		{
			REQUIRE(analytic[index] > 0.0f);
			const float ratio = Luminance(traced[index]) / analytic[index];
			sum += ratio;
			squares += static_cast<double>(ratio - 1.0f) * static_cast<double>(ratio - 1.0f);
			largest = std::max(largest, std::abs(ratio - 1.0f));
			if (std::abs(ratio - 1.0f) > 0.15f)
			{
				const glm::vec3& point = points[index].Point;
				text += fmt::format("\n  ({:.2f}, {:.2f}, {:.2f}): {:.2f} against {:.2f}", point.x, point.y, point.z, Luminance(traced[index]), analytic[index]);
			}
		}
		const float mean = static_cast<float>(sum / static_cast<double>(points.size()));
		const float rootMeanSquare = static_cast<float>(std::sqrt(squares / static_cast<double>(points.size())));
		MESSAGE(points.size() << " points of " << tracer->GetTriangleCount() << " triangles: the mean ratio " << mean << ", root mean square difference "
			<< rootMeanSquare << ", the largest " << largest << text);
		CHECK(points.size() >= 60);
		CHECK(std::abs(mean - 1.0f) <= c_MeanTolerance);
		CHECK(rootMeanSquare <= c_RootMeanSquareTolerance);
		CHECK(largest <= c_PointTolerance);
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The triangle tracer agrees with the sun room's one-bounce reference")
	{
		// The sun room (BuildSunRoom's boxes and ground, the default room's sun) with one bounce, at its wall, ceiling and floor
		// points, 20,000 paths each, against SunRoomReference's stratified integral at 512 x 512 directions (its 128 x 128 miss the
		// window's thin sunlit reveals some floor points see): the mean ratio within c_MeanTolerance of 1 and every point within
		// c_PointTolerance where the reference passes c_DimLimit nits. The floor's points away from the patch see only slivers of the
		// sunlit reveals (a few nits from a ten-thousandth of their view, which 20,000 paths find a few times or not at all): there
		// within c_DimTolerance nits, half a percent of the walls'. The ground the window shows and the sunlit patch are the light
		// here, so this checks the tracer's sun, its shadows and its one-bounce cut.
		constexpr float c_MeanTolerance = 0.02f;
		constexpr float c_PointTolerance = 0.08f;
		constexpr float c_DimLimit = 20.0f;
		constexpr float c_DimTolerance = 3.0f;
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		SceneTestAssets assets;
		Scene scene;
		const SunRoomOptions room = DefaultRoom();
		BuildSunRoom(scene, assets, room);
		std::string error;
		const std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		INFO(error);
		REQUIRE(tracer.has_value());
		std::vector<RoomPoint> roomPoints = GetWallPoints();
		for (const RoomPoint& point : GetFloorPoints())
			roomPoints.push_back(point);
		std::vector<TracePoint> points;
		for (const RoomPoint& point : roomPoints)
			points.push_back({ point.Point, point.Normal });
		const std::vector<glm::vec3> traced = tracer->TraceAll(points, 1, 20000, 11);
		std::vector<float> references(points.size());
		ParallelFor(points.size(), [&](size_t index) { references[index] = Luminance(SunRoomReference(room, points[index].Point, points[index].Normal, 512)); });
		double sum = 0.0;
		float largest = 0.0f;
		size_t compared = 0;
		std::string text;
		for (size_t index = 0; index < points.size(); index++)
		{
			const float value = Luminance(traced[index]);
			text += fmt::format("\n  {} ({:.1f}, {:.1f}, {:.1f}): {:.2f} against {:.2f}", roomPoints[index].Name, points[index].Point.x, points[index].Point.y,
				points[index].Point.z, value, references[index]);
			CAPTURE(roomPoints[index].Name);
			if (references[index] < c_DimLimit)
			{
				CHECK(std::abs(value - references[index]) <= c_DimTolerance);
				continue;
			}
			const float ratio = value / references[index];
			sum += ratio;
			largest = std::max(largest, std::abs(ratio - 1.0f));
			compared++;
		}
		REQUIRE(compared >= 10);
		const float mean = static_cast<float>(sum / static_cast<double>(compared));
		MESSAGE(compared << " of " << points.size() << " points over " << c_DimLimit << " nits: the mean ratio " << mean << ", the largest difference " << largest << text);
		CHECK(std::abs(mean - 1.0f) <= c_MeanTolerance);
		CHECK(largest <= c_PointTolerance);
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
