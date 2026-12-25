#include "stpch.h"
#include "Strata/Renderer/ReflectionProbePreload.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/SceneRenderData.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureStreamer.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"

#include <glm/glm.hpp>

#include <algorithm>

namespace Strata
{

	namespace
	{
		struct PreloadedProbe
		{
			AssetHandle Capture;
			AssetHandle RoomLight;
			float DistanceSquared = 0.0f; // From the primary camera to the probe's place
		};
	}

	ReflectionProbePreload::ReflectionProbePreload(Scene& scene, const Ref<AssetManagerBase>& assets)
	{
		TextureStreamer* streamer = assets ? TextureStreamer::Find(*assets) : nullptr;
		if (!streamer)
			return;
		glm::vec3 cameraPosition(0.0f);
		if (Entity camera = scene.GetPrimaryCameraEntity(); camera && camera.HasComponent<WorldTransformComponent>())
			cameraPosition = glm::vec3(camera.GetComponent<WorldTransformComponent>().Matrix[3]);
		std::vector<PreloadedProbe> probes;
		for (auto [entity, probe, world] : scene.GetRegistry().view<ReflectionProbeComponent, WorldTransformComponent>().each())
		{
			if (!world.ActiveInHierarchy || !probe.Capture.IsValid())
				continue;
			const glm::vec3 offset = glm::vec3(world.Matrix[3]) - cameraPosition;
			probes.push_back({ probe.Capture, probe.Room ? probe.RoomLight : UUID::Null(), glm::dot(offset, offset) });
		}
		std::stable_sort(probes.begin(), probes.end(), [](const PreloadedProbe& a, const PreloadedProbe& b) { return a.DistanceSquared < b.DistanceSquared; });
		if (probes.size() > RenderData::c_MaxReflectionProbes)
			probes.resize(RenderData::c_MaxReflectionProbes);
		for (const PreloadedProbe& probe : probes)
		{
			for (const AssetHandle handle : { probe.Capture, probe.RoomLight })
			{
				Ref<Texture> texture = handle.IsValid() ? assets->PeekLoadedAsset<Texture>(handle) : nullptr;
				if (!texture || !texture->GetGPUTexture() || texture->GetResidentLevel() == 0)
					continue;
				Ref<TextureHold> hold = CreateRef<TextureHold>();
				hold->Texture = handle;
				streamer->Hold(hold);
				m_Holds.push_back(std::move(hold));
				m_Textures.push_back(std::move(texture));
			}
		}
	}

	bool ReflectionProbePreload::IsDone() const
	{
		return std::chrono::steady_clock::now() - m_Start >= c_MaxWait
			|| std::all_of(m_Textures.begin(), m_Textures.end(), [](const Ref<Texture>& texture) { return texture->GetResidentLevel() == 0; });
	}

}
