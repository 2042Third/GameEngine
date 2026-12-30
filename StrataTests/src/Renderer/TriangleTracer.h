#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// The reference global illumination's measures are judged against (Docs/DeveloperGuide.md, "Global illumination": Measures and
// references): a CPU path tracer over a scene's own triangles, independent of the renderer's voxels, probes and shaders.
namespace Strata
{
	class Scene;
}

namespace Strata::Tests
{

	// Runs work(0) to work(count - 1) on up to 16 threads (the machine's cores), each index once, and returns when all are done.
	// The work must not use doctest's assertions (they are not thread-safe) and must write only its own index's results.
	void ParallelFor(size_t count, const std::function<void(size_t)>& work);

	// A point of a surface (or of space) and the normal of the hemisphere whose light is measured there.
	struct TracePoint
	{
		glm::vec3 Point { 0.0f };
		glm::vec3 Normal { 0.0f, 1.0f, 0.0f };
	};

	// What the tracer found where a ray first meets the scene.
	struct TraceHit
	{
		float Distance = 0.0f;
		glm::vec3 Normal { 0.0f };   // The geometric normal of the side the ray met
		bool FrontFace = true;       // The ray met the triangle's front (counter-clockwise) side
		glm::vec3 Albedo { 0.0f };   // Diffuse reflectance: the base color times one minus metallic (0 for unlit materials)
		glm::vec3 Emission { 0.0f }; // Emitted luminance in nits (EmissiveColor times EmissiveIntensity)
	};

	// The scene as the global illumination's field should see it, path traced: Lambertian surfaces of the meshes' full-detail
	// triangles (each submesh's material, or the MeshRenderer's), lit by the scene's brightest active directional light (a
	// point-like sun, always shadowed: the renderer's frame takes the brightest as its sun and draws no other), its sky (the constant ambient color, or the procedural sky's gradient as
	// IBL/ProceduralSky.comp computes it, times the sky's intensity; Strata's ambient default without a sky entity, as the
	// renderer's frame takes it) and emissive surfaces. A ray that meets a face from behind ends there (absorbed), unless its
	// material is double-sided. What it measures is what the gi view shows: the luminance a white Lambertian surface at a point
	// would have from everything but the lights' direct light at that point, E / pi (E the irradiance of the point's
	// hemisphere), with one bounce (the light the first surfaces hit reflect from the sun or emit, plus the sky) or every bounce.
	//
	// What it does not model, and refuses (Build fails, naming it): textures (base color, emissive and alpha maps), alpha-masked or
	// blended materials, transmission, an environment map, the atmosphere, the procedural sky's sun disk (SunIntensity above
	// 0: the directional light is the sun), active point, spot and rect lights (the field takes local lights), skinned meshes
	// (SkinComponent: it would trace the bind pose) and meshes that cast no shadow (it shadows the sun with every triangle).
	// A scene with no light of its own is traced with the default ambient alone: an editor view's preview lighting
	// (SceneRenderOptions::PreviewEnvironment) is not modelled. The procedural sky is the gradient itself, while the field reads the sky's cube at
	// a blurred level (ST_GI_SKY_LEVEL): about a hundredth of the sky's light moves across the horizon.
	class TriangleTracer
	{
	public:
		// Every bounce: paths of up to this many surfaces (the throughput of the rooms' albedos is under a thousandth by then).
		static constexpr uint32_t c_EveryBounce = 16;

		// The scene's active MeshRenderer entities (meshes and materials loaded synchronously through the scene's asset manager),
		// its sun and its sky, in world space now. Null, with the reason in `error`, when the scene holds something it does not
		// model (above) or a mesh or material does not load.
		static std::optional<TriangleTracer> Build(Scene& scene, std::string* error);

		// E / pi at the point (RGB, nits), averaged over `paths` cosine-weighted paths from a generator seeded with `seed`: the
		// same arguments give the same value. `bounces`: 1 for one bounce, c_EveryBounce for every bounce.
		glm::vec3 Trace(const TracePoint& point, uint32_t bounces, uint32_t paths, uint64_t seed) const;
		// Trace for every point, in parallel (ParallelFor), point i seeded with seed + i.
		std::vector<glm::vec3> TraceAll(const std::vector<TracePoint>& points, uint32_t bounces, uint32_t paths, uint64_t seed) const;

		// The nearest surface a ray from `origin` along the unit `direction` meets beyond `minimum` and before `maximum`.
		std::optional<TraceHit> Intersect(const glm::vec3& origin, const glm::vec3& direction, float minimum = 1e-5f,
			float maximum = 1e30f) const;
		// Whether the sun reaches the point (its light on the normal's side, nothing in the way): what the lit image adds there
		// directly, which the gi view leaves out.
		bool IsSunlit(const TracePoint& point) const;
		// The surface the point lies on, facing along its normal: what a short ray back from `tolerance` off it meets within twice
		// that, if it is a front face. None for points that fall into an opening or inside an object.
		std::optional<TraceHit> FindSurface(const TracePoint& point, float tolerance = 0.01f) const;

		// The sky's radiance in a direction (nits).
		glm::vec3 GetSky(const glm::vec3& direction) const;
		size_t GetTriangleCount() const { return m_Triangles.size(); }
		const glm::vec3& GetSunDirection() const { return m_SunDirection; }
		const glm::vec3& GetSunIlluminance() const { return m_SunIlluminance; }

	private:
		struct Material
		{
			glm::vec3 Albedo { 0.0f };
			glm::vec3 Emission { 0.0f };
			bool DoubleSided = false;
		};
		struct Triangle
		{
			glm::vec3 A { 0.0f };
			glm::vec3 EdgeB { 0.0f }; // B - A
			glm::vec3 EdgeC { 0.0f }; // C - A
			glm::vec3 Normal { 0.0f }; // Unit, toward the front (counter-clockwise) side
			uint32_t Material = 0;
		};
		struct Node
		{
			glm::vec3 Minimum { 0.0f };
			glm::vec3 Maximum { 0.0f };
			uint32_t First = 0; // A leaf's first triangle, an inner node's first child (the second follows it)
			uint32_t Count = 0; // A leaf's triangles; 0 for an inner node
		};
		enum class SkyKind : uint8_t
		{
			Constant = 0,
			Procedural
		};

		void BuildHierarchy();
		void BuildNode(uint32_t node, uint32_t first, uint32_t count, uint32_t depth);
		bool IsOccluded(const glm::vec3& origin, const glm::vec3& direction) const;

		std::vector<Triangle> m_Triangles;
		std::vector<Material> m_Materials;
		std::vector<Node> m_Nodes;
		glm::vec3 m_SunDirection { 0.0f, -1.0f, 0.0f }; // The direction the sunlight travels
		glm::vec3 m_SunIlluminance { 0.0f };            // Lux on a surface facing the sun (0: no sun)
		SkyKind m_Sky = SkyKind::Constant;
		glm::vec3 m_SkyColor { 0.0f };                  // The constant sky's radiance
		glm::vec3 m_Zenith { 0.0f };
		glm::vec3 m_Horizon { 0.0f };
		glm::vec3 m_Ground { 0.0f };
	};

}
