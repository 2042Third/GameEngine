#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/RobotGaitKeys.h"
#include "Animation/SkinnedGltf.h"
#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationClipSetup.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationController.h"
#include "Strata/Animation/AnimationControllerUpgrade.h"
#include "Strata/Animation/ClipAnalysis.h"
#include "Strata/Animation/ClipMirror.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Asset/GltfImporter.h"
#include "Strata/Asset/ModelClipFiles.h"
#include "Strata/Core/Base64.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"
#include "Strata/Scene/SceneServices.h"
#include "TestHelpers.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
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

	// The arm's document with its nodes in the opposite order: the same skeleton, other indices.
	nlohmann::json ReverseNodes(nlohmann::json document)
	{
		const size_t count = document["nodes"].size();
		const auto turn = [count](nlohmann::json& index) { index = count - 1 - index.get<size_t>(); };
		std::reverse(document["nodes"].begin(), document["nodes"].end());
		for (nlohmann::json& node : document["nodes"])
		{
			if (!node.contains("children"))
				continue;
			for (nlohmann::json& child : node["children"])
				turn(child);
		}
		for (nlohmann::json& root : document["scenes"][0]["nodes"])
			turn(root);
		for (nlohmann::json& animation : document["animations"])
		{
			for (nlohmann::json& channel : animation["channels"])
				turn(channel["target"]["node"]);
		}
		return document;
	}

	// The bones and animations of an arm without its mesh, as Blender's exporter writes clips alone.
	nlohmann::json RemoveMesh(nlohmann::json document)
	{
		document.erase("meshes");
		document.erase("skins");
		document["nodes"][0] = { { "name", "Arm" } };
		return document;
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

		explicit ArmProject(const std::string& name, const std::vector<uint8_t>& model = Tests::CreateSkinnedArmGltf())
			: Root(Tests::CreateTemporaryDirectory(name)), Assets(Root / "Assets")
		{
			Write("Arm.gltf", model);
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

		ModelClipOrigin GetOrigin(std::string_view key) const { return GltfImporter::FindClipOrigin(Manager->GetImportRecord(Model).value(), key); }

		// What the model itself is stored as.
		std::vector<uint8_t> ReadStoredModel() const { return FileSystem::ReadBytes(Root / ".strata" / "Cache" / (Model.ToString() + ".bin")).value(); }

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

		void QueueRefresh(const nlohmann::json& settings = nlohmann::json::object()) const
		{
			std::string error;
			REQUIRE_MESSAGE(Manager->SetImportSettingsInBackground(Model, settings, &error), error);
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
		// The clips it ships carry the mark of their version: a new Blender file made of them is told from an edit by it.
		const std::optional<std::vector<uint8_t>> shipped = FileSystem::ReadBytes(sample / "Assets" / "Models" / "Robot" / "RobotExpressive.glb.stkeys");
		REQUIRE(shipped);
		const std::optional<ModelClipFile> steps = ModelClipFile::Deserialize(*shipped, &error);
		REQUIRE_MESSAGE(steps, error);
		CHECK(steps->Clips.size() == 3);
		for (const ModelClip& clip : steps->Clips)
			CHECK_MESSAGE((clip.Origin == ModelClipOrigin::Blender) != clip.Fingerprint.empty(), clip.Name);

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

	TEST_CASE("Clips from Blender and mirrored ones know the robot's steps, as its hand-made setups do, and its own clips stay silent")
	{
		ScopedJobSystem jobs;
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("ModelClipSteps");
		std::string error;
		const std::filesystem::path sample = Tests::CopySampleProject("ThirdPerson", &error);
		REQUIRE_MESSAGE(!sample.empty(), error);
		EditorAssetManagerSpecification specification;
		specification.AssetDirectory = root / "Assets";
		specification.CacheDirectory = root / "Cache";
		specification.WatchFiles = false;
		const std::filesystem::path model = specification.AssetDirectory / "Robot.glb";
		const std::optional<std::vector<uint8_t>> robotBytes = FileSystem::ReadBytes(sample / "Assets" / "Models" / "Robot" / "RobotExpressive.glb");
		REQUIRE(robotBytes);
		REQUIRE(FileSystem::WriteBytes(model, *robotBytes));
		// It comes with the .meta of a project from before there was the setting Clip Steps.
		const std::optional<nlohmann::json> meta = JsonUtils::Parse(FileSystem::ReadText(sample / "Assets" / "Models" / "Robot" / "RobotExpressive.glb.meta").value_or(std::string()));
		REQUIRE(meta);
		REQUIRE_FALSE((*meta)["ImportSettings"].contains("ClipSteps"));
		REQUIRE(FileSystem::WriteText(FileSystem::FromUTF8(FileSystem::ToUTF8(model) + ".meta"), JsonUtils::Dump(*meta)));

		// Beside the model: its walk as if it came from Blender, and the mirror images of its walk, its run and its wave.
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Walk Again", "Walk Again", *robotBytes));
		file.Clips.back().Action = "Walking";
		for (const std::string source : { "Walking", "Running", "Wave" })
		{
			file.Clips.push_back(Tests::CreateMirroredClip(source + " Mirrored", source));
		}
		REQUIRE(FileSystem::WriteBytes(FileSystem::FromUTF8(FileSystem::ToUTF8(model) + ".stkeys"), file.Serialize()));
		const Ref<EditorAssetManager> manager = CreateRef<EditorAssetManager>(specification);
		manager->Scan();
		const AssetHandle robot = manager->FindAssetByPath("Robot.glb");
		REQUIRE(robot.IsValid());
		const auto load = [&](const std::string& key) { return manager->LoadAssetSync(DeriveSubAssetHandle(robot, key)); };
		const auto loadClip = [&](const std::string& name)
		{
			const Ref<AnimationClip> clip = std::dynamic_pointer_cast<AnimationClip>(load("Animation/" + name));
			REQUIRE_MESSAGE(clip, name);
			return clip;
		};
		const Ref<Skeleton> skeleton = std::dynamic_pointer_cast<Skeleton>(load("Skeleton"));
		REQUIRE(skeleton);
		const ClipAnalysis analysis(*skeleton);
		CHECK(skeleton->GetJointName(analysis.GetLeftFoot()) == "Foot.L");
		CHECK(skeleton->GetJointName(analysis.GetRightFoot()) == "Foot.R");

		std::string stepping;
		for (AssetHandle handle : manager->GetImportInfo(robot).SubAssets)
		{
			const std::optional<AssetMetadata> metadata = manager->GetMetadata(handle);
			REQUIRE(metadata);
			if (metadata->Type != AssetType::AnimationClip || GltfImporter::FindClipOrigin(manager->GetImportRecord(robot).value(), metadata->SubAssetKey) != ModelClipOrigin::Model)
				continue;
			const Ref<AnimationClip> clip = std::dynamic_pointer_cast<AnimationClip>(manager->LoadAssetSync(handle));
			REQUIRE(clip);
			CHECK(clip->GetFacts() == nullptr); // An existing game hears nothing new
			CHECK(clip->GetSyncTrack().GetEventCount() == 1);
			std::string reason;
			if (analysis.Analyze(*clip, &reason))
				stepping += (stepping.empty() ? "" : " ") + metadata->Name;
			else
				MESSAGE(metadata->Name, ": ", reason);
		}
		CHECK(stepping == "Running Walking");

		// What the sample's setups mark by hand, around the loop: the footstep sounds, the landings, which lie a little later, and
		// the walk's passing moments (the run's are marked by another rule, where the knees pass).
		using Hand = std::tuple<std::string, std::string, bool>;
		for (const auto& [name, document, passing] : { Hand("Walking", "Robot.Walk.stclip", true), Hand("Running", "Robot.Run.stclip", false) })
		{
			CAPTURE(name);
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(sample / "Assets" / "Animations" / document);
			REQUIRE(bytes);
			const Ref<AnimationClipSetup> setup = AnimationClipSetup::Deserialize(*bytes, &error);
			REQUIRE_MESSAGE(setup, error);
			const Ref<AnimationClip> clip = loadClip(name);
			const std::optional<ClipFacts> facts = analysis.Analyze(*clip);
			REQUIRE(facts);
			REQUIRE(facts->Feet.size() == 4);
			for (const AnimationClipEvent& event : setup->GetData().FindSyncTrack()->Events)
			{
				if (!passing && (event.Foot == FootPhase::LeftFootPassing || event.Foot == FootPhase::RightFootPassing))
					continue;
				const auto mark = std::find_if(facts->Feet.begin(), facts->Feet.end(), [&event](const ClipFootMark& other) { return other.Phase == event.Foot; });
				REQUIRE(mark != facts->Feet.end());
				const float apart = std::abs(mark->Time - event.StartTime);
				const std::string phase = FootPhaseToString(event.Foot);
				CAPTURE(phase);
				MESSAGE(name, " ", phase, ": measured ", mark->Time, ", by hand ", event.StartTime);
				CHECK(std::min(apart, clip->GetDuration() - apart) < 0.085f);
			}
			const auto footsteps = std::find_if(setup->GetData().Tracks.begin(), setup->GetData().Tracks.end(), [](const AnimationEventTrack& track) { return track.Name == "Footsteps"; });
			REQUIRE(footsteps != setup->GetData().Tracks.end());
			REQUIRE(footsteps->Events.size() == 2);
			for (const AnimationClipEvent& footstep : footsteps->Events)
			{
				float nearest = clip->GetDuration();
				for (const ClipFootMark& mark : facts->Feet)
				{
					const float apart = std::abs(mark.Time - footstep.StartTime);
					if (mark.Phase == FootPhase::LeftFootDown || mark.Phase == FootPhase::RightFootDown)
						nearest = std::min({ nearest, apart, clip->GetDuration() - apart });
				}
				CHECK(nearest < 0.045f);
			}
			// It faces +z, at about 3.7 and 6.4 of its 4.4 unit tall figure's units per second.
			CHECK(std::abs(facts->GroundVelocity.x) < 0.1f * facts->GroundVelocity.y);
			MESSAGE(name, " covers ", facts->GetGroundSpeed(), " units per second");

			// The mirror image lands the other foot at the same time and goes the same way on the other side.
			const ClipFacts* mirrored = loadClip(name + " Mirrored")->GetFacts();
			REQUIRE(mirrored);
			CHECK(glm::length(mirrored->GroundVelocity - glm::vec2(-facts->GroundVelocity.x, facts->GroundVelocity.y)) < 0.02f * facts->GetGroundSpeed());
			for (const ClipFootMark& mark : facts->Feet)
			{
				const FootPhase other = static_cast<FootPhase>((static_cast<int>(mark.Phase) + 2) % 4);
				const auto image = std::find_if(mirrored->Feet.begin(), mirrored->Feet.end(), [other](const ClipFootMark& candidate) { return candidate.Phase == other; });
				REQUIRE(image != mirrored->Feet.end());
				CHECK(std::abs(image->Time - mark.Time) < 0.03f);
			}
		}

		const Ref<AnimationClip> again = loadClip("Walk Again");
		REQUIRE(again->GetFacts());
		CHECK(*again->GetFacts() == *analysis.Analyze(*loadClip("Walking")));
		CHECK(again->GetSyncTrack().GetEventCount() == 4);
		CHECK(loadClip("Wave Mirrored")->GetFacts() == nullptr);
	}

	TEST_CASE("Clip Steps gives the robot's own walk and run their steps and leaves its 12 other clips alone; new files have it on")
	{
		ScopedJobSystem jobs;
		std::string error;
		const std::filesystem::path sample = Tests::CopySampleProject("ThirdPerson", &error);
		REQUIRE_MESSAGE(!sample.empty(), error);
		const std::optional<std::vector<uint8_t>> robotBytes = FileSystem::ReadBytes(sample / "Assets" / "Models" / "Robot" / "RobotExpressive.glb");
		REQUIRE(robotBytes);
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("ModelClipOwnSteps");
		EditorAssetManagerSpecification specification;
		specification.AssetDirectory = root / "Assets";
		specification.CacheDirectory = root / "Cache";
		specification.WatchFiles = false;
		// A new file, without a .meta.
		REQUIRE(FileSystem::WriteBytes(specification.AssetDirectory / "Robot.glb", *robotBytes));
		const Ref<EditorAssetManager> manager = CreateRef<EditorAssetManager>(specification);
		manager->Scan();
		const AssetHandle robot = manager->FindAssetByPath("Robot.glb");
		REQUIRE(robot.IsValid());
		const auto listSteps = [&]()
		{
			std::string stepping;
			size_t others = 0;
			for (AssetHandle handle : manager->GetImportInfo(robot).SubAssets)
			{
				const std::optional<AssetMetadata> metadata = manager->GetMetadata(handle);
				if (!metadata || metadata->Type != AssetType::AnimationClip)
					continue;
				const Ref<AnimationClip> clip = std::dynamic_pointer_cast<AnimationClip>(manager->LoadAssetSync(handle));
				REQUIRE(clip);
				if (clip->GetFacts())
					stepping += (stepping.empty() ? "" : " ") + metadata->Name;
				else
					others++;
			}
			return fmt::format("{}, {} others", stepping, others);
		};
		CHECK(manager->GetImportSettings(robot)["ClipSteps"] == true);
		CHECK(listSteps() == "Running Walking, 12 others");
		REQUIRE_MESSAGE(manager->SetImportSettings(robot, { { "ClipSteps", false } }, &error), error);
		CHECK(listSteps() == ", 14 others");
		// The setting is the file's own from then on, whatever a new one would get.
		REQUIRE(manager->ReimportAsset(robot));
		CHECK(manager->GetImportSettings(robot)["ClipSteps"] == false);
	}

	TEST_CASE("Feet the settings name are the skeleton's, and names the model does not have say so")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipFeet");
		const auto getFeet = [&]() { return project.Load<Skeleton>("Skeleton")->GetFeet(); };
		CHECK(getFeet()[0] == c_NoJoint);
		project.QueueRefresh({ { "LeftFoot", "Elbow" }, { "RightFoot", "Ankle" } });
		project.Manager->WaitForImports();
		project.Settle();
		CHECK(project.HasWarning("the model has no joint 'Ankle'"));
		// An arm has no feet by its names either, which is said in place of a promise.
		CHECK(project.HasWarning("no joint is called foot or ankle"));
		CHECK(getFeet()[0] == c_NoJoint);
		// Two joints of one chain are no two feet.
		project.QueueRefresh({ { "LeftFoot", "Elbow" }, { "RightFoot", "Shoulder" } });
		project.Manager->WaitForImports();
		project.Settle();
		CHECK(project.HasWarning("hangs from the other one"));
		// The blanks around a typed name are not part of it.
		project.QueueRefresh({ { "LeftFoot", " Elbow " }, { "RightFoot", "Shoulder " } });
		project.Manager->WaitForImports();
		project.Settle();
		CHECK(project.HasWarning("hangs from the other one"));
		project.QueueRefresh({ { "LeftFoot", "Elbow" }, { "RightFoot", "" } });
		project.Manager->WaitForImports();
		project.Settle();
		CHECK(project.HasWarning("Right Foot is empty, and both have to be named"));
		project.QueueRefresh({ { "LeftFoot", "" }, { "RightFoot", "" } });
		project.Manager->WaitForImports();
		project.Settle();
		CHECK_FALSE(project.HasWarning("Left Foot"));
	}

	TEST_CASE("The robot's walk is drafted to its sides and back, and its drafts follow the walk like mirrored clips")
	{
		ScopedJobSystem jobs;
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("ModelClipDrafts");
		std::string error;
		const std::filesystem::path sample = Tests::CopySampleProject("ThirdPerson", &error);
		REQUIRE_MESSAGE(!sample.empty(), error);
		EditorAssetManagerSpecification specification;
		specification.AssetDirectory = root / "Assets";
		specification.CacheDirectory = root / "Cache";
		specification.WatchFiles = false;
		const std::filesystem::path model = specification.AssetDirectory / "Robot.glb";
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(sample / "Assets" / "Models" / "Robot" / "RobotExpressive.glb");
		REQUIRE(bytes);
		REQUIRE(FileSystem::WriteBytes(model, *bytes));
		const std::filesystem::path clips = FileSystem::FromUTF8(FileSystem::ToUTF8(model) + ".stkeys");
		ModelClipFile file;
		const std::vector<ModelOwnClip> own = { { "Walking", "Walking" }, { "Running", "Running" }, { "Wave", "Wave" } };
		REQUIRE(file.AddDraft("Walking", "Left", {}, own, &error) == "Left");
		REQUIRE(file.AddMirror("Left", "Right", own, &error) == "Right");
		REQUIRE(file.AddDraft("Walking", "Diagonal", { .Turn = 45.0f, .Stride = 0.8f }, own, &error) == "Diagonal");
		REQUIRE(file.AddDraft("Walking", "Back", { .Turn = 180.0f, .Stride = 0.9f, .HipTurn = 0.0f }, own, &error) == "Back");
		REQUIRE(file.AddDraft("Wave", "Never", {}, own, &error) == "Never"); // A wave takes no steps
		REQUIRE(FileSystem::WriteBytes(clips, file.Serialize()));
		const Ref<EditorAssetManager> manager = CreateRef<EditorAssetManager>(specification);
		manager->Scan();
		const AssetHandle robot = manager->FindAssetByPath("Robot.glb");
		REQUIRE(robot.IsValid());
		const auto load = [&](const std::string& key) { return manager->LoadAssetSync(DeriveSubAssetHandle(robot, key)); };
		const auto loadClip = [&](const std::string& name)
		{
			const Ref<AnimationClip> clip = std::dynamic_pointer_cast<AnimationClip>(load("Animation/" + name));
			REQUIRE_MESSAGE(clip, name);
			return clip;
		};
		const Ref<Skeleton> skeleton = std::dynamic_pointer_cast<Skeleton>(load("Skeleton"));
		REQUIRE(skeleton);
		CHECK_FALSE(manager->GetMetadata(DeriveSubAssetHandle(robot, "Animation/Never")));
		const std::vector<std::string> warnings = manager->GetImportInfo(robot).Warnings;
		CHECK(std::count_if(warnings.begin(), warnings.end(), [](const std::string& warning) { return warning.find("'Never'") != std::string::npos; }) == 1);
		CHECK(std::none_of(warnings.begin(), warnings.end(), [](const std::string& warning) { return warning.find("'Left'") != std::string::npos; }));
		const nlohmann::json record = manager->GetImportRecord(robot).value();
		CHECK(GltfImporter::FindClipOrigin(record, "Animation/Left") == ModelClipOrigin::Draft);
		CHECK(GltfImporter::FindClipSource(record, "Animation/Left") == "Walking");
		CHECK(GltfImporter::FindClipSource(record, "Animation/Right") == "Left");
		CHECK(GltfImporter::FindClipDraft(record, "Animation/Diagonal") == ClipDraftSettings { .Turn = 45.0f, .Stride = 0.8f });
		CHECK_FALSE(GltfImporter::FindClipDraft(record, "Animation/Right"));

		// It goes where it says, as far as its steps, in time with the walk.
		const std::optional<ClipFacts> walk = ClipAnalysis(*skeleton).Analyze(*loadClip("Walking"));
		REQUIRE(walk);
		const float speed = walk->GetGroundSpeed();
		const auto checkWay = [&](const std::string& name, const glm::vec2& way)
		{
			const ClipFacts* facts = loadClip(name)->GetFacts();
			REQUIRE_MESSAGE(facts, name);
			MESSAGE(name, " covers ", facts->GroundVelocity.x, ", ", facts->GroundVelocity.y, " of the walk's ", speed, " units per second");
			CHECK(glm::length(facts->GroundVelocity - way * speed) < 0.08f * speed);
			CHECK(facts->Feet.size() == walk->Feet.size());
		};
		checkWay("Left", { 0.65f, 0.0f });
		checkWay("Right", { -0.65f, 0.0f });
		checkWay("Diagonal", { 0.8f * std::sqrt(0.5f), 0.8f * std::sqrt(0.5f) });
		checkWay("Back", { 0.0f, -0.9f });

		// The left foot stays the left one: its smallest distance to the left of the other, in the 4.4 unit tall figure's units.
		const auto measureApart = [&](const std::string& name)
		{
			const Ref<AnimationClip> clip = loadClip(name);
			float apart = std::numeric_limits<float>::max();
			for (int step = 0; step <= 240; step++)
			{
				std::vector<JointPose> pose = skeleton->GetRestPose();
				clip->Sample(clip->Bind(*skeleton), clip->GetDuration() * static_cast<float>(step) / 240.0f, pose);
				std::vector<glm::mat4> transforms(pose.size());
				skeleton->ComputeModelTransforms(pose, transforms);
				apart = std::min(apart, transforms[skeleton->FindJoint("Foot.L")][3].x - transforms[skeleton->FindJoint("Foot.R")][3].x);
			}
			MESSAGE(name, " keeps its feet ", apart, " units apart");
			return apart;
		};
		CHECK(measureApart("Left") > 0.1f);
		CHECK(measureApart("Right") > 0.1f);
		CHECK(measureApart("Diagonal") > 0.3f);

		// While the other foot swings, the one that stands stays flat on the ground and slides evenly against the way the clip goes. Its
		// legs are 1.5 units long.
		const auto checkStance = [&](const std::string& name)
		{
			const Ref<AnimationClip> clip = loadClip(name);
			const ClipFacts* facts = clip->GetFacts();
			REQUIRE(facts);
			for (const auto& [joint, phase, other] : { std::tuple("Foot.L", FootPhase::LeftFootDown, FootPhase::RightFootDown), std::tuple("Foot.R", FootPhase::RightFootDown, FootPhase::LeftFootDown) })
			{
				const auto find = [facts](FootPhase wanted) { return std::find_if(facts->Feet.begin(), facts->Feet.end(), [wanted](const ClipFootMark& mark) { return mark.Phase == wanted; })->Time; };
				const float from = find(phase);
				const float until = find(other) + (find(other) < from ? clip->GetDuration() : 0.0f);
				glm::vec3 first(0.0f);
				float lowest = std::numeric_limits<float>::max();
				float highest = std::numeric_limits<float>::lowest();
				float slid = 0.0f;
				for (int step = 0; step <= 40; step++)
				{
					const float time = glm::mix(from, until, 0.2f + 0.6f * static_cast<float>(step) / 40.0f);
					std::vector<JointPose> pose = skeleton->GetRestPose();
					clip->Sample(clip->Bind(*skeleton), std::fmod(time, clip->GetDuration()), pose);
					std::vector<glm::mat4> transforms(pose.size());
					skeleton->ComputeModelTransforms(pose, transforms);
					const glm::vec3 foot = glm::vec3(transforms[skeleton->FindJoint(joint)][3]) + glm::vec3(facts->GroundVelocity.x, 0.0f, facts->GroundVelocity.y) * time;
					if (step == 0)
						first = foot;
					lowest = std::min(lowest, foot.y);
					highest = std::max(highest, foot.y);
					slid = std::max(slid, glm::length(glm::vec2(foot.x - first.x, foot.z - first.z)));
				}
				MESSAGE(name, ": ", std::string(joint), " stands within ", highest - lowest, " units of height and slides ", slid);
				CHECK(highest - lowest < 0.1f);
				CHECK(slid < 0.3f); // The walk itself is that uneven
			}
		};
		checkStance("Left");
		checkStance("Right");

		// Shorter steps: only this draft and its mirror image change.
		const std::vector<uint8_t> left = loadClip("Left")->Serialize();
		const std::vector<uint8_t> back = loadClip("Back")->Serialize();
		REQUIRE(file.SetDraft("Left", { .Stride = 0.4f }, &error));
		REQUIRE(FileSystem::WriteBytes(clips, file.Serialize()));
		REQUIRE_MESSAGE(manager->SetImportSettingsInBackground(robot, nlohmann::json::object(), &error), error);
		manager->WaitForImports();
		CHECK(Tests::WaitUntil([&]() { manager->Update(); return !manager->HasPendingLoads(); }, std::chrono::milliseconds(15000)));
		CHECK(loadClip("Left")->Serialize() != left);
		CHECK(loadClip("Back")->Serialize() == back);
		checkWay("Left", { 0.4f, 0.0f });
		checkWay("Right", { -0.4f, 0.0f });
	}

	TEST_CASE("A clip from Blender starts at 0 wherever its action lies on the timeline")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipStart");
		const float duration = project.Load<AnimationClip>("Animation/Wave")->GetDuration();
		const std::vector<uint8_t> keys = CreateClipKeys("Wave", 0, "Elbow", false);
		nlohmann::json document = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(keys.data()), keys.size())).value();
		// Its 31 keys two seconds later.
		std::vector<float> times;
		for (int key = 0; key <= 30; key++)
			times.push_back(2.0f + static_cast<float>(key) / 30.0f);
		document["animations"][0]["samplers"][0]["input"] = Tests::AddGltfAccessor(document, times, "SCALAR", 1);
		// The wrist joins half a second after the elbow.
		const size_t joining = Tests::AddGltfAccessor(document, { 2.5f, 3.0f }, "SCALAR", 1);
		const size_t moves = Tests::AddGltfAccessor(document, { 0.0f, 0.5f, 0.0f, 0.0f, 0.75f, 0.0f }, "VEC3", 3);
		document["animations"][0]["samplers"].push_back({ { "input", joining }, { "output", moves }, { "interpolation", "LINEAR" } });
		document["animations"][0]["channels"].push_back({ { "sampler", 1 }, { "target", { { "node", 4 }, { "path", "translation" } } } });
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Late", "Wave", ToBytes(document)));
		project.WriteClips(file);
		project.Refresh();
		const Ref<AnimationClip> late = project.Load<AnimationClip>("Animation/Late");
		REQUIRE(late);
		CHECK(late->GetTimes(late->GetChannels()[0]).front() == 0.0f);
		CHECK(late->GetDuration() == doctest::Approx(duration));
		REQUIRE(late->GetChannels().size() == 2);
		CHECK(late->GetTimes(late->GetChannels()[1]).front() == doctest::Approx(0.5f));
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

	TEST_CASE("What plays takes a clip's new keys where it is and keeps its state, its parameters and its events")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipPlaying");
		// Beside the model, one that stays as it is: what the changed one must keep doing.
		project.Write("Reference.gltf", Tests::CreateSkinnedArmGltf());
		project.Manager->Scan();
		const AssetHandle reference = project.Manager->FindAssetByPath("Reference.gltf");
		REQUIRE(reference.IsValid());
		const auto createController = [&](AssetHandle model, const std::string& name)
		{
			AnimationControllerData data;
			data.Parameters = { AnimationParameter { "Speed", AnimationParameterType::Float, 0.0f } };
			data.States = { AnimationState { "Reaching", DeriveSubAssetHandle(model, "Animation/Reach"), 1.0f, true, {} },
				AnimationState { "Waving", DeriveSubAssetHandle(model, "Animation/Wave"), 1.0f, true, {} } };
			AnimationTransition transition;
			transition.From = 0;
			transition.To = 1;
			transition.Conditions = { AnimationCondition { 0, AnimationConditionMode::Greater, 0.5f } };
			transition.Duration = 0.1f;
			data.Transitions = { transition };
			nlohmann::json document = JsonUtils::Parse(AnimationControllerUpgrade::Upgrade(data, {}).Document).value();
			Tests::AddStateGraphEvent(document, "Waving", "Stride");
			project.Write(name, ToBytes(document));
			project.Manager->Scan();
			const AssetHandle controller = project.Manager->FindAssetByPath(name);
			REQUIRE(project.Manager->LoadAssetSync(controller));
			return controller;
		};

		struct ActiveManager
		{
			explicit ActiveManager(const Ref<AssetManagerBase>& manager) { AssetManager::SetActive(manager); }
			~ActiveManager() { AssetManager::SetActive(nullptr); }
		} active(project.Manager);
		const Ref<Scene> scene = CreateRef<Scene>("Playing");
		const auto createAnimator = [&](const std::string& name, AssetHandle model, AssetHandle controller)
		{
			Entity entity = scene->CreateEntity(name);
			AnimatorComponent& animator = entity.AddComponent<AnimatorComponent>();
			animator.Skeleton = DeriveSubAssetHandle(model, "Skeleton");
			animator.Controller = controller;
			animator.Clip = DeriveSubAssetHandle(model, "Animation/Wave");
			return entity;
		};
		// Each kind of player: a graph, and an Animator with a clip alone.
		const std::vector<std::pair<Entity, Entity>> players = {
			{ createAnimator("Graph", project.Model, createController(project.Model, "Arm.stanimator")), createAnimator("Graph Reference", reference, createController(reference, "Reference.stanimator")) },
			{ createAnimator("Clip", project.Model, UUID::Null()), createAnimator("Clip Reference", reference, UUID::Null()) } };
		scene->OnRuntimeStart(SceneRuntimeMode::Play);
		IAnimatorControl* control = scene->GetService<IAnimatorControl>();
		IAnimationEventSource* events = scene->GetService<IAnimationEventSource>();
		REQUIRE(control);
		REQUIRE(events);
		uint32_t strides = 0;
		uint32_t referenceStrides = 0;
		const AnimationEventListenerID listener = events->AddAnimationEventListener([&](const AnimationEventInfo& info)
		{
			if (info.Name == "Stride")
				(info.AnimatorID == players[0].first.GetUUID() ? strides : referenceStrides)++;
		});
		const auto frame = [&]()
		{
			project.Manager->Update();
			scene->OnUpdateRuntime(1.0f / 60.0f);
		};
		const auto getWrist = [&](Entity animator)
		{
			const std::optional<glm::mat4> transform = control->GetJointTransform(animator, "Wrist");
			return transform ? glm::vec3((*transform)[3]) : glm::vec3(0.0f);
		};
		// Both are in Waving once everything is loaded.
		CHECK(control->SetFloat(players[0].first, "Speed", 1.0f));
		CHECK(control->SetFloat(players[0].second, "Speed", 1.0f));
		REQUIRE(Tests::WaitUntil([&]()
		{
			frame();
			return !project.Manager->HasPendingLoads() && std::all_of(players.begin(), players.end(), [&](const std::pair<Entity, Entity>& pair)
			{
				return control->GetNormalizedTime(pair.first) > 0.0f && control->GetNormalizedTime(pair.second) > 0.0f && !control->IsInTransition(pair.first);
			}) && control->GetCurrentState(players[0].first) == "Waving";
		}, std::chrono::milliseconds(15000)));
		for (int index = 0; index < 20; index++)
			frame();
		// Loads may have let one start a few frames before the other: from here on the distance stays.
		std::vector<float> ahead;
		for (const auto& [changed, unchanged] : players)
			ahead.push_back(control->GetNormalizedTime(changed) - control->GetNormalizedTime(unchanged));
		const int64_t stridesAhead = static_cast<int64_t>(strides) - static_cast<int64_t>(referenceStrides);
		REQUIRE(strides > 0);

		// The elbow bent forward for the whole clip instead of waving sideways.
		nlohmann::json document = RemoveMesh(Tests::CreateSkinnedArmDocument());
		const float half = std::sqrt(0.5f);
		const size_t times = Tests::AddGltfAccessor(document, { 0.0f, 1.0f }, "SCALAR", 1);
		const size_t values = Tests::AddGltfAccessor(document, { half, 0, 0, half, half, 0, 0, half }, "VEC4", 4);
		document["animations"][0]["samplers"][0] = { { "input", times }, { "output", values }, { "interpolation", "LINEAR" } };
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Wave", "Wave", ToBytes(document)));
		std::string error;
		REQUIRE_MESSAGE(project.Manager->WriteCompanion(project.Model, ModelClipFile::c_Extension, file.Serialize(), std::nullopt, &error), error);
		const auto isBentForward = [&](Entity animator) { return glm::length(getWrist(animator) - glm::vec3(0.0f, 1.0f, 1.0f)) < 1e-3f; };
		uint32_t left = 0; // Frames in which something else than the pose changed
		const auto check = [&]()
		{
			frame();
			for (size_t index = 0; index < players.size(); index++)
			{
				const auto& [changed, unchanged] = players[index];
				const float distance = control->GetNormalizedTime(changed) - control->GetNormalizedTime(unchanged) - ahead[index];
				left += std::abs(distance) > 1e-3f || control->IsInTransition(changed) || control->GetCurrentState(changed) != control->GetCurrentState(unchanged) ? 1 : 0;
			}
			left += static_cast<int64_t>(strides) - static_cast<int64_t>(referenceStrides) != stridesAhead ? 1 : 0;
		};
		CHECK(Tests::WaitUntil([&]() { check(); return isBentForward(players[0].first) && isBentForward(players[1].first); }, std::chrono::milliseconds(15000)));
		for (int index = 0; index < 90; index++)
			check();
		CHECK(left == 0);
		CHECK(isBentForward(players[0].first));
		CHECK(isBentForward(players[1].first));
		CHECK(std::abs(getWrist(players[0].second).z) < 1e-3f);
		CHECK(control->GetCurrentState(players[0].first) == "Waving");
		events->RemoveAnimationEventListener(listener);
		scene->OnRuntimeStop();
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
		ModelClip gone;
		gone.Key = "Gone";
		gone.Name = "Gone";
		gone.Origin = ModelClipOrigin::Draft;
		gone.DraftOf = "Nod";
		file.Clips.push_back(gone);
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach");
		CHECK(project.GetInterpolation("Animation/Wave") == AnimationInterpolation::Linear);
		CHECK(project.HasWarning("moves 'Knee'"));
		CHECK(project.HasWarning("The keys of the clip 'Reach' from Blender were not imported"));
		CHECK(project.HasWarning("The keys of the clip 'Nod' from Blender were not imported"));
		CHECK(project.HasWarning("mirrors 'Nod'"));
		CHECK(project.HasWarning("is drafted from 'Nod'"));
		CHECK(project.HasWarning("The model's own clip plays as 'Reach' instead"));
		// What people are told is what plays.
		CHECK(project.GetOrigin("Animation/Wave") == ModelClipOrigin::Model);
		CHECK(project.GetOrigin("Animation/Reach") == ModelClipOrigin::Model);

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

	TEST_CASE("Rotation keys that Blender's exporter negated play like the others, as the model's own clip and from a clip file")
	{
		ScopedJobSystem jobs;
		const Tests::CubicTurn turn(true);
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		const size_t times = Tests::AddGltfAccessor(document, turn.Times, "SCALAR", 1);
		const size_t values = Tests::AddGltfAccessor(document, turn.Values, "VEC4", 4);
		document["animations"][0]["samplers"][0] = { { "input", times }, { "output", values }, { "interpolation", "CUBICSPLINE" } };
		ArmProject project("ModelClipNegated", ToBytes(document));
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Nod", "Wave", ToBytes(RemoveMesh(document))));
		file.Clips.back().Name = "Nod";
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.Manager->GetImportInfo(project.Model).Warnings.empty());
		const Ref<Skeleton> skeleton = project.Load<Skeleton>("Skeleton");
		REQUIRE(skeleton);
		for (const char* key : { "Animation/Wave", "Animation/Nod" })
		{
			CAPTURE(key);
			const Ref<AnimationClip> clip = project.Load<AnimationClip>(key);
			REQUIRE(clip);
			REQUIRE(clip->GetChannels()[0].Interpolation == AnimationInterpolation::CubicSpline);
			CHECK(Tests::CubicTurn::MeasureError(*clip, *skeleton, skeleton->FindJoint("Elbow")) < 1e-5f);
		}
	}

	TEST_CASE("A clip's keys are found by the action's name and move joints by theirs, at the model's Scale")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipNames");
		project.QueueRefresh({ { "Scale", 2.0 } });
		project.Manager->WaitForImports();
		const Ref<AnimationClip> own = project.Load<AnimationClip>("Animation/Reach");
		const Ref<Skeleton> skeleton = project.Load<Skeleton>("Skeleton");
		REQUIRE(own);
		REQUIRE(skeleton);
		// The export holds Wave too, before the one asked for, and lists the bones the other way around.
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Grab", "Reach", ToBytes(ReverseNodes(RemoveMesh(Tests::CreateSkinnedArmDocument())))));
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.Manager->GetImportInfo(project.Model).Warnings.empty());
		REQUIRE(project.GetOrigin("Animation/Grab") == ModelClipOrigin::Blender);
		const Ref<AnimationClip> clip = project.Load<AnimationClip>("Animation/Grab");
		REQUIRE(clip);
		REQUIRE(clip->GetChannels().size() == own->GetChannels().size());
		std::vector<JointPose> expected = skeleton->GetRestPose();
		std::vector<JointPose> actual = expected;
		own->Sample(own->Bind(*skeleton), 1.3f, expected);
		clip->Sample(clip->Bind(*skeleton), 1.3f, actual);
		CHECK(expected[skeleton->FindJoint("Shoulder")].Translation.x == doctest::Approx(2.0f));
		for (size_t joint = 0; joint < expected.size(); joint++)
		{
			CAPTURE(joint);
			CHECK(glm::length(actual[joint].Translation - expected[joint].Translation) < 1e-5f);
			CHECK(std::abs(glm::dot(actual[joint].Rotation, expected[joint].Rotation)) > 0.99999f);
		}
	}

	TEST_CASE("The model plays its own first usable clip by default, whatever lies beside it")
	{
		ScopedJobSystem jobs;
		// Wave's key times do not increase, so it cannot be used: the model alone starts with Reach.
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		const size_t times = Tests::AddGltfAccessor(document, std::vector<float>(31, 0.0f), "SCALAR", 1);
		document["animations"][0]["samplers"][0]["input"] = times;
		ArmProject project("ModelClipDefault", ToBytes(document));
		REQUIRE(project.ListClips() == "Reach=Reach");
		const std::vector<uint8_t> alone = project.ReadStoredModel();
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Wave", "Wave", CreateClipKeys("Wave")));
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach");
		CHECK(project.ReadStoredModel() == alone);
		REQUIRE(project.Manager->ReimportAsset(project.Model));
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach");
		CHECK(project.ReadStoredModel() == alone);
	}

	TEST_CASE("Clips beside a model that has no joints say why they do nothing")
	{
		ScopedJobSystem jobs;
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		document.erase("skins");
		document.erase("animations");
		document["nodes"][0].erase("skin");
		ArmProject project("ModelClipStatic", ToBytes(document));
		CHECK(project.Manager->GetImportInfo(project.Model).Warnings.empty());
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		project.WriteClips(file);
		project.Refresh();
		CHECK(project.ListClips().empty());
		CHECK(project.HasWarning("the model has no joints"));
	}

	TEST_CASE("An import knows whether a file of clips also brings a camera or a light")
	{
		ScopedJobSystem jobs;
		nlohmann::json document = RemoveMesh(Tests::CreateSkinnedArmDocument());
		ArmProject project("ModelClipCamera", ToBytes(document));
		REQUIRE(project.ListClips() == "Wave=Wave Reach=Reach");
		CHECK_FALSE(GltfImporter::HasCamerasOrLights(project.Manager->GetImportRecord(project.Model).value()));
		document["cameras"] = nlohmann::json::array({ { { "type", "perspective" }, { "perspective", { { "yfov", 0.8 }, { "znear", 0.1 } } } } });
		document["nodes"][0]["camera"] = 0;
		project.Write("Arm.gltf", ToBytes(document));
		project.Refresh();
		CHECK(GltfImporter::HasCamerasOrLights(project.Manager->GetImportRecord(project.Model).value()));
	}

	TEST_CASE("An import knows whether a model has bones to pose, and the Blender file its clips come from")
	{
		ScopedJobSystem jobs;
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		ArmProject project("ModelClipBones", ToBytes(document));
		CHECK(GltfImporter::HasBones(project.Manager->GetImportRecord(project.Model).value()));
		CHECK(GltfImporter::FindBlend(project.Manager->GetImportRecord(project.Model).value()).empty());
		ModelClipFile file;
		file.Blend = "Arm.blend";
		project.WriteClips(file);
		project.Refresh();
		CHECK(GltfImporter::FindBlend(project.Manager->GetImportRecord(project.Model).value()) == "Arm.blend");
		// Animated nodes without a skin are no bones, whether the file has a mesh or not.
		project.Write("Arm.gltf", ToBytes(RemoveMesh(document)));
		project.Refresh();
		CHECK_FALSE(GltfImporter::HasBones(project.Manager->GetImportRecord(project.Model).value()));
	}

	TEST_CASE("Changing clips keeps the model's meshes, materials, textures and the model itself loaded, and only clips look changed")
	{
		ScopedJobSystem jobs;
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		document["images"] = nlohmann::json::array({ { { "name", "Skin" }, { "uri", "data:image/png;base64," + Base64::Encode(Tests::CreateSolidPNG(4, 4, 200, 20, 20)) } } });
		document["textures"] = nlohmann::json::array({ { { "source", 0 } } });
		document["materials"] = nlohmann::json::array({ { { "name", "Skin" }, { "pbrMetallicRoughness", { { "baseColorTexture", { { "index", 0 } } } } } } });
		document["meshes"][0]["primitives"][0]["material"] = 0;
		const size_t vertices = document["accessors"][0]["count"].get<size_t>();
		document["meshes"][0]["primitives"][0]["attributes"]["TEXCOORD_0"] = Tests::AddGltfAccessor(document, std::vector<float>(vertices * 2, 0.5f), "VEC2", 2);
		ArmProject project("ModelClipObjects", ToBytes(document));

		std::vector<std::pair<AssetHandle, Ref<Asset>>> loaded = { { project.Model, project.Manager->LoadAssetSync(project.Model) } };
		std::vector<AssetType> types;
		for (const AssetHandle handle : project.Manager->GetImportInfo(project.Model).SubAssets)
		{
			loaded.emplace_back(handle, project.Manager->LoadAssetSync(handle));
			types.push_back(project.Manager->GetAssetType(handle));
		}
		for (const AssetType type : { AssetType::Mesh, AssetType::Material, AssetType::Texture, AssetType::Skeleton, AssetType::AnimationClip })
			REQUIRE(std::find(types.begin(), types.end(), type) != types.end());
		std::vector<uint64_t> stamps;
		for (const auto& [handle, asset] : loaded)
		{
			REQUIRE(asset);
			stamps.push_back(project.Manager->GetContentStamp(handle));
		}

		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Wave", "Wave", CreateClipKeys("Wave")));
		project.WriteClips(file);
		project.Refresh();
		for (size_t index = 0; index < loaded.size(); index++)
		{
			const auto& [handle, asset] = loaded[index];
			CAPTURE(project.Manager->GetMetadata(handle)->Name);
			const bool changed = handle == project.Get("Animation/Wave");
			CHECK((project.Manager->LoadAssetSync(handle) == asset) != changed);
			CHECK((project.Manager->GetContentStamp(handle) == stamps[index]) != changed);
		}
	}

	TEST_CASE("An asset that could not be loaded is loaded again after an import that stored the same")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipSecondChance");
		REQUIRE(FileSystem::Remove(project.Root / ".strata" / "Cache" / (project.Get("Mesh/0").ToString() + ".bin")));
		CHECK_FALSE(project.Load<Mesh>("Mesh/0"));
		REQUIRE(project.Manager->GetAssetState(project.Get("Mesh/0")) == AssetState::Failed);
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		document["animations"][0]["samplers"][0]["interpolation"] = "STEP";
		project.Write("Arm.gltf", ToBytes(document));
		project.Refresh();
		CHECK(project.Manager->GetAssetState(project.Get("Mesh/0")) != AssetState::Failed);
		CHECK(project.Load<Mesh>("Mesh/0"));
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

	TEST_CASE("The link to a Blender file goes on naming the same file when the model or its folder moves")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipLinkMoves");
		ModelClipFile file;
		file.Blend = "Arm.blend";
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		project.WriteClips(file);
		project.Write("Arm.blend", { 1 });
		project.Refresh();
		const std::vector<uint8_t> original = FileSystem::ReadBytes(project.Assets / "Arm.gltf.stkeys").value();
		std::string error;
		// A move imports the model again in the background, and Windows replaces no file that the import is reading.
		const auto settle = [&]()
		{
			REQUIRE(Tests::WaitUntil([&]() { project.Manager->Update(); return !project.Manager->HasPendingImports(); }, std::chrono::milliseconds(15000)));
		};
		// What the import knows, and the file beside the model at that place.
		const auto readLink = [&](const std::string& path)
		{
			settle();
			const std::string link = GltfImporter::FindBlend(project.Manager->GetImportRecord(project.Model).value());
			CHECK(ModelClipFile::Deserialize(FileSystem::ReadBytes(project.Assets / (path + ".stkeys")).value()).value().Blend == link);
			CHECK(project.ListClips() == "Wave=Wave Reach=Reach Nod=Nod");
			return link;
		};
		const auto move = [&](const std::string& to) { REQUIRE_MESSAGE(project.Manager->MoveAsset(project.Model, to, &error), error); };
		const auto moveFolder = [&](const std::string& from, const std::string& to) { REQUIRE_MESSAGE(project.Manager->MoveFolder(from, to, &error), error); };
		move("Limb.gltf");
		CHECK(readLink("Limb.gltf") == "Arm.blend");
		move("Heroes/Big/Arm.gltf");
		CHECK(readLink("Heroes/Big/Arm.gltf") == "../../Arm.blend");
		// Its folder moves without the file, then with it.
		moveFolder("Heroes", "Characters/New/Heroes");
		CHECK(readLink("Characters/New/Heroes/Big/Arm.gltf") == "../../../../Arm.blend");
		moveFolder("Characters/New/Heroes", "Heroes");
		settle();
		REQUIRE(FileSystem::Rename(project.Assets / "Arm.blend", project.Assets / "Heroes" / "Arm.blend"));
		file.Blend = "../Arm.blend";
		project.WriteClips(file, "Heroes/Big/Arm.gltf.stkeys");
		project.Refresh();
		moveFolder("Heroes", "Things");
		CHECK(readLink("Things/Big/Arm.gltf") == "../Arm.blend");
		moveFolder("Things", "Heroes");
		settle();
		// Back where it was, byte for byte: undoing a move leaves nothing changed.
		REQUIRE(FileSystem::Rename(project.Assets / "Heroes" / "Arm.blend", project.Assets / "Arm.blend"));
		file.Blend = "../../Arm.blend";
		project.WriteClips(file, "Heroes/Big/Arm.gltf.stkeys");
		project.Refresh();
		move("Arm.gltf");
		CHECK(readLink("Arm.gltf") == "Arm.blend");
		CHECK(FileSystem::ReadBytes(project.Assets / "Arm.gltf.stkeys") == original);

		// Another program moves the model alone, then both files.
		const auto moveOutside = [&](const std::string& from, const std::string& to)
		{
			REQUIRE(FileSystem::CreateDirectories((project.Assets / to).parent_path()));
			for (const char* extension : { "", ".meta" })
				REQUIRE(FileSystem::Rename(project.Assets / (from + extension), project.Assets / (to + extension)));
		};
		moveOutside("Arm.gltf", "One/Arm.gltf");
		project.Manager->Scan();
		project.Refresh();
		CHECK(readLink("One/Arm.gltf") == "../Arm.blend");
		moveOutside("One/Arm.gltf", "Two/Deep/Arm.gltf");
		REQUIRE(FileSystem::Rename(project.Assets / "Arm.blend", project.Assets / "Two" / "Arm.blend"));
		project.Manager->Scan();
		project.Refresh();
		CHECK(readLink("Two/Deep/Arm.gltf") == "../Arm.blend");

		// Damaged keys would be lost by writing the file again: it stays as it is.
		std::vector<uint8_t> damaged = FileSystem::ReadBytes(project.Assets / "Two/Deep/Arm.gltf.stkeys").value();
		damaged.back() ^= 0xFF;
		project.Write("Two/Deep/Arm.gltf.stkeys", damaged);
		project.Refresh();
		move("Arm.gltf");
		CHECK(FileSystem::ReadBytes(project.Assets / "Arm.gltf.stkeys") == damaged);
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

	TEST_CASE("A folder takes the clips of its models to the trash and back, and another program can move both files")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipFolders");
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		project.WriteClips(file);
		project.Refresh();
		const std::string clips = "Wave=Wave Reach=Reach Nod=Nod";
		std::string error;
		REQUIRE_MESSAGE(project.Manager->MoveAsset(project.Model, "Models/Arm.gltf", &error), error);
		TrashedAssets trashed;
		REQUIRE_MESSAGE(project.Manager->MoveToTrash("Models", trashed, &error), error);
		CHECK_FALSE(FileSystem::Exists(project.Assets / "Models"));
		REQUIRE_MESSAGE(project.Manager->RestoreFromTrash(trashed, &error), error);
		CHECK(FileSystem::ReadBytes(project.Assets / "Models/Arm.gltf.stkeys") == file.Serialize());
		CHECK(project.ListClips() == clips);

		for (const char* extension : { "", ".meta", ".stkeys" })
			REQUIRE(FileSystem::Rename(project.Assets / (std::string("Models/Arm.gltf") + extension), project.Assets / (std::string("Limb.gltf") + extension)));
		project.Manager->Scan();
		CHECK(project.Manager->GetMetadata(project.Model)->Path == "Limb.gltf");
		CHECK(project.ListClips() == clips);
		file.Clips[0].Name = "Bow";
		project.WriteClips(file, "Limb.gltf.stkeys");
		project.Refresh();
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach Nod=Bow");
	}

	TEST_CASE("A model that also reads a buffer file is imported again with its clips when their folder moves")
	{
		ScopedJobSystem jobs;
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		const std::string uri = document["buffers"][0]["uri"].get<std::string>();
		const std::vector<uint8_t> buffer = Base64::Decode(std::string_view(uri).substr(uri.find(',') + 1)).value();
		document["buffers"][0]["uri"] = "Arm.bin";
		ArmProject project("ModelClipBuffer");
		project.Write("Arm.bin", buffer);
		project.Write("Here/Arm.bin", buffer);
		project.Write("Arm.gltf", ToBytes(document));
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		project.WriteClips(file);
		project.Refresh();
		REQUIRE(project.ListClips() == "Wave=Wave Reach=Reach Nod=Nod");
		std::string error;
		REQUIRE_MESSAGE(project.Manager->MoveAsset(project.Model, "Here/Arm.gltf", &error), error);
		project.Refresh();
		REQUIRE_MESSAGE(project.Manager->MoveFolder("Here", "There", &error), error);
		project.Manager->WaitForImports();
		CHECK(FileSystem::Exists(project.Assets / "There/Arm.gltf.stkeys"));
		CHECK(JsonUtils::GetString(project.Manager->GetImportRecord(project.Model).value(), "Source") == "There/Arm.gltf");
		CHECK(project.Manager->GetImportInfo(project.Model).Error.empty());
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach Nod=Nod");
	}

#if defined(ST_PLATFORM_WINDOWS)
	// Elsewhere a file that is open can be moved, and nothing else makes this one rename fail.
	TEST_CASE("When the clips cannot be moved, the model stays where it is")
	{
		ScopedJobSystem jobs;
		ArmProject project("ModelClipHeld");
		ModelClipFile file;
		file.Clips.push_back(CreateBlenderClip("Nod", "Nod", CreateClipKeys("Nod")));
		project.WriteClips(file);
		project.Refresh();
		std::string error;
		TrashedAssets trashed;
		const auto isWhole = [&]()
		{
			return FileSystem::Exists(project.Assets / "Arm.gltf") && FileSystem::Exists(project.Assets / "Arm.gltf.meta") && FileSystem::Exists(project.Assets / "Arm.gltf.stkeys")
				&& project.Manager->GetMetadata(project.Model).value_or(AssetMetadata()).Path == "Arm.gltf";
		};
		{
			const std::ifstream held(project.Assets / "Arm.gltf.stkeys", std::ios::binary);
			REQUIRE(held);
			CHECK_FALSE(project.Manager->MoveAsset(project.Model, "Limb.gltf", &error));
			CHECK_FALSE(error.empty());
			CHECK(isWhole());
			CHECK_FALSE(FileSystem::Exists(project.Assets / "Limb.gltf"));
			CHECK_FALSE(FileSystem::Exists(project.Assets / "Limb.gltf.meta"));
			CHECK_FALSE(project.Manager->MoveToTrash("Arm.gltf", trashed, &error));
			CHECK(isWhole());
		}
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach Nod=Nod");
		REQUIRE_MESSAGE(project.Manager->MoveToTrash("Arm.gltf", trashed, &error), error);
		std::filesystem::path inTrash;
		for (const auto& entry : std::filesystem::recursive_directory_iterator(trashed.Entry))
		{
			if (entry.path().extension() == ".stkeys")
				inTrash = entry.path();
		}
		REQUIRE_FALSE(inTrash.empty());
		{
			const std::ifstream held(inTrash, std::ios::binary);
			REQUIRE(held);
			CHECK_FALSE(project.Manager->RestoreFromTrash(trashed, &error));
			CHECK_FALSE(FileSystem::Exists(project.Assets / "Arm.gltf"));
			CHECK_FALSE(FileSystem::Exists(project.Assets / "Arm.gltf.meta"));
		}
		REQUIRE_MESSAGE(project.Manager->RestoreFromTrash(trashed, &error), error);
		CHECK(isWhole());
		CHECK(project.ListClips() == "Wave=Wave Reach=Reach Nod=Nod");
	}
#endif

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
		std::optional<EditorAssetManager::CompanionFile> companion = project.Manager->GetCompanion(project.Model, ModelClipFile::c_Extension);
		REQUIRE(companion);
		std::optional<std::vector<uint8_t>> read;
		REQUIRE(companion->Read(read));
		CHECK(read == bytes);
		// A program that reads the file for a moment, as virus scanners do, does not keep it from being written.
		{
			std::ifstream reader(companion->GetPath(), std::ios::binary);
			REQUIRE(reader);
			std::thread closes([&reader]()
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(80));
				reader.close();
			});
			const bool written = companion->Write(bytes, bytes, &error);
			closes.join();
			CHECK_MESSAGE(written, error);
		}
#if defined(ST_PLATFORM_WINDOWS)
		// One that never lets go does, and the file stays as it was. (Elsewhere a file that is read can be replaced.)
		{
			std::ifstream reader(companion->GetPath(), std::ios::binary);
			REQUIRE(reader);
			std::vector<uint8_t> other = bytes;
			other.push_back('\n');
			CHECK_FALSE(companion->Write(other, bytes, &error));
			CHECK_MESSAGE(error.find("Could not write 'Arm.gltf.stkeys'") != std::string::npos, error);
		}
		REQUIRE(companion->Read(read));
		CHECK(read == bytes);
#endif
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
