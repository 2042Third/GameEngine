#include "stpch.h"
#include "Strata/Renderer/TransientLights.h"

#include <algorithm>

namespace Strata
{

	namespace
	{

		std::vector<TransientLightRegistry::Entry>& GetEntries()
		{
			static std::vector<TransientLightRegistry::Entry> s_Entries;
			return s_Entries;
		}

	}

	bool TransientLightRegistry::Register(std::string name, TransientLightSource source)
	{
		if (name.empty() || !source)
			return false;
		std::vector<Entry>& entries = GetEntries();
		auto existing = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) { return entry.Name == name; });
		if (existing != entries.end())
			existing->Source = std::move(source);
		else
			entries.push_back(Entry { std::move(name), std::move(source) });
		return true;
	}

	bool TransientLightRegistry::Unregister(std::string_view name)
	{
		std::vector<Entry>& entries = GetEntries();
		auto existing = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) { return entry.Name == name; });
		if (existing == entries.end())
			return false;
		entries.erase(existing);
		return true;
	}

	const std::vector<TransientLightRegistry::Entry>& TransientLightRegistry::GetAll()
	{
		return GetEntries();
	}

	void TransientLightRegistry::Gather(const Scene& scene, std::vector<TransientLight>& outLights)
	{
		outLights.clear();
		for (const Entry& entry : GetEntries())
			entry.Source(scene, outLights);
		std::erase_if(outLights, [](const TransientLight& light) { return light.Key == 0 || light.Key >= c_KeyLimit; });
		// By key (std::sort: a stable sort allocates a buffer per call in some standard libraries, and this runs every frame).
		std::sort(outLights.begin(), outLights.end(), [](const TransientLight& a, const TransientLight& b) { return a.Key < b.Key; });
		outLights.erase(std::unique(outLights.begin(), outLights.end(), [](const TransientLight& a, const TransientLight& b) { return a.Key == b.Key; }),
			outLights.end());
	}

}
