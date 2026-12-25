#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/ProbeBake.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneRenderData.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace Strata;

namespace
{

	// A closed room lit through one window, for its light by place: a box about the origin (meters, half extents), the window in
	// its +X wall and brighter than the walls.
	constexpr glm::vec3 c_LitRoom { 4.0f, 1.5f, 3.0f };

	glm::vec3 LitRoomRadiance(const glm::vec3& onBox)
	{
		const bool window = onBox.x > c_LitRoom.x - 1e-3f && std::abs(onBox.y - 0.2f) < 0.6f && std::abs(onBox.z + 0.5f) < 1.0f;
		return window ? glm::vec3(30.0f) : glm::vec3(onBox.y < -c_LitRoom.y + 1e-3f ? 0.3f : 0.5f);
	}

	// Where a direction from the origin leaves the room.
	glm::vec3 LeaveLitRoom(const glm::vec3& direction)
	{
		const glm::vec3 reach = c_LitRoom / glm::max(glm::abs(direction), glm::vec3(1e-6f));
		return direction * std::min(reach.x, std::min(reach.y, reach.z));
	}

	// The irradiance over pi at a point of the room facing `normal`, summed over patches of its faces 5 cm across: the closed form
	// ComputeRoomLight is checked with, which knows nothing of the views.
	float LitRoomIrradiance(const glm::vec3& point, const glm::vec3& normal)
	{
		constexpr float c_Patch = 0.05f;
		double sum = 0.0;
		for (int axis = 0; axis < 3; axis++)
		{
			const int first = (axis + 1) % 3;
			const int second = (axis + 2) % 3;
			const int firstCount = static_cast<int>(std::lround(2.0f * c_LitRoom[first] / c_Patch));
			const int secondCount = static_cast<int>(std::lround(2.0f * c_LitRoom[second] / c_Patch));
			for (const float side : { -1.0f, 1.0f })
			{
				for (int i = 0; i < firstCount; i++)
				{
					for (int j = 0; j < secondCount; j++)
					{
						glm::vec3 patch(0.0f);
						patch[axis] = side * c_LitRoom[axis];
						patch[first] = -c_LitRoom[first] + (static_cast<float>(i) + 0.5f) * c_Patch;
						patch[second] = -c_LitRoom[second] + (static_cast<float>(j) + 0.5f) * c_Patch;
						const glm::vec3 toPatch = patch - point;
						const float squared = glm::dot(toPatch, toPatch);
						const float cosine = glm::dot(toPatch, normal);
						if (cosine > 0.0f)
							sum += static_cast<double>(LitRoomRadiance(patch).g * cosine * toPatch[axis] * side * c_Patch * c_Patch / (squared * squared));
					}
				}
			}
		}
		return static_cast<float>(sum / glm::pi<double>());
	}

	// The views of a probe in the middle of a room turned by `turn`: radiance(direction) and whether it is the sky, and sky(direction)
	// for the open sky's, for directions in the room's frame and the world.
	template<typename TRadiance, typename TOpen, typename TSky>
	ProbeBake::RoomViews MakeRoomViews(const glm::quat& turn, const TRadiance& radiance, const TOpen& open, const TSky& sky)
	{
		ProbeBake::RoomViews views;
		constexpr size_t c_Texels = static_cast<size_t>(ProbeBake::c_FaceSize) * ProbeBake::c_FaceSize;
		for (uint32_t face = 0; face < 6; face++)
		{
			const SceneCamera camera = ProbeBake::GetFaceCamera(glm::vec3(0.0f), face);
			const glm::mat4 inverse = glm::inverse(camera.Projection * camera.View);
			views.Radiance[face].resize(c_Texels * 3);
			views.Depth[face].resize(c_Texels);
			views.Sky[face].resize(c_Texels * 3);
			for (size_t texel = 0; texel < c_Texels; texel++)
			{
				const float ndcX = (static_cast<float>(texel % ProbeBake::c_FaceSize) + 0.5f) / ProbeBake::c_FaceSize * 2.0f - 1.0f;
				const float ndcY = 1.0f - (static_cast<float>(texel / ProbeBake::c_FaceSize) + 0.5f) / ProbeBake::c_FaceSize * 2.0f;
				const glm::vec4 nearPoint = inverse * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
				const glm::vec3 world = glm::normalize(glm::vec3(nearPoint) / nearPoint.w);
				const glm::vec3 local = glm::conjugate(turn) * world;
				const bool shown = open(local);
				const glm::vec3 outside = sky(world);
				const glm::vec3 seen = shown ? outside : radiance(local);
				views.Depth[face][texel] = shown ? 0.0f : 0.01f;
				for (size_t channel = 0; channel < 3; channel++)
				{
					views.Radiance[face][texel * 3 + channel] = seen[static_cast<int>(channel)];
					views.Sky[face][texel * 3 + channel] = outside[static_cast<int>(channel)];
				}
			}
		}
		return views;
	}

	ReflectionProbeBox MakeRoomBox(const glm::quat& turn, const glm::vec3& extents)
	{
		ReflectionProbeBox box;
		for (int axis = 0; axis < 3; axis++)
		{
			glm::vec3 unit(0.0f);
			unit[axis] = 1.0f;
			box.Axes[axis] = turn * unit;
		}
		box.Extents = extents;
		return box;
	}

	// A light by place at a point of its grid (the last layer: the center) for a direction (+X, -X, +Y, -Y, +Z, -Z).
	float ReadRoomLight(const std::vector<float>& image, const glm::uvec3& cell, uint32_t axis)
	{
		const glm::uvec3 grid = RenderData::c_RoomLightGrid;
		return image[((static_cast<size_t>(cell.z) * grid.y + cell.y) * RenderData::c_RoomLightWidth + axis * grid.x + cell.x) * 3 + 1];
	}

}

TEST_SUITE("Editor.ProbeBake")
{
	TEST_CASE("A room's light by place is the closed form's: every wall takes the light of where it stands")
	{
		const auto open = [](const glm::vec3&) { return false; };
		const auto black = [](const glm::vec3&) { return glm::vec3(0.0f); };
		const glm::uvec3 grid = RenderData::c_RoomLightGrid;
		for (const float yaw : { 0.0f, 35.0f })
		{
			CAPTURE(yaw);
			const glm::quat turn = glm::angleAxis(glm::radians(yaw), glm::vec3(0.0f, 1.0f, 0.0f));
			const ReflectionProbeBox box = MakeRoomBox(turn, c_LitRoom);
			// The white furnace: a room of one brightness gives every place that brightness, times the scale.
			const std::vector<float> furnace = ProbeBake::ComputeRoomLight(MakeRoomViews(turn, [](const glm::vec3&) { return glm::vec3(0.5f); }, open, black), box, 4.0f);
			REQUIRE(furnace.size() == static_cast<size_t>(RenderData::c_RoomLightWidth) * RenderData::c_RoomLightHeight * 3);
			const auto [least, most] = std::minmax_element(furnace.begin(), furnace.end());
			CHECK(*least == doctest::Approx(2.0f).epsilon(0.001));
			CHECK(*most == doctest::Approx(2.0f).epsilon(0.001));

			const std::vector<float> image = ProbeBake::ComputeRoomLight(
				MakeRoomViews(turn, [](const glm::vec3& direction) { return LitRoomRadiance(LeaveLitRoom(direction)); }, open, black), box, 1.0f);
			float largestMiddleError = 0.0f;
			struct Place
			{
				glm::uvec3 Cell;
				uint32_t Axis;
			};
			for (const Place& place : { Place { { 0, 4, 7 }, 0 }, Place { { 0, 6, 14 }, 0 }, Place { { 15, 4, 13 }, 1 }, Place { { 9, 4, 15 }, 5 },
				Place { { 3, 4, 0 }, 4 }, Place { { 11, 0, 6 }, 2 }, Place { { 2, 0, 8 }, 2 }, Place { { 8, 7, 8 }, 3 } })
			{
				const glm::vec3 point = ((glm::vec3(place.Cell) + 0.5f) / glm::vec3(grid) * 2.0f - 1.0f) * c_LitRoom;
				glm::vec3 normal(0.0f);
				normal[static_cast<int>(place.Axis / 2)] = place.Axis % 2 == 0 ? 1.0f : -1.0f;
				CAPTURE(point);
				CAPTURE(normal);
				const float expected = LitRoomIrradiance(point, normal);
				CHECK(ReadRoomLight(image, place.Cell, place.Axis) == doctest::Approx(expected).epsilon(0.06).scale(0.0));
				const float middle = ReadRoomLight(image, glm::uvec3(0, 0, grid.z), place.Axis);
				CHECK(middle == doctest::Approx(LitRoomIrradiance(glm::vec3(0.0f), normal)).epsilon(0.03).scale(0.0));
				largestMiddleError = std::max(largestMiddleError, std::max(middle / expected, expected / middle));
			}
			CHECK(largestMiddleError > 2.0f); // What the light by place corrects
		}
	}

	TEST_CASE("Through a room's opening each place sees the sky in its own direction, dimmed as the opening dims it")
	{
		// A cube open at its whole +X side, black inside. Outside, the sky glows above the horizon and is dim below it, where
		// the ground's estimate (brighter) stands: the floor sees the upper sky through the opening, the ceiling the ground. Placed on the
		// opening as the middle sees it, the sky's light fell on both alike.
		const glm::vec3 extents(2.0f);
		const auto isOpen = [](const glm::vec3& direction) { return direction.x > std::max(std::abs(direction.y), std::abs(direction.z)); };
		const auto black = [](const glm::vec3&) { return glm::vec3(0.0f); };
		const auto sky = [](const glm::vec3& direction) { return glm::vec3(direction.y > 0.0f ? 10.0f : 1.0f); };
		const glm::quat turn = glm::identity<glm::quat>();
		const ReflectionProbeBox box = MakeRoomBox(turn, extents);
		ProbeBake::RoomViews views = MakeRoomViews(turn, black, isOpen, sky);
		const std::vector<float> image = ProbeBake::ComputeRoomLight(views, box, 1.0f);
		const auto gather = [&](const glm::vec3& point, const glm::vec3& normal)
		{
			// The closed form: over the opening's patches, the sky or the lit ground (0.2 of the sky's light on it) by direction.
			constexpr int c_Across = 200;
			double sum = 0.0;
			for (int i = 0; i < c_Across; i++)
			{
				for (int j = 0; j < c_Across; j++)
				{
					const glm::vec3 patch(extents.x, ((static_cast<float>(i) + 0.5f) / c_Across * 2.0f - 1.0f) * extents.y,
						((static_cast<float>(j) + 0.5f) / c_Across * 2.0f - 1.0f) * extents.z);
					const glm::vec3 toPatch = patch - point;
					const float squared = glm::dot(toPatch, toPatch);
					const float cosine = glm::dot(toPatch, normal);
					const float radiance = toPatch.y > 0.0f ? 10.0f : 2.0f;
					if (cosine > 0.0f)
						sum += static_cast<double>(radiance * cosine * toPatch.x * (2.0f * extents.y / c_Across) * (2.0f * extents.z / c_Across) / (squared * squared));
				}
			}
			return static_cast<float>(sum / glm::pi<double>());
		};
		const glm::uvec3 grid = RenderData::c_RoomLightGrid;
		const auto getPoint = [&](const glm::uvec3& cell) { return ((glm::vec3(cell) + 0.5f) / glm::vec3(grid) * 2.0f - 1.0f) * extents; };
		const glm::uvec3 floorCell(8, 0, 7);
		const glm::uvec3 ceilingCell(8, 7, 7);
		const glm::uvec3 wallCell(0, 4, 7);
		const float floorLight = ReadRoomLight(image, floorCell, 2);
		const float ceilingLight = ReadRoomLight(image, ceilingCell, 3);
		CHECK(floorLight == doctest::Approx(gather(getPoint(floorCell), glm::vec3(0.0f, 1.0f, 0.0f))).epsilon(0.08).scale(0.0));
		CHECK(ceilingLight == doctest::Approx(gather(getPoint(ceilingCell), glm::vec3(0.0f, -1.0f, 0.0f))).epsilon(0.08).scale(0.0));
		CHECK(ReadRoomLight(image, wallCell, 0) == doctest::Approx(gather(getPoint(wallCell), glm::vec3(1.0f, 0.0f, 0.0f))).epsilon(0.08).scale(0.0));
		CHECK(floorLight > 3.0f * ceilingLight);

		// Half the light through (tinted glass, haze): half of it everywhere. A texel that is no number counts as black.
		for (std::vector<float>& face : views.Radiance)
		{
			for (float& value : face)
				value *= 0.5f;
		}
		views.Radiance[3][0] = std::numeric_limits<float>::quiet_NaN();
		const std::vector<float> dimmed = ProbeBake::ComputeRoomLight(views, box, 1.0f);
		CHECK(ReadRoomLight(dimmed, floorCell, 2) == doctest::Approx(0.5f * floorLight).epsilon(0.02).scale(0.0));
		CHECK(std::all_of(dimmed.begin(), dimmed.end(), [](float value) { return std::isfinite(value) && value >= 0.0f; }));
	}

	TEST_CASE("The sky a room's openings show is the scene's lights and fog, the active ones, without what stands in it")
	{
		Scene scene("Room");
		Entity sky = scene.CreateEntity("Sky");
		sky.AddComponent<SkyLightComponent>().Intensity = 3.0f;
		Entity off = scene.CreateEntity("Off");
		off.AddComponent<SkyLightComponent>().Intensity = 7.0f;
		off.AddComponent<InactiveComponent>();
		Entity pivot = scene.CreateEntity("Pivot");
		pivot.GetComponent<TransformComponent>().Rotation = glm::angleAxis(1.0f, glm::vec3(0.0f, 1.0f, 0.0f));
		pivot.MarkModified<TransformComponent>();
		Entity sun = scene.CreateEntity("Sun");
		sun.AddComponent<DirectionalLightComponent>().CastShadows = true;
		REQUIRE(scene.SetParent(sun, pivot, false));
		scene.CreateEntity("Fog").AddComponent<HeightFogComponent>();
		scene.CreateEntity("Wall").AddComponent<MeshRendererComponent>();
		scene.CreateEntity("Probe").AddComponent<ReflectionProbeComponent>();
		scene.UpdateWorldTransforms();
		const Ref<Scene> open = ProbeBake::CreateSkyScene(scene);
		auto skies = open->GetRegistry().view<SkyLightComponent>();
		REQUIRE(skies.size() == 1);
		CHECK(skies.get<SkyLightComponent>(skies.front()).Intensity == 3.0f);
		auto suns = open->GetRegistry().view<DirectionalLightComponent>();
		REQUIRE(suns.size() == 1);
		CHECK_FALSE(suns.get<DirectionalLightComponent>(suns.front()).CastShadows);
		const glm::vec3 shining = glm::vec3(open->GetWorldTransform(Entity(suns.front(), open.get())) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
		const glm::vec3 original = glm::vec3(scene.GetWorldTransform(sun) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
		CHECK(glm::length(shining - original) < 1e-5f);
		CHECK(open->GetRegistry().view<HeightFogComponent>().size() == 1);
		CHECK(open->GetRegistry().view<MeshRendererComponent>().size() == 0);
		CHECK(open->GetRegistry().view<ReflectionProbeComponent>().size() == 0);
	}

	TEST_CASE("The six face views put together give every direction of the equirectangular capture its own view")
	{
		// Each face's texels hold the direction its camera sees through them (unprojected with the face's own matrices, as the
		// renderer draws them); the assembled image's texels must then hold their own directions (Include/IBL.slang's mapping).
		const glm::vec3 position(3.0f, -2.0f, 7.0f);
		std::array<std::vector<float>, 6> faces;
		for (uint32_t face = 0; face < 6; face++)
		{
			const SceneCamera camera = ProbeBake::GetFaceCamera(position, face);
			CHECK(camera.Position == position);
			CHECK(camera.VerticalFOV == doctest::Approx(glm::half_pi<float>()));
			const glm::mat4 inverse = glm::inverse(camera.Projection * camera.View);
			faces[face].resize(static_cast<size_t>(ProbeBake::c_FaceSize) * ProbeBake::c_FaceSize * 3);
			for (uint32_t y = 0; y < ProbeBake::c_FaceSize; y++)
			{
				for (uint32_t x = 0; x < ProbeBake::c_FaceSize; x++)
				{
					// Pixel centers; the framebuffer's origin is its top-left corner, NDC +Y up, reversed-Z (1 near).
					const float ndcX = (static_cast<float>(x) + 0.5f) / ProbeBake::c_FaceSize * 2.0f - 1.0f;
					const float ndcY = 1.0f - (static_cast<float>(y) + 0.5f) / ProbeBake::c_FaceSize * 2.0f;
					const glm::vec4 nearPoint = inverse * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
					const glm::vec3 direction = glm::normalize(glm::vec3(nearPoint) / nearPoint.w - position);
					const size_t index = (static_cast<size_t>(y) * ProbeBake::c_FaceSize + x) * 3;
					faces[face][index] = direction.x;
					faces[face][index + 1] = direction.y;
					faces[face][index + 2] = direction.z;
				}
			}
		}

		const std::vector<float> image = ProbeBake::AssembleEquirect(faces, 2.0f);
		REQUIRE(image.size() == static_cast<size_t>(ProbeBake::c_CaptureWidth) * ProbeBake::c_CaptureHeight * 3);
		float worst = 0.0f;
		for (uint32_t y = 0; y < ProbeBake::c_CaptureHeight; y += 7)
		{
			const float theta = (static_cast<float>(y) + 0.5f) / ProbeBake::c_CaptureHeight * glm::pi<float>();
			for (uint32_t x = 0; x < ProbeBake::c_CaptureWidth; x += 5)
			{
				const float phi = ((static_cast<float>(x) + 0.5f) / ProbeBake::c_CaptureWidth - 0.5f) * glm::two_pi<float>();
				const glm::vec3 expected(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
				const size_t index = (static_cast<size_t>(y) * ProbeBake::c_CaptureWidth + x) * 3;
				// Scaled by 2 (the inverse pre-exposure); bilinear between texels of a quarter degree.
				const glm::vec3 actual = glm::vec3(image[index], image[index + 1], image[index + 2]) * 0.5f;
				worst = std::max(worst, glm::length(actual - expected));
			}
		}
		CHECK(worst < 0.01f);
		// Along the axes: +X is the middle of the image, +Y its top row, +Z three quarters across.
		const auto at = [&](uint32_t x, uint32_t y)
		{
			const size_t index = (static_cast<size_t>(y) * ProbeBake::c_CaptureWidth + x) * 3;
			return glm::vec3(image[index], image[index + 1], image[index + 2]) * 0.5f;
		};
		CHECK(at(ProbeBake::c_CaptureWidth / 2, ProbeBake::c_CaptureHeight / 2).x > 0.99f);
		CHECK(at(ProbeBake::c_CaptureWidth / 2, 0).y > 0.99f);
		CHECK(at(ProbeBake::c_CaptureWidth * 3 / 4, ProbeBake::c_CaptureHeight / 2).z > 0.99f);
	}

	TEST_CASE("A bake's pre-exposure brings the brightest directional light to about 1 lux, a power of two")
	{
		Scene scene;
		CHECK(ProbeBake::ChoosePreExposure(scene) == 1.0f);
		Entity sun = scene.CreateEntity("Sun");
		DirectionalLightComponent& light = sun.AddComponent<DirectionalLightComponent>();
		light.Intensity = 100000.0f;
		sun.MarkModified<DirectionalLightComponent>();
		CHECK(ProbeBake::ChoosePreExposure(scene) == std::exp2(-16.0f));
		light.Intensity = 3.0f;
		light.Color = glm::vec3(1.0f, 0.5f, 0.25f);
		sun.MarkModified<DirectionalLightComponent>();
		CHECK(ProbeBake::ChoosePreExposure(scene) == 0.5f);
		light.Intensity = 0.25f;
		sun.MarkModified<DirectionalLightComponent>();
		CHECK(ProbeBake::ChoosePreExposure(scene) == 1.0f);
		// The brighter of two lights.
		Entity moon = scene.CreateEntity("Moon");
		moon.AddComponent<DirectionalLightComponent>().Intensity = 40.0f;
		CHECK(ProbeBake::ChoosePreExposure(scene) == std::exp2(-5.0f));
	}

	TEST_CASE("The bake's renderer draws single pictures at full resolution")
	{
		const SceneRendererSpecification specification = SceneRendererSpecification::ForBake();
		CHECK_FALSE(specification.EntityIDs);
		CHECK_FALSE(specification.TemporalAntiAliasing);
		CHECK_FALSE(specification.TextureStreaming);
		CHECK_FALSE(specification.SpreadLightingUpdates);
		CHECK_FALSE(specification.FadeTextureLevels);
		CHECK_FALSE(specification.FadeLevelsOfDetail);
	}

	TEST_CASE("A bake's staging folder is removed only once the jobs writing and reading it completed")
	{
		// A bake cancelled while its files are written, or while its import's copy reads them: the job is held until the removal
		// had time to run beside it on the other I/O thread. A removal that did not wait would find no folder yet and leave the
		// one the writer then makes, or take the files from the copy.
		bool reading = false;
		SUBCASE("The writer") {}
		SUBCASE("The import's copy") { reading = true; }
		Tests::ScopedJobSystem jobs(1, 2);
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ProbeBakeStaging") / "Bake";
		const std::filesystem::path file = directory / "Probe.hdr";
		if (reading)
			REQUIRE((FileSystem::CreateDirectories(directory) && FileSystem::WriteBytes(file, std::vector<uint8_t>(64, 1))));
		struct Gate
		{
			std::atomic<bool> Started { false };
			std::atomic<bool> Released { false };
			std::atomic<bool> Read { false };
		};
		const auto gate = std::make_shared<Gate>(); // Shared with the job, which may outlive a failed check
		const JobHandle held = JobSystem::SubmitIO([gate, directory, file, reading]()
		{
			gate->Started = true;
			while (!gate->Released)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			if (reading)
				gate->Read = FileSystem::ReadBytes(file).has_value();
			else if (FileSystem::CreateDirectories(directory))
				FileSystem::WriteBytes(file, std::vector<uint8_t>(64, 1));
		});
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (!gate->Started && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		const bool started = gate->Started;
		const JobHandle removal = reading ? ProbeBake::RemoveStaging(directory, {}, held) : ProbeBake::RemoveStaging(directory, held, {});
		const auto grace = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
		while (!removal.IsComplete() && std::chrono::steady_clock::now() < grace)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		CHECK(started);
		CHECK_FALSE(removal.IsComplete()); // It waits for the held job
		gate->Released = true;
		JobSystem::Wait(removal);
		CHECK(held.IsComplete());
		CHECK(gate->Read == reading);
		CHECK_FALSE(FileSystem::Exists(directory));
	}

	TEST_CASE("A bake until settled compares captures by their luminance over solid angle")
	{
		const size_t texels = static_cast<size_t>(ProbeBake::c_CaptureWidth) * ProbeBake::c_CaptureHeight;
		// An even gray of 2 nits in green alone: luminance 0.7152 x 2 in every block.
		std::vector<float> gray(texels * 3, 0.0f);
		for (size_t texel = 0; texel < texels; texel++)
			gray[texel * 3 + 1] = 2.0f;
		const std::vector<float> summary = ProbeBake::SummarizeLuminance(gray);
		REQUIRE(summary.size() == static_cast<size_t>(ProbeBake::c_SummaryWidth) * ProbeBake::c_SummaryHeight);
		for (const float block : summary)
			CHECK(block == doctest::Approx(0.7152f * 2.0f));
		// An image of another size, and a texel that is not finite, count as nothing.
		CHECK(ProbeBake::SummarizeLuminance(std::vector<float>(12, 1.0f)) == std::vector<float>(summary.size(), 0.0f));
		std::vector<float> broken = gray;
		broken[1] = std::numeric_limits<float>::infinity();
		const std::vector<float> brokenSummary = ProbeBake::SummarizeLuminance(broken);
		CHECK(std::isfinite(brokenSummary[0]));
		CHECK(brokenSummary[0] < summary[0]);

		// The same picture changes by 0, a uniformly 5% brighter one by 5% of the brighter one.
		CHECK(ProbeBake::CompareCaptures(summary, summary) == 0.0f);
		std::vector<float> brighter = summary;
		for (float& block : brighter)
			block *= 1.05f;
		CHECK(ProbeBake::CompareCaptures(summary, brighter) == doctest::Approx(0.05f / 1.05f).epsilon(1e-4));
		// A change at the pole's row covers little solid angle; the same change at the horizon's row covers the most.
		std::vector<float> pole = summary;
		std::vector<float> horizon = summary;
		for (uint32_t column = 0; column < ProbeBake::c_SummaryWidth; column++)
		{
			pole[column] *= 2.0f;
			horizon[static_cast<size_t>(ProbeBake::c_SummaryHeight / 2) * ProbeBake::c_SummaryWidth + column] *= 2.0f;
		}
		const float poleChange = ProbeBake::CompareCaptures(summary, pole);
		const float horizonChange = ProbeBake::CompareCaptures(summary, horizon);
		CHECK(poleChange > 0.0f);
		CHECK(horizonChange > 10.0f * poleChange);
		// Two black pictures are the same; summaries of other sizes differ wholly.
		const std::vector<float> black(summary.size(), 0.0f);
		CHECK(ProbeBake::CompareCaptures(black, black) == 0.0f);
		CHECK(ProbeBake::CompareCaptures(black, summary) == doctest::Approx(1.0f));
		CHECK(ProbeBake::CompareCaptures(summary, std::vector<float>(3, 0.0f)) == 1.0f);
	}
	TEST_CASE("A bake until settled sees a room's change past the bright window that does not change")
	{
		// A tenth of the blocks a window 100 times as bright as the room, which does not change; the room 5% brighter. Weighted
		// by luminance the change would read 0.5%; block by block it reads what a viewer sees of the room.
		std::vector<float> before(static_cast<size_t>(ProbeBake::c_SummaryWidth) * ProbeBake::c_SummaryHeight, 1.0f);
		for (size_t block = 0; block < before.size(); block += 10)
			before[block] = 100.0f;
		std::vector<float> after = before;
		for (float& block : after)
		{
			if (block < 100.0f)
				block *= 1.05f;
		}
		const float change = ProbeBake::CompareCaptures(before, after);
		CHECK(change > 0.04f);
		CHECK(change < 0.05f);
		// Near-black blocks count as dim as 1% of the picture's mean: their noise does not keep a bake going.
		std::vector<float> dark(before.size(), 0.0f);
		dark[0] = 100.0f;
		std::vector<float> noisy = dark;
		noisy[5] = 1.0e-6f;
		CHECK(ProbeBake::CompareCaptures(dark, noisy) < 1.0e-3f);
	}

	TEST_CASE("A bake until settled stops below 1% from the second bake on, and gives up after twelve")
	{
		using ProbeBake::SettleState;
		CHECK(ProbeBake::JudgeSettling({}, 1) == SettleState::Continue);
		const std::vector<float> falling = { 0.3f, 0.1f, 0.009f };
		CHECK(ProbeBake::JudgeSettling(std::span<const float>(falling.data(), 1), 2) == SettleState::Continue);
		CHECK(ProbeBake::JudgeSettling(std::span<const float>(falling.data(), 2), 3) == SettleState::Continue);
		CHECK(ProbeBake::JudgeSettling(falling, 4) == SettleState::Settled);
		// An outdoor probe barely changes from its first bake: two bakes.
		const std::vector<float> outdoors = { 0.002f };
		CHECK(ProbeBake::JudgeSettling(outdoors, 2) == SettleState::Settled);
		// Still 1% or more after twelve bakes: it gives up (the result carries a warning), never a thirteenth.
		const std::vector<float> pale = { 0.46f, 0.3f, 0.23f, 0.18f, 0.15f, 0.13f, 0.11f, 0.09f, 0.08f, 0.07f, 0.06f };
		CHECK(ProbeBake::JudgeSettling(std::span<const float>(pale.data(), 10), 11) == SettleState::Continue);
		CHECK(ProbeBake::JudgeSettling(pale, ProbeBake::c_MaxSettleBakes) == SettleState::GaveUp);
		const std::vector<float> exactly = { 0.01f };
		CHECK(ProbeBake::JudgeSettling(exactly, 2) == SettleState::Continue);
	}

	TEST_CASE("A bake until settled's captures are held in memory as half floats with every level")
	{
		const size_t texels = static_cast<size_t>(ProbeBake::c_CaptureWidth) * ProbeBake::c_CaptureHeight;
		std::vector<float> image(texels * 3, 0.0f);
		for (size_t texel = 0; texel < texels; texel++)
		{
			image[texel * 3 + 0] = 2.0f;
			image[texel * 3 + 1] = texel % 2 == 0 ? 0.0f : 4.0f; // Columns alternate: the next level averages them
			image[texel * 3 + 2] = 0.5f;
		}
		const Ref<Texture> capture = ProbeBake::CreateMemoryCapture(image);
		REQUIRE(capture);
		CHECK(capture->GetWidth() == ProbeBake::c_CaptureWidth);
		CHECK(capture->GetHeight() == ProbeBake::c_CaptureHeight);
		CHECK(capture->GetSpecification().Format == TextureFormat::RGBA16F);
		CHECK(capture->GetSpecification().Wrap == TextureWrap::Clamp);
		CHECK(capture->GetMipCount() == 11); // 1024 x 512 down to 1 x 1
		const auto texel = [&capture](uint32_t level, size_t index, size_t channel)
		{
			const std::span<const uint8_t> data = capture->GetMipData(level);
			uint16_t half = 0;
			std::memcpy(&half, data.data() + (index * 4 + channel) * sizeof(uint16_t), sizeof(half));
			return glm::unpackHalf1x16(half);
		};
		CHECK(texel(0, 0, 0) == 2.0f);
		CHECK(texel(0, 0, 1) == 0.0f);
		CHECK(texel(0, 1, 1) == 4.0f);
		CHECK(texel(0, 0, 3) == 1.0f);
		CHECK(texel(1, 0, 1) == 2.0f);
		CHECK(texel(10, 0, 0) == 2.0f);
		std::string error;
		CHECK_FALSE(ProbeBake::CreateMemoryCapture(std::vector<float>(12, 1.0f), &error));
		CHECK(error.find("not the") != std::string::npos);
		const Ref<Texture> black = ProbeBake::CreateBlackCapture();
		REQUIRE(black);
		CHECK(black->GetMipData(0).size() == static_cast<size_t>(black->GetWidth()) * black->GetHeight() * 8);
		for (const uint8_t byte : black->GetMipData(0))
			CHECK(byte == 0);
	}

	TEST_CASE("The probes a bake holds are known while it runs, and only then")
	{
		const UUID first;
		const UUID second;
		CHECK_FALSE(ProbeBake::FindRunningBake(first));
		{
			ProbeBake::RunningBake bake({ first, second }, ProbeBake::c_MaxSettleBakes);
			REQUIRE(ProbeBake::FindRunningBake(first));
			CHECK(ProbeBake::FindRunningBake(first)->Bake == 1);
			CHECK(ProbeBake::FindRunningBake(second)->MaxBakes == ProbeBake::c_MaxSettleBakes);
			bake.SetBake(3);
			CHECK(ProbeBake::FindRunningBake(second)->Bake == 3);
		}
		CHECK_FALSE(ProbeBake::FindRunningBake(first));
		CHECK_FALSE(ProbeBake::FindRunningBake(second));
	}
}
