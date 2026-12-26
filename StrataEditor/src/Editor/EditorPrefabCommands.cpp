#include "Editor/AssetEdit.h"
#include "Editor/DocumentSaver.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/ModelClipEdit.h"
#include "Editor/PrefabSync.h"
#include "Editor/SceneEdit.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/ComponentAccess.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Prefab.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/PrefabOverrides.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneDocumentWriter.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		// prefab.apply's undo step: the prefab's file and the scene's links and updated instances (a group), and the snapshot
		// the editor's PrefabSync compares instances with, which follows the file both ways.
		class PrefabApplyAction final : public EditorAction
		{
		public:
			PrefabApplyAction(EditorContext& context, Scope<EditorActionGroup> group, AssetHandle prefab, nlohmann::json before, nlohmann::json after)
				: m_Context(context), m_Group(std::move(group)), m_Prefab(prefab), m_Before(std::move(before)), m_After(std::move(after))
			{
			}

			const std::string& GetName() const override { return m_Group->GetName(); }
			bool ChangesScene() const override { return m_Group->ChangesScene(); }
			SceneChangeKind GetSceneChange() const override { return m_Group->GetSceneChange(); }
			Ref<const std::vector<EntityState>> GetEntityStates(bool undone) const override { return m_Group->GetEntityStates(undone); }

			bool Execute(std::string* outError) override
			{
				if (!m_Group->Execute(outError))
					return false;
				m_Context.GetPrefabSync().SetBaseline(m_Context, m_Prefab, m_After);
				return true;
			}

			bool Undo(std::string* outError) override
			{
				if (!m_Group->Undo(outError))
					return false;
				m_Context.GetPrefabSync().SetBaseline(m_Context, m_Prefab, m_Before);
				return true;
			}
		private:
			EditorContext& m_Context;
			Scope<EditorActionGroup> m_Group;
			AssetHandle m_Prefab;
			nlohmann::json m_Before;
			nlohmann::json m_After;
		};

		// The instance root of the "entity" parameter (an entity of the instance, its root or below). Records the problem
		// in the arguments when it is not linked to a prefab.
		Entity GetInstanceRoot(CommandArguments& arguments, Scene& scene)
		{
			const Entity entity = arguments.GetEntity(scene, "entity");
			if (!arguments.IsValid())
				return {};
			const Entity root = PrefabInstances::FindInstanceRoot(entity);
			if (!root)
				arguments.SetError(fmt::format("Parameter 'entity': '{}' is not part of a prefab instance", entity.GetName()));
			return root;
		}

		std::string DescribeAssetName(const EditorContext& context, AssetHandle asset)
		{
			const EditorAssetManager* assets = context.GetAssetManager();
			const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(asset) : std::nullopt;
			return metadata ? metadata->Path : asset.ToString();
		}

		// The instance's entities linked to its prefab, by their prefab entity ids.
		std::unordered_map<UUID, UUID> MapInstanceEntities(Scene& scene, Entity root)
		{
			std::unordered_map<UUID, UUID> entities;
			const AssetHandle prefab = PrefabInstances::GetPrefab(root);
			for (const UUID id : SceneEdit::CollectSubtree(scene, root.GetUUID()))
			{
				const PrefabInstanceComponent* link = scene.GetEntityByUUID(id).TryGetComponent<PrefabInstanceComponent>();
				if (link && link->Prefab == prefab)
					entities.emplace(link->PrefabEntityID, id);
			}
			return entities;
		}

		// An instance's overrides as commands report them: the scene's entity (null for an entity the instance removed), the
		// prefab's entity id, the component, the property and the kind.
		nlohmann::json DescribeOverrides(Scene& scene, Entity root, const std::vector<PrefabOverride>& overrides)
		{
			const std::unordered_map<UUID, UUID> entities = MapInstanceEntities(scene, root);
			nlohmann::json list = nlohmann::json::array();
			for (const PrefabOverride& entry : overrides)
			{
				const auto entity = entities.find(entry.Entity);
				list.push_back({ { "entity", entity != entities.end() ? UUIDToJson(entity->second) : nlohmann::json(nullptr) },
					{ "prefabEntity", entry.Entity.ToString() }, { "component", entry.Component }, { "property", entry.Property },
					{ "kind", PrefabOverrides::KindToString(entry.Kind) } });
			}
			return list;
		}

		nlohmann::json ToJson(const std::vector<UUID>& ids)
		{
			nlohmann::json array = nlohmann::json::array();
			for (const UUID id : ids)
				array.push_back(UUIDToJson(id));
			return array;
		}

		// The answer of a command that changed the active scene: while it runs, the change belongs to the running copy, which
		// play.stop discards, and the answer says so (and replays of the session leave it out: RunningCopy).
		EditorCommandResult FinishSceneChange(const EditorContext& context, nlohmann::json result)
		{
			const bool playing = context.IsPlaying();
			if (playing)
				result["warning"] = GetRunningCopyWarning(context);
			EditorCommandResult outcome = EditorCommandResult::Ok(std::move(result));
			outcome.RunningCopy = playing;
			return outcome;
		}

		// What prefab.instantiate {instances} makes at most in one call.
		constexpr size_t c_MaxInstances = 100'000;

		// An instance of prefab.instantiate {instances}: where it goes and what its root gets.
		struct InstanceRequest
		{
			Entity Parent;
			const nlohmann::json* Components = nullptr;
			bool TransformOnly = true;  // Only a Transform (or nothing): made with the others of its parent by InstantiateMany
			glm::mat4 Transform { 1.0f }; // TransformOnly: the root's local transform
		};

		// prefab.instantiate {instances}: every instance in one undo step. Those that give only a Transform (or nothing) are made
		// together per parent (EntityTemplate::InstantiateMany, templates with one top-level entity); the others one by one,
		// their components applied after. Everything is checked before anything is made.
		EditorCommandResult InstantiateMany(EditorContext& context, const EntityTemplate& asset, AssetHandle handle, const nlohmann::json& list,
			const std::string& prefabName)
		{
			Scene& scene = *context.GetActiveScene();
			if (!list.is_array() || list.empty() || list.size() > c_MaxInstances)
				return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'instances': give 1 to {} instances [{{parent?, components?}}]", c_MaxInstances));

			// The template's root transform: what an instance's root has where it gives no Transform values of its own.
			const nlohmann::json snapshot = asset.GetSnapshot();
			const nlohmann::json* entities = JsonUtils::Find(snapshot, "Entities");
			size_t topLevel = 0;
			const nlohmann::json* rootTransform = nullptr;
			// A reference into the snapshot, never a copy: rootTransform points into it after the loop.
			static const nlohmann::json s_NoEntities = nlohmann::json::array();
			const nlohmann::json& entityList = entities && entities->is_array() ? *entities : s_NoEntities;
			for (const nlohmann::json& entity : entityList)
			{
				if (entity.contains("Parent"))
					continue;
				if (topLevel++ == 0)
				{
					const nlohmann::json* entityComponents = JsonUtils::Find(entity, "Components");
					rootTransform = entityComponents ? JsonUtils::Find(*entityComponents, "Transform") : nullptr;
				}
			}
			const ComponentInfo* transformInfo = ComponentRegistry::Find<TransformComponent>();
			TransformComponent base;
			std::string error;
			if (rootTransform && transformInfo)
				ComponentAccess::Deserialize(*transformInfo, &base, *rootTransform, false, &error);

			std::vector<InstanceRequest> requests(list.size());
			for (size_t index = 0; index < list.size(); index++)
			{
				const nlohmann::json& item = list[index];
				if (!item.is_object())
					return EditorCommandResult::InvalidParameters(fmt::format("Instance {}: give an object {{parent?, components?}}", index));
				for (const auto& [key, value] : item.items())
				{
					if (key != "parent" && key != "components")
						return EditorCommandResult::InvalidParameters(fmt::format("Instance {}: unknown key '{}' (parent, components)", index, key));
				}
				CommandArguments itemArguments(item);
				InstanceRequest& request = requests[index];
				request.Parent = itemArguments.FindEntity(scene, "parent");
				request.Components = itemArguments.FindObject("components");
				if (!itemArguments.IsValid())
					return EditorCommandResult::InvalidParameters(fmt::format("Instance {}: {}", index, itemArguments.Fail().Error));
				// Several top-level entities: InstantiateMany returns the first of each instance only, so they are made one by one.
				request.TransformOnly = topLevel == 1 && transformInfo
					&& (!request.Components || (request.Components->size() == 1 && request.Components->contains("Transform")) || request.Components->empty());
				if (!request.TransformOnly)
					continue;
				TransformComponent transform = base;
				if (request.Components && request.Components->contains("Transform")
					&& !ComponentAccess::Deserialize(*transformInfo, &transform, (*request.Components)["Transform"], true, &error))
					return EditorCommandResult::InvalidParameters(fmt::format("Instance {}: Transform: {}", index, error));
				request.Transform = transform.GetTransform();
			}

			SceneEditTransaction transaction(scene, "Instantiate Prefab", {});
			std::vector<std::vector<Entity>> roots(requests.size());
			// Together, per parent, in the order given.
			std::vector<UUID> parents;
			for (const InstanceRequest& request : requests)
			{
				const UUID id = request.Parent ? request.Parent.GetUUID() : UUID::Null();
				if (request.TransformOnly && std::find(parents.begin(), parents.end(), id) == parents.end())
					parents.push_back(id);
			}
			for (const UUID parentId : parents)
			{
				std::vector<size_t> indices;
				std::vector<glm::mat4> transforms;
				for (size_t index = 0; index < requests.size(); index++)
				{
					const UUID id = requests[index].Parent ? requests[index].Parent.GetUUID() : UUID::Null();
					if (requests[index].TransformOnly && id == parentId)
					{
						indices.push_back(index);
						transforms.push_back(requests[index].Transform);
					}
				}
				const std::vector<Entity> made = asset.InstantiateMany(scene, transforms, scene.GetEntityByUUID(parentId), &error);
				if (made.size() != indices.size())
					return RollBackEdit(transaction, fmt::format("Instantiating '{}' failed: {}", prefabName, error), EditorCommandError::Failed);
				for (size_t madeIndex = 0; madeIndex < made.size(); madeIndex++)
					roots[indices[madeIndex]] = { made[madeIndex] };
			}
			for (size_t index = 0; index < requests.size(); index++)
			{
				if (requests[index].TransformOnly)
					continue;
				std::string instantiateError;
				roots[index] = asset.Instantiate(scene, requests[index].Parent, &instantiateError);
				if (!instantiateError.empty())
					return RollBackEdit(transaction, fmt::format("Instantiating '{}' failed: {}", prefabName, instantiateError), EditorCommandError::Failed);
			}
			for (const std::vector<Entity>& instance : roots)
			{
				for (const Entity root : instance)
					transaction.TrackCreated(root.GetUUID());
			}

			// Every instance has its prefab's values (the components given for a root make it differ after): recorded on its
			// roots. Instances of one template are copies of it, so its version and content hash are worked out once.
			if (context.GetAssetManager())
			{
				if (const std::optional<nlohmann::json> stored = PrefabSyncUtils::ReadTemplate(context, handle))
				{
					PrefabOverrides::PartChangeCache parts(nullptr, *stored);
					std::unordered_map<UUID, uint64_t> hashes;
					for (const std::vector<Entity>& instance : roots)
					{
						for (Entity root : instance)
						{
							const UUID templateRoot = root.GetComponent<PrefabInstanceComponent>().PrefabEntityID;
							const auto [hash, added] = hashes.try_emplace(templateRoot, 0);
							if (added)
								hash->second = PrefabInstances::GetContentHash(scene, root);
							PrefabInstances::MarkSynced(root, parts.Get(templateRoot).NextVersion, hash->second);
						}
					}
				}
			}
			for (size_t index = 0; index < requests.size(); index++)
			{
				if (requests[index].TransformOnly || !requests[index].Components || roots[index].empty())
					continue;
				if (!ApplyComponents(roots[index].front(), *requests[index].Components, &error, &context.GetRotationHints()))
					return RollBackEdit(transaction, fmt::format("Instance {}: {}", index, error), EditorCommandError::InvalidParameters);
			}
			SceneEdit::NameNumbers numbers;
			nlohmann::json instances = nlohmann::json::array();
			std::vector<Entity> allRoots;
			for (const std::vector<Entity>& instance : roots)
			{
				nlohmann::json ids = nlohmann::json::array();
				for (const Entity root : instance)
				{
					SceneEdit::MakeNameUnique(scene, root, &numbers);
					ids.push_back(UUIDToJson(root.GetUUID()));
					allRoots.push_back(root);
				}
				instances.push_back({ { "id", instance.empty() ? nlohmann::json(nullptr) : UUIDToJson(instance.front().GetUUID()) }, { "entities", std::move(ids) } });
			}
			transaction.SetName(fmt::format("Instantiate {}", SceneEdit::DescribeEntities(allRoots)));
			return FinishEdit(context, transaction, { { "instances", std::move(instances) } });
		}

	}

	std::vector<Entity> CommandUtils::InstantiateTemplate(EditorContext& context, Scene& scene, SceneEditTransaction& transaction,
		const EntityTemplate& entityTemplate, AssetHandle asset, Entity parent, std::string* outError)
	{
		// Instantiation fails as a whole, e.g. when the scene cannot hold the entities.
		std::string error;
		std::vector<Entity> roots = entityTemplate.Instantiate(scene, parent, &error);
		if (!error.empty())
		{
			if (outError)
				*outError = std::move(error);
			return {};
		}
		for (const Entity root : roots)
			transaction.TrackCreated(root.GetUUID());
		// The new instance has its prefab's values: recorded on its roots (before any values given for the root, which make it
		// differ), so that later changes of the prefab reach it also while its scene is closed.
		if (context.GetAssetManager())
		{
			if (const std::optional<nlohmann::json> snapshot = PrefabSyncUtils::ReadTemplate(context, asset))
			{
				for (const Entity root : roots)
					PrefabInstances::MarkSynced(scene, root, *snapshot);
			}
		}
		return roots;
	}

	void RegisterPrefabCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "prefab.instantiate", "Instantiates a prefab or imported model, optionally under a parent and with component values on its root (undoable; "
			"while playing it changes the running copy only). An instance whose name a sibling has gets a number ('Crate' -> 'Crate (1)'). Returns "
			"{id (the first root), entities (every root)}; the instance stays linked to the prefab (prefab.status, prefab.apply, prefab.revert). "
			"With instances: [{parent?, components?}] (instead of parent and components) it makes many in one undo step, at most 100,000, and "
			"returns {instances: [{id, entities}]} in their order; instances that give only a Transform are made together, the fastest way. A model "
			"file that holds only animations (asset.info: animationsOnly) has nothing to instantiate: it fails.",
			ObjectSchema({
				{ "prefab", AssetSchema("Prefab or model") },
				{ "parent", OptionalEntitySchema("Parent; null or omitted for the top level") },
				{ "components", AnyObjectSchema("Component values applied to the instance's root, e.g. {\"Transform\": {\"Translation\": [2, 0, 0]}}") },
				{ "instances", { { "type", "array" }, { "items", { { "type", "object" } } }, { "minItems", 1 }, { "maxItems", c_MaxInstances },
					{ "description", "Many instances in one step: [{parent?, components?}], each like the parameters of one" } } } }, { "prefab" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const AssetHandle handle = ResolveAsset(context, arguments, "prefab", AssetType::None);
				Entity parent = arguments.FindEntity(scene, "parent");
				const nlohmann::json* components = arguments.FindObject("components");
				if (!arguments.IsValid())
					return arguments.Fail();
				const AssetType type = AssetManager::GetAssetType(handle);
				if (type != AssetType::Prefab && type != AssetType::Model)
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' is a {}, not a prefab or model", parameters["prefab"].get<std::string>(), AssetTypeToString(type)));
				if (handle == context.GetEditedPrefab())
				{
					return EditorCommandResult::Fail(fmt::format("'{}' is the prefab open in prefab edit mode: it cannot hold an instance of itself",
						parameters["prefab"].get<std::string>()));
				}
				if (std::optional<EditorCommandResult> refused = RefuseNestedInstance(context, fmt::format("an instance of '{}'", DescribeAssetName(context, handle))))
					return std::move(*refused);
				if (arguments.Has("instances") && (arguments.Has("parent") || components))
					return EditorCommandResult::InvalidParameters("Pass either 'instances' or 'parent' and 'components', not both");

				Ref<EntityTemplate> asset = std::static_pointer_cast<EntityTemplate>(AssetManager::GetActive()->LoadAssetSync(handle));
				if (!asset)
					return EditorCommandResult::Fail("Loading the prefab failed");
				if (const EditorAssetManager* assets = context.GetAssetManager())
				{
					if (const std::optional<std::string> unplaceable = ModelClipEdit::DescribeUnplaceable(*assets, handle))
						return EditorCommandResult::Fail(*unplaceable);
				}
				if (arguments.Has("instances"))
					return InstantiateMany(context, *asset, handle, parameters["instances"], parameters["prefab"].get<std::string>());

				SceneEditTransaction transaction(scene, "Instantiate Prefab", {});
				std::string instantiateError;
				const std::vector<Entity> roots = InstantiateTemplate(context, scene, transaction, *asset, handle, parent, &instantiateError);
				if (!instantiateError.empty())
					return RollBackEdit(transaction, fmt::format("Instantiating '{}' failed: {}", parameters["prefab"].get<std::string>(), instantiateError), EditorCommandError::Failed);
				nlohmann::json ids = nlohmann::json::array();
				for (Entity root : roots)
					ids.push_back(UUIDToJson(root.GetUUID()));
				std::string error;
				if (components && !roots.empty() && !ApplyComponents(roots.front(), *components, &error, &context.GetRotationHints()))
					return RollBackEdit(transaction, error, EditorCommandError::InvalidParameters);
				// A second instance among the same siblings: "Crate (1)". The root's name is the instance's own, so the number does not
				// make it differ from its prefab.
				SceneEdit::NameNumbers numbers;
				for (const Entity root : roots)
					SceneEdit::MakeNameUnique(scene, root, &numbers);
				transaction.SetName(fmt::format("Instantiate {}", SceneEdit::DescribeEntities(roots)));
				nlohmann::json result = { { "entities", std::move(ids) } };
				result["id"] = roots.empty() ? nlohmann::json(nullptr) : UUIDToJson(roots.front().GetUUID());
				return FinishEdit(context, transaction, std::move(result));
			} });

		registry.Register({ "prefab.status",
			"Whether an entity belongs to a prefab instance and how the instance differs from its prefab as stored now (the root's transform and name "
			"are the instance's own and never count): {linked, root, prefab, path, modified, outdated, changed: [entity ids whose values differ], added: "
			"[entities the prefab lacks], removed: [ids of prefab entities the instance lacks], overrides: [{entity (the scene's; null for an entity the "
			"instance removed), prefabEntity, component, property (script fields: <Class>.<Field>), kind: Property | AddedComponent | RemovedComponent | "
			"RemovedEntity}]}; {linked: false} for entities of no instance. Prefab changes reach every instance except where it overrides them. outdated: "
			"the instance was made from an older version of the prefab and did not take its later changes (it was modified meanwhile), so prefab.apply "
			"would write its older values back.",
			ObjectSchema({ { "entity", EntitySchema("An entity of the active scene") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const Entity entity = arguments.GetEntity(scene, "entity");
				if (!arguments.IsValid())
					return arguments.Fail();
				const Entity root = PrefabInstances::FindInstanceRoot(entity);
				if (!root)
					return EditorCommandResult::Ok({ { "linked", false } });
				const AssetHandle prefab = PrefabInstances::GetPrefab(root);
				EditorAssetManager* assets = context.GetAssetManager();
				std::string error;
				const std::optional<nlohmann::json> snapshot = assets ? PrefabSyncUtils::ReadTemplate(context, prefab, &error) : std::nullopt;
				if (!snapshot)
					return EditorCommandResult::Fail(fmt::format("The prefab {} cannot be read: {}", prefab.ToString(), assets ? error : std::string("no project is open")));
				const PrefabInstanceDifference difference = PrefabInstances::Compare(scene, root, *snapshot);
				const std::vector<PrefabOverride> overrides = PrefabOverrides::ComputeOverrides(scene, root,
					PrefabInstances::ExtractTemplate(*snapshot, root.GetComponent<PrefabInstanceComponent>().PrefabEntityID));
				return EditorCommandResult::Ok({
					{ "linked", true },
					{ "root", UUIDToJson(root.GetUUID()) },
					{ "prefab", UUIDToJson(prefab) },
					{ "path", DescribeAssetName(context, prefab) },
					{ "modified", !difference.IsEmpty() },
					{ "outdated", PrefabInstances::IsOutdated(root, *snapshot) },
					{ "changed", ToJson(difference.Changed) },
					{ "added", ToJson(difference.Added) },
					{ "removed", ToJson(difference.Removed) },
					{ "overrides", DescribeOverrides(scene, root, overrides) } });
			}, EditorCommandKind::Query, EditorCommandResults::Content, true });

		registry.Register({ "prefab.apply",
			"Writes a prefab instance (the instance the entity belongs to: its root's subtree, also entities added to it) back into its prefab, keeping "
			"the prefab's own root transform and name; with component (and property), only that override of the entity (prefab.status lists them). "
			"Every other instance takes the new values except where it overrides them; entities added to the instance are linked. One undo step for "
			"the file and the scene (edit.undo restores both). The prefab is published at once and its file written in the background (listed in "
			"editor.status's saving); a write that fails puts the prefab back as its file holds it and posts an error (editor.status's "
			"errors.unread). Edit mode only; imported models cannot be changed (prefab.unpack them, or "
			"prefab.create a prefab). An outdated instance (prefab.status: made from an older version, it missed the prefab's later changes) is "
			"refused unless force: true, since it would write its older values over them. Returns {prefab, path, root, updatedInstances, linked}.",
			ObjectSchema({ { "entity", EntitySchema("An entity of the instance (its root or below); with component, the entity whose override is applied") },
				{ "component", StringSchema("Apply only this component of the entity (added, removed or changed)") },
				{ "property", StringSchema("With component: apply only this property (scripts: <Class> or <Class>.<Field>)") },
				{ "force", BoolSchema("Apply an outdated instance anyway, writing its values over the prefab's later changes (default false)") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop playing first: prefab.apply writes the prefab from the edited scene");
				// It changes the scene and records its step outside CommitEdit: refused while a scene is being opened.
				if (std::string error; !context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				Scene& scene = *context.GetEditScene();
				CommandArguments arguments(parameters);
				const Entity root = GetInstanceRoot(arguments, scene);
				const bool force = arguments.GetBool("force", false);
				const std::string component = arguments.GetString("component", "");
				const std::string property = arguments.GetString("property", "");
				if (arguments.IsValid() && !property.empty() && component.empty())
					arguments.SetError("Parameter 'property' needs 'component'");
				if (!arguments.IsValid())
					return arguments.Fail();
				// One override: of the entity given, which must be one of the prefab's.
				const Entity target = scene.GetEntityByUUID(*UUIDFromJson(parameters["entity"]));
				const PrefabInstanceComponent* targetLink = target.TryGetComponent<PrefabInstanceComponent>();
				if (!component.empty() && (!targetLink || targetLink->Prefab != PrefabInstances::GetPrefab(root)))
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' was added to the instance: apply the whole instance to put it into the prefab",
						target.GetName()));
				if (!component.empty() && !ComponentRegistry::Find(component))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'component': unknown component '{}'", component));
				const AssetHandle prefab = PrefabInstances::GetPrefab(root);
				const std::optional<AssetMetadata> metadata = assets->GetMetadata(prefab);
				if (!metadata || metadata->Type != AssetType::Prefab)
				{
					return EditorCommandResult::Fail(fmt::format("'{}' comes from {}, which is {}: unpack it (prefab.unpack) or save it as a prefab (prefab.create)",
						root.GetName(), DescribeAssetName(context, prefab), metadata ? "an imported model and cannot be changed" : "no asset of the project"));
				}

				std::string error;
				std::vector<uint8_t> before;
				if (!AssetEdit::ReadDocument(context, prefab, before, &error))
					return EditorCommandResult::Fail(error);
				std::optional<nlohmann::json> document = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(before.data()), before.size()), &error);
				if (!document || !document->contains("Prefab"))
					return EditorCommandResult::Fail(fmt::format("'{}' cannot be read: {}", metadata->Path, error.empty() ? std::string("no prefab document") : error));
				const nlohmann::json snapshot = (*document)["Prefab"];
				if (PrefabInstances::IsOutdated(root, snapshot) && !force)
				{
					return EditorCommandResult::Fail(fmt::format("'{}' was made from an older version of {} and did not take its later changes: applying it would "
						"write its older values over them. Revert it (prefab.revert) and make its changes again, or apply it with force: true", root.GetName(),
						metadata->Path));
				}

				// The instance as the prefab's part, with the prefab's own root transform and name.
				const UUID templateRoot = root.GetComponent<PrefabInstanceComponent>().PrefabEntityID;
				const nlohmann::json part = PrefabInstances::ExtractTemplate(snapshot, templateRoot);
				const nlohmann::json* rootComponents = part["Entities"].empty() ? nullptr : JsonUtils::Find(part["Entities"][0], "Components");
				const nlohmann::json* rootTransform = rootComponents ? JsonUtils::Find(*rootComponents, "Transform") : nullptr;
				const nlohmann::json* rootName = rootComponents ? JsonUtils::Find(*rootComponents, "Name") : nullptr;
				std::unordered_map<UUID, UUID> ids;
				const nlohmann::json instancePart = PrefabInstances::MakeTemplate(scene, root, rootTransform, rootName, ids);
				const nlohmann::json newPart = component.empty() ? instancePart
					: PrefabOverrides::ApplyToPart(part, instancePart, targetLink->PrefabEntityID, component, property);
				if (!component.empty())
					ids.clear(); // Applying one override links nothing
				const nlohmann::json newSnapshot = PrefabInstances::ReplaceTemplate(snapshot, templateRoot, newPart);
				(*document)["Prefab"] = newSnapshot;
				if (!Prefab::FromJson(*document, &error))
					return EditorCommandResult::Fail(fmt::format("The instance cannot be stored as '{}': {}", metadata->Path, error));
				// Laid out as prefab.create writes prefabs: an entity per line.
				StringDocumentOutput output;
				if (!SceneDocumentWriter::WriteJson(*document, SceneDocumentKind::Prefab, output, &error))
					return EditorCommandResult::Fail(fmt::format("The instance cannot be stored as '{}': {}", metadata->Path, error));
				const std::string text = output.TakeText();
				std::vector<uint8_t> after(text.begin(), text.end());

				// The scene: what was added to the instance is linked, and every other instance takes the new values except where it
				// overrides them.
				SceneEditTransaction transaction(scene, fmt::format("Apply Prefab {}", metadata->Name), {});
				transaction.TrackSubtree(root.GetUUID());
				std::vector<UUID> others;
				for (const Entity instance : PrefabInstances::FindInstanceRoots(scene, prefab))
				{
					if (instance != root)
						others.push_back(instance.GetUUID());
				}
				uint32_t linked = 0;
				for (const auto& [id, templateId] : ids)
				{
					Entity entity = scene.GetEntityByUUID(id);
					const PrefabInstanceComponent* link = entity.TryGetComponent<PrefabInstanceComponent>();
					if (!link || link->Prefab != prefab || link->PrefabEntityID != templateId)
					{
						entity.AddOrReplaceComponent<PrefabInstanceComponent>(PrefabInstanceComponent { prefab, templateId });
						linked++;
					}
				}
				// The instance is the prefab's new version now: synced, and without overrides.
				PrefabInstances::MarkSynced(scene, root, newSnapshot);
				Entity applied = root;
				applied.GetComponent<PrefabInstanceComponent>().Overrides = PrefabOverrides::ComputeOverrides(scene, root,
					PrefabInstances::ExtractTemplate(newSnapshot, templateRoot));
				size_t updated = 0;
				PrefabOverrides::PartChangeCache parts(&snapshot, newSnapshot);
				for (const UUID other : others)
				{
					Entity instance = scene.GetEntityByUUID(other);
					if (!instance)
						continue; // Inside an instance an update before removed
					const PrefabOverrides::PartChangeCache::Parts& otherPart = parts.Get(instance.GetComponent<PrefabInstanceComponent>().PrefabEntityID);
					PrefabOverrides::PropagateResult result;
					if (!PrefabOverrides::Propagate(scene, instance, otherPart.Previous, otherPart.Next, result, [&transaction](UUID id) { transaction.Track(id); },
						&error))
					{
						transaction.Rollback();
						return EditorCommandResult::Fail(fmt::format("Updating another instance failed: {}", error));
					}
					for (const UUID entity : result.Created)
						transaction.TrackCreated(entity);
					transaction.Track(other);
					PrefabInstances::MarkSynced(instance, otherPart.NextVersion, result.ContentHash);
					updated += !result.Changed.empty() || !result.Created.empty() ? 1 : 0;
				}

				// The file, then one undo step for both.
				if (!AssetEdit::SaveDocument(context, prefab, after, &error))
				{
					transaction.Rollback();
					return EditorCommandResult::Fail(error);
				}
				Scope<EditorActionGroup> group = CreateScope<EditorActionGroup>(fmt::format("Apply Prefab {}", metadata->Name));
				group->Add(CreateScope<AssetDocumentAction>(context, prefab, fmt::format("Apply Prefab {}", metadata->Name), std::move(before), std::move(after)));
				group->Add(transaction.TakeAction());
				context.GetUndoStack().Record(CreateScope<PrefabApplyAction>(context, std::move(group), prefab, snapshot, newSnapshot));
				context.GetPrefabSync().SetBaseline(context, prefab, newSnapshot);
				context.PruneSelection();
				return EditorCommandResult::Ok({ { "prefab", UUIDToJson(prefab) }, { "path", metadata->Path }, { "root", UUIDToJson(root.GetUUID()) },
					{ "updatedInstances", updated }, { "linked", linked } });
			} });

		registry.Register({ "prefab.revert",
			"Gives a prefab instance (the instance the entity belongs to) its prefab's values again: entities keep their IDs (matched by the prefab's "
			"entity ids), entities the prefab lacks go, entities the instance lacks are made, and the root keeps its parent, place, transform and name. "
			"With component (and property), only that component (or property) of the entity reverts: a component the prefab lacks goes, one the "
			"entity lacks comes back. One undo step (while playing it changes the running copy only). Returns {root, prefab, created}.",
			ObjectSchema({ { "entity", EntitySchema("An entity of the instance (its root or below); with component, the entity whose override is reverted") },
				{ "component", StringSchema("Revert only this component of the entity") },
				{ "property", StringSchema("With component: revert only this property (scripts: <Class> or <Class>.<Field>)") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				EditorAssetManager* assets = context.GetAssetManager();
				if (!assets)
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const Entity root = GetInstanceRoot(arguments, scene);
				const std::string component = arguments.GetString("component", "");
				const std::string property = arguments.GetString("property", "");
				if (arguments.IsValid() && !property.empty() && component.empty())
					arguments.SetError("Parameter 'property' needs 'component'");
				if (!arguments.IsValid())
					return arguments.Fail();
				// CommitEdit would roll the change back while a scene is being opened: refused before anything changes.
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const AssetHandle prefab = PrefabInstances::GetPrefab(root);
				const std::optional<nlohmann::json> snapshot = PrefabSyncUtils::ReadTemplate(context, prefab, &error);
				if (!snapshot)
					return EditorCommandResult::Fail(fmt::format("The prefab {} cannot be read: {}", DescribeAssetName(context, prefab), error));

				if (!component.empty())
				{
					Entity target = scene.GetEntityByUUID(*UUIDFromJson(parameters["entity"]));
					const PrefabInstanceComponent* link = target.TryGetComponent<PrefabInstanceComponent>();
					if (!link || link->Prefab != prefab)
						return EditorCommandResult::InvalidParameters(fmt::format("'{}' was added to the instance: its prefab has no values for it", target.GetName()));
					SceneEditTransaction transaction(scene, fmt::format("Revert {}{}{} of {}", component, property.empty() ? "" : ".", property, target.GetName()), {});
					transaction.Track(target.GetUUID());
					const nlohmann::json part = PrefabInstances::ExtractTemplate(*snapshot, root.GetComponent<PrefabInstanceComponent>().PrefabEntityID);
					if (!PrefabOverrides::Revert(scene, target, part, component, property, &error))
						return RollBackEdit(transaction, error, EditorCommandError::InvalidParameters);
					context.CommitEdit(transaction);
					return FinishSceneChange(context, { { "root", UUIDToJson(root.GetUUID()) }, { "prefab", UUIDToJson(prefab) }, { "created", nlohmann::json::array() } });
				}

				const UUID rootId = root.GetUUID();
				SceneEditTransaction transaction(scene, fmt::format("Revert {}", root.GetName()), {});
				transaction.TrackSubtree(rootId);
				std::vector<UUID> created;
				if (!PrefabInstances::Replace(scene, root, *snapshot, &created, &error))
				{
					transaction.Rollback();
					return EditorCommandResult::Fail(error);
				}
				for (const UUID entity : created)
					transaction.TrackCreated(entity);
				context.CommitEdit(transaction);
				context.PruneSelection();
				return FinishSceneChange(context, { { "root", UUIDToJson(rootId) }, { "prefab", UUIDToJson(prefab) }, { "created", ToJson(created) } });
			} });

		registry.Register({ "prefab.unpack",
			"Ends the link between a prefab instance (the instance the entity belongs to) and its prefab: its entities stay as they are, as plain "
			"entities. One undo step (while playing it changes the running copy only). Returns {root, entities (how many were unlinked)}.",
			ObjectSchema({ { "entity", EntitySchema("An entity of the instance (its root or below)") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const Entity root = GetInstanceRoot(arguments, scene);
				if (!arguments.IsValid())
					return arguments.Fail();
				// CommitEdit would roll the change back while a scene is being opened: refused before anything changes.
				if (std::string error; !context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(std::move(error));
				const AssetHandle prefab = PrefabInstances::GetPrefab(root);
				SceneEditTransaction transaction(scene, fmt::format("Unpack {}", root.GetName()), {});
				transaction.TrackSubtree(root.GetUUID());
				size_t unlinked = 0;
				for (const UUID id : SceneEdit::CollectSubtree(scene, root.GetUUID()))
				{
					const Entity entity = scene.GetEntityByUUID(id);
					const PrefabInstanceComponent* link = entity.TryGetComponent<PrefabInstanceComponent>();
					unlinked += link && link->Prefab == prefab ? 1 : 0;
				}
				PrefabInstances::Unpack(scene, root);
				context.CommitEdit(transaction);
				return FinishSceneChange(context, { { "root", UUIDToJson(root.GetUUID()) }, { "entities", unlinked } });
			} });

		registry.Register({ "prefab.select",
			"Selects the root of the prefab instance the entity belongs to, or with asset: true shows its prefab in the asset inspector (the Content "
			"Browser reveals it). Returns {root, prefab}.",
			ObjectSchema({ { "entity", EntitySchema("An entity of the instance (its root or below)") },
				{ "asset", BoolSchema("Inspect the prefab asset instead of selecting the root (default false)") } }, { "entity" }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				Scene& scene = *context.GetActiveScene();
				CommandArguments arguments(parameters);
				const Entity root = GetInstanceRoot(arguments, scene);
				const bool asset = arguments.GetBool("asset", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				const AssetHandle prefab = PrefabInstances::GetPrefab(root);
				if (asset)
				{
					if (!context.SetInspectedAsset(prefab))
						return EditorCommandResult::Fail(fmt::format("The prefab {} is no asset of the project", prefab.ToString()));
				}
				else
				{
					context.Select(root.GetUUID());
				}
				return EditorCommandResult::Ok({ { "root", UUIDToJson(root.GetUUID()) }, { "prefab", UUIDToJson(prefab) } });
			}, EditorCommandKind::Session });

		// Edit kind, like scene.open: the edits after it apply to the prefab, so replays repeat it.
		registry.Register(MayDefer({ "prefab.edit",
			"Opens a prefab alone in prefab edit mode (as Blender's Tab enters editing): the prefab's entities, with the IDs its instances name, "
			"become the edited scene, shown in the Scene view under the preview sun and sky (its own lights add to them), and the edited scene is "
			"parked as it is, with its undo history, selection, views and unsaved changes, until prefab.endEdit returns to it. Every edit command, "
			"edit.undo and scene.save (which writes the prefab) work on the prefab meanwhile; play.start, scene.saveAs, scene.setSettings and "
			"placing instances of prefabs or models into it (prefabs do not nest yet) are refused, and so is saving it empty or holding an "
			"instance. The root's transform and name are each instance's own: changing them reaches no instance. Name the prefab (prefab) or an entity of one of its instances (entity). Models are refused (their content is their "
			"import's). While another prefab is edited, it gives way (refused while it has unsaved changes, unless force is true: they are kept as "
			"recovery data); the parked scene stays parked. Waits for saves in flight, then answers once the prefab is open: {prefab, path, name, "
			"entities, outerScene {scene, name, modified}, discardedChanges, seconds, frames}. editor.status's prefabEdit and scene.loadStatus "
			"report the mode and the opening.",
			ObjectSchema({
				{ "prefab", AssetSchema("The prefab to edit") },
				{ "entity", EntitySchema("Or an entity of an instance of the prefab to edit (the active scene's)") },
				{ "force", ForceSchema() } }),
			AfterSaves([](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool force = arguments.GetBool("force", false);
				AssetHandle prefab = UUID::Null();
				if (parameters.contains("prefab") == parameters.contains("entity"))
					arguments.SetError("Name either 'prefab' or 'entity'");
				else if (parameters.contains("prefab"))
					prefab = ResolveAsset(context, arguments, "prefab", AssetType::None);
				else
				{
					const Entity root = GetInstanceRoot(arguments, *context.GetActiveScene());
					if (arguments.IsValid())
						prefab = PrefabInstances::GetPrefab(root);
				}
				if (arguments.IsValid())
				{
					// A caller's mistake (a material, a scene): not a prefab or model at all. Models are refused below, with what to do.
					const AssetType type = AssetManager::GetAssetType(prefab);
					if (type != AssetType::Prefab && type != AssetType::Model)
					{
						arguments.SetError(fmt::format("'{}' is a {} asset, not a prefab", DescribeAssetName(context, prefab),
							type == AssetType::None ? "missing" : AssetTypeToString(type)));
					}
				}
				if (!arguments.IsValid())
					return arguments.Fail();
				if (context.IsPlaying())
					return EditorCommandResult::Fail("Stop play mode first (play.stop): prefab edit mode replaces the edited scene");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(error);
				if (context.GetEditedPrefab() == prefab)
				{
					nlohmann::json value = DescribePrefabEdit(context);
					value["entities"] = context.GetEditScene()->GetEntityCount();
					value["discardedChanges"] = false;
					return EditorCommandResult::Ok(std::move(value));
				}
				// Only a prefab edited already would be replaced: the scene parked behind it (or the edited scene) is parked, never
				// discarded.
				const bool discards = context.IsEditingPrefab() && context.IsSceneModified();
				if (discards && !force)
				{
					return EditorCommandResult::Fail(fmt::format("The prefab '{}' has unsaved changes, which editing {} would discard: save them first "
						"(scene.save) or pass force: true to discard them (they are kept as recovery data, scene.recoveryStatus)",
						context.GetEditScene()->GetName(), DescribeAssetName(context, prefab)));
				}
				if (!context.BeginEditPrefab(prefab, &error))
					return EditorCommandResult::Fail(error);
				const uint64_t id = context.GetSceneLoadStatus().ID;
				return EditorCommandResult::Defer([id, discards, frames = uint64_t(0)](EditorContext& context) mutable -> std::optional<EditorCommandResult>
				{
					frames++;
					const EditorSceneLoadStatus& status = context.GetSceneLoadStatus();
					if (status.ID != id)
						return EditorCommandResult::Fail("Opening the prefab was cancelled: another scene or prefab is being opened", EditorCommandError::Cancelled);
					if (!status.IsFinished())
						return std::nullopt;
					if (status.State == SceneLoadState::Cancelled)
						return EditorCommandResult::Fail(status.Error, EditorCommandError::Cancelled);
					if (status.State == SceneLoadState::Failed)
						return EditorCommandResult::Fail(status.Error);
					nlohmann::json value = DescribePrefabEdit(context);
					value["entities"] = context.GetEditScene()->GetEntityCount();
					value["discardedChanges"] = discards;
					value["seconds"] = status.Seconds;
					value["frames"] = frames;
					return EditorCommandResult::Ok(std::move(value));
				});
			}) }));

		registry.Register(MayDefer({ "prefab.endEdit",
			"Leaves prefab edit mode (prefab.edit) and returns to the parked scene as it was left: its history, selection and views. With save, "
			"the prefab is written first (as scene.save writes it; a failed write fails the command and the mode stays). Unsaved changes of the "
			"prefab are refused unless save or force is true (forced, they are kept as recovery data). Back in the scene, its instances of the prefab "
			"take what changed except what each overrides, as one undo step on top of the scene's history (edit.undo takes it back). Waits for "
			"saves in flight. Returns {prefab, scene (null for a scene never saved), name, saved, discardedChanges, updatedInstances}.",
			ObjectSchema({
				{ "save", BoolSchema("Write the prefab before leaving (default false)") },
				{ "force", ForceSchema() } }),
			AfterSaves([](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool save = arguments.GetBool("save", false);
				const bool force = arguments.GetBool("force", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				if (!context.IsEditingPrefab())
					return EditorCommandResult::Fail("No prefab is open in prefab edit mode (prefab.edit opens one)");
				std::string error;
				if (!context.CheckSceneEditable(&error))
					return EditorCommandResult::Fail(error);
				const AssetHandle prefab = context.GetEditedPrefab();
				auto end = [prefab](EditorContext& context, bool saved) -> EditorCommandResult
				{
					// The mode may have ended or moved to another prefab while the save wrote.
					if (context.GetEditedPrefab() != prefab)
						return EditorCommandResult::Fail("The prefab is no longer open in prefab edit mode", EditorCommandError::Cancelled);
					const uint64_t propagated = context.GetPrefabSync().GetPropagationCount();
					bool discarded = false;
					std::string error;
					if (!context.EndEditPrefab(&discarded, &error))
						return EditorCommandResult::Fail(error);
					const AssetHandle scene = context.GetSceneHandle();
					return EditorCommandResult::Ok({
						{ "prefab", UUIDToJson(prefab) },
						{ "scene", scene.IsValid() ? UUIDToJson(scene) : nlohmann::json(nullptr) },
						{ "name", context.GetEditScene()->GetName() },
						{ "saved", saved },
						{ "discardedChanges", discarded },
						{ "updatedInstances", context.GetPrefabSync().GetPropagationCount() - propagated } });
				};
				if (!save || !context.IsSceneModified())
				{
					if (context.IsSceneModified() && !force)
					{
						return EditorCommandResult::Fail(fmt::format("The prefab '{}' has unsaved changes: pass save: true to write them first, or force: true "
							"to discard them (they are kept as recovery data, scene.recoveryStatus)", context.GetEditScene()->GetName()));
					}
					return end(context, false);
				}
				const uint64_t id = context.BeginSaveScene(&error);
				if (id == 0)
					return EditorCommandResult::Fail(error);
				return EditorCommandResult::Defer([id, end](EditorContext& context) -> std::optional<EditorCommandResult>
				{
					const std::optional<DocumentSaveStatus> status = context.GetDocumentSaver().GetStatus(id);
					if (!status)
						return EditorCommandResult::Fail("The prefab's save is no longer known");
					if (!status->IsFinished())
						return std::nullopt;
					if (status->State != DocumentSaveState::Done)
						return EditorCommandResult::Fail(fmt::format("The prefab could not be saved, so prefab edit mode stays: {}", status->Error));
					// Published: the scene's history marked it saved. Edits made while it wrote keep it modified.
					if (context.IsSceneModified())
						return EditorCommandResult::Fail("The prefab changed while it was saved: save it again (scene.save) or pass force: true");
					return end(context, true);
				});
			}) }));
	}

}
