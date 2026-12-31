#include "Renderer/TriangleTracer.h"

#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <unordered_map>

namespace Strata::Tests
{

	namespace
	{

		constexpr uint32_t c_MaxThreads = 16;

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

	std::vector<glm::vec3> TriangleTracer::TraceAll(const std::vector<TracePoint>& points, uint32_t bounces, uint32_t paths, uint64_t seed) const
	{
		std::vector<glm::vec3> values(points.size());
		ParallelFor(points.size(), [&](size_t index) { values[index] = Trace(points[index], bounces, paths, seed + index); });
		return values;
	}

}
