#include "Editor/CommandUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Reflection/PropertyJson.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	using namespace CommandUtils;

	namespace
	{

		constexpr double c_BytesPerMB = 1024.0 * 1024.0;
		constexpr int64_t c_DefaultAssetRows = 100;
		constexpr int64_t c_MaxAssetRows = 1'000'000;

		// Budgets in bytes; null for an unlimited one.
		nlohmann::json DescribeBudget(uint64_t bytes)
		{
			return bytes == AssetResidencyBudgets::c_Unlimited ? nlohmann::json(nullptr) : nlohmann::json(bytes);
		}

		nlohmann::json DescribeBudgets(const AssetResidencyBudgets& budgets)
		{
			return {
				{ "gpuTexturesBytes", DescribeBudget(budgets.GpuTextures) },
				{ "gpuBuffersBytes", DescribeBudget(budgets.GpuBuffers) },
				{ "cpuBytes", DescribeBudget(budgets.Cpu) },
				{ "inFlightBytes", budgets.InFlightBytes },
				{ "uploadBytesPerFrame", budgets.UploadBytesPerFrame },
				{ "finalizeMsPerFrame", budgets.FinalizeMsPerFrame },
				{ "uploadMsPerFrame", budgets.UploadMsPerFrame },
				{ "stagingBytes", budgets.StagingBytes } };
		}

		nlohmann::json DescribeResidency(const AssetResidencyInfo& asset)
		{
			nlohmann::json row = {
				{ "handle", UUIDToJson(asset.Handle) },
				{ "path", asset.Path },
				{ "name", asset.Name },
				{ "type", AssetTypeToString(asset.Type) },
				{ "state", AssetStateToString(asset.State) },
				{ "cpuBytes", asset.Usage.Cpu },
				{ "gpuBytes", asset.Usage.GetGpu() },
				{ "lastUsedFrame", asset.LastRequestedFrame },
				{ "pins", asset.PinCount },
				{ "memoryAsset", asset.IsMemoryAsset },
				{ "builtin", asset.IsBuiltin } };
			// Assets kept partly resident (textures streaming their mip levels): the finest level resident and the finest one
			// something needs (0 the finest), the levels there are and what the resident ones hold.
			if (asset.Detail)
			{
				row["residentMip"] = asset.Detail->Resident;
				row["wantedMip"] = asset.Detail->Wanted;
				row["mipCount"] = asset.Detail->Count;
				row["residentBytes"] = asset.Detail->ResidentBytes;
			}
			return row;
		}

		// A budget parameter (megabytes or milliseconds); nullopt when absent. Values that are not numbers greater than 0, or
		// that exceed `maximum`, are errors.
		std::optional<double> ReadPositive(const nlohmann::json& parameters, const char* name, double maximum, CommandArguments& arguments)
		{
			auto it = parameters.find(name);
			if (it == parameters.end() || it->is_null())
				return std::nullopt;
			if (!it->is_number())
			{
				arguments.SetError(fmt::format("Parameter '{}' must be a number", name));
				return std::nullopt;
			}
			const double value = it->get<double>();
			if (!std::isfinite(value) || value <= 0.0 || value > maximum)
			{
				arguments.SetError(fmt::format("Parameter '{}' must be greater than 0 and at most {}", name, maximum));
				return std::nullopt;
			}
			return value;
		}

	}

	namespace CommandUtils
	{

		nlohmann::json DescribeImportMemory(const ImportMemoryStats& stats)
		{
			const auto toMB = [](uint64_t bytes) { return static_cast<double>(bytes) / c_BytesPerMB; };
			return { { "admitted", toMB(stats.Admitted) }, { "budget", toMB(stats.Budget) }, { "queued", toMB(stats.Queued) } };
		}

		nlohmann::json DescribeAssetStats(const AssetManagerStats& stats)
		{
			nlohmann::json pools = nlohmann::json::object();
			for (AssetMemoryPool pool : c_AssetMemoryPools)
			{
				const char* name = pool == AssetMemoryPool::Cpu ? "cpu" : (pool == AssetMemoryPool::GpuTextures ? "gpuTextures" : "gpuBuffers");
				pools[name] = { { "residentBytes", GetPoolBytes(stats.Resident, pool) }, { "budgetBytes", DescribeBudget(stats.Budgets.GetPoolBudget(pool)) } };
			}
			return {
				{ "frame", stats.Frame },
				{ "registered", stats.RegisteredAssets },
				{ "loaded", stats.LoadedAssets },
				{ "loading", stats.LoadingAssets },
				{ "failed", stats.FailedAssets },
				{ "pinned", stats.PinnedAssets },
				{ "loadsCompleted", stats.TotalLoadsCompleted },
				{ "loadedBytes", stats.LoadedMemory },
				{ "pools", std::move(pools) },
				{ "streaming", {
					{ "queued", { { "high", stats.QueuedLoads[0] }, { "normal", stats.QueuedLoads[1] }, { "low", stats.QueuedLoads[2] } } },
					{ "inFlightLoads", stats.InFlightLoads },
					{ "outstandingReads", stats.OutstandingReads },
					{ "inFlightBytes", stats.InFlightBytes },
					{ "inFlightBytesHighWater", stats.InFlightBytesHighWater },
					{ "inFlightBudgetBytes", stats.Budgets.InFlightBytes } } },
				{ "finalization", {
					{ "uploadedBytesLastFrame", stats.UploadedBytesLastFrame },
					{ "uploadedBytesWindowMax", stats.UploadedBytesWindowMax },
					{ "uploadBudgetBytesPerFrame", stats.Budgets.UploadBytesPerFrame },
					{ "finalizeMsLastFrame", stats.FinalizeMsLastFrame },
					{ "finalizeMsWindowMax", stats.FinalizeMsWindowMax },
					{ "finalizeBudgetMsPerFrame", stats.Budgets.FinalizeMsPerFrame },
					{ "uploadMsLastFrame", stats.UploadMsLastFrame },
					{ "uploadMsWindowMax", stats.UploadMsWindowMax },
					{ "uploadBudgetMsPerFrame", stats.Budgets.UploadMsPerFrame },
					{ "stagingBudgetBytes", stats.Budgets.StagingBytes },
					{ "windowFrames", AssetManagerBase::c_StatsWindowFrames } } },
				{ "evictions", stats.Evictions },
				{ "evictionChecks", stats.EvictionChecks },
				{ "cancellations", stats.Cancellations },
				{ "stagingReleases", stats.StagingReleases },
				{ "prefetch", {
					{ "started", stats.DependencyPrefetches },
					{ "dropped", stats.DependencyPrefetchesDropped } } },
				{ "mipStreaming", {
					{ "partialLoads", stats.PartialLoads },
					{ "rangeReads", stats.RangeReads },
					{ "rangeReadsCompleted", stats.RangeReadsCompleted },
					{ "levelsRaised", stats.Detail.LevelsRaised },
					{ "levelsDropped", stats.Detail.LevelsDropped },
					{ "levelsDroppedForBudget", stats.Detail.LevelsDroppedForBudget },
					{ "bytesStreamed", stats.Detail.BytesStreamed },
					{ "bytesStreamedLastFrame", stats.Detail.BytesStreamedLastFrame },
					{ "assetsBelowWanted", stats.Detail.AssetsBelowWanted },
					{ "levelReads", stats.Detail.Reads },
					{ "levelChanges", stats.Detail.Changes } } } };
		}

	}

	void RegisterStreamingCommands(EditorCommandRegistry& registry)
	{
		registry.Register({ "asset.stats",
			"Asset memory and streaming: resident bytes and budget per pool (cpu, gpuTextures, gpuBuffers; null budget = unlimited), "
			"load counts, the streaming queue (queued loads per priority, loads and bytes in flight), finalization (GPU bytes uploaded and "
			"main-thread milliseconds, and of those the milliseconds of the upload steps, last frame and maximum of recent frames, with their budgets and the staging budget), evictions (and how "
			"many resident assets eviction looked at), cancellations, staging releases and dependency prefetches (prefetch: loads of what "
			"assets reference started when their reads completed, and those dropped on arrival for lack of room in the budgets) and mip "
			"streaming (mipStreaming: loads of only a texture's header and smallest levels, reads of further levels queued and completed, "
			"levels raised and dropped (and of those dropped, the levels a budget took: its pressure, or room for detail a view needs more), bytes read for them in all and in the last frame, textures below the level their views need, and "
			"textures reading or changing levels now), and importMemoryMB (the imports' memory estimates: admitted, budget, queued). With assets: true it also lists the assets that are resident, loading, failed or "
			"pinned, with their memory, state, last use and pins (builtin: true for the engine's built-in assets, whose memory the totals "
			"and budgets leave out); streaming textures add residentMip (the finest mip level resident, 0 "
			"the full resolution), wantedMip (the finest level their views need), mipCount and residentBytes (what the resident levels hold). "
			"geometryPool is the renderer's pool of every mesh's GPU geometry (usedMB, capacityMB, allocations, fragmentation of its free space, "
			"moves and growths so far; null without a GPU): meshes count their ranges of it as gpuBuffers.",
			ObjectSchema({
				{ "assets", BoolSchema("Also list the assets (default false)") },
				{ "limit", IntegerSchema("At most this many assets in the list (default 100)", 1, c_MaxAssetRows) },
				{ "sort", { { "type", "string" }, { "enum", { "bytes", "lastUsed" } },
					{ "description", "Order of the list: \"bytes\" (most memory first, the default) or \"lastUsed\" (most recently used first)" } } } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				const bool listAssets = arguments.GetBool("assets", false);
				const int64_t limit = arguments.GetInt("limit", c_DefaultAssetRows, 1, c_MaxAssetRows);
				const std::string sort = arguments.GetString("sort", "bytes");
				if (arguments.IsValid() && sort != "bytes" && sort != "lastUsed")
					arguments.SetError("Parameter 'sort' must be \"bytes\" or \"lastUsed\"");
				if (!arguments.IsValid())
					return arguments.Fail();

				const Ref<AssetManagerBase>& manager = AssetManager::GetActive();
				if (!manager)
					return EditorCommandResult::Fail("No asset manager is active");
				nlohmann::json result = DescribeAssetStats(manager->GetStats());
				result["geometryPool"] = DescribeGeometryPool();
				if (EditorAssetManager* project = context.GetAssetManager(); project && project == manager.get())
					result["importMemoryMB"] = CommandUtils::DescribeImportMemory(project->GetImportMemoryStats());
				if (!listAssets)
					return EditorCommandResult::Ok(std::move(result));

				std::vector<AssetResidencyInfo> assets = manager->GetResidencyInfo();
				std::sort(assets.begin(), assets.end(), [&sort](const AssetResidencyInfo& a, const AssetResidencyInfo& b)
				{
					const uint64_t aKey = sort == "bytes" ? a.Usage.GetTotal() : a.LastRequestedFrame;
					const uint64_t bKey = sort == "bytes" ? b.Usage.GetTotal() : b.LastRequestedFrame;
					return aKey != bKey ? aKey > bKey : a.Handle < b.Handle;
				});
				nlohmann::json rows = nlohmann::json::array();
				for (size_t index = 0; index < assets.size() && index < static_cast<size_t>(limit); index++)
					rows.push_back(DescribeResidency(assets[index]));
				result["assetCount"] = assets.size();
				result["assets"] = std::move(rows);
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Query, EditorCommandResults::Session });

		registry.Register({ "asset.setBudget",
			"Sets the asset streaming budgets of the open project's asset manager (until the project closes; not undoable; fails without a "
			"project): resident memory per pool in megabytes (1 MB = 1048576 bytes; assets over budget are evicted, least recently used first), "
			"the megabytes of loads in flight, the GPU megabytes uploaded per frame, the main-thread milliseconds finalization may take per frame, "
			"the milliseconds its upload steps may take (writing staging memory; steps are sized to fit) and the staging megabytes texture and mesh uploads may hold (sustained uploads reach at most half of the staging per frame, so "
			"raise both for a loading screen), and the megabytes imports may take together (importMB: their memory estimates; default a quarter "
			"of physical memory, 1-4 GB). Values must be greater than 0; reset: true starts from the defaults (derived from the "
			"GPU). Returns the budgets in effect (bytes, null = unlimited).",
			ObjectSchema({
				{ "gpuTexturesMB", { { "type", "number" }, { "exclusiveMinimum", 0 }, { "description", "Resident GPU texture memory, in MB" } } },
				{ "gpuBuffersMB", { { "type", "number" }, { "exclusiveMinimum", 0 }, { "description", "Resident GPU buffer (mesh) memory, in MB" } } },
				{ "cpuMB", { { "type", "number" }, { "exclusiveMinimum", 0 }, { "description", "Resident CPU memory of asset data, in MB" } } },
				{ "inFlightMB", { { "type", "number" }, { "exclusiveMinimum", 0 },
					{ "description", "Stored bytes of loads being read, decoded or waiting to be finalized, in MB" } } },
				{ "uploadMBPerFrame", { { "type", "number" }, { "exclusiveMinimum", 0 }, { "description", "GPU bytes finalization uploads per frame, in MB" } } },
				{ "finalizeMsPerFrame", { { "type", "number" }, { "exclusiveMinimum", 0 },
					{ "description", "Main-thread milliseconds finalization may take per frame" } } },
				{ "uploadMsPerFrame", { { "type", "number" }, { "exclusiveMinimum", 0 },
					{ "description", "Main-thread milliseconds the upload steps of a frame may take (writing staging memory, recording copies)" } } },
				{ "stagingMB", { { "type", "number" }, { "exclusiveMinimum", 0 },
					{ "description", "Staging memory texture and mesh uploads may hold, in flight and idle, in MB" } } },
				{ "importMB", { { "type", "number" }, { "exclusiveMinimum", 0 },
					{ "description", "Memory imports may take together by their estimates, in MB: an import that does not fit beside those that run waits "
						"for them (one runs alone even when it exceeds it)" } } },
				{ "reset", BoolSchema("Start from the default budgets before applying the given values (default false)") } }),
			[](EditorContext& context, const nlohmann::json& parameters)
			{
				CommandArguments arguments(parameters);
				// Megabytes whose byte count still fits (with room to spare) in 64 bits, and up to a minute per frame.
				constexpr double c_MaxMB = 1.0e12;
				constexpr double c_MaxMs = 60000.0;
				const bool reset = arguments.GetBool("reset", false);
				const std::optional<double> gpuTextures = ReadPositive(parameters, "gpuTexturesMB", c_MaxMB, arguments);
				const std::optional<double> gpuBuffers = ReadPositive(parameters, "gpuBuffersMB", c_MaxMB, arguments);
				const std::optional<double> cpu = ReadPositive(parameters, "cpuMB", c_MaxMB, arguments);
				const std::optional<double> inFlight = ReadPositive(parameters, "inFlightMB", c_MaxMB, arguments);
				const std::optional<double> upload = ReadPositive(parameters, "uploadMBPerFrame", c_MaxMB, arguments);
				const std::optional<double> finalizeMs = ReadPositive(parameters, "finalizeMsPerFrame", c_MaxMs, arguments);
				const std::optional<double> uploadMs = ReadPositive(parameters, "uploadMsPerFrame", c_MaxMs, arguments);
				const std::optional<double> staging = ReadPositive(parameters, "stagingMB", c_MaxMB, arguments);
				const std::optional<double> import = ReadPositive(parameters, "importMB", c_MaxMB, arguments);
				if (!arguments.IsValid())
					return arguments.Fail();

				// Budgets belong to the project's manager: the built-in assets' manager, active without a project, holds memory
				// assets only, which are never evicted.
				EditorAssetManager* manager = context.GetAssetManager();
				if (!manager)
					return EditorCommandResult::Fail("No project is open: asset budgets apply to the open project's asset manager");

				const auto toBytes = [](double megabytes) { return static_cast<uint64_t>(std::llround(megabytes * c_BytesPerMB)); };
				AssetResidencyBudgets budgets = reset ? AssetManagerBase::GetDefaultResidencyBudgets() : manager->GetResidencyBudgets();
				if (gpuTextures)
					budgets.GpuTextures = toBytes(*gpuTextures);
				if (gpuBuffers)
					budgets.GpuBuffers = toBytes(*gpuBuffers);
				if (cpu)
					budgets.Cpu = toBytes(*cpu);
				if (inFlight)
					budgets.InFlightBytes = toBytes(*inFlight);
				if (upload)
					budgets.UploadBytesPerFrame = toBytes(*upload);
				if (finalizeMs)
					budgets.FinalizeMsPerFrame = static_cast<float>(*finalizeMs);
				if (uploadMs)
					budgets.UploadMsPerFrame = static_cast<float>(*uploadMs);
				if (staging)
					budgets.StagingBytes = toBytes(*staging);
				manager->SetResidencyBudgets(budgets);
				if (reset)
					manager->SetImportMemoryBudget(EditorAssetManager::GetDefaultImportMemoryBudget());
				if (import)
					manager->SetImportMemoryBudget(toBytes(*import));
				nlohmann::json described = DescribeBudgets(manager->GetResidencyBudgets());
				described["importBytes"] = manager->GetImportMemoryStats().Budget;
				return EditorCommandResult::Ok({ { "budgets", std::move(described) } });
			}, EditorCommandKind::Session });
	}

}
