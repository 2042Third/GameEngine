#include "Renderer/TriangleTracer.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"

#include <glm/gtc/constants.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>
#include <unordered_map>

namespace Strata::Tests
{

	namespace
	{

		constexpr uint32_t c_LeafTriangles = 4;
		constexpr uint32_t c_MaxDepth = 48;
		constexpr uint32_t c_MaxThreads = 16;
		// How far a path's next ray starts off the surface it leaves, along its normal (meters): above float's spacing of the
		// test scenes' coordinates (within 100 m: under 1e-5) and far below their thinnest gap (a centimeter).
		constexpr float c_SurfaceOffset = 2e-4f;

		// A 64-bit linear congruential generator (Knuth's MMIX constants); its top 24 bits make the floats, as
		// TraceCornellReference's.
		class PathRandom
		{
		public:
			explicit PathRandom(uint64_t seed)
				: m_State(seed * 6364136223846793005ull + 1442695040888963407ull)
			{
			}

			float Next()
			{
				m_State = m_State * 6364136223846793005ull + 1442695040888963407ull;
				return static_cast<float>((m_State >> 40) & 0xFFFFFFu) / 16777216.0f;
			}

		private:
			uint64_t m_State;
		};

		// A cosine-weighted direction around the unit `normal`.
		glm::vec3 SampleCosine(const glm::vec3& normal, PathRandom& random)
		{
			const float u1 = random.Next();
			const float u2 = random.Next();
			const float radius = std::sqrt(u1);
			const float angle = glm::two_pi<float>() * u2;
			const glm::vec3 helper = std::abs(normal.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
			const glm::vec3 tangent = glm::normalize(glm::cross(helper, normal));
			const glm::vec3 bitangent = glm::cross(normal, tangent);
			return glm::normalize(tangent * (radius * std::cos(angle)) + bitangent * (radius * std::sin(angle)) + normal * std::sqrt(std::max(0.0f, 1.0f - u1)));
		}

		// The distance along a ray to where it enters a box (0 from inside), or infinity when it misses it within `maximum`.
		float EnterBox(const glm::vec3& origin, const glm::vec3& inverse, const glm::vec3& minimum, const glm::vec3& maximum, float limit)
		{
			const glm::vec3 first = (minimum - origin) * inverse;
			const glm::vec3 second = (maximum - origin) * inverse;
			const glm::vec3 nearer = glm::min(first, second);
			const glm::vec3 farther = glm::max(first, second);
			const float enter = std::max({ nearer.x, nearer.y, nearer.z, 0.0f });
			const float leave = std::min({ farther.x, farther.y, farther.z, limit });
			return enter <= leave ? enter : std::numeric_limits<float>::infinity();
		}

		float Luminance(const glm::vec3& color)
		{
			return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
		}

	}

	void ParallelFor(size_t count, const std::function<void(size_t)>& work)
	{
		const uint32_t cores = std::max(1u, std::thread::hardware_concurrency());
		const size_t threadCount = std::min<size_t>(std::min(cores, c_MaxThreads), count);
		if (threadCount <= 1)
		{
			for (size_t index = 0; index < count; index++)
				work(index);
			return;
		}
		std::atomic<size_t> next = 0;
		const auto run = [&]()
		{
			for (size_t index = next.fetch_add(1); index < count; index = next.fetch_add(1))
				work(index);
		};
		std::vector<std::thread> threads;
		threads.reserve(threadCount - 1);
		for (size_t thread = 1; thread < threadCount; thread++)
			threads.emplace_back(run);
		run();
		for (std::thread& thread : threads)
			thread.join();
	}

	std::optional<TriangleTracer> TriangleTracer::Build(Scene& scene, std::string* error)
	{
		const auto fail = [&](const std::string& reason) -> std::optional<TriangleTracer>
		{
			if (error)
				*error = reason;
			return std::nullopt;
		};
		AssetManagerBase* assets = scene.GetAssetManager();
		if (!assets)
			return fail("the scene has no asset manager");
		TriangleTracer tracer;
		std::unordered_map<AssetHandle, uint32_t> materialIndices;
		const auto addMaterial = [&](AssetHandle handle, std::string& outReason) -> std::optional<uint32_t>
		{
			const AssetHandle resolved = handle.IsValid() ? handle : BuiltinAssets::DefaultMaterial;
			const auto found = materialIndices.find(resolved);
			if (found != materialIndices.end())
				return found->second;
			const Ref<Strata::Material> material = assets->LoadAssetSync<Strata::Material>(resolved);
			if (!material)
			{
				outReason = fmt::format("material {} does not load", resolved.ToString());
				return std::nullopt;
			}
			const MaterialProperties& properties = material->GetProperties();
			if (properties.BaseColorMap.IsValid() || properties.EmissiveMap.IsValid())
			{
				outReason = fmt::format("material {} has a base color or emissive map (textures are not traced)", resolved.ToString());
				return std::nullopt;
			}
			if (properties.AlphaMode != MaterialAlphaMode::Opaque || properties.Transmission > 0.0f)
			{
				outReason = fmt::format("material {} is not opaque (alpha-masked, blended and transmissive surfaces are not traced)", resolved.ToString());
				return std::nullopt;
			}
			Material traced;
			// Unlit surfaces reflect nothing: the field's voxels take their emission only.
			traced.Albedo = properties.Unlit ? glm::vec3(0.0f) : glm::vec3(properties.BaseColor) * (1.0f - std::clamp(properties.Metallic, 0.0f, 1.0f));
			traced.Emission = properties.EmissiveColor * properties.EmissiveIntensity;
			traced.DoubleSided = properties.DoubleSided;
			const uint32_t index = static_cast<uint32_t>(tracer.m_Materials.size());
			tracer.m_Materials.push_back(traced);
			materialIndices.emplace(resolved, index);
			return index;
		};

		auto& registry = scene.GetRegistry();
		// Local lights: the field takes their light, which the tracer would leave out.
		const auto findActive = [&](auto view) -> std::optional<Entity>
		{
			for (const entt::entity handle : view)
			{
				const Entity entity(handle, &scene);
				if (scene.IsActiveInHierarchy(entity))
					return entity;
			}
			return std::nullopt;
		};
		if (const std::optional<Entity> light = findActive(registry.view<PointLightComponent>()))
			return fail(fmt::format("'{}' is a point light (local lights are not traced)", light->GetName()));
		if (const std::optional<Entity> light = findActive(registry.view<SpotLightComponent>()))
			return fail(fmt::format("'{}' is a spot light (local lights are not traced)", light->GetName()));
		if (const std::optional<Entity> light = findActive(registry.view<RectLightComponent>()))
			return fail(fmt::format("'{}' is a rect light (local lights are not traced)", light->GetName()));
		for (const entt::entity handle : registry.view<MeshRendererComponent>())
		{
			const Entity entity(handle, &scene);
			if (!scene.IsActiveInHierarchy(entity))
				continue;
			const MeshRendererComponent& renderer = registry.get<MeshRendererComponent>(handle);
			if (!renderer.Mesh.IsValid())
				continue;
			if (registry.all_of<SkinComponent>(handle))
				return fail(fmt::format("'{}' is skinned (not traced: its pose is not the bind pose the mesh holds)", entity.GetName()));
			if (!renderer.CastShadows)
				return fail(fmt::format("'{}' casts no shadow (not traced: every triangle shadows the sun)", entity.GetName()));
			const Ref<Mesh> mesh = assets->LoadAssetSync<Mesh>(renderer.Mesh);
			if (!mesh)
				return fail(fmt::format("the mesh {} of '{}' does not load", renderer.Mesh.ToString(), entity.GetName()));
			const glm::mat4 world = scene.GetWorldTransform(entity);
			// A mirroring transform turns the triangles' winding: their front faces stay the side their normals point to.
			const bool mirrored = glm::determinant(glm::mat3(world)) < 0.0f;
			const std::vector<glm::vec3>& positions = mesh->GetPositions();
			const std::vector<uint32_t>& indices = mesh->GetIndices();
			for (const Submesh& submesh : mesh->GetSubmeshes())
			{
				if (submesh.LODs.empty())
					continue;
				std::string reason;
				const std::optional<uint32_t> material = addMaterial(renderer.Material.IsValid() ? renderer.Material : submesh.Material, reason);
				if (!material)
					return fail(fmt::format("'{}': {}", entity.GetName(), reason));
				const MeshLOD& detail = submesh.LODs.front();
				if (static_cast<size_t>(detail.IndexOffset) + detail.IndexCount > indices.size())
					return fail(fmt::format("the mesh of '{}' has indices beyond its index list", entity.GetName()));
				for (uint32_t index = detail.IndexOffset; index + 2 < detail.IndexOffset + detail.IndexCount; index += 3)
				{
					glm::vec3 corners[3];
					for (uint32_t corner = 0; corner < 3; corner++)
					{
						const size_t vertex = static_cast<size_t>(submesh.BaseVertex) + indices[index + corner];
						if (vertex >= positions.size())
							return fail(fmt::format("the mesh of '{}' has an index beyond its vertices", entity.GetName()));
						corners[corner] = glm::vec3(world * glm::vec4(positions[vertex], 1.0f));
					}
					if (mirrored)
						std::swap(corners[1], corners[2]);
					const glm::vec3 normal = glm::cross(corners[1] - corners[0], corners[2] - corners[0]);
					const float length = glm::length(normal);
					if (!(length > 1e-12f))
						continue; // A degenerate triangle covers nothing
					tracer.m_Triangles.push_back(Triangle { corners[0], corners[1] - corners[0], corners[2] - corners[0], normal / length, *material });
				}
			}
		}

		// The sun: the brightest active directional light, as the renderer's frame takes it.
		float brightest = -1.0f;
		for (const entt::entity handle : registry.view<DirectionalLightComponent>())
		{
			const Entity entity(handle, &scene);
			const DirectionalLightComponent& light = registry.get<DirectionalLightComponent>(handle);
			if (!scene.IsActiveInHierarchy(entity) || light.Intensity <= brightest)
				continue;
			const glm::vec3 direction = glm::vec3(scene.GetWorldTransform(entity) * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
			if (!(glm::length(direction) > 1e-6f))
				continue;
			brightest = light.Intensity;
			tracer.m_SunDirection = glm::normalize(direction);
			tracer.m_SunIlluminance = light.Color * std::max(light.Intensity, 0.0f);
		}

		// The sky: the first active sky light, else the renderer's default ambient.
		tracer.m_Sky = SkyKind::Constant;
		tracer.m_SkyColor = glm::vec3(0.03f, 0.03f, 0.04f);
		for (const entt::entity handle : registry.view<SkyLightComponent>())
		{
			const Entity entity(handle, &scene);
			if (!scene.IsActiveInHierarchy(entity))
				continue;
			const SkyLightComponent& sky = registry.get<SkyLightComponent>(handle);
			if (sky.Source == SkyLightSource::Atmosphere)
				return fail("the sky is the atmosphere (not traced)");
			if (sky.Source == SkyLightSource::Procedural)
			{
				if (sky.SunIntensity > 0.0f)
					return fail("the procedural sky draws a sun disk (not traced: give it SunIntensity 0, the directional light is the sun)");
				tracer.m_Sky = SkyKind::Procedural;
				tracer.m_Zenith = sky.ZenithColor * sky.Intensity;
				tracer.m_Horizon = sky.HorizonColor * sky.Intensity;
				tracer.m_Ground = sky.GroundColor * sky.Intensity;
			}
			else if (sky.EnvironmentMap.IsValid())
			{
				return fail("the sky is an environment map (not traced)");
			}
			else
			{
				tracer.m_SkyColor = sky.AmbientColor * sky.Intensity;
			}
			break;
		}

		if (tracer.m_Triangles.empty())
			return fail("the scene has no triangles to trace");
		tracer.BuildHierarchy();
		return tracer;
	}

	void TriangleTracer::BuildHierarchy()
	{
		m_Nodes.clear();
		m_Nodes.reserve(2 * m_Triangles.size() / c_LeafTriangles + 2);
		m_Nodes.emplace_back();
		BuildNode(0, 0, static_cast<uint32_t>(m_Triangles.size()), 0);
	}

	void TriangleTracer::BuildNode(uint32_t node, uint32_t first, uint32_t count, uint32_t depth)
	{
		glm::vec3 minimum(std::numeric_limits<float>::max());
		glm::vec3 maximum(-std::numeric_limits<float>::max());
		glm::vec3 centerMinimum(std::numeric_limits<float>::max());
		glm::vec3 centerMaximum(-std::numeric_limits<float>::max());
		for (uint32_t index = first; index < first + count; index++)
		{
			const Triangle& triangle = m_Triangles[index];
			const glm::vec3 b = triangle.A + triangle.EdgeB;
			const glm::vec3 c = triangle.A + triangle.EdgeC;
			minimum = glm::min(minimum, glm::min(triangle.A, glm::min(b, c)));
			maximum = glm::max(maximum, glm::max(triangle.A, glm::max(b, c)));
			const glm::vec3 center = (triangle.A + b + c) / 3.0f;
			centerMinimum = glm::min(centerMinimum, center);
			centerMaximum = glm::max(centerMaximum, center);
		}
		m_Nodes[node].Minimum = minimum;
		m_Nodes[node].Maximum = maximum;
		const glm::vec3 extent = centerMaximum - centerMinimum;
		if (count <= c_LeafTriangles || depth >= c_MaxDepth || !(std::max({ extent.x, extent.y, extent.z }) > 0.0f))
		{
			m_Nodes[node].First = first;
			m_Nodes[node].Count = count;
			return;
		}
		// Split at the median of the triangles' centers along the widest axis of the centers.
		const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
		const uint32_t half = count / 2;
		const auto centerOf = [axis](const Triangle& triangle) { return 3.0f * triangle.A[axis] + triangle.EdgeB[axis] + triangle.EdgeC[axis]; };
		std::nth_element(m_Triangles.begin() + first, m_Triangles.begin() + first + half, m_Triangles.begin() + first + count,
			[&](const Triangle& a, const Triangle& b) { return centerOf(a) < centerOf(b); });
		const uint32_t children = static_cast<uint32_t>(m_Nodes.size());
		m_Nodes.emplace_back();
		m_Nodes.emplace_back();
		m_Nodes[node].First = children;
		m_Nodes[node].Count = 0;
		BuildNode(children, first, half, depth + 1);
		BuildNode(children + 1, first + half, count - half, depth + 1);
	}

	std::optional<TraceHit> TriangleTracer::Intersect(const glm::vec3& origin, const glm::vec3& direction, float minimum, float maximum) const
	{
		const glm::vec3 inverse(1.0f / (direction.x != 0.0f ? direction.x : 1e-30f), 1.0f / (direction.y != 0.0f ? direction.y : 1e-30f),
			1.0f / (direction.z != 0.0f ? direction.z : 1e-30f));
		float nearest = maximum;
		const Triangle* hit = nullptr;
		uint32_t stack[2 * c_MaxDepth + 2];
		uint32_t depth = 0;
		stack[depth++] = 0;
		while (depth > 0)
		{
			const Node& node = m_Nodes[stack[--depth]];
			if (!std::isfinite(EnterBox(origin, inverse, node.Minimum, node.Maximum, nearest)))
				continue;
			if (node.Count == 0)
			{
				stack[depth++] = node.First;
				stack[depth++] = node.First + 1;
				continue;
			}
			for (uint32_t index = node.First; index < node.First + node.Count; index++)
			{
				// Moller and Trumbore's ray-triangle test, both sides.
				const Triangle& triangle = m_Triangles[index];
				const glm::vec3 p = glm::cross(direction, triangle.EdgeC);
				const float determinant = glm::dot(triangle.EdgeB, p);
				if (std::abs(determinant) < 1e-12f)
					continue;
				const float inverseDeterminant = 1.0f / determinant;
				const glm::vec3 offset = origin - triangle.A;
				const float u = glm::dot(offset, p) * inverseDeterminant;
				if (u < 0.0f || u > 1.0f)
					continue;
				const glm::vec3 q = glm::cross(offset, triangle.EdgeB);
				const float v = glm::dot(direction, q) * inverseDeterminant;
				if (v < 0.0f || u + v > 1.0f)
					continue;
				const float distance = glm::dot(triangle.EdgeC, q) * inverseDeterminant;
				if (distance > minimum && distance < nearest)
				{
					nearest = distance;
					hit = &triangle;
				}
			}
		}
		if (!hit)
			return std::nullopt;
		const Material& material = m_Materials[hit->Material];
		TraceHit result;
		result.Distance = nearest;
		result.FrontFace = glm::dot(hit->Normal, direction) < 0.0f;
		result.Normal = result.FrontFace ? hit->Normal : -hit->Normal;
		result.Albedo = material.Albedo;
		result.Emission = material.Emission;
		if (!result.FrontFace && !material.DoubleSided)
		{
			// A face met from behind absorbs, and sends nothing.
			result.Albedo = glm::vec3(0.0f);
			result.Emission = glm::vec3(0.0f);
		}
		return result;
	}

	bool TriangleTracer::IsOccluded(const glm::vec3& origin, const glm::vec3& direction) const
	{
		return Intersect(origin, direction).has_value();
	}

	glm::vec3 TriangleTracer::GetSky(const glm::vec3& direction) const
	{
		if (m_Sky == SkyKind::Constant)
			return m_SkyColor;
		// IBL/ProceduralSky.comp's gradient (without the sun's disk): the horizon's haze gives way to the zenith within about 15
		// degrees, and below the horizon the ground takes over within a few.
		const float height = std::clamp(direction.y, -1.0f, 1.0f);
		if (height >= 0.0f)
			return glm::mix(m_Horizon, m_Zenith, 1.0f - std::pow(1.0f - height, 8.0f));
		return glm::mix(m_Horizon, m_Ground, 1.0f - std::pow(1.0f + height, 16.0f));
	}

	glm::vec3 TriangleTracer::Trace(const TracePoint& point, uint32_t bounces, uint32_t paths, uint64_t seed) const
	{
		PathRandom random(seed);
		const glm::vec3 normal = glm::normalize(point.Normal);
		const bool sun = Luminance(m_SunIlluminance) > 0.0f;
		const glm::vec3 towardSun = -m_SunDirection;
		glm::dvec3 sum(0.0);
		for (uint32_t path = 0; path < paths; path++)
		{
			glm::vec3 origin = point.Point + normal * c_SurfaceOffset;
			glm::vec3 surface = normal;
			glm::vec3 throughput(1.0f);
			for (uint32_t bounce = 0; bounce < bounces; bounce++)
			{
				const glm::vec3 direction = SampleCosine(surface, random);
				const std::optional<TraceHit> hit = Intersect(origin, direction);
				if (!hit)
				{
					sum += glm::dvec3(throughput * GetSky(direction));
					break;
				}
				const glm::vec3 position = origin + direction * hit->Distance + hit->Normal * c_SurfaceOffset;
				// What the surface sends back toward the path: its emission and the sun's light it reflects (next event).
				glm::vec3 radiance = hit->Emission;
				if (sun)
				{
					const float cosine = glm::dot(hit->Normal, towardSun);
					if (cosine > 0.0f && !IsOccluded(position, towardSun))
						radiance += hit->Albedo * m_SunIlluminance * (cosine / glm::pi<float>());
				}
				sum += glm::dvec3(throughput * radiance);
				throughput *= hit->Albedo;
				if (!(std::max({ throughput.r, throughput.g, throughput.b }) > 1e-5f))
					break;
				origin = position;
				surface = hit->Normal;
			}
		}
		return glm::vec3(sum / static_cast<double>(std::max(paths, 1u)));
	}

	std::vector<glm::vec3> TriangleTracer::TraceAll(const std::vector<TracePoint>& points, uint32_t bounces, uint32_t paths, uint64_t seed) const
	{
		std::vector<glm::vec3> values(points.size());
		ParallelFor(points.size(), [&](size_t index) { values[index] = Trace(points[index], bounces, paths, seed + index); });
		return values;
	}

	bool TriangleTracer::IsSunlit(const TracePoint& point) const
	{
		const glm::vec3 towardSun = -m_SunDirection;
		const glm::vec3 normal = glm::normalize(point.Normal);
		if (!(Luminance(m_SunIlluminance) > 0.0f) || glm::dot(normal, towardSun) <= 0.0f)
			return false;
		return !IsOccluded(point.Point + normal * c_SurfaceOffset, towardSun);
	}

	std::optional<TraceHit> TriangleTracer::FindSurface(const TracePoint& point, float tolerance) const
	{
		const glm::vec3 normal = glm::normalize(point.Normal);
		std::optional<TraceHit> hit = Intersect(point.Point + normal * tolerance, -normal, 1e-6f, 2.0f * tolerance);
		if (!hit || !hit->FrontFace)
			return std::nullopt;
		return hit;
	}

}
