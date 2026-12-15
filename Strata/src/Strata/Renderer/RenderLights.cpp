#include "stpch.h"
#include "Strata/Renderer/RenderLights.h"

#include "Strata/Core/Log.h"
#include "Strata/Renderer/AreaLights.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <type_traits>

namespace Strata
{

	namespace
	{

		bool IsFiniteMatrix(const glm::mat4& matrix)
		{
			for (int column = 0; column < 4; column++)
			{
				for (int row = 0; row < 4; row++)
				{
					if (!std::isfinite(matrix[column][row]))
						return false;
				}
			}
			return true;
		}

		bool RecordsEqual(const RenderData::LightRecord& a, const RenderData::LightRecord& b)
		{
			return std::memcmp(&a, &b, sizeof(RenderData::LightRecord)) == 0;
		}

		constexpr uint32_t c_LightTypes = RenderData::c_LightTypeCount;

		// The record type of a light component.
		template<typename Component>
		constexpr uint32_t GetLightType()
		{
			if constexpr (std::is_same_v<Component, SpotLightComponent>)
				return RenderData::c_LightSpot;
			else if constexpr (std::is_same_v<Component, RectLightComponent>)
				return RenderData::c_LightRect;
			else
				return RenderData::c_LightPoint;
		}

	}

	glm::vec4 RenderLights::GetSpotBounds(const glm::vec3& position, const glm::vec3& direction, float range, float cosOuter, float sinOuter)
	{
		if (cosOuter >= 0.70710678f)
		{
			// Up to 45 degrees the apex and the rim of the spherical cap lie on the bounding sphere.
			const float radius = range / (2.0f * cosOuter);
			return glm::vec4(position + direction * radius, radius);
		}
		// Wider cones are bounded by the sphere through the rim of the cap.
		return glm::vec4(position + direction * (range * cosOuter), range * sinOuter);
	}

	RenderData::LightRecord RenderLights::MakeRecord(const glm::mat4& world, bool active, const glm::vec3& color, float intensity, float range, uint32_t type,
		float innerDegrees, float outerDegrees, float sourceRadius)
	{
		RenderData::LightRecord record;
		if (!active || !(intensity > 0.0f) || !(range > 0.0f) || !std::isfinite(intensity) || !std::isfinite(range) || !IsFiniteMatrix(world)
			|| !std::isfinite(color.r) || !std::isfinite(color.g) || !std::isfinite(color.b))
			return record; // Not drawn
		const glm::vec3 position = glm::vec3(world[3]);
		glm::vec3 direction = glm::vec3(world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f));
		const float length = glm::length(direction);
		direction = length > 1e-6f ? direction / length : glm::vec3(0.0f, 0.0f, -1.0f);
		float inner = 0.0f;
		float outer = 0.0f;
		if (type == RenderData::c_LightSpot)
		{
			outer = std::clamp(outerDegrees, 0.1f, 89.9f);
			inner = std::clamp(innerDegrees, 0.0f, outer);
		}
		const float cosInner = std::cos(glm::radians(inner));
		const float cosOuter = std::cos(glm::radians(outer));
		record.PositionRange = glm::vec4(position, range);
		record.Color = glm::vec4(color * intensity, 1.0f / (range * range));
		record.DirectionType = glm::vec4(direction, static_cast<float>(type));
		record.SpotAngles = glm::vec4(cosInner, cosOuter, RenderData::c_LightRecordDrawn, 0.0f);
		record.Bounds = type == RenderData::c_LightSpot ? GetSpotBounds(position, direction, range, cosOuter, std::sin(glm::radians(outer)))
			: glm::vec4(position, range);
		record.Source = glm::vec4(std::isfinite(sourceRadius) ? std::clamp(sourceRadius, 0.0f, PointLightComponent::c_MaxSourceRadius) : 0.0f, 0.0f, 0.0f, 0.0f);
		return record;
	}

	RenderData::LightRecord RenderLights::MakeAreaRecord(const glm::mat4& world, bool active, const glm::vec3& color, float luminance, const glm::vec2& halfExtents,
		float range, bool twoSided)
	{
		RenderData::LightRecord record;
		const AreaLights::Record area = AreaLights::MakeRecord(world, active, color, luminance, halfExtents, range, twoSided);
		if (!area.Drawn)
			return record; // Not drawn
		// The shading's window takes 1 / range^2 (AreaLights::LoadAreaLight computes it alike).
		const float inverseRangeSquared = 1.0f / (area.Range * area.Range);
		if (!std::isfinite(inverseRangeSquared))
			return record;
		record.PositionRange = glm::vec4(area.Center, area.Range);
		record.Color = glm::vec4(area.Radiance, inverseRangeSquared);
		record.DirectionType = glm::vec4(area.Normal, static_cast<float>(RenderData::c_LightRect));
		record.SpotAngles = glm::vec4(0.0f, 0.0f, RenderData::c_LightRecordDrawn, 0.0f);
		record.Bounds = glm::vec4(area.Center, area.BoundsRadius);
		record.Source = glm::vec4(0.0f, area.TwoSided ? RenderData::c_LightRecordTwoSided : 0.0f, 0.0f, 0.0f);
		record.AxisX = glm::vec4(area.AxisX, area.HalfExtents.x);
		record.AxisY = glm::vec4(area.AxisY, area.HalfExtents.y);
		return record;
	}

	size_t RenderLights::GetKey(entt::entity entity, uint32_t type)
	{
		return static_cast<size_t>(entt::to_entity(entity)) * c_LightTypes + type;
	}

	void RenderLights::Connect(entt::registry& registry)
	{
		registry.on_construct<PointLightComponent>().connect<&RenderLights::OnLightChanged<PointLightComponent>>(*this);
		registry.on_update<PointLightComponent>().connect<&RenderLights::OnLightChanged<PointLightComponent>>(*this);
		registry.on_destroy<PointLightComponent>().connect<&RenderLights::OnLightDestroyed<PointLightComponent>>(*this);
		registry.on_construct<SpotLightComponent>().connect<&RenderLights::OnLightChanged<SpotLightComponent>>(*this);
		registry.on_update<SpotLightComponent>().connect<&RenderLights::OnLightChanged<SpotLightComponent>>(*this);
		registry.on_destroy<SpotLightComponent>().connect<&RenderLights::OnLightDestroyed<SpotLightComponent>>(*this);
		registry.on_construct<RectLightComponent>().connect<&RenderLights::OnLightChanged<RectLightComponent>>(*this);
		registry.on_update<RectLightComponent>().connect<&RenderLights::OnLightChanged<RectLightComponent>>(*this);
		registry.on_destroy<RectLightComponent>().connect<&RenderLights::OnLightDestroyed<RectLightComponent>>(*this);
	}

	void RenderLights::QueueAll(const entt::registry& registry)
	{
		for (const entt::entity entity : registry.view<PointLightComponent>())
			Queue(entity, RenderData::c_LightPoint);
		for (const entt::entity entity : registry.view<SpotLightComponent>())
			Queue(entity, RenderData::c_LightSpot);
		for (const entt::entity entity : registry.view<RectLightComponent>())
			Queue(entity, RenderData::c_LightRect);
	}

	template<typename Component>
	void RenderLights::OnLightChanged(entt::registry&, entt::entity entity)
	{
		Queue(entity, GetLightType<Component>());
	}

	template<typename Component>
	void RenderLights::OnLightDestroyed(entt::registry&, entt::entity entity)
	{
		// At once: the entity (and its index) may be reused before the next sync.
		constexpr uint32_t c_Type = GetLightType<Component>();
		Free(entity, c_Type);
		const size_t key = GetKey(entity, c_Type);
		if (key < m_QueuedKeys.size() && m_QueuedKeys[key])
		{
			m_QueuedKeys[key] = 0;
			std::erase_if(m_Queued, [entity](const QueuedLight& queued) { return queued.Entity == entity && queued.Type == c_Type; });
		}
	}

	void RenderLights::Queue(entt::entity entity, uint32_t type)
	{
		const size_t key = GetKey(entity, type);
		if (key >= m_QueuedKeys.size())
			m_QueuedKeys.resize(key + 1, 0);
		if (m_QueuedKeys[key])
			return;
		m_QueuedKeys[key] = 1;
		m_Queued.push_back(QueuedLight { entity, type });
	}

	uint32_t RenderLights::Find(entt::entity entity, uint32_t type) const
	{
		if (entity == entt::null)
			return c_InvalidIndex;
		const size_t key = GetKey(entity, type);
		if (key >= m_ByKey.size())
			return c_InvalidIndex;
		const uint32_t record = m_ByKey[key];
		return record != c_InvalidIndex && m_Entities[record] == entity ? record : c_InvalidIndex;
	}

	bool RenderLights::ComputeRecord(const Scene& scene, entt::entity entity, uint32_t type, RenderData::LightRecord& outRecord,
		LightShadowSettings& outShadow) const
	{
		const entt::registry& registry = scene.GetRegistry();
		if (!registry.valid(entity))
			return false;
		const WorldTransformComponent* world = registry.try_get<WorldTransformComponent>(entity);
		if (!world)
			return false;
		// Where the scene draws the light (between fixed steps while it interpolates), as it draws what carries it.
		const glm::mat4* drawn = scene.FindDrawnTransform(entity);
		const glm::mat4& placed = drawn ? *drawn : world->Matrix;
		// A drawn light that casts shadows is marked, with its settings within their registered ranges (values that are not
		// finite take the defaults).
		const auto setShadows = [&outRecord, &outShadow](bool castShadows, float bias, float normalBias, float filterRadius)
		{
			outShadow = LightShadowSettings {};
			if (!castShadows || outRecord.SpotAngles.z == 0.0f)
				return;
			outRecord.SpotAngles.w = RenderData::c_LightRecordShadowed;
			const auto sanitize = [](float value, float fallback, float maximum) { return std::isfinite(value) ? std::clamp(value, 0.0f, maximum) : fallback; };
			outShadow.Bias = sanitize(bias, outShadow.Bias, 10.0f);
			outShadow.NormalBias = sanitize(normalBias, outShadow.NormalBias, 10.0f);
			outShadow.FilterRadius = sanitize(filterRadius, outShadow.FilterRadius, PointLightComponent::c_MaxShadowFilterRadius);
		};
		if (type == RenderData::c_LightRect)
		{
			const RectLightComponent* light = registry.try_get<RectLightComponent>(entity);
			if (!light)
				return false;
			// The units' conversion takes the face's area in the world (a lumens light keeps its power as it is resized). Its
			// shadows are filtered with its own size (Include/AreaShadows.slang): no filter radius of its own.
			const glm::vec2 halfExtents = glm::vec2(light->Width, light->Height) * 0.5f;
			const float luminance = AreaLights::GetLuminance(light->Intensity, light->Units, AreaLights::GetWorldHalfExtents(placed, halfExtents), light->TwoSided);
			outRecord = MakeAreaRecord(placed, world->ActiveInHierarchy, light->Color, luminance, halfExtents, light->Range, light->TwoSided);
			setShadows(light->CastShadows, light->ShadowBias, light->ShadowNormalBias, 0.0f);
			return true;
		}
		if (type == RenderData::c_LightSpot)
		{
			const SpotLightComponent* light = registry.try_get<SpotLightComponent>(entity);
			if (!light)
				return false;
			outRecord = MakeRecord(placed, world->ActiveInHierarchy, light->Color, light->Intensity, light->Range, type, light->InnerConeAngle,
				light->OuterConeAngle, light->SourceRadius);
			setShadows(light->CastShadows, light->ShadowBias, light->ShadowNormalBias, light->ShadowFilterRadius);
			return true;
		}
		const PointLightComponent* light = registry.try_get<PointLightComponent>(entity);
		if (!light)
			return false;
		outRecord = MakeRecord(placed, world->ActiveInHierarchy, light->Color, light->Intensity, light->Range, type, 0.0f, 0.0f,
			light->SourceRadius);
		setShadows(light->CastShadows, light->ShadowBias, light->ShadowNormalBias, light->ShadowFilterRadius);
		return true;
	}

	void RenderLights::UpdateShadowed(uint32_t record)
	{
		const bool shadowed = m_Records[record].SpotAngles.w == RenderData::c_LightRecordShadowed;
		const uint32_t place = m_ShadowedIndex[record];
		if (shadowed && place == c_InvalidIndex)
		{
			m_ShadowedIndex[record] = static_cast<uint32_t>(m_Shadowed.size());
			m_Shadowed.push_back(record);
		}
		else if (!shadowed && place != c_InvalidIndex)
		{
			// The last one takes its place.
			const uint32_t last = m_Shadowed.back();
			m_Shadowed[place] = last;
			m_ShadowedIndex[last] = place;
			m_Shadowed.pop_back();
			m_ShadowedIndex[record] = c_InvalidIndex;
		}
	}

	bool RenderLights::UpdateRecord(const Scene& scene, entt::entity entity, uint32_t type)
	{
		RenderData::LightRecord record;
		LightShadowSettings shadow;
		if (!ComputeRecord(scene, entity, type, record, shadow))
		{
			const bool existed = Find(entity, type) != c_InvalidIndex;
			Free(entity, type);
			return existed;
		}
		uint32_t index = Find(entity, type);
		if (index == c_InvalidIndex)
		{
			index = AllocateRecord();
			m_Entities[index] = entity;
			m_Types[index] = type;
			const size_t key = GetKey(entity, type);
			if (key >= m_ByKey.size())
				m_ByKey.resize(key + 1, c_InvalidIndex);
			m_ByKey[key] = index;
			m_Count++;
			m_TypeCounts[type]++;
		}
		else if (RecordsEqual(m_Records[index], record) && m_ShadowSettings[index] == shadow)
		{
			return false;
		}
		m_Records[index] = record;
		m_ShadowSettings[index] = shadow;
		UpdateShadowed(index);
		LogChange(index);
		return true;
	}

	void RenderLights::Free(entt::entity entity, uint32_t type)
	{
		const uint32_t index = Find(entity, type);
		if (index == c_InvalidIndex)
			return;
		m_ByKey[GetKey(entity, type)] = c_InvalidIndex;
		m_Entities[index] = entt::null;
		m_TypeCounts[type]--;
		ReleaseRecord(index);
	}

	uint32_t RenderLights::AllocateRecord()
	{
		if (!m_FreeRecords.empty())
		{
			const uint32_t index = m_FreeRecords.back();
			m_FreeRecords.pop_back();
			return index;
		}
		const uint32_t index = static_cast<uint32_t>(m_Records.size());
		m_Records.emplace_back();
		m_Entities.push_back(entt::null);
		m_Types.push_back(0);
		m_ShadowSettings.emplace_back();
		m_ShadowedIndex.push_back(c_InvalidIndex);
		m_TransientKeys.push_back(0);
		m_RankLuminance.push_back(0.0f);
		return index;
	}

	void RenderLights::ReleaseRecord(uint32_t index)
	{
		m_Records[index] = RenderData::LightRecord {};
		m_ShadowSettings[index] = LightShadowSettings {};
		m_TransientKeys[index] = 0;
		m_RankLuminance[index] = 0.0f;
		UpdateShadowed(index);
		m_FreeRecords.push_back(index);
		m_Count--;
		LogChange(index);
	}

	uint32_t RenderLights::FindTransient(uint64_t key) const
	{
		const auto it = std::lower_bound(m_Transient.begin(), m_Transient.end(), std::pair<uint64_t, uint32_t>(key, 0u));
		return it != m_Transient.end() && it->first == key && key != 0 ? it->second : c_InvalidIndex;
	}

	uint64_t RenderLights::GetShadowKey(uint32_t record) const
	{
		// Component lights by entity and type, transient ones by their key: the low bit tells the two apart (transient keys are
		// below 2^63, TransientLight::Key).
		if (record < m_TransientKeys.size() && m_TransientKeys[record] != 0)
			return (m_TransientKeys[record] << 1) | 1u;
		if (record >= m_Entities.size())
			return 0;
		return ((static_cast<uint64_t>(entt::to_integral(m_Entities[record])) << 8) | (m_Types[record] & 0xFFu)) << 1;
	}

	float RenderLights::GetShadowRankLuminance(uint32_t record) const
	{
		if (record < m_TransientKeys.size() && m_TransientKeys[record] != 0)
			return m_RankLuminance[record];
		return record < m_Records.size() ? glm::dot(glm::vec3(m_Records[record].Color), glm::vec3(0.2126f, 0.7152f, 0.0722f)) : 0.0f;
	}

	void RenderLights::SetFocus(const glm::dvec3& position, uint64_t frame)
	{
		if (m_HasFocus && frame == m_FocusFrame)
			return;
		m_Focus = position;
		m_FocusFrame = frame;
		m_HasFocus = true;
	}

	void RenderLights::CapTransient()
	{
		const uint32_t limit = TransientLightRegistry::c_MaxLightsPerScene;
		m_DroppedTransient = 0;
		if (m_Gathered.size() <= limit)
			return;
		m_TransientRanks.clear();
		for (uint32_t index = 0; index < m_Gathered.size(); index++)
		{
			const TransientLight& light = m_Gathered[index];
			float distance = 0.0f;
			if (m_HasFocus)
			{
				const double reach = glm::length(glm::dvec3(light.Position) - m_Focus) - (std::isfinite(light.Range) ? double(light.Range) : 0.0);
				distance = std::isfinite(reach) ? static_cast<float>(std::max(reach, 0.0)) : std::numeric_limits<float>::max();
			}
			if (FindTransient(light.Key) != c_InvalidIndex)
				distance /= c_TransientKeepRatio;
			m_TransientRanks.push_back(TransientRank { distance, index });
		}
		// Nearest first; at equal distances (the focus within their reach) those kept, then by key (the index's order): the same
		// lights from frame to frame while nothing moves.
		const auto nearer = [&](const TransientRank& a, const TransientRank& b)
		{
			if (a.Distance != b.Distance)
				return a.Distance < b.Distance;
			const bool keptA = FindTransient(m_Gathered[a.Index].Key) != c_InvalidIndex;
			const bool keptB = FindTransient(m_Gathered[b.Index].Key) != c_InvalidIndex;
			return keptA != keptB ? keptA : a.Index < b.Index;
		};
		std::nth_element(m_TransientRanks.begin(), m_TransientRanks.begin() + limit, m_TransientRanks.end(), nearer);
		m_TransientRanks.resize(limit);
		std::sort(m_TransientRanks.begin(), m_TransientRanks.end(), [](const TransientRank& a, const TransientRank& b) { return a.Index < b.Index; });
		m_DroppedTransient = static_cast<uint32_t>(m_Gathered.size() - limit);
		for (uint32_t place = 0; place < limit; place++)
			m_Gathered[place] = m_Gathered[m_TransientRanks[place].Index];
		m_Gathered.resize(limit);
		if (!m_WarnedDropped)
		{
			m_WarnedDropped = true;
			ST_CORE_WARN("A scene gives {} lights of effects (Light modules) at once, more than the {} drawn: those farthest from its view are left "
				"out (editor.status: renderStats.transientLightsDropped)", limit + m_DroppedTransient, limit);
		}
	}

	RenderData::LightRecord RenderLights::MakeTransientRecord(const TransientLight& light, LightShadowSettings& outShadow)
	{
		// A point light at its position, shaded and shadowed as PointLightComponent's (its ranges and defaults).
		const glm::mat4 world = glm::translate(glm::mat4(1.0f), light.Position);
		RenderData::LightRecord record = MakeRecord(world, true, light.Color, light.Intensity, light.Range, RenderData::c_LightPoint, 0.0f, 0.0f,
			light.SourceRadius);
		outShadow = LightShadowSettings {};
		if (!light.CastShadows || record.SpotAngles.z == 0.0f)
			return record;
		record.SpotAngles.w = RenderData::c_LightRecordShadowed;
		const auto sanitize = [](float value, float fallback, float maximum) { return std::isfinite(value) ? std::clamp(value, 0.0f, maximum) : fallback; };
		outShadow.Bias = sanitize(light.ShadowBias, outShadow.Bias, 10.0f);
		outShadow.NormalBias = sanitize(light.ShadowNormalBias, outShadow.NormalBias, 10.0f);
		outShadow.FilterRadius = sanitize(light.ShadowFilterRadius, outShadow.FilterRadius, PointLightComponent::c_MaxShadowFilterRadius);
		return record;
	}

	uint32_t RenderLights::SyncTransient(const Scene& scene)
	{
		TransientLightRegistry::Gather(scene, m_Gathered);
		CapTransient();
		uint32_t updated = 0;
		// Keys that went free their records first, so that new ones may reuse them.
		size_t next = 0;
		for (const auto& [key, record] : m_Transient)
		{
			while (next < m_Gathered.size() && m_Gathered[next].Key < key)
				next++;
			if (next < m_Gathered.size() && m_Gathered[next].Key == key)
				continue;
			ReleaseRecord(record);
			updated++;
		}
		m_TransientScratch.clear();
		m_TransientLights.clear();
		for (const TransientLight& light : m_Gathered)
		{
			// Gather gives valid keys, sorted, each once.
			const uint64_t key = light.Key;
			LightShadowSettings shadow;
			const RenderData::LightRecord record = MakeTransientRecord(light, shadow);
			uint32_t index = FindTransient(key);
			const bool fresh = index == c_InvalidIndex;
			if (fresh)
			{
				index = AllocateRecord();
				m_TransientKeys[index] = key;
				m_Types[index] = RenderData::c_LightPoint;
				m_Count++;
			}
			// The steady intensity ranks it for a shadow: it changes no record (the flicker does).
			const float steady = light.SteadyIntensity > 0.0f ? light.SteadyIntensity : light.Intensity;
			const float rank = glm::dot(glm::max(light.Color, glm::vec3(0.0f)), glm::vec3(0.2126f, 0.7152f, 0.0722f)) * steady;
			m_RankLuminance[index] = std::isfinite(rank) && rank > 0.0f ? rank : 0.0f;
			if (!fresh && RecordsEqual(m_Records[index], record) && m_ShadowSettings[index] == shadow)
			{
				m_TransientScratch.emplace_back(key, index);
				m_TransientLights.push_back(light);
				continue;
			}
			m_Records[index] = record;
			m_ShadowSettings[index] = shadow;
			UpdateShadowed(index);
			LogChange(index);
			updated++;
			m_TransientScratch.emplace_back(key, index);
			m_TransientLights.push_back(light);
		}
		m_Transient.swap(m_TransientScratch);
		return updated;
	}

	uint32_t RenderLights::Sync(const Scene& scene, std::span<const entt::entity> transformChanges, bool allTransforms, bool drawnChanged)
	{
		uint32_t updated = 0;
		for (const QueuedLight& queued : m_Queued)
		{
			m_QueuedKeys[GetKey(queued.Entity, queued.Type)] = 0;
			updated += UpdateRecord(scene, queued.Entity, queued.Type) ? 1u : 0u;
		}
		m_Queued.clear();
		if (m_Count == m_Transient.size())
			return updated + SyncTransient(scene); // No component light
		if (allTransforms)
		{
			for (uint32_t index = 0; index < m_Entities.size(); index++)
			{
				if (m_Entities[index] != entt::null)
					updated += UpdateRecord(scene, m_Entities[index], m_Types[index]) ? 1u : 0u;
			}
			return updated + SyncTransient(scene);
		}
		const auto updateLights = [&](entt::entity entity)
		{
			for (uint32_t type = 0; type < c_LightTypes; type++)
			{
				if (Find(entity, type) != c_InvalidIndex)
					updated += UpdateRecord(scene, entity, type) ? 1u : 0u;
			}
		};
		for (const entt::entity entity : transformChanges)
			updateLights(entity);
		// A light riding what the fixed steps move is drawn with it on every frame, also on frames without a step.
		if (drawnChanged)
		{
			for (const entt::entity entity : scene.GetInterpolatedEntities())
				updateLights(entity);
		}
		return updated + SyncTransient(scene);
	}

	void RenderLights::LogChange(uint32_t record)
	{
		m_Version++;
		const size_t live = m_Changes.size() - m_ChangesStart;
		if (live + 1 > c_MaxChanges)
		{
			// Readers further behind than the oldest change kept read everything.
			m_ChangesStart += live + 1 - c_MaxChanges;
			m_ChangesFloor = m_Changes[m_ChangesStart - 1].Version;
		}
		m_Changes.push_back(Change { m_Version, record });
		if (m_ChangesStart >= c_MaxChanges)
		{
			m_Changes.erase(m_Changes.begin(), m_Changes.begin() + static_cast<ptrdiff_t>(m_ChangesStart));
			m_ChangesStart = 0;
		}
	}

	bool RenderLights::GetChanges(uint64_t sinceVersion, std::vector<uint32_t>& outRecords) const
	{
		if (sinceVersion >= m_Version)
			return true;
		if (sinceVersion < m_ChangesFloor)
			return false;
		for (size_t index = m_Changes.size(); index > m_ChangesStart && m_Changes[index - 1].Version > sinceVersion; index--)
			outRecords.push_back(m_Changes[index - 1].Record);
		return true;
	}

	bool RenderLights::Validate(const Scene& scene, std::string* outError) const
	{
		const entt::registry& registry = scene.GetRegistry();
		auto fail = [outError](const std::string& message)
		{
			if (outError)
				*outError = message;
			return false;
		};
		uint32_t count = 0;
		std::array<uint32_t, c_LightTypes> types = {};
		for (uint32_t index = 0; index < m_Entities.size(); index++)
		{
			const entt::entity entity = m_Entities[index];
			if (m_TransientKeys[index] != 0)
			{
				count++;
				const uint32_t found = FindTransient(m_TransientKeys[index]);
				if (entity != entt::null || found != index)
					return fail("transient light record " + std::to_string(index) + " is not found by its key");
				const size_t place = static_cast<size_t>(std::lower_bound(m_Transient.begin(), m_Transient.end(),
					std::pair<uint64_t, uint32_t>(m_TransientKeys[index], 0u)) - m_Transient.begin());
				LightShadowSettings expectedShadow;
				const RenderData::LightRecord expected = MakeTransientRecord(m_TransientLights[place], expectedShadow);
				if (!RecordsEqual(expected, m_Records[index]) || !(expectedShadow == m_ShadowSettings[index]))
					return fail("transient light record " + std::to_string(index) + " differs from its light");
				if ((m_ShadowedIndex[index] != c_InvalidIndex) != (m_Records[index].SpotAngles.w == RenderData::c_LightRecordShadowed))
					return fail("light record " + std::to_string(index) + " is listed among the shadowed lights wrongly");
				continue;
			}
			if (entity == entt::null)
			{
				if (m_Records[index].SpotAngles.z != 0.0f)
					return fail("light record " + std::to_string(index) + " is free but drawn");
				continue;
			}
			count++;
			if (m_Types[index] < c_LightTypes)
				types[m_Types[index]]++;
			RenderData::LightRecord expected;
			LightShadowSettings expectedShadow;
			if (!ComputeRecord(scene, entity, m_Types[index], expected, expectedShadow))
				return fail("light record " + std::to_string(index) + " names an entity without its light component");
			if (!RecordsEqual(expected, m_Records[index]) || !(expectedShadow == m_ShadowSettings[index]))
				return fail("light record " + std::to_string(index) + " differs from its entity's light and transform");
			if ((m_ShadowedIndex[index] != c_InvalidIndex) != (m_Records[index].SpotAngles.w == RenderData::c_LightRecordShadowed))
				return fail("light record " + std::to_string(index) + " is listed among the shadowed lights wrongly");
			if (Find(entity, m_Types[index]) != index)
				return fail("light record " + std::to_string(index) + " is not found by its entity");
		}
		if (count != m_Count)
			return fail("the light count differs from the records");
		if (m_Transient.size() != m_TransientLights.size())
			return fail("the transient lights' list is out of step with its records");
		if (types != m_TypeCounts)
			return fail("the light types' counts differ from the records");
		for (uint32_t place = 0; place < m_Shadowed.size(); place++)
		{
			if (m_Shadowed[place] >= m_ShadowedIndex.size() || m_ShadowedIndex[m_Shadowed[place]] != place)
				return fail("the shadowed lights' list is out of step with its records");
		}
		for (const entt::entity entity : registry.view<PointLightComponent, WorldTransformComponent>())
		{
			if (Find(entity, RenderData::c_LightPoint) == c_InvalidIndex)
				return fail("a point light has no record");
		}
		for (const entt::entity entity : registry.view<SpotLightComponent, WorldTransformComponent>())
		{
			if (Find(entity, RenderData::c_LightSpot) == c_InvalidIndex)
				return fail("a spot light has no record");
		}
		for (const entt::entity entity : registry.view<RectLightComponent, WorldTransformComponent>())
		{
			if (Find(entity, RenderData::c_LightRect) == c_InvalidIndex)
				return fail("a rect light has no record");
		}
		return true;
	}

}
