#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "TestHelpers.h"

#include <Strata/Asset/AssetImporter.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Renderer/Material.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Which import runs when a source has companions (AssetImporter::GetCompanionExtensions): the companions alone when nothing
// else changed, the whole source otherwise.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// Imports ".sttestpair" files, whose text is their estimate in bytes, with the companion ".sttestextra", whose text is a
	// roughness: a material "Own" of the source and, with the companion, a material "Extra/0". Counts what is asked of it.
	class PairImporter final : public AssetImporter
	{
	public:
		enum class Companions : uint8_t { Import, Fail, Throw };

		static inline std::atomic<uint32_t> s_Imports = 0;
		static inline std::atomic<uint32_t> s_CompanionImports = 0;
		static inline std::atomic<Companions> s_Companions = Companions::Import;
		static inline std::atomic<bool> s_Open = true; // Whole imports wait while it is false

		AssetType GetType() const override { return AssetType::Font; }
		std::vector<std::string> GetExtensions() const override { return { ".sttestpair" }; }
		uint32_t GetVersion() const override { return 1; }
		std::vector<std::string> GetCompanionExtensions() const override { return { ".sttestextra" }; }
		bool IsFromCompanions(std::string_view subAssetKey) const override { return subAssetKey.starts_with("Extra/"); }
		nlohmann::json GetDefaultSettings(const std::filesystem::path&) const override { return { { "Shade", 1 } }; }

		uint64_t EstimateImportMemory(const ImportEstimateSource& source, const nlohmann::json&) const override
		{
			return std::stoull(std::string(source.Head.begin(), source.Head.end()));
		}

		bool Import(const ImportContext& context, ImportResult& result, std::string* outError) const override
		{
			s_Imports++;
			while (!s_Open.load() && !context.IsCancelled())
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			const std::optional<std::vector<uint8_t>> source = ReadImportSource(context);
			if (!source)
			{
				if (outError)
					*outError = "Could not read the file";
				return false;
			}
			result.Data = *source;
			AddMaterial(result, "Own", 0.5f);
			return ReadCompanion(context, result);
		}

		bool ImportCompanions(const ImportContext& context, ImportResult& result, std::string* outError) const override
		{
			s_CompanionImports++;
			if (s_Companions == Companions::Throw)
				throw std::runtime_error("Requested exception");
			if (s_Companions == Companions::Fail)
			{
				if (outError)
					*outError = "Requested failure";
				return false;
			}
			return ReadCompanion(context, result);
		}

		static void Reset()
		{
			s_Imports = 0;
			s_CompanionImports = 0;
		}
	private:
		static void AddMaterial(ImportResult& result, const std::string& key, float roughness)
		{
			MaterialProperties properties;
			properties.Roughness = roughness;
			const std::string text = JsonUtils::Dump(Material::Create(properties)->Serialize());
			ImportedSubAsset material;
			material.Key = key;
			material.Type = AssetType::Material;
			material.Data.assign(text.begin(), text.end());
			result.SubAssets.push_back(std::move(material));
		}

		static bool ReadCompanion(const ImportContext& context, ImportResult& result)
		{
			if (const std::optional<std::vector<uint8_t>> extra = ReadImportCompanion(context, result, ".sttestextra"))
				AddMaterial(result, "Extra/0", std::stof(std::string(extra->begin(), extra->end())));
			return true;
		}
	};

	void RegisterPairImporter()
	{
		static bool s_Registered = false;
		if (!s_Registered)
		{
			AssetImporterRegistry::Register(CreateScope<PairImporter>());
			s_Registered = true;
		}
		PairImporter::s_Companions = PairImporter::Companions::Import;
		PairImporter::s_Open = true;
		PairImporter::Reset();
	}

	struct PairProject
	{
		std::filesystem::path Root;
		Ref<EditorAssetManager> Manager;

		explicit PairProject(const std::string& name)
			: Root(CreateTemporaryDirectory(name))
		{
			RegisterPairImporter();
		}

		~PairProject()
		{
			PairImporter::s_Open = true; // Whatever a failed check left waiting
		}

		void Open(bool watchFiles = false)
		{
			Manager.reset();
			EditorAssetManagerSpecification specification;
			specification.AssetDirectory = Root / "Assets";
			specification.CacheDirectory = Root / "Cache";
			specification.WatchFiles = watchFiles;
			Manager = CreateRef<EditorAssetManager>(specification);
			Manager->Scan();
		}

		void Write(const std::string& path, const std::string& text) const { REQUIRE(FileSystem::WriteText(Root / "Assets" / path, text)); }

		AssetHandle Find(const std::string& path) const
		{
			const AssetHandle handle = Manager->FindAssetByPath(path);
			REQUIRE(handle.IsValid());
			return handle;
		}

		// The roughness the companion of a source gave; nothing without one.
		std::optional<float> GetExtra(const std::string& path = "A.sttestpair") const
		{
			const Ref<Asset> material = Manager->LoadAssetSync(DeriveSubAssetHandle(Find(path), "Extra/0"));
			return material ? std::optional<float>(std::static_pointer_cast<Material>(material)->GetProperties().Roughness) : std::nullopt;
		}

		// Imports A in the background if something it reads changed, as the file watcher does.
		void Refresh(const nlohmann::json& settings = nlohmann::json::object()) const
		{
			std::string error;
			REQUIRE_MESSAGE(Manager->SetImportSettingsInBackground(Find("A.sttestpair"), settings, &error), error);
			CHECK(WaitUntil([&]() { Manager->Update(); return !Manager->HasPendingImports() && !Manager->HasPendingLoads(); }, std::chrono::seconds(30)));
		}

		// How many whole and companion imports ran since the last call.
		static std::pair<uint32_t, uint32_t> TakeCounts()
		{
			const std::pair<uint32_t, uint32_t> counts = { PairImporter::s_Imports.load(), PairImporter::s_CompanionImports.load() };
			PairImporter::Reset();
			return counts;
		}
	};

	using Counts = std::pair<uint32_t, uint32_t>;

}

TEST_SUITE("Asset.ImportCompanions")
{
	TEST_CASE("A change of a companion alone imports the companions alone, and any other change the whole source")
	{
		ScopedJobSystem jobs(2, 1);
		PairProject project("ImportCompanionsCounts");
		project.Write("A.sttestpair", "100");
		project.Open();
		CHECK(PairProject::TakeCounts() == Counts(1, 0));

		// It appears, changes and goes.
		project.Write("A.sttestpair.sttestextra", "0.25");
		project.Refresh();
		CHECK(PairProject::TakeCounts() == Counts(0, 1));
		CHECK(project.GetExtra() == 0.25f);
		project.Write("A.sttestpair.sttestextra", "0.75");
		project.Refresh();
		CHECK(PairProject::TakeCounts() == Counts(0, 1));
		CHECK(project.GetExtra() == 0.75f);
		project.Refresh();
		CHECK(PairProject::TakeCounts() == Counts(0, 0));
		REQUIRE(FileSystem::Remove(project.Root / "Assets" / "A.sttestpair.sttestextra"));
		project.Refresh();
		CHECK(PairProject::TakeCounts() == Counts(0, 1));
		CHECK_FALSE(project.GetExtra());

		// The source, both, the settings, and an import that is asked for.
		project.Write("A.sttestpair", "1000");
		project.Refresh();
		CHECK(PairProject::TakeCounts() == Counts(1, 0));
		project.Write("A.sttestpair", "100");
		project.Write("A.sttestpair.sttestextra", "0.125");
		project.Refresh();
		CHECK(PairProject::TakeCounts() == Counts(1, 0));
		CHECK(project.GetExtra() == 0.125f);
		project.Refresh({ { "Shade", 2 } });
		CHECK(PairProject::TakeCounts() == Counts(1, 0));
		REQUIRE(project.Manager->ReimportAsset(project.Find("A.sttestpair")));
		CHECK(PairProject::TakeCounts() == Counts(1, 0));

		// Changed while the project was closed.
		project.Manager.reset();
		project.Write("A.sttestpair.sttestextra", "0.375");
		project.Open();
		CHECK(PairProject::TakeCounts() == Counts(0, 1));
		CHECK(project.GetExtra() == 0.375f);
		project.Open();
		CHECK(PairProject::TakeCounts() == Counts(0, 0));
	}

	TEST_CASE("When the companions cannot be imported alone, the whole source is, once")
	{
		ScopedJobSystem jobs(2, 1);
		PairProject project("ImportCompanionsFail");
		project.Write("A.sttestpair", "100");
		project.Open();
		PairProject::TakeCounts();
		float roughness = 0.25f;
		for (const PairImporter::Companions outcome : { PairImporter::Companions::Fail, PairImporter::Companions::Throw })
		{
			PairImporter::s_Companions = outcome;
			project.Write("A.sttestpair.sttestextra", std::to_string(roughness));
			project.Refresh();
			CHECK(PairProject::TakeCounts() == Counts(1, 1));
			CHECK(project.Manager->GetImportInfo(project.Find("A.sttestpair")).Error.empty());
			CHECK(project.GetExtra() == roughness);
			roughness += 0.25f;
		}
	}

	TEST_CASE("What the editor writes is imported once, and the file watcher finds no news in it")
	{
		ScopedJobSystem jobs(2, 1);
		PairProject project("ImportCompanionsWatched");
		project.Write("A.sttestpair", "100");
		project.Open(true);
		PairProject::TakeCounts();
		const AssetHandle source = project.Find("A.sttestpair");
		std::string error;
		const std::string text = "0.25";
		REQUIRE_MESSAGE(project.Manager->WriteCompanion(source, ".sttestextra", std::vector<uint8_t>(text.begin(), text.end()), std::nullopt, &error), error);
		uint32_t begun = 0; // Imports of the source that became pending
		bool pending = false;
		const auto update = [&]()
		{
			project.Manager->Update();
			const bool now = project.Manager->IsImportPending(source);
			begun += now && !pending ? 1 : 0;
			pending = now;
			return !now;
		};
		pending = project.Manager->IsImportPending(source);
		REQUIRE(pending);
		REQUIRE(WaitUntil(update, std::chrono::seconds(30)));
		// An import that finds the last one current ends in a moment: with every thread held, it could not within an update.
		std::atomic<uint32_t> held = 0;
		std::atomic<bool> release = false;
		std::vector<JobHandle> holding;
		const uint32_t threads = JobSystem::GetStats().Background.Threads;
		for (uint32_t index = 0; index < threads; index++)
		{
			holding.push_back(JobSystem::Submit([&]()
			{
				held++;
				while (!release.load())
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}, JobPriority::Background));
		}
		CHECK(WaitUntil([&]() { return held.load() == threads; }, std::chrono::seconds(30)));
		// A file written afterwards: once the watcher reported it, it had reported the companion.
		project.Write("B.sttestpair", "100");
		CHECK(WaitUntil([&]() { update(); return project.Manager->FindAssetByPath("B.sttestpair").IsValid(); }, std::chrono::seconds(30)));
		update();
		CHECK(begun == 0);
		release = true;
		for (const JobHandle& job : holding)
			JobSystem::Wait(job);
		REQUIRE(WaitUntil([&]() { update(); return !project.Manager->HasPendingImports(); }, std::chrono::seconds(30)));
		CHECK(PairProject::TakeCounts() == Counts(1, 1)); // B, and the companion of A

		// Another program's change is news.
		project.Write("A.sttestpair.sttestextra", "0.75");
		CHECK(WaitUntil([&]() { update(); return begun > 0 && !pending; }, std::chrono::seconds(30)));
		CHECK(PairProject::TakeCounts() == Counts(0, 1));
		CHECK(project.GetExtra() == 0.75f);
	}

	TEST_CASE("The companions of a source are imported beside large imports that run, before those that wait")
	{
		// Two threads hold what runs, the third is free.
		ScopedJobSystem jobs(3, 1);
		PairProject project("ImportCompanionsAdmission");
		project.Write("A.sttestpair", "800"); // Counted as large when it is imported whole
		project.Write("Running.sttestpair", "900");
		project.Write("Waiting.sttestpair", "700");
		project.Open();
		project.Manager->SetImportMemoryBudget(1000);
		PairProject::TakeCounts();
		PairImporter::s_Open = false;
		REQUIRE(project.Manager->ReimportAssetInBackground(project.Find("Running.sttestpair")));
		REQUIRE(WaitUntil([&]() { return project.Manager->GetImportMemoryStats().Running == 1; }, std::chrono::seconds(30)));
		REQUIRE(project.Manager->ReimportAssetInBackground(project.Find("Waiting.sttestpair")));
		REQUIRE(WaitUntil([&]() { return project.Manager->GetImportMemoryStats().Waiting == 1; }, std::chrono::seconds(30)));

		const AssetHandle source = project.Find("A.sttestpair");
		const std::string text = "0.25";
		std::string error;
		REQUIRE_MESSAGE(project.Manager->WriteCompanion(source, ".sttestextra", std::vector<uint8_t>(text.begin(), text.end()), std::nullopt, &error), error);
		CHECK(WaitUntil([&]() { project.Manager->Update(); return !project.Manager->IsImportPending(source); }, std::chrono::seconds(30)));
		CHECK(PairImporter::s_CompanionImports == 1);
		CHECK(PairImporter::s_Imports == 1); // Still the one that runs
		CHECK(project.Manager->GetImportMemoryStats().Waiting == 1);
		CHECK(project.GetExtra() == 0.25f);

		PairImporter::s_Open = true;
		CHECK(WaitUntil([&]() { project.Manager->Update(); return !project.Manager->HasPendingImports(); }, std::chrono::seconds(30)));
		CHECK(PairImporter::s_Imports == 2);
		CHECK(project.Manager->GetImportMemoryStats().Admitted == 0);
	}
}
