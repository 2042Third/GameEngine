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

	PartNumbers::PartNumbers(const Sources& sources, bool keep)
		: m_Keep(keep)
	{
		if (!keep)
			return;
		const bool known = sources.Last.is_object();
		m_Listed = sources.Table.is_object();
		m_Origin = known ? JsonUtils::GetString(sources.Last, "Origin") : std::string();
		if (!known && !sources.FirstImport && !m_Listed && sources.Generator.starts_with(c_BlenderGenerator))
			m_Origin = StringUtils::MakeValidUTF8(sources.Generator);
		for (size_t index = 0; index < c_KindCount; index++)
		{
			const auto kind = static_cast<ModelPartKind>(index);
			PartList& list = m_Last[index];
			if (known)
				list = ReadLast(sources.Last, kind);
			const nlohmann::json* names = m_Listed ? JsonUtils::Find(sources.Table, ModelPartKindToString(kind)) : nullptr;
			if (!names || !names->is_array() || names->size() > c_MaxNumber)
			{
				if (m_Listed && sources.Pulled)
					list = PartList(); // The lists are whole: elsewhere the model had no such parts
				continue;
			}
			// The names in the lists go before those of the last import: they also have the parts that are gone, and pulled ones are what
			// other machines number by.
			list.Known.clear();
			for (size_t number = 0; number < names->size(); number++)
			{
				if (const nlohmann::json& name = (*names)[number]; name.is_string())
					list.Known.emplace(static_cast<uint32_t>(number), name.get<std::string>());
			}
			for (size_t part = 0; part < list.Names.size(); part++)
			{
				const auto name = list.Known.find(list.Numbers[part]);
				if (name != list.Known.end() && name->second == list.Names[part])
					continue;
				list.Names.clear();
				list.Numbers.clear();
				break;
			}
		}

		const bool isBefore = !m_Origin.empty() && IsBefore(sources.Generator, m_Origin);
		if (sources.Pulled && m_Listed)
		{
			m_Origin.clear(); // They are not this machine's numbers any more
		}
		else if (sources.Pulled)
		{
			// Without lists the file's order counts, on every machine.
			m_StartOverReason = "The list of its parts' names is gone from the model's .meta file";
			if (isBefore)
				m_Origin.clear();
		}
		else if (isBefore)
		{
			// The file from before the one the numbers began with is back: its order is the one everything was made with. The lists tell
			// machines that began with the other one.
			m_StartOverReason = "This file is older than the one the model's parts were numbered by";
			m_Origin.clear();
			m_Listed = true;
		}
		if (m_StartOverReason)
			m_Dropped = std::exchange(m_Last, {});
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
		for (std::string& name : names)
			name = StringUtils::MakeValidUTF8(name); // Names go into JSON files

		const PartList& last = m_Last[static_cast<size_t>(kind)];
		// The file's order no longer says what the numbers are, or would not to a machine that imported another version of it before.
		m_Listed = m_Listed || (!last.Names.empty() && last.Names != names);
		PartList& parts = m_Parts[static_cast<size_t>(kind)];
		parts = Number(last, names, kind == ModelPartKind::Node);
		m_Listed = m_Listed || !IsInFileOrder(parts.Numbers);

		if (const PartList& dropped = m_Dropped[static_cast<size_t>(kind)]; !dropped.Known.empty())
		{
			const PartList before = Number(dropped, std::move(names), kind == ModelPartKind::Node);
			for (size_t index = 0; index < parts.Numbers.size(); index++)
				m_KnownPartsChanged = m_KnownPartsChanged || (before.Numbers[index] != parts.Numbers[index] && dropped.Known.contains(before.Numbers[index]));
		}
	}

	PartNumbers::PartList PartNumbers::Number(const PartList& last, std::vector<std::string> names, bool nodes)
	{
		PartList parts;
		if (names.empty())
		{
			parts.Known = last.Known; // They may all come back
			return parts;
		}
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
			parts.Numbers = FindNumbers(names, last.Known, nodes);
		}
		for (size_t index = 0; index < names.size(); index++)
			parts.Known[parts.Numbers[index]] = names[index];
		parts.Names = std::move(names);
		return parts;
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
		if (!m_Keep || !m_Listed)
			return table;
		for (size_t index = 0; index < c_KindCount; index++)
		{
			const PartList& parts = m_Parts[index];
			if (parts.Known.empty())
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

	std::string PartNumbers::GetWarning() const
	{
		if (!m_StartOverReason || !m_KnownPartsChanged)
			return std::string();
		return fmt::format("{}, so they are numbered in the file's order again and some are others than before. That is right when you put an earlier file "
			"back. If a scene shows parts in wrong places now, bring the model's file and its .meta file back as they were", m_StartOverReason);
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
