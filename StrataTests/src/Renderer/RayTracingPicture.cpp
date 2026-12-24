#include "Renderer/RayTracingPicture.h"

#include "Perf/SceneGenerators.h"
#include "Renderer/GPUTestUtils.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/AssetPackWriter.h"
#include "Strata/Asset/RuntimeAssetManager.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderer.h"
#include "Strata/Scene/Scene.h"
#include "TestHelpers.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Strata::Tests
{

	namespace
	{

		constexpr uint32_t c_Width = 480;
		constexpr uint32_t c_Height = 270;
		constexpr uint32_t c_Frames = 48; // The temporal history settles and every shadow tile is drawn and faded in

		// Empty on success.
		std::string DrawPicture(GPUContext& gpu, const std::filesystem::path& file)
		{
			GraphicsDevice& device = gpu.GetDevice();
			// The built-in assets only.
			const std::filesystem::path pack = CreateTemporaryDirectory("DrawPicture") / "Empty.stpak";
			if (!AssetPackWriter::Write(pack, std::vector<AssetMetadata>(), [](const AssetMetadata&, std::vector<uint8_t>&, std::string*) { return true; }))
				return "the empty pack could not be written";
			const Ref<RuntimeAssetManager> manager = RuntimeAssetManager::Create(pack);
			if (!manager)
				return "the asset manager could not be created";
			AssetManager::SetActive(manager);
			std::string error;
			{
				Scene scene("Picture");
				Perf::AddCameraAndLight(scene);
				Perf::CreateCubeGrid(scene, 400);
				Perf::CreateShadowedLampGrid(scene, 4, 8.0f);
				scene.CreateEntity("Post Process").AddComponent<PostProcessComponent>().AntiAliasingMethod = AntiAliasingMode::TAA;
				SceneCamera camera;
				camera.Position = glm::vec3(4.0f, 6.0f, 14.0f);
				camera.View = glm::lookAt(camera.Position, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
				camera.Projection = Math::PerspectiveReverseZ(glm::radians(60.0f), static_cast<float>(c_Width) / static_cast<float>(c_Height), 0.1f, 500.0f);
				camera.Near = 0.1f;
				camera.Far = 500.0f;
				camera.VerticalFOV = glm::radians(60.0f);

				// Exposure and the lamps' shadows fade by a time that is the same in every run, not by the clock.
				SceneRenderOptions options;
				options.AdaptationSeconds = 1.0f / 60.0f;
				SceneRenderer renderer;
				renderer.SetViewportSize(c_Width, c_Height);
				for (uint32_t frame = 0; frame < c_Frames && error.empty(); frame++)
				{
					if (!device.BeginFrame())
					{
						error = "the device could not begin a frame";
						break;
					}
					Renderer::BeginFrame();
					manager->Update();
					if (!renderer.Render(scene, camera, nullptr, options))
						error = "a frame was not rendered";
					device.EndFrame();
					// The same work reaches the same frame in every run.
					device.WaitForIdle();
				}
				ReadbackImage image;
				if (error.empty() && renderer.GetStats().LocalShadowLights == 0)
					error = "no lamp casts a shadow";
				if (error.empty() && !Renderer::ReadTexture(renderer.GetOutputTexture(), image))
					error = "the picture could not be read back";
				if (error.empty() && !FileSystem::WriteBytes(file, image.Pixels))
					error = "the picture could not be written";
			}
			AssetManager::SetActive(nullptr);
			return error;
		}

	}

	int RunDrawPictureProcess(int argc, char** argv)
	{
		if (argc < 3)
		{
			std::fprintf(stderr, "Usage: --strata-test-helper=draw-picture <file> [--no-ray-tracing]\n");
			return 1;
		}
		GPUContext::SetRayTracing(argc < 4 || std::string_view(argv[3]) != "--no-ray-tracing");
		JobSystem::Init();
		std::string error = "no graphics device";
		{
			GPUContext gpu;
			if (gpu.IsValid())
			{
				std::printf("Ray queries: %s\n", gpu.GetDevice().GetInfo().SupportsRayQuery ? "yes" : "no");
				error = DrawPicture(gpu, FileSystem::FromUTF8(argv[2]));
				if (error.empty() && gpu.GetNewErrorCount() != 0)
					error = "the device reported errors";
			}
		}
		JobSystem::Shutdown();
		GPUContext::ShutdownShared();
		if (error.empty())
			return 0;
		std::fprintf(stderr, "%s\n", error.c_str());
		return 1;
	}

}
