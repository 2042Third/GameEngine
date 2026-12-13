#include "stpch.h"
#include "Strata/Renderer/RenderDecals.h"

#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"

#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <string>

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

		bool SameData(const RenderData::DecalData& a, const RenderData::DecalData& b)
		{
			return std::memcmp(&a, &b, sizeof(RenderData::DecalData)) == 0;
		}

		bool SameBounds(const glm::vec4& a, const glm::vec4& b)
		{
			return std::memcmp(&a, &b, sizeof(glm::vec4)) == 0;
		}

	}

	bool RenderDecals::MakeData(const glm::mat4& world, const DecalComponent& decal, uint32_t materialSlot, RenderData::DecalData& outData, glm::vec4& outBounds)
	{
		const glm::vec3 size = decal.Size;
		if (!IsFiniteMatrix(world) || !std::isfinite(size.x) || !std::isfinite(size.y) || !std::isfinite(size.z))
			return false;
		// The box's coordinates (a unit cube around the origin) to the world: the entity's matrix times its Size.
		const glm::vec3 boxSize = glm::max(size, glm::vec3(DecalComponent::c_MinSize));
		const glm::mat3 box = glm::mat3(world) * glm::mat3(glm::scale(glm::mat4(1.0f), boxSize));
		const float determinant = glm::determinant(box);
		if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12f)
			return false;
		const glm::mat3 inverse = glm::inverse(box);
		// glm is column-major: the inverse's rows are what dot products with a world offset take into the box. A mirroring
		// transform takes the mirror on the box's X axis (u runs the other way), so the image never shows mirrored and its
		// normal map's frame keeps its sign, as box projections do.
		const float mirror = determinant < 0.0f ? -1.0f : 1.0f;
		const glm::vec3 rowX = glm::vec3(inverse[0][0], inverse[1][0], inverse[2][0]) * mirror;
		const glm::vec3 rowY(inverse[0][1], inverse[1][1], inverse[2][1]);
		const glm::vec3 rowZ(inverse[0][2], inverse[1][2], inverse[2][2]);
		const glm::vec3 center(world[3]);
		if (!std::isfinite(rowX.x + rowX.y + rowX.z + rowY.x + rowY.y + rowY.z + rowZ.x + rowZ.y + rowZ.z))
			return false;

		// The farthest corner from the center (the box may be sheared by a parent's scale).
		float radius = 0.0f;
		for (const glm::vec3 signs : { glm::vec3(1.0f, 1.0f, 1.0f), glm::vec3(-1.0f, 1.0f, 1.0f), glm::vec3(1.0f, -1.0f, 1.0f), glm::vec3(1.0f, 1.0f, -1.0f) })
			radius = std::max(radius, glm::length(box * (signs * 0.5f)));

		const auto finiteOr = [](float value, float fallback) { return std::isfinite(value) ? value : fallback; };
		const float opacity = std::clamp(finiteOr(decal.Opacity, 1.0f), 0.0f, 1.0f);
		const float normalFade = std::clamp(finiteOr(decal.NormalFade, 60.0f), 0.0f, DecalComponent::c_MaxNormalFade);
		const float edgeFade = std::clamp(finiteOr(decal.EdgeFade, 0.0f), 0.0f, 1.0f);
		const float fadeEnd = std::max(finiteOr(decal.FadeDistance.y, 0.0f), 0.0f);
		const float fadeStart = fadeEnd > 0.0f ? std::clamp(finiteOr(decal.FadeDistance.x, 0.0f), 0.0f, fadeEnd) : 0.0f;
		const uint32_t flags = (decal.AffectsColor ? RenderData::c_DecalAffectsColor : 0u) | (decal.AffectsNormal ? RenderData::c_DecalAffectsNormal : 0u)
			| (decal.AffectsSurface ? RenderData::c_DecalAffectsSurface : 0u) | (decal.AffectsEmission ? RenderData::c_DecalAffectsEmission : 0u);

		outData.AxisX = glm::vec4(rowX, center.x);
		outData.AxisY = glm::vec4(rowY, center.y);
		outData.AxisZ = glm::vec4(rowZ, center.z);
		// The edge fade runs over EdgeFade of the half depth, which is 0.5 in the box's coordinates.
		outData.Fades = glm::vec4(opacity, std::cos(glm::radians(normalFade)), edgeFade > 0.0f ? 2.0f / edgeFade : 0.0f, fadeEnd);
		outData.Material = glm::uvec4(materialSlot, flags, std::bit_cast<uint32_t>(fadeStart), 0u);
		outBounds = glm::vec4(center, radius);
		return true;
	}

	bool RenderDecals::SortsBefore(const Entry& a, const Entry& b)
	{
		if (a.SortOrder != b.SortOrder)
			return a.SortOrder < b.SortOrder;
		return static_cast<uint64_t>(a.ID) < static_cast<uint64_t>(b.ID);
	}

	void RenderDecals::Connect(entt::registry& registry)
	{
		registry.on_construct<DecalComponent>().connect<&RenderDecals::OnDecalChanged>(*this);
		registry.on_update<DecalComponent>().connect<&RenderDecals::OnDecalChanged>(*this);
		registry.on_destroy<DecalComponent>().connect<&RenderDecals::OnDecalDestroyed>(*this);
	}

	void RenderDecals::QueueAll(const entt::registry& registry)
	{
		for (const entt::entity entity : registry.view<DecalComponent>())
			Queue(entity);
	}

	void RenderDecals::OnDecalChanged(entt::registry&, entt::entity entity)
	{
		// Read at the next sync, so values written right after AddComponent are seen.
		Queue(entity);
	}

	void RenderDecals::OnDecalDestroyed(entt::registry&, entt::entity entity)
	{
		// At once: the entity (and its index) may be reused before the next sync.
		const uint32_t record = Find(entity);
		if (record != c_InvalidIndex)
			Remove(record);
		const size_t index = static_cast<size_t>(entt::to_entity(entity));
		if (index < m_QueuedFlags.size() && m_QueuedFlags[index])
		{
			m_QueuedFlags[index] = 0;
			std::erase(m_Queued, entity);
		}
	}

	void RenderDecals::Queue(entt::entity entity)
	{
		const size_t index = static_cast<size_t>(entt::to_entity(entity));
		if (index >= m_QueuedFlags.size())
			m_QueuedFlags.resize(index + 1, 0);
		if (m_QueuedFlags[index])
			return;
		m_QueuedFlags[index] = 1;
		m_Queued.push_back(entity);
	}

	uint32_t RenderDecals::Find(entt::entity entity) const
	{
		if (entity == entt::null)
			return c_InvalidIndex;
		const size_t index = static_cast<size_t>(entt::to_entity(entity));
		if (index >= m_ByEntityIndex.size())
			return c_InvalidIndex;
		const uint32_t record = m_ByEntityIndex[index];
		return record != c_InvalidIndex && m_Entries[record].Entity == entity ? record : c_InvalidIndex;
	}

	bool RenderDecals::ComputeRecord(const Scene& scene, entt::entity entity, Entry& outEntry, RenderData::DecalData& outData, glm::vec4& outBounds) const
	{
		const entt::registry& registry = scene.GetRegistry();
		if (!registry.valid(entity))
			return false;
		const DecalComponent* decal = registry.try_get<DecalComponent>(entity);
		const WorldTransformComponent* world = registry.try_get<WorldTransformComponent>(entity);
		const IDComponent* id = registry.try_get<IDComponent>(entity);
		if (!decal || !world || !id || !world->ActiveInHierarchy || !decal->Material.IsValid())
			return false;
		// Where the scene draws the decal (between fixed steps while it interpolates), as it draws what it lies on.
		const glm::mat4* drawn = scene.FindDrawnTransform(entity);
		if (!MakeData(drawn ? *drawn : world->Matrix, *decal, 0u, outData, outBounds))
			return false;
		outEntry.Entity = entity;
		outEntry.ID = id->ID;
		outEntry.SortOrder = std::clamp(decal->SortOrder, -DecalComponent::c_SortOrderRange, DecalComponent::c_SortOrderRange);
		outEntry.Material = decal->Material;
		return true;
	}

	uint32_t RenderDecals::FindPlace(const Entry& entry) const
	{
		const auto place = std::upper_bound(m_Entries.begin(), m_Entries.end(), entry, [](const Entry& a, const Entry& b) { return SortsBefore(a, b); });
		return static_cast<uint32_t>(place - m_Entries.begin());
	}

	void RenderDecals::Reindex(uint32_t first)
	{
		for (uint32_t record = first; record < m_Entries.size(); record++)
		{
			const size_t index = static_cast<size_t>(entt::to_entity(m_Entries[record].Entity));
			if (index >= m_ByEntityIndex.size())
				m_ByEntityIndex.resize(index + 1, c_InvalidIndex);
			m_ByEntityIndex[index] = record;
		}
	}

	void RenderDecals::Remove(uint32_t index)
	{
		const Entry& entry = m_Entries[index];
		m_ByEntityIndex[static_cast<size_t>(entt::to_entity(entry.Entity))] = c_InvalidIndex;
		if (entry.MaterialSlot != c_InvalidIndex)
			m_ReleasedSlots.push_back(entry.MaterialSlot);
		m_Entries.erase(m_Entries.begin() + index);
		m_Data.erase(m_Data.begin() + index);
		m_Bounds.erase(m_Bounds.begin() + index);
		Reindex(index);
		m_Version++;
	}

	void RenderDecals::Insert(uint32_t index, const Entry& entry, const RenderData::DecalData& data, const glm::vec4& bounds)
	{
		m_Entries.insert(m_Entries.begin() + index, entry);
		m_Data.insert(m_Data.begin() + index, data);
		m_Bounds.insert(m_Bounds.begin() + index, bounds);
		Reindex(index);
		m_Version++;
	}

	bool RenderDecals::UpdateRecord(const Scene& scene, entt::entity entity, MaterialSlots& slots)
	{
		const uint32_t existing = Find(entity);
		Entry entry;
		RenderData::DecalData data;
		glm::vec4 bounds(0.0f);
		if (!ComputeRecord(scene, entity, entry, data, bounds))
		{
			if (existing == c_InvalidIndex)
				return false;
			Remove(existing);
			return true;
		}
		// The material's slot: the record's own while its material stays.
		if (existing != c_InvalidIndex && m_Entries[existing].Material == entry.Material)
			entry.MaterialSlot = m_Entries[existing].MaterialSlot;
		else
			entry.MaterialSlot = slots.Acquire(entry.Material);
		data.Material.x = entry.MaterialSlot;

		if (existing != c_InvalidIndex)
		{
			const Entry& previous = m_Entries[existing];
			if (previous.SortOrder == entry.SortOrder && previous.ID == entry.ID)
			{
				// Its place in the order holds: changed in place, if at all.
				if (previous.MaterialSlot != entry.MaterialSlot)
					m_ReleasedSlots.push_back(previous.MaterialSlot);
				const bool changed = previous.Material != entry.Material || !SameData(m_Data[existing], data) || !SameBounds(m_Bounds[existing], bounds);
				m_Entries[existing] = entry;
				m_Data[existing] = data;
				m_Bounds[existing] = bounds;
				if (changed)
					m_Version++;
				return changed;
			}
			// Another place in the order: out, and in where it belongs now. The slot stays acquired until the end of the sync.
			const uint32_t previousSlot = previous.MaterialSlot;
			Remove(existing);
			if (previousSlot == entry.MaterialSlot)
				m_ReleasedSlots.pop_back(); // Kept by the new record
		}
		Insert(FindPlace(entry), entry, data, bounds);
		return true;
	}

	uint32_t RenderDecals::Sync(const Scene& scene, std::span<const entt::entity> transformChanges, bool allTransforms, bool drawnChanged, MaterialSlots& slots)
	{
		uint32_t updated = 0;
		for (const entt::entity entity : m_Queued)
		{
			m_QueuedFlags[static_cast<size_t>(entt::to_entity(entity))] = 0;
			updated += UpdateRecord(scene, entity, slots) ? 1u : 0u;
		}
		m_Queued.clear();
		if (!m_Entries.empty())
		{
			const auto updateDecal = [&](entt::entity entity)
			{
				if (Find(entity) != c_InvalidIndex)
					updated += UpdateRecord(scene, entity, slots) ? 1u : 0u;
			};
			if (allTransforms)
			{
				// The entities first: updates move records.
				std::vector<entt::entity> entities;
				entities.reserve(m_Entries.size());
				for (const Entry& entry : m_Entries)
					entities.push_back(entry.Entity);
				for (const entt::entity entity : entities)
					updateDecal(entity);
			}
			else
			{
				for (const entt::entity entity : transformChanges)
					updateDecal(entity);
				// A decal riding what the fixed steps move is drawn with it on every frame.
				if (drawnChanged)
				{
					for (const entt::entity entity : scene.GetInterpolatedEntities())
						updateDecal(entity);
				}
			}
		}
		// A decal that became active again is queued by no signal: activity changes come with the transform changes, which
		// read only entities with records. Those without one are read here when their activity or transform changed.
		if (!allTransforms)
		{
			const entt::registry& registry = scene.GetRegistry();
			for (const entt::entity entity : transformChanges)
			{
				if (Find(entity) == c_InvalidIndex && registry.valid(entity) && registry.all_of<DecalComponent>(entity))
					updated += UpdateRecord(scene, entity, slots) ? 1u : 0u;
			}
		}
		else
		{
			const entt::registry& registry = scene.GetRegistry();
			for (const entt::entity entity : registry.view<DecalComponent>())
			{
				if (Find(entity) == c_InvalidIndex)
					updated += UpdateRecord(scene, entity, slots) ? 1u : 0u;
			}
		}
		for (const uint32_t slot : m_ReleasedSlots)
			slots.Release(slot);
		m_ReleasedSlots.clear();
		return updated;
	}

	bool RenderDecals::Validate(const Scene& scene, std::string* outError) const
	{
		const entt::registry& registry = scene.GetRegistry();
		auto fail = [outError](const std::string& message)
		{
			if (outError)
				*outError = message;
			return false;
		};
		for (uint32_t record = 0; record < m_Entries.size(); record++)
		{
			const Entry& entry = m_Entries[record];
			Entry expected;
			RenderData::DecalData data;
			glm::vec4 bounds(0.0f);
			if (!ComputeRecord(scene, entry.Entity, expected, data, bounds))
				return fail("decal record " + std::to_string(record) + " names an entity whose decal cannot draw");
			data.Material.x = entry.MaterialSlot;
			if (expected.ID != entry.ID || expected.SortOrder != entry.SortOrder || expected.Material != entry.Material || !SameData(data, m_Data[record])
				|| !SameBounds(bounds, m_Bounds[record]))
				return fail("decal record " + std::to_string(record) + " differs from its entity's decal and transform");
			if (record > 0 && !SortsBefore(m_Entries[record - 1], entry))
				return fail("decal record " + std::to_string(record) + " is out of order");
			if (Find(entry.Entity) != record)
				return fail("decal record " + std::to_string(record) + " is not found by its entity");
		}
		for (const entt::entity entity : registry.view<DecalComponent>())
		{
			Entry expected;
			RenderData::DecalData data;
			glm::vec4 bounds(0.0f);
			if (ComputeRecord(scene, entity, expected, data, bounds) && Find(entity) == c_InvalidIndex)
				return fail("a decal that can draw has no record");
		}
		return true;
	}

}
