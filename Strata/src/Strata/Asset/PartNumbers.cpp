#include "stpch.h"
#include "Strata/Asset/PartNumbers.h"

#include "Strata/Core/JsonUtils.h"
#include "Strata/Core/StringUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <limits>
#include <numeric>
#include <set>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr uint32_t c_NoNumber = std::numeric_limits<uint32_t>::max();
		// How Blender's glTF exporter names itself: "Khronos glTF Blender I/O v5.3.43".
		constexpr std::string_view c_BlenderGenerator = "Khronos glTF Blender I/O v";

		// How a name is compared: as it is, without the number Blender adds to copies, and for nodes also without what the node is
		// (a joint whose skin was removed is a node like any other).
		enum class NameMatch : uint8_t
		{
			Exact = 0,
			Copies,
			AnyNode
		};

		// A name as `match` compares it, and which copy of that name it is.
		std::pair<std::string, uint32_t> GetComparedName(std::string_view name, NameMatch match)
		{
			if (match == NameMatch::Exact)
				return { std::string(name), 0 };
			if (const size_t space = name.find(' '); match == NameMatch::AnyNode && space != std::string_view::npos)
				name.remove_prefix(space + 1);
			// Blender's copies: "Leaf.001" and on, with more digits after 999.
			uint32_t copy = 0;
			const size_t dot = name.rfind('.');
			if (dot != std::string_view::npos && name.size() - dot > 3)
			{
				const char* end = name.data() + name.size();
				const auto [parsed, error] = std::from_chars(name.data() + dot + 1, end, copy);
				if (error == std::errc() && parsed == end)
					return { std::string(name.substr(0, dot)), copy };
			}
			return { std::string(name), 0 };
		}

		// The exporter version after c_BlenderGenerator ("5.3.43"), empty for other programs.
		std::vector<uint32_t> ParseBlenderVersion(std::string_view generator)
		{
			std::vector<uint32_t> version;
			if (!generator.starts_with(c_BlenderGenerator))
				return version;
			const char* text = generator.data() + c_BlenderGenerator.size();
			const char* end = generator.data() + generator.size();
			while (version.size() < 3)
			{
				uint32_t number = 0;
				const auto [parsed, error] = std::from_chars(text, end, number);
				if (error != std::errc())
					break;
				version.push_back(number);
				if (parsed == end || *parsed != '.')
					break;
				text = parsed + 1;
			}
			return version;
		}

		bool IsInFileOrder(const std::vector<uint32_t>& numbers)
		{
			for (size_t index = 0; index < numbers.size(); index++)
			{
				if (numbers[index] != index)
					return false;
			}
			return true;
		}

	}

	const char* ModelPartKindToString(ModelPartKind kind)
	{
		switch (kind)
		{
			case ModelPartKind::Mesh:      return "Meshes";
			case ModelPartKind::Material:  return "Materials";
			case ModelPartKind::Image:     return "Images";
			case ModelPartKind::Node:      return "Nodes";
			case ModelPartKind::Animation: return "Animations";
			case ModelPartKind::Count:     break;
		}
		return "Unknown";
	}

	PartNumbers::PartNumbers(const nlohmann::json& last, bool firstImport, const nlohmann::json& table, std::string_view generator, bool keep)
		: m_Keep(keep)
	{
		if (!keep)
			return;
		const bool known = last.is_object();
		m_Origin = known ? JsonUtils::GetString(last, "Origin") : std::string();
		if (!known && !firstImport && !table.is_object() && generator.starts_with(c_BlenderGenerator))
			m_Origin = StringUtils::MakeValidUTF8(generator);
		bool pulled = false; // The .meta numbers parts in another way than this machine did
		for (size_t index = 0; index < c_KindCount; index++)
		{
			const auto kind = static_cast<ModelPartKind>(index);
			PartList& list = m_Last[index];
			if (known)
				list = ReadLast(last, kind);
			const nlohmann::json* names = table.is_object() ? JsonUtils::Find(table, ModelPartKindToString(kind)) : nullptr;
			if (!names || !names->is_array() || names->size() > c_MaxNumber)
				continue;
			// The .meta's list is what other machines number by: it goes before what this one knows.
			list.Known.clear();
			for (size_t number = 0; number < names->size(); number++)
			{
				if (const nlohmann::json& name = (*names)[number]; name.is_string())
					list.Known.emplace(static_cast<uint32_t>(number), name.get<std::string>());
			}
			const auto agrees = [&list](size_t part)
			{
				const auto name = list.Known.find(list.Numbers[part]);
				return name != list.Known.end() && name->second == list.Names[part];
			};
			bool sameNumbers = true;
			for (size_t part = 0; part < list.Names.size() && sameNumbers; part++)
				sameNumbers = agrees(part);
			pulled = pulled || !sameNumbers || IsInFileOrder(list.Numbers);
			if (!sameNumbers)
			{
				list.Names.clear();
				list.Numbers.clear();
			}
		}
		if (!m_Origin.empty() && !pulled && IsBefore(generator, m_Origin))
		{
			// The file from before the one the numbers began with is back: its order is the one everything was made with.
			m_Origin.clear();
			m_Last = {};
		}
	}

	PartNumbers::PartList PartNumbers::ReadLast(const nlohmann::json& last, ModelPartKind kind)
	{
		PartList list;
		const nlohmann::json* parts = JsonUtils::Find(last, "Parts");
		const nlohmann::json* entry = parts && parts->is_object() ? JsonUtils::Find(*parts, ModelPartKindToString(kind)) : nullptr;
		if (!entry || !entry->is_object())
			return list;
		const nlohmann::json* names = JsonUtils::Find(*entry, "Names");
		const nlohmann::json* numbers = JsonUtils::Find(*entry, "Numbers"); // Missing: the file's order
		if (!names || !names->is_array() || (numbers && (!numbers->is_array() || numbers->size() != names->size())))
			return list;
		for (size_t index = 0; index < names->size(); index++)
		{
			const nlohmann::json& name = (*names)[index];
			const uint64_t number = !numbers ? index : (*numbers)[index].is_number_unsigned() ? (*numbers)[index].get<uint64_t>() : c_NoNumber;
			if (!name.is_string() || number >= c_MaxNumber || !list.Known.emplace(static_cast<uint32_t>(number), name.get<std::string>()).second)
				return PartList(); // Damaged: nothing is known
			list.Names.push_back(name.get<std::string>());
			list.Numbers.push_back(static_cast<uint32_t>(number));
		}
		return list;
	}

	void PartNumbers::Assign(ModelPartKind kind, std::vector<std::string> names)
	{
		const PartList& last = m_Last[static_cast<size_t>(kind)];
		PartList& parts = m_Parts[static_cast<size_t>(kind)];
		for (std::string& name : names)
			name = StringUtils::MakeValidUTF8(name); // Names go into JSON files

		std::set<std::string_view> knownNames;
		for (const auto& [number, name] : last.Known)
			knownNames.insert(name);
		const bool anyKnown = std::ranges::any_of(names, [&knownNames](const std::string& name) { return knownNames.contains(name); });
		// Nothing was reordered when no name the last import knew is elsewhere: a new name where another one was is that part, renamed.
		bool inPlace = !last.Names.empty();
		for (size_t index = 0; index < names.size() && inPlace; index++)
			inPlace = index < last.Names.size() && last.Names[index] == names[index] ? true : !knownNames.contains(names[index]);

		if (!anyKnown)
		{
			parts.Numbers.resize(names.size()); // Nothing is known, or it is another model: the file's order
			std::iota(parts.Numbers.begin(), parts.Numbers.end(), 0u);
		}
		else if (inPlace)
		{
			parts.Known = last.Known;
			parts.Numbers.assign(last.Numbers.begin(), last.Numbers.begin() + static_cast<ptrdiff_t>(std::min(names.size(), last.Numbers.size())));
			uint32_t next = last.Known.rbegin()->first + 1;
			while (parts.Numbers.size() < names.size())
				parts.Numbers.push_back(next++);
		}
		else
		{
			parts.Known = last.Known;
			parts.Numbers = FindNumbers(names, last.Known, kind == ModelPartKind::Node);
		}
		for (size_t index = 0; index < names.size(); index++)
			parts.Known[parts.Numbers[index]] = names[index];
		parts.Names = std::move(names);
	}

	std::vector<uint32_t> PartNumbers::FindNumbers(std::span<const std::string> names, const std::map<uint32_t, std::string>& known, bool nodes)
	{
		std::vector<uint32_t> numbers(names.size(), c_NoNumber);
		std::map<uint32_t, std::string> free = known;
		for (const NameMatch match : { NameMatch::Exact, NameMatch::Copies, NameMatch::AnyNode })
		{
			if (match == NameMatch::AnyNode && !nodes)
				break;
			// Parts of one name take the numbers of that name in order: the first copy the first number.
			using Copies = std::vector<std::pair<uint32_t, uint32_t>>; // Which copy, and its number or its place in the file
			std::map<std::string, std::pair<Copies, Copies>> groups;
			for (const auto& [number, name] : free)
			{
				auto [compared, copy] = GetComparedName(name, match);
				groups[std::move(compared)].first.emplace_back(copy, number);
			}
			for (size_t index = 0; index < names.size(); index++)
			{
				if (numbers[index] != c_NoNumber)
					continue;
				const auto [compared, copy] = GetComparedName(names[index], match);
				if (const auto group = groups.find(compared); group != groups.end())
					group->second.second.emplace_back(copy, static_cast<uint32_t>(index));
			}
			for (auto& [compared, group] : groups)
			{
				auto& [available, wanted] = group;
				std::ranges::sort(available);
				std::ranges::sort(wanted);
				for (size_t index = 0; index < std::min(available.size(), wanted.size()); index++)
				{
					numbers[wanted[index].second] = available[index].second;
					free.erase(available[index].second);
				}
			}
		}
		uint32_t next = known.empty() ? 0 : known.rbegin()->first + 1;
		for (uint32_t& number : numbers)
		{
			if (number == c_NoNumber)
				number = next++;
		}
		return numbers;
	}

	std::vector<size_t> PartNumbers::GetOrder(ModelPartKind kind) const
	{
		const std::vector<uint32_t>& numbers = m_Parts[static_cast<size_t>(kind)].Numbers;
		std::vector<size_t> order(numbers.size());
		std::iota(order.begin(), order.end(), size_t(0));
		std::ranges::sort(order, {}, [&numbers](size_t index) { return numbers[index]; });
		return order;
	}

	nlohmann::json PartNumbers::GetTable() const
	{
		nlohmann::json table;
		for (size_t index = 0; index < c_KindCount && m_Keep; index++)
		{
			const PartList& parts = m_Parts[index];
			if (IsInFileOrder(parts.Numbers))
				continue;
			nlohmann::json names = nlohmann::json::array();
			for (const auto& [number, name] : parts.Known)
			{
				while (names.size() < number)
					names.push_back(nullptr);
				names.push_back(name);
			}
			table[ModelPartKindToString(static_cast<ModelPartKind>(index))] = std::move(names);
		}
		return table;
	}

	nlohmann::json PartNumbers::GetDetails() const
	{
		nlohmann::json details = nlohmann::json::object();
		nlohmann::json& parts = details["Parts"] = nlohmann::json::object();
		for (size_t index = 0; index < c_KindCount; index++)
		{
			const PartList& list = m_Parts[index];
			if (list.Names.empty())
				continue;
			nlohmann::json& entry = parts[ModelPartKindToString(static_cast<ModelPartKind>(index))];
			entry["Names"] = list.Names;
			if (!IsInFileOrder(list.Numbers))
				entry["Numbers"] = list.Numbers;
		}
		if (!m_Origin.empty())
			details["Origin"] = m_Origin;
		return details;
	}

	bool PartNumbers::IsBefore(std::string_view generator, std::string_view origin)
	{
		const std::vector<uint32_t> version = ParseBlenderVersion(generator);
		return version.empty() || version < ParseBlenderVersion(origin);
	}

}
