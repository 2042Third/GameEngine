#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	class RenderScene;

	namespace RenderData
	{

		struct AffineTransform;

	}

	// Where rays start and how far what they meet matters (RayTracingScene).
	struct RaySceneView
	{
		glm::dvec3 Position = glm::dvec3(0.0);
		float Reach = 0.0f;      // Meters rays go from the camera (0: no limit)
		float MinAngle = 0.0f;   // Bounding spheres seen under a smaller radius (radians) are left out (0: none are)
		float UnitPixels = 0.0f; // Pixels a meter spans one meter away (TextureStreamingPolicy::ViewScale)
		float Near = 0.1f;
		bool Orthographic = false; // UnitPixels anywhere, whatever the distance
	};

	// What the ray tracing scene needs of a scene's meshes and materials: per mesh slot the largest scale any proxy in reach shows it
	// at (its level of detail's error grows with it), per material slot how finely its textures show. What changed
	// (RenderScene::GetProxyChanges) counts at once, and a share of the proxies is read again every frame, so what left the reach, or
	// came into it as the camera moved, is known within a cycle. Needs grow at once and shrink at a cycle's end. A new scene, a camera
	// that jumped and a view that meets more than before start a cycle that takes no more frames than it must, of
	// c_MaxProxiesPerFrame each. A still scene's frame costs its share: c_MinProxiesPerFrame proxies up to 131,072 of them, and
	// beyond that a c_CycleFrames'th of the scene. Reads only the render scene: no device, no assets.
	class RaySceneUsage
	{
	public:
		// The proxies a frame reads again: at least this many, and enough for a cycle of c_CycleFrames.
		static constexpr uint32_t c_MinProxiesPerFrame = 1024;
		static constexpr uint32_t c_CycleFrames = 128;
		// The most a frame of a cycle in a hurry reads (about 1.4 ms on the reference machine): scenes up to this size are known in
		// the frame they come.
		static constexpr uint32_t c_MaxProxiesPerFrame = 131'072;

		explicit RaySceneUsage(uint32_t maxProxiesPerFrame = c_MaxProxiesPerFrame)
			: m_MaxProxiesPerFrame(maxProxiesPerFrame) {}
		// Proxies count from this much farther than rays reach, so that one is ready when the camera comes near.
		static constexpr float c_ReachMargin = 1.25f;

		// The scale a level of detail is chosen for: an instance's longest axis, rounded up to a power of two so that an animated
		// scale changes it seldom (0 for one without a size).
		static float GetDetailScale(const RenderData::AffineTransform& world);

		struct Material
		{
			float UVPixels = 0.0f;    // Pixels a unit of its texture coordinates spans where it shows nearest (0: it is not needed)
			float WorldPixels = 0.0f; // ...and a meter of the world: what a box projection's tiles follow

			bool operator==(const Material&) const = default;
		};

		// Follows the scene (synced). `uvDensities`: per mesh slot the fewest texture coordinate units per unit of the mesh along its
		// surfaces (0: not known yet).
		void Update(const RenderScene& scene, const RaySceneView& view, std::span<const float> uvDensities);
		// Forgets everything: the next update starts anew.
		void Reset();
		// Goes on with a clone of the scene (RenderScene::CopyIntoScene), whose slots and proxies are the same.
		void ContinueAs(const RenderScene& clone);

		// The largest scale the mesh shows at, rounded up to a power of two (an animated scale changes it seldom); 0 when no proxy
		// needs the mesh.
		float GetMeshScale(uint32_t slot) const { return slot < m_MeshScales.size() ? m_MeshScales[slot] : 0.0f; }
		Material GetMaterial(uint32_t slot) const { return slot < m_Materials.size() ? m_Materials[slot] : Material(); }
		uint32_t GetMeshSlotCount() const { return static_cast<uint32_t>(m_MeshScales.size()); }
		uint32_t GetMaterialSlotCount() const { return static_cast<uint32_t>(m_Materials.size()); }
		// Changes whenever a mesh's scale does, and whenever a material's need does.
		uint64_t GetMeshVersion() const { return m_MeshVersion; }
		uint64_t GetMaterialVersion() const { return m_MaterialVersion; }
		// Whether every proxy was read since the scene came.
		bool IsComplete() const { return m_Complete; }
		// The proxies the latest update read.
		uint32_t GetProxiesRead() const { return m_ProxiesRead; }
	private:
		void ReadProxy(const RenderScene& scene, const RaySceneView& view, std::span<const float> uvDensities, uint32_t proxy);
		void StartCycle();
		// A cycle ended: what it found is what is needed.
		void Publish();
	private:
		uint64_t m_SceneId = 0; // 0: nothing was read
		uint64_t m_ProxyVersion = 0;
		uint32_t m_MaxProxiesPerFrame;
		bool m_Complete = false;
		bool m_Hurried = false;                       // The running cycle takes no more frames than it must
		bool m_HurryAgain = false;                    // ...and so must the next: what called for it came during the running one
		glm::dvec3 m_CyclePosition = glm::dvec3(0.0); // The camera's at the cycle's start
		float m_Reach = 0.0f;                         // The latest view's
		float m_MinAngle = 0.0f;
		uint32_t m_NextProxy = 0;
		uint32_t m_ProxiesRead = 0;
		uint64_t m_MeshVersion = 1;
		uint64_t m_MaterialVersion = 1;
		// What is needed, and what the running cycle found so far.
		std::vector<float> m_MeshScales;
		std::vector<float> m_FoundMeshScales;
		std::vector<Material> m_Materials;
		std::vector<Material> m_FoundMaterials;
		std::vector<uint32_t> m_Changed;
	};

}
