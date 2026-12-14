#include "stpch.h"
#include "Strata/Scene/StaticGeometry.h"

#include "Strata/Core/Assert.h"
#include "Strata/Core/Log.h"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace Strata
{

	namespace
	{

		struct GathererStorage
		{
			std::atomic<bool> Open = false;
			std::mutex Mutex;
			std::vector<StaticGeometryRegistry::Entry> Entries;
		};

		GathererStorage& GetStorageUnchecked()
		{
			static GathererStorage s_Storage;
			return s_Storage;
		}

		GathererStorage& GetStorage()
		{
			GathererStorage& storage = GetStorageUnchecked();
			ST_CORE_VERIFY(storage.Open.load(std::memory_order_acquire),
				"The static geometry registry is used before Engine::RegisterBuiltinModules() registered the engine's modules");
			return storage;
		}

	}

	void StaticGeometryRegistry::BeginRegistration()
	{
		GetStorageUnchecked().Open.store(true, std::memory_order_release);
	}

	bool StaticGeometryRegistry::Register(std::string_view name, StaticGeometryGatherer gather)
	{
		if (name.empty() || !gather)
		{
			ST_CORE_ERROR("StaticGeometryRegistry::Register(): a gatherer needs a name and a function");
			return false;
		}
		GathererStorage& storage = GetStorage();
		std::scoped_lock<std::mutex> lock(storage.Mutex);
		const bool exists = std::any_of(storage.Entries.begin(), storage.Entries.end(), [name](const Entry& entry) { return entry.Name == name; });
		if (exists)
		{
			ST_CORE_ERROR("StaticGeometryRegistry::Register(): a gatherer named '{}' is registered already", name);
			return false;
		}
		storage.Entries.push_back(Entry { std::string(name), gather });
		return true;
	}

	std::vector<StaticGeometryRegistry::Entry> StaticGeometryRegistry::GetAll()
	{
		GathererStorage& storage = GetStorage();
		std::scoped_lock<std::mutex> lock(storage.Mutex);
		return storage.Entries;
	}

	void StaticGeometryRegistry::Gather(Scene& scene, const AABB& region, std::vector<StaticGeometryShape>& outShapes, std::vector<AssetHandle>& outPending)
	{
		for (const Entry& entry : GetAll())
			entry.Gather(scene, region, outShapes, outPending);
	}

}
