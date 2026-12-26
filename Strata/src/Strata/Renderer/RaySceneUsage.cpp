#include "stpch.h"
#include "Strata/Renderer/RaySceneUsage.h"

#include "Strata/Renderer/RenderScene.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Strata
{

	namespace
	{

		// The longest axis of an instance's transform.
		float GetLargestScale(const RenderData::AffineTransform& world)
		{
			const glm::vec3 x(world.Rows[0]);
			const glm::vec3 y(world.Rows[1]);
			const glm::vec3 z(world.Rows[2]);
			const glm::vec3 squares = x * x + y * y + z * z;
			return std::sqrt(std::max({ squares.x, squares.y, squares.z }));
		}

		// The power of two at or above a scale (a rounding error above one still counts as it).
		float RoundScaleUp(float scale)
		{
			if (!(scale > 0.0f) || !std::isfinite(scale))
				return 0.0f;
			return std::exp2(std::ceil(std::log2(scale) - 0.001f));
		}

	}

	float RaySceneUsage::GetDetailScale(const RenderData::AffineTransform& world)
	{
		return RoundScaleUp(GetLargestScale(world));
	}

	void RaySceneUsage::Reset()
	{
		m_SceneId = 0;
		m_Complete = false;
		m_Hurried = false;
		m_HurryAgain = false;
		m_NextProxy = 0;
		m_MeshScales.clear();
		m_FoundMeshScales.clear();
		m_Materials.clear();
		m_FoundMaterials.clear();
		m_MeshVersion++;
		m_MaterialVersion++;
	}

	void RaySceneUsage::StartCycle()
	{
		m_NextProxy = 0;
		std::fill(m_FoundMeshScales.begin(), m_FoundMeshScales.end(), 0.0f);
		std::fill(m_FoundMaterials.begin(), m_FoundMaterials.end(), Material());
	}

	void RaySceneUsage::ContinueAs(const RenderScene& clone)
	{
		if (m_SceneId == 0)
			return;
		m_SceneId = clone.GetId();
		m_ProxyVersion = clone.GetCloneVersions().Proxy;
		// What the scene changed after the clone was made may be in what is needed: the running cycle starts over.
		StartCycle();
	}

	void RaySceneUsage::ReadProxy(const RenderScene& scene, const RaySceneView& view, std::span<const float> uvDensities, uint32_t proxy)
	{
		constexpr uint32_t wanted = RenderProxyFlags::Active | RenderProxyFlags::Indexed;
		const uint32_t flags = scene.GetProxyFlags(proxy);
		if ((flags & wanted) != wanted)
			return;
		const uint32_t mesh = scene.GetMeshSlot(proxy);
		if (mesh >= m_MeshScales.size())
			return;

		const AABB& bounds = scene.GetWorldBounds(proxy);
		const glm::vec3 extents = (bounds.Max - bounds.Min) * 0.5f;
		const glm::vec3 center(glm::dvec3(bounds.Min) + glm::dvec3(extents) - view.Position);
		const float nearest = glm::length(glm::max(glm::abs(center) - extents, glm::vec3(0.0f)));
		if (view.Reach > 0.0f && nearest > view.Reach * c_ReachMargin)
			return;
		if (glm::length(extents) * c_ReachMargin < view.MinAngle * nearest)
			return;

		const std::span<const RenderData::InstanceData> instances = scene.GetInstances();
		const uint32_t first = scene.GetFirstInstance(proxy);
		const uint32_t count = scene.GetInstanceCount(proxy);
		// Needs beyond those known count at once.
		const auto needMesh = [&](float needed)
		{
			m_FoundMeshScales[mesh] = std::max(m_FoundMeshScales[mesh], needed);
			if (m_FoundMeshScales[mesh] > m_MeshScales[mesh])
			{
				m_MeshScales[mesh] = m_FoundMeshScales[mesh];
				m_MeshVersion++;
			}
		};
		if (count == 0 || first + count > instances.size())
		{
			needMesh(1.0f); // Its mesh is not known yet: it has to load
			return;
		}
		const float scale = GetLargestScale(instances[first].World);
		// Most proxies show a mesh no larger than one read before: only a new largest scale is rounded.
		if (scale > m_FoundMeshScales[mesh] * 1.0005f)
			needMesh(RoundScaleUp(scale));

		const float worldPixels = view.Orthographic ? view.UnitPixels : view.UnitPixels / std::max(nearest, view.Near);
		const float density = mesh < uvDensities.size() ? uvDensities[mesh] : 0.0f;
		const float uvPixels = density > 0.0f ? worldPixels * scale / density : 0.0f;
		for (uint32_t instance = first; instance < first + count; instance++)
		{
			const uint32_t slot = instances[instance].MaterialIndex;
			if (slot >= m_FoundMaterials.size())
				continue;
			// A density not known yet still asks for the material.
			const float needed = std::max(uvPixels, std::numeric_limits<float>::min());
			Material& found = m_FoundMaterials[slot];
			if (worldPixels <= found.WorldPixels && needed <= found.UVPixels)
				continue;
			found.WorldPixels = std::max(found.WorldPixels, worldPixels);
			found.UVPixels = std::max(found.UVPixels, needed);
			Material& known = m_Materials[slot];
			if (found.WorldPixels > known.WorldPixels || found.UVPixels > known.UVPixels)
			{
				known.WorldPixels = std::max(known.WorldPixels, found.WorldPixels);
				known.UVPixels = std::max(known.UVPixels, found.UVPixels);
				m_MaterialVersion++;
			}
		}
	}

	void RaySceneUsage::Publish()
	{
		if (m_MeshScales != m_FoundMeshScales)
		{
			m_MeshScales.swap(m_FoundMeshScales);
			m_MeshVersion++;
		}
		if (m_Materials != m_FoundMaterials)
		{
			m_Materials.swap(m_FoundMaterials);
			m_MaterialVersion++;
		}
		std::fill(m_FoundMeshScales.begin(), m_FoundMeshScales.end(), 0.0f);
		std::fill(m_FoundMaterials.begin(), m_FoundMaterials.end(), Material());
	}

	void RaySceneUsage::Update(const RenderScene& scene, const RaySceneView& view, std::span<const float> uvDensities)
	{
		const uint32_t proxies = scene.GetProxyCapacity();
		bool hurry = m_SceneId != scene.GetId();
		if (hurry)
		{
			Reset();
			m_SceneId = scene.GetId();
		}
		if (scene.GetMeshSlotCapacity() > m_MeshScales.size())
		{
			m_MeshScales.resize(scene.GetMeshSlotCapacity(), 0.0f);
			m_FoundMeshScales.resize(scene.GetMeshSlotCapacity(), 0.0f);
		}
		if (scene.GetMaterialSlotCapacity() > m_Materials.size())
		{
			m_Materials.resize(scene.GetMaterialSlotCapacity());
			m_FoundMaterials.resize(scene.GetMaterialSlotCapacity());
		}

		m_Changed.clear();
		hurry = hurry || !scene.GetProxyChanges(m_ProxyVersion, m_Changed);
		m_ProxyVersion = scene.GetProxyVersion();
		// A camera that went farther than the margin since the cycle began may see what the cycle passed over, and so may a view
		// that meets what is farther away or smaller.
		hurry = hurry || (view.Reach > 0.0f && glm::distance(view.Position, m_CyclePosition) > static_cast<double>(view.Reach) * (c_ReachMargin - 1.0f))
			|| (m_Reach > 0.0f && (view.Reach <= 0.0f || view.Reach > m_Reach)) || view.MinAngle < m_MinAngle;
		m_Reach = view.Reach;
		m_MinAngle = view.MinAngle;
		if (hurry && m_Hurried && m_NextProxy > 0)
			m_HurryAgain = true; // It ends first: starting over every frame, a large scene would never be read to its end
		else if (hurry)
		{
			StartCycle();
			m_Hurried = true;
		}
		if (m_NextProxy == 0)
			m_CyclePosition = view.Position;

		const uint32_t wanted = m_Hurried ? m_MaxProxiesPerFrame : std::max(c_MinProxiesPerFrame, proxies / c_CycleFrames + 1);
		const uint32_t end = static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(m_NextProxy) + wanted, proxies));
		m_ProxiesRead = 0;
		// What the share below reads anyway is read once.
		for (const uint32_t proxy : m_Changed)
		{
			if (proxy < proxies && (proxy < m_NextProxy || proxy >= end))
			{
				ReadProxy(scene, view, uvDensities, proxy);
				m_ProxiesRead++;
			}
		}
		for (uint32_t proxy = m_NextProxy; proxy < end; proxy++)
			ReadProxy(scene, view, uvDensities, proxy);
		m_ProxiesRead += end - std::min(m_NextProxy, end);
		m_NextProxy = end;
		if (m_NextProxy >= proxies)
		{
			Publish();
			m_NextProxy = 0;
			m_Complete = true;
			m_Hurried = m_HurryAgain;
			m_HurryAgain = false;
		}
	}

}
