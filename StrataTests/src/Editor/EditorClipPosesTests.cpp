#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/SkinnedGltf.h"
#include "Editor/Blender/ClipPoses.h"
#include "Editor/ModelClipHistory.h"
#include "TestHelpers.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>

#include <cmath>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The elbow turned by `degrees` for `seconds`, the shoulder moved by `travel`.
	Ref<AnimationClip> CreateStillClip(float degrees, float seconds = 1.0f, float travel = 0.0f)
	{
		std::vector<AnimationChannelData> channels;
		channels.push_back(MakeChannel("Elbow", AnimationPath::Rotation, AnimationInterpolation::Linear, { 0.0f, seconds }, Concat({ RotationZ(degrees), RotationZ(degrees) })));
		channels.push_back(MakeChannel("Shoulder", AnimationPath::Translation, AnimationInterpolation::Linear, { 0.0f, seconds }, { travel, 0.0f, 0.0f, travel, 0.0f, 0.0f }));
		std::string error;
		Ref<AnimationClip> clip = AnimationClip::Create("Still", std::move(channels), &error);
		REQUIRE_MESSAGE(clip, error);
		return clip;
	}

	ModelClipFile MakeVersion(const std::string& fingerprint, uint8_t key)
	{
		ModelClipFile file;
		ModelClip& clip = file.Clips.emplace_back();
		clip.Key = clip.Name = clip.Action = "Strafe";
		clip.Origin = ModelClipOrigin::Blender;
		clip.Fingerprint = fingerprint;
		clip.Keys = { key };
		return file;
	}

}

TEST_SUITE("Editor.ClipPoses")
{
	TEST_CASE("Clips are compared by where their joints stand, whatever scale each was imported at")
	{
		const Ref<Skeleton> skeleton = CreateArmSkeleton(); // Two units high
		const Ref<AnimationClip> wave = CreateWaveClip();
		ClipPoses::Difference difference = ClipPoses::Compare({ *wave }, { *wave }, *skeleton, 1.0f, 24.0);
		CHECK(difference.IsWithin(0.0f, 0.001f, 0.0f));

		// The elbow's turn moves the wrist, one unit away from it.
		const Ref<AnimationClip> still = CreateStillClip(10.0f);
		const Ref<AnimationClip> turned = CreateStillClip(13.0f);
		difference = ClipPoses::Compare({ *still }, { *turned }, *skeleton, 1.0f, 24.0);
		CHECK(difference.Degrees == doctest::Approx(3.0f).epsilon(0.01));
		CHECK(difference.Distance == doctest::Approx(2.0f * std::sin(glm::radians(1.5f)) / 2.0f).epsilon(0.01));
		CHECK(difference.Seconds == 0.0f);
		CHECK_FALSE(difference.IsWithin(0.1f, 2.9f, 1.0f));
		CHECK(difference.IsWithin(0.1f, 3.1f, 1.0f));

		// The same motion from a file in meters and from an import at a hundred times that.
		const Ref<AnimationClip> meters = CreateStillClip(10.0f, 1.0f, 0.5f);
		const Ref<AnimationClip> scaled = CreateStillClip(10.0f, 1.0f, 50.0f);
		std::vector<JointPose> rest = skeleton->GetRestPose();
		for (JointPose& joint : rest)
			joint.Translation *= 100.0f;
		std::string error;
		const Ref<Skeleton> scaledSkeleton = Skeleton::Create({ "Shoulder", "Elbow", "Wrist" }, { c_NoJoint, 0, 1 }, rest, c_NoJoint, &error);
		REQUIRE_MESSAGE(scaledSkeleton, error);
		CHECK(ClipPoses::Compare({ *meters }, { *scaled, 100.0f }, *scaledSkeleton, 100.0f, 24.0).IsWithin(1.0e-5f, 0.001f, 0.0f));
		CHECK(ClipPoses::Compare({ *meters }, { *scaled, 1.0f }, *scaledSkeleton, 100.0f, 24.0).Distance > 1.0f);

		// A clip that goes on longer differs by its length.
		CHECK(ClipPoses::Compare({ *still }, { *CreateStillClip(10.0f, 1.5f) }, *skeleton, 1.0f, 24.0).Seconds == doctest::Approx(0.5f));
	}

	TEST_CASE("Joints and numbers for Blender are in the model file's own units")
	{
		std::vector<JointPose> rest(2);
		rest[1].Translation = glm::vec3(0.0f, 100.0f, 0.0f);
		std::string error;
		const Ref<Skeleton> skeleton = Skeleton::Create({ "Shoulder", "Elbow" }, { c_NoJoint, 0 }, rest, c_NoJoint, &error);
		REQUIRE_MESSAGE(skeleton, error);
		const nlohmann::json joints = ClipPoses::MakeJoints(*skeleton, 100.0f);
		REQUIRE(joints.size() == 2);
		CHECK(joints[0]["name"] == "Shoulder");
		CHECK(joints[0]["parent"].is_null());
		CHECK(joints[1]["parent"] == "Shoulder");
		CHECK(joints[1]["translation"][1].get<float>() == doctest::Approx(1.0f));
		CHECK(joints[1]["rotation"] == nlohmann::json({ 0.0f, 0.0f, 0.0f, 1.0f }));

		const nlohmann::json numbers = ClipPoses::MakeNumbers({ *CreateWaveClip(1.0f, 200.0f), 100.0f }, *skeleton, 100.0f, 24.0);
		REQUIRE(numbers["frames"].size() == 25);
		CHECK(numbers["frames"][24][0] == 24);
		CHECK(numbers["frames"][24][1]["Shoulder"][0][2].get<float>() == doctest::Approx(2.0f));
		CHECK(numbers["frames"][0][1]["Elbow"][0][1].get<float>() == doctest::Approx(1.0f));
		CHECK(numbers["rest"]["Elbow"][0][1].get<float>() == doctest::Approx(1.0f));
		CHECK(numbers["cyclic"] == false); // The arm has travelled
		CHECK(ClipPoses::MakeNumbers({ *CreateWaveClip() }, *skeleton, 100.0f, 24.0)["cyclic"] == true);

		// A pose that stands still, of the clip half way or at rest.
		const Ref<AnimationClip> wave = CreateWaveClip();
		const ClipPoses::Source source { *wave };
		const nlohmann::json still = ClipPoses::MakeStillNumbers(&source, 0.5f, 30, *skeleton, 100.0f);
		REQUIRE(still["frames"].size() == 2);
		CHECK(still["frames"][1][0] == 30);
		CHECK(still["frames"][0][1] == still["frames"][1][1]);
		CHECK(still["frames"][0][1]["Elbow"][1][2].get<float>() == doctest::Approx(std::sin(glm::radians(45.0f))).epsilon(0.01));
		CHECK(ClipPoses::MakeStillNumbers(nullptr, 0.0f, 30, *skeleton, 100.0f)["frames"][0][1] == still["rest"]);
	}

	TEST_CASE("A clip Blender exported is read by its action's name, or says why not")
	{
		const std::string text = JsonUtils::Dump(CreateSkinnedArmDocument());
		const std::vector<uint8_t> bytes(text.begin(), text.end());
		std::string error;
		const Ref<AnimationClip> reach = GltfImporter::ReadClip(bytes, "Reach", &error);
		REQUIRE_MESSAGE(reach, error);
		CHECK(reach->GetDuration() == doctest::Approx(2.0f));
		const Ref<AnimationClip> wave = GltfImporter::ReadClip(bytes, "Wave", &error);
		REQUIRE_MESSAGE(wave, error);
		CHECK(wave->GetDuration() == doctest::Approx(1.0f));
		const std::string text2 = "no model";
		CHECK_FALSE(GltfImporter::ReadClip(std::vector<uint8_t>(text2.begin(), text2.end()), "Wave", &error));
		CHECK_FALSE(error.empty());
		SkinnedArmOptions still;
		still.Animations = false;
		const std::string text3 = JsonUtils::Dump(CreateSkinnedArmDocument(still));
		CHECK_FALSE(GltfImporter::ReadClip(std::vector<uint8_t>(text3.begin(), text3.end()), "Wave", &error));
		CHECK_MESSAGE(error.find("animation") != std::string::npos, error);
	}

	TEST_CASE("The last ten versions of a model's clips are kept, each once")
	{
		const std::filesystem::path folder = CreateTemporaryDirectory("ClipHistory") / "History";
		const ModelClipHistory history(folder);
		CHECK(history.List().empty());
		for (uint8_t version = 1; version <= 13; version++)
		{
			const std::vector<uint8_t> bytes = MakeVersion("v" + std::to_string(version), version).Serialize();
			REQUIRE(history.Add(bytes));
			REQUIRE(history.Add(bytes)); // The newest one already
		}
		REQUIRE(FileSystem::WriteText(folder / "notes.txt", "not a version"));
		const std::vector<ModelClipHistory::Version> versions = history.List();
		REQUIRE(versions.size() == ModelClipHistory::c_MaxVersions);
		CHECK(ModelClipHistory::Read(versions.front())->Clips[0].Fingerprint == "v13");
		CHECK(ModelClipHistory::Read(versions.back())->Clips[0].Fingerprint == "v4");

		// Other versions of one clip, whatever else changed meanwhile.
		ModelClipFile renamed = MakeVersion("v13", 13);
		renamed.Clips[0].Name = "Sidestep";
		REQUIRE(history.Add(renamed.Serialize()));
		const std::vector<ModelClip> earlier = history.FindEarlier(renamed.Clips[0]);
		REQUIRE(earlier.size() == 8);
		CHECK(earlier.front().Fingerprint == "v12");
		// A damaged version is passed over.
		REQUIRE(FileSystem::WriteText(history.List()[2].Path, "damaged"));
		CHECK(history.FindEarlier(renamed.Clips[0]).front().Fingerprint == "v11");
	}
}
