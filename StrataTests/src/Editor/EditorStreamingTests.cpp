#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Scene/Scene.h>

#include <memory>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr uint64_t c_MiB = 1024 * 1024;

	struct StreamingHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			INFO(name, ": ", result.Error);
			REQUIRE(result.Success);
			return result.Value;
		}

		EditorCommandResult Execute(std::string_view name, const nlohmann::json& parameters)
		{
			return Commands.Execute(Context, name, parameters);
		}

		void Frame()
		{
			Context.Update(Timestep(1.0f / 60.0f));
		}
	};

	nlohmann::json Budget(uint64_t bytes)
	{
		return bytes == AssetResidencyBudgets::c_Unlimited ? nlohmann::json(nullptr) : nlohmann::json(bytes);
	}

	// Makes an asset manager the active one while it lives, and the previous one again afterwards.
	class ScopedActiveManager
	{
	public:
		explicit ScopedActiveManager(const Ref<AssetManagerBase>& manager)
			: m_Previous(AssetManager::GetActive())
		{
			AssetManager::SetActive(manager);
		}

		~ScopedActiveManager()
		{
			AssetManager::SetActive(m_Previous);
		}

		ScopedActiveManager(const ScopedActiveManager&) = delete;
		ScopedActiveManager& operator=(const ScopedActiveManager&) = delete;
	private:
		Ref<AssetManagerBase> m_Previous;
	};

}

TEST_SUITE("Editor.Streaming")
{
	TEST_CASE("asset.stats reports the asset manager's statistics, and lists its assets on request")
	{
		StreamingHarness harness;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("EditorStreamingStats");
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
		const std::string red = harness.Run("material.create", { { "path", "Materials/Red.stmat" },
			{ "properties", { { "BaseColor", { 1, 0, 0, 1 } } } } })["asset"].get<std::string>();
		const std::string blue = harness.Run("material.create", { { "path", "Materials/Blue.stmat" },
			{ "properties", { { "BaseColor", { 0, 0, 1, 1 } } } } })["asset"].get<std::string>();
		const AssetHandle redHandle = *UUIDFromJson(red);
		const AssetHandle blueHandle = *UUIDFromJson(blue);
		REQUIRE(AssetManager::LoadAssetSync<Material>(redHandle));
		REQUIRE(AssetManager::LoadAssetSync<Material>(blueHandle));
		harness.Frame();
		AssetManager::GetAsset<Material>(blueHandle); // Used most recently
		harness.Frame();

		const AssetManagerStats stats = AssetManager::GetActive()->GetStats();
		const nlohmann::json totals = harness.Run("asset.stats");
		CHECK_FALSE(totals.contains("assets"));
		CHECK(totals["frame"] == stats.Frame);
		CHECK(totals["registered"] == stats.RegisteredAssets);
		CHECK(totals["loaded"] == stats.LoadedAssets);
		CHECK(totals["loading"] == stats.LoadingAssets);
		CHECK(totals["failed"] == stats.FailedAssets);
		CHECK(totals["pinned"] == stats.PinnedAssets);
		CHECK(totals["loadedBytes"] == stats.LoadedMemory);
		CHECK(totals["loadsCompleted"] == stats.TotalLoadsCompleted);
		CHECK(totals["pools"]["cpu"]["residentBytes"] == stats.Resident.Cpu);
		CHECK(totals["pools"]["gpuTextures"]["residentBytes"] == stats.Resident.GpuTextures);
		CHECK(totals["pools"]["gpuBuffers"]["residentBytes"] == stats.Resident.GpuBuffers);
		CHECK(totals["pools"]["cpu"]["budgetBytes"] == Budget(stats.Budgets.Cpu));
		CHECK(totals["pools"]["gpuTextures"]["budgetBytes"] == Budget(stats.Budgets.GpuTextures));
		CHECK(totals["streaming"]["queued"] == nlohmann::json { { "high", 0 }, { "normal", 0 }, { "low", 0 } });
		CHECK(totals["streaming"]["inFlightBytes"] == stats.InFlightBytes);
		CHECK(totals["streaming"]["inFlightBudgetBytes"] == stats.Budgets.InFlightBytes);
		CHECK(totals["finalization"]["uploadBudgetBytesPerFrame"] == stats.Budgets.UploadBytesPerFrame);
		CHECK(totals["finalization"]["stagingBudgetBytes"] == stats.Budgets.StagingBytes);
		CHECK(totals["finalization"]["uploadBudgetMsPerFrame"].get<double>() == doctest::Approx(stats.Budgets.UploadMsPerFrame));
		CHECK(totals["finalization"]["uploadMsLastFrame"].get<double>() == doctest::Approx(stats.UploadMsLastFrame));
		CHECK(totals["finalization"]["windowFrames"] == AssetManagerBase::c_StatsWindowFrames);
		CHECK(totals["evictions"] == stats.Evictions);
		CHECK(totals["evictionChecks"] == stats.EvictionChecks);
		CHECK(totals["cancellations"] == stats.Cancellations);
		CHECK(totals["stagingReleases"] == stats.StagingReleases);
		CHECK(totals["prefetch"]["started"] == stats.DependencyPrefetches);
		CHECK(totals["prefetch"]["dropped"] == stats.DependencyPrefetchesDropped);
		CHECK(totals["mipStreaming"]["partialLoads"] == stats.PartialLoads);
		CHECK(totals["mipStreaming"]["rangeReads"] == stats.RangeReads);
		CHECK(totals["mipStreaming"]["rangeReadsCompleted"] == stats.RangeReadsCompleted);
		CHECK(totals["mipStreaming"]["levelsRaised"] == stats.Detail.LevelsRaised);
		CHECK(totals["mipStreaming"]["levelsDropped"] == stats.Detail.LevelsDropped);
		CHECK(totals["mipStreaming"]["levelsDroppedForBudget"] == stats.Detail.LevelsDroppedForBudget);
		CHECK(totals["mipStreaming"]["bytesStreamed"] == stats.Detail.BytesStreamed);
		CHECK(totals["mipStreaming"]["bytesStreamedLastFrame"] == stats.Detail.BytesStreamedLastFrame);
		CHECK(totals["mipStreaming"]["assetsBelowWanted"] == stats.Detail.AssetsBelowWanted);
		CHECK(totals["mipStreaming"]["levelReads"] == stats.Detail.Reads);
		CHECK(totals["mipStreaming"]["levelChanges"] == stats.Detail.Changes);

		// The list: by memory (the default) or by last use, limited.
		const nlohmann::json listed = harness.Run("asset.stats", { { "assets", true } });
		CHECK(listed["assetCount"] == listed["assets"].size());
		bool foundRed = false;
		for (const nlohmann::json& asset : listed["assets"])
		{
			if (asset["handle"] != red)
				continue;
			foundRed = true;
			CHECK(asset["path"] == "Materials/Red.stmat");
			CHECK(asset["type"] == "Material");
			CHECK(asset["state"] == "Ready");
			CHECK(asset["cpuBytes"] == sizeof(Material));
			CHECK(asset["gpuBytes"] == 0);
			CHECK(asset["pins"] == 0);
			CHECK(asset["memoryAsset"] == false);
			CHECK(asset["builtin"] == false);
		}
		CHECK(foundRed);
		for (size_t index = 1; index < listed["assets"].size(); index++)
		{
			const nlohmann::json& previous = listed["assets"][index - 1];
			const nlohmann::json& current = listed["assets"][index];
			const auto bytes = [](const nlohmann::json& asset) { return asset["cpuBytes"].get<uint64_t>() + asset["gpuBytes"].get<uint64_t>(); };
			CHECK(bytes(previous) >= bytes(current));
		}
		const nlohmann::json recent = harness.Run("asset.stats", { { "assets", true }, { "sort", "lastUsed" }, { "limit", 1 } });
		REQUIRE(recent["assets"].size() == 1);
		CHECK(recent["assets"][0]["handle"] == blue);
		CHECK(recent["assetCount"] == listed["assetCount"]);

		CHECK(harness.Execute("asset.stats", { { "sort", "size" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Execute("asset.stats", { { "limit", 0 } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Execute("asset.stats", { { "assets", "yes" } }).ErrorKind == EditorCommandError::InvalidParameters);

		// editor.status carries the same totals.
		const nlohmann::json status = harness.Run("editor.status", { { "sections", { "assets" } } });
		REQUIRE(status.contains("assets"));
		CHECK(status["assets"]["registered"] == stats.RegisteredAssets);
		CHECK(status["assets"]["pools"]["cpu"]["residentBytes"] == AssetManager::GetActive()->GetStats().Resident.Cpu);
	}

	TEST_CASE("asset.stats lists the mip levels of assets kept partly resident")
	{
		StreamingHarness harness;
		ScopedFakeLoader loader;
		Ref<FakeAssetManager> manager = CreateRef<FakeAssetManager>();
		const AssetHandle streaming = manager->Add(0x75001, MakeUsage(0, 3 << 20));
		const AssetHandle whole = manager->Add(0x75002, MakeUsage(0, 1 << 20));
		manager->RequestLoad(streaming);
		manager->RequestLoad(whole);
		REQUIRE(manager->WaitForPendingLoads());
		manager->Update();
		const Ref<FakeSizedAsset> streamed = std::dynamic_pointer_cast<FakeSizedAsset>(manager->PeekLoadedAsset(streaming));
		REQUIRE(streamed);
		// Level 4 of 12 resident (holding 3 MiB), level 2 wanted: two levels short.
		streamed->SetDetailLevels(AssetDetailLevels { 4, 2, 12, 3 << 20 });
		const ScopedActiveManager active(manager);

		const nlohmann::json listed = harness.Run("asset.stats", { { "assets", true } });
		bool foundStreaming = false;
		bool foundWhole = false;
		for (const nlohmann::json& asset : listed["assets"])
		{
			if (asset["handle"] == UUIDToJson(streaming))
			{
				foundStreaming = true;
				CHECK(asset["residentMip"] == 4);
				CHECK(asset["wantedMip"] == 2);
				CHECK(asset["mipCount"] == 12);
				CHECK(asset["residentBytes"] == 3 << 20);
			}
			else if (asset["handle"] == UUIDToJson(whole))
			{
				// Assets that do not report levels have no mip fields.
				foundWhole = true;
				CHECK_FALSE(asset.contains("residentMip"));
				CHECK_FALSE(asset.contains("wantedMip"));
				CHECK_FALSE(asset.contains("residentBytes"));
			}
		}
		CHECK(foundStreaming);
		CHECK(foundWhole);
	}

	TEST_CASE("asset.setBudget changes the budgets, rejects values that are not positive, and resets them")
	{
		StreamingHarness harness;
		// Budgets belong to the open project's asset manager: without a project there is nothing to change.
		const AssetResidencyBudgets builtinBudgets = AssetManager::GetActive()->GetResidencyBudgets();
		const EditorCommandResult withoutProject = harness.Execute("asset.setBudget", { { "gpuTexturesMB", 64 } });
		CHECK_FALSE(withoutProject.Success);
		CHECK(withoutProject.ErrorKind == EditorCommandError::Failed);
		CHECK(AssetManager::GetActive()->GetResidencyBudgets().GpuTextures == builtinBudgets.GpuTextures);

		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("EditorStreamingBudget");
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
		const Ref<AssetManagerBase> manager = AssetManager::GetActive();
		REQUIRE(manager.get() == harness.Context.GetAssetManager());
		const AssetResidencyBudgets defaults = AssetManagerBase::GetDefaultResidencyBudgets();

		const nlohmann::json set = harness.Run("asset.setBudget", { { "gpuTexturesMB", 64 }, { "gpuBuffersMB", 16 }, { "cpuMB", 0.5 }, { "inFlightMB", 32 },
			{ "uploadMBPerFrame", 8 }, { "finalizeMsPerFrame", 2.5 }, { "uploadMsPerFrame", 1.5 }, { "stagingMB", 24 } });
		AssetResidencyBudgets budgets = manager->GetResidencyBudgets();
		CHECK(budgets.GpuTextures == 64 * c_MiB);
		CHECK(budgets.GpuBuffers == 16 * c_MiB);
		CHECK(budgets.Cpu == c_MiB / 2);
		CHECK(budgets.InFlightBytes == 32 * c_MiB);
		CHECK(budgets.UploadBytesPerFrame == 8 * c_MiB);
		CHECK(budgets.FinalizeMsPerFrame == doctest::Approx(2.5f));
		CHECK(budgets.UploadMsPerFrame == doctest::Approx(1.5f));
		CHECK(budgets.StagingBytes == 24 * c_MiB);
		CHECK(set["budgets"]["gpuTexturesBytes"] == 64 * c_MiB);
		CHECK(set["budgets"]["cpuBytes"] == c_MiB / 2);
		CHECK(set["budgets"]["finalizeMsPerFrame"].get<double>() == doctest::Approx(2.5));
		CHECK(set["budgets"]["uploadMsPerFrame"].get<double>() == doctest::Approx(1.5));
		CHECK(harness.Run("asset.stats")["finalization"]["uploadBudgetMsPerFrame"].get<double>() == doctest::Approx(1.5));
		CHECK(set["budgets"]["stagingBytes"] == 24 * c_MiB);
		CHECK(harness.Run("asset.stats")["pools"]["gpuTextures"]["budgetBytes"] == 64 * c_MiB);
		CHECK(harness.Run("asset.stats")["finalization"]["stagingBudgetBytes"] == 24 * c_MiB);
		// The memory imports may take together (EditorAssetManager::SetImportMemoryBudget), reported with their estimates.
		CHECK(set["budgets"]["importBytes"] == EditorAssetManager::GetDefaultImportMemoryBudget());
		const nlohmann::json importSet = harness.Run("asset.setBudget", { { "importMB", 512 } });
		CHECK(importSet["budgets"]["importBytes"] == 512 * c_MiB);
		CHECK(harness.Context.GetAssetManager()->GetImportMemoryStats().Budget == 512 * c_MiB);
		CHECK(harness.Run("asset.stats")["importMemoryMB"]["budget"].get<double>() == doctest::Approx(512.0));
		CHECK(harness.Run("editor.status", { { "sections", { "assets" } } })["assets"]["importMemoryMB"]["budget"].get<double>() == doctest::Approx(512.0));
		CHECK_FALSE(harness.Execute("asset.setBudget", { { "importMB", 0 } }).Success);

		// Values that are not positive numbers change nothing.
		for (const nlohmann::json& parameters : { nlohmann::json { { "gpuTexturesMB", 0 } }, nlohmann::json { { "cpuMB", -1 } },
				 nlohmann::json { { "finalizeMsPerFrame", 0.0 } }, nlohmann::json { { "uploadMsPerFrame", -1.0 } }, nlohmann::json { { "inFlightMB", "lots" } }, nlohmann::json { { "uploadMBPerFrame", 1e300 } },
				 nlohmann::json { { "stagingMB", -2 } }, nlohmann::json { { "gpuTexturesMB", 128 }, { "gpuBuffersMB", 0 } } })
		{
			CAPTURE(parameters.dump());
			CHECK(harness.Execute("asset.setBudget", parameters).ErrorKind == EditorCommandError::InvalidParameters);
			CHECK(manager->GetResidencyBudgets().GpuTextures == 64 * c_MiB);
		}

		// Only what is given changes; reset starts from the defaults.
		harness.Run("asset.setBudget", { { "cpuMB", 2 } });
		CHECK(manager->GetResidencyBudgets().GpuTextures == 64 * c_MiB);
		CHECK(manager->GetResidencyBudgets().Cpu == 2 * c_MiB);
		const nlohmann::json reset = harness.Run("asset.setBudget", { { "reset", true }, { "uploadMBPerFrame", 4 } });
		CHECK(reset["budgets"]["importBytes"] == EditorAssetManager::GetDefaultImportMemoryBudget());
		budgets = manager->GetResidencyBudgets();
		CHECK(budgets.GpuTextures == defaults.GpuTextures);
		CHECK(budgets.Cpu == defaults.Cpu);
		CHECK(budgets.UploadBytesPerFrame == 4 * c_MiB);
		CHECK(budgets.StagingBytes == defaults.StagingBytes);
		CHECK(reset["budgets"]["cpuBytes"] == Budget(defaults.Cpu));

		// They last as long as the project: the built-in assets' manager, active again once it closes, kept its own.
		harness.Context.CloseProject();
		CHECK(AssetManager::GetActive()->GetResidencyBudgets().UploadBytesPerFrame == builtinBudgets.UploadBytesPerFrame);
	}

	TEST_CASE("Opening another scene releases the assets only the previous scene used")
	{
		StreamingHarness harness;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("EditorStreamingSwitch");
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
		const AssetHandle first = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/First.stmat" } })["asset"]);
		const AssetHandle shared = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/Shared.stmat" } })["asset"]);
		const AssetHandle second = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/Second.stmat" } })["asset"]);
		const AssetHandle unseen = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/Unseen.stmat" } })["asset"]);
		harness.Run("scene.saveAs", { { "path", "Scenes/First.stscene" } });
		harness.Run("scene.new");
		// The second scene uses a material nothing requests in its first frames (out of view): its load brings it in.
		harness.Run("entity.create", { { "name", "Behind" }, { "components", { { "MeshRenderer", { { "Material", UUIDToJson(unseen) } } } } } });
		harness.Run("scene.saveAs", { { "path", "Scenes/Second.stscene" } });
		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.open", { { "scene", "Scenes/First.stscene" } });

		// What draws the scene requests its assets every frame (here: the test, as no viewport renders).
		const auto frame = [&harness](std::initializer_list<AssetHandle> used)
		{
			for (AssetHandle handle : used)
				AssetManager::GetActive()->GetAsset(handle);
			harness.Frame();
		};
		for (int warmup = 0; warmup < 3; warmup++)
			frame({ first, shared });
		REQUIRE(AssetManager::GetAssetState(first) == AssetState::Ready);
		REQUIRE(AssetManager::GetAssetState(shared) == AssetState::Ready);
		// The shared material's object must survive the switch, not be evicted and loaded again.
		const std::weak_ptr<Asset> sharedObject = AssetManager::GetActive()->GetAsset(shared);
		REQUIRE_FALSE(sharedObject.expired());
		const uint64_t evictionsBefore = AssetManager::GetActive()->GetStats().Evictions;

		Tests::RunCommandToCompletion(harness.Context, harness.Commands, "scene.open", { { "scene", "Scenes/Second.stscene" } });
		for (uint32_t switched = 0; switched < AssetResidency::c_SceneSwitchTrimFrames + 1; switched++)
		{
			frame({ shared, second });
			CAPTURE(switched);
			CHECK(AssetManager::GetAssetState(shared) == AssetState::Ready);
			CHECK_FALSE(sharedObject.expired());
		}
		CHECK(AssetManager::GetAssetState(first) == AssetState::Unloaded);
		CHECK(AssetManager::GetAssetState(second) == AssetState::Ready);
		CHECK(AssetManager::GetActive()->GetAsset(shared) == sharedObject.lock());
		CHECK(harness.Run("asset.stats")["evictions"].get<uint64_t>() > evictionsBefore);
		// What the scene's load brought in stays, drawn yet or not: the trim takes what only the previous scene used.
		CHECK(AssetManager::GetAssetState(unseen) == AssetState::Ready);
	}

	TEST_CASE("A scene switch while playing releases the assets only the previous scene used, like the exported game")
	{
		StreamingHarness harness;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("EditorStreamingPlaySwitch");
		harness.Run("project.create", { { "directory", FileSystem::ToUTF8(directory / "Game") }, { "name", "Game" } });
		const AssetHandle first = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/First.stmat" } })["asset"]);
		const AssetHandle shared = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/Shared.stmat" } })["asset"]);
		const AssetHandle second = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/Second.stmat" } })["asset"]);
		const AssetHandle unseen = *UUIDFromJson(harness.Run("material.create", { { "path", "Materials/Unseen.stmat" } })["asset"]);
		// The second scene uses a material nothing requests in its first frames (out of view): its load brings it in.
		harness.Run("entity.create", { { "name", "Behind" }, { "components", { { "MeshRenderer", { { "Material", UUIDToJson(unseen) } } } } } });
		const AssetHandle secondScene = *UUIDFromJson(harness.Run("scene.saveAs", { { "path", "Scenes/Second.stscene" } })["scene"]);
		harness.Run("scene.new");
		harness.Run("scene.saveAs", { { "path", "Scenes/First.stscene" } });
		harness.Run("play.start");

		const auto frame = [&harness](std::initializer_list<AssetHandle> used)
		{
			for (AssetHandle handle : used)
				AssetManager::GetActive()->GetAsset(handle);
			harness.Frame();
		};
		for (int warmup = 0; warmup < 3; warmup++)
			frame({ first, shared });
		REQUIRE(AssetManager::GetAssetState(first) == AssetState::Ready);
		REQUIRE(AssetManager::GetAssetState(shared) == AssetState::Ready);
		const std::weak_ptr<Asset> sharedObject = AssetManager::GetActive()->GetAsset(shared);
		REQUIRE_FALSE(sharedObject.expired());

		// The game asks for the other scene (scripts: Game::LoadScene); the editor loads it while the game goes on, and switches
		// between frames once it is in.
		const Ref<Scene> previous = harness.Context.GetActiveScene();
		previous->RequestSceneLoad(secondScene);
		for (int loading = 0; loading < 120 && harness.Context.GetActiveScene() == previous; loading++)
			frame({ first, shared });
		REQUIRE(harness.Context.IsPlaying());
		REQUIRE(harness.Context.GetActiveScene() != previous);
		for (uint32_t switched = 0; switched < AssetResidency::c_SceneSwitchTrimFrames + 1; switched++)
		{
			frame({ shared, second });
			CAPTURE(switched);
			CHECK(AssetManager::GetAssetState(shared) == AssetState::Ready);
		}
		CHECK(AssetManager::GetAssetState(first) == AssetState::Unloaded);
		CHECK(AssetManager::GetAssetState(second) == AssetState::Ready);
		CHECK(AssetManager::GetActive()->GetAsset(shared) == sharedObject.lock());
		// What the scene's load brought in stays, drawn yet or not: the trim takes what only the previous scene used.
		CHECK(AssetManager::GetAssetState(unseen) == AssetState::Ready);
		harness.Run("play.stop");
	}
}
