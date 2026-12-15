#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/SaveTestUtils.h"
#include "Perf/WorldFixture.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetRegistration.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Renderer/Material.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	EditorAssetManagerSpecification MakeSpecification(const std::filesystem::path& projectDirectory, bool watchFiles = false)
	{
		EditorAssetManagerSpecification specification;
		specification.AssetDirectory = projectDirectory / "Assets";
		specification.CacheDirectory = projectDirectory / ".strata" / "Cache";
		specification.WatchFiles = watchFiles;
		return specification;
	}

	size_t CountAssetsAt(const EditorAssetManager& manager, const std::string& path)
	{
		size_t count = 0;
		for (const AssetMetadata& metadata : manager.GetAllMetadata())
			count += metadata.Path == path && !metadata.IsSubAsset() ? 1 : 0;
		return count;
	}

}

TEST_SUITE("Asset.Registration")
{
	TEST_CASE("Duplicated handles go to the file the records name, else to the shortest path")
	{
		const std::vector<AssetHandle> handles = { UUID(1), UUID(2), UUID(1), UUID::Null(), UUID(1), UUID(2) };
		const std::vector<std::string> paths = { "Copy of Brick.png", "Moss.png", "Brick.png", "New.png", "Brick (1).png", "Moss - Copy.png" };
		// Without records: the shortest path keeps the handle.
		std::vector<DuplicateHandle> duplicates = FindDuplicateHandles(handles, paths, {});
		REQUIRE(duplicates.size() == 3);
		CHECK(duplicates[0].File == 0);
		CHECK(duplicates[0].Keeper == 2);
		CHECK(duplicates[1].File == 4);
		CHECK(duplicates[2].File == 5);
		CHECK(duplicates[2].Keeper == 1);
		// The records name where a handle belongs.
		duplicates = FindDuplicateHandles(handles, paths, { { UUID(1), "Brick (1).png" } });
		REQUIRE(duplicates.size() == 3);
		CHECK(duplicates[0].File == 0);
		CHECK(duplicates[0].Keeper == 4);
		CHECK(duplicates[1].File == 2);
	}

	TEST_CASE("A slice of registration ends once its time is up, checked every so many entries, by the given clock")
	{
		uint64_t now = 0;
		AssetRegistrationOptions options;
		options.SliceMicroseconds = 1000;
		options.EntriesPerCheck = 64;
		options.Clock = [&now]() { return now += 50; };
		RegistrationSlice slice(options, false);
		uint64_t entries = 0;
		while (slice.HasTime())
			entries++;
		// The clock is read at the start and every 64 entries, 50 microseconds later each time: the 20th read is a millisecond on.
		CHECK(entries + 1 == 64 * 20);
		CHECK_FALSE(slice.HasTime());

		RegistrationSlice unlimited(options, true);
		for (int index = 0; index < 100'000; index++)
			REQUIRE(unlimited.HasTime());
	}

	TEST_CASE("A scan of 10,000 assets is inserted in slices that each keep to the slice's budget, and touches no file on the main thread")
	{
		ScopedJobSystem jobs(4, 2);
		const std::filesystem::path root = CreateTemporaryDirectory("RegistrationSlices");
		std::string error;
		const std::optional<ManyAssetsProject> project = WriteManyAssetsProject(root / "Many", 10'000, error);
		REQUIRE_MESSAGE(project.has_value(), error);

		EditorAssetManager manager(MakeSpecification(project->Directory));
		uint64_t now = 0;
		AssetRegistrationOptions options;
		options.SliceMicroseconds = 1000;
		options.EntriesPerCheck = 64;
		options.Clock = [&now]() { return now += 50; };
		manager.SetRegistrationOptions(options);
		manager.BeginScan(ScanImports::InBackground);
		CHECK(manager.IsScanning());
		CHECK(manager.HasPendingImports());
		REQUIRE(manager.GetScanProgress().has_value());

		size_t slices = 0;
		size_t previous = manager.GetAllMetadata().size();
		AssetScanPhase lastPhase = AssetScanPhase::Walking;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		while (manager.IsScanning())
		{
			REQUIRE(std::chrono::steady_clock::now() < deadline);
			const std::optional<AssetScanProgress> progress = manager.GetScanProgress();
			REQUIRE(progress.has_value());
			CHECK(static_cast<int>(progress->Phase) >= static_cast<int>(lastPhase));
			lastPhase = progress->Phase;

			const uint64_t operations = FileSystem::GetThreadOperationCount();
			manager.Update();
			CHECK(FileSystem::GetThreadOperationCount() == operations);
			const size_t registered = manager.GetAllMetadata().size();
			if (registered != previous)
			{
				// At most the slice's entries (1,280 by the clock), rounded up to the batch that crossed it.
				CHECK(registered - previous <= 64 * 20 + 64);
				slices++;
				previous = registered;
				CHECK(StateCountsMatch(manager));
			}
			else
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		}
		CHECK(slices >= 10'000 / (64 * 20 + 64));
		CHECK(manager.FindAssetByPath("Materials/Folder_09/Material_09999.stmat") == project->Materials.back());
		CHECK(manager.FindAssetByPath("Scenes/Many.stscene") == project->Scene);
		// What the scene references was found: every material, and the built-in cube.
		CHECK(manager.GetDependencies(project->Scene).size() == 10'001);
		CHECK_FALSE(manager.GetScanProgress().has_value());
		CHECK(StateCountsMatch(manager));
	}

	TEST_CASE("No file is touched on the main thread while a folder of 600 assets is copied in, registered and imported")
	{
		ScopedJobSystem jobs(4, 2);
		const std::filesystem::path root = CreateTemporaryDirectory("RegistrationFolder600");
		// 580 materials (registered, their references found) and 20 small textures (imported too): imports of 600 textures
		// would take a Debug build long, and the perf gate imports them (Perf.Editor.ImportFolder600MaxFrame).
		std::string error;
		const std::optional<std::vector<std::filesystem::path>> textures = WriteTextureFolder(root / "Outside" / "Assets", 20, 8, 7, error);
		REQUIRE_MESSAGE(textures.has_value(), error);
		const std::string material = JsonUtils::Dump(Material::Create(MaterialProperties())->Serialize(), 1, '\t');
		for (int index = 0; index < 580; index++)
			REQUIRE(FileSystem::WriteText(root / "Outside" / "Assets" / FileSystem::FromUTF8(fmt::format("Material_{:03}.stmat", index)), material));
		REQUIRE(FileSystem::CreateDirectories(root / "Project" / "Assets"));
		EditorAssetManager manager(MakeSpecification(root / "Project"));
		manager.Scan();

		ExternalImportRequest request;
		request.Directories = { root / "Outside" / "Assets" };
		const Ref<ExternalImport> import = manager.ImportExternal(request, &error);
		REQUIRE_MESSAGE(import, error);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
		uint64_t updates = 0;
		while (!import->IsFinished() || manager.HasPendingImports())
		{
			REQUIRE(std::chrono::steady_clock::now() < deadline);
			const uint64_t operations = FileSystem::GetThreadOperationCount();
			manager.Update();
			CHECK(FileSystem::GetThreadOperationCount() == operations);
			updates++;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		CHECK(updates > 1);
		CHECK_FALSE(import->HasFailures());
		REQUIRE(import->GetItems().size() == 1);
		CHECK(import->GetItems().front().Assets.size() == 600);
		for (const AssetHandle handle : import->GetItems().front().Assets)
		{
			const AssetImportInfo info = manager.GetImportInfo(handle);
			CHECK(info.Imported);
			CHECK(info.Error.empty());
		}
		CHECK(StateCountsMatch(manager));
	}

	TEST_CASE("A cancelled external import takes back what it copied, whether its copy finished or never started")
	{
		ScopedJobSystem jobs(4, 2);
		const std::filesystem::path root = CreateTemporaryDirectory("RegistrationCancelImport");
		const std::string material = JsonUtils::Dump(Material::Create(MaterialProperties())->Serialize(), 1, '\t');
		const std::filesystem::path first = root / "Outside" / "First.stmat";
		const std::filesystem::path second = root / "Outside" / "Second.stmat";
		REQUIRE((FileSystem::WriteText(first, material) && FileSystem::WriteText(second, material)));
		REQUIRE(FileSystem::CreateDirectories(root / "Project" / "Assets"));
		EditorAssetManager manager(MakeSpecification(root / "Project"));
		manager.Scan();
		auto updateUntilDone = [&manager]()
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			while (manager.GetExternalImportCount() > 0 || manager.HasPendingImports())
			{
				REQUIRE(std::chrono::steady_clock::now() < deadline);
				manager.Update();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		};

		// The first copies at once; the second waits for it, so it has not started when it is cancelled: it never runs.
		std::string error;
		ExternalImportRequest request;
		request.Files = { first };
		request.TargetDirectory = "Cancelled";
		const Ref<ExternalImport> copied = manager.ImportExternal(request, &error);
		REQUIRE_MESSAGE(copied, error);
		request.Files = { second };
		const Ref<ExternalImport> waiting = manager.ImportExternal(request, &error);
		REQUIRE_MESSAGE(waiting, error);
		CHECK_FALSE(waiting->GetCopyJob().IsValid());
		CHECK(manager.CancelExternalImport(*waiting));
		CHECK(waiting->IsFinished());
		CHECK_FALSE(waiting->GetError().empty());

		// The first's copy finished before the cancel, but nothing registered it yet: the manager takes the files back.
		JobSystem::Wait(copied->GetCopyJob());
		CHECK(FileSystem::Exists(root / "Project" / "Assets" / "Cancelled" / "First.stmat"));
		CHECK(manager.CancelExternalImport(*copied));
		CHECK(manager.CancelExternalImport(*copied)); // Already cancelled
		updateUntilDone();
		CHECK(copied->IsFinished());
		CHECK_FALSE(copied->GetError().empty());
		CHECK(copied->GetItems().empty());
		CHECK_FALSE(FileSystem::Exists(root / "Project" / "Assets" / "Cancelled"));
		CHECK_FALSE(manager.FindAssetByPath("Cancelled/First.stmat").IsValid());
		CHECK_FALSE(manager.FindAssetByPath("Cancelled/Second.stmat").IsValid());

		// Once copied and registered, an import is the project's: cancelling it is refused.
		const Ref<ExternalImport> kept = manager.ImportExternal(request, &error);
		REQUIRE_MESSAGE(kept, error);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		while (kept->GetState() == ExternalImportState::Copying)
		{
			REQUIRE(std::chrono::steady_clock::now() < deadline);
			manager.Update();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		CHECK_FALSE(manager.CancelExternalImport(*kept));
		updateUntilDone();
		CHECK(kept->GetError().empty());
		CHECK(manager.FindAssetByPath("Cancelled/Second.stmat").IsValid());
		CHECK(StateCountsMatch(manager));
	}

	TEST_CASE("Files imported with KeepMetaFiles keep their .meta's handle and import settings unless the project has the handle")
	{
		ScopedJobSystem jobs(4, 2);
		const std::filesystem::path root = CreateTemporaryDirectory("RegistrationKeepMeta");
		std::string error;
		const std::optional<std::vector<std::filesystem::path>> textures = WriteTextureFolder(root / "Outside", 1, 8, 3, error);
		REQUIRE_MESSAGE(textures.has_value(), error);
		const std::filesystem::path source = textures->front();
		const AssetHandle handle(0x5EED5EED12345678ull);
		REQUIRE(WriteAssetMeta(FileSystem::FromUTF8(FileSystem::ToUTF8(source) + ".meta"), handle, AssetType::Texture, { { "Usage", "Data" }, { "Wrap", "Clamp" } }));
		REQUIRE(FileSystem::CreateDirectories(root / "Project" / "Assets"));
		EditorAssetManager manager(MakeSpecification(root / "Project"));
		manager.Scan();
		auto import = [&](bool keepMeta)
		{
			ExternalImportRequest request;
			request.Files = { source };
			request.TargetDirectory = "Flipbooks";
			request.KeepMetaFiles = keepMeta;
			const Ref<ExternalImport> started = manager.ImportExternal(request, &error);
			REQUIRE_MESSAGE(started, error);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
			while (!started->IsFinished() || manager.HasPendingImports())
			{
				REQUIRE(std::chrono::steady_clock::now() < deadline);
				manager.Update();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			CHECK_FALSE(started->HasFailures());
			REQUIRE(started->GetItems().size() == 1);
			REQUIRE(started->GetItems().front().Assets.size() == 1);
			return started->GetItems().front();
		};

		// Kept: the .meta's handle and settings.
		const ExternalImportItem kept = import(true);
		CHECK(kept.Assets.front() == handle);
		CHECK(kept.Path == "Flipbooks/Texture_0000.png");
		CHECK(std::find(kept.Files.begin(), kept.Files.end(), "Flipbooks/Texture_0000.png.meta") != kept.Files.end());
		CHECK(manager.GetImportSettings(handle)["Usage"] == "Data");
		CHECK(manager.GetImportSettings(handle)["Wrap"] == "Clamp");
		// Again, while the project has the handle: a new one (the copy is another asset), with the settings, under a free name.
		const ExternalImportItem again = import(true);
		CHECK(again.Assets.front() != handle);
		CHECK(again.Path == "Flipbooks/Texture_0000 (1).png");
		CHECK(manager.GetImportSettings(again.Assets.front())["Usage"] == "Data");
		// Without the option the .meta stays behind, as before: a new handle and the default settings.
		const ExternalImportItem plain = import(false);
		CHECK(plain.Assets.front() != handle);
		CHECK(plain.Files.size() == 1);
		CHECK(manager.GetImportSettings(plain.Assets.front())["Usage"] != "Data");
		// A .meta left at the next free name (its file deleted outside the editor) is passed over, never refused.
		CHECK(plain.Path == "Flipbooks/Texture_0000 (2).png");
		const std::filesystem::path orphan = root / "Project" / "Assets" / "Flipbooks" / "Texture_0000 (3).png.meta";
		REQUIRE(WriteAssetMeta(orphan, AssetHandle(0x0D0D0D0D0D0D0D0Dull), AssetType::Texture, {}));
		const ExternalImportItem passed = import(true);
		CHECK(passed.Path == "Flipbooks/Texture_0000 (4).png");
		CHECK(FileSystem::IsRegularFile(orphan));
		CHECK(StateCountsMatch(manager));
	}

	TEST_CASE("An external import cancelled while its copy job waits for an I/O thread copies nothing into the project")
	{
		// The third state CancelExternalImport accepts: the copy job is submitted (it holds the copy's turn) but no I/O thread
		// has run it yet. The cancel cannot end the import at once: the job still runs, sees the cancel and leaves nothing.
		GatedJobSystem jobs;
		const std::filesystem::path root = CreateTemporaryDirectory("RegistrationCancelQueuedImport");
		const std::string material = JsonUtils::Dump(Material::Create(MaterialProperties())->Serialize(), 1, '\t');
		const std::filesystem::path source = root / "Outside" / "Queued.stmat";
		REQUIRE(FileSystem::WriteText(source, material));
		REQUIRE(FileSystem::CreateDirectories(root / "Project" / "Assets"));
		EditorAssetManager manager(MakeSpecification(root / "Project"));
		manager.Scan();

		std::string error;
		ExternalImportRequest request;
		request.Files = { source };
		request.TargetDirectory = "Cancelled";
		Ref<ExternalImport> import;
		{
			IOGate gate;
			import = manager.ImportExternal(request, &error);
			REQUIRE_MESSAGE(import, error);
			REQUIRE(import->GetCopyJob().IsValid());
			CHECK_FALSE(import->GetCopyJob().IsComplete());
			CHECK(manager.CancelExternalImport(*import));
			manager.Update();
			CHECK_FALSE(import->IsFinished()); // Its job owns the copy until it ran
			CHECK(manager.GetExternalImportCount() == 1);
		}

		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		while (manager.GetExternalImportCount() > 0 || manager.HasPendingImports())
		{
			REQUIRE(std::chrono::steady_clock::now() < deadline);
			manager.Update();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		CHECK(import->IsFinished());
		CHECK_FALSE(import->GetError().empty());
		CHECK(import->GetItems().empty());
		CHECK_FALSE(FileSystem::Exists(root / "Project" / "Assets" / "Cancelled"));
		CHECK_FALSE(manager.FindAssetByPath("Cancelled/Queued.stmat").IsValid());
		CHECK(StateCountsMatch(manager));
	}

	TEST_CASE("Closing the manager during a scan ends it at once; the job stops on its own")
	{
		GatedJobSystem jobs;
		const std::filesystem::path root = CreateTemporaryDirectory("RegistrationClose");
		std::string error;
		const std::optional<ManyAssetsProject> project = WriteManyAssetsProject(root / "Many", 200, error);
		REQUIRE_MESSAGE(project.has_value(), error);
		auto manager = CreateScope<EditorAssetManager>(MakeSpecification(project->Directory));
		{
			// The scan's job waits behind the held background thread.
			BackgroundGate gate;
			manager->BeginScan(ScanImports::InBackground);
			CHECK(manager->IsScanning());
			const auto start = std::chrono::steady_clock::now();
			manager->Close();
			manager.reset();
			CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
		}
		// The gate opened: the job runs (the job system's shutdown waits for it) without the manager, which is gone, and stops
		// at its first check.
	}

	TEST_CASE("A file added while a scan runs registers once")
	{
		GatedJobSystem jobs;
		const std::filesystem::path root = CreateTemporaryDirectory("RegistrationAddedDuringScan");
		std::string error;
		const std::optional<ManyAssetsProject> project = WriteManyAssetsProject(root / "Many", 50, error);
		REQUIRE_MESSAGE(project.has_value(), error);
		EditorAssetManager manager(MakeSpecification(project->Directory, true));
		const std::filesystem::path added = project->Directory / "Assets" / "Materials" / "Added.stmat";
		{
			BackgroundGate gate;
			manager.BeginScan(ScanImports::InBackground);
			// Written after the scan began, before its walk: the walk finds it, and the watcher reports it too. (A copy of a
			// material of the project, without its .meta.)
			const std::optional<std::string> material = FileSystem::ReadText(project->Directory / "Assets" / "Materials" / "Folder_00" / "Material_00000.stmat");
			REQUIRE(material.has_value());
			REQUIRE(FileSystem::WriteText(added, *material));
		}
		REQUIRE(WaitUntil([&]()
		{
			manager.Update();
			return !manager.IsScanning();
		}, std::chrono::seconds(30)));
		// The watcher's report arrives after the scan applied: it finds the file registered.
		const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
		while (std::chrono::steady_clock::now() < settle)
		{
			manager.Update();
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		const AssetHandle handle = manager.FindAssetByPath("Materials/Added.stmat");
		REQUIRE(handle.IsValid());
		CHECK(CountAssetsAt(manager, "Materials/Added.stmat") == 1);
		// Its .meta was written once, by the scan, with that handle.
		const AssetMeta meta = ReadAssetMeta(project->Directory / "Assets" / "Materials" / "Added.stmat.meta");
		CHECK(meta.Status == AssetMetaStatus::Valid);
		CHECK(meta.Handle == handle);
	}
}
