#pragma once

#include "Strata/Asset/Asset.h"
#include "Strata/Scene/Entity.h"

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Strata
{

	class Scene;

	// How an instance differs from its prefab (PrefabInstances::Compare), by the prefab's entity ids
	// (PrefabInstanceComponent::PrefabEntityID) and the instance's.
	struct PrefabInstanceDifference
	{
		std::vector<UUID> Changed; // Instance entities whose components differ from their template entity's
		std::vector<UUID> Added;   // Instance entities without a template entity (added to the instance since)
		std::vector<UUID> Removed; // Template entities the instance lacks (their ids in the prefab)

		bool IsEmpty() const { return Changed.empty() && Added.empty() && Removed.empty(); }
	};

	// The link between prefab instances in a scene and their prefab's snapshot ({"Entities": [...]}, SceneSerializer's
	// format): which entities form an instance, the snapshot an instance would make, how it differs from the prefab, and
	// replacing it with the prefab's values. An instance is the subtree of an instance root: an entity linked to a prefab
	// (PrefabInstanceComponent) whose parent is not linked to the same prefab; a prefab with several top-level entities has
	// as many roots per instance, each standing for its own part of the prefab (its template root and what lies below it).
	// The root's transform and name belong to the instance (where it stands, what it is called), never to the prefab: they
	// are left out of comparisons, kept by Replace and replaced by the prefab's own in MakeTemplate.
	namespace PrefabInstances
	{

		// Whether the entity is an instance root (see above).
		bool IsInstanceRoot(Entity entity);
		// The root of the instance the entity belongs to (itself when it is one); an invalid entity when it is not linked.
		Entity FindInstanceRoot(Entity entity);
		// The prefab an instance root's instance comes from, and its template root's id (null for entities that are not linked).
		AssetHandle GetPrefab(Entity entity);
		// Every instance root of a prefab in the scene.
		std::vector<Entity> FindInstanceRoots(Scene& scene, AssetHandle prefab);
		// The UUIDs of every instance root of the scene by their prefab, found in one pass over the links: for code that looks
		// at the instances of many prefabs (resolve them as their turn comes, as updating one prefab's instances may remove
		// another's).
		std::unordered_map<AssetHandle, std::vector<UUID>> FindInstanceRootsByPrefab(Scene& scene);

		// The part of a prefab snapshot below a template root: that entity first (its Parent left out), then its descendants,
		// parents before their children, found through their Parent links whatever order the snapshot lists them in (documents
		// written by hand may list a child first). Empty "Entities" when the snapshot lacks the root.
		nlohmann::json ExtractTemplate(const nlohmann::json& snapshot, UUID templateRoot);

		// The template an instance root's subtree makes: its entities with the prefab's ids (their PrefabEntityIDs; entities
		// that are not linked get new ones, written to outNewIds by their UUIDs), references between them remapped, without
		// PrefabInstance components, and with `rootTransform` and `rootName` (the prefab's own, when it has the root) in place
		// of the root's.
		nlohmann::json MakeTemplate(const Scene& scene, Entity root, const nlohmann::json* rootTransform, const nlohmann::json* rootName,
			std::unordered_map<UUID, UUID>& outNewIds);
		// The prefab ids MakeTemplate gives the entities of the instance at `root`, by their UUIDs, without serializing it: an
		// entity's PrefabEntityID, or a new id for an entity that is not linked to the root's prefab and for an entity whose id
		// an entity listed before it has (a copy made within the instance).
		std::unordered_map<UUID, UUID> MapTemplateIds(Entity root);
		// One entity's components as MakeTemplate lists them: without its link, references to the instance's entities replaced
		// by their prefab ids (`templateIds`, MapTemplateIds's).
		nlohmann::json MakeTemplateComponents(Entity entity, const std::unordered_map<UUID, UUID>& templateIds);

		// How an instance differs from the prefab's snapshot (the template below the root's template id), ignoring the root's
		// transform and name, and a property the prefab's entity does not store that the instance holds at its default
		// (IsDefaultValue: the prefab's document was written before the component had it), as override lists do.
		PrefabInstanceDifference Compare(const Scene& scene, Entity root, const nlohmann::json& snapshot);
		// Whether a property's stored value is the one its component type constructs by default. A prefab document written
		// before the property existed does not store it, and loads it as that default: an instance holding the default does
		// not differ from the prefab there. False for components and properties the registry does not know.
		bool IsDefaultValue(std::string_view component, std::string_view property, const nlohmann::json& value);

		// Replaces an instance with the prefab's values (the template below the root's template id): entities keep their UUIDs
		// by PrefabEntityID, entities the template lacks go, entities the instance lacks are made with new UUIDs, and the root
		// keeps its parent, place among its siblings, transform and name (and is marked synced, MarkSynced). Returns the UUIDs
		// of the entities it made (for undo tracking); false, changing nothing, when the snapshot lacks the root's template or
		// the scene cannot hold the result.
		bool Replace(Scene& scene, Entity root, const nlohmann::json& snapshot, std::vector<UUID>* outCreated = nullptr, std::string* outError = nullptr);

		// The prefab's snapshot with one root's part (found as ExtractTemplate finds it) replaced by `part` (MakeTemplate's),
		// where the old part began, or appended when the snapshot lacked it.
		nlohmann::json ReplaceTemplate(const nlohmann::json& snapshot, UUID templateRoot, const nlohmann::json& part);

		// The version of one root's part of a prefab snapshot: a hash of the part (ExtractTemplate) without the root's transform
		// and name, its entities in id order. 0 when the snapshot lacks the root.
		uint64_t GetPartVersion(const nlohmann::json& snapshot, UUID templateRoot);
		// A hash of an instance's values in the same form (MakeTemplate's, without the root's transform and name): equal for
		// equal values, so an instance whose hash is the one it had when it took its prefab's values is unmodified since.
		uint64_t GetContentHash(const Scene& scene, Entity root);
		// The hash both of the above take, of a part as ExtractTemplate or MakeTemplate gives it: for code that already has the
		// instance's template (GetContentHash of it without serializing the instance again) or hashes one part for many instances.
		uint64_t GetTemplateHash(const nlohmann::json& part);
		// Records on an instance root that the instance has just taken the values of its part of `snapshot` (instantiated,
		// created, applied, reverted or updated): PrefabInstanceComponent::PrefabVersion and SyncedHash. A prefab that changes
		// while the instance's scene is closed then still updates it once the scene opens, when it was not modified.
		void MarkSynced(Scene& scene, Entity root, const nlohmann::json& snapshot);
		// The same with the part's version (GetPartVersion) and the instance's content hash (GetContentHash) already worked out.
		void MarkSynced(Entity root, uint64_t partVersion, uint64_t contentHash);
		// Whether the instance was made from (or last took) another version of its part than the snapshot's: true only when its
		// root records a version (MarkSynced) and it differs.
		bool IsOutdated(Entity root, const nlohmann::json& snapshot);

		// The versions of the parts of one prefab snapshot (GetPartVersion), each worked out once: hashing a part serializes it,
		// so code that checks many instances against the same snapshot (a scene's catch-up, the Hierarchy's marks) asks here.
		// Pass the same snapshot every time, and Clear the cache when it changes.
		class PartVersionCache
		{
		public:
			uint64_t Get(const nlohmann::json& snapshot, UUID templateRoot);
			void Clear() { m_Versions.clear(); }
			size_t GetSize() const { return m_Versions.size(); }
		private:
			std::unordered_map<UUID, uint64_t> m_Versions;
		};
		// IsOutdated with the snapshot's part versions from a cache of that snapshot.
		bool IsOutdated(Entity root, const nlohmann::json& snapshot, PartVersionCache& versions);
		// Whether the instance's values are still the ones it had when it last took its prefab's (a recorded SyncedHash that
		// matches its content); false when nothing was recorded.
		bool IsUnchangedSinceSync(const Scene& scene, Entity root);

		// Links entities captured into a prefab (with their UUIDs as its ids, as Prefab::CreateFromEntities captures them) to
		// it: each entity of their subtrees gets a PrefabInstanceComponent naming the prefab and its own UUID.
		void Link(Scene& scene, const std::vector<Entity>& roots, AssetHandle prefab);
		// Removes the links of an instance root's instance (its subtree's entities linked to its prefab).
		void Unpack(Scene& scene, Entity root);

		// A snapshot without PrefabInstance components: what a prefab captured from linked entities stores.
		void StripLinks(nlohmann::json& snapshot);

	}

}
