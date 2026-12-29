#include "Editor/SampleSceneTestUtils.h"
#include "Perf/PerfUtils.h"
#include "Perf/RendererPerfUtils.h"
#include "Renderer/GIScenes.h"
#include "Renderer/RayTracingTestUtils.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Renderer/TAATestUtils.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/RendererQuality.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The First Person sample's room as a player sees it with global illumination: frames in a row with temporal anti-aliasing, never a
// settled picture, which averages away what flickers. Here, in the editor's tests, because they open the sample.

namespace
{

	constexpr glm::uvec2 c_Size { 1280, 720 };
	constexpr uint32_t c_Block = 16;
	constexpr float c_PreExposure = 1.0f / 1280.0f;
	constexpr float c_Exposure = 1.0f / 300.0f; // The room's walls (about 60 nits) at a third of the display's range

	// The luminance of blocks of 16 x 16 pixels as a display shows it (codes of 255: a filmic curve and the display's gamma).
	std::vector<float> ReadDisplayedBlocks(SceneRenderer& renderer)
	{
		const std::vector<glm::vec3> picture = TAA::ReadHDR(renderer.GetResolvedHDRTexture());
		const glm::uvec2 count = c_Size / c_Block;
		std::vector<float> blocks(static_cast<size_t>(count.x) * count.y, 0.0f);
		for (uint32_t y = 0; y < c_Size.y; y++)
		{
			for (uint32_t x = 0; x < c_Size.x; x++)
			{
				const float light = std::max(glm::dot(picture[static_cast<size_t>(y) * c_Size.x + x], TAA::c_LuminanceWeights), 0.0f) / c_PreExposure * c_Exposure;
				const float curve = std::clamp(light * (2.51f * light + 0.03f) / (light * (2.43f * light + 0.59f) + 0.14f), 0.0f, 1.0f);
				blocks[static_cast<size_t>(y / c_Block) * count.x + x / c_Block] += 255.0f * std::pow(curve, 1.0f / 2.2f) / static_cast<float>(c_Block * c_Block);
			}
		}
		return blocks;
	}

	// The sample's level beside the room's south-east corner, lit by the field, and what a case changes from frame to frame.
	class FirstPersonRoom
	{
	public:
		FirstPersonRoom()
		{
			Scene& scene = GetScene();
			for (const auto entity : scene.GetRegistry().view<PostProcessComponent>())
			{
				scene.GetRegistry().patch<PostProcessComponent>(entity, [](PostProcessComponent& post)
				{
					post.GlobalIllumination = true;
					post.ScreenSpaceReflections = false;
					post.AutoExposure = false;
				});
			}
			for (const auto entity : scene.GetRegistry().view<DirectionalLightComponent>())
				Sun = Entity(entity, &scene);
			REQUIRE(Sun);
			SunRotation = Sun.GetComponent<TransformComponent>().Rotation;
			Camera = MeasureCamera(glm::vec3(3.4f, 1.62f, -5.0f), glm::vec3(-2.5f, 1.1f, -9.6f), 62.0f, c_Size);
		}

		Scene& GetScene() { return m_Sample.GetScene(); }

		Scope<SceneRenderer> MakeRenderer(GlobalIlluminationLevel level) const
		{
			SceneRendererSpecification specification;
			specification.Quality = RendererQuality::GetPreset(RendererQualityPreset::High);
			specification.Quality.GlobalIllumination = level;
			specification.TextureStreaming = false;
			Scope<SceneRenderer> renderer = CreateScope<SceneRenderer>(specification);
			renderer->SetViewportSize(c_Size.x, c_Size.y);
			return renderer;
		}

		void RenderFrame(SceneRenderer& renderer)
		{
			SceneRenderOptions options;
			options.HDROutput = true;
			options.PreExposure = c_PreExposure;
			options.AdaptationSeconds = 1.0f / 60.0f;
			Renderer::BeginFrame();
			REQUIRE(renderer.Render(GetScene(), Camera, nullptr, options));
			m_Sample.Update();
		}

		void Settle(SceneRenderer& renderer)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(4);
			do
			{
				REQUIRE_MESSAGE(std::chrono::steady_clock::now() < deadline, "The room did not settle in time");
				RenderFrame(renderer);
			}
			while (renderer.GetStats().PendingAssets > 0 || !renderer.GetStats().GlobalIlluminationSettled);
		}

		SceneCamera Camera;
		Entity Sun;
		glm::quat SunRotation { 1.0f, 0.0f, 0.0f, 0.0f };
	private:
		Perf::ScopedApplicationJobSystem m_Jobs;
		SampleMeshes m_Sample { "FirstPerson", false };
	};

	// How calmly the blocks change over frames in a row: their second differences, which a steady change leaves at zero.
	struct Calmness
	{
		float P95 = 0.0f;     // Of the blocks' mean second difference
		float Largest = 0.0f; // Of any block in any frame
		size_t Block = 0;     // Where
		size_t Frame = 0;
		std::vector<float> BlockLargest; // Each block's largest
	};

	Calmness MeasureCalmness(const std::vector<std::vector<float>>& frames)
	{
		REQUIRE(frames.size() >= 3);
		Calmness calmness;
		std::vector<float> means(frames.front().size(), 0.0f);
		calmness.BlockLargest.assign(means.size(), 0.0f);
		for (size_t frame = 2; frame < frames.size(); frame++)
		{
			for (size_t block = 0; block < means.size(); block++)
			{
				const float second = std::abs(frames[frame][block] - 2.0f * frames[frame - 1][block] + frames[frame - 2][block]);
				means[block] += second / static_cast<float>(frames.size() - 2);
				calmness.BlockLargest[block] = std::max(calmness.BlockLargest[block], second);
				if (second > calmness.Largest)
				{
					calmness.Largest = second;
					calmness.Block = block;
					calmness.Frame = frame;
				}
			}
		}
		const size_t rank = means.size() * 95 / 100;
		std::nth_element(means.begin(), means.begin() + static_cast<std::ptrdiff_t>(rank), means.end());
		calmness.P95 = means[rank];
		return calmness;
	}

	std::string Describe(const Calmness& calmness)
	{
		const size_t columns = c_Size.x / c_Block;
		return fmt::format("the blocks' mean second difference {:.3f} codes (p95), the largest {:.2f} at ({}, {}) in frame {}", calmness.P95, calmness.Largest,
			calmness.Block % columns * c_Block, calmness.Block / columns * c_Block, calmness.Frame);
	}

}

TEST_SUITE("GPU.SceneRenderer.GlobalIlluminationRays")
{
	TEST_CASE("Something that moves out of sight makes no wall of the First Person room blink")
	{
		// A box slides behind the east wall. While anything moves the tests for light that changed are strict, and two turns in a row
		// that catch the sun's patch threw a probe's history away: patches of wall and floor jumped within a frame and faded back over
		// a second, again and again. Beyond the marched block's largest second difference the traced ones go by at most 0.88 codes at
		// High and 0.93 at Ultra; 12.9 and 14.8 before a change cut the histories step by step (GI/FieldReduce.comp's UpdateHistory).
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		FirstPersonRoom room;
		Entity box = room.GetScene().CreateEntity("Box");
		box.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		TransformComponent& transform = box.GetComponent<TransformComponent>();
		transform.Scale = glm::vec3(0.4f);
		const auto place = [&](float z)
		{
			box.GetComponent<TransformComponent>().Translation = glm::vec3(5.2f, 0.5f, z);
			box.MarkModified<TransformComponent>();
		};
		// Edges and the lamp's chain step with the temporal jitter whoever lights the room: each block is held against the same block of
		// the marched frames.
		Calmness marched;
		for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::High, GlobalIlluminationLevel::HighTraced, GlobalIlluminationLevel::UltraTraced })
		{
			CAPTURE(RendererQuality::GlobalIlluminationLevelToString(level));
			place(-9.6f);
			const Scope<SceneRenderer> renderer = room.MakeRenderer(level);
			room.Settle(*renderer);
			std::vector<std::vector<float>> frames;
			for (uint32_t frame = 0; frame < 360; frame++)
			{
				place(-9.6f + 0.0025f * static_cast<float>(frame));
				room.RenderFrame(*renderer);
				if (frame >= 40)
					frames.push_back(ReadDisplayedBlocks(*renderer));
			}
			const Calmness calmness = MeasureCalmness(frames);
			if (level == GlobalIlluminationLevel::High)
				marched = calmness;
			float beyond = 0.0f;
			size_t where = 0;
			for (size_t block = 0; block < calmness.BlockLargest.size(); block++)
			{
				if (const float over = calmness.BlockLargest[block] - marched.BlockLargest[block]; over > beyond)
				{
					beyond = over;
					where = block;
				}
			}
			MESSAGE(std::string(RendererQuality::GlobalIlluminationLevelToString(level)) << ": " << Describe(calmness) << "; at most " << beyond
				<< " beyond the marched block's, at (" << where % (c_Size.x / c_Block) * c_Block << ", " << where / (c_Size.x / c_Block) * c_Block << ")");
			CHECK(beyond <= 1.0f);
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}

	TEST_CASE("The First Person room's light is calm while the camera strafes and a day passes")
	{
		// What changes from frame to frame with rays against the march (the blocks' mean second difference in codes, its 95th
		// percentile; without global illumination, marched, traced): 1.35, 1.12 and 1.32 as the camera strafes by 2 cm a frame, 0.19,
		// 0.20 and 0.21 as the sun turns by 0.05 degrees a frame, and 0.17 with all three at a quarter of that.
		GPUContext gpu;
		REQUIRE(gpu.IsValid());
		if (!HasRayQueries(gpu))
			return;
		FirstPersonRoom room;
		const SceneCamera still = room.Camera;
		const glm::vec3 right(glm::inverse(still.View)[0]);
		struct Motion
		{
			const char* Name;
			float Strafe;     // Meters a frame
			float SunDegrees; // A frame, about the world's up
		};
		for (const Motion& motion : { Motion { "strafe", 0.02f, 0.0f }, Motion { "day", 0.0f, 0.05f }, Motion { "slow day", 0.0f, 0.0125f } })
		{
			CAPTURE(motion.Name);
			float marched = 0.0f;
			for (const GlobalIlluminationLevel level : { GlobalIlluminationLevel::Off, GlobalIlluminationLevel::High, GlobalIlluminationLevel::HighTraced })
			{
				const auto place = [&](int frame)
				{
					const glm::vec3 moved = right * (motion.Strafe * static_cast<float>(frame));
					room.Camera.Position = still.Position + moved;
					room.Camera.View = glm::translate(still.View, -moved);
					if (motion.SunDegrees == 0.0f)
						return;
					room.Sun.GetComponent<TransformComponent>().Rotation = glm::angleAxis(glm::radians(motion.SunDegrees * static_cast<float>(frame)), glm::vec3(0.0f, 1.0f, 0.0f)) * room.SunRotation;
					room.Sun.MarkModified<TransformComponent>();
				};
				constexpr int c_Before = 60;
				const int count = motion.SunDegrees > 0.0f ? 96 : 32;
				place(-c_Before);
				const Scope<SceneRenderer> renderer = room.MakeRenderer(level);
				room.Settle(*renderer);
				std::vector<std::vector<float>> frames;
				for (int frame = -c_Before; frame < count; frame++)
				{
					place(frame);
					room.RenderFrame(*renderer);
					if (frame >= 0)
						frames.push_back(ReadDisplayedBlocks(*renderer));
				}
				const Calmness calmness = MeasureCalmness(frames);
				MESSAGE(std::string(motion.Name) << ", " << std::string(RendererQuality::GlobalIlluminationLevelToString(level)) << ": " << Describe(calmness));
				if (level == GlobalIlluminationLevel::High)
					marched = calmness.P95;
				else if (level == GlobalIlluminationLevel::HighTraced)
					CHECK(calmness.P95 <= 1.3f * marched);
			}
			room.Camera = still;
			room.Sun.GetComponent<TransformComponent>().Rotation = room.SunRotation;
			room.Sun.MarkModified<TransformComponent>();
		}
		CHECK(gpu.GetNewErrorCount() == 0);
	}
}
