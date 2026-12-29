#include "Editor/StreamingView.h"

#include "Editor/SceneBounds.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Math/Frustum.h>
#include <Strata/Renderer/GraphicsDevice.h>
#include <Strata/Renderer/LODSelection.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/PathTracing.h>
#include <Strata/Renderer/Renderer.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Renderer/VoxelClipmap.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/matrix_transform.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace Strata
{

	namespace
	{

		// "16,384", as the Manual writes it.
		std::string FormatSamples(uint32_t samples)
		{
			std::string text = std::to_string(samples);
			for (size_t position = text.size(); position > 3; position -= 3)
				text.insert(position - 3, 1, ',');
			return text;
		}

		// The opaque color of a tint, for lines (which have no surface to blend over).
		glm::vec4 Opaque(const glm::vec4& color)
		{
			return glm::vec4(glm::vec3(color), 1.0f);
		}

	}

	const char* ViewportDebugViewToString(ViewportDebugView view)
	{
		switch (view)
		{
			case ViewportDebugView::Streaming: return "streaming";
			case ViewportDebugView::LOD:       return "lod";
			case ViewportDebugView::Mip:       return "mip";
			case ViewportDebugView::Motion:    return "motion";
			case ViewportDebugView::Shadows:   return "shadows";
			case ViewportDebugView::Lighting:  return "lighting";
			case ViewportDebugView::AmbientOcclusion: return "ao";
			case ViewportDebugView::Indirect:  return "indirect";
			case ViewportDebugView::Luminance: return "luminance";
			case ViewportDebugView::Albedo:    return "albedo";
			case ViewportDebugView::Voxels:    return "voxels";
			case ViewportDebugView::GlobalIllumination: return "gi";
			case ViewportDebugView::OpenShare: return "open";
			case ViewportDebugView::Probes:    return "probes";
			case ViewportDebugView::Specular:  return "specular";
			case ViewportDebugView::Diffuse:   return "diffuse";
			case ViewportDebugView::Clusters:  return "clusters";
			case ViewportDebugView::Culled:    return "culled";
			case ViewportDebugView::Wireframe: return "wireframe";
			case ViewportDebugView::PathTraced: return "pathTraced";
			case ViewportDebugView::None:      break;
		}
		return "none";
	}

	std::optional<ViewportDebugView> ViewportDebugViewFromString(std::string_view name)
	{
		for (ViewportDebugView view : { ViewportDebugView::None, ViewportDebugView::Streaming, ViewportDebugView::LOD, ViewportDebugView::Mip,
			ViewportDebugView::Motion, ViewportDebugView::Shadows, ViewportDebugView::Lighting, ViewportDebugView::AmbientOcclusion,
			ViewportDebugView::Indirect, ViewportDebugView::Luminance, ViewportDebugView::Albedo, ViewportDebugView::Voxels,
			ViewportDebugView::GlobalIllumination, ViewportDebugView::OpenShare, ViewportDebugView::Probes, ViewportDebugView::Specular,
			ViewportDebugView::Diffuse, ViewportDebugView::Clusters, ViewportDebugView::Culled, ViewportDebugView::Wireframe,
			ViewportDebugView::PathTraced })
		{
			if (name == ViewportDebugViewToString(view))
				return view;
		}
		return std::nullopt;
	}

	SceneLightingView GetLightingView(ViewportDebugView view)
	{
		switch (view)
		{
			case ViewportDebugView::Lighting:         return SceneLightingView::Lighting;
			case ViewportDebugView::AmbientOcclusion: return SceneLightingView::AmbientOcclusion;
			case ViewportDebugView::Indirect:         return SceneLightingView::Indirect;
			case ViewportDebugView::Luminance:        return SceneLightingView::Luminance;
			case ViewportDebugView::Albedo:           return SceneLightingView::Albedo;
			case ViewportDebugView::Voxels:           return SceneLightingView::Voxels;
			case ViewportDebugView::GlobalIllumination: return SceneLightingView::GlobalIllumination;
			case ViewportDebugView::OpenShare:        return SceneLightingView::OpenShare;
			case ViewportDebugView::Probes:           return SceneLightingView::Probes;
			case ViewportDebugView::Specular:         return SceneLightingView::Specular;
			case ViewportDebugView::Diffuse:          return SceneLightingView::Diffuse;
			case ViewportDebugView::Clusters:         return SceneLightingView::Clusters;
			case ViewportDebugView::None:
			case ViewportDebugView::Streaming:
			case ViewportDebugView::LOD:
			case ViewportDebugView::Mip:
			case ViewportDebugView::Motion:
			case ViewportDebugView::Shadows:
			case ViewportDebugView::Culled:
			case ViewportDebugView::Wireframe:
			case ViewportDebugView::PathTraced:       break;
		}
		return SceneLightingView::None;
	}

	std::string GetLODLegendName(size_t level, bool last, float errorPixels)
	{
		if (errorPixels > 0.0f)
			return fmt::format("LOD {}{} ({:.2f} px)", level, last ? "+" : "", errorPixels);
		return fmt::format("LOD {}{}", level, last ? "+" : "");
	}

	size_t GetClusterLegendBands(size_t bands, uint32_t capacity)
	{
		// The band of the capacity: 1 + its highest bit (1 for one light, 2 for 2-3...), as the shader's firstbithigh.
		size_t band = 0;
		for (uint32_t lights = capacity; lights > 0; lights >>= 1)
			band++;
		return std::min(bands, band + 1);
	}

	std::string GetClusterLegendName(size_t band, size_t bands, uint32_t capacity)
	{
		if (band == 0)
			return "No lights";
		const uint64_t lower = uint64_t(1) << (band - 1);
		// The last color takes every count beyond; counts stop at the capacity.
		const uint64_t upper = band + 1 >= bands ? uint64_t(capacity) : std::min<uint64_t>((uint64_t(1) << band) - 1, capacity);
		const std::string lights = lower >= upper ? fmt::format("{} light{}", upper, upper == 1 ? "" : "s") : fmt::format("{}-{} lights", lower, upper);
		if (upper != capacity)
			return lights;
		return lower >= upper ? fmt::format("{} (full)", lights) : fmt::format("{} (full at {})", lights, capacity);
	}

	std::string GetLuminanceLegendName(size_t band, size_t bands, float firstEV100)
	{
		const int first = (std::isfinite(firstEV100) ? static_cast<int>(std::floor(firstEV100)) : 0) + static_cast<int>(band);
		if (band + 1 == bands)
			return fmt::format("EV {}+", first);
		if (band == 0)
			return fmt::format("EV <{}", first + 1);
		return fmt::format("EV {}", first);
	}

	std::string GetVoxelLegendNote(const VoxelClipmap* clipmap)
	{
		if (!clipmap)
			return "No GI";
		const GlobalIlluminationLayout& layout = clipmap->GetLayout();
		uint32_t valid = 0;
		for (uint32_t level = 0; level < layout.Levels.size(); level++)
			valid += clipmap->GetLevel(level).Valid.IsEmpty() ? 0u : 1u;
		return fmt::format("levels {}, {}-{} cm, valid {} of {}", layout.Levels.size(), std::lround(layout.Levels.front().VoxelSize * 100.0f),
			std::lround(layout.Levels.back().VoxelSize * 100.0f), valid, layout.Levels.size());
	}

	std::string GetProbeLegendNote(const SceneRendererGPUStats& stats, const GlobalIlluminationLayout* layout)
	{
		if (!layout || layout->Cascades.empty())
			return "No GI";
		const glm::uvec3 grid = layout->Cascades.front().Grid;
		const std::string field = fmt::format("field {} x {} x {} m", std::lround(layout->FieldExtent.x), std::lround(layout->FieldExtent.y),
			std::lround(layout->FieldExtent.z));
		if (!stats.HasGICounters)
			return fmt::format("probes {}; {}", grid.x * grid.y * grid.z, field);
		return fmt::format("probes {}, dead {} (red); {}", stats.GILiveProbes + stats.GIDeadProbes, stats.GIDeadProbes, field);
	}

	uint32_t CountPathTracedWaitingTextures(const SceneRendererStats& stats, uint32_t coarseTextures)
	{
		return stats.RayScene.TexturesWaiting + coarseTextures;
	}

	std::string GetPathTracedViewUnavailable(const GraphicsDeviceInfo& device)
	{
		if (device.SupportsRayQuery)
			return std::string();
		return fmt::format("The path-traced view needs ray tracing. {}", device.RayQueryUnavailable);
	}

	std::string GetPathTracedViewUnavailable()
	{
		return Renderer::IsInitialized() ? GetPathTracedViewUnavailable(Renderer::GetGraphicsDevice().GetInfo()) : std::string();
	}

	std::string GetPathTracedLegendNote(const SceneRendererStats& stats, uint32_t coarseTextures, bool showNormal, const char* flipKey,
		std::string_view unavailable)
	{
		if (!unavailable.empty())
			return fmt::format("{}\nThis is the normal picture.", unavailable);
		const PathTracingStats& path = stats.PathTracing;
		if (path.Failed)
			return "The path-traced picture could not be made, most likely for want of graphics memory (the log says more).\nThis is the normal picture.";
		std::string note;
		// Nothing was traced (another scene opened while the normal picture showed): it is the normal picture and no more.
		if (showNormal && path.Samples == 0)
			return note;
		if (showNormal)
		{
			note = flipKey ? fmt::format("The normal picture: {} flips back to {} samples", flipKey, FormatSamples(path.Samples))
				: fmt::format("The normal picture; {} samples are kept", FormatSamples(path.Samples));
		}
		else if (!path.Shown)
		{
			note = "Preparing the scene for rays: this is the normal picture";
		}
		else
		{
			note = path.Finished ? fmt::format("Path traced: {} samples, finished", FormatSamples(path.Samples))
				: fmt::format("Path traced: {} of {} samples", FormatSamples(path.Samples), FormatSamples(path.MaxSamples));
			if (flipKey)
				note += fmt::format(" ({}: normal picture)", flipKey);
		}
		const uint32_t textures = CountPathTracedWaitingTextures(stats, coarseTextures);
		const uint32_t meshes = stats.RayScene.MeshesWaiting;
		if (textures > 0 || meshes > 0)
		{
			std::string waiting;
			if (textures > 0)
				waiting = fmt::format("{} texture{}", textures, textures == 1 ? "" : "s");
			if (meshes > 0)
				waiting += fmt::format("{}{} mesh{}", waiting.empty() ? "" : " and ", meshes, meshes == 1 ? "" : "es");
			note += fmt::format("\nWaiting for {}", waiting);
		}
		const std::string missing = PathTracing::DescribeMissing(path.Missing);
		if (showNormal)
			return missing.empty() ? note : fmt::format("{}\nThe path-traced one lacks: {}", note, missing);
		return missing.empty() ? note : fmt::format("{}\nNot shown: {}\nMore samples do not bring these", note, missing);
	}

	std::string GetLightingLegendNote(ViewportDebugView view, const std::optional<LightingViewStats>& stats)
	{
		if (!stats)
			return "Measuring...";
		std::string note = stats->SunToSkyRatio > 0.0f ? fmt::format("Sun : sky {:.1f} on flat ground", stats->SunToSkyRatio) : std::string("Sun : sky -");
		// The value views name their value's median, the light views their surfaces' EV100.
		if (view == ViewportDebugView::AmbientOcclusion && std::isfinite(stats->ValueMedian))
			note += fmt::format(", AO median {:.2f}", stats->ValueMedian);
		else if (view == ViewportDebugView::OpenShare && std::isfinite(stats->ValueMedian))
			note += fmt::format(", open median {:.2f}", stats->ValueMedian);
		else if (view == ViewportDebugView::Clusters)
			return std::isfinite(stats->ValueMedian) ? fmt::format("Median {:.1f}% of a cluster's capacity", stats->ValueMedian * 100.0f) : std::string("No lights in view");
		else if (view != ViewportDebugView::AmbientOcclusion && view != ViewportDebugView::OpenShare && view != ViewportDebugView::Albedo
			&& std::isfinite(stats->SurfaceEV100.y))
			note += fmt::format(", EV100 median {:.1f}", stats->SurfaceEV100.y);
		return note;
	}

	void StreamingView::Build(Scene& scene, ViewportDebugView view, const SceneCamera& camera, const LODCriteria& lod, const ViewportDebugColors& colors,
		DebugDraw& placeholders)
	{
		m_Tints.clear();
		m_Stats = {};
		// Only the streaming, LOD and mip views tint entities.
		const bool tintView = view == ViewportDebugView::Streaming || view == ViewportDebugView::LOD || view == ViewportDebugView::Mip;
		if (!tintView || !AssetManager::HasActive())
			return;

		// The proxies as the renderer will draw them this frame (its own Sync then finds nothing new), from the cached world
		// transforms; the view frustum query is the renderer's culling.
		scene.UpdateWorldTransforms();
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(AssetManager::GetActive());
		m_Visible.clear();
		renderScene.GetSpatialIndex().QueryFrustum(Frustum(camera.Projection * camera.View), m_Visible);
		m_MeshStatuses.assign(renderScene.GetMeshSlotCapacity(), AssetStatus::NotLookedUp);
		m_MaterialStatuses.assign(renderScene.GetMaterialSlotCapacity(), AssetStatus::NotLookedUp);
		if (view == ViewportDebugView::Streaming)
		{
			BuildStreaming(scene, renderScene, colors, placeholders);
		}
		else if (view == ViewportDebugView::LOD)
		{
			BuildLOD(scene, renderScene, camera, lod, colors);
		}
		else
		{
			m_MaterialShortfalls.assign(renderScene.GetMaterialSlotCapacity(), c_ShortfallNotLookedUp);
			BuildMip(scene, renderScene, colors);
		}
		m_TextureStatuses.clear();
		m_TextureShortfalls.clear();
	}

	StreamingView::AssetStatus StreamingView::GetStatus(AssetHandle handle)
	{
		// As the renderer counts pending assets: registered ones on their way; unknown ones never arrive (fallbacks).
		if (!AssetManager::IsHandleValid(handle))
			return AssetStatus::Unknown;
		const AssetState state = AssetManager::GetAssetState(handle);
		return state == AssetState::Ready ? AssetStatus::Ready : (state == AssetState::Failed ? AssetStatus::Failed : AssetStatus::Pending);
	}

	StreamingView::AssetStatus StreamingView::GetMaterialStatus(const RenderScene& renderScene, uint32_t materialSlot)
	{
		AssetStatus& cached = m_MaterialStatuses[materialSlot];
		if (cached != AssetStatus::NotLookedUp)
			return cached;

		const AssetHandle material = renderScene.GetMaterialHandle(materialSlot);
		AssetStatus status = GetStatus(material);
		if (status == AssetStatus::Unknown)
		{
			status = AssetStatus::Ready; // Drawn with the default material, which is always there
		}
		else if (status == AssetStatus::Ready)
		{
			// Its textures, which the renderer replaces with fallbacks while they load.
			if (const Ref<Material> loaded = AssetManager::PeekLoadedAsset<Material>(material))
			{
				for (AssetHandle texture : loaded->GetTextureHandles())
				{
					auto [textureStatus, inserted] = m_TextureStatuses.try_emplace(texture, AssetStatus::Unknown);
					if (inserted)
						textureStatus->second = GetStatus(texture);
					if (textureStatus->second != AssetStatus::Unknown)
						status = std::max(status, textureStatus->second);
				}
			}
		}
		cached = status;
		return status;
	}

	void StreamingView::BuildStreaming(Scene& scene, const RenderScene& renderScene, const ViewportDebugColors& colors, DebugDraw& placeholders)
	{
		for (const uint32_t proxy : m_Visible)
		{
			const uint32_t meshSlot = renderScene.GetMeshSlot(proxy);
			AssetStatus& meshStatus = m_MeshStatuses[meshSlot];
			if (meshStatus == AssetStatus::NotLookedUp)
				meshStatus = GetStatus(renderScene.GetMeshHandle(meshSlot));
			if (meshStatus == AssetStatus::Unknown)
				continue;

			const Entity entity(renderScene.GetEntity(proxy), &scene);
			if (meshStatus != AssetStatus::Ready)
			{
				// Nothing is drawn for it, so nothing can be tinted: a box stands for the mesh, of the bounds the asset pipeline
				// recorded for it (those the renderer culls it with), or a unit box without them.
				const bool failed = meshStatus == AssetStatus::Failed;
				(failed ? m_Stats.FailedEntities : m_Stats.PendingEntities)++;
				if (m_Stats.PlaceholderBoxes < c_MaxPlaceholderBoxes)
				{
					const glm::vec4 color = Opaque(failed ? colors.Failed : colors.Pending);
					const glm::mat4 world = renderScene.GetWorldTransform(proxy);
					if ((renderScene.GetProxyFlags(proxy) & RenderProxyFlags::MeshBounds) != 0)
					{
						const AABB& local = renderScene.GetLocalBounds(proxy);
						placeholders.Box(world * glm::translate(glm::mat4(1.0f), local.GetCenter()), local.GetExtents(), color);
					}
					else
					{
						placeholders.Box(world, glm::vec3(SceneBounds::c_PlaceholderExtent), color);
					}
					m_Stats.PlaceholderBoxes++;
				}
				continue;
			}

			// The materials the renderer draws the mesh with: the override, else each submesh's (the default where it has none).
			AssetStatus status = AssetStatus::Ready;
			const uint32_t overrideSlot = renderScene.GetOverrideMaterialSlot(proxy);
			if (overrideSlot != RenderScene::c_InvalidIndex)
			{
				status = GetMaterialStatus(renderScene, overrideSlot);
			}
			else if (renderScene.IsMeshLayoutKnown(meshSlot))
			{
				for (const uint32_t materialSlot : renderScene.GetSubmeshMaterialSlots(meshSlot))
					status = std::max(status, GetMaterialStatus(renderScene, materialSlot));
			}
			if (status == AssetStatus::Ready)
				continue;
			const bool failed = status == AssetStatus::Failed;
			(failed ? m_Stats.FailedEntities : m_Stats.PendingEntities)++;
			m_Tints.push_back(SceneEntityTint { entity, failed ? colors.Failed : colors.Pending });
		}
	}

	void StreamingView::BuildLOD(Scene& scene, const RenderScene& renderScene, const SceneCamera& camera, const LODCriteria& lod, const ViewportDebugColors& colors)
	{
		for (const uint32_t proxy : m_Visible)
		{
			const uint32_t meshSlot = renderScene.GetMeshSlot(proxy);
			AssetStatus& meshStatus = m_MeshStatuses[meshSlot];
			if (meshStatus == AssetStatus::NotLookedUp)
				meshStatus = GetStatus(renderScene.GetMeshHandle(meshSlot));
			if (meshStatus != AssetStatus::Ready)
				continue;
			// Ready: the mesh's level counts per submesh, from the loaded object (peeked at, not requested).
			const Ref<Mesh> mesh = AssetManager::PeekLoadedAsset<Mesh>(renderScene.GetMeshHandle(meshSlot));
			if (!mesh)
				continue;

			// The renderer chooses a level per submesh; the entity shows the most simplified one it is drawn with.
			const AABB& bounds = renderScene.GetWorldBounds(proxy);
			const float screenFraction = LODSelection::GetScreenFraction(camera, bounds.GetCenter(), glm::length(bounds.GetExtents()));
			uint32_t drawn = 0;
			float errorPixels = 0.0f;
			for (const Submesh& submesh : mesh->GetSubmeshes())
			{
				const uint32_t submeshLOD = LODSelection::SelectLOD(submesh, mesh->GetBounds(), screenFraction, lod);
				drawn = std::max(drawn, submeshLOD);
				if (MeshUtils::HasLODErrors(submesh))
				{
					const float relative = MeshUtils::GetRelativeLODError(submesh.LODs[submeshLOD].Error, mesh->GetBounds());
					errorPixels = std::max(errorPixels, LODSelection::GetErrorPixels(screenFraction, relative, lod.ViewportHeight));
				}
			}
			const size_t level = std::min<size_t>(drawn, colors.LOD.size() - 1);
			m_Stats.EntitiesPerLOD[level]++;
			m_Stats.MaxErrorPixelsPerLOD[level] = std::max(m_Stats.MaxErrorPixelsPerLOD[level], errorPixels);
			m_Tints.push_back(SceneEntityTint { Entity(renderScene.GetEntity(proxy), &scene), colors.LOD[level] });
		}
	}

	uint32_t StreamingView::GetTextureMipShortfall(AssetHandle texture)
	{
		auto [cached, inserted] = m_TextureShortfalls.try_emplace(texture, c_NoTextures);
		if (!inserted)
			return cached->second;

		const AssetStatus status = GetStatus(texture);
		if (status == AssetStatus::Pending || status == AssetStatus::Failed)
		{
			cached->second = c_Loading;
		}
		else if (status == AssetStatus::Ready)
		{
			// Peeked at, not requested: the view changes neither the texture's use nor the levels the streamer wants.
			AssetDetailLevels levels;
			const Ref<Asset> loaded = AssetManager::GetActive()->PeekLoadedAsset(texture);
			cached->second = loaded && loaded->GetDetailLevels(levels) && levels.Resident > levels.Wanted ? levels.Resident - levels.Wanted : 0;
		}
		return cached->second;
	}

	uint32_t StreamingView::GetMaterialMipShortfall(const RenderScene& renderScene, uint32_t materialSlot)
	{
		uint32_t& cached = m_MaterialShortfalls[materialSlot];
		if (cached != c_ShortfallNotLookedUp)
			return cached;

		const AssetHandle material = renderScene.GetMaterialHandle(materialSlot);
		const AssetStatus status = GetStatus(material);
		uint32_t shortfall = c_NoTextures; // An unknown material is drawn as the default material, which has no textures
		if (status == AssetStatus::Pending || status == AssetStatus::Failed)
		{
			shortfall = c_Loading;
		}
		else if (status == AssetStatus::Ready)
		{
			if (const Ref<Material> loaded = AssetManager::PeekLoadedAsset<Material>(material))
			{
				for (AssetHandle texture : loaded->GetTextureHandles())
				{
					const uint32_t textureShortfall = GetTextureMipShortfall(texture);
					if (textureShortfall != c_NoTextures)
						shortfall = shortfall == c_NoTextures ? textureShortfall : std::max(shortfall, textureShortfall);
				}
			}
		}
		cached = shortfall;
		return shortfall;
	}

	void StreamingView::BuildMip(Scene& scene, const RenderScene& renderScene, const ViewportDebugColors& colors)
	{
		for (const uint32_t proxy : m_Visible)
		{
			const uint32_t meshSlot = renderScene.GetMeshSlot(proxy);
			AssetStatus& meshStatus = m_MeshStatuses[meshSlot];
			if (meshStatus == AssetStatus::NotLookedUp)
				meshStatus = GetStatus(renderScene.GetMeshHandle(meshSlot));
			if (meshStatus != AssetStatus::Ready)
				continue; // Nothing drawn to tint (the streaming view shows those)

			// The materials the renderer draws the mesh with, as in the streaming view; the entity shows its worst texture.
			uint32_t shortfall = c_NoTextures;
			const auto add = [&shortfall](uint32_t materialShortfall)
			{
				if (materialShortfall != c_NoTextures)
					shortfall = shortfall == c_NoTextures ? materialShortfall : std::max(shortfall, materialShortfall);
			};
			const uint32_t overrideSlot = renderScene.GetOverrideMaterialSlot(proxy);
			if (overrideSlot != RenderScene::c_InvalidIndex)
			{
				add(GetMaterialMipShortfall(renderScene, overrideSlot));
			}
			else if (renderScene.IsMeshLayoutKnown(meshSlot))
			{
				for (const uint32_t materialSlot : renderScene.GetSubmeshMaterialSlots(meshSlot))
					add(GetMaterialMipShortfall(renderScene, materialSlot));
			}
			if (shortfall == c_NoTextures)
				continue;
			const size_t bucket = std::min<size_t>(shortfall, colors.Mip.size() - 1);
			m_Stats.EntitiesPerMipShortfall[bucket]++;
			m_Tints.push_back(SceneEntityTint { Entity(renderScene.GetEntity(proxy), &scene), colors.Mip[bucket] });
		}
	}

}
