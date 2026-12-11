#include "Editor/PrefabLinks.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/PrefabInstances.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <iterator>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace Strata::PrefabLinks
{

	namespace
	{

		// The prefab documents' extension: a link to anything else follows a model.
		constexpr std::string_view c_PrefabExtension = ".stprefab";

		// The entity's place in the hierarchy: its ancestors' names, outermost first, then its own.
		std::string GetHierarchyPath(Entity entity)
		{
			std::vector<std::string_view> names;
			for (Entity current = entity; current; current = current.GetParent())
				names.push_back(current.GetName());
			std::string path;
			for (auto name = names.rbegin(); name != names.rend(); ++name)
			{
				if (!path.empty())
					path += " / ";
				path += *name;
			}
			return path;
		}

		// "a", "a and b", "a, b and c".
		std::string JoinNames(const std::vector<std::string>& names)
		{
			std::string text;
			for (size_t index = 0; index < names.size(); index++)
			{
				if (index > 0)
					text += index + 1 == names.size() ? " and " : ", ";
				text += names[index];
			}
			return text;
		}

		// The links that follow one prefab or model, in the order the first of them comes.
		struct LinkGroup
		{
			const ReplacedLink* First = nullptr;
			std::vector<const ReplacedLink*> Links;
		};

		std::vector<LinkGroup> GroupByAsset(const std::vector<ReplacedLink>& links)
		{
			std::vector<LinkGroup> groups;
			for (const ReplacedLink& link : links)
			{
				auto group = std::find_if(groups.begin(), groups.end(), [&link](const LinkGroup& candidate) { return candidate.First->Prefab == link.Prefab; });
				if (group == groups.end())
				{
					groups.push_back({ &link, {} });
					group = std::prev(groups.end());
				}
				group->Links.push_back(&link);
			}
			return groups;
		}

		// "the prefab Crate", "the model barrel.glb".
		std::string DescribeAsset(const ReplacedLink& link)
		{
			return fmt::format("the {} {}", link.Model ? "model" : "prefab", GetDisplayName(link));
		}

		// The path without its extension ("Prefabs/Corner.stprefab" -> "Prefabs/Corner").
		std::string WithoutExtension(std::string_view path)
		{
			const size_t slash = path.find_last_of("/\\");
			const size_t dot = path.rfind('.');
			if (dot != std::string_view::npos && dot > 0 && (slash == std::string_view::npos || dot > slash + 1))
				path = path.substr(0, dot);
			return std::string(path);
		}

	}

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
						link.Path = GetHierarchyPath(instance);
						link.Prefab = PrefabInstances::GetPrefab(instance);
						if (assets)
						{
							if (const std::optional<AssetMetadata> metadata = assets->GetMetadata(link.Prefab))
								link.PrefabPath = metadata->Path;
						}
						link.Model = !link.PrefabPath.empty() && !std::string_view(link.PrefabPath).ends_with(c_PrefabExtension);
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
			array.push_back({ { "entity", UUIDToJson(link.Entity) }, { "name", link.Name }, { "path", link.Path }, { "prefab", UUIDToJson(link.Prefab) },
				{ "prefabPath", link.PrefabPath }, { "model", link.Model } });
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
		if (link.PrefabPath.empty())
			return link.Prefab.ToString();
		if (!link.Model)
			return GetAssetName(link.PrefabPath);
		const size_t slash = link.PrefabPath.find_last_of("/\\");
		return slash == std::string::npos ? link.PrefabPath : link.PrefabPath.substr(slash + 1);
	}

	bool HasPrefabs(const std::vector<ReplacedLink>& links)
	{
		return std::any_of(links.begin(), links.end(), [](const ReplacedLink& link) { return !link.Model; });
	}

	bool IsSameAs(const std::vector<ReplacedLink>& links, const std::vector<ReplacedLink>& asked)
	{
		return std::equal(links.begin(), links.end(), asked.begin(), asked.end(), [](const ReplacedLink& a, const ReplacedLink& b)
		{
			return a.Entity == b.Entity && a.Prefab == b.Prefab;
		});
	}

	std::string Describe(const std::vector<ReplacedLink>& links, std::string_view prefabPath)
	{
		if (links.empty())
			return {};
		const std::vector<LinkGroup> groups = GroupByAsset(links);
		std::string text;
		if (links.size() <= c_MaxNamedInstances)
		{
			// Few: each by its place in the hierarchy, so that one of several entities of the same name is found.
			for (const LinkGroup& group : groups)
			{
				std::vector<std::string> names;
				for (const ReplacedLink* link : group.Links)
					names.push_back(fmt::format("'{}'", link->Path.empty() ? link->Name : link->Path));
				if (!text.empty())
					text += ' ';
				text += fmt::format("{} {} of {}.", JoinNames(names), group.Links.size() == 1 ? "is a placed copy" : "are placed copies",
					DescribeAsset(*group.First));
			}
		}
		else
		{
			// Many (a room of props): counted by what they follow.
			std::vector<std::string> counts;
			for (size_t index = 0; index < groups.size() && index < c_MaxNamedAssets; index++)
			{
				const LinkGroup& group = groups[index];
				const size_t count = group.Links.size();
				if (index == 0)
					counts.push_back(fmt::format("{} placed {} of {}", count, count == 1 ? "copy" : "copies", DescribeAsset(*group.First)));
				else
					counts.push_back(fmt::format("{} of {}", count, DescribeAsset(*group.First)));
			}
			if (groups.size() > c_MaxNamedAssets)
			{
				const size_t others = groups.size() - c_MaxNamedAssets;
				counts.push_back(fmt::format("copies of {} more {}", others, others == 1 ? "prefab or model" : "prefabs and models"));
			}
			text = fmt::format("The entities hold {}.", JoinNames(counts));
		}

		std::vector<std::string> assets;
		for (size_t index = 0; index < groups.size() && index < c_MaxNamedAssets; index++)
			assets.push_back(GetDisplayName(*groups[index].First));
		if (groups.size() > c_MaxNamedAssets)
			assets.push_back("the others");
		const bool models = std::any_of(links.begin(), links.end(), [](const ReplacedLink& link) { return link.Model; });
		text += fmt::format(" The new prefab {} will hold its own {}, which later changes to {}{} will not reach.", WithoutExtension(prefabPath),
			links.size() == 1 ? "copy" : "copies", JoinNames(assets), models ? " (a new export from your 3D program included)" : "");
		return text;
	}

}
