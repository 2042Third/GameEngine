#include "Editor/SceneEdit.h"

#include <Strata/Core/Assert.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/ComponentAccess.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/SceneSerializer.h>
#include <Strata/Scene/UnknownComponents.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace Strata
{

	namespace
	{

		// Replaces the components that differ from the snapshot. Components are reset to defaults before the
		// snapshot is applied, so properties and extra data match it exactly.
		void ApplyComponents(Scene& scene, Entity entity, const nlohmann::json& components)
		{
			entt::registry& registry = scene.GetRegistry();
			const entt::entity handle = entity.GetHandle();
			for (const ComponentInfo* info : ComponentRegistry::GetAll())
			{
				if (HasFlag(info->Flags, ComponentFlags::NoSerialize))
					continue;

				const bool present = info->Has(registry, handle);
				const auto target = components.is_object() ? components.find(info->Name) : components.end();
				if (target == components.end())
				{
					if (present && info->IsRemovable())
						info->Remove(registry, handle);
					continue;
				}

				if (present && ComponentAccess::Serialize(*info, info->Get(registry, handle)) == *target)
					continue;
				if (present && info->IsRemovable())
					info->Remove(registry, handle);
				void* component = info->Add(registry, handle);
				std::string error;
				std::vector<std::string> warnings;
				if (!ComponentAccess::Deserialize(*info, component, *target, false, &error, &warnings))
					ST_WARN("Restoring component {} of entity {}: {}", info->Name, entity.GetUUID().ToString(), error);
				info->MarkModified(registry, handle);
			}

			// The snapshot's components that this build does not register are what the entity keeps unchanged.
			nlohmann::json unknown = nlohmann::json::object();
			if (components.is_object())
			{
				for (const auto& [name, component] : components.items())
				{
					if (!ComponentRegistry::Find(name))
						unknown[name] = component;
				}
			}
			const UnknownComponentsComponent* kept = registry.try_get<UnknownComponentsComponent>(handle);
			if (unknown.empty())
			{
				if (kept)
					registry.remove<UnknownComponentsComponent>(handle);
			}
			else if (!kept || kept->Components != unknown)
			{
				registry.emplace_or_replace<UnknownComponentsComponent>(handle, UnknownComponentsComponent { std::move(unknown) });
			}
		}

	}

	namespace SceneEdit
	{

		EntityState CaptureEntity(const Scene& scene, UUID id)
		{
			EntityState state;
			state.ID = id;
			Entity entity = scene.GetEntityByUUID(id);
			if (!entity)
				return state;
			state.Exists = true;
			state.Components = ComponentAccess::SerializeEntityComponents(entity);
			if (const UnknownComponentsComponent* unknown = entity.TryGetComponent<UnknownComponentsComponent>())
				unknown->AppendTo(state.Components);
			state.Parent = entity.GetComponent<RelationshipComponent>().Parent;
			// Cached by the scene: wide sibling lists are not searched per capture.
			state.SiblingIndex = scene.GetSiblingIndex(entity);
			if (const SubSceneStatus* status = scene.GetSubSceneStatus(scene.GetSubSceneOf(entity)))
				state.Cell = status->Scene;
			return state;
		}

		std::vector<EntityState> CaptureEntities(const Scene& scene, const std::vector<UUID>& ids)
		{
			std::vector<EntityState> states;
			states.reserve(ids.size());
			for (UUID id : ids)
				states.push_back(CaptureEntity(scene, id));
			return states;
		}

		std::string QuoteName(std::string_view name)
		{
			if (name.size() <= c_MaxNameInStep)
				return fmt::format("'{}'", name);
			// Cut between UTF-8 sequences.
			size_t end = c_MaxNameInStep;
			while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80)
				end--;
			return fmt::format("'{}...'", name.substr(0, end));
		}

		std::string DescribeEntities(std::span<const Entity> entities)
		{
			if (entities.size() == 1)
				return QuoteName(entities.front().GetName());
			return fmt::format("{} entities", entities.size());
		}

		std::string GetBaseName(std::string_view name)
		{
			// " (<digits>)" at the end, after something.
			if (name.size() < 5 || name.back() != ')')
				return std::string(name);
			const size_t open = name.rfind(" (");
			if (open == std::string_view::npos || open == 0 || open + 3 > name.size() - 1)
				return std::string(name);
			const std::string_view digits = name.substr(open + 2, name.size() - open - 3);
			if (digits.empty() || !std::all_of(digits.begin(), digits.end(), [](char character) { return character >= '0' && character <= '9'; }))
				return std::string(name);
			return std::string(name.substr(0, open));
		}

		bool MakeNameUnique(Scene& scene, Entity entity, NameNumbers* numbers)
		{
			NameComponent& component = entity.GetComponent<NameComponent>();
			const Entity parent = entity.GetParent();
			if (!scene.HasChildNamed(parent, component.Name, entity))
				return false;
			const std::string base = GetBaseName(component.Name);
			// Numbers below the one this command gave last under the parent were taken then, and still are.
			const std::string key = fmt::format("{}/{}", parent ? parent.GetUUID().ToString() : std::string(), base);
			uint64_t number = 1;
			if (numbers)
			{
				if (const auto next = numbers->find(key); next != numbers->end())
					number = next->second;
			}
			for (;; number++)
			{
				std::string candidate = fmt::format("{} ({})", base, number);
				if (scene.HasChildNamed(parent, candidate, entity))
					continue;
				component.Name = std::move(candidate);
				entity.MarkModified<NameComponent>();
				if (numbers)
					(*numbers)[key] = number + 1;
				return true;
			}
		}

		std::vector<UUID> CollectSubtree(const Scene& scene, UUID id)
		{
			std::vector<UUID> subtree;
			std::vector<UUID> stack = { id };
			while (!stack.empty())
			{
				const UUID current = stack.back();
				stack.pop_back();
				Entity entity = scene.GetEntityByUUID(current);
				if (!entity)
					continue;
				subtree.push_back(current);
				const std::vector<UUID>& children = entity.GetComponent<RelationshipComponent>().Children;
				stack.insert(stack.end(), children.rbegin(), children.rend());
			}
			return subtree;
		}

		void ApplyEntities(Scene& scene, const std::vector<EntityState>& states)
		{
			// Removals first: descendants that must exist are recreated below. One batch, so that removing many entities from
			// a long sibling list stays linear.
			std::vector<Entity> removed;
			for (const EntityState& state : states)
			{
				if (state.Exists)
					continue;
				if (Entity entity = scene.GetEntityByUUID(state.ID))
					removed.push_back(entity);
			}
			scene.DestroyEntities(removed);

			// Missing entities are recreated in one batch, with their UUIDs, components and the links among them (linear
			// even for large subtrees). States are captured parents first, so siblings keep their order.
			std::unordered_map<UUID, const EntityState*> recreated;
			for (const EntityState& state : states)
			{
				if (state.Exists && !scene.GetEntityByUUID(state.ID))
					recreated.emplace(state.ID, &state);
			}
			if (!recreated.empty())
			{
				nlohmann::json entities = nlohmann::json::array();
				for (const EntityState& state : states)
				{
					if (!recreated.contains(state.ID))
						continue;
					nlohmann::json entity = { { "ID", UUIDToJson(state.ID) }, { "Components", state.Components } };
					if (state.Parent.IsValid() && recreated.contains(state.Parent))
						entity["Parent"] = UUIDToJson(state.Parent);
					entities.push_back(std::move(entity));
				}
				EntityInstantiationOptions options;
				options.GenerateNewUUIDs = false;
				options.ReportUnknownComponents = false; // Snapshots of this scene: its unknown components are no news
				std::string error;
				std::vector<std::string> warnings;
				SceneSerializer::DeserializeEntities(scene, { { "Entities", std::move(entities) } }, options, &error, &warnings);
				if (!error.empty())
					ST_ERROR("Restoring entities failed: {}", error);
				for (const std::string& warning : warnings)
					ST_WARN("Restoring entities: {}", warning);
			}

			for (const EntityState& state : states)
			{
				if (!state.Exists || recreated.contains(state.ID))
					continue;
				if (Entity entity = scene.GetEntityByUUID(state.ID))
					ApplyComponents(scene, entity, state.Components);
			}

			// Hierarchy: the sibling lists in which an entity's parent or position differs are placed again, in one batch
			// (detached first so that no intermediate parent link can form a cycle, then each lands at its recorded position),
			// so that restoring many positions in a long sibling list stays linear. Every recorded entity of such a list is
			// placed, not only those whose position differs: positions can agree by chance while the order does not (two
			// entities moved around an untracked one, or a recreated entity appended where its recorded position lies).
			std::unordered_set<UUID> listsToPlace; // By recorded parent (null: the roots)
			for (const EntityState& state : states)
			{
				if (!state.Exists)
					continue;
				Entity entity = scene.GetEntityByUUID(state.ID);
				if (entity && (entity.GetComponent<RelationshipComponent>().Parent != state.Parent || scene.GetSiblingIndex(entity) != state.SiblingIndex))
					listsToPlace.insert(state.Parent);
			}
			std::vector<Scene::EntityPlacement> placements;
			for (const EntityState& state : states)
			{
				if (state.Exists && listsToPlace.contains(state.Parent) && scene.GetEntityByUUID(state.ID))
					placements.push_back({ state.ID, state.Parent, state.SiblingIndex });
			}
			if (!scene.PlaceEntities(placements))
				ST_WARN("Restoring the hierarchy: some entities could not be placed under their recorded parent and stay at the top level");

			// Membership: top-level entities go back into the cells they belonged to (CheckCells made sure they are loaded).
			for (const EntityState& state : states)
			{
				if (!state.Exists || state.Parent.IsValid())
					continue;
				const Entity entity = scene.GetEntityByUUID(state.ID);
				if (!entity)
					continue;
				const SubSceneStatus* current = scene.GetSubSceneStatus(scene.GetSubSceneOf(entity));
				if ((current ? current->Scene : UUID::Null()) == state.Cell)
					continue;
				const SubSceneID target = state.Cell.IsValid() ? scene.FindSubSceneBySource(state.Cell) : 0;
				if (state.Cell.IsValid() && !scene.IsSubSceneLoaded(target))
					ST_WARN("Restoring '{}': its cell {} is not loaded; it stays where it is", entity.GetName(), state.Cell.ToString());
				else
					scene.SetSubSceneOf(entity, target);
			}
		}

		bool CheckCells(Scene& scene, const std::vector<EntityState>& states, std::string* outError)
		{
			std::vector<AssetHandle> missing;
			for (const EntityState& state : states)
			{
				if (!state.Cell.IsValid())
					continue;
				if (!scene.IsSubSceneLoaded(scene.FindSubSceneBySource(state.Cell)) && std::find(missing.begin(), missing.end(), state.Cell) == missing.end())
					missing.push_back(state.Cell);
			}
			if (missing.empty())
				return true;
			ISceneCellLoader* loader = scene.GetService<ISceneCellLoader>();
			for (const AssetHandle cell : missing)
			{
				if (loader)
					loader->RequestCell(cell);
			}
			if (outError)
			{
				const std::string name = loader ? loader->DescribeCell(missing.front()) : missing.front().ToString();
				*outError = loader ? fmt::format("the step changes cell {}, which is not loaded; it is loading now, undo again once it is in", name)
					: fmt::format("the step changes the sub-scene of scene asset {}, which is not loaded", name);
			}
			return false;
		}

		void LinkCells(std::vector<EntityState>& before, std::vector<EntityState>& after)
		{
			ST_CORE_ASSERT(before.size() == after.size(), "A step's states list the same entities ({} before, {} after)", before.size(), after.size());
			for (size_t index = 0; index < before.size() && index < after.size(); index++)
			{
				EntityState& from = before[index];
				EntityState& to = after[index];
				ST_CORE_ASSERT(from.ID == to.ID, "A step's states list the same entities in the same order");
				if (!from.Exists && to.Exists)
					from.Cell = to.Cell;
				else if (from.Exists && !to.Exists)
					to.Cell = from.Cell;
			}
		}

	}

	SceneEditAction::SceneEditAction(Scene& scene, std::string name, std::vector<EntityState> before, std::vector<EntityState> after, std::string mergeKey)
		: m_Scene(&scene), m_Name(std::move(name)), m_MergeKey(std::move(mergeKey))
	{
		SceneEdit::LinkCells(before, after);
		m_Before = CreateRef<const std::vector<EntityState>>(std::move(before));
		m_After = CreateRef<const std::vector<EntityState>>(std::move(after));
	}

	bool SceneEditAction::Execute(std::string* outError)
	{
		if (!SceneEdit::CheckCells(*m_Scene, *m_After, outError))
			return false;
		SceneEdit::ApplyEntities(*m_Scene, *m_After);
		return true;
	}

	bool SceneEditAction::Undo(std::string* outError)
	{
		if (!SceneEdit::CheckCells(*m_Scene, *m_Before, outError))
			return false;
		SceneEdit::ApplyEntities(*m_Scene, *m_Before);
		return true;
	}

	bool SceneEditAction::MergeWith(const EditorAction& next)
	{
		const auto* edit = dynamic_cast<const SceneEditAction*>(&next);
		if (!edit || m_MergeKey.empty() || edit->m_MergeKey != m_MergeKey || edit->m_Scene != m_Scene || edit->m_After->size() != m_After->size())
			return false;
		for (size_t index = 0; index < m_After->size(); index++)
		{
			if ((*edit->m_After)[index].ID != (*m_After)[index].ID)
				return false;
		}
		m_After = edit->m_After;
		return true;
	}

	SceneSettingsAction::SceneSettingsAction(Scene& scene, const SceneSettings& before, const SceneSettings& after)
		: m_Scene(scene), m_Before(before), m_After(after)
	{
	}

	const std::string& SceneSettingsAction::GetName() const
	{
		static const std::string s_Name = "Change Scene Settings";
		return s_Name;
	}

	bool SceneSettingsAction::Execute(std::string*)
	{
		m_Scene.GetSettings() = m_After;
		return true;
	}

	bool SceneSettingsAction::Undo(std::string*)
	{
		m_Scene.GetSettings() = m_Before;
		return true;
	}

	SceneEditTransaction::SceneEditTransaction(Scene& scene, std::string name, const std::vector<UUID>& entities, std::string mergeKey)
		: m_Scene(scene), m_Name(std::move(name)), m_MergeKey(std::move(mergeKey))
	{
		std::vector<UUID> tracked;
		for (UUID id : entities)
		{
			if (id.IsValid() && m_Tracked.insert(id).second)
				tracked.push_back(id);
		}
		for (EntityState& state : SceneEdit::CaptureEntities(m_Scene, tracked))
			m_Before.push_back(std::move(state));
		m_Entities = std::move(tracked);
	}

	void SceneEditTransaction::Track(UUID id)
	{
		if (!id.IsValid() || !m_Tracked.insert(id).second)
			return;
		m_Entities.push_back(id);
		m_Before.push_back(SceneEdit::CaptureEntity(m_Scene, id));
	}

	void SceneEditTransaction::TrackSubtree(UUID id)
	{
		std::vector<UUID> untracked;
		for (UUID entity : SceneEdit::CollectSubtree(m_Scene, id))
		{
			if (m_Tracked.insert(entity).second)
				untracked.push_back(entity);
		}
		for (EntityState& state : SceneEdit::CaptureEntities(m_Scene, untracked))
			m_Before.push_back(std::move(state));
		m_Entities.insert(m_Entities.end(), untracked.begin(), untracked.end());
	}

	void SceneEditTransaction::TrackCreated(UUID id)
	{
		for (UUID entity : SceneEdit::CollectSubtree(m_Scene, id))
		{
			if (!m_Tracked.insert(entity).second)
				continue;
			m_Entities.push_back(entity);
			EntityState state;
			state.ID = entity;
			m_Before.push_back(std::move(state));
		}
	}

	void SceneEditTransaction::Rollback()
	{
		SceneEdit::ApplyEntities(m_Scene, m_Before);
		m_Before.clear();
		m_Entities.clear();
		m_Tracked.clear();
	}

	bool SceneEditTransaction::HasChanges() const
	{
		return SceneEdit::CaptureEntities(m_Scene, m_Entities) != m_Before;
	}

	bool SceneEditTransaction::Commit(UndoStack& undoStack)
	{
		Scope<EditorAction> action = TakeAction();
		if (!action)
			return false;
		undoStack.Record(std::move(action));
		return true;
	}

	Scope<EditorAction> SceneEditTransaction::TakeAction()
	{
		std::vector<EntityState> after = SceneEdit::CaptureEntities(m_Scene, m_Entities);
		if (after == m_Before)
			return nullptr;
		Scope<EditorAction> action = CreateScope<SceneEditAction>(m_Scene, m_Name, std::move(m_Before), std::move(after), m_MergeKey);
		m_Before.clear();
		m_Entities.clear();
		m_Tracked.clear();
		return action;
	}

}
