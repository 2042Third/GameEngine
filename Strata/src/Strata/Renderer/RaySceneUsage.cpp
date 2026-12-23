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

	void RaySceneUsage::Reset()
	{
		m_SceneId = 0;
		m_MeshScales.clear();
		m_FoundMeshScales.clear();
		m_Materials.clear();
		m_FoundMaterials.clear();
		m_MeshVersion++;
	}

	void RaySceneUsage::ContinueAs(const RenderScene& clone)
	{
		if (m_SceneId == 0)
			return;
		m_SceneId = clone.GetId();
		m_ProxyVersion = clone.GetCloneVersions().Proxy;
		// What the scene changed after the clone was made may be in what is needed: the running cycle starts over.
		m_NextProxy = 0;
		std::fill(m_FoundMeshScales.begin(), m_FoundMeshScales.end(), 0.0f);
		std::fill(m_FoundMaterials.begin(), m_FoundMaterials.end(), Material());
	}

	void RaySceneUsage::ReadProxy(const RenderScene& scene, const RaySceneView& view, std::span<const float> uvDensities, uint32_t proxy)
	{
		constexpr uint32_t wanted = RenderProxyFlags::Active | RenderProxyFlags::Indexed;
		const uint32_t flags = scene.GetProxyFlags(proxy);
		if ((flags & (wanted | RenderProxyFlags::Skinned)) != wanted)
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
		if (count == 0 || first + count > instances.size())
		{
			// Its mesh is not known yet: it has to load.
			m_FoundMeshScales[mesh] = std::max(m_FoundMeshScales[mesh], 1.0f);
			return;
		}
		const float scale = GetLargestScale(instances[first].World);
		// Most proxies show a mesh no larger than one read before: only a new largest scale is rounded.
		if (scale > m_FoundMeshScales[mesh] * 1.0005f)
			m_FoundMeshScales[mesh] = std::max(m_FoundMeshScales[mesh], RoundScaleUp(scale));

		const float worldPixels = view.Orthographic ? view.UnitPixels : view.UnitPixels / std::max(nearest, view.Near);
		const float density = mesh < uvDensities.size() ? uvDensities[mesh] : 0.0f;
		const float uvPixels = density > 0.0f ? worldPixels * scale / density : 0.0f;
		for (uint32_t instance = first; instance < first + count; instance++)
		{
			const uint32_t slot = instances[instance].MaterialIndex;
			if (slot >= m_FoundMaterials.size())
				continue;
			Material& material = m_FoundMaterials[slot];
			material.WorldPixels = std::max(material.WorldPixels, worldPixels);
			// A density not known yet still asks for the material.
			material.UVPixels = std::max(material.UVPixels, std::max(uvPixels, std::numeric_limits<float>::min()));
		}
	}

	void RaySceneUsage::Publish()
	{
		if (m_MeshScales != m_FoundMeshScales)
		{
			m_MeshScales = m_FoundMeshScales;
			m_MeshVersion++;
		}
		m_Materials = m_FoundMaterials;
		std::fill(m_FoundMeshScales.begin(), m_FoundMeshScales.end(), 0.0f);
		std::fill(m_FoundMaterials.begin(), m_FoundMaterials.end(), Material());
	}

	void RaySceneUsage::Update(const RenderScene& scene, const RaySceneView& view, std::span<const float> uvDensities)
	{
		const uint32_t proxies = scene.GetProxyCapacity();
		bool whole = m_SceneId != scene.GetId();
		if (whole)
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
		whole = whole || !scene.GetProxyChanges(m_ProxyVersion, m_Changed);
		m_ProxyVersion = scene.GetProxyVersion();
		// A camera that went farther than the margin since the cycle began may see what the cycle passed over.
		whole = whole || (view.Reach > 0.0f && glm::distance(view.Position, m_CyclePosition) > static_cast<double>(view.Reach) * (c_ReachMargin - 1.0f));
		if (whole)
		{
			std::fill(m_FoundMeshScales.begin(), m_FoundMeshScales.end(), 0.0f);
			std::fill(m_FoundMaterials.begin(), m_FoundMaterials.end(), Material());
			for (uint32_t proxy = 0; proxy < proxies; proxy++)
				ReadProxy(scene, view, uvDensities, proxy);
			Publish();
			m_CyclePosition = view.Position;
			m_NextProxy = 0;
			m_ProxiesRead = proxies;
			return;
		}

		const uint32_t share = std::min(std::max(c_MinProxiesPerFrame, proxies / c_CycleFrames + 1), proxies - std::min(m_NextProxy, proxies));
		for (uint32_t proxy = m_NextProxy; proxy < m_NextProxy + share; proxy++)
			ReadProxy(scene, view, uvDensities, proxy);
		for (const uint32_t proxy : m_Changed)
		{
			if (proxy < proxies)
				ReadProxy(scene, view, uvDensities, proxy);
		}
		m_ProxiesRead = share + static_cast<uint32_t>(m_Changed.size());
		m_NextProxy += share;
		if (m_NextProxy >= proxies)
		{
			Publish();
			m_CyclePosition = view.Position;
			m_NextProxy = 0;
			return;
		}
		// What the cycle found so far beyond what was needed is needed now.
		bool grew = false;
		for (size_t slot = 0; slot < m_MeshScales.size(); slot++)
		{
			if (m_FoundMeshScales[slot] > m_MeshScales[slot])
			{
				m_MeshScales[slot] = m_FoundMeshScales[slot];
				grew = true;
			}
		}
		if (grew)
			m_MeshVersion++;
		for (size_t slot = 0; slot < m_Materials.size(); slot++)
		{
			m_Materials[slot].UVPixels = std::max(m_Materials[slot].UVPixels, m_FoundMaterials[slot].UVPixels);
			m_Materials[slot].WorldPixels = std::max(m_Materials[slot].WorldPixels, m_FoundMaterials[slot].WorldPixels);
		}
	}

}
