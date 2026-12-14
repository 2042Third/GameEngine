#include "Editor/EditorVisibility.h"

#include <Strata/Core/Assert.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Profiling.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>

namespace Strata
{

	namespace
	{

		const std::vector<UUID> c_NoEntities;

		bool Contains(const std::vector<UUID>& sorted, UUID entity)
		{
			return std::binary_search(sorted.begin(), sorted.end(), entity);
		}

		// Adds or removes the entities of a sorted set: those whose membership changed, in the order given (each once). One
		// merge of the sorted changes into the set: Shift+H on a flat scene hides every root at once, which inserting one by
		// one would make quadratic.
		std::vector<UUID> Change(std::vector<UUID>& sorted, std::span<const UUID> entities, bool member)
		{
			std::vector<UUID> changed;
			for (const UUID entity : entities)
			{
				if (entity.IsValid() && std::binary_search(sorted.begin(), sorted.end(), entity) != member)
					changed.push_back(entity);
			}
			if (changed.empty())
				return changed;
			std::vector<UUID> unique = changed;
			std::sort(unique.begin(), unique.end());
			unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
			if (unique.size() != changed.size())
			{
				// Repeats: the first of each stays, in the order given.
				std::vector<uint8_t> taken(unique.size(), 0);
				std::erase_if(changed, [&](UUID entity)
				{
					const size_t index = static_cast<size_t>(std::lower_bound(unique.begin(), unique.end(), entity) - unique.begin());
					return std::exchange(taken[index], uint8_t { 1 }) != 0;
				});
			}
			std::vector<UUID> merged;
			merged.reserve(member ? sorted.size() + unique.size() : sorted.size());
			if (member)
				std::set_union(sorted.begin(), sorted.end(), unique.begin(), unique.end(), std::back_inserter(merged));
			else
				std::set_difference(sorted.begin(), sorted.end(), unique.begin(), unique.end(), std::back_inserter(merged));
			sorted = std::move(merged);
			return changed;
		}

		// The entity and its descendants (through RelationshipComponent's children), appended with `bits`.
		void AppendSubtree(const Scene& scene, Entity root, uint32_t bits, std::vector<std::pair<entt::entity, uint32_t>>& marks)
		{
			const entt::registry& registry = scene.GetRegistry();
			const size_t first = marks.size();
			marks.emplace_back(static_cast<entt::entity>(root), bits);
			for (size_t index = first; index < marks.size(); index++)
			{
				const RelationshipComponent* relationship = registry.try_get<RelationshipComponent>(marks[index].first);
				if (!relationship)
					continue;
				for (const UUID child : relationship->Children)
				{
					if (const Entity entity = scene.GetEntityByUUID(child))
						marks.emplace_back(static_cast<entt::entity>(entity), bits);
				}
			}
		}

		std::optional<std::vector<UUID>> ReadIds(const nlohmann::json& json)
		{
			if (!json.is_array())
				return std::nullopt;
			std::vector<UUID> ids;
			ids.reserve(json.size());
			for (const nlohmann::json& value : json)
			{
				const std::optional<UUID> id = UUIDFromJson(value);
				if (!id || !id->IsValid())
					return std::nullopt;
				ids.push_back(*id);
			}
			std::sort(ids.begin(), ids.end());
			ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
			return ids;
		}

		nlohmann::json WriteIds(const std::vector<UUID>& ids)
		{
			nlohmann::json array = nlohmann::json::array();
			for (const UUID id : ids)
				array.push_back(UUIDToJson(id));
			return array;
		}

	}

	const EditorVisibility::SceneSets* EditorVisibility::FindSets() const
	{
		const auto it = m_Scenes.find(m_SceneHandle);
		return it != m_Scenes.end() ? &it->second : nullptr;
	}

	EditorVisibility::SceneSets& EditorVisibility::GetSets()
	{
		return m_Scenes[m_SceneHandle];
	}

	const std::vector<UUID>& EditorVisibility::GetHidden() const
	{
		const SceneSets* sets = FindSets();
		return sets ? sets->Hidden : c_NoEntities;
	}

	const std::vector<UUID>& EditorVisibility::GetLocked() const
	{
		const SceneSets* sets = FindSets();
		return sets ? sets->Locked : c_NoEntities;
	}

	bool EditorVisibility::IsHidden(UUID entity) const
	{
		return Contains(GetHidden(), entity);
	}

	bool EditorVisibility::IsLocked(UUID entity) const
	{
		return Contains(GetLocked(), entity);
	}

	std::vector<UUID> EditorVisibility::SetHidden(std::span<const UUID> entities, bool hidden)
	{
		std::vector<UUID> changed = Change(GetSets().Hidden, entities, hidden);
		if (!changed.empty())
			Changed();
		return changed;
	}

	std::vector<UUID> EditorVisibility::SetLocked(std::span<const UUID> entities, bool locked)
	{
		std::vector<UUID> changed = Change(GetSets().Locked, entities, locked);
		if (!changed.empty())
			Changed();
		return changed;
	}

	std::vector<UUID> EditorVisibility::RevealAll()
	{
		std::vector<UUID> revealed;
		if (auto it = m_Scenes.find(m_SceneHandle); it != m_Scenes.end())
			revealed = std::exchange(it->second.Hidden, {});
		if (!revealed.empty())
			Changed();
		return revealed;
	}

	bool EditorVisibility::IsLocalView(uint32_t slot) const
	{
		return !GetLocalView(slot).empty();
	}

	const std::vector<UUID>& EditorVisibility::GetLocalView(uint32_t slot) const
	{
		ST_ASSERT(slot >= 1 && slot <= c_Views, "View {} does not exist", slot);
		return slot >= 1 && slot <= c_Views ? m_LocalViews[slot - 1] : c_NoEntities;
	}

	bool EditorVisibility::SetLocalView(uint32_t slot, std::span<const UUID> entities)
	{
		if (slot < 1 || slot > c_Views)
			return false;
		std::vector<UUID> ids;
		for (const UUID entity : entities)
		{
			if (entity.IsValid())
				ids.push_back(entity);
		}
		std::sort(ids.begin(), ids.end());
		ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
		if (ids != m_LocalViews[slot - 1])
		{
			m_LocalViews[slot - 1] = std::move(ids);
			// What counts as made in a local view is what comes after it began: the next Sync takes the scene's entities again.
			m_KnownValid = false;
			Changed();
		}
		return true;
	}

	void EditorVisibility::ClearLocalViews()
	{
		for (std::vector<UUID>& view : m_LocalViews)
		{
			if (!view.empty())
			{
				view.clear();
				m_KnownValid = false;
				Changed();
			}
		}
	}

	void EditorVisibility::EndLocalViews(LocalViewEnd reason)
	{
		for (uint32_t view = 0; view < c_Views; view++)
		{
			if (!m_LocalViews[view].empty())
				m_LocalViewEnds[view] = reason;
		}
		ClearLocalViews();
	}

	void EditorVisibility::UpdateLocalViews(Scene& editScene, std::span<const UUID> selection, uint32_t activeSlot)
	{
		const bool any = std::any_of(m_LocalViews.begin(), m_LocalViews.end(), [](const std::vector<UUID>& view) { return !view.empty(); });
		if (!any)
		{
			m_KnownEntities.clear();
			m_KnownValid = false;
			return;
		}
		const uint64_t hierarchy = editScene.GetHierarchyVersion();
		if (m_KnownValid && hierarchy == m_KnownHierarchy)
			return;
		ST_PROFILE_FUNCTION();
		std::vector<UUID> entities;
		entities.reserve(m_KnownEntities.size() + 16);
		for (const auto [handle, id] : editScene.GetRegistry().view<IDComponent>().each())
			entities.push_back(id.ID);
		std::sort(entities.begin(), entities.end());

		if (m_KnownValid && activeSlot >= 1 && activeSlot <= c_Views && !m_LocalViews[activeSlot - 1].empty())
		{
			// What was made since: the selected among it, without those whose parent was made with them (they come along).
			std::vector<UUID> made;
			std::set_difference(entities.begin(), entities.end(), m_KnownEntities.begin(), m_KnownEntities.end(), std::back_inserter(made));
			std::vector<UUID> joining;
			for (const UUID id : selection)
			{
				if (!std::binary_search(made.begin(), made.end(), id))
					continue;
				const Entity entity = editScene.GetEntityByUUID(id);
				const Entity parent = entity ? entity.GetParent() : Entity();
				if (entity && !(parent && std::binary_search(made.begin(), made.end(), parent.GetUUID())))
					joining.push_back(id);
			}
			if (!joining.empty())
			{
				std::vector<UUID>& view = m_LocalViews[activeSlot - 1];
				view.insert(view.end(), joining.begin(), joining.end());
				std::sort(view.begin(), view.end());
				view.erase(std::unique(view.begin(), view.end()), view.end());
				Changed();
			}
		}
		// A local view whose entities are all gone ends.
		for (uint32_t view = 0; view < c_Views; view++)
		{
			std::vector<UUID>& ids = m_LocalViews[view];
			if (!ids.empty() && std::none_of(ids.begin(), ids.end(), [&](UUID id) { return std::binary_search(entities.begin(), entities.end(), id); }))
			{
				ids.clear();
				m_LocalViewEnds[view] = LocalViewEnd::Emptied;
				Changed();
			}
		}
		m_KnownEntities = std::move(entities);
		m_KnownValid = std::any_of(m_LocalViews.begin(), m_LocalViews.end(), [](const std::vector<UUID>& view) { return !view.empty(); });
		m_KnownHierarchy = hierarchy;
	}

	ProxyVisibilityFilter EditorVisibility::GetViewFilter(uint32_t slot) const
	{
		ProxyVisibilityFilter filter;
		filter.Exclude = ProxyVisibilityBits::EditorHidden;
		if (slot >= 1 && slot <= c_Views && !m_LocalViews[slot - 1].empty())
			filter.Require = ProxyVisibilityBits::InLocalView(slot - 1);
		return filter;
	}

	SceneQueryFilter EditorVisibility::MakeQueryFilter(uint32_t slot, SceneQueryExclude andExclude) const
	{
		SceneQueryFilter filter;
		filter.Visibility = GetViewFilter(slot);
		if (m_LockedEntities.empty() && !andExclude)
			return filter;
		filter.Exclude = [this, andExclude = std::move(andExclude)](Entity entity)
		{
			return IsLockedInScene(entity) || (andExclude && andExclude(entity));
		};
		return filter;
	}

	bool EditorVisibility::IsHiddenInScene(Entity entity) const
	{
		if (!entity || entity.GetScene() != m_SyncedScenePointer)
			return false;
		const entt::entity handle = static_cast<entt::entity>(entity);
		const auto at = std::lower_bound(m_Marks.begin(), m_Marks.end(), handle, [](const auto& mark, entt::entity value) { return mark.first < value; });
		return at != m_Marks.end() && at->first == handle && (at->second & ProxyVisibilityBits::EditorHidden) != 0;
	}

	bool EditorVisibility::IsLockedInScene(Entity entity) const
	{
		if (!entity || entity.GetScene() != m_SyncedScenePointer)
			return false;
		return std::binary_search(m_LockedEntities.begin(), m_LockedEntities.end(), static_cast<entt::entity>(entity));
	}

	EditorVisibility::UntitledSets EditorVisibility::TakeUntitledSets()
	{
		UntitledSets sets;
		if (auto it = m_Scenes.find(UUID::Null()); it != m_Scenes.end())
		{
			sets.Hidden = std::move(it->second.Hidden);
			sets.Locked = std::move(it->second.Locked);
			m_Scenes.erase(it);
			Changed();
		}
		return sets;
	}

	void EditorVisibility::RestoreUntitledSets(UntitledSets sets)
	{
		if (sets.Hidden.empty() && sets.Locked.empty())
			return;
		SceneSets& restored = m_Scenes[UUID::Null()];
		restored.Hidden = std::move(sets.Hidden);
		restored.Locked = std::move(sets.Locked);
		Changed();
	}

	void EditorVisibility::Sync(const Ref<Scene>& active, const Ref<Scene>& editScene, AssetHandle sceneHandle, std::span<const UUID> selection,
		uint32_t activeSlot)
	{
		if (sceneHandle != m_SceneHandle)
		{
			const Ref<Scene> syncedEdit = m_SyncedEditScene.lock();
			if (syncedEdit && syncedEdit == editScene)
			{
				// The same scene under a new handle (saved as a new asset): its sets go with it.
				if (auto it = m_Scenes.find(m_SceneHandle); it != m_Scenes.end())
				{
					SceneSets sets = std::move(it->second);
					m_Scenes.erase(it);
					m_Scenes[sceneHandle] = std::move(sets);
				}
			}
			else
			{
				// Another scene: an untitled scene's sets go with it, and local views end.
				if (!m_SceneHandle.IsValid())
					m_Scenes.erase(m_SceneHandle);
				EndLocalViews(LocalViewEnd::SceneChanged);
			}
			m_SceneHandle = sceneHandle;
			Changed();
		}
		else if (m_SyncedEditScene.lock() != editScene)
		{
			// Another scene of the same handle (opened again, reverted): local views end; an untitled scene's sets go.
			if (!m_SyncedEditScene.expired() || m_SyncedScenePointer)
			{
				if (!m_SceneHandle.IsValid())
					m_Scenes.erase(m_SceneHandle);
				EndLocalViews(LocalViewEnd::SceneChanged);
				Changed();
			}
		}
		m_SyncedEditScene = editScene;
		// The edited scene changes only while it is the active one (a play run changes its running copy).
		if (editScene && active == editScene)
			UpdateLocalViews(*editScene, selection, activeSlot);

		if (!active)
		{
			m_SyncedScene.reset();
			m_SyncedScenePointer = nullptr;
			m_Marks.clear();
			m_LockedEntities.clear();
			m_HiddenEntityCount = 0;
			return;
		}
		const bool sceneChanged = m_SyncedScene.lock() != active;
		if (!sceneChanged && m_SyncedVersion == m_Version && m_SyncedHierarchy == active->GetHierarchyVersion())
			return;
		if (sceneChanged)
		{
			// Bits a clone took from its source (a play copy), or that another owner left, are not this state's.
			RenderScene::Get(*active).ClearVisibilityBits();
			m_Marks.clear();
			m_SyncedScene = active;
			m_SyncedScenePointer = active.get();
		}
		Mark(*active);
		m_SyncedVersion = m_Version;
		m_SyncedHierarchy = active->GetHierarchyVersion();
	}

	void EditorVisibility::Mark(Scene& scene)
	{
		ST_PROFILE_FUNCTION();
		std::vector<std::pair<entt::entity, uint32_t>>& marks = m_MarkScratch;
		marks.clear();
		for (const UUID id : GetHidden())
		{
			if (const Entity entity = scene.GetEntityByUUID(id))
				AppendSubtree(scene, entity, ProxyVisibilityBits::EditorHidden, marks);
		}
		for (uint32_t view = 0; view < c_Views; view++)
		{
			for (const UUID id : m_LocalViews[view])
			{
				if (const Entity entity = scene.GetEntityByUUID(id))
					AppendSubtree(scene, entity, ProxyVisibilityBits::InLocalView(view), marks);
			}
		}
		// One entry per entity, its bits combined.
		std::sort(marks.begin(), marks.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		size_t count = 0;
		for (size_t index = 0; index < marks.size(); index++)
		{
			if (count > 0 && marks[count - 1].first == marks[index].first)
				marks[count - 1].second |= marks[index].second;
			else
				marks[count++] = marks[index];
		}
		marks.resize(count);

		// Only what changed reaches the render scene: entities no longer marked lose their bits.
		RenderScene& renderScene = RenderScene::Get(scene);
		const entt::registry& registry = scene.GetRegistry();
		size_t old = 0;
		for (const auto& [entity, bits] : marks)
		{
			while (old < m_Marks.size() && m_Marks[old].first < entity)
			{
				if (registry.valid(m_Marks[old].first))
					renderScene.SetVisibilityBits(m_Marks[old].first, 0);
				old++;
			}
			const bool same = old < m_Marks.size() && m_Marks[old].first == entity && m_Marks[old].second == bits;
			if (old < m_Marks.size() && m_Marks[old].first == entity)
				old++;
			if (!same)
				renderScene.SetVisibilityBits(entity, bits);
		}
		for (; old < m_Marks.size(); old++)
		{
			if (registry.valid(m_Marks[old].first))
				renderScene.SetVisibilityBits(m_Marks[old].first, 0);
		}
		std::swap(m_Marks, marks);
		m_HiddenEntityCount = static_cast<uint32_t>(std::count_if(m_Marks.begin(), m_Marks.end(),
			[](const auto& mark) { return (mark.second & ProxyVisibilityBits::EditorHidden) != 0; }));

		std::vector<std::pair<entt::entity, uint32_t>>& locked = m_LockedScratch;
		locked.clear();
		for (const UUID id : GetLocked())
		{
			if (const Entity entity = scene.GetEntityByUUID(id))
				AppendSubtree(scene, entity, 0, locked);
		}
		m_LockedEntities.clear();
		m_LockedEntities.reserve(locked.size());
		for (const auto& [entity, bits] : locked)
			m_LockedEntities.push_back(entity);
		std::sort(m_LockedEntities.begin(), m_LockedEntities.end());
		m_LockedEntities.erase(std::unique(m_LockedEntities.begin(), m_LockedEntities.end()), m_LockedEntities.end());
	}

	void EditorVisibility::Prune(const Scene& scene, AssetHandle sceneHandle)
	{
		const auto it = m_Scenes.find(sceneHandle);
		if (it == m_Scenes.end())
			return;
		const auto missing = [&scene](UUID id) { return !scene.GetEntityByUUID(id); };
		const size_t before = it->second.Hidden.size() + it->second.Locked.size();
		std::erase_if(it->second.Hidden, missing);
		std::erase_if(it->second.Locked, missing);
		if (it->second.Hidden.size() + it->second.Locked.size() != before)
			Changed();
		if (it->second.Hidden.empty() && it->second.Locked.empty())
			m_Scenes.erase(it);
	}

	void EditorVisibility::Reset()
	{
		if (const Ref<Scene> synced = m_SyncedScene.lock())
			RenderScene::Get(*synced).ClearVisibilityBits();
		m_Scenes.clear();
		m_SceneHandle = UUID::Null();
		for (std::vector<UUID>& view : m_LocalViews)
			view.clear();
		m_LocalViewEnds = {};
		m_KnownEntities.clear();
		m_KnownValid = false;
		m_SyncedScene.reset();
		m_SyncedScenePointer = nullptr;
		m_SyncedEditScene.reset();
		m_Marks.clear();
		m_LockedEntities.clear();
		m_HiddenEntityCount = 0;
		Changed();
	}

	nlohmann::json EditorVisibility::ToJson() const
	{
		nlohmann::json scenes = nlohmann::json::object();
		for (const auto& [scene, sets] : m_Scenes)
		{
			if (!scene.IsValid() || (sets.Hidden.empty() && sets.Locked.empty()))
				continue;
			scenes[scene.ToString()] = { { "Hidden", WriteIds(sets.Hidden) }, { "Locked", WriteIds(sets.Locked) } };
		}
		return scenes;
	}

	bool EditorVisibility::FromJson(const nlohmann::json& json, std::string* outError)
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		if (!json.is_object())
			return fail("must be an object of scene handles");
		std::map<AssetHandle, SceneSets> scenes;
		for (const auto& [key, value] : json.items())
		{
			const std::optional<UUID> scene = UUID::FromString(key);
			if (!scene || !scene->IsValid())
				return fail(fmt::format("'{}' is not a scene handle", key));
			if (!value.is_object())
				return fail(fmt::format("scene {}: must be an object", key));
			SceneSets sets;
			for (const auto& [name, target] : { std::pair<const char*, std::vector<UUID>*> { "Hidden", &sets.Hidden }, { "Locked", &sets.Locked } })
			{
				const nlohmann::json* list = JsonUtils::Find(value, name);
				if (!list)
					continue;
				std::optional<std::vector<UUID>> ids = ReadIds(*list);
				if (!ids)
					return fail(fmt::format("scene {}: '{}' must be an array of entity ids", key, name));
				*target = std::move(*ids);
			}
			scenes.insert_or_assign(*scene, std::move(sets));
		}
		// The edited scene's sets (an untitled one's) stay; the saved scenes take the file's.
		if (auto current = m_Scenes.find(m_SceneHandle); current != m_Scenes.end() && !m_SceneHandle.IsValid())
			scenes.insert_or_assign(m_SceneHandle, std::move(current->second));
		m_Scenes = std::move(scenes);
		Changed();
		return true;
	}

}
