#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/UUID.h>
#include <Strata/Scene/Entity.h>

#include <nlohmann/json.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorAssetManager;

	namespace PrefabLinks
	{

		// An instance of a prefab or model whose link a new prefab would replace: prefab.create links every entity of its
		// subtrees to the new prefab, so entities of another instance among them stop following that prefab (prefabs do not
		// nest yet).
		struct ReplacedLink
		{
			UUID Entity = UUID::Null(); // The instance's root (it may lie outside the new prefab's entities when only part of the instance is in it)
			std::string Name;           // The root's name
			std::string Path;           // The root's place in the hierarchy, its ancestors' names first ("Corner / Crate (1)")
			AssetHandle Prefab = UUID::Null();
			std::string PrefabPath;     // Its path in the project (empty when the project does not know it)
			bool Model = false;         // It follows a model (an imported glTF), not a prefab document
		};

		// The instances whose links making a prefab of `roots` and linking them to it replaces, each once, in hierarchy order
		// (the roots in their order, their subtrees depth first). Empty when none of their entities is linked.
		std::vector<ReplacedLink> FindReplaced(const std::vector<Entity>& roots, const EditorAssetManager* assets);

		// [{entity, name, path, prefab, prefabPath, model}] as prefab.create reports them.
		nlohmann::json ToJson(const std::vector<ReplacedLink>& links);

		// The question the editor asks before making the prefab at `prefabPath` over them, by kind and file, grouped by what
		// they follow so that a room of 80 crates reads as one line: "'Corner / Crate (1)' is a placed copy of the prefab Crate.
		// The new prefab Prefabs/Corner will hold its own copy, which later changes to Crate will not reach." Names entities
		// only when they are few (c_MaxNamedInstances), and at most c_MaxNamedAssets prefabs or models.
		inline constexpr size_t c_MaxNamedInstances = 3;
		inline constexpr size_t c_MaxNamedAssets = 3;
		std::string Describe(const std::vector<ReplacedLink>& links, std::string_view prefabPath);
		// Whether any of them follows a prefab (not only models): the question then warns that prefabs do not nest.
		bool HasPrefabs(const std::vector<ReplacedLink>& links);

		// An asset's name as the person knows it: its file's name without the folder and extension.
		std::string GetAssetName(std::string_view path);
		// What an instance follows as the question names it: a prefab by its name ("Crate"), a model by its file's name
		// ("barrel.glb"), either by its handle when the project does not know its path.
		std::string GetDisplayName(const ReplacedLink& link);
		// The same entities and assets, in the same order (a question asked about `asked` still holds).
		bool IsSameAs(const std::vector<ReplacedLink>& links, const std::vector<ReplacedLink>& asked);

	}

}
