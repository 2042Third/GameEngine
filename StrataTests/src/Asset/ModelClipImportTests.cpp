#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Renderer/Mesh.h"
#include "TestHelpers.h"

#include <chrono>
#include <functional>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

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

	std::vector<uint8_t> ToBytes(const nlohmann::json& document)
	{
		const std::string text = JsonUtils::Dump(document);
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// A project whose one model is the skinned arm ("Arm.gltf", with its buffer inside).
	struct ArmProject
	{
		std::filesystem::path Root;
		std::filesystem::path Assets;
		Ref<EditorAssetManager> Manager;
		AssetHandle Model = UUID::Null();

		explicit ArmProject(const std::string& name)
			: Root(Tests::CreateTemporaryDirectory(name)), Assets(Root / "Assets")
		{
			Write("Arm.gltf", Tests::CreateSkinnedArmGltf());
			Open();
		}

		void Open()
		{
			Manager.reset();
			EditorAssetManagerSpecification specification;
			specification.AssetDirectory = Assets;
			specification.CacheDirectory = Root / ".strata" / "Cache";
			specification.TrashDirectory = Root / ".strata" / "Trash";
			specification.WatchFiles = false;
			Manager = CreateRef<EditorAssetManager>(specification);
			Manager->Scan();
			Model = Manager->FindAssetByPath("Arm.gltf");
			REQUIRE(Model.IsValid());
		}

		void Write(const std::string& relativePath, const std::vector<uint8_t>& data) const
		{
			REQUIRE(FileSystem::WriteBytes(Assets / FileSystem::FromUTF8(relativePath), data));
		}

		AssetHandle Get(std::string_view key) const { return DeriveSubAssetHandle(Model, key); }

		template<typename T>
		Ref<T> Load(std::string_view key) const
		{
			const Ref<Asset> asset = Manager->LoadAssetSync(Get(key));
			return asset && asset->GetType() == T::GetStaticType() ? std::static_pointer_cast<T>(asset) : nullptr;
		}

		// Imports the model in the background if a file it reads changed, as the file watcher does, and applies the result.
		void Refresh()
		{
			QueueRefresh();
			Manager->WaitForImports();
			Settle();
		}

		void QueueRefresh() const
		{
			std::string error;
			REQUIRE_MESSAGE(Manager->SetImportSettingsInBackground(Model, nlohmann::json::object(), &error), error);
		}

		// Lets reloads finish.
		void Settle() const
		{
			CHECK(Tests::WaitUntil([&]()
			{
				Manager->Update();
				return !Manager->HasPendingLoads();
			}, std::chrono::milliseconds(15000)));
		}
	};

}

TEST_SUITE("Asset.ModelClips")
{
	TEST_CASE("Importing a model again reloads only the parts that changed")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipReload");
		const Ref<Mesh> mesh = project.Load<Mesh>("Mesh/0");
		const Ref<Skeleton> skeleton = project.Load<Skeleton>("Skeleton");
		const Ref<AnimationClip> wave = project.Load<AnimationClip>("Animation/Wave");
		const Ref<AnimationClip> reach = project.Load<AnimationClip>("Animation/Reach");
		REQUIRE(mesh);
		REQUIRE(skeleton);
		REQUIRE(wave);
		REQUIRE(reach);

		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		document["animations"][0]["samplers"][0]["interpolation"] = "STEP";
		project.Write("Arm.gltf", ToBytes(document));
		project.Refresh();
		const Ref<AnimationClip> stepped = project.Load<AnimationClip>("Animation/Wave");
		REQUIRE(stepped);
		CHECK(stepped != wave);
		CHECK(stepped->GetChannels()[0].Interpolation == AnimationInterpolation::Step);
		CHECK(project.Load<AnimationClip>("Animation/Reach") == reach);
		CHECK(project.Load<Mesh>("Mesh/0") == mesh);
		CHECK(project.Load<Skeleton>("Skeleton") == skeleton);

		// Known across sessions too: the first import after opening the project still knows what is stored.
		project.Open();
		const Ref<Mesh> reopened = project.Load<Mesh>("Mesh/0");
		const Ref<AnimationClip> reopenedWave = project.Load<AnimationClip>("Animation/Wave");
		project.Write("Arm.gltf", Tests::CreateSkinnedArmGltf());
		project.Refresh();
		CHECK(project.Load<Mesh>("Mesh/0") == reopened);
		CHECK(project.Load<AnimationClip>("Animation/Wave") != reopenedWave);

		// An import that is asked for loads everything again.
		REQUIRE(project.Manager->ReimportAsset(project.Model));
		project.Settle();
		CHECK(project.Load<Mesh>("Mesh/0") != reopened);
	}

	TEST_CASE("Assets loaded from an import that was replaced before it was applied are loaded again")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipReplaced");
		auto getHeight = [&]()
		{
			const Ref<Mesh> mesh = project.Load<Mesh>("Mesh/0");
			return mesh ? mesh->GetBounds().Max.y : -1.0f;
		};
		Tests::SkinnedArmOptions options;
		options.ArmatureScale = 0.5f;
		project.Write("Arm.gltf", Tests::CreateSkinnedArmGltf(options));
		const std::string before = JsonUtils::GetString(project.Manager->GetImportRecord(project.Model).value(), "SourceHash");
		project.QueueRefresh();
		REQUIRE(Tests::WaitUntil([&]() { return JsonUtils::GetString(project.Manager->GetImportRecord(project.Model).value(), "SourceHash") != before; },
			std::chrono::milliseconds(15000)));
		// Stored, not applied (no Update ran): what loads now reads the new form.
		REQUIRE(getHeight() == doctest::Approx(4.0f));

		project.Write("Arm.gltf", Tests::CreateSkinnedArmGltf());
		project.Refresh();
		CHECK(getHeight() == doctest::Approx(2.0f));
	}
}
