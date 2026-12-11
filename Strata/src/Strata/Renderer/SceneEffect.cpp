#include "stpch.h"
#include "Strata/Renderer/SceneEffect.h"

#include <algorithm>

namespace Strata
{

	namespace
	{

		std::vector<SceneEffectRegistry::Entry>& GetEntries()
		{
			static std::vector<SceneEffectRegistry::Entry> s_Entries;
			return s_Entries;
		}

	}

	SceneEffectStats& SceneEffectStats::operator+=(const SceneEffectStats& other)
	{
		Instances += other.Instances;
		DrawnInstances += other.DrawnInstances;
		SimulatedSteps += other.SimulatedSteps;
		AliveParticles += other.AliveParticles;
		DrawnParticles += other.DrawnParticles;
		CulledParticles += other.CulledParticles;
		PendingAssets += other.PendingAssets;
		UploadedBytes += other.UploadedBytes;
		return *this;
	}

	bool SceneEffectRegistry::Register(std::string name, SceneEffectFactory factory)
	{
		if (name.empty() || !factory)
			return false;
		std::vector<Entry>& entries = GetEntries();
		auto existing = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) { return entry.Name == name; });
		if (existing != entries.end())
			existing->Factory = std::move(factory);
		else
			entries.push_back(Entry { std::move(name), std::move(factory) });
		return true;
	}

	bool SceneEffectRegistry::Unregister(std::string_view name)
	{
		std::vector<Entry>& entries = GetEntries();
		auto existing = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) { return entry.Name == name; });
		if (existing == entries.end())
			return false;
		entries.erase(existing);
		return true;
	}

	const std::vector<SceneEffectRegistry::Entry>& SceneEffectRegistry::GetAll()
	{
		return GetEntries();
	}

}
