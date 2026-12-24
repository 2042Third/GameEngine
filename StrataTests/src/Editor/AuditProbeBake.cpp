#include "Editor/AuditProbeBake.h"

#include "Editor/ProbeBake.h"
#include "Strata/Renderer/DeferredReleaseQueue.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/Texture.h"

#include <optional>
#include <utility>
#include <vector>

namespace Strata::Tests
{

	namespace
	{

		// A view of a probe of the audit rooms, once nothing it shows is pending: its light and, asked for, its depth.
		void RenderView(SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, float preExposure, std::vector<float>& radiance, std::vector<float>* depth)
		{
			SceneRenderOptions options;
			options.HDROutput = true;
			options.PreExposure = preExposure;
			options.ProbeCapture = true;
			bool complete = false;
			for (uint32_t frame = 0; frame < 8 && !complete; frame++)
			{
				REQUIRE(renderer.Render(scene, camera, nullptr, options));
				const SceneRendererStats& stats = renderer.GetStats();
				complete = stats.PendingAssets == 0 && stats.DeferredProxies == 0 && stats.LocalShadowViewsPending == 0 && stats.ReflectionProbesPending == 0;
			}
			REQUIRE(complete);
			ReadbackImage image;
			REQUIRE(Renderer::ReadTexture(renderer.GetHDRTexture(), image));
			std::optional<std::vector<float>> values = ProbeBake::UnpackRadiance(image);
			REQUIRE(values);
			radiance = std::move(*values);
			if (!depth)
				return;
			REQUIRE(Renderer::ReadTexture(renderer.GetDepthTexture(), image));
			values = ProbeBake::UnpackDepth(image);
			REQUIRE(values);
			*depth = std::move(*values);
		}

	}

	uint32_t BakeProbe(Scene& scene, SceneTestAssets& assets, Entity probe)
	{
		const glm::vec3 position = glm::vec3(scene.GetWorldTransform(probe)[3]);
		const float preExposure = ProbeBake::ChoosePreExposure(scene);
		const std::optional<ReflectionProbeBox> room = ProbeBake::GetRoomBox(scene, probe);
		const auto show = [&](const Ref<Texture>& capture, const Ref<Texture>& roomLight)
		{
			REQUIRE(capture);
			ReflectionProbeComponent& component = probe.GetComponent<ReflectionProbeComponent>();
			component.Capture = assets.Add(capture, "Capture");
			component.RoomLight = roomLight ? assets.Add(roomLight, "RoomLight") : AssetHandle(0);
			scene.GetRegistry().patch<ReflectionProbeComponent>(probe);
		};
		show(ProbeBake::CreateBlackCapture(), nullptr);
		const Ref<Scene> skyScene = ProbeBake::CreateSkyScene(scene);
		std::vector<float> changes;
		std::vector<float> previous;
		uint32_t bakes = 0;
		ProbeBake::SettleState state = ProbeBake::SettleState::Continue;
		while (state == ProbeBake::SettleState::Continue)
		{
			ProbeBake::RoomViews views;
			for (const bool sky : { false, true })
			{
				if (sky && !room)
					continue;
				SceneRenderer renderer(SceneRendererSpecification::ForBake());
				renderer.SetViewportSize(ProbeBake::c_FaceSize, ProbeBake::c_FaceSize);
				for (uint32_t face = 0; face < 6; face++)
				{
					RenderView(renderer, sky ? *skyScene : scene, ProbeBake::GetFaceCamera(position, face), preExposure,
						sky ? views.Sky[face] : views.Radiance[face], sky ? nullptr : &views.Depth[face]);
				}
			}
			Renderer::GetDeferredReleases().Collect();
			const std::vector<float> equirect = ProbeBake::AssembleEquirect(views.Radiance, 1.0f / preExposure);
			show(ProbeBake::CreateMemoryCapture(equirect), room ? ProbeBake::CreateMemoryRoomLight(ProbeBake::ComputeRoomLight(views, *room, 1.0f / preExposure))
				: nullptr);
			std::vector<float> summary = ProbeBake::SummarizeLuminance(equirect);
			bakes++;
			if (!previous.empty())
				changes.push_back(ProbeBake::CompareCaptures(previous, summary));
			previous = std::move(summary);
			state = ProbeBake::JudgeSettling(changes, bakes);
		}
		CHECK(state == ProbeBake::SettleState::Settled);
		return bakes;
	}

}
