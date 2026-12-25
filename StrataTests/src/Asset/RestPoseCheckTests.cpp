#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Asset/PartsGltf.h"
#include "TestHelpers.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Asset/ImportRecordStore.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Core/JsonUtils.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// The warning about a model whose bones came back in another rest pose after an export from Blender (RestPoseCheck).

using namespace Strata;

namespace
{

	constexpr const char* c_Blender = "Khronos glTF Blender I/O v5.3.43";

	struct ScopedJobSystem
	{
		ScopedJobSystem()
		{
			JobSystemSpecification specification;
			specification.WorkerThreadCount = 2;
			specification.IOThreadCount = 1;
			JobSystem::Init(specification);
		}

		~ScopedJobSystem()
		{
			JobSystem::Shutdown();
		}
	};

	nlohmann::json WrittenBy(nlohmann::json document, const char* generator)
	{
		document["asset"]["generator"] = generator;
		return document;
	}

	// The arm with its elbow bent in the rest pose. "Wave" turns the elbow, so it plays as before; "Reach" shows the bend.
	nlohmann::json Bend(nlohmann::json document)
	{
		const float half = 0.5f * 1.0f;
		document["nodes"][3]["rotation"] = { 0.0f, 0.0f, std::sin(half), std::cos(half) };
		return document;
	}

	// Bent, and "Wave" no longer straightens it: every clip shows the bend, as after Blender's guess.
	nlohmann::json Damage(nlohmann::json document)
	{
		document = Bend(std::move(document));
		if (document.contains("animations"))
			document["animations"][0]["channels"][0]["target"]["node"] = 4;
		return document;
	}

	struct ArmProject
	{
		std::filesystem::path Root;
		Ref<EditorAssetManager> Manager;
		AssetHandle Model = UUID::Null();

		ArmProject(const std::string& name, const nlohmann::json& document)
			: Root(Tests::CreateTemporaryDirectory(name))
		{
			Write(document);
			Open();
		}

		void Open()
		{
			Manager.reset();
			EditorAssetManagerSpecification specification;
			specification.AssetDirectory = Root / "Assets";
			specification.CacheDirectory = Root / ".strata" / "Cache";
			specification.TrashDirectory = Root / ".strata" / "Trash";
			specification.WatchFiles = false;
			Manager = CreateRef<EditorAssetManager>(specification);
			Manager->Scan();
			Model = Manager->FindAssetByPath("Arm.gltf");
			REQUIRE(Model.IsValid());
		}

		void Write(const nlohmann::json& document) const { REQUIRE(FileSystem::WriteBytes(Root / "Assets" / "Arm.gltf", Tests::ToGltfBytes(document))); }

		void Refresh(const nlohmann::json& settings = nlohmann::json::object())
		{
			std::string error;
			REQUIRE_MESSAGE(Manager->SetImportSettingsInBackground(Model, settings, &error), error);
			Manager->WaitForImports();
			CHECK(Tests::WaitUntil([&]()
			{
				Manager->Update();
				return !Manager->HasPendingLoads();
			}, std::chrono::milliseconds(15000)));
			CHECK(Manager->GetImportInfo(Model).Error.empty());
		}

		// The warning after the file was replaced; empty without one.
		std::string Replace(const nlohmann::json& document)
		{
			Write(document);
			Refresh();
			return GetWarning();
		}

		std::string GetWarning() const
		{
			const std::vector<std::string> warnings = Manager->GetImportInfo(Model).Warnings;
			CHECK(warnings.size() <= 1);
			return warnings.empty() ? std::string() : warnings.front();
		}
	};

}

TEST_SUITE("Asset.RestPoseCheck")
{
	TEST_CASE("An export from Blender that moved the rest pose and the clips warns until the old pose is back or the new one accepted")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = WrittenBy(Tests::CreateSkinnedArmDocument(), "FBX2glTF");
		ArmProject project("RestPoseDamage", original);
		CHECK(project.GetWarning().empty());

		const nlohmann::json damaged = WrittenBy(Damage(original), c_Blender);
		const std::string warning = project.Replace(damaged);
		CHECK(warning.find("2 of its 2 clips") != std::string::npos);
		CHECK(warning.find("Guess Original Bind Pose") != std::string::npos);
		CHECK(warning.find("Edit in Blender") != std::string::npos);

		// Another export, other settings and a new session say it again.
		nlohmann::json again = damaged;
		again["nodes"][0]["name"] = "Sleeve";
		CHECK(project.Replace(again) == warning);
		project.Refresh({ { "Scale", 2.0f } });
		CHECK(project.GetWarning() == warning);
		project.Refresh({ { "Scale", 1.0f } });
		project.Open();
		CHECK(project.GetWarning() == warning);

		SUBCASE("The original file is put back")
		{
			CHECK(project.Replace(original).empty());
			CHECK(project.Replace(damaged) == warning);
		}
		SUBCASE("The person asks for the import of the same file again")
		{
			REQUIRE(project.Manager->ReimportAsset(project.Model));
			CHECK(project.GetWarning().empty());
			CHECK(project.Replace(damaged).empty());
			// Now the straight arm is the other pose.
			CHECK_FALSE(project.Replace(WrittenBy(original, c_Blender)).empty());
		}
		SUBCASE("A re-import that also finds another file is no answer to the warning")
		{
			project.Write(damaged);
			REQUIRE(project.Manager->ReimportAsset(project.Model));
			CHECK(project.GetWarning() == warning);
		}
	}

	TEST_CASE("Other changes of the bones do not warn")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = WrittenBy(Tests::CreateSkinnedArmDocument(), c_Blender);
		ArmProject project("RestPoseFine", original);
		SUBCASE("Most clips play as before")
		{
			CHECK(project.Replace(Bend(original)).empty());
			CHECK(project.Replace(original).empty());
		}
		SUBCASE("Another program made the file")
		{
			CHECK(project.Replace(WrittenBy(Damage(original), "Maya")).empty());
		}
		SUBCASE("The whole arm is moved, turned and scaled")
		{
			nlohmann::json moved = original;
			moved["nodes"][1]["translation"] = { 3.0, 0.0, -1.0 };
			moved["nodes"][1]["rotation"] = { 0.0, std::sqrt(0.5), 0.0, std::sqrt(0.5) };
			moved["nodes"][1]["scale"] = { 2.0, 2.0, 2.0 };
			CHECK(project.Replace(moved).empty());
		}
		SUBCASE("The import scale changes")
		{
			project.Refresh({ { "Scale", 0.01f } });
			CHECK(project.GetWarning().empty());
			CHECK(project.Replace(Bend(original)).empty());
			CHECK(project.Replace(original).empty());
			CHECK_FALSE(project.Replace(Damage(original)).empty());
		}
	}

	TEST_CASE("Without clips to compare, only a file that replaces another program's warns")
	{
		ScopedJobSystem jobs;
		Tests::SkinnedArmOptions options;
		options.Animations = false;
		const nlohmann::json original = Tests::CreateSkinnedArmDocument(options);
		SUBCASE("Another program's")
		{
			ArmProject project("RestPoseNoClips", WrittenBy(original, "FBX2glTF"));
			const std::string warning = project.Replace(WrittenBy(Bend(original), c_Blender));
			CHECK(warning.find("Guess Original Bind Pose") != std::string::npos);
			CHECK(warning.find("clips changed") == std::string::npos);
			CHECK(project.Replace(WrittenBy(original, c_Blender)).empty());
		}
		SUBCASE("Blender's")
		{
			ArmProject project("RestPoseNoClipsBlender", WrittenBy(original, c_Blender));
			CHECK(project.Replace(WrittenBy(Bend(original), c_Blender)).empty());
		}
	}

	TEST_CASE("Notes of the last pose that make no sense, and stored forms that are gone, are no reason to fail or warn")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = WrittenBy(Tests::CreateSkinnedArmDocument(), c_Blender);
		ArmProject project("RestPoseGarbage", original);
		const nlohmann::json notes[] = { nullptr, 3, { { "Joints", 1 } }, { { "Joints", { { "Elbow", { 1, 2 } }, { "Wrist", { "a", 0, 0 } } } }, { "Scale", "x" } },
			{ { "Joints", { { "Elbow", { 0, 0, 0 } }, { "Wrist", { 0, 0, 0 } } } }, { "Scale", 0 } } };
		for (const nlohmann::json& note : notes)
		{
			CAPTURE(note.dump());
			project.Manager.reset();
			{
				ImportRecordStore records(project.Root / ".strata" / "Cache");
				std::optional<nlohmann::json> record = records.FindRecord(project.Model);
				REQUIRE(record);
				(*record)["Details"]["RestPose"] = note;
				records.SetRecord(project.Model, *record);
			}
			project.Write(Damage(original));
			project.Open();
			CHECK(project.GetWarning().empty());
			CHECK(project.Manager->GetImportInfo(project.Model).Error.empty());
			project.Write(original);
			project.Open();
		}
		for (const AssetHandle handle : project.Manager->GetImportInfo(project.Model).SubAssets)
			FileSystem::Remove(project.Root / ".strata" / "Cache" / (handle.ToString() + ".bin"));
		project.Write(Damage(original));
		REQUIRE(project.Manager->ReimportAsset(project.Model));
		CHECK(project.GetWarning().empty());
	}
}
