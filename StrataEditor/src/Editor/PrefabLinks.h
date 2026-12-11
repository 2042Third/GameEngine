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
			AssetHandle Prefab = UUID::Null();
			std::string PrefabPath;     // Its path in the project (empty when the project does not know it)
		};

		// The instances whose links making a prefab of `roots` and linking them to it replaces, each once, in hierarchy order
		// (the roots in their order, their subtrees depth first). Empty when none of their entities is linked.
		std::vector<ReplacedLink> FindReplaced(const std::vector<Entity>& roots, const EditorAssetManager* assets);

		// [{entity, name, prefab, prefabPath}] as prefab.create reports them.
		nlohmann::json ToJson(const std::vector<ReplacedLink>& links);

		// The question the editor asks before making a prefab named `prefabName` over them: "Crate (1) is an instance of Crate.
		// Corner will hold a copy that no longer follows Crate." (several: one line per instance, then the consequence).
		std::string Describe(const std::vector<ReplacedLink>& links, std::string_view prefabName);

		// An asset's name as the person knows it: its file's name without the folder and extension.
		std::string GetAssetName(std::string_view path);
		// The name of the prefab or model an instance follows (GetAssetName of its path; its handle without one).
		std::string GetDisplayName(const ReplacedLink& link);

	}

}
