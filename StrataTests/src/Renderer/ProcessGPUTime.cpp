#include "Renderer/ProcessGPUTime.h"

#include <algorithm>
#include <cmath>

// MinGW ships no d3dkmthk.h.
#if defined(ST_PLATFORM_WINDOWS) && __has_include(<d3dkmthk.h>)
	#define ST_TESTS_GPU_SCHEDULER_STATISTICS 1
#else
	#define ST_TESTS_GPU_SCHEDULER_STATISTICS 0
#endif

#if ST_TESTS_GPU_SCHEDULER_STATISTICS
	#include <Windows.h>
	#include <winternl.h>

	#include <d3dkmthk.h>

	#include <cstdint>
	#include <vector>
#endif

namespace Strata::Tests
{

#if ST_TESTS_GPU_SCHEDULER_STATISTICS
	namespace
	{

		// One engine of an adapter (a node to the scheduler).
		struct Engine
		{
			LUID Adapter {};
			UINT Node = 0;
		};

		std::vector<Engine> FindEngines()
		{
			std::vector<Engine> engines;
			D3DKMT_ENUMADAPTERS2 list {};
			if (!NT_SUCCESS(D3DKMTEnumAdapters2(&list)) || list.NumAdapters == 0)
				return engines;
			std::vector<D3DKMT_ADAPTERINFO> adapters(list.NumAdapters);
			list.pAdapters = adapters.data();
			if (!NT_SUCCESS(D3DKMTEnumAdapters2(&list)))
				return engines;
			adapters.resize(list.NumAdapters);
			for (const D3DKMT_ADAPTERINFO& adapter : adapters)
			{
				D3DKMT_QUERYSTATISTICS query {};
				query.Type = D3DKMT_QUERYSTATISTICS_ADAPTER;
				query.AdapterLuid = adapter.AdapterLuid;
				if (NT_SUCCESS(D3DKMTQueryStatistics(&query)))
				{
					for (UINT node = 0; node < query.QueryResult.AdapterInformation.NodeCount; node++)
						engines.push_back(Engine { adapter.AdapterLuid, node });
				}
				D3DKMT_CLOSEADAPTER close {};
				close.hAdapter = adapter.hAdapter;
				D3DKMTCloseAdapter(&close);
			}
			return engines;
		}

	}

	std::optional<double> ReadProcessGPUMilliseconds()
	{
		static const std::vector<Engine> s_Engines = FindEngines();
		std::optional<double> milliseconds;
		for (const Engine& engine : s_Engines)
		{
			D3DKMT_QUERYSTATISTICS query {};
			query.Type = D3DKMT_QUERYSTATISTICS_PROCESS_NODE;
			query.AdapterLuid = engine.Adapter;
			query.hProcess = GetCurrentProcess();
			query.QueryProcessNode.NodeId = engine.Node;
			// Refused for an adapter this process does not use.
			if (!NT_SUCCESS(D3DKMTQueryStatistics(&query)))
				continue;
			// In units of 100 ns (the header's "micro-second" is wrong: it grows by ten million a busy second).
			const LONGLONG running = query.QueryResult.ProcessNodeInformation.RunningTime.QuadPart;
			milliseconds = milliseconds.value_or(0.0) + static_cast<double>(running) / 10000.0;
		}
		return milliseconds;
	}
#else
	std::optional<double> ReadProcessGPUMilliseconds()
	{
		return std::nullopt;
	}
#endif

	double GetOwnStageMilliseconds(double stageMs, std::optional<double> usedMs)
	{
		return usedMs && *usedMs > 0.0 ? std::min(stageMs, *usedMs) : stageMs;
	}

	double JudgeStageMilliseconds(double stageMs, double limitMs, std::optional<double> usedBefore, const std::function<std::optional<double>()>& readUsed,
		const std::function<void(std::chrono::milliseconds)>& wait)
	{
		if (stageMs <= limitMs || !usedBefore)
			return stageMs;
		constexpr std::chrono::milliseconds c_FirstWait(500);
		constexpr std::chrono::milliseconds c_Wait(100);
		constexpr int c_MaxReads = 46; // Five seconds together
		constexpr double c_SameMs = 0.001; // The count is in units of 0.0001 ms
		wait(c_FirstWait);
		std::optional<double> last = readUsed();
		for (int read = 1; read < c_MaxReads && last; read++)
		{
			wait(c_Wait);
			const std::optional<double> used = readUsed();
			if (used && std::abs(*used - *last) < c_SameMs)
				return GetOwnStageMilliseconds(stageMs, *used - *usedBefore);
			last = used;
		}
		return stageMs;
	}

}
