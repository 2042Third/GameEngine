#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Math/Math.h"
#include "Strata/Renderer/LODSelection.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/MaterialData.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RenderDecals.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/Renderer.h"
#include "Strata/Renderer/SceneDrawKey.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Renderer/TextureStreamer.h"
#include "Strata/Renderer/TextureTable.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>

// What a frame draws, from the scene's render proxies (RenderScene): the proxies in the view frustum and the shadow
// cascades come from the spatial index; the meshes and materials they use are resolved once each, at the priority their
// use asks for; draws are gathered in parallel chunks (merged in chunk order, so the result is the same on any number of
// threads) and sorted with a radix sort on 64-bit keys into instanced batches. Instance data and material data live in
// buffers that persist between frames: only what changed is uploaded, and the draw lists (an instance index per draw)
// only where they differ from the previous frame's.

namespace Strata
{

	namespace
	{

		// How a frame uses a mesh or material slot (SceneRenderer::MarkMesh, MarkMaterial).
		constexpr uint32_t c_UseView = 1u << 0;     // Drawn: requested at Normal priority
		constexpr uint32_t c_UseHigh = 1u << 1;     // Drawn large on screen: requested at High priority
		constexpr uint32_t c_UsePrefetch = 1u << 2; // Within the prefetch distance: requested at Low priority
		constexpr uint32_t c_UseShadow = 1u << 3;   // Casts into a cascade from outside the view: drawn while resident
		constexpr uint32_t c_UseMask = 0xFu;
		// Mesh slots: the use of the mesh's submesh materials (by proxies without a material override), shifted by this.
		constexpr uint32_t c_SubmeshMaterialsShift = 4;

		// Material flags of the frame (SceneRenderer::m_MaterialFlags).
		constexpr uint32_t c_MaterialAvailable = 1u << 0; // Its data (or the default material's) is in the material buffer
		constexpr uint32_t c_MaterialDoubleSided = 1u << 1;
		constexpr uint32_t c_MaterialAlphaMask = 1u << 2;
		constexpr uint32_t c_MaterialTransparent = 1u << 3;
		// It has loaded texture maps, which stream at the level the screen needs: only its draws work out how finely their
		// texture coordinates show (VisibleMaterialUse::UVPixels).
		constexpr uint32_t c_MaterialTextured = 1u << 4;
		// Transmissive (always with c_MaterialTransparent): drawn as glass, first in the transparent pass.
		constexpr uint32_t c_MaterialTransmissive = 1u << 5;
		// A box projection: its texture coordinates are meters (but on skinned meshes, which keep theirs).
		constexpr uint32_t c_MaterialBoxProjected = 1u << 6;
		// Its draws in the view take the pixel shaders' specialization: box-projected, rippling or coated.
		constexpr uint32_t c_MaterialViewSpecialized = c_MaterialBoxProjected | (1u << 7) | (1u << 8);
		// The GPU's culling reads these flags from the material table (Include/Culling.slang).
		static_assert(c_MaterialAvailable == RenderData::c_CullMaterialAvailable && c_MaterialDoubleSided == RenderData::c_CullMaterialDoubleSided
			&& c_MaterialAlphaMask == RenderData::c_CullMaterialAlphaMask && c_MaterialTransparent == RenderData::c_CullMaterialTransparent
			&& c_MaterialTextured == RenderData::c_CullMaterialTextured && c_MaterialTransmissive == RenderData::c_CullMaterialTransmissive
			&& c_MaterialBoxProjected == RenderData::c_CullMaterialBoxProjected && c_MaterialViewSpecialized == RenderData::c_CullMaterialViewSpecialized);

		// Shadow casters further than this toward the light than a cascade's bounding sphere are flattened onto the cascade's
		// near plane (ShadowMesh.vert) instead of extending its depth range.
		constexpr float c_MaxShadowCasterDistance = 100000.0f;

		// Proxies per chunk of the parallel extraction.
		constexpr uint32_t c_ExtractionChunkSize = 2048;
		// A shadow caster is drawn into a cascade only while its light-space extent (the larger of x and y) covers at least this
		// many of the cascade's texels: smaller casters only flicker in and out of texels (SceneRendererStats::SubTexelCasters).
		constexpr float c_MinCasterTexels = 1.0f;

		// Whether a proxy's instances are drawn skinned: posed, with a mesh that has its skin stream on the GPU.
		bool IsDrawnSkinned(const RenderScene& renderScene, uint32_t proxy, const Mesh& mesh)
		{
			return (renderScene.GetProxyFlags(proxy) & RenderProxyFlags::Skinned) != 0 && mesh.IsSkinned();
		}

		// Run-length lists: consecutive proxies mostly share meshes and materials.
		void AppendMark(std::vector<std::pair<uint32_t, uint32_t>>& marks, uint32_t slot, uint32_t usage)
		{
			if (!marks.empty() && marks.back().first == slot)
				marks.back().second |= usage;
			else
				marks.emplace_back(slot, usage);
		}

		template<typename ScreenUse>
		void AppendScreenUse(std::vector<ScreenUse>& uses, uint32_t slot, float pixelSize, float uvPixels)
		{
			if (!uses.empty() && uses.back().Slot == slot)
			{
				uses.back().PixelSize = std::max(uses.back().PixelSize, pixelSize);
				uses.back().UVPixels = std::max(uses.back().UVPixels, uvPixels);
			}
			else
			{
				uses.push_back(ScreenUse { slot, pixelSize, uvPixels });
			}
		}

		// The lengths of a world transform's axes (the columns of its 3x3 part, which the rows hold one component each of).
		glm::vec3 GetAxisScale(const RenderData::AffineTransform& world)
		{
			const glm::vec3 x(world.Rows[0]);
			const glm::vec3 y(world.Rows[1]);
			const glm::vec3 z(world.Rows[2]);
			return glm::sqrt(x * x + y * y + z * z);
		}

		// Runs function(chunk) for every chunk in [0, count) on the job system's workers and the calling thread.
		template<typename Function>
		void ForEachChunk(uint32_t count, const Function& function)
		{
			JobSystem::ParallelFor(count, 1, [&function](uint32_t begin, uint32_t end)
			{
				for (uint32_t chunk = begin; chunk < end; chunk++)
					function(chunk);
			});
		}

		uint32_t ChunkCount(size_t items)
		{
			return static_cast<uint32_t>((items + c_ExtractionChunkSize - 1) / c_ExtractionChunkSize);
		}

		float MillisecondsSince(std::chrono::steady_clock::time_point start)
		{
			return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
		}

		// Half the sun's disk as a tangent: how far its rays spread per unit of distance (DirectionalLightComponent::ShadowSoftness).
		float GetSunTangent(float softness)
		{
			return std::tan(glm::radians(std::clamp(softness, 0.0f, 10.0f)) * 0.5f);
		}

	}

	void SceneRenderer::PrepareExtraction(RenderScene& renderScene)
	{
		if (renderScene.GetId() != m_RenderSceneId && m_RenderSceneId != 0 && renderScene.GetCloneSource() == m_RenderSceneId)
		{
			// A clone of the render scene the renderer drew last (a play start): the same slots, proxies and instances, so the
			// per-slot state, the uploaded draw lists, the feedback and the visibility history all hold for it.
			if (m_Feedback.RenderSceneId == m_RenderSceneId)
				m_Feedback.RenderSceneId = renderScene.GetId();
			if (m_MaterialResolution.RenderSceneId == m_RenderSceneId)
				m_MaterialResolution.RenderSceneId = renderScene.GetId();
			m_RenderSceneId = renderScene.GetId();
		}
		if (renderScene.GetId() != m_RenderSceneId)
		{
			// Another scene: its slots mean something else, and the GPU copies hold the previous scene's data.
			m_RenderSceneId = renderScene.GetId();
			m_ResetVisibility = true; // Its proxies are not those the visibility bits are of
			m_LODFades.clear();       // Nor its instances those the fades are of
			m_ClearLODFades = true;
			m_LODFadeFrame++;
			m_MeshUsage.clear();
			m_FrameMeshes.clear();
			m_MaterialUsage.clear();
			m_MaterialFlags.clear();
			m_MaterialPixelSizes.clear();
			m_MaterialUVPixels.clear();
			m_MaterialUVScales.clear();
			m_MaterialTextures.clear();
			m_ProxyStamps.clear();
			m_CasterStamps.clear();
			m_DrawInstances.clear();
			m_ShadowDrawInstances.clear();
			m_DrawArguments.clear();
			m_FullUpload = true;
		}
		else
		{
			// The meshes went with the previous frame (ReleaseFrameAssets).
			for (const uint32_t slot : m_UsedMeshSlots)
				m_MeshUsage[slot] = 0;
			for (const uint32_t slot : m_UsedMaterialSlots)
			{
				m_MaterialUsage[slot] = 0;
				m_MaterialFlags[slot] = 0;
				m_MaterialPixelSizes[slot] = 0.0f;
				m_MaterialUVPixels[slot] = 0.0f;
			}
		}
		m_UsedMeshSlots.clear();
		m_UsedMaterialSlots.clear();
		m_MeshUsage.resize(renderScene.GetMeshSlotCapacity(), 0);
		m_FrameMeshes.resize(renderScene.GetMeshSlotCapacity(), nullptr);
		m_FrameGeometry.resize(renderScene.GetMeshSlotCapacity());
		EnsureMaterialSlots(renderScene.GetMaterialSlotCapacity());

		const uint32_t proxies = renderScene.GetProxyCapacity();
		m_ProxyStamps.resize(proxies, 0);
		m_CasterStamps.resize(proxies, 0);
		if (++m_FrameStamp == 0)
		{
			// The stamps wrapped around: old ones could match again.
			std::fill(m_ProxyStamps.begin(), m_ProxyStamps.end(), 0u);
			std::fill(m_CasterStamps.begin(), m_CasterStamps.end(), 0u);
			m_FrameStamp = 1;
		}
		m_VisibleMaterials.clear();
		m_VisibleTextures.clear();
		m_DefaultMaterialFlags.reset();
	}

	void SceneRenderer::ReleaseFrameAssets()
	{
		for (const uint32_t slot : m_UsedMeshSlots)
			m_FrameMeshes[slot] = nullptr;
		m_Assets.EndFrame();
	}

	void SceneRenderer::EnsureMaterialSlots(uint32_t count)
	{
		if (m_MaterialUsage.size() >= count)
			return;
		m_MaterialUsage.resize(count, 0);
		m_MaterialFlags.resize(count, 0);
		m_MaterialPixelSizes.resize(count, 0.0f);
		m_MaterialUVPixels.resize(count, 0.0f);
		m_MaterialUVScales.resize(count, 1.0f);
		m_MaterialTextures.resize(count);
	}

	void SceneRenderer::MarkMesh(uint32_t slot, uint32_t usage)
	{
		if (m_MeshUsage[slot] == 0)
			m_UsedMeshSlots.push_back(slot);
		m_MeshUsage[slot] |= usage;
	}

	bool SceneRenderer::IsMeshInView(uint32_t slot) const
	{
		return (m_MeshUsage[slot] & (c_UseView | c_UseHigh)) != 0;
	}

	bool SceneRenderer::IsMeshCaster(uint32_t slot) const
	{
		return (m_MeshUsage[slot] & c_UseShadow) != 0;
	}

	void SceneRenderer::MarkMaterial(uint32_t slot, uint32_t usage)
	{
		if (m_MaterialUsage[slot] == 0)
			m_UsedMaterialSlots.push_back(slot);
		m_MaterialUsage[slot] |= usage;
	}

	void SceneRenderer::RemoveExcludedProxies(const RenderScene& renderScene, std::vector<uint32_t>& proxies) const
	{
		if (!m_ProxyFilter.IsActive())
			return;
		const std::span<const uint32_t> visibility = renderScene.GetProxyVisibilities();
		proxies.erase(std::remove_if(proxies.begin(), proxies.end(), [&](uint32_t proxy) { return IsProxyExcluded(visibility, proxy); }), proxies.end());
	}

	void SceneRenderer::CullView(RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Extract");
		const SpatialIndex& index = renderScene.GetSpatialIndex();
		m_VisibleProxies.clear();
		index.QueryFrustum(frustum, m_VisibleProxies);
		// Proxies left out by their visibility bits are not there for this frame: not drawn, marked or requested.
		RemoveExcludedProxies(renderScene, m_VisibleProxies);
		MarkVisibleProxies(renderScene, camera);
		MarkMeshesWithoutBounds(renderScene);

		// Prefetch what is near the camera but outside the view.
		if (!(m_Specification.PrefetchDistance > 0.0f))
			return;
		m_QueryScratch.clear();
		index.QuerySphere(camera.Position, m_Specification.PrefetchDistance, m_QueryScratch);
		for (const uint32_t proxy : m_QueryScratch)
		{
			if (m_ProxyStamps[proxy] == m_FrameStamp || IsProxyExcluded(renderScene.GetProxyVisibilities(), proxy))
				continue;
			const uint32_t overrideSlot = renderScene.GetOverrideMaterialSlot(proxy);
			MarkMesh(renderScene.GetMeshSlot(proxy), c_UsePrefetch | (overrideSlot == RenderScene::c_InvalidIndex ? c_UsePrefetch << c_SubmeshMaterialsShift : 0u));
			if (overrideSlot != RenderScene::c_InvalidIndex)
				MarkMaterial(overrideSlot, c_UsePrefetch);
		}
	}

	void SceneRenderer::MarkVisibleProxies(RenderScene& renderScene, const SceneCamera& camera)
	{
		const uint32_t visible = static_cast<uint32_t>(m_VisibleProxies.size());
		m_Stats.VisibleProxies = visible;
		m_Stats.CulledInstances = renderScene.GetStats().IndexedProxies - visible;
		m_VisibleFractions.resize(visible);

		const uint32_t chunks = ChunkCount(visible);
		if (m_Chunks.size() < chunks)
			m_Chunks.resize(chunks);
		const float highFraction = m_Specification.HighPriorityScreenFraction;
		const bool skins = renderScene.HasSkinProxies();
		m_VisibleAnimators.clear();
		m_VisibleReceivers = AABB();
		ForEachChunk(chunks, [&](uint32_t chunk)
		{
			ExtractionChunk& output = m_Chunks[chunk];
			output.MeshMarks.clear();
			output.MaterialMarks.clear();
			output.Animators.clear();
			output.Receivers = AABB();
			const uint32_t end = std::min(visible, (chunk + 1) * c_ExtractionChunkSize);
			for (uint32_t item = chunk * c_ExtractionChunkSize; item < end; item++)
			{
				const uint32_t proxy = m_VisibleProxies[item];
				m_ProxyStamps[proxy] = m_FrameStamp;
				const AABB& bounds = renderScene.GetWorldBounds(proxy);
				// Animators that only animate while seen learn that their meshes are (ReportVisibleAnimators), and that their
				// shadows fall on what is seen (FindShadowCasters).
				if (skins)
				{
					if (renderScene.GetSkinAnimator(proxy) != entt::null)
						output.Animators.push_back(renderScene.GetSkinAnimator(proxy));
					output.Receivers.Expand(bounds);
				}
				const float fraction = GetScreenFraction(camera, bounds.GetCenter(), glm::length(bounds.GetExtents()));
				m_VisibleFractions[item] = fraction;
				const uint32_t usage = fraction > highFraction ? (c_UseView | c_UseHigh) : c_UseView;
				const uint32_t overrideSlot = renderScene.GetOverrideMaterialSlot(proxy);
				AppendMark(output.MeshMarks, renderScene.GetMeshSlot(proxy), usage | (overrideSlot == RenderScene::c_InvalidIndex ? usage << c_SubmeshMaterialsShift : 0u));
				if (overrideSlot != RenderScene::c_InvalidIndex)
					AppendMark(output.MaterialMarks, overrideSlot, usage);
			}
		});
		for (uint32_t chunk = 0; chunk < chunks; chunk++)
		{
			for (const auto& [slot, usage] : m_Chunks[chunk].MeshMarks)
				MarkMesh(slot, usage);
			for (const auto& [slot, usage] : m_Chunks[chunk].MaterialMarks)
				MarkMaterial(slot, usage);
			m_VisibleAnimators.insert(m_VisibleAnimators.end(), m_Chunks[chunk].Animators.begin(), m_Chunks[chunk].Animators.end());
			m_VisibleReceivers.Expand(m_Chunks[chunk].Receivers);
		}
	}

	void SceneRenderer::MarkMeshesWithoutBounds(RenderScene& renderScene)
	{
		// A mesh whose bounds are unknown (never loaded, none recorded) may be anywhere, in view too, whatever the
		// placeholder bounds of its proxies say: it is requested as if in view while any of them is active, until it loads
		// and its layout gives them real bounds.
		for (const uint32_t slot : renderScene.GetMeshesWithoutBounds())
		{
			if (renderScene.GetIndexedUserCount(slot) == 0)
				continue;
			MarkMesh(slot, c_UseView);
			m_Stats.MeshesWithoutBounds++;
		}
	}

	void SceneRenderer::ApplyFeedback(RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Extract");
		// The slots the feedback's frame touched, as it used them (its culling ran with the mesh and material tables the scene's
		// GPU copy holds now: UsesFeedback).
		const uint32_t meshSlots = renderScene.GetMeshSlotCapacity();
		const uint32_t materialSlots = renderScene.GetMaterialSlotCapacity();
		for (const RenderData::FeedbackRecord& record : m_Feedback.Meshes)
		{
			if (record.Slot >= meshSlots || !renderScene.GetMeshHandle(record.Slot).IsValid() || (record.Use & c_UseMask) == 0)
				continue;
			MarkMesh(record.Slot, record.Use & c_UseMask);
		}
		for (const RenderData::FeedbackRecord& record : m_Feedback.Materials)
		{
			if (record.Slot >= materialSlots || !renderScene.GetMaterialHandle(record.Slot).IsValid() || (record.Use & c_UseMask) == 0)
				continue;
			MarkMaterial(record.Slot, record.Use & c_UseMask);
			// Sizes as GatherDraws records them for drawn instances (the GPU's are of its drawn instances).
			if (std::isfinite(record.Pixels) && record.Pixels > 0.0f)
				m_MaterialPixelSizes[record.Slot] = std::max(m_MaterialPixelSizes[record.Slot], record.Pixels);
			if (record.UVPixels > 0.0f && !std::isnan(record.UVPixels))
				m_MaterialUVPixels[record.Slot] = std::max(m_MaterialUVPixels[record.Slot], record.UVPixels);
		}

		// What the CPU still draws or tells in the view: the users of transparent materials (drawn sorted), and skinned
		// proxies (their animators learn that they are seen). The spatial index's test, proxy by proxy.
		m_UserScratch.clear();
		renderScene.CollectMaterialUsers(m_SceneGPU->GetTransparentMaterialSlots(), m_UserScratch);
		for (uint32_t index = 0; index < renderScene.GetSkinProxyCount(); index++)
			m_UserScratch.push_back(renderScene.GetSkinProxy(index));
		std::sort(m_UserScratch.begin(), m_UserScratch.end());
		m_UserScratch.erase(std::unique(m_UserScratch.begin(), m_UserScratch.end()), m_UserScratch.end());
		m_VisibleProxies.clear();
		for (const uint32_t proxy : m_UserScratch)
		{
			if ((renderScene.GetProxyFlags(proxy) & RenderProxyFlags::Indexed) != 0 && !IsProxyExcluded(renderScene.GetProxyVisibilities(), proxy)
				&& frustum.IsAABBVisible(renderScene.GetWorldBounds(proxy)))
				m_VisibleProxies.push_back(proxy);
		}
		MarkVisibleProxies(renderScene, camera);
		MarkMeshesWithoutBounds(renderScene);
	}

	void SceneRenderer::LayOutShadowCascades(const SceneCamera& camera)
	{
		ST_PROFILE_FUNCTION();
		m_ShadowCascadeLayout = {};
		if (!m_ShadowLight.Enabled)
			return;

		// The light's view: light view space looks along the light (FindShadowCasters casts the cascades in it).
		const glm::vec3 lightDirection = m_ShadowLight.Direction;
		const glm::vec3 up = std::abs(lightDirection.y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
		m_LightView = glm::lookAt(glm::vec3(0.0f), lightDirection, up);
		m_CameraLightPosition = glm::dmat3(glm::mat3(m_LightView)) * glm::dvec3(camera.Position);

		// The frame's view alone decides the layout (stable cascades: Renderer/ShadowCascades.h), so a turned or moved camera's
		// first frame has its final cascades.
		ShadowCascadeView view;
		view.CameraRotation = glm::mat3(glm::inverse(camera.View));
		view.Near = std::max(camera.Near, 0.01f);
		view.ShadowDistance = std::clamp(m_ShadowLight.Distance, view.Near + 0.1f, std::max(camera.Far, view.Near + 0.1f));
		view.Orthographic = camera.Orthographic;
		view.TanHalfFOV = camera.Orthographic ? 0.0f : std::tan(camera.VerticalFOV * 0.5f);
		view.OrthographicHeight = camera.Orthographic ? camera.VerticalFOV : 0.0f;
		view.Aspect = static_cast<float>(m_ViewportSize.x) / static_cast<float>(m_ViewportSize.y);
		view.CascadeCount = std::clamp(m_Specification.Quality.ShadowCascades, 1u, RenderData::c_MaxCascades);
		view.MapSize = m_ShadowMapSize;
		view.CascadeBlend = m_ShadowLight.CascadeBlend;
		view.Distribution = m_ShadowLight.Distribution;
		m_ShadowCascadeLayout = ShadowCascades::GetLayout(view);
	}

	void SceneRenderer::FindShadowCasters(RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum, RenderData::FrameConstants& frame, bool findCasters)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Extract");
		m_ShadowCasters.clear();
		m_CascadeCount = 0;
		frame.ShadowParams = glm::vec4(0.0f);
		if (!m_ShadowLight.Enabled)
			return;
		// The sun's size, which its rays need in frames without cascades too.
		frame.ShadowParams.x = GetSunTangent(m_ShadowLight.Softness);

		// The frame's layout (LayOutShadowCascades), placed here once: the CPU's caster test, the GPU's culling
		// (CullConstants::CascadeBoxes), the depth fit (GatherShadowDraws) and the cascade cache's keys all read m_Cascades, so
		// both paths cull, fit and draw the same cascades.
		const ShadowCascadeLayout& layout = m_ShadowCascadeLayout;
		const uint32_t cascadeCount = layout.CascadeCount;
		const float nearClip = std::max(camera.Near, 0.01f);
		const float farClip = std::clamp(m_ShadowLight.Distance, nearClip + 0.1f, std::max(camera.Far, nearClip + 0.1f));
		const float aspect = static_cast<float>(m_ViewportSize.x) / static_cast<float>(m_ViewportSize.y);
		const float tanHalfFOV = camera.Orthographic ? 0.0f : std::tan(camera.VerticalFOV * 0.5f);
		const glm::mat4 inverseView = glm::inverse(camera.View);
		const glm::mat3 cameraRotation(inverseView);
		const glm::vec3 lightDirection = m_ShadowLight.Direction;
		const glm::dmat3 lightRotation = glm::dmat3(glm::mat3(m_LightView));

		// Each cascade's square covers its slice's sphere by the filter's reach, centered on whole texels of absolute light space
		// (ShadowCascades::GetSquare, in double: the snapping stays stable however far the camera is from the origin), so it
		// moves texel by texel with the camera; its depth range toward the light is fitted to the casters (GatherShadowDraws).
		for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
		{
			const ShadowCascadeSlice& slice = layout.Cascades[cascade];
			const float radius = slice.Radius;
			const ShadowCascadeSquare square = ShadowCascades::GetSquare(slice, m_CameraLightPosition, lightRotation, m_ShadowMapSize);
			const glm::dvec3 lightCenter(square.Center, square.SphereZ);
			const glm::vec3 relativeCenter(lightCenter - m_CameraLightPosition);
			const glm::vec3 absoluteCenter(lightCenter);
			const float half = static_cast<float>(square.HalfSide);

			CascadeBox& box = m_Cascades[cascade];
			box.Min = glm::vec2(absoluteCenter) - half;
			box.Max = glm::vec2(absoluteCenter) + half;
			box.FarZ = absoluteCenter.z - radius;
			box.SphereNearZ = absoluteCenter.z + radius;
			box.RelativeMin = glm::vec2(relativeCenter) - half;
			box.RelativeMax = glm::vec2(relativeCenter) + half;
			box.RelativeFarZ = relativeCenter.z - radius;
			box.RelativeSphereNearZ = relativeCenter.z + radius;
			box.WorldPerTexel = static_cast<float>(slice.WorldPerTexel);
			box.Radius = radius;
			frame.CascadeSplits[cascade / 4][cascade % 4] = slice.SliceFar;
			m_Stats.Cascades[cascade] = ShadowCascadeStats { slice.SliceNear, slice.SliceFar, box.WorldPerTexel };
		}
		m_CascadeCount = cascadeCount;
		m_Stats.CascadeCount = cascadeCount;

		// The box around the part of the view the cascades cover, from the near clip to the shadow distance.
		AABB shadowedView;
		for (float distance : { nearClip, farClip })
		{
			const float halfHeight = camera.Orthographic ? camera.VerticalFOV * 0.5f : distance * tanHalfFOV;
			const float halfWidth = halfHeight * aspect;
			for (float x : { -1.0f, 1.0f })
			{
				for (float y : { -1.0f, 1.0f })
					shadowedView.Expand(camera.Position + cameraRotation * glm::vec3(x * halfWidth, y * halfHeight, -distance));
			}
		}

		// Shadows of a skinned mesh move with its animator, also when the mesh itself is out of view; the cascades reach far
		// beyond the view (spheres around its slices), so a caster out of view reports its animator only when its shadow can
		// fall on what the view shows: on the visible proxies, within the shadowed part of the view.
		const bool skins = renderScene.HasSkinProxies();
		AABB receivers;
		std::array<glm::vec4, 7> viewPlanes = {};
		if (skins)
		{
			// A feedback frame looked at some of the visible proxies only: the shadowed part of the view stands in for the
			// receivers (conservative).
			receivers = m_FeedbackFrame ? shadowedView : m_VisibleReceivers;
			receivers.Min = glm::max(receivers.Min, shadowedView.Min);
			receivers.Max = glm::min(receivers.Max, shadowedView.Max);
			for (size_t plane = 0; plane < 6; plane++)
				viewPlanes[plane] = frustum.GetPlanes()[plane];
			// The cascades end at the shadow distance: no shadow shows beyond it.
			const glm::vec3 forward = -glm::normalize(glm::vec3(inverseView[2]));
			viewPlanes[6] = glm::vec4(-forward, glm::dot(forward, glm::vec3(inverseView[3])) + farClip);
		}

		if (!findCasters)
		{
			// The GPU's culling finds the casters (and its feedback what they use): only skinned proxies out of view are
			// tested here, for their animators.
			uint32_t subTexel = 0;
			for (uint32_t index = 0; skins && index < renderScene.GetSkinProxyCount(); index++)
			{
				const uint32_t proxy = renderScene.GetSkinProxy(index);
				const uint32_t flags = renderScene.GetProxyFlags(proxy);
				if ((flags & RenderProxyFlags::CastShadows) == 0 || (flags & RenderProxyFlags::MeshBounds) == 0 || renderScene.GetInstanceCount(proxy) == 0
					|| m_ProxyStamps[proxy] == m_FrameStamp || renderScene.GetSkinAnimator(proxy) == entt::null
					|| IsProxyExcluded(renderScene.GetProxyVisibilities(), proxy))
					continue;
				const AABB lightBounds = renderScene.GetLocalBounds(proxy).Transformed(m_LightView * renderScene.GetWorldTransform(proxy));
				if (GetCascadeMask(lightBounds, subTexel) != 0 && CanShadowView(renderScene.GetWorldBounds(proxy), lightDirection, receivers, viewPlanes))
					m_VisibleAnimators.push_back(renderScene.GetSkinAnimator(proxy));
			}
			return;
		}

		// A caster shadows the cascades whose square it overlaps and whose far side it does not lie beyond; casters closer to
		// the light than a cascade's sphere are kept (its depth range grows to include them), so each cascade's volume is open
		// toward the light. The index finds candidates by their world bounds, whose extent along any axis covers that of the
		// light-space bounds tested below, so no caster is missed. The cascades' queries run as one job each (queries only
		// read the index) and merge in cascade order.
		const SpatialIndex& index = renderScene.GetSpatialIndex();
		// An empty index holds no caster: no query runs, nor the jobs that would run them (scenes of empty entities, whose
		// frames have no feedback to apply and walk the view on the CPU).
		if (index.GetCount() == 0)
			return;
		const glm::vec3 lightX(m_LightView[0][0], m_LightView[1][0], m_LightView[2][0]);
		const glm::vec3 lightY(m_LightView[0][1], m_LightView[1][1], m_LightView[2][1]);
		const glm::vec3 lightZ(m_LightView[0][2], m_LightView[1][2], m_LightView[2][2]);
		const glm::vec3 lightOffset(m_LightView[3]);
		JobSystem::ParallelFor(cascadeCount, 1, [&](uint32_t begin, uint32_t end)
		{
			for (uint32_t cascade = begin; cascade < end; cascade++)
			{
				const CascadeBox& box = m_Cascades[cascade];
				const std::array<glm::vec4, 5> planes = {
					glm::vec4(lightX, lightOffset.x - box.Min.x), glm::vec4(-lightX, box.Max.x - lightOffset.x),
					glm::vec4(lightY, lightOffset.y - box.Min.y), glm::vec4(-lightY, box.Max.y - lightOffset.y),
					glm::vec4(lightZ, lightOffset.z - box.FarZ) };
				m_CascadeQueries[cascade].clear();
				index.QueryPlanes(planes, m_CascadeQueries[cascade]);
			}
		});
		m_CasterCandidates.clear();
		for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
		{
			for (const uint32_t proxy : m_CascadeQueries[cascade])
			{
				if (m_CasterStamps[proxy] == m_FrameStamp)
					continue;
				m_CasterStamps[proxy] = m_FrameStamp;
				m_CasterCandidates.push_back(proxy);
			}
		}

		// The exact test, on the bounds of the mesh in light space, in parallel chunks merged in chunk order (the casters, the
		// assets they need and the animators they report do not depend on the threads). A caster stays in a cascade only while
		// it spans at least c_MinCasterTexels of the cascade's texels: smaller ones would only flicker in and out of texels.
		const uint32_t candidates = static_cast<uint32_t>(m_CasterCandidates.size());
		const uint32_t chunks = ChunkCount(candidates);
		if (m_Chunks.size() < chunks)
			m_Chunks.resize(chunks);
		ForEachChunk(chunks, [&](uint32_t chunk)
		{
			ExtractionChunk& output = m_Chunks[chunk];
			output.Casters.clear();
			output.MeshMarks.clear();
			output.MaterialMarks.clear();
			output.Animators.clear();
			uint32_t subTexel = 0;
			const uint32_t end = std::min(candidates, (chunk + 1) * c_ExtractionChunkSize);
			for (uint32_t item = chunk * c_ExtractionChunkSize; item < end; item++)
			{
				const uint32_t proxy = m_CasterCandidates[item];
				const uint32_t flags = renderScene.GetProxyFlags(proxy);
				if ((flags & RenderProxyFlags::CastShadows) == 0 || (flags & RenderProxyFlags::MeshBounds) == 0 || renderScene.GetInstanceCount(proxy) == 0
					|| IsProxyExcluded(renderScene.GetProxyVisibilities(), proxy))
					continue;
				const AABB lightBounds = renderScene.GetLocalBounds(proxy).Transformed(m_LightView * renderScene.GetWorldTransform(proxy));
				const uint32_t cascadeMask = GetCascadeMask(lightBounds, subTexel);
				if (cascadeMask == 0)
					continue;
				output.Casters.push_back(ShadowCaster { proxy, cascadeMask, lightBounds.Max.z });
				// The stamps and the receivers are only read here.
				if (skins && renderScene.GetSkinAnimator(proxy) != entt::null && m_ProxyStamps[proxy] != m_FrameStamp
					&& CanShadowView(renderScene.GetWorldBounds(proxy), lightDirection, receivers, viewPlanes))
					output.Animators.push_back(renderScene.GetSkinAnimator(proxy));
				const uint32_t overrideSlot = renderScene.GetOverrideMaterialSlot(proxy);
				AppendMark(output.MeshMarks, renderScene.GetMeshSlot(proxy), c_UseShadow | (overrideSlot == RenderScene::c_InvalidIndex ? c_UseShadow << c_SubmeshMaterialsShift : 0u));
				if (overrideSlot != RenderScene::c_InvalidIndex)
					AppendMark(output.MaterialMarks, overrideSlot, c_UseShadow);
			}
			output.SubTexelCasters = subTexel;
		});
		for (uint32_t chunk = 0; chunk < chunks; chunk++)
		{
			const ExtractionChunk& output = m_Chunks[chunk];
			m_ShadowCasters.insert(m_ShadowCasters.end(), output.Casters.begin(), output.Casters.end());
			for (const auto& [slot, usage] : output.MeshMarks)
				MarkMesh(slot, usage);
			for (const auto& [slot, usage] : output.MaterialMarks)
				MarkMaterial(slot, usage);
			m_VisibleAnimators.insert(m_VisibleAnimators.end(), output.Animators.begin(), output.Animators.end());
			m_Stats.SubTexelCasters += output.SubTexelCasters;
		}
	}

	uint32_t SceneRenderer::GetCascadeMask(const AABB& lightBounds, uint32_t& subTexel) const
	{
		// A caster shadows the cascades whose square it overlaps and whose far side it does not lie beyond, while it spans
		// at least c_MinCasterTexels of their texels.
		const float extent = std::max(lightBounds.Max.x - lightBounds.Min.x, lightBounds.Max.y - lightBounds.Min.y);
		uint32_t cascadeMask = 0;
		for (uint32_t cascade = 0; cascade < m_CascadeCount; cascade++)
		{
			const CascadeBox& box = m_Cascades[cascade];
			if (lightBounds.Max.x < box.Min.x || lightBounds.Min.x > box.Max.x || lightBounds.Max.y < box.Min.y || lightBounds.Min.y > box.Max.y
				|| lightBounds.Max.z < box.FarZ)
				continue;
			if (extent < c_MinCasterTexels * box.WorldPerTexel)
			{
				subTexel++;
				continue;
			}
			cascadeMask |= 1u << cascade;
		}
		return cascadeMask;
	}

	bool SceneRenderer::CanShadowView(const AABB& caster, const glm::vec3& lightDirection, const AABB& receivers, std::span<const glm::vec4> planes) const
	{
		if (!caster.IsValid() || !receivers.IsValid() || !(glm::dot(lightDirection, lightDirection) > 0.0f))
			return false;
		const glm::vec3 direction = glm::normalize(lightDirection);
		const glm::vec3 center = caster.GetCenter();
		const glm::vec3 extents = caster.GetExtents();
		// A shadow point is a caster point moved t >= 0 along the light, and lies on a receiver: so the caster's center moved t
		// lies in the receivers' box grown by the caster's extents. That bounds t (the slab test of a ray against a box).
		float first = 0.0f;
		float last = std::numeric_limits<float>::max();
		for (int axis = 0; axis < 3; axis++)
		{
			const float low = receivers.Min[axis] - extents[axis];
			const float high = receivers.Max[axis] + extents[axis];
			if (std::abs(direction[axis]) < 1.0e-6f)
			{
				if (center[axis] < low || center[axis] > high)
					return false;
				continue;
			}
			float enter = (low - center[axis]) / direction[axis];
			float exit = (high - center[axis]) / direction[axis];
			if (enter > exit)
				std::swap(enter, exit);
			first = std::max(first, enter);
			last = std::min(last, exit);
			if (first > last)
				return false;
		}
		// The caster's box swept over that stretch must reach into the view: no plane may have both ends of the sweep outside.
		const glm::vec3 from = center + direction * first;
		const glm::vec3 to = center + direction * last;
		for (const glm::vec4& plane : planes)
		{
			const glm::vec3 normal(plane);
			const float reach = std::abs(normal.x) * extents.x + std::abs(normal.y) * extents.y + std::abs(normal.z) * extents.z;
			if (std::max(glm::dot(normal, from), glm::dot(normal, to)) + plane.w + reach < 0.0f)
				return false;
		}
		return true;
	}

	uint32_t SceneRenderer::ResolveMaterialTextures(const Material& material, bool residentOnly, std::vector<ResolvedTexture>* resolved)
	{
		uint32_t appended = 0;
		const std::array<AssetHandle, MaterialGPU::c_TextureMapCount> maps = MaterialGPU::GetTextureMaps(material.GetProperties());
		for (size_t index = 0; index < maps.size(); index++)
		{
			const AssetHandle handle = maps[index];
			// A packed map several slots name (roughness and metallic, an ARM map's occlusion too) is one texture to resolve
			// and stream.
			if (!handle.IsValid() || std::find(maps.begin(), maps.begin() + index, handle) != maps.begin() + index)
				continue;
			const Ref<Texture> texture = residentOnly ? m_Assets.FindResident<Texture>(handle) : m_Assets.Resolve<Texture>(handle, AssetPriority::Normal);
			if (!texture)
				continue;
			if (resolved)
			{
				resolved->push_back(ResolvedTexture { handle, std::max(texture->GetWidth(), texture->GetHeight()), texture->GetMipCount() });
				appended++;
			}
			// Without streaming the renderer needs every level: it draws what is resident and waits for the rest.
			if (!m_Specification.TextureStreaming && texture->GetResidentLevel() > 0 && !residentOnly)
				m_Assets.CountPending(handle);
		}
		return appended;
	}

	void SceneRenderer::ResolveAssets(RenderScene& renderScene)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Extract");
		// Slot order, so the requests (and the order loads are queued in) do not depend on the order of the proxies. The GPU's
		// visibility feedback lists the slots in the order its atomics ran, different every frame: by radix (a comparison
		// sort of 10,000 material slots took a sixth of a frame's Render).
		SortIndices(m_UsedMeshSlots, m_SlotSortItems, m_SortScratch);
		for (const uint32_t slot : m_UsedMeshSlots)
		{
			const uint32_t usage = m_MeshUsage[slot];
			const AssetHandle handle = renderScene.GetMeshHandle(slot);
			Ref<Mesh> mesh;
			if ((usage & (c_UseView | c_UseHigh)) != 0)
			{
				mesh = m_Assets.Resolve<Mesh>(handle, (usage & c_UseHigh) != 0 ? AssetPriority::High : AssetPriority::Normal);
			}
			else
			{
				if ((usage & c_UsePrefetch) != 0)
					m_Assets.Prefetch(handle);
				if ((usage & c_UseShadow) != 0)
					mesh = m_Assets.FindResident<Mesh>(handle);
			}
			// Held by the resolve cache until the frame ends; RenderScene::Sync keeps the mesh's layout current. Its place in the
			// geometry pool is read once per frame (compaction moves it between frames).
			const GeometryAllocation* geometry = mesh ? mesh->GetGeometry() : nullptr;
			m_FrameMeshes[slot] = geometry ? mesh.get() : nullptr;
			if (geometry)
				m_FrameGeometry[slot] = *geometry;

			const uint32_t submeshUsage = (usage >> c_SubmeshMaterialsShift) & c_UseMask;
			if (submeshUsage != 0 && renderScene.IsMeshLayoutKnown(slot))
			{
				for (const uint32_t materialSlot : renderScene.GetSubmeshMaterialSlots(slot))
					MarkMaterial(materialSlot, submeshUsage);
			}
		}

		SortIndices(m_UsedMaterialSlots, m_SlotSortItems, m_SortScratch);
		if (!ReuseResolvedMaterials(renderScene))
			ResolveMaterials(renderScene);
	}

	bool SceneRenderer::ReuseResolvedMaterials(const RenderScene& renderScene)
	{
		const MaterialResolution& resolution = m_MaterialResolution;
		if (!resolution.Valid || resolution.RenderSceneId != m_RenderSceneId || resolution.Slots.size() != m_UsedMaterialSlots.size())
			return false;
		for (size_t index = 0; index < resolution.Slots.size(); index++)
		{
			const MaterialResolution::Slot& resolved = resolution.Slots[index];
			const uint32_t slot = m_UsedMaterialSlots[index];
			if (resolved.Index != slot || resolved.Usage != m_MaterialUsage[slot] || resolved.Handle != renderScene.GetMaterialHandle(slot))
				return false;
		}
		// The data names textures by table index, the same for a texture's life: the textures being the same objects (the
		// replay) is all the data needs.
		if (!m_Assets.Replay(resolution.Lookups))
			return false;

		for (const MaterialResolution::Slot& resolved : resolution.Slots)
		{
			if ((resolved.Usage & (c_UseView | c_UseHigh | c_UseShadow)) == 0)
			{
				// Prefetched only (not recorded): requested again as ResolveMaterials does, which keeps loads that are not done
				// on their way.
				m_Assets.Prefetch(resolved.Handle);
				continue;
			}
			m_MaterialFlags[resolved.Index] = resolved.Flags;
			if ((resolved.Usage & (c_UseView | c_UseHigh)) != 0)
				m_Stats.Materials++;
			m_Stats.ReusedMaterials++;
		}
		return true;
	}

	void SceneRenderer::ResolveMaterials(RenderScene& renderScene)
	{
		MaterialResolution& resolution = m_MaterialResolution;
		resolution.Valid = false;
		resolution.RenderSceneId = m_RenderSceneId;
		resolution.Slots.clear();
		m_ResolvedTextures.clear();
		// Frames whose materials are all loaded (none drawn as the default material) can be replayed.
		bool replayable = true;
		m_Assets.BeginRecording();
		for (const uint32_t slot : m_UsedMaterialSlots)
		{
			const uint32_t usage = m_MaterialUsage[slot];
			const AssetHandle handle = renderScene.GetMaterialHandle(slot);
			const bool drawn = (usage & (c_UseView | c_UseHigh)) != 0;
			m_MaterialTextures[slot] = {};
			resolution.Slots.push_back(MaterialResolution::Slot { slot, usage, handle, 0 });
			Ref<Material> material;
			if (drawn)
			{
				material = m_Assets.Resolve<Material>(handle, (usage & c_UseHigh) != 0 ? AssetPriority::High : AssetPriority::Normal);
			}
			else
			{
				if ((usage & c_UsePrefetch) != 0)
					m_Assets.Prefetch(handle);
				if ((usage & c_UseShadow) == 0)
					continue; // Prefetched only: nothing draws with it
				material = m_Assets.FindResident<Material>(handle);
			}

			// The material's GPU data is the render scene's GPU copy's (RenderSceneGPU), built from the same loaded objects.
			uint32_t flags = 0;
			if (material)
			{
				// The textures of what the frame draws stream at the level its draws need (VisibleTextureUse).
				const uint32_t firstTexture = static_cast<uint32_t>(m_ResolvedTextures.size());
				const uint32_t textures = ResolveMaterialTextures(*material, !drawn, drawn ? &m_ResolvedTextures : nullptr);
				m_MaterialTextures[slot] = ResolvedTextureRange { firstTexture, textures };
				flags = MaterialGPU::GetFlags(material->GetProperties()) | (textures > 0 ? c_MaterialTextured : 0u);
				m_MaterialUVScales[slot] = std::max(std::abs(material->GetProperties().UVTiling.x), std::abs(material->GetProperties().UVTiling.y));
			}
			else
			{
				// The default material stands in while the material loads (or when it never will).
				replayable = false;
				if (!m_DefaultMaterialFlags)
				{
					const Ref<Material> fallback = m_Assets.Resolve<Material>(BuiltinAssets::DefaultMaterial, AssetPriority::High);
					if (fallback)
						ResolveMaterialTextures(*fallback, false, nullptr);
					// Without an asset manager with built-in assets nothing can be drawn with this material.
					m_DefaultMaterialFlags = fallback ? MaterialGPU::GetFlags(fallback->GetProperties()) : 0u;
				}
				flags = *m_DefaultMaterialFlags;
				m_MaterialUVScales[slot] = 1.0f;
			}
			m_MaterialFlags[slot] = flags;
			resolution.Slots.back().Flags = flags;
			if (drawn && flags != 0)
				m_Stats.Materials++;
		}
		replayable = m_Assets.EndRecording(resolution.Lookups) && replayable && !resolution.Lookups.IsEmpty();
		resolution.Valid = replayable;
	}

	void SceneRenderer::BuildBatches(std::vector<SortItem>& draws, std::vector<SceneDrawBatch>& outBatches, std::vector<uint32_t>& outDrawList)
	{
		outBatches.clear();
		uint64_t batchKey = 0;
		for (const SortItem& draw : draws)
		{
			if (outBatches.empty() || draw.Key != batchKey)
			{
				batchKey = draw.Key;
				SceneDrawBatch batch;
				batch.MeshSlot = static_cast<uint32_t>((draw.Key >> SceneDrawKey::c_MeshShift) & ((1ull << SceneDrawKey::c_MeshBits) - 1));
				batch.SubmeshIndex = static_cast<uint32_t>((draw.Key >> SceneDrawKey::c_SubmeshShift) & (SceneDrawKey::c_MaxSubmeshes - 1));
				batch.LOD = static_cast<uint32_t>((draw.Key >> SceneDrawKey::c_LODShift) & (SceneDrawKey::c_MaxLODs - 1));
				batch.DoubleSided = ((draw.Key >> SceneDrawKey::c_DoubleSidedShift) & 1) != 0;
				batch.Mirrored = ((draw.Key >> SceneDrawKey::c_MirroredShift) & 1) != 0;
				batch.Skinned = ((draw.Key >> SceneDrawKey::c_SkinnedShift) & 1) != 0;
				batch.AlphaMask = ((draw.Key >> SceneDrawKey::c_AlphaMaskShift) & 1) != 0;
				batch.BoxProjected = ((draw.Key >> SceneDrawKey::c_BoxProjectedShift) & 1) != 0;
				batch.Cascade = static_cast<uint32_t>(draw.Key >> SceneDrawKey::c_CascadeShift);
				batch.FirstInstance = static_cast<uint32_t>(outDrawList.size());
				outBatches.push_back(batch);
			}
			outDrawList.push_back(draw.Value);
			outBatches.back().InstanceCount++;
		}
	}

	void SceneRenderer::GatherSelectionDraws(RenderScene& renderScene, const SceneCamera& camera, Scene& scene, std::span<const Entity> selection)
	{
		ST_PROFILE_FUNCTION();
		m_SelectionBatches.clear();
		m_SelectionProxies.clear();
		for (const Entity& entity : selection)
		{
			if (entity.GetScene() != &scene || !entity.IsValid())
				continue;
			const uint32_t proxy = renderScene.FindProxy(entity.GetHandle());
			// What the frame leaves out shows no outline either (its entity IDs are not in the buffer).
			if (proxy != RenderScene::c_InvalidIndex && !IsProxyExcluded(renderScene.GetProxyVisibilities(), proxy))
				m_SelectionProxies.push_back(proxy);
		}
		std::sort(m_SelectionProxies.begin(), m_SelectionProxies.end());
		m_SelectionProxies.erase(std::unique(m_SelectionProxies.begin(), m_SelectionProxies.end()), m_SelectionProxies.end());

		const std::span<const RenderData::InstanceData> instances = renderScene.GetInstances();
		const bool skins = renderScene.HasSkinProxies();
		for (const uint32_t proxy : m_SelectionProxies)
		{
			// What the frame draws of it: meshes and materials it resolved (none of a proxy out of view), once on the GPU.
			// A selected Mesh Renderer may have no Mesh yet: its proxy then has no slot (the passes find theirs in the spatial
			// index, which holds none of those).
			const uint32_t meshSlot = renderScene.GetMeshSlot(proxy);
			if (meshSlot == RenderScene::c_InvalidIndex)
				continue;
			const Mesh* mesh = m_FrameMeshes[meshSlot];
			const uint32_t count = renderScene.GetInstanceCount(proxy);
			if (!mesh || count == 0 || mesh->GetSubmeshes().size() != count || !m_SceneGPU->IsResident(proxy))
				continue;
			const AABB& bounds = renderScene.GetWorldBounds(proxy);
			const float fraction = GetScreenFraction(camera, bounds.GetCenter(), glm::length(bounds.GetExtents()));
			const bool mirrored = (renderScene.GetProxyFlags(proxy) & RenderProxyFlags::Mirrored) != 0;
			const bool skinned = skins && IsDrawnSkinned(renderScene, proxy, *mesh);
			const uint32_t first = renderScene.GetFirstInstance(proxy);
			const std::vector<Submesh>& submeshes = mesh->GetSubmeshes();
			for (uint32_t submeshIndex = 0; submeshIndex < count; submeshIndex++)
			{
				const uint32_t instance = first + submeshIndex;
				const uint32_t materialFlags = m_MaterialFlags[instances[instance].MaterialIndex];
				// Alpha-blended surfaces are not in the depth prepass: as the entity-ID outline, the mask leaves them out. Glass writes
				// its depth and entity ids: outlined like an opaque surface.
				if ((materialFlags & c_MaterialAvailable) == 0 || (materialFlags & (c_MaterialTransparent | c_MaterialTransmissive)) == c_MaterialTransparent)
					continue;
				const uint32_t lod = SelectLOD(*mesh, submeshes[submeshIndex], fraction);
				if (submeshIndex >= SceneDrawKey::c_MaxSubmeshes || lod >= SceneDrawKey::c_MaxLODs)
					continue;
				SceneDrawBatch batch;
				batch.MeshSlot = meshSlot;
				batch.SubmeshIndex = submeshIndex;
				batch.LOD = lod;
				batch.DoubleSided = (materialFlags & c_MaterialDoubleSided) != 0;
				batch.BoxProjected = (materialFlags & c_MaterialBoxProjected) != 0;
				batch.Mirrored = mirrored;
				batch.Skinned = skinned;
				batch.FirstInstance = static_cast<uint32_t>(m_DrawInstancesBuild.size());
				batch.InstanceCount = 1;
				m_SelectionBatches.push_back(batch);
				m_DrawInstancesBuild.push_back(RenderData::MakeDrawEntry(instance, 0));
			}
		}
	}

	void SceneRenderer::GatherDraws(RenderScene& renderScene, const SceneCamera& camera, bool opaqueDraws)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Extract");
		const uint32_t visible = static_cast<uint32_t>(m_VisibleProxies.size());
		const uint32_t chunks = ChunkCount(visible);
		const std::span<const RenderData::InstanceData> instances = renderScene.GetInstances();
		const float viewportHeight = static_cast<float>(m_ViewportSize.y);
		const bool batchAcrossMaterials = m_Specification.BatchAcrossMaterials;
		const TextureStreamingPolicy::ViewScale viewScale = TextureStreamingPolicy::GetViewScale(camera, viewportHeight);
		const bool skins = renderScene.HasSkinProxies(); // Scenes without skinned meshes skip the per-proxy checks
		// Mesh renderers smaller than this many pixels on screen are not drawn (the GPU's culling leaves out the same ones).
		const float minPixels = m_Specification.Quality.MinProjectedPixels;
		// Levels of detail that change cross-fade (LODSelection::UpdateLODFade): each opaque instance's state, written only by
		// the chunk that draws it.
		const bool fades = opaqueDraws && m_Specification.FadeLevelsOfDetail;
		const bool culledView = opaqueDraws && m_CulledViewFrame;
		if (fades)
			m_LODFades.resize(instances.size());
		const uint32_t fadeFrame = m_LODFadeFrame;
		ForEachChunk(chunks, [&](uint32_t chunk)
		{
			ExtractionChunk& output = m_Chunks[chunk];
			output.Draws.clear();
			output.Transparent.clear();
			output.MaterialScreenUses.clear();
			output.SizeCulled = 0;
			output.Culled.clear();
			// Counted in locals and stored once: a store per instance into the chunk, whose neighbours other threads write,
			// cost 100,000 instances about 0.1 ms.
			std::array<uint32_t, SceneRendererStats::c_LODStatCount> instancesPerLOD = {};
			uint32_t skipped = 0;
			uint32_t skinnedInstances = 0;
			const uint32_t end = std::min(visible, (chunk + 1) * c_ExtractionChunkSize);
			for (uint32_t item = chunk * c_ExtractionChunkSize; item < end; item++)
			{
				const uint32_t proxy = m_VisibleProxies[item];
				const uint32_t meshSlot = renderScene.GetMeshSlot(proxy);
				const Mesh* mesh = m_FrameMeshes[meshSlot];
				const uint32_t count = renderScene.GetInstanceCount(proxy);
				// Drawn once the GPU holds its instances (a new proxy may wait for a later frame's upload).
				if (!mesh || count == 0 || mesh->GetSubmeshes().size() != count || !m_SceneGPU->IsResident(proxy))
					continue;

				const AABB& bounds = renderScene.GetWorldBounds(proxy);
				const float fraction = m_VisibleFractions[item];
				if (minPixels > 0.0f && fraction * viewportHeight < minPixels)
				{
					output.SizeCulled++;
					// The culled view's boxes, where the CPU draws the view (the GPU's culling records its own: Scene/Cull.comp).
					if (culledView)
						output.Culled.push_back(proxy | (RenderData::c_CulledBySize << RenderData::c_CulledReasonShift));
					continue;
				}
				const float viewDepth = -(camera.View * glm::vec4(bounds.GetCenter(), 1.0f)).z;
				const bool mirrored = (renderScene.GetProxyFlags(proxy) & RenderProxyFlags::Mirrored) != 0;
				const bool skinned = skins && IsDrawnSkinned(renderScene, proxy, *mesh);
				const uint32_t first = renderScene.GetFirstInstance(proxy);
				const std::vector<Submesh>& submeshes = mesh->GetSubmeshes();
				// How fine its textures show (the pixels a world unit spans where it is nearest, and its axes' scales), worked
				// out at its first submesh with a textured material: materials without textures stream nothing.
				bool scaled = false;
				float worldPixels = 0.0f;
				glm::vec3 axisScale(1.0f);
				for (uint32_t submeshIndex = 0; submeshIndex < count; submeshIndex++)
				{
					const uint32_t instance = first + submeshIndex;
					const uint32_t materialSlot = instances[instance].MaterialIndex;
					const uint32_t materialFlags = m_MaterialFlags[materialSlot];
					if ((materialFlags & c_MaterialAvailable) == 0)
						continue;
					const uint32_t lod = SelectLOD(*mesh, submeshes[submeshIndex], fraction);
					if (submeshIndex >= SceneDrawKey::c_MaxSubmeshes || lod >= SceneDrawKey::c_MaxLODs)
					{
						skipped++;
						continue;
					}
					const bool transparent = (materialFlags & c_MaterialTransparent) != 0;
					// Counted where drawn: the GPU-driven path counts its own instances (SceneRendererGPUStats).
					if (opaqueDraws || transparent)
						instancesPerLOD[std::min<size_t>(lod, SceneRendererStats::c_LODStatCount - 1)]++;
					float uvPixels = 0.0f;
					if ((materialFlags & c_MaterialTextured) != 0)
					{
						if (!scaled)
						{
							worldPixels = TextureStreamingPolicy::GetWorldPixels(viewScale, bounds);
							axisScale = GetAxisScale(instances[first].World);
							scaled = true;
						}
						// A box projection lays one texture coordinate per meter of the world (before the tiling, which the textures'
						// use scales by), however the mesh is shaped or scaled.
						uvPixels = (materialFlags & c_MaterialBoxProjected) != 0 && !skinned ? worldPixels
							: TextureStreamingPolicy::GetUVPixels(worldPixels, submeshes[submeshIndex].UVDensity, axisScale);
					}
					AppendScreenUse(output.MaterialScreenUses, materialSlot, fraction * viewportHeight, uvPixels);
					const bool doubleSided = (materialFlags & c_MaterialDoubleSided) != 0;
					const bool boxProjected = (materialFlags & c_MaterialViewSpecialized) != 0;
					if (opaqueDraws || transparent)
						skinnedInstances += skinned ? 1u : 0u;
					if (transparent)
					{
						output.Transparent.push_back(TransparentDraw { viewDepth, renderScene.GetEntityID(proxy), submeshIndex, instance, meshSlot, lod, doubleSided, mirrored, skinned,
							(materialFlags & c_MaterialTransmissive) != 0, boxProjected });
						continue;
					}
					if (opaqueDraws)
					{
						const uint32_t keyMaterial = batchAcrossMaterials ? 0u : materialSlot;
						// Submeshes with one level have nothing to fade (nor any state).
						LODSelection::LODFade fade;
						if (fades && submeshes[submeshIndex].LODs.size() > 1)
						{
							fade = LODSelection::UpdateLODFade(m_LODFades[instance], lod, static_cast<uint32_t>(submeshes[submeshIndex].LODs.size()),
								instances[instance].EntityID, fadeFrame, true);
							m_LODFades[instance] = fade.State;
						}
						output.Draws.push_back(SortItem { SceneDrawKey::Make(0, false, mirrored, doubleSided, skinned, boxProjected, meshSlot, submeshIndex, lod, keyMaterial),
							RenderData::MakeDrawEntry(instance, fade.Code), 0 });
						// Both levels while the fade is under way, the old one on the pixels the new one leaves (faded levels are at most
						// 15, within the key's).
						static_assert(SceneDrawKey::c_MaxLODs > 15);
						if (fade.Code != 0)
						{
							output.Draws.push_back(SortItem { SceneDrawKey::Make(0, false, mirrored, doubleSided, skinned, boxProjected, meshSlot, submeshIndex, fade.From,
								keyMaterial),
								RenderData::MakeDrawEntry(instance, fade.Code + RenderData::c_LODFadeOutgoing), 0 });
						}
					}
				}
			}
			output.InstancesPerLOD = instancesPerLOD;
			output.Skipped = skipped;
			output.SkinnedInstances = skinnedInstances;
		});

		m_Draws.clear();
		m_Transparent.clear();
		m_CulledProxies.clear();
		uint32_t skipped = 0;
		for (uint32_t chunk = 0; chunk < chunks; chunk++)
		{
			const ExtractionChunk& output = m_Chunks[chunk];
			m_Draws.insert(m_Draws.end(), output.Draws.begin(), output.Draws.end());
			m_CulledProxies.insert(m_CulledProxies.end(), output.Culled.begin(), output.Culled.end());
			m_Transparent.insert(m_Transparent.end(), output.Transparent.begin(), output.Transparent.end());
			for (size_t lod = 0; lod < output.InstancesPerLOD.size(); lod++)
				m_Stats.InstancesPerLOD[lod] += output.InstancesPerLOD[lod];
			for (const MaterialScreenUse& use : output.MaterialScreenUses)
			{
				m_MaterialPixelSizes[use.Slot] = std::max(m_MaterialPixelSizes[use.Slot], use.PixelSize);
				m_MaterialUVPixels[use.Slot] = std::max(m_MaterialUVPixels[use.Slot], use.UVPixels);
			}
			skipped += output.Skipped;
			m_Stats.SkinnedInstances += output.SkinnedInstances;
			m_Stats.SizeCulledProxies += output.SizeCulled;
		}
		if (skipped > 0)
			m_Errors.Report(fmt::format("{} submesh instances were not drawn: more than {} submeshes or {} levels of detail in a mesh", skipped, SceneDrawKey::c_MaxSubmeshes, SceneDrawKey::c_MaxLODs));

		const auto sortStart = std::chrono::steady_clock::now();
		RadixSort(m_Draws, m_SortScratch);
		// Glass first (it writes depth and reads the copy of what the frame drew before it), then the blended surfaces; each back to
		// front, equal depths by entity, then submesh, so the order does not depend on the proxies' order.
		std::sort(m_Transparent.begin(), m_Transparent.end(), [](const TransparentDraw& a, const TransparentDraw& b)
		{
			if (a.Transmissive != b.Transmissive)
				return a.Transmissive;
			if (a.ViewDepth != b.ViewDepth)
				return a.ViewDepth > b.ViewDepth;
			return a.EntityID != b.EntityID ? a.EntityID < b.EntityID : a.SubmeshIndex < b.SubmeshIndex;
		});
		m_GlassBatchCount = static_cast<uint32_t>(std::count_if(m_Transparent.begin(), m_Transparent.end(), [](const TransparentDraw& draw) { return draw.Transmissive; }));
		m_DrawInstancesBuild.clear();
		BuildBatches(m_Draws, m_OpaqueBatches, m_DrawInstancesBuild);
		m_TransparentBatches.clear();
		for (const TransparentDraw& draw : m_Transparent)
		{
			SceneDrawBatch batch;
			batch.MeshSlot = draw.MeshSlot;
			batch.SubmeshIndex = draw.SubmeshIndex;
			batch.LOD = draw.LOD;
			batch.DoubleSided = draw.DoubleSided;
			batch.BoxProjected = draw.BoxProjected;
			batch.Mirrored = draw.Mirrored;
			batch.Skinned = draw.Skinned;
			batch.FirstInstance = static_cast<uint32_t>(m_DrawInstancesBuild.size());
			batch.InstanceCount = 1;
			m_TransparentBatches.push_back(batch);
			m_DrawInstancesBuild.push_back(draw.Instance);
		}
		m_Stats.SortMs += MillisecondsSince(sortStart);
		m_Stats.Instances = static_cast<uint32_t>(m_DrawInstancesBuild.size());
		m_Stats.OpaqueDrawCalls = static_cast<uint32_t>(m_OpaqueBatches.size());

		for (const uint32_t slot : m_UsedMaterialSlots)
		{
			if (m_MaterialPixelSizes[slot] <= 0.0f)
				continue;
			const VisibleMaterialUse use { renderScene.GetMaterialHandle(slot), m_MaterialPixelSizes[slot], m_MaterialUVScales[slot], m_MaterialUVPixels[slot] };
			m_VisibleMaterials.push_back(use);
			const ResolvedTextureRange range = m_MaterialTextures[slot];
			for (uint32_t index = range.First; index < range.First + range.Count; index++)
			{
				const ResolvedTexture& texture = m_ResolvedTextures[index];
				m_VisibleTextures.push_back(VisibleTextureUse { texture.Handle, texture.Size, texture.MipCount, use.PixelSize, use.MaxUVScale, use.UVPixels });
			}
		}
	}

	void SceneRenderer::GatherShadowDraws(RenderScene& renderScene, const SceneCamera& camera, RenderData::FrameConstants& frame, bool casterDraws)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Extract");
		m_ShadowDraws.clear();
		m_ShadowDrawInstancesBuild.clear();
		m_ShadowBatches.clear();
		if (m_CascadeCount == 0)
			return;

		// The fit's inputs (Scene/CascadeFit.comp): each cascade's square and its slice's sphere, and the nearest drawn
		// casters (the CPU's below, or those the GPU's culling finds).
		const uint32_t cascadeCount = m_CascadeCount;
		RenderData::CascadeFitConstants& fit = m_CascadeFit;
		fit = RenderData::CascadeFitConstants {};
		fit.LightView = m_LightView;
		fit.CascadeCount = cascadeCount;
		fit.CasterDepthsFromGPU = casterDraws ? 0u : 1u;
		fit.MaxCasterDistance = c_MaxShadowCasterDistance;
		for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
		{
			// Camera-relative: the shaders' positions are.
			const CascadeBox& box = m_Cascades[cascade];
			fit.Boxes[cascade] = glm::vec4(box.RelativeMin, box.RelativeMax);
			fit.Depths[cascade] = glm::vec4(box.RelativeFarZ, box.RelativeSphereNearZ, box.WorldPerTexel, box.RelativeSphereNearZ);
		}
		const float mapSize = static_cast<float>(m_ShadowMapSize);
		// The penumbra's half-width per unit of separation (Include/Shadows.slang filters at it), and the wide penumbrae's taps.
		frame.ShadowParams = glm::vec4(GetSunTangent(m_ShadowLight.Softness), 1.0f / mapSize, m_ShadowLight.CascadeBlend, static_cast<float>(cascadeCount));
		frame.ShadowBias = glm::vec4(m_ShadowLight.Bias, m_ShadowLight.NormalBias, static_cast<float>(m_Specification.Quality.ShadowFilterQuality), 0.0f);
		if (!casterDraws)
			return; // The GPU's culling draws the casters

		const uint32_t casters = static_cast<uint32_t>(m_ShadowCasters.size());
		const uint32_t chunks = ChunkCount(casters);
		if (m_Chunks.size() < chunks)
			m_Chunks.resize(chunks);
		const std::span<const RenderData::InstanceData> instances = renderScene.GetInstances();
		const bool batchAcrossMaterials = m_Specification.BatchAcrossMaterials;
		const bool skins = renderScene.HasSkinProxies(); // Scenes without skinned meshes skip the per-proxy checks
		ForEachChunk(chunks, [&](uint32_t chunk)
		{
			ExtractionChunk& output = m_Chunks[chunk];
			output.Draws.clear();
			// Accumulated in locals and stored once (see GatherDraws).
			uint32_t skipped = 0;
			std::array<float, RenderData::c_MaxCascades> casterNearZ = {};
			for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
				casterNearZ[cascade] = m_Cascades[cascade].SphereNearZ;
			const uint32_t end = std::min(casters, (chunk + 1) * c_ExtractionChunkSize);
			for (uint32_t item = chunk * c_ExtractionChunkSize; item < end; item++)
			{
				const ShadowCaster& caster = m_ShadowCasters[item];
				const uint32_t meshSlot = renderScene.GetMeshSlot(caster.Proxy);
				const Mesh* mesh = m_FrameMeshes[meshSlot];
				const uint32_t count = renderScene.GetInstanceCount(caster.Proxy);
				if (!mesh || count == 0 || mesh->GetSubmeshes().size() != count || !m_SceneGPU->IsResident(caster.Proxy))
					continue;
				// Every drawn caster extends the depth range of its cascades toward the light.
				for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
				{
					if ((caster.CascadeMask & (1u << cascade)) != 0)
						casterNearZ[cascade] = std::max(casterNearZ[cascade], caster.LightNearZ);
				}

				const AABB& bounds = renderScene.GetWorldBounds(caster.Proxy);
				const float fraction = GetScreenFraction(camera, bounds.GetCenter(), glm::length(bounds.GetExtents()));
				const bool mirrored = (renderScene.GetProxyFlags(caster.Proxy) & RenderProxyFlags::Mirrored) != 0;
				const bool skinned = skins && IsDrawnSkinned(renderScene, caster.Proxy, *mesh);
				const uint32_t first = renderScene.GetFirstInstance(caster.Proxy);
				const std::vector<Submesh>& submeshes = mesh->GetSubmeshes();
				for (uint32_t submeshIndex = 0; submeshIndex < count; submeshIndex++)
				{
					const uint32_t instance = first + submeshIndex;
					const uint32_t materialSlot = instances[instance].MaterialIndex;
					const uint32_t materialFlags = m_MaterialFlags[materialSlot];
					// Transparent surfaces cast no shadows.
					if ((materialFlags & c_MaterialAvailable) == 0 || (materialFlags & c_MaterialTransparent) != 0)
						continue;
					const uint32_t lod = SelectLOD(*mesh, submeshes[submeshIndex], fraction);
					if (submeshIndex >= SceneDrawKey::c_MaxSubmeshes || lod >= SceneDrawKey::c_MaxLODs)
					{
						skipped++;
						continue;
					}
					const bool alphaMask = (materialFlags & c_MaterialAlphaMask) != 0;
					const bool doubleSided = (materialFlags & c_MaterialDoubleSided) != 0;
					// Only alpha-masked casters run a pixel shader: the box specialization matters to them alone.
					const bool boxProjected = alphaMask && (materialFlags & c_MaterialBoxProjected) != 0;
					for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
					{
						if ((caster.CascadeMask & (1u << cascade)) != 0)
						{
							output.Draws.push_back(SortItem { SceneDrawKey::Make(cascade, alphaMask, mirrored, doubleSided, skinned, boxProjected, meshSlot, submeshIndex, lod,
								batchAcrossMaterials ? 0u : materialSlot), instance, 0 });
						}
					}
				}
			}
			output.Skipped = skipped;
			output.CasterNearZ = casterNearZ;
		});

		std::array<float, RenderData::c_MaxCascades> casterNearZ = {};
		for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
			casterNearZ[cascade] = m_Cascades[cascade].SphereNearZ;
		uint32_t skipped = 0;
		for (uint32_t chunk = 0; chunk < chunks; chunk++)
		{
			const ExtractionChunk& output = m_Chunks[chunk];
			m_ShadowDraws.insert(m_ShadowDraws.end(), output.Draws.begin(), output.Draws.end());
			for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
				casterNearZ[cascade] = std::max(casterNearZ[cascade], output.CasterNearZ[cascade]);
			skipped += output.Skipped;
		}
		if (skipped > 0)
			m_Errors.Report(fmt::format("{} shadow caster instances were not drawn: more than {} submeshes or {} levels of detail in a mesh", skipped, SceneDrawKey::c_MaxSubmeshes, SceneDrawKey::c_MaxLODs));

		// The depth range reaches from the far side of the slice's sphere to the nearest caster (CascadeFit.comp clamps it),
		// found in absolute light space.
		for (uint32_t cascade = 0; cascade < cascadeCount; cascade++)
			fit.Depths[cascade].w = static_cast<float>(static_cast<double>(casterNearZ[cascade]) - m_CameraLightPosition.z);

		const auto sortStart = std::chrono::steady_clock::now();
		RadixSort(m_ShadowDraws, m_SortScratch);
		BuildBatches(m_ShadowDraws, m_ShadowBatches, m_ShadowDrawInstancesBuild);
		m_Stats.SortMs += MillisecondsSince(sortStart);
		m_Stats.ShadowCasters = static_cast<uint32_t>(m_ShadowDrawInstancesBuild.size());
		m_Stats.ShadowDrawCalls = static_cast<uint32_t>(m_ShadowBatches.size());
	}

	void SceneRenderer::FitCascades(nvrhi::ICommandList* commandList)
	{
		commandList->writeBuffer(m_CascadeFitConstantBuffer, &m_CascadeFit, sizeof(m_CascadeFit));
		nvrhi::ComputeState state;
		state.pipeline = m_CascadeFitPipeline;
		state.bindings = { m_CascadeFitBindingSet };
		commandList->setComputeState(state);
		commandList->dispatch(1, 1, 1);
	}

	uint64_t SceneRenderer::UploadDrawList(nvrhi::ICommandList* commandList, nvrhi::IBuffer* buffer, std::vector<uint32_t>& list, std::vector<uint32_t>& uploaded, bool full)
	{
		return UploadChangedRange(commandList, buffer, list, uploaded, full);
	}

	template<typename T>
	uint64_t SceneRenderer::UploadChangedRange(nvrhi::ICommandList* commandList, nvrhi::IBuffer* buffer, std::vector<T>& list, std::vector<T>& uploaded, bool full)
	{
		const auto equal = [](const T& a, const T& b) { return std::memcmp(&a, &b, sizeof(T)) == 0; };
		size_t first = 0;
		size_t last = list.size();
		if (!full)
		{
			// The range from the first to the last entry that differs from what the buffer holds.
			const size_t common = std::min(list.size(), uploaded.size());
			first = static_cast<size_t>(std::mismatch(list.begin(), list.begin() + static_cast<ptrdiff_t>(common), uploaded.begin(), equal).first - list.begin());
			if (list.size() <= uploaded.size())
			{
				last = first;
				for (size_t index = common; index > first; index--)
				{
					if (!equal(list[index - 1], uploaded[index - 1]))
					{
						last = index;
						break;
					}
				}
			}
		}
		uint64_t bytes = 0;
		if (last > first)
		{
			bytes = (last - first) * sizeof(T);
			commandList->writeBuffer(buffer, list.data() + first, bytes, first * sizeof(T));
		}
		// The buffer now holds the new list; the old one is the scratch of the next frame's list.
		uploaded.swap(list);
		return bytes;
	}

	void SceneRenderer::ReportVisibleAnimators(Scene& scene)
	{
		if (m_VisibleAnimators.empty())
			return;
		ISkinningPoses* poses = scene.GetService<ISkinningPoses>();
		if (!poses)
			return;
		// A character's meshes and shadows name its animator several times: report each once, in a fixed order.
		std::sort(m_VisibleAnimators.begin(), m_VisibleAnimators.end());
		m_VisibleAnimators.erase(std::unique(m_VisibleAnimators.begin(), m_VisibleAnimators.end()), m_VisibleAnimators.end());
		for (const entt::entity animator : m_VisibleAnimators)
		{
			if (poses->ReportVisible(animator))
				m_Stats.StalePoses++;
		}
	}

	void SceneRenderer::UploadSceneData(nvrhi::ICommandList* commandList, bool drawListsRecreated)
	{
		ST_PROFILE_FUNCTION();
		const bool fullLists = drawListsRecreated || m_FullUpload;
		m_Stats.InstanceBytesUploaded += UploadDrawList(commandList, m_DrawListBuffer, m_DrawInstancesBuild, m_DrawInstances, fullLists);
		m_Stats.InstanceBytesUploaded += UploadDrawList(commandList, m_ShadowDrawListBuffer, m_ShadowDrawInstancesBuild, m_ShadowDrawInstances, fullLists);
		m_Stats.InstanceBytesUploaded += UploadChangedRange(commandList, m_DrawArgumentBuffer, m_DrawArgumentsBuild, m_DrawArguments, fullLists);
		m_FullUpload = false;
	}

	void SceneRenderer::CollectDecals(const RenderScene& renderScene, const SceneCamera& camera, const Frustum& frustum)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Extract");
		m_DecalCandidates.clear();
		m_DecalsFrame = false; // Until FinishDecals keeps one
		const RenderDecals& decals = renderScene.GetDecals();
		if (decals.GetCount() == 0)
			return;
		// Both draw paths walk the records on the CPU: their materials are requested here (the GPU's visibility feedback knows
		// nothing of them), and whether any is in view chooses the opaque pass's shaders.
		const std::span<const RenderData::DecalData> data = decals.GetData();
		const std::span<const glm::vec4> bounds = decals.GetBounds();
		const float viewportHeight = static_cast<float>(m_ViewportSize.y);
		const float highFraction = m_Specification.HighPriorityScreenFraction;
		const TextureStreamingPolicy::ViewScale viewScale = TextureStreamingPolicy::GetViewScale(camera, viewportHeight);
		const glm::dvec3 cameraPosition(camera.Position);
		const uint32_t materialSlots = renderScene.GetMaterialSlotCapacity();
		for (uint32_t record = 0; record < decals.GetCount(); record++)
		{
			// A record whose decal was destroyed since the last sync (RenderDecals keeps its place until then).
			const entt::entity entity = decals.GetEntity(record);
			if (entity == entt::null)
				continue;
			// What the view leaves out by its visibility bits (hidden for editing, outside a local view), as its proxies: decals are
			// surface content, not the world's light.
			if (m_ProxyFilter.IsActive() && m_ProxyFilter.Excludes(renderScene.GetVisibilityBits(entity)))
				continue;
			const glm::vec3 center(bounds[record]);
			const float radius = bounds[record].w;
			if (!frustum.IsSphereVisible(center, radius))
				continue;
			const RenderData::DecalData& decal = data[record];
			// Every switch off, or transparent: nothing to draw or request.
			if (!RenderDecals::ChangesSurfaces(decal))
				continue;
			// Beyond the distance where it has faded out (FadeEnd; 0: never).
			const float distance = static_cast<float>(glm::length(glm::dvec3(center) - cameraPosition));
			if (decal.Fades.w > 0.0f && distance - radius >= decal.Fades.w)
				continue;
			const uint32_t slot = decal.Material.x;
			if (slot >= materialSlots)
				continue;
			const float fraction = GetScreenFraction(camera, center, radius);
			MarkMaterial(slot, fraction > highFraction ? (c_UseView | c_UseHigh) : c_UseView);
			// Its textures stream as a box projection's do: the finest a texture coordinate shows where the box comes nearest,
			// along the box's longer side, where a texel spreads over the most pixels (the sparsest side decides, as for meshes:
			// TextureStreamingPolicy::GetUVPixels).
			const float worldPixels = TextureStreamingPolicy::GetWorldPixels(viewScale, AABB(center - glm::vec3(radius), center + glm::vec3(radius)));
			const float unitsPerMeter = RenderDecals::GetTextureUnitsPerMeter(decal);
			const float uvPixels = unitsPerMeter > 0.0f ? worldPixels / unitsPerMeter : worldPixels;
			m_MaterialPixelSizes[slot] = std::max(m_MaterialPixelSizes[slot], fraction * viewportHeight);
			if (std::isfinite(uvPixels))
				m_MaterialUVPixels[slot] = std::max(m_MaterialUVPixels[slot], uvPixels);
			m_DecalCandidates.push_back(record);
		}
	}

}
