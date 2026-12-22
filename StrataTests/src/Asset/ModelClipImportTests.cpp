#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/ClipMirror.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Asset/GltfImporter.h"
#include "Strata/Asset/ModelClipFiles.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Renderer/Mesh.h"
#include "TestHelpers.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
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

	// The keys of a clip as Blender's exporter writes them: the bones and one animation, no meshes. `clip` is one of the arm's
	// animations, `bone` the elbow's name, and `stepped` tells its first channel from the model's own.
	std::vector<uint8_t> CreateClipKeys(const std::string& action, size_t clip = 0, const std::string& bone = "Elbow", bool stepped = true)
	{
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		nlohmann::json animation = document["animations"][clip];
		animation["name"] = action;
		if (stepped)
			animation["samplers"][0]["interpolation"] = "STEP";
		document["animations"] = nlohmann::json::array({ animation });
		document.erase("meshes");
		document.erase("skins");
		document["nodes"][0] = { { "name", "Arm" } };
		document["nodes"][3]["name"] = bone;
		return ToBytes(document);
	}

	ModelClip CreateBlenderClip(const std::string& key, const std::string& name, std::vector<uint8_t> keys)
	{
		ModelClip clip;
		clip.Key = key;
		clip.Name = name;
		clip.Action = name;
		clip.Origin = ModelClipOrigin::Blender;
		clip.Fingerprint = "1";
		clip.Keys = std::move(keys);
		return clip;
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

		void WriteClips(const ModelClipFile& file, const std::string& relativePath = "Arm.gltf.stkeys") const { Write(relativePath, file.Serialize()); }

		// The clips' sub-asset keys with their names, in order ("Wave=Wave Reach=Reach").
		std::string ListClips() const
		{
			std::string list;
			for (AssetHandle handle : Manager->GetImportInfo(Model).SubAssets)
			{
				const std::optional<AssetMetadata> metadata = Manager->GetMetadata(handle);
				if (metadata && metadata->Type == AssetType::AnimationClip)
					list += (list.empty() ? "" : " ") + metadata->SubAssetKey.substr(std::string("Animation/").size()) + "=" + metadata->Name;
			}
			return list;
		}

		bool HasWarning(std::string_view text) const
		{
			const std::vector<std::string> warnings = Manager->GetImportInfo(Model).Warnings;
			return std::any_of(warnings.begin(), warnings.end(), [text](const std::string& warning) { return warning.find(text) != std::string::npos; });
		}

		AnimationInterpolation GetInterpolation(std::string_view key) const
		{
			const Ref<AnimationClip> clip = Load<AnimationClip>(key);
			REQUIRE(clip);
			return clip->GetChannels()[0].Interpolation;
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

	TEST_CASE("Clips beside a model replace, add, rename and mirror its clips, and only clips load again")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipMerge");
		const std::vector<AssetHandle> before = project.Manager->GetImportInfo(project.Model).SubAssets;
		const Ref<Mesh> mesh = project.Load<Mesh>("Mesh/0");
		const Ref<Skeleton> skeleton = project.Load<Skeleton>("Skeleton");
		const Ref<AnimationClip> reach = project.Load<AnimationClip>("Animation/Reach");
		REQUIRE(project.ListClips() == "Wave=Wave Reach=Reach");
		REQUIRE(project.GetInterpolation("Animation/Wave") == AnimationInterpolation::Linear);

		// Replaced, with its handle.
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Wave", "Wave", CreateClipKeys("Wave")));
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.Manager->GetImportInfo(project.Model).SubAssets == before);
		CHECK(project.GetInterpolation("Animation/Wave") == AnimationInterpolation::Step);
		CHECK(project.Load<Mesh>("Mesh/0") == mesh);
		CHECK(project.Load<Skeleton>("Skeleton") == skeleton);
		CHECK(project.Load<AnimationClip>("Animation/Reach") == reach);
		CHECK(project.Manager->GetImportInfo(project.Model).Warnings.empty());
		const nlohmann::json record = project.Manager->GetImportRecord(project.Model).value();
		CHECK(GltfImporter::FindClipOrigin(record, "Animation/Wave") == ModelClipOrigin::Blender);
		CHECK(GltfImporter::FindClipOrigin(record, "Animation/Reach") == ModelClipOrigin::Model);
		CHECK(GltfImporter::FindOwnClips(record) == std::vector<ModelOwnClip> { { "Wave", "Wave" }, { "Reach", "Reach" } });

		// Renamed, edited and added, with a mirrored one: keys and handles stay, names are what people see.
		const std::vector<ModelOwnClip> own = GltfImporter::FindOwnClips(record);
		REQUIRE(file.Rename("Wave", "Hello", own));
		REQUIRE(file.Rename("Reach", "Grab", own));
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		const std::string mirror = file.AddMirror("Wave", "Hello Left", own);
		REQUIRE_FALSE(mirror.empty());
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Hello Reach=Grab Nod=Nod " + mirror + "=Hello Left");
		CHECK(project.Load<Mesh>("Mesh/0") == mesh);
		const Ref<AnimationClip> mirrored = project.Load<AnimationClip>("Animation/" + mirror);
		const Ref<AnimationClip> hello = project.Load<AnimationClip>("Animation/Wave");
		REQUIRE(mirrored);
		REQUIRE(hello);
		std::vector<JointPose> pose = skeleton->GetRestPose();
		std::vector<JointPose> mirroredPose = pose;
		hello->Sample(hello->Bind(*skeleton), 0.4f, pose);
		mirrored->Sample(mirrored->Bind(*skeleton), 0.4f, mirroredPose);
		const JointIndex elbow = skeleton->FindJoint("Elbow");
		REQUIRE(elbow != c_NoJoint);
		CHECK(std::abs(pose[elbow].Rotation.z) > 0.1f);
		CHECK(mirroredPose[elbow].Rotation.z == doctest::Approx(-pose[elbow].Rotation.z).epsilon(0.01));

		// The file goes: the model has its own clips again.
		REQUIRE(FileSystem::Remove(project.Assets / "Arm.gltf.stkeys"));
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach");
		CHECK(project.Manager->GetImportInfo(project.Model).SubAssets == before);
		CHECK(project.GetInterpolation("Animation/Wave") == AnimationInterpolation::Linear);
		CHECK(project.Load<Mesh>("Mesh/0") == mesh);
	}

	TEST_CASE("The sample's robot keeps every handle beside its clips, and its mirrored clips are mirror images")
	{
		ScopedJobSystem jobs;
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("ModelClipRobot");
		std::string error;
		const std::filesystem::path sample = Tests::CopySampleProject("ThirdPerson", &error);
		REQUIRE_MESSAGE(!sample.empty(), error);
		EditorAssetManagerSpecification specification;
		specification.AssetDirectory = root / "Assets";
		specification.CacheDirectory = root / "Cache";
		specification.WatchFiles = false;
		const std::filesystem::path model = specification.AssetDirectory / "Robot.glb";
		for (const std::string extension : { "", ".meta" })
		{
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(sample / "Assets" / "Models" / "Robot" / ("RobotExpressive.glb" + extension));
			REQUIRE(bytes);
			REQUIRE(FileSystem::WriteBytes(FileSystem::FromUTF8(FileSystem::ToUTF8(model) + extension), *bytes));
		}
		const Ref<EditorAssetManager> manager = CreateRef<EditorAssetManager>(specification);
		manager->Scan();
		const AssetHandle robot = manager->FindAssetByPath("Robot.glb");
		REQUIRE(robot.IsValid());
		const std::vector<AssetHandle> before = manager->GetImportInfo(robot).SubAssets;
		const std::vector<std::string> warnings = manager->GetImportInfo(robot).Warnings;

		// Every clip of the robot, and its mirror image.
		ModelClipFile file;
		std::vector<std::string> names;
		for (AssetHandle handle : before)
		{
			const std::optional<AssetMetadata> metadata = manager->GetMetadata(handle);
			REQUIRE(metadata);
			if (metadata->Type != AssetType::AnimationClip)
				continue;
			names.push_back(metadata->Name);
			ModelClip mirror;
			mirror.Key = metadata->Name + " Mirrored";
			mirror.Name = mirror.Key;
			mirror.Origin = ModelClipOrigin::Mirror;
			mirror.MirrorOf = metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size());
			file.Clips.push_back(mirror);
		}
		REQUIRE(names.size() == 14);
		REQUIRE(FileSystem::WriteBytes(FileSystem::FromUTF8(FileSystem::ToUTF8(model) + ".stkeys"), file.Serialize()));
		REQUIRE_MESSAGE(manager->SetImportSettingsInBackground(robot, nlohmann::json::object(), &error), error);
		manager->WaitForImports();
		manager->Update();
		const AssetImportInfo info = manager->GetImportInfo(robot);
		CHECK(info.Warnings == warnings);
		REQUIRE(info.SubAssets.size() == before.size() + names.size());
		for (AssetHandle handle : before)
			CHECK(std::find(info.SubAssets.begin(), info.SubAssets.end(), handle) != info.SubAssets.end());

		const auto load = [&](const std::string& key) { return manager->LoadAssetSync(DeriveSubAssetHandle(robot, key)); };
		const Ref<Skeleton> skeleton = std::static_pointer_cast<Skeleton>(load("Skeleton"));
		REQUIRE(skeleton);
		const std::vector<std::string>& joints = skeleton->GetJointNames();
		const std::vector<JointIndex> partners = ClipMirror::FindPartners(joints);
		const auto getPositions = [&](const AnimationClip& clip, float time)
		{
			std::vector<JointPose> pose = skeleton->GetRestPose();
			clip.Sample(clip.Bind(*skeleton), time, pose);
			std::vector<glm::mat4> transforms(pose.size());
			skeleton->ComputeModelTransforms(pose, transforms);
			return transforms;
		};
		// The figure is 4.4 units tall. Its two sides are not built the same, so the hands keep a little of the difference.
		float legs = 0.0f;
		float rest = 0.0f;
		for (const std::string& name : names)
		{
			const Ref<AnimationClip> clip = std::static_pointer_cast<AnimationClip>(load("Animation/" + name));
			const Ref<AnimationClip> mirrored = std::static_pointer_cast<AnimationClip>(load("Animation/" + name + " Mirrored"));
			REQUIRE(clip);
			REQUIRE(mirrored);
			for (int step = 0; step <= 24; step++)
			{
				const float time = clip->GetDuration() * static_cast<float>(step) / 24.0f;
				const std::vector<glm::mat4> source = getPositions(*clip, time);
				const std::vector<glm::mat4> image = getPositions(*mirrored, time);
				for (size_t joint = 0; joint < source.size(); joint++)
				{
					// The poles only aim the knees: no vertex follows them.
					if (joints[joint].find("Pole") != std::string::npos)
						continue;
					glm::vec3 expected = source[partners[joint]][3];
					expected.x = -expected.x;
					const float distance = glm::length(glm::vec3(image[joint][3]) - expected);
					const bool isLeg = joints[joint].find("Leg") != std::string::npos || joints[joint].starts_with("Foot");
					float& largest = isLeg ? legs : rest;
					largest = std::max(largest, distance);
				}
			}
		}
		MESSAGE("Largest distances from the mirror image: legs ", legs, ", the rest ", rest);
		CHECK(legs < 0.02f);
		CHECK(rest < 0.13f);
	}

	TEST_CASE("Importing the clips alone leaves what importing the whole model makes")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipKept");
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Wave", "Hello", CreateClipKeys("Hello", 0, "Knee")));
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.HasWarning("moves 'Knee'"));
		const auto read = [&]()
		{
			std::vector<std::vector<uint8_t>> stored;
			std::vector<AssetHandle> handles = project.Manager->GetImportInfo(project.Model).SubAssets;
			handles.push_back(project.Model);
			for (AssetHandle handle : handles)
				stored.push_back(FileSystem::ReadBytes(project.Root / ".strata" / "Cache" / (handle.ToString() + ".bin")).value());
			return stored;
		};
		const nlohmann::json alone = project.Manager->GetImportRecord(project.Model).value();
		const std::vector<std::vector<uint8_t>> aloneStored = read();
		REQUIRE(project.Manager->ReimportAsset(project.Model));
		const nlohmann::json whole = project.Manager->GetImportRecord(project.Model).value();
		CHECK(JsonUtils::Dump(whole["SubAssets"]) == JsonUtils::Dump(alone["SubAssets"]));
		for (const char* key : { "Warnings", "CompanionWarnings", "CompanionDetails", "StoredHash", "SourceHash", "References", "Bounds" })
			CHECK_MESSAGE(JsonUtils::Dump(whole[key]) == JsonUtils::Dump(alone[key]), key);
		CHECK(whole["Dependencies"].size() == alone["Dependencies"].size());
		CHECK(read() == aloneStored);
	}

	TEST_CASE("Clips that cannot be used leave the model its own and say why")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipBroken");
		ModelClipFile file;
		// Nothing of the first one's bones is in the model; the second's keys are no glTF; the third names a file.
		nlohmann::json external = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(CreateClipKeys("Nod").data()), CreateClipKeys("Nod").size())).value();
		external["buffers"][0]["uri"] = "Secret.bin";
		file.Clips.push_back(CreateBlenderClip("Wave", "Wave", CreateClipKeys("Wave", 0, "Knee")));
		file.Clips.push_back(CreateBlenderClip("Reach", "Reach", { 1, 2, 3 }));
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", ToBytes(external)));
		ModelClip lost;
		lost.Key = "Lost";
		lost.Name = "Lost";
		lost.Origin = ModelClipOrigin::Mirror;
		lost.MirrorOf = "Nod";
		file.Clips.push_back(lost);
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach");
		CHECK(project.GetInterpolation("Animation/Wave") == AnimationInterpolation::Linear);
		CHECK(project.HasWarning("moves 'Knee'"));
		CHECK(project.HasWarning("The keys of the clip 'Reach' from Blender were not imported"));
		CHECK(project.HasWarning("The keys of the clip 'Nod' from Blender were not imported"));
		CHECK(project.HasWarning("mirrors 'Nod'"));

		// Unreadable and newer files.
		project.Write("Arm.gltf.stkeys", { 'n', 'o', 'n', 'e' });
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach");
		CHECK(project.HasWarning("The clips in 'Arm.gltf.stkeys' were not imported"));
		std::vector<uint8_t> newer = file.Serialize();
		newer[4] = 200;
		project.Write("Arm.gltf.stkeys", newer);
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach");
		CHECK(project.HasWarning("newer"));
	}

	TEST_CASE("The clips go with their model when it moves, is copied, deleted and restored, without a new import")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipTravel");
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		project.WriteClips(file);
		project.Refresh();
		REQUIRE(project.ListClips() == "Wave=Wave Reach=Reach Nod=Nod");
		const std::string clips = "Wave=Wave Reach=Reach Nod=Nod";
		// An import would record the place it read the model at.
		const auto isImportedAt = [&](const std::string& path)
		{
			return JsonUtils::GetString(project.Manager->GetImportRecord(project.Model).value(), "Source") == path;
		};
		const auto isAt = [&](const std::string& path) { return FileSystem::Exists(project.Assets / path) && FileSystem::Exists(project.Assets / (path + ".stkeys")); };

		std::string error;
		REQUIRE_MESSAGE(project.Manager->MoveAsset(project.Model, "Models/Limb.gltf", &error), error);
		CHECK(isAt("Models/Limb.gltf"));
		CHECK_FALSE(FileSystem::Exists(project.Assets / "Arm.gltf.stkeys"));
		CHECK_FALSE(project.Manager->HasPendingImports());
		REQUIRE_MESSAGE(project.Manager->MoveFolder("Models", "Things", &error), error);
		CHECK(isAt("Things/Limb.gltf"));
		CHECK_FALSE(project.Manager->HasPendingImports());
		project.Manager->Scan();
		CHECK(isImportedAt("Arm.gltf"));
		CHECK(project.ListClips() == clips);

		// Something else in the way would become the model's.
		project.Write("Other.gltf.stkeys", file.Serialize());
		CHECK_FALSE(project.Manager->MoveAsset(project.Model, "Other.gltf", &error));
		CHECK(error.find("'Other.gltf.stkeys' is there already") != std::string::npos);
		CHECK(isAt("Things/Limb.gltf"));

		// To the trash and back.
		TrashedAssets trashed;
		REQUIRE_MESSAGE(project.Manager->MoveToTrash("Things/Limb.gltf", trashed, &error), error);
		CHECK_FALSE(FileSystem::Exists(project.Assets / "Things/Limb.gltf.stkeys"));
		project.Write("Things/Limb.gltf.stkeys", { 1 });
		CHECK_FALSE(project.Manager->RestoreFromTrash(trashed, &error));
		REQUIRE(FileSystem::Remove(project.Assets / "Things/Limb.gltf.stkeys"));
		REQUIRE_MESSAGE(project.Manager->RestoreFromTrash(trashed, &error), error);
		CHECK(isAt("Things/Limb.gltf"));
		CHECK_FALSE(project.Manager->HasPendingImports());
		CHECK(isImportedAt("Arm.gltf"));
		CHECK(project.ListClips() == clips);

		// A change is found at the new place.
		file.Clips[0].Name = "Bow";
		project.WriteClips(file, "Things/Limb.gltf.stkeys");
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach Nod=Bow");
		CHECK(isImportedAt("Things/Limb.gltf"));

		// Copies: from another project's folder, beside a leftover with the same name, and a folder.
		const std::filesystem::path outside = project.Root / "Outside";
		REQUIRE(FileSystem::WriteBytes(outside / "Limb.gltf", Tests::CreateSkinnedArmGltf()));
		REQUIRE(FileSystem::WriteBytes(outside / "Limb.gltf.stkeys", file.Serialize()));
		project.Write("Copies/Limb.gltf.stkeys", { 1 });
		const AssetHandle copy = project.Manager->ImportExternalFile(outside / "Limb.gltf", "Copies", &error);
		REQUIRE_MESSAGE(copy.IsValid(), error);
		CHECK(isAt("Copies/Limb (1).gltf"));
		CHECK(project.Manager->GetMetadata(DeriveSubAssetHandle(copy, "Animation/Nod")).has_value());
		ExternalImportRequest request;
		request.Directories = { outside };
		const Ref<ExternalImport> import = project.Manager->ImportExternal(request, &error);
		REQUIRE_MESSAGE(import, error);
		REQUIRE(Tests::WaitUntil([&]() { project.Manager->Update(); return import->GetState() == ExternalImportState::Finished; }, std::chrono::milliseconds(15000)));
		CHECK_FALSE(import->HasFailures());
		CHECK(isAt("Outside/Limb.gltf"));

		REQUIRE(project.Manager->DeleteAsset(copy, &error));
		CHECK_FALSE(FileSystem::Exists(project.Assets / "Copies/Limb (1).gltf.stkeys"));
	}

	TEST_CASE("A model moved outside the editor takes its clips along")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipMovedOutside");
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		project.WriteClips(file);
		project.Refresh();
		REQUIRE(FileSystem::Rename(project.Assets / "Arm.gltf", project.Assets / "Limb.gltf"));
		REQUIRE(FileSystem::Rename(project.Assets / "Arm.gltf.meta", project.Assets / "Limb.gltf.meta"));
		project.Manager->Scan();
		CHECK(project.Manager->GetMetadata(project.Model)->Path == "Limb.gltf");
		CHECK(FileSystem::Exists(project.Assets / "Limb.gltf.stkeys"));
		CHECK_FALSE(FileSystem::Exists(project.Assets / "Arm.gltf.stkeys"));
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach Nod=Nod");
	}

	TEST_CASE("Writing the clips checks what is there, imports once and is no news to the file watcher")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipWrite");
		EditorAssetManagerSpecification specification;
		specification.AssetDirectory = project.Assets;
		specification.CacheDirectory = project.Root / ".strata" / "Cache";
		specification.WatchFiles = true;
		project.Manager.reset();
		project.Manager = CreateRef<EditorAssetManager>(specification);
		project.Manager->Scan();

		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		const std::vector<uint8_t> bytes = file.Serialize();
		std::string error;
		CHECK_FALSE(project.Manager->WriteCompanion(project.Model, ".other", bytes, std::nullopt, &error));
		REQUIRE_MESSAGE(project.Manager->WriteCompanion(project.Model, ModelClipFile::c_Extension, bytes, std::nullopt, &error), error);
		CHECK(project.Manager->IsImportPending(project.Model));
		CHECK(Tests::WaitUntil([&]() { project.Manager->Update(); return project.ListClips() == "Wave=Wave Reach=Reach Nod=Nod"; }, std::chrono::milliseconds(15000)));

		// Not over what another program wrote; reading tells the difference between no file and none that can be read.
		CHECK_FALSE(project.Manager->WriteCompanion(project.Model, ModelClipFile::c_Extension, std::nullopt, std::nullopt, &error));
		CHECK(error.find("changed meanwhile") != std::string::npos);
		const std::optional<EditorAssetManager::CompanionFile> companion = project.Manager->GetCompanion(project.Model, ModelClipFile::c_Extension);
		REQUIRE(companion);
		std::optional<std::vector<uint8_t>> read;
		REQUIRE(companion->Read(read));
		CHECK(read == bytes);
		// Another program's change is imported by the watcher.
		file.Clips[0].Name = "Bow";
		project.WriteClips(file);
		CHECK(Tests::WaitUntil([&]() { project.Manager->Update(); return project.ListClips() == "Wave=Wave Reach=Reach Nod=Bow"; }, std::chrono::milliseconds(15000)));
		REQUIRE_MESSAGE(project.Manager->WriteCompanion(project.Model, ModelClipFile::c_Extension, std::nullopt, file.Serialize(), &error), error);
		CHECK_FALSE(FileSystem::Exists(companion->GetPath()));
		REQUIRE(companion->Read(read));
		CHECK_FALSE(read);
		CHECK(Tests::WaitUntil([&]() { project.Manager->Update(); return project.ListClips() == "Wave=Wave Reach=Reach"; }, std::chrono::milliseconds(15000)));

		project.Manager->Close();
		CHECK_FALSE(companion->Write(bytes, std::nullopt, &error));
	}
}

TEST_SUITE("Asset.ModelClips.Sweep")
{
	TEST_CASE("A model imports whatever its clip file holds")
	{
		const GltfImporter importer;
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("ModelClipSweep");
		REQUIRE(FileSystem::WriteBytes(directory / "Arm.gltf", Tests::CreateSkinnedArmGltf()));
		ModelClipFile file;
		// Small keys: a glTF whose every byte matters. The index is JSON whose CRC a corrupted byte breaks; keys likewise.
		file.Clips.push_back(CreateBlenderClip("Wave", "Hello", CreateClipKeys("Hello")));
		const std::vector<uint8_t> keys = file.Clips[0].Keys;
		const auto import = [&](const std::vector<uint8_t>& bytes)
		{
			REQUIRE(FileSystem::WriteBytes(directory / "Arm.gltf.stkeys", bytes));
			ImportContext context;
			context.Handle = UUID(77);
			context.SourcePath = directory / "Arm.gltf";
			context.AssetDirectory = directory;
			context.Settings = importer.GetDefaultSettings(context.SourcePath);
			ImportResult result;
			std::string error;
			CHECK_MESSAGE(importer.ImportCompanions(context, result, &error), error);
			CHECK(result.SubAssets.size() == 2);
		};
		const std::vector<uint8_t> bytes = file.Serialize();
		for (size_t size : Tests::SelectSweepOffsets(bytes.size(), { { 0, 24 } }, 4096, 40))
			import(std::vector<uint8_t>(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size)));
		// Keys with a valid checksum around damaged glTF.
		for (size_t offset : Tests::SelectSweepOffsets(keys.size(), {}, 4096, 60))
		{
			file.Clips[0].Keys = keys;
			file.Clips[0].Keys[offset] ^= 0x55;
			import(file.Serialize());
			file.Clips[0].Keys = std::vector<uint8_t>(keys.begin(), keys.begin() + static_cast<std::ptrdiff_t>(offset));
			import(file.Serialize());
		}
	}
}
