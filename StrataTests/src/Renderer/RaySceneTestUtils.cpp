#include "Renderer/RaySceneTestUtils.h"

#include "Renderer/TAATestUtils.h"
#include "Strata/Renderer/MeshFactory.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <random>
#include <utility>

namespace Strata::Tests
{

	RaySceneSettings ExactScene()
	{
		RaySceneSettings settings;
		settings.Reach = 0.0f;
		settings.MinAngle = 0.0f;
		settings.LevelError = 0.0f;
		return settings;
	}

	SceneRenderOptions RayOptions(std::span<const RenderData::RayQueryInput> queries, const RaySceneSettings& settings)
	{
		SceneRenderOptions options;
		options.RayTracing.Enabled = true;
		options.RayTracing.Scene = settings;
		options.RayTracing.Queries = queries;
		return options;
	}

	std::vector<RenderData::RayQueryResult> ReadRayResults(GPUContext& gpu, const SceneRenderer& renderer, size_t count)
	{
		REQUIRE(renderer.GetRayQueryResults());
		const std::vector<uint8_t> bytes = ReadBufferRange(gpu, renderer.GetRayQueryResults(), 0, count * sizeof(RenderData::RayQueryResult));
		REQUIRE(bytes.size() == count * sizeof(RenderData::RayQueryResult));
		std::vector<RenderData::RayQueryResult> results(count);
		std::memcpy(results.data(), bytes.data(), bytes.size());
		return results;
	}

	std::vector<RenderData::RayQueryResult> TraceNow(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera,
		std::span<const RenderData::RayQueryInput> queries, SceneRenderOptions options)
	{
		options.RayTracing.Queries = queries;
		REQUIRE(renderer.Render(scene, camera, nullptr, options));
		return ReadRayResults(gpu, renderer, queries.size());
	}

	void RenderUntilMet(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, const SceneRenderOptions& options)
	{
		SceneRenderOptions waiting = options;
		waiting.RayTracing.Queries = {};
		REQUIRE(RunFramesUntil(gpu, [&]()
		{
			REQUIRE(renderer.Render(scene, camera, nullptr, waiting));
			const RaySceneStats& stats = renderer.GetStats().RayScene;
			return renderer.GetStats().RayTracingReady && stats.MeshesWaiting == 0 && stats.MaterialsWaiting == 0 && stats.Characters.Waiting == 0;
		}));
	}

	std::vector<RenderData::RayQueryResult> Trace(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera,
		std::span<const RenderData::RayQueryInput> queries, const SceneRenderOptions& options)
	{
		RenderUntilMet(gpu, renderer, scene, camera, options);
		return TraceNow(gpu, renderer, scene, camera, queries, options);
	}

	RenderData::RayQueryInput MakeQuery(const glm::vec3& origin, const glm::vec3& direction, uint32_t mask)
	{
		RenderData::RayQueryInput query;
		query.Origin = origin;
		query.Direction = glm::normalize(direction);
		query.Mask = mask;
		return query;
	}

	std::vector<RenderData::RayQueryInput> MakeRays(size_t count, const glm::vec3& minimum, const glm::vec3& maximum, uint32_t seed)
	{
		std::mt19937 generator(seed);
		std::uniform_real_distribution<float> unit(0.0f, 1.0f);
		std::vector<RenderData::RayQueryInput> rays;
		while (rays.size() < count)
		{
			const float along = unit(generator);
			const float across = unit(generator);
			const float up = unit(generator);
			const glm::vec3 origin = glm::floor((minimum + (maximum - minimum) * glm::vec3(along, across, up)) * 256.0f) / 256.0f;
			const float z = unit(generator) * 2.0f - 1.0f;
			const float turn = unit(generator) * glm::two_pi<float>();
			const float ring = std::sqrt(std::max(1.0f - z * z, 0.0f));
			rays.push_back(MakeQuery(origin, glm::vec3(ring * std::cos(turn), ring * std::sin(turn), z)));
		}
		return rays;
	}

	std::vector<RenderData::RayQueryInput> MakePixelRays(const SceneCamera& camera, uint32_t size)
	{
		std::vector<RenderData::RayQueryInput> rays;
		const glm::mat3 toWorld(glm::inverse(camera.View));
		const float height = std::tan(camera.VerticalFOV * 0.5f);
		for (uint32_t y = 0; y < size; y++)
		{
			for (uint32_t x = 0; x < size; x++)
			{
				const glm::vec2 ndc((static_cast<float>(x) + 0.5f) * 2.0f / static_cast<float>(size) - 1.0f, 1.0f - (static_cast<float>(y) + 0.5f) * 2.0f / static_cast<float>(size));
				RenderData::RayQueryInput ray = MakeQuery(glm::vec3(0.0f), toWorld * glm::vec3(ndc.x * height, ndc.y * height, -1.0f));
				ray.Flags = RenderData::c_RayQueryCullBackFaces;
				ray.ConeSpread = 2.0f * height / static_cast<float>(size);
				ray.LightFlags = c_HitLightAll;
				ray.MaxLamps = RenderData::c_RayLightCellLights;
				ray.ShadowedLamps = RenderData::c_RayLightCellLights;
				rays.push_back(ray);
			}
		}
		return rays;
	}

	HitComparison Compare(const TriangleTracer& tracer, const glm::vec3& origin, std::span<const RenderData::RayQueryInput> rays,
		std::span<const RenderData::RayQueryResult> results, float tolerance, float nudge)
	{
		HitComparison comparison;
		// Across the surface: along a ray that grazes it, a plane's last bit is a long way.
		const auto getOffset = [](const TraceHit& expected, const RenderData::RayQueryResult& result, const RenderData::RayQueryInput& ray)
		{
			return std::abs((expected.Distance - result.Distance) * glm::dot(expected.Normal, ray.Direction));
		};
		const auto isSame = [&](const std::optional<TraceHit>& expected, const RenderData::RayQueryResult& result, const RenderData::RayQueryInput& ray, float farthest)
		{
			if (!expected || !result.IsHit())
				return !expected && !result.IsHit();
			return getOffset(*expected, result, ray) <= farthest && glm::dot(expected->Normal, result.GeometricNormal) > 0.999f;
		};
		for (size_t index = 0; index < rays.size(); index++)
		{
			const RenderData::RayQueryInput& ray = rays[index];
			const RenderData::RayQueryResult& result = results[index];
			const auto intersect = [&](const glm::vec3& offset)
			{
				return tracer.Intersect(origin + ray.Origin + offset, ray.Direction, std::max(ray.MinDistance, 1e-5f), ray.MaxDistance);
			};
			const std::optional<TraceHit> expected = intersect(glm::vec3(0.0f));
			if (!isSame(expected, result, ray, tolerance))
			{
				bool nudged = false;
				for (int32_t step = 0; step < 27 && !nudged; step++)
					nudged = isSame(intersect(glm::vec3(step % 3 - 1, step / 3 % 3 - 1, step / 9 - 1) * nudge), result, ray, tolerance + 2.0f * nudge);
				(nudged ? comparison.EdgeDifferences : !result.IsHit() ? comparison.Holes : !expected ? comparison.Phantoms : comparison.Differences)++;
				continue;
			}
			if (!expected)
			{
				comparison.Misses++;
				continue;
			}
			comparison.Hits++;
			comparison.LargestOffset = std::max(comparison.LargestOffset, getOffset(*expected, result, ray));
			// The reference takes no light from backs, and gives them no color.
			const bool sameColors = !expected->FrontFace
				|| (glm::all(glm::lessThan(glm::abs(expected->Albedo - result.Albedo * (1.0f - result.Metallic)), glm::vec3(1e-3f)))
					&& glm::all(glm::lessThanEqual(glm::abs(expected->Emission - result.Emission), glm::vec3(1e-3f) * (1.0f + expected->Emission))));
			if (expected->FrontFace != (result.FrontFace != 0) || !sameColors)
				comparison.OtherSurfaces++;
		}
		return comparison;
	}

	TriangleTracer BuildTracer(Scene& scene)
	{
		std::string error;
		std::optional<TriangleTracer> tracer = TriangleTracer::Build(scene, &error);
		REQUIRE_MESSAGE(tracer, error);
		return std::move(*tracer);
	}

	Ref<Mesh> CreateLeveledSphere()
	{
		const Ref<Mesh> levels[] = { MeshFactory::CreateSphere(1.0f, 96, 64), MeshFactory::CreateSphere(1.0f, 72, 48), MeshFactory::CreateSphere(1.0f, 36, 24) };
		std::vector<glm::vec3> positions;
		std::vector<MeshVertexAttributes> attributes;
		std::vector<uint32_t> indices;
		Submesh submesh = levels[0]->GetSubmeshes()[0];
		submesh.LODs.clear();
		const float errors[] = { 0.0f, 0.002f, 0.008f };
		for (size_t level = 0; level < std::size(levels); level++)
		{
			const uint32_t firstVertex = static_cast<uint32_t>(positions.size());
			submesh.LODs.push_back({ static_cast<uint32_t>(indices.size()), static_cast<uint32_t>(levels[level]->GetIndices().size()), errors[level] });
			positions.insert(positions.end(), levels[level]->GetPositions().begin(), levels[level]->GetPositions().end());
			attributes.insert(attributes.end(), levels[level]->GetAttributes().begin(), levels[level]->GetAttributes().end());
			for (const uint32_t index : levels[level]->GetIndices())
				indices.push_back(firstVertex + index);
		}
		submesh.VertexCount = static_cast<uint32_t>(positions.size());
		const Ref<Mesh> mesh = Mesh::Create(std::move(positions), std::move(attributes), std::move(indices), { submesh });
		REQUIRE(mesh);
		return mesh;
	}

	ImageComparison CompareWithImage(GPUContext& gpu, SceneRenderer& renderer, Scene& scene, const SceneCamera& camera, float tolerance, uint32_t settle,
		const SceneRenderOptions& asked)
	{
		constexpr uint32_t size = c_RayImageSize;
		std::vector<RenderData::RayQueryInput> rays = MakePixelRays(camera, size);
		// The same rays once more without any shadow: where the two part is a shadow, and where that changes its edge.
		for (size_t pixel = 0; pixel < static_cast<size_t>(size) * size; pixel++)
		{
			RenderData::RayQueryInput ray = rays[pixel];
			ray.LightFlags &= ~RenderData::c_HitLightSunShadow;
			ray.ShadowedLamps = 0;
			rays.push_back(ray);
		}
		SceneRenderOptions options = asked;
		options.HDROutput = true;
		options.PreExposure = 1.0f;
		options.AdaptationSeconds = 1.0f; // Lamps' shadows have faded in
		for (uint32_t frame = 0; frame < settle; frame++)
		{
			RunEmptyFrame(gpu);
			REQUIRE(renderer.Render(scene, camera, nullptr, options));
		}
		const std::vector<RenderData::RayQueryResult> hits = Trace(gpu, renderer, scene, camera, rays, options);
		const std::vector<glm::vec3> image = TAA::ReadHDR(renderer.GetHDRTexture());
		REQUIRE(image.size() == static_cast<size_t>(size) * size);
		const auto luminance = [](const glm::vec3& color) { return glm::dot(color, glm::vec3(1.0f / 3.0f)); };
		std::vector<float> lit(image.size());
		for (size_t pixel = 0; pixel < image.size(); pixel++)
			lit[pixel] = luminance(hits[pixel].Radiance) / std::max(luminance(hits[image.size() + pixel].Radiance), 1e-6f);
		const auto isShadowEdge = [&](size_t pixel)
		{
			const int32_t x = static_cast<int32_t>(pixel % size);
			const int32_t y = static_cast<int32_t>(pixel / size);
			for (int32_t row = std::max(y - 2, 0); row <= std::min<int32_t>(y + 2, size - 1); row++)
			{
				for (int32_t column = std::max(x - 2, 0); column <= std::min<int32_t>(x + 2, size - 1); column++)
				{
					const size_t other = static_cast<size_t>(row) * size + static_cast<size_t>(column);
					if (hits[other].EntityID == hits[pixel].EntityID && std::abs(lit[other] - lit[pixel]) > 0.05f)
						return true;
				}
			}
			return false;
		};

		struct Sums
		{
			std::vector<float> Differences;
			glm::dvec2 Light = glm::dvec2(0.0);

			void Add(float traced, float drawn)
			{
				Differences.push_back(std::abs(traced - drawn) / std::max({ drawn, traced, 1e-3f }));
				Light += glm::dvec2(traced, drawn);
			}
			float GetMedian()
			{
				if (Differences.empty())
					return 0.0f;
				std::sort(Differences.begin(), Differences.end());
				return Differences[Differences.size() / 2];
			}
			float GetMean() const { return Light.y > 0.0 ? static_cast<float>(Light.x / Light.y) : 1.0f; }
		};
		ImageComparison comparison;
		Sums all;
		Sums sky;
		std::map<uint32_t, Sums> objects;
		size_t within = 0;
		for (size_t pixel = 0; pixel < image.size(); pixel++)
		{
			const float drawn = luminance(image[pixel]);
			const float traced = luminance(hits[pixel].Radiance);
			if (!hits[pixel].IsHit())
			{
				sky.Add(traced, drawn);
				continue;
			}
			if (isShadowEdge(pixel))
			{
				comparison.EdgePixels++;
				continue;
			}
			all.Add(traced, drawn);
			objects[hits[pixel].EntityID].Add(traced, drawn);
			within += all.Differences.back() <= tolerance ? 1 : 0;
		}
		REQUIRE(all.Differences.size() > image.size() / 4);
		comparison.Median = all.GetMedian();
		comparison.Within = static_cast<float>(within) / static_cast<float>(all.Differences.size());
		comparison.Mean = all.GetMean();
		for (auto& [entity, sums] : objects)
		{
			if (sums.Differences.size() >= 12)
				comparison.Objects.push_back({ entity, sums.Differences.size(), sums.GetMedian(), sums.GetMean() });
		}
		comparison.SkyPixels = sky.Differences.size();
		comparison.SkyMedian = sky.GetMedian();
		return comparison;
	}

}
