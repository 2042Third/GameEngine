#include "Editor/PrefabLinks.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/PrefabInstances.h>

#include <spdlog/fmt/fmt.h>

#include <unordered_set>
#include <utility>

namespace Strata::PrefabLinks
{

	std::vector<ReplacedLink> FindReplaced(const std::vector<Entity>& roots, const EditorAssetManager* assets)
	{
		std::vector<ReplacedLink> links;
		std::unordered_set<UUID> seen;
		std::vector<Entity> stack;
		for (const Entity root : roots)
		{
			if (!root)
				continue;
			stack.push_back(root);
			while (!stack.empty())
			{
				const Entity entity = stack.back();
				stack.pop_back();
				if (entity.HasComponent<PrefabInstanceComponent>())
				{
					const Entity instance = PrefabInstances::FindInstanceRoot(entity);
					if (instance && seen.insert(instance.GetUUID()).second)
					{
						ReplacedLink link;
						link.Entity = instance.GetUUID();
						link.Name = instance.GetName();
						link.Prefab = PrefabInstances::GetPrefab(instance);
						if (assets)
						{
							if (const std::optional<AssetMetadata> metadata = assets->GetMetadata(link.Prefab))
								link.PrefabPath = metadata->Path;
						}
						links.push_back(std::move(link));
					}
				}
				// Children pushed last first, so that they come off the stack in their order.
				const std::vector<Entity> children = entity.GetChildren();
				for (auto child = children.rbegin(); child != children.rend(); ++child)
					stack.push_back(*child);
			}
		}
		return links;
	}

	nlohmann::json ToJson(const std::vector<ReplacedLink>& links)
	{
		nlohmann::json array = nlohmann::json::array();
		for (const ReplacedLink& link : links)
		{
			array.push_back({ { "entity", UUIDToJson(link.Entity) }, { "name", link.Name }, { "prefab", UUIDToJson(link.Prefab) },
				{ "prefabPath", link.PrefabPath } });
		}
		return array;
	}

	std::string GetAssetName(std::string_view path)
	{
		const size_t slash = path.find_last_of("/\\");
		std::string name(slash == std::string_view::npos ? path : path.substr(slash + 1));
		const size_t dot = name.rfind('.');
		if (dot != std::string::npos && dot > 0)
			name.resize(dot);
		return name;
	}

	std::string GetDisplayName(const ReplacedLink& link)
	{
		return link.PrefabPath.empty() ? link.Prefab.ToString() : GetAssetName(link.PrefabPath);
	}

	std::string Describe(const std::vector<ReplacedLink>& links, std::string_view prefabName)
	{
		if (links.empty())
			return {};
		if (links.size() == 1)
		{
			const std::string prefab = GetDisplayName(links.front());
			return fmt::format("{} is an instance of {}. {} will hold a copy that no longer follows {}.", links.front().Name, prefab, prefabName, prefab);
		}
		std::string text;
		for (const ReplacedLink& link : links)
			text += fmt::format("{} is an instance of {}.\n", link.Name, GetDisplayName(link));
		text += fmt::format("{} will hold copies that no longer follow their prefabs.", prefabName);
		return text;
	}

}
