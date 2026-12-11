#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/ProbeBake.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>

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

TEST_SUITE("Editor.ProbeBake")
{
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

	TEST_CASE("A bake until settled stops below 1% from the second bake on, and gives up after eight")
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
		// Still 1% or more after eight bakes: it gives up (the result carries a warning), never a ninth.
		const std::vector<float> pale = { 0.46f, 0.3f, 0.23f, 0.18f, 0.15f, 0.13f, 0.11f };
		CHECK(ProbeBake::JudgeSettling(std::span<const float>(pale.data(), 6), 7) == SettleState::Continue);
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
