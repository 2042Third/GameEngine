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
		const glm::vec3 boxSize = decal.GetBoxSize();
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
		const float fadeEnd = std::max(finiteOr(decal.FadeEnd, 0.0f), 0.0f);
		const float fadeStart = fadeEnd > 0.0f ? std::clamp(finiteOr(decal.FadeStart, 0.0f), 0.0f, fadeEnd) : 0.0f;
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

	float RenderDecals::GetTextureUnitsPerMeter(const RenderData::DecalData& data)
	{
		// The rows' lengths are the box's coordinates per meter along X and Z (1 / the side's length): the smaller is the longer side.
		return std::min(glm::length(glm::vec3(data.AxisX)), glm::length(glm::vec3(data.AxisZ)));
	}

	bool RenderDecals::ChangesSurfaces(const RenderData::DecalData& data)
	{
		constexpr uint32_t c_Affects = RenderData::c_DecalAffectsColor | RenderData::c_DecalAffectsNormal | RenderData::c_DecalAffectsSurface
			| RenderData::c_DecalAffectsEmission;
		return (data.Material.y & c_Affects) != 0u && data.Fades.x > 0.0f;
	}

	float RenderDecals::GetCoverage(const RenderData::DecalData& data, const glm::vec3& position, const glm::vec3& normal, float distance)
	{
		const glm::vec3 offset = position - glm::vec3(data.AxisX.w, data.AxisY.w, data.AxisZ.w);
		const glm::vec3 box(glm::dot(glm::vec3(data.AxisX), offset), glm::dot(glm::vec3(data.AxisY), offset), glm::dot(glm::vec3(data.AxisZ), offset));
		if (!(std::abs(box.x) <= 0.5f && std::abs(box.y) <= 0.5f && std::abs(box.z) <= 0.5f))
			return 0.0f;
		const float axisLength = glm::length(glm::vec3(data.AxisY));
		const float normalLength = glm::length(normal);
		if (!(axisLength > 0.0f) || !(normalLength > 0.0f))
			return 0.0f;
		const auto saturate = [](float value) { return std::clamp(value, 0.0f, 1.0f); };
		const float facing = glm::dot(normal / normalLength, glm::vec3(data.AxisY) / axisLength);
		float fade = data.Fades.x * saturate(facing / std::max(data.Fades.y, 1e-4f));
		if (data.Fades.z > 0.0f)
			fade *= saturate((0.5f - std::abs(box.y)) * data.Fades.z);
		if (data.Fades.w > 0.0f)
		{
			const float fadeStart = std::bit_cast<float>(data.Material.z);
			fade *= saturate((data.Fades.w - distance) / std::max(data.Fades.w - fadeStart, 1e-4f));
		}
		return fade;
	}

	bool RenderDecals::LiesUnder(int32_t sortOrderA, UUID idA, int32_t sortOrderB, UUID idB)
	{
		if (sortOrderA != sortOrderB)
			return sortOrderA < sortOrderB;
		return static_cast<uint64_t>(idA) < static_cast<uint64_t>(idB);
	}

	bool RenderDecals::SortsBefore(const Entry& a, const Entry& b)
	{
		return LiesUnder(a.SortOrder, a.ID, b.SortOrder, b.ID);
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
		// At once: the entity (and its index) may be reused before the next sync. The record becomes a hole until then.
		const Location location = Locate(entity);
		if (location.IsValid())
			Remove(location);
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
		const Location location = Locate(entity);
		return location.IsValid() && !location.Pending ? location.Index : c_InvalidIndex;
	}

	RenderDecals::Location RenderDecals::Locate(entt::entity entity) const
	{
		if (entity == entt::null)
			return {};
		const size_t index = static_cast<size_t>(entt::to_entity(entity));
		if (index >= m_ByEntityIndex.size() || m_ByEntityIndex[index] == c_InvalidIndex)
			return {};
		const uint32_t value = m_ByEntityIndex[index];
		if ((value & c_PendingBit) != 0)
		{
			const uint32_t pending = value & ~c_PendingBit;
			return pending < m_PendingEntries.size() && m_PendingEntries[pending].Entity == entity ? Location { pending, true } : Location {};
		}
		return value < m_Entries.size() && m_Entries[value].Entity == entity ? Location { value, false } : Location {};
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

	void RenderDecals::Remove(const Location& location)
	{
		Entry& entry = location.Pending ? m_PendingEntries[location.Index] : m_Entries[location.Index];
		m_ByEntityIndex[static_cast<size_t>(entt::to_entity(entry.Entity))] = c_InvalidIndex;
		if (entry.MaterialSlot != c_InvalidIndex)
			m_ReleasedSlots.push_back(entry.MaterialSlot);
		entry.Entity = entt::null;
		entry.MaterialSlot = c_InvalidIndex;
		if (!location.Pending)
			m_Holes++;
		m_Version++;
	}

	void RenderDecals::AddPending(const Entry& entry, const RenderData::DecalData& data, const glm::vec4& bounds)
	{
		const uint32_t pending = static_cast<uint32_t>(m_PendingEntries.size());
		m_PendingEntries.push_back(entry);
		m_PendingData.push_back(data);
		m_PendingBounds.push_back(bounds);
		const size_t index = static_cast<size_t>(entt::to_entity(entry.Entity));
		if (index >= m_ByEntityIndex.size())
			m_ByEntityIndex.resize(index + 1, c_InvalidIndex);
		m_ByEntityIndex[index] = c_PendingBit | pending;
		m_Version++;
	}

	void RenderDecals::Settle()
	{
		if (m_Holes == 0 && m_PendingEntries.empty())
			return;
		m_PendingOrder.clear();
		for (uint32_t pending = 0; pending < m_PendingEntries.size(); pending++)
		{
			if (m_PendingEntries[pending].Entity != entt::null)
				m_PendingOrder.push_back(pending);
		}
		std::sort(m_PendingOrder.begin(), m_PendingOrder.end(), [this](uint32_t a, uint32_t b) { return SortsBefore(m_PendingEntries[a], m_PendingEntries[b]); });

		const size_t count = m_Entries.size() - m_Holes + m_PendingOrder.size();
		m_MergedEntries.clear();
		m_MergedData.clear();
		m_MergedBounds.clear();
		m_MergedEntries.reserve(count);
		m_MergedData.reserve(count);
		m_MergedBounds.reserve(count);
		size_t record = 0;
		size_t next = 0;
		while (true)
		{
			while (record < m_Entries.size() && m_Entries[record].Entity == entt::null)
				record++;
			const bool hasRecord = record < m_Entries.size();
			const bool hasPending = next < m_PendingOrder.size();
			if (!hasRecord && !hasPending)
				break;
			if (hasPending && (!hasRecord || SortsBefore(m_PendingEntries[m_PendingOrder[next]], m_Entries[record])))
			{
				const uint32_t pending = m_PendingOrder[next++];
				m_MergedEntries.push_back(m_PendingEntries[pending]);
				m_MergedData.push_back(m_PendingData[pending]);
				m_MergedBounds.push_back(m_PendingBounds[pending]);
			}
			else
			{
				m_MergedEntries.push_back(m_Entries[record]);
				m_MergedData.push_back(m_Data[record]);
				m_MergedBounds.push_back(m_Bounds[record]);
				record++;
			}
		}
		std::swap(m_Entries, m_MergedEntries);
		std::swap(m_Data, m_MergedData);
		std::swap(m_Bounds, m_MergedBounds);
		m_PendingEntries.clear();
		m_PendingData.clear();
		m_PendingBounds.clear();
		m_Holes = 0;
		for (uint32_t index = 0; index < m_Entries.size(); index++)
		{
			const size_t entity = static_cast<size_t>(entt::to_entity(m_Entries[index].Entity));
			if (entity >= m_ByEntityIndex.size())
				m_ByEntityIndex.resize(entity + 1, c_InvalidIndex);
			m_ByEntityIndex[entity] = index;
		}
		m_Version++;
	}

	bool RenderDecals::UpdateRecord(const Scene& scene, entt::entity entity, MaterialSlots& slots)
	{
		const Location existing = Locate(entity);
		Entry entry;
		RenderData::DecalData data;
		glm::vec4 bounds(0.0f);
		if (!ComputeRecord(scene, entity, entry, data, bounds))
		{
			if (!existing.IsValid())
				return false;
			Remove(existing);
			return true;
		}
		Entry* previous = existing.IsValid() ? (existing.Pending ? &m_PendingEntries[existing.Index] : &m_Entries[existing.Index]) : nullptr;
		// The material's slot: the record's own while its material stays.
		if (previous && previous->Material == entry.Material)
			entry.MaterialSlot = previous->MaterialSlot;
		else
			entry.MaterialSlot = slots.Acquire(entry.Material);
		data.Material.x = entry.MaterialSlot;

		if (previous)
		{
			// Its place in the order holds (pending records have none yet): changed in place, if at all.
			if (existing.Pending || (previous->SortOrder == entry.SortOrder && previous->ID == entry.ID))
			{
				RenderData::DecalData& previousData = existing.Pending ? m_PendingData[existing.Index] : m_Data[existing.Index];
				glm::vec4& previousBounds = existing.Pending ? m_PendingBounds[existing.Index] : m_Bounds[existing.Index];
				if (previous->MaterialSlot != entry.MaterialSlot)
					m_ReleasedSlots.push_back(previous->MaterialSlot);
				const bool changed = previous->Material != entry.Material || !SameData(previousData, data) || !SameBounds(previousBounds, bounds);
				*previous = entry;
				previousData = data;
				previousBounds = bounds;
				if (changed)
					m_Version++;
				return changed;
			}
			// Another place in the order: a hole where it was, and pending until the sync merges it in. The slot stays acquired until
			// the end of the sync.
			const uint32_t previousSlot = previous->MaterialSlot;
			Remove(existing);
			if (previousSlot == entry.MaterialSlot)
				m_ReleasedSlots.pop_back(); // Kept by the new record
		}
		AddPending(entry, data, bounds);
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
		const entt::registry& registry = scene.GetRegistry();
		const auto* decalStorage = registry.storage<DecalComponent>();
		// A scene without decals reads none of the changes below (the transform changes are the whole scene's).
		if (decalStorage && !decalStorage->empty())
		{
			const auto updateDecal = [&](entt::entity entity)
			{
				if (Locate(entity).IsValid())
					updated += UpdateRecord(scene, entity, slots) ? 1u : 0u;
			};
			if (allTransforms)
			{
				// The entities first: updates move records.
				std::vector<entt::entity> entities;
				entities.reserve(m_Entries.size());
				for (const Entry& entry : m_Entries)
				{
					if (entry.Entity != entt::null)
						entities.push_back(entry.Entity);
				}
				for (const entt::entity entity : entities)
					updateDecal(entity);
				// Those without a record (inactive until now, or never able to draw before).
				for (const entt::entity entity : registry.view<DecalComponent>())
				{
					if (!Locate(entity).IsValid())
						updated += UpdateRecord(scene, entity, slots) ? 1u : 0u;
				}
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
				// A decal that became active again is queued by no signal: activity changes come with the transform changes, which
				// read only entities with records above. Those without one are read here when their activity or transform changed.
				for (const entt::entity entity : transformChanges)
				{
					if (!Locate(entity).IsValid() && registry.valid(entity) && registry.all_of<DecalComponent>(entity))
						updated += UpdateRecord(scene, entity, slots) ? 1u : 0u;
				}
			}
		}
		Settle();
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
		const Entry* previousEntry = nullptr;
		for (uint32_t record = 0; record < m_Entries.size(); record++)
		{
			const Entry& entry = m_Entries[record];
			if (entry.Entity == entt::null)
				continue; // A hole until the next sync
			Entry expected;
			RenderData::DecalData data;
			glm::vec4 bounds(0.0f);
			if (!ComputeRecord(scene, entry.Entity, expected, data, bounds))
				return fail("decal record " + std::to_string(record) + " names an entity whose decal cannot draw");
			data.Material.x = entry.MaterialSlot;
			if (expected.ID != entry.ID || expected.SortOrder != entry.SortOrder || expected.Material != entry.Material || !SameData(data, m_Data[record])
				|| !SameBounds(bounds, m_Bounds[record]))
				return fail("decal record " + std::to_string(record) + " differs from its entity's decal and transform");
			if (previousEntry && !SortsBefore(*previousEntry, entry))
				return fail("decal record " + std::to_string(record) + " is out of order");
			previousEntry = &entry;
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
