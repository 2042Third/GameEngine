#include <doctest/doctest.h>

#include "Scene/SceneTestUtils.h"

#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/ComponentAccess.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/PrefabInstances.h>
#include <Strata/Scene/PrefabOverrides.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>
#include <Strata/Scripting/ScriptingComponents.h>

#include <glm/gtc/epsilon.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	const AssetHandle c_Prefab = AssetHandle(0x4321);

	// A crate with a lid (a point light) and a handle on the lid, linked to c_Prefab as its own template (ids = UUIDs), and
	// the crate's part of the prefab.
	struct Crate
	{
		Ref<Scene> World = CreateRef<Scene>();
		Entity Root, Lid, Handle;
		nlohmann::json Part;

		Crate()
		{
			Root = World->CreateEntity("Crate");
			Lid = World->CreateChildEntity(Root, "Lid");
			Handle = World->CreateChildEntity(Lid, "Handle");
			Lid.AddComponent<PointLightComponent>().Intensity = 2.0f;
			const nlohmann::json snapshot = SceneSerializer::SerializeEntities(*World, { Root });
			PrefabInstances::Link(*World, { Root }, c_Prefab);
			Part = PrefabInstances::ExtractTemplate(snapshot, Root.GetUUID());
			World->UpdateWorldTransforms();
		}

		std::vector<PrefabOverride> Compute() const { return PrefabOverrides::ComputeOverrides(*World, Root, Part); }

		// The part with one value of an entity changed (what the prefab's file would hold after an edit).
		nlohmann::json PartWith(Entity entity, const std::string& component, const std::string& property, const nlohmann::json& value) const
		{
			nlohmann::json part = Part;
			for (nlohmann::json& candidate : part["Entities"])
			{
				if (candidate["ID"] == UUIDToJson(entity.GetUUID()))
					candidate["Components"][component][property] = value;
			}
			return part;
		}
	};

	// The instance as the prefab's part now (MakeTemplate), without what it added itself.
	nlohmann::json PartOf(const Crate& crate)
	{
		std::unordered_map<UUID, UUID> ids;
		nlohmann::json part = PrefabInstances::MakeTemplate(*crate.World, crate.Root, nullptr, nullptr, ids);
		nlohmann::json entities = nlohmann::json::array();
		for (const nlohmann::json& entity : part["Entities"])
		{
			const std::optional<UUID> id = UUIDFromJson(entity["ID"]);
			if (id && crate.World->GetEntityByUUID(*id)) // Linked entities keep their ids, others get new ones
				entities.push_back(entity);
		}
		part["Entities"] = std::move(entities);
		return part;
	}

	nlohmann::json Find(const nlohmann::json& part, Entity entity)
	{
		for (const nlohmann::json& candidate : part["Entities"])
		{
			if (candidate["ID"] == UUIDToJson(entity.GetUUID()))
				return candidate;
		}
		FAIL("The part has no '", entity.GetName(), "'");
		return nullptr;
	}

	// The names below an entity, depth first, indented by depth.
	std::vector<std::string> Describe(Entity root)
	{
		std::vector<std::string> names;
		std::vector<std::pair<Entity, size_t>> stack = { { root, 0 } };
		while (!stack.empty())
		{
			const auto [entity, depth] = stack.back();
			stack.pop_back();
			names.push_back(std::string(depth, ' ') + entity.GetName());
			const std::vector<Entity> children = entity.GetChildren();
			for (auto child = children.rbegin(); child != children.rend(); ++child)
				stack.emplace_back(*child, depth + 1);
		}
		return names;
	}

	void SetIntensity(Entity entity, float value)
	{
		const ComponentInfo* info = ComponentRegistry::Find("PointLight");
		REQUIRE(info);
		REQUIRE(ComponentAccess::SetProperty(entity, *info, *info->FindProperty("Intensity"), PropertyValue(value)));
	}

}

TEST_SUITE("Scene.PrefabOverrides")
{
	TEST_CASE("An unchanged instance has no overrides; the root's transform and name never count")
	{
		Crate crate;
		CHECK(crate.Compute().empty());
		crate.Root.GetTransform().Translation = glm::vec3(5.0f, 0.0f, 0.0f);
		crate.Root.MarkModified<TransformComponent>();
		crate.Root.GetComponent<NameComponent>().Name = "Crate (1)";
		crate.Root.MarkModified<NameComponent>();
		CHECK(crate.Compute().empty());
		// Below the root they do.
		crate.Lid.GetTransform().Translation = glm::vec3(0.0f, 1.0f, 0.0f);
		crate.Lid.MarkModified<TransformComponent>();
		const std::vector<PrefabOverride> overrides = crate.Compute();
		REQUIRE(overrides.size() == 1);
		CHECK(overrides[0] == PrefabOverride { crate.Lid.GetUUID(), "Transform", "Translation", PrefabOverrideKind::Property });
	}

	TEST_CASE("A property the prefab's document predates is an override only when the instance changed it")
	{
		// A prefab written before PointLight had SourceRadius stores no value for it: it loads as the default, which an
		// instance holding the default does not override.
		Crate crate;
		for (nlohmann::json& candidate : crate.Part["Entities"])
		{
			if (candidate["ID"] == UUIDToJson(crate.Lid.GetUUID()))
				candidate["Components"]["PointLight"].erase("SourceRadius");
		}
		CHECK(crate.Compute().empty());
		crate.Lid.GetComponent<PointLightComponent>().SourceRadius = 0.5f;
		crate.Lid.MarkModified<PointLightComponent>();
		const std::vector<PrefabOverride> overrides = crate.Compute();
		REQUIRE(overrides.size() == 1);
		CHECK(overrides[0] == PrefabOverride { crate.Lid.GetUUID(), "PointLight", "SourceRadius", PrefabOverrideKind::Property });
	}

	TEST_CASE("Overrides name changed properties, added and removed components and removed entities")
	{
		Crate crate;
		SetIntensity(crate.Lid, 4.0f);
		crate.Handle.AddComponent<SpotLightComponent>();
		crate.Lid.RemoveComponent<PointLightComponent>();
		std::vector<PrefabOverride> overrides = crate.Compute();
		CHECK(std::find(overrides.begin(), overrides.end(), PrefabOverride { crate.Lid.GetUUID(), "PointLight", "", PrefabOverrideKind::RemovedComponent }) != overrides.end());
		CHECK(std::find(overrides.begin(), overrides.end(), PrefabOverride { crate.Handle.GetUUID(), "SpotLight", "", PrefabOverrideKind::AddedComponent }) != overrides.end());
		CHECK(overrides.size() == 2);

		// An entity the instance added is its own: no override. One it removed is.
		crate.World->CreateChildEntity(crate.Root, "Sticker");
		const UUID handle = crate.Handle.GetUUID();
		crate.World->DestroyEntities(std::vector<Entity> { crate.Handle });
		overrides = crate.Compute();
		CHECK(std::find(overrides.begin(), overrides.end(), PrefabOverride { handle, "", "", PrefabOverrideKind::RemovedEntity }) != overrides.end());
		CHECK(overrides.size() == 2);
		CHECK(PrefabOverrides::IsOverridden(overrides, handle, "Transform", "Translation"));
		CHECK(PrefabOverrides::IsOverridden(overrides, crate.Lid.GetUUID(), "PointLight", "Intensity"));
		CHECK_FALSE(PrefabOverrides::IsOverridden(overrides, crate.Lid.GetUUID(), "Transform", "Translation"));
	}

	TEST_CASE("Scripts are overridden field by field, and added or removed as classes")
	{
		Crate crate;
		ScriptComponent& scripts = crate.Lid.AddComponent<ScriptComponent>();
		scripts.Scripts.push_back(ScriptEntry { "Spinner", { ScriptFieldValue { "Speed", PropertyType::Float, PropertyValue(1.0f) } } });
		scripts.Scripts.push_back(ScriptEntry { "Blinker", {} });
		nlohmann::json snapshot = SceneSerializer::SerializeEntities(*crate.World, { crate.Root });
		PrefabInstances::StripLinks(snapshot);
		crate.Part = PrefabInstances::ExtractTemplate(snapshot, crate.Root.GetUUID());
		CHECK(crate.Compute().empty());

		ScriptComponent& changed = crate.Lid.GetComponent<ScriptComponent>();
		std::get<float>(changed.Scripts[0].Fields[0].Value) = 3.0f;
		changed.Scripts.erase(changed.Scripts.begin() + 1);
		changed.Scripts.push_back(ScriptEntry { "Wobbler", {} });
		std::vector<PrefabOverride> overrides = crate.Compute();
		const UUID lid = crate.Lid.GetUUID();
		CHECK(std::find(overrides.begin(), overrides.end(), PrefabOverride { lid, "Script", "Spinner.Speed", PrefabOverrideKind::Property }) != overrides.end());
		CHECK(std::find(overrides.begin(), overrides.end(), PrefabOverride { lid, "Script", "Blinker", PrefabOverrideKind::RemovedComponent }) != overrides.end());
		CHECK(std::find(overrides.begin(), overrides.end(), PrefabOverride { lid, "Script", "Wobbler", PrefabOverrideKind::AddedComponent }) != overrides.end());
		CHECK(overrides.size() == 3);
		CHECK(PrefabOverrides::IsOverridden(overrides, lid, "Script", "Blinker.Rate"));
		CHECK_FALSE(PrefabOverrides::IsOverridden(overrides, lid, "Script", "Spinner.Range"));

		// A field the prefab stores no value for (the class default) reverts by dropping the instance's value.
		crate.Lid.GetComponent<ScriptComponent>().Scripts[0].Fields.push_back(ScriptFieldValue { "Range", PropertyType::Float, PropertyValue(5.0f) });
		crate.Lid.MarkModified<ScriptComponent>();
		REQUIRE(PrefabOverrides::IsOverridden(crate.Compute(), lid, "Script", "Spinner.Range"));
		std::string error;
		REQUIRE_MESSAGE(PrefabOverrides::Revert(*crate.World, crate.Lid, crate.Part, "Script", "Spinner.Range", &error), error);
		CHECK(crate.Lid.GetComponent<ScriptComponent>().Scripts[0].FindField("Range") == nullptr);
		CHECK_FALSE(PrefabOverrides::IsOverridden(crate.Compute(), lid, "Script", "Spinner.Range"));
		REQUIRE_MESSAGE(PrefabOverrides::Revert(*crate.World, crate.Lid, crate.Part, "Script", "Spinner.Speed", &error), error);
		CHECK(std::get<float>(crate.Lid.GetComponent<ScriptComponent>().Scripts[0].FindField("Speed")->Value) == 1.0f);
		// A field of a script the instance added has nothing to revert to.
		CHECK_FALSE(PrefabOverrides::Revert(*crate.World, crate.Lid, crate.Part, "Script", "Wobbler.Speed", &error));
	}

	TEST_CASE("UpdateOverrides works out the entries of the entities it is given as ComputeOverrides does, and keeps the others")
	{
		Crate crate;
		// The lid's script aims at the handle, the root's at the lid: references between the instance's entities.
		crate.Lid.AddComponent<ScriptComponent>().Scripts.push_back(
			ScriptEntry { "Aim", { ScriptFieldValue { "Target", PropertyType::Entity, PropertyValue(crate.Handle.GetUUID()) } } });
		crate.Root.AddComponent<ScriptComponent>().Scripts.push_back(
			ScriptEntry { "Aim", { ScriptFieldValue { "Target", PropertyType::Entity, PropertyValue(crate.Lid.GetUUID()) } } });
		const nlohmann::json linked = SceneSerializer::SerializeEntities(*crate.World, { crate.Root });
		nlohmann::json snapshot = linked;
		PrefabInstances::StripLinks(snapshot);
		// An instance with UUIDs of its own, its references remapped to its entities.
		EntityInstantiationOptions options;
		options.GenerateNewUUIDs = true;
		const std::vector<Entity> made = SceneSerializer::DeserializeEntities(*crate.World, linked, options);
		REQUIRE(made.size() == 1);
		Entity root = made[0];
		REQUIRE(root.GetChildren().size() == 1);
		Entity lid = root.GetChildren()[0];
		REQUIRE(lid.GetChildren().size() == 1);
		Entity handle = lid.GetChildren()[0];
		REQUIRE(root.GetUUID() != crate.Root.GetUUID());

		PrefabOverrides::IndexedPartCache parts;
		const PrefabOverrides::IndexedPart& part = parts.Get(snapshot, crate.Root.GetUUID());
		CHECK(part.Positions.size() == 3);
		CHECK(&parts.Get(snapshot, crate.Root.GetUUID()) == &part);
		std::vector<PrefabOverride> list;
		const auto update = [&](std::vector<Entity> entities)
		{
			REQUIRE(PrefabOverrides::UpdateOverrides(root, part, entities, list));
			CHECK(list == PrefabOverrides::ComputeOverrides(*crate.World, root, part.Part));
		};
		// The reference compares as the prefab's handle.
		update({ lid });
		CHECK(list.empty());
		// The handle's entry, then the lid's before it (the part's order).
		handle.AddComponent<SpotLightComponent>();
		update({ handle });
		SetIntensity(lid, 5.0f);
		update({ lid });
		REQUIRE(list.size() == 2);
		CHECK(list[0] == PrefabOverride { crate.Lid.GetUUID(), "PointLight", "Intensity", PrefabOverrideKind::Property });
		// The root's transform is its own, and its reference to the lid compares as the prefab's lid.
		root.GetComponent<TransformComponent>().Translation = glm::vec3(3.0f, 0.0f, 0.0f);
		root.MarkModified<TransformComponent>();
		update({ root, root });
		CHECK(list.size() == 2);
		// Aimed at the handle instead, it overrides the field.
		root.GetComponent<ScriptComponent>().Scripts[0].Fields[0].Value = PropertyValue(handle.GetUUID());
		root.MarkModified<ScriptComponent>();
		update({ root });
		CHECK(list.size() == 3);
		CHECK(list[0] == PrefabOverride { crate.Root.GetUUID(), "Script", "Aim.Target", PrefabOverrideKind::Property });
		root.GetComponent<ScriptComponent>().Scripts[0].Fields[0].Value = PropertyValue(lid.GetUUID());
		root.MarkModified<ScriptComponent>();
		update({ root });
		CHECK(list.size() == 2);
		// Back to the prefab's value clears the entry; aiming at the root overrides the field.
		SetIntensity(lid, 2.0f);
		lid.GetComponent<ScriptComponent>().Scripts[0].Fields[0].Value = PropertyValue(root.GetUUID());
		lid.MarkModified<ScriptComponent>();
		update({ lid });
		CHECK(list == std::vector<PrefabOverride> { { crate.Lid.GetUUID(), "Script", "Aim.Target", PrefabOverrideKind::Property },
			{ crate.Handle.GetUUID(), "SpotLight", "", PrefabOverrideKind::AddedComponent } });

		// A copy of the lid made within the instance keeps its link: it counts as added there, as in ComputeOverrides.
		EntityInstantiationOptions copyOptions;
		copyOptions.GenerateNewUUIDs = true;
		copyOptions.Parent = root;
		const std::vector<Entity> copies = SceneSerializer::DeserializeEntities(*crate.World, SceneSerializer::SerializeEntities(*crate.World, { lid }), copyOptions);
		REQUIRE(copies.size() == 1);
		REQUIRE(copies[0].HasComponent<PrefabInstanceComponent>());
		SetIntensity(copies[0], 7.0f);
		const std::vector<PrefabOverride> beforeCopy = list;
		update({ copies[0], crate.Lid });
		CHECK(list == beforeCopy);

		// A list naming an entity the part lacks was worked out against another version: it needs ComputeOverrides.
		std::vector<PrefabOverride> stale = { { UUID(0x99), "PointLight", "Intensity", PrefabOverrideKind::Property } };
		CHECK_FALSE(PrefabOverrides::UpdateOverrides(root, part, std::vector<Entity> { lid }, stale));
		CHECK(stale.size() == 1);
	}

	TEST_CASE("The list is stored on the root only when it has entries, and malformed entries are dropped on load")
	{
		Crate crate;
		const std::string without = SceneSerializer::SerializeEntities(*crate.World, { crate.Root }).dump();
		CHECK(without.find("Overrides") == std::string::npos);

		const std::vector<PrefabOverride> overrides = { { crate.Lid.GetUUID(), "PointLight", "Intensity", PrefabOverrideKind::Property },
			{ crate.Handle.GetUUID(), "", "", PrefabOverrideKind::RemovedEntity } };
		crate.Root.GetComponent<PrefabInstanceComponent>().Overrides = overrides;
		const nlohmann::json written = SceneSerializer::SerializeEntities(*crate.World, { crate.Root });
		const nlohmann::json& stored = written["Entities"][0]["Components"]["PrefabInstance"]["Overrides"];
		REQUIRE(stored.size() == 2);
		CHECK(stored[1]["Kind"] == "RemovedEntity");
		// Read back into another scene, the list is the same; templates and content hashes leave it out.
		Ref<Scene> copy = CreateRef<Scene>();
		EntityInstantiationOptions options;
		options.GenerateNewUUIDs = false;
		const std::vector<Entity> roots = SceneSerializer::DeserializeEntities(*copy, written, options);
		REQUIRE(roots.size() == 1);
		CHECK(roots[0].GetComponent<PrefabInstanceComponent>().Overrides == overrides);
		std::unordered_map<UUID, UUID> ids;
		CHECK(PrefabInstances::MakeTemplate(*crate.World, crate.Root, nullptr, nullptr, ids).dump().find("Overrides") == std::string::npos);
		const uint64_t hash = PrefabInstances::GetContentHash(*crate.World, crate.Root);
		crate.Root.GetComponent<PrefabInstanceComponent>().Overrides.clear();
		CHECK(PrefabInstances::GetContentHash(*crate.World, crate.Root) == hash);

		std::vector<std::string> warnings;
		const nlohmann::json list = { { { "Entity", "0000000000000005" }, { "Component", "Light" }, { "Property", "Color" }, { "Kind", "Property" } },
			{ { "Entity", "zz" }, { "Component", "Light" }, { "Property", "Color" }, { "Kind", "Property" } },
			{ { "Entity", "0000000000000005" }, { "Component", "Light" }, { "Property", "Color" }, { "Kind", "Renamed" } },
			"not an entry" };
		const std::vector<PrefabOverride> read = PrefabOverrides::FromJson(list, &warnings);
		CHECK(read.size() == 1);
		CHECK(warnings.size() == 3);
		CHECK(PrefabOverrides::FromJson(PrefabOverrides::ToJson(overrides)) == overrides);
	}

	TEST_CASE("Propagate gives every instance the prefab's changes except what it overrides")
	{
		Crate crate;
		// The instance overrides the lid's color; the prefab changes the lid's intensity and color, and the handle's name.
		const ComponentInfo* light = ComponentRegistry::Find("PointLight");
		REQUIRE(ComponentAccess::SetProperty(crate.Lid, *light, *light->FindProperty("Color"), PropertyValue(glm::vec3(1.0f, 0.0f, 0.0f))));
		crate.Root.GetComponent<PrefabInstanceComponent>().Overrides = crate.Compute();
		REQUIRE(crate.Root.GetComponent<PrefabInstanceComponent>().Overrides.size() == 1);
		nlohmann::json next = crate.PartWith(crate.Lid, "PointLight", "Intensity", 7.0);
		for (nlohmann::json& entity : next["Entities"])
		{
			if (entity["ID"] == UUIDToJson(crate.Lid.GetUUID()))
				entity["Components"]["PointLight"]["Color"] = { 0.0, 0.0, 1.0 };
			if (entity["ID"] == UUIDToJson(crate.Handle.GetUUID()))
				entity["Components"]["Name"]["Name"] = "Grip";
		}
		PrefabOverrides::PropagateResult result;
		std::vector<UUID> touched;
		std::string error;
		REQUIRE_MESSAGE(PrefabOverrides::Propagate(*crate.World, crate.Root, crate.Part, next, result, [&](UUID id) { touched.push_back(id); }, &error), error);
		const std::vector<UUID>& changed = result.Changed;
		// The hash MarkSynced records, from the template Propagate took instead of serializing the instance again.
		CHECK(result.ContentHash == PrefabInstances::GetContentHash(*crate.World, crate.Root));
		CHECK(crate.Lid.GetComponent<PointLightComponent>().Intensity == 7.0f);
		CHECK(crate.Lid.GetComponent<PointLightComponent>().Color == glm::vec3(1.0f, 0.0f, 0.0f)); // Overridden
		CHECK(crate.Handle.GetName() == "Grip");
		CHECK(std::find(changed.begin(), changed.end(), crate.Lid.GetUUID()) != changed.end());
		CHECK(std::find(changed.begin(), changed.end(), crate.Handle.GetUUID()) != changed.end());
		CHECK(std::find(changed.begin(), changed.end(), crate.Root.GetUUID()) == changed.end()); // Its list stayed the same
		CHECK(touched.size() == changed.size());
		// Still one override, against the new part.
		CHECK(crate.Root.GetComponent<PrefabInstanceComponent>().Overrides
			== std::vector<PrefabOverride> { { crate.Lid.GetUUID(), "PointLight", "Color", PrefabOverrideKind::Property } });
	}

	TEST_CASE("Propagate adds and removes what the prefab added and removed, except where the instance overrides it")
	{
		Crate crate;
		// The instance removed the handle; the prefab adds a sticker below the lid, a spot light on the lid, and removes the
		// lid's point light.
		const UUID handle = crate.Handle.GetUUID();
		crate.World->DestroyEntities(std::vector<Entity> { crate.Handle });
		crate.Root.GetComponent<PrefabInstanceComponent>().Overrides = crate.Compute();
		nlohmann::json next = crate.Part;
		const UUID sticker = UUID(0x5717);
		SpotLightComponent spot;
		spot.Intensity = 3.0f;
		const nlohmann::json spotValues = ComponentAccess::Serialize(*ComponentRegistry::Find("SpotLight"), &spot);
		for (nlohmann::json& entity : next["Entities"])
		{
			if (entity["ID"] == UUIDToJson(crate.Lid.GetUUID()))
			{
				entity["Components"].erase("PointLight");
				entity["Components"]["SpotLight"] = spotValues;
			}
			if (entity["ID"] == UUIDToJson(handle))
				entity["Components"]["Name"]["Name"] = "Grip";
		}
		// The sticker as the prefab's file would hold it: written by the serializer.
		Scene scratch;
		nlohmann::json stickerEntity = SceneSerializer::SerializeEntities(scratch, { scratch.CreateEntity("Sticker") })["Entities"][0];
		stickerEntity["ID"] = UUIDToJson(sticker);
		stickerEntity["Parent"] = UUIDToJson(crate.Lid.GetUUID());
		next["Entities"].push_back(stickerEntity);
		PrefabOverrides::PropagateResult result;
		std::string error;
		REQUIRE_MESSAGE(PrefabOverrides::Propagate(*crate.World, crate.Root, crate.Part, next, result, {}, &error), error);
		const std::vector<UUID>& created = result.Created;
		CHECK(result.ContentHash == PrefabInstances::GetContentHash(*crate.World, crate.Root));
		CHECK_FALSE(crate.Lid.HasComponent<PointLightComponent>());
		REQUIRE(crate.Lid.HasComponent<SpotLightComponent>());
		CHECK(crate.Lid.GetComponent<SpotLightComponent>().Intensity == 3.0f);
		// The removed handle stays removed; the sticker is made, linked to its prefab entity.
		CHECK_FALSE(crate.World->GetEntityByUUID(handle));
		REQUIRE(created.size() == 1);
		const Entity made = crate.World->GetEntityByUUID(created[0]);
		REQUIRE(made);
		CHECK(made.GetName() == "Sticker");
		CHECK(made.GetParent() == crate.Lid);
		CHECK(made.GetComponent<PrefabInstanceComponent>().PrefabEntityID == sticker);
		CHECK(crate.Root.GetComponent<PrefabInstanceComponent>().Overrides
			== std::vector<PrefabOverride> { { handle, "", "", PrefabOverrideKind::RemovedEntity } });
		// A part without the instance's root is refused.
		CHECK_FALSE(PrefabOverrides::Propagate(*crate.World, crate.Root, crate.Part, nlohmann::json { { "Entities", nlohmann::json::array() } }, result, {}, &error));
	}

	TEST_CASE("Propagate keeps what the instance added below an entity the prefab removed, in its place in the world")
	{
		Crate crate;
		// The instance put a sticker on the handle (an entity of its own); the prefab then removes the lid and the handle.
		crate.Lid.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
		crate.Lid.MarkModified<TransformComponent>();
		Entity sticker = crate.World->CreateChildEntity(crate.Handle, "Sticker");
		sticker.GetComponent<TransformComponent>().Translation = glm::vec3(1.0f, 0.0f, 0.0f);
		sticker.MarkModified<TransformComponent>();
		crate.World->UpdateWorldTransforms();
		const glm::vec3 stickerWorld = glm::vec3(crate.World->GetWorldTransform(sticker)[3]);
		REQUIRE(stickerWorld == glm::vec3(1.0f, 2.0f, 0.0f));
		crate.Root.GetComponent<PrefabInstanceComponent>().Overrides = crate.Compute();
		REQUIRE(crate.Root.GetComponent<PrefabInstanceComponent>().Overrides
			== std::vector<PrefabOverride> { { crate.Lid.GetUUID(), "Transform", "Translation", PrefabOverrideKind::Property } });

		// The prefab's part is its root alone now.
		nlohmann::json next = { { "Entities", nlohmann::json::array({ crate.Part["Entities"][0] }) } };
		REQUIRE(next["Entities"][0]["ID"] == UUIDToJson(crate.Root.GetUUID()));
		const UUID lid = crate.Lid.GetUUID();
		const UUID handle = crate.Handle.GetUUID();
		const UUID stickerId = sticker.GetUUID();
		std::vector<UUID> tracked;
		PrefabOverrides::PropagateResult result;
		std::string error;
		REQUIRE_MESSAGE(PrefabOverrides::Propagate(*crate.World, crate.Root, crate.Part, next, result, [&](UUID id) { tracked.push_back(id); }, &error),
			error);
		CHECK_FALSE(crate.World->GetEntityByUUID(lid));
		CHECK_FALSE(crate.World->GetEntityByUUID(handle));
		// The sticker stays in the instance, below its nearest entity that stays, where it was in the world; undo can put it
		// back (it was tracked before it moved).
		REQUIRE(crate.World->GetEntityByUUID(stickerId));
		CHECK(sticker.GetParent() == crate.Root);
		crate.World->UpdateWorldTransforms();
		const glm::vec3 after = glm::vec3(crate.World->GetWorldTransform(sticker)[3]);
		CHECK(glm::all(glm::epsilonEqual(after, stickerWorld, 1e-5f)));
		CHECK(std::ranges::find(tracked, stickerId) != tracked.end());
		CHECK(std::ranges::find(result.Changed, stickerId) != result.Changed.end());
		// The lid's override went with the lid.
		CHECK(crate.Root.GetComponent<PrefabInstanceComponent>().Overrides.empty());
	}

	TEST_CASE("Propagate moves entities with the prefab, in its order, and the way back restores the hierarchy")
	{
		Crate crate;
		const Entity latch = crate.World->CreateChildEntity(crate.Root, "Latch");
		const Entity wheel = crate.World->CreateChildEntity(crate.Root, "Wheel");
		for (const Entity entity : { latch, wheel })
			Entity(entity).AddComponent<PrefabInstanceComponent>(PrefabInstanceComponent { c_Prefab, entity.GetUUID() });
		const Entity sticker = crate.World->CreateChildEntity(crate.Lid, "Sticker"); // The instance's own
		const nlohmann::json before = PartOf(crate);
		const std::vector<std::string> hierarchy = Describe(crate.Root);
		REQUIRE(hierarchy == std::vector<std::string> { "Crate", " Lid", "  Handle", "  Sticker", " Latch", " Wheel" });

		// The prefab's next version: the handle and the lid took each other's places, the latch went and the wheel hangs from the
		// handle. (A model exported again with other numbers looks like this: its entities are known by them.)
		nlohmann::json after = { { "Entities", nlohmann::json::array() } };
		const auto add = [&](Entity entity, Entity parent, const glm::vec3& translation)
		{
			nlohmann::json value = Find(before, entity);
			if (parent)
				value["Parent"] = UUIDToJson(parent.GetUUID());
			value["Components"]["Transform"]["Translation"] = { translation.x, translation.y, translation.z };
			after["Entities"].push_back(value);
		};
		add(crate.Root, {}, glm::vec3(0.0f));
		add(crate.Handle, crate.Root, glm::vec3(0.0f, 1.0f, 0.0f));
		add(wheel, crate.Handle, glm::vec3(0.0f, 0.0f, 2.0f));
		add(crate.Lid, crate.Handle, glm::vec3(3.0f, 0.0f, 0.0f));

		std::vector<UUID> tracked;
		PrefabOverrides::PropagateResult result;
		std::string error;
		const auto propagate = [&](const nlohmann::json& from, const nlohmann::json& to)
		{
			tracked.clear();
			REQUIRE_MESSAGE(PrefabOverrides::Propagate(*crate.World, crate.Root, from, to, result, [&](UUID id) { tracked.push_back(id); }, &error), error);
			CHECK(crate.World->ValidateHierarchy());
			crate.World->UpdateWorldTransforms();
		};
		propagate(before, after);
		CHECK(Describe(crate.Root) == std::vector<std::string> { "Crate", " Handle", "  Wheel", "  Lid", "   Sticker" });
		// Local transforms are the prefab's: nothing was turned around to keep a place in the world.
		CHECK(glm::vec3(crate.World->GetWorldTransform(crate.Lid)[3]) == glm::vec3(3.0f, 1.0f, 0.0f));
		CHECK(glm::vec3(crate.World->GetWorldTransform(wheel)[3]) == glm::vec3(0.0f, 1.0f, 2.0f));
		CHECK(crate.Root.GetComponent<PrefabInstanceComponent>().Overrides.empty());
		for (const Entity entity : { crate.Handle, crate.Lid, wheel })
		{
			CHECK(std::ranges::find(tracked, entity.GetUUID()) != tracked.end());
			CHECK(std::ranges::find(result.Changed, entity.GetUUID()) != result.Changed.end());
		}

		propagate(after, before);
		CHECK(Describe(crate.Root) == hierarchy); // The latch is a new entity, in the old one's place
		CHECK(result.Created.size() == 1);
		CHECK(PrefabInstances::Compare(*crate.World, crate.Root, before).Changed.empty());
		CHECK(glm::vec3(crate.World->GetWorldTransform(crate.Lid)[3]) == glm::vec3(0.0f));
		CHECK(sticker.GetParent() == crate.Lid);
	}

	TEST_CASE("Propagate leaves an entity the instance moved itself where it is, also when the prefab's move would close a loop")
	{
		Crate crate;
		Entity wheel = crate.World->CreateChildEntity(crate.Root, "Wheel");
		wheel.AddComponent<PrefabInstanceComponent>(PrefabInstanceComponent { c_Prefab, wheel.GetUUID() });
		const nlohmann::json before = PartOf(crate);
		const auto moved = [&before](Entity entity, Entity parent)
		{
			nlohmann::json part = before;
			for (nlohmann::json& candidate : part["Entities"])
			{
				if (candidate["ID"] == UUIDToJson(entity.GetUUID()))
					candidate["Parent"] = UUIDToJson(parent.GetUUID());
			}
			return part;
		};
		PrefabOverrides::PropagateResult result;
		SUBCASE("The prefab moves the entity elsewhere")
		{
			REQUIRE(crate.World->SetParent(crate.Handle, wheel));
			REQUIRE(PrefabOverrides::Propagate(*crate.World, crate.Root, before, moved(crate.Handle, crate.Root), result));
			CHECK(crate.Handle.GetParent() == wheel);
		}
		SUBCASE("The prefab moves its new parent below it")
		{
			// In the instance the lid hangs from the wheel; the prefab puts the wheel onto the lid.
			REQUIRE(crate.World->SetParent(crate.Lid, wheel));
			REQUIRE(PrefabOverrides::Propagate(*crate.World, crate.Root, before, moved(wheel, crate.Lid), result));
			CHECK(crate.Lid.GetParent() == wheel);
			CHECK(wheel.GetParent() == crate.Root);
		}
		SUBCASE("Where the caller cannot tell who moved it, nothing moves")
		{
			REQUIRE(PrefabOverrides::Propagate(*crate.World, crate.Root, before, moved(crate.Handle, crate.Root), result, {}, nullptr, false));
			CHECK(crate.Handle.GetParent() == crate.Lid);
		}
		CHECK(crate.World->ValidateHierarchy());
	}

	TEST_CASE("An instance is renumbered when its entities hold names or meshes that the prefab gives to others")
	{
		const auto part = [](const std::vector<std::pair<const char*, const char*>>& entities) // Name and mesh
		{
			nlohmann::json list = nlohmann::json::array();
			for (size_t index = 0; index < entities.size(); index++)
			{
				nlohmann::json components = { { "Name", { { "Name", entities[index].first } } } };
				if (*entities[index].second)
					components["MeshRenderer"] = { { "Mesh", entities[index].second } };
				list.push_back({ { "ID", UUIDToJson(UUID(index + 1)) }, { "Components", components } });
			}
			return nlohmann::json { { "Entities", list } };
		};
		const nlohmann::json held = part({ { "Root", "" }, { "Hand", "H" }, { "Foot", "F" }, { "Leaf", "1" }, { "Leaf", "2" } });
		const auto isRenumbered = [&](const std::vector<std::pair<const char*, const char*>>& next, const std::vector<PrefabOverride>& overrides = {})
		{
			return PrefabOverrides::IsRenumbered(held, part(next), overrides);
		};
		CHECK_FALSE(isRenumbered({ { "Root", "" }, { "Hand", "H" }, { "Foot", "F" }, { "Leaf", "1" }, { "Leaf", "2" } }));
		CHECK(isRenumbered({ { "Root", "" }, { "Foot", "F" }, { "Hand", "H" }, { "Leaf", "1" }, { "Leaf", "2" } }));
		CHECK(isRenumbered({ { "Root", "" }, { "Hand", "H" }, { "Foot", "F" }, { "Leaf", "2" }, { "Leaf", "1" } }));
		// Renamed, given another mesh, removed and added; the root's name is the instance's own.
		CHECK_FALSE(isRenumbered({ { "Hand", "" }, { "Glove", "H" }, { "Foot", "H" }, { "Leaf", "1" } }));
		CHECK_FALSE(isRenumbered({ { "Root", "" }, { "Hand", "H" }, { "Foot", "F" }, { "Leaf", "1" }, { "Leaf", "2" }, { "Leaf", "1" } }));
		// The instance lacks the entity that has the name now.
		CHECK(isRenumbered({ { "Root", "" }, { "Glove", "H" }, { "Foot", "F" }, { "Leaf", "1" }, { "Leaf", "2" }, { "Hand", "" } }));
		// A name the person gave tells nothing.
		CHECK_FALSE(isRenumbered({ { "Root", "" }, { "Arm", "H" }, { "Hand", "F" }, { "Leaf", "1" }, { "Leaf", "2" } },
			{ { UUID(2), "Name", "Name", PrefabOverrideKind::Property } }));
		CHECK_FALSE(PrefabOverrides::IsRenumbered(held, nlohmann::json::object(), {}));
	}

	TEST_CASE("Propagate leaves a property the instance already holds at the prefab's new value, and applies the others")
	{
		// A document that now stores a field the instance holds at that value (a component that gained one, a model imported
		// again by a newer editor) changes nothing of it, so nothing is tracked and no step is recorded.
		Crate crate;
		auto withoutProperty = [](nlohmann::json part, UUID id, const std::string& component, const std::string& property)
		{
			for (nlohmann::json& candidate : part["Entities"])
			{
				if (candidate["ID"] == UUIDToJson(id))
					candidate["Components"][component].erase(property);
			}
			return part;
		};
		const nlohmann::json older = withoutProperty(crate.Part, crate.Lid.GetUUID(), "PointLight", "Range");
		const uint64_t before = PrefabInstances::GetContentHash(*crate.World, crate.Root);
		PrefabOverrides::PropagateResult result;
		std::vector<UUID> touched;
		std::string error;
		REQUIRE_MESSAGE(PrefabOverrides::Propagate(*crate.World, crate.Root, older, crate.Part, result, [&](UUID id) { touched.push_back(id); }, &error),
			error);
		CHECK(result.Changed.empty());
		CHECK(result.Created.empty());
		CHECK(touched.empty());
		CHECK(result.ContentHash == before);

		// Another property of the same component that changed is applied, alone.
		result = {};
		REQUIRE_MESSAGE(PrefabOverrides::Propagate(*crate.World, crate.Root, older, crate.PartWith(crate.Lid, "PointLight", "Intensity", 7.0), result, {},
			&error), error);
		CHECK(result.Changed == std::vector<UUID> { crate.Lid.GetUUID() });
		CHECK(crate.Lid.GetComponent<PointLightComponent>().Intensity == 7.0f);
		CHECK(crate.Lid.GetComponent<PointLightComponent>().Range == 10.0f);

		// A reference to an entity of the instance is compared as the instance holds it: remapped to its own UUIDs. A second
		// instance, made from the part with the handle's skin naming the lid, has UUIDs of its own.
		nlohmann::json skinned = crate.Part;
		for (nlohmann::json& candidate : skinned["Entities"])
		{
			if (candidate["ID"] == UUIDToJson(crate.Handle.GetUUID()))
				candidate["Components"]["Skin"] = { { "Animator", UUIDToJson(crate.Lid.GetUUID()) } };
		}
		Entity other = crate.World->CreateEntity("Other");
		other.AddComponent<PrefabInstanceComponent>(PrefabInstanceComponent { c_Prefab, crate.Root.GetUUID() });
		const UUID otherId = other.GetUUID();
		REQUIRE_MESSAGE(PrefabInstances::Replace(*crate.World, other, skinned, nullptr, &error), error);
		const Entity otherRoot = crate.World->GetEntityByUUID(otherId);
		REQUIRE(otherRoot);
		REQUIRE(otherRoot.GetChildren().size() == 1);
		const Entity otherLid = otherRoot.GetChildren()[0];
		REQUIRE(otherLid.GetChildren().size() == 1);
		const Entity otherHandle = otherLid.GetChildren()[0];
		REQUIRE(otherLid.GetUUID() != crate.Lid.GetUUID());
		REQUIRE(otherHandle.GetComponent<SkinComponent>().Animator == otherLid.GetUUID());
		result = {};
		touched.clear();
		REQUIRE_MESSAGE(PrefabOverrides::Propagate(*crate.World, otherRoot, withoutProperty(skinned, crate.Handle.GetUUID(), "Skin", "Animator"), skinned,
			result, [&](UUID id) { touched.push_back(id); }, &error), error);
		CHECK(result.Changed.empty());
		CHECK(touched.empty());
		CHECK(otherHandle.GetComponent<SkinComponent>().Animator == otherLid.GetUUID());
	}

	TEST_CASE("Propagate works out an unrecorded list from the instance, and an instance that overrides every change keeps its values")
	{
		Crate crate;
		// The instance changed the lid's intensity, but nothing recorded it (a scene written before overrides were kept).
		SetIntensity(crate.Lid, 9.0f);
		REQUIRE(crate.Root.GetComponent<PrefabInstanceComponent>().Overrides.empty());
		const uint64_t before = PrefabInstances::GetContentHash(*crate.World, crate.Root);
		PrefabOverrides::PropagateResult result;
		std::string error;
		REQUIRE_MESSAGE(PrefabOverrides::Propagate(*crate.World, crate.Root, crate.Part, crate.PartWith(crate.Lid, "PointLight", "Intensity", 4.0), result,
			{}, &error), error);
		CHECK(crate.Lid.GetComponent<PointLightComponent>().Intensity == 9.0f);
		// Only the root changed (it records its list now); the instance's values, and so its hash, are the ones it had.
		CHECK(result.Changed == std::vector<UUID> { crate.Root.GetUUID() });
		CHECK(result.Created.empty());
		CHECK(result.ContentHash == before);
		CHECK(crate.Root.GetComponent<PrefabInstanceComponent>().Overrides
			== std::vector<PrefabOverride> { { crate.Lid.GetUUID(), "PointLight", "Intensity", PrefabOverrideKind::Property } });
	}

	TEST_CASE("Revert and ApplyToPart work one component or property at a time")
	{
		Crate crate;
		SetIntensity(crate.Lid, 9.0f);
		crate.Lid.GetTransform().Translation = glm::vec3(0.0f, 2.0f, 0.0f);
		crate.Lid.MarkModified<TransformComponent>();
		REQUIRE(crate.Compute().size() == 2);
		std::string error;
		REQUIRE_MESSAGE(PrefabOverrides::Revert(*crate.World, crate.Lid, crate.Part, "PointLight", "Intensity", &error), error);
		CHECK(crate.Lid.GetComponent<PointLightComponent>().Intensity == 2.0f);
		CHECK(crate.Compute() == std::vector<PrefabOverride> { { crate.Lid.GetUUID(), "Transform", "Translation", PrefabOverrideKind::Property } });

		// Applying the translation writes only it into the part.
		std::unordered_map<UUID, UUID> ids;
		const nlohmann::json instance = PrefabInstances::MakeTemplate(*crate.World, crate.Root, nullptr, nullptr, ids);
		const nlohmann::json applied = PrefabOverrides::ApplyToPart(crate.Part, instance, crate.Lid.GetUUID(), "Transform", "Translation");
		crate.Part = applied;
		CHECK(crate.Compute().empty());

		// Reverting a whole component it lacks adds it back; one the prefab lacks goes.
		crate.Lid.RemoveComponent<PointLightComponent>();
		REQUIRE(PrefabOverrides::Revert(*crate.World, crate.Lid, crate.Part, "PointLight", "", &error));
		CHECK(crate.Lid.GetComponent<PointLightComponent>().Intensity == 2.0f);
		crate.Handle.AddComponent<SpotLightComponent>();
		REQUIRE(PrefabOverrides::Revert(*crate.World, crate.Handle, crate.Part, "SpotLight", "", &error));
		CHECK_FALSE(crate.Handle.HasComponent<SpotLightComponent>());
		CHECK(crate.Compute().empty());
		CHECK_FALSE(PrefabOverrides::Revert(*crate.World, crate.Handle, crate.Part, "PointLight", "Intensity", &error));
	}
}
