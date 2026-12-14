#include "stpch.h"
#include "Strata/Renderer/SceneRenderer.h"

#include "Strata/Renderer/RenderDecals.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RenderSceneGPU.h"
#include "Strata/Renderer/TextureTable.h"

#include <glm/glm.hpp>

#include <cmath>
#include <span>

// Decals (DecalComponent, RenderDecals): the frame's decals in view, uploaded camera-relative with their view-space bounds, and
// their lists per light cluster, which the opaque pass's decal forms read (Include/Decals.slang). Both draw paths take the same
// list from the CPU's walk of the records (CollectDecals, SceneRendererExtraction.cpp), so they draw decals alike.

namespace Strata
{

	namespace
	{

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

	}

	void SceneRenderer::FinishDecals(const RenderScene& renderScene, const SceneCamera& camera, RenderData::FrameConstants& frame)
	{
		ST_PROFILE_FUNCTION();
		ST_PROFILE_STAGE("Render.Extract");
		m_FrameDecals.clear();
		m_FrameDecalBounds.clear();
		const RenderDecals& decals = renderScene.GetDecals();
		const std::span<const RenderData::DecalData> data = decals.GetData();
		// Uploaded camera-relative (the shaders' positions are), the subtraction in double so decals near a camera far from the
		// origin keep their place on the surfaces they lie on; the clusters' bounds are in view space.
		const glm::dvec3 cameraPosition(camera.Position);
		const glm::mat3 viewRotation(camera.View);
		for (const uint32_t record : m_DecalCandidates)
		{
			// Records keep their places between syncs (a destroyed decal's is a hole until the next), and both run after this frame's
			// sync: a record taken by CollectDecals is still there, unless something destroyed its decal in between.
			if (record >= data.size() || decals.GetEntity(record) == entt::null)
				continue;
			RenderData::DecalData decal = data[record];
			// Its material as the shaders read it: loaded, with its base color map (drawn with the default material, or before its
			// base color's coverage is known, it would cover its whole box).
			if (!m_SceneGPU->IsMaterialComplete(decal.Material.x))
				continue;
			const glm::vec3 relative(glm::dvec3(decal.AxisX.w, decal.AxisY.w, decal.AxisZ.w) - cameraPosition);
			// The box's axes (the inverse of the rows the record holds): their view-space lengths along each view axis bound it.
			const glm::mat3 box = glm::inverse(glm::transpose(glm::mat3(glm::vec3(decal.AxisX), glm::vec3(decal.AxisY), glm::vec3(decal.AxisZ))));
			const glm::vec3 extents = 0.5f * (glm::abs(viewRotation * box[0]) + glm::abs(viewRotation * box[1]) + glm::abs(viewRotation * box[2]));
			if (!IsFinite(relative) || !IsFinite(extents))
				continue;
			// A material without a normal map leaves the surface's normal: paint and grime follow the bumps under them rather than
			// flattening them.
			const RenderData::MaterialData* material = m_SceneGPU->GetMaterialData(decal.Material.x);
			if (material && material->NormalMap == TextureTable::c_FlatNormal)
				decal.Material.y &= ~RenderData::c_DecalAffectsNormal;
			// A decal that changes nothing (left with no switch) does not switch the frame to the decal forms.
			if (!RenderDecals::ChangesSurfaces(decal))
				continue;
			decal.AxisX.w = relative.x;
			decal.AxisY.w = relative.y;
			decal.AxisZ.w = relative.z;
			m_FrameDecals.push_back(decal);
			m_FrameDecalBounds.push_back(RenderData::DecalBounds { glm::vec4(viewRotation * relative, 0.0f), glm::vec4(extents, 0.0f) });
		}
		m_DecalsFrame = !m_FrameDecals.empty();
		frame.LightCounts.z = static_cast<uint32_t>(m_FrameDecals.size());
		m_Stats.Decals = static_cast<uint32_t>(m_FrameDecals.size());
		m_Stats.DecalShading = m_DecalsFrame;
	}

	void SceneRenderer::BuildDecalClusters(nvrhi::ICommandList* commandList)
	{
		// A workgroup per cluster (Scene/DecalClusters.comp): x the screen tile, y the depth slice (at most 64 x 64 x 64 clusters,
		// within the dispatch limits).
		const glm::uvec3 grid = m_Specification.LightClusterGrid;
		nvrhi::ComputeState state;
		state.pipeline = m_DecalClusterPipeline;
		state.bindings = { m_DecalClusterBindingSet };
		commandList->setComputeState(state);
		commandList->dispatch(grid.x * grid.y, grid.z, 1);
	}

}
