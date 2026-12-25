#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Asset/PartsGltf.h"
#include "TestHelpers.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Asset/ImportRecordStore.h"
#include "Strata/Asset/ModelClipFiles.h"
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

	// The arm with its elbow bent in the rest pose, by an angle in radians. "Wave" turns the elbow, so it plays as before; "Reach" shows
	// the bend.
	nlohmann::json Bend(nlohmann::json document, float angle = 1.0f)
	{
		const float half = 0.5f * angle;
		document["nodes"][3]["rotation"] = { 0.0f, 0.0f, std::sin(half), std::cos(half) };
		return document;
	}

	// Bent, and "Wave" no longer straightens it: every clip shows the bend, as after Blender's guess.
	nlohmann::json Damage(nlohmann::json document, float angle = 1.0f)
	{
		document = Bend(std::move(document), angle);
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
			Settle();
		}

		void Settle()
		{
			Manager->WaitForImports();
			CHECK(Tests::WaitUntil([&]()
			{
				Manager->Update();
				return !Manager->HasPendingLoads();
			}, std::chrono::milliseconds(15000)));
			CHECK(Manager->GetImportInfo(Model).Error.empty());
		}

		// As the Asset tab's Reimport and asset.reimport ask for it.
		void Reimport()
		{
			std::string error;
			REQUIRE_MESSAGE(Manager->ReimportAssetInBackground(Model, &error), error);
			Settle();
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

		// Working with clips beside the model imports only them, and says it still; so does the next export.
		const std::filesystem::path companion = project.Root / "Assets" / "Arm.gltf.stkeys";
		ModelClipFile clips;
		ModelClip clip;
		clip.Key = "Wave";
		clip.Name = "Hello";
		clip.Origin = ModelClipOrigin::Model;
		clips.Clips.push_back(clip);
		REQUIRE(FileSystem::WriteBytes(companion, clips.Serialize()));
		project.Refresh();
		REQUIRE(project.Manager->GetMetadata(DeriveSubAssetHandle(project.Model, "Animation/Wave")).value().Name == "Hello");
		CHECK(project.GetWarning() == warning);
		CHECK(project.Replace(damaged) == warning);
		REQUIRE(FileSystem::Remove(companion));
		project.Refresh();
		CHECK(project.GetWarning() == warning);

		SUBCASE("The original file is put back")
		{
			CHECK(project.Replace(original).empty());
			CHECK(project.Replace(damaged) == warning);
		}
		SUBCASE("The person asks for the import of the same file again")
		{
			SUBCASE("In the background")
			{
				project.Reimport();
			}
			SUBCASE("At once")
			{
				REQUIRE(project.Manager->ReimportAsset(project.Model));
			}
			CHECK(project.GetWarning().empty());
			CHECK(project.Replace(damaged).empty());
			// Now the straight arm is the other pose.
			CHECK_FALSE(project.Replace(WrittenBy(original, c_Blender)).empty());
		}
		SUBCASE("A re-import that also finds another file is no answer to the warning")
		{
			project.Write(again);
			project.Reimport();
			CHECK(project.GetWarning() == warning);
		}
	}

	TEST_CASE("An import that replaces one that was asked for does not accept the pose in its place")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = WrittenBy(Tests::CreateSkinnedArmDocument(), "FBX2glTF");
		ArmProject project("RestPoseReplaced", original);
		const auto readHash = [&project]() { return JsonUtils::GetString(project.Manager->GetImportRecord(project.Model).value(), "SourceHash"); };
		const std::string before = readHash();
		project.Write(WrittenBy(Damage(original), c_Blender));
		std::string error;
		REQUIRE_MESSAGE(project.Manager->ReimportAssetInBackground(project.Model, &error), error);
		// It has stored what it found, and before anyone could see it another change of the files starts the import over.
		REQUIRE(Tests::WaitUntil([&]() { return readHash() != before; }, std::chrono::milliseconds(15000)));
		project.Refresh();
		CHECK(project.GetWarning().find("Guess Original Bind Pose") != std::string::npos);
	}

	TEST_CASE("A bend counts from two hundredths of the skeleton's size on")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = WrittenBy(Tests::CreateSkinnedArmDocument(), c_Blender);
		ArmProject project("RestPoseTolerance", original);
		// The armature and the shoulder stand at 0, the elbow and the wrist 1 apart. The wrist is 1.25 from the middle of the four, and
		// sqrt(13 + 12 * cos(angle)) / 4 when the elbow is bent: neighbors, 1 / 1.25 = 0.8 of that apart, are 0.82 apart at 0.452 radians.
		CHECK(project.Replace(Damage(original, 0.44f)).empty());
		CHECK(project.Replace(original).empty());
		CHECK_FALSE(project.Replace(Damage(original, 0.465f)).empty());
	}

	TEST_CASE("Clips that only an earlier file had are not compared")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = WrittenBy(Tests::CreateSkinnedArmDocument(), "FBX2glTF");
		ArmProject project("RestPoseEarlierClips", original);
		// Clips a person added, which bring the bent arm back to the same places as the straight one.
		nlohmann::json damaged = WrittenBy(Damage(original), c_Blender);
		for (int index = 0; index < 5; index++)
		{
			nlohmann::json clip = original["animations"][0];
			clip["name"] = "Added " + std::to_string(index);
			damaged["animations"].push_back(clip);
		}
		CHECK(project.Replace(damaged).find("2 of its 2 clips") != std::string::npos);
		// Replaced while the project is closed: what was stored of the clips that are gone stays in the cache.
		project.Write(original);
		project.Open();
		CHECK(project.GetWarning().empty());
		REQUIRE(FileSystem::Exists(project.Root / ".strata" / "Cache" / (DeriveSubAssetHandle(project.Model, "Animation/Added 0").ToString() + ".bin")));
		CHECK(project.Replace(damaged).find("2 of its 2 clips") != std::string::npos);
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
			{ { "Joints", { { "Elbow", { 0, 0, 0 } }, { "Wrist", { 0, 0, 0 } } } }, { "Scale", 0 } },
			// The joints as they were, so that the pose is another one, and nothing to compare the clips by.
			{ { "Joints", { { "Shoulder", { 0, 0, 0 } }, { "Elbow", { 0, 1, 0 } }, { "Wrist", { 0, 2, 0 } } } }, { "Scale", 0 }, { "Generator", c_Blender },
				{ "Clips", { "Animation/Wave" } } },
			{ { "Joints", { { "Shoulder", { 0, 0, 0 } }, { "Elbow", { 0, 1, 0 } }, { "Wrist", { 0, 2, 0 } } } }, { "Scale", -1 }, { "Generator", c_Blender },
				{ "Clips", { "Animation/Wave", 3 } } } };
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
