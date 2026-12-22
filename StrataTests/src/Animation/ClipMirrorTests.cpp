#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Strata/Animation/ClipMirror.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	// A figure of hips, two legs and two arms, bound standing straight, whose bones' axes point another way on each side, and
	// whose rest pose is the middle of a step: what an exported character often looks like.
	struct Figure
	{
		std::vector<std::string> Names = { "Armature", "Hips", "Leg.L", "Foot.L", "Leg.R", "Foot.R", "Arm.L", "Hand.L", "Arm.R", "Hand.R" };
		std::vector<JointIndex> Parents = { c_NoJoint, 0, 1, 2, 1, 4, 1, 6, 1, 8 };
		std::vector<std::optional<glm::mat4>> InverseBind;
		Ref<Skeleton> Rig;

		// `turn`: about +Y, of the whole figure under the armature (90 degrees: it looks along x). `zUp`: the bind matrices are
		// authored in the space of an armature that turns Z-up to Y-up.
		explicit Figure(float turn = 0.0f, bool zUp = false)
		{
			const glm::vec3 positions[] = { { 0, 0, 0 }, { 0, 1, 0 }, { 0.2f, 0.9f, 0 }, { 0.25f, 0, 0.1f }, { -0.2f, 0.9f, 0 }, { -0.25f, 0, 0.1f },
				{ 0.4f, 1.5f, 0 }, { 0.9f, 1.4f, 0.1f }, { -0.4f, 1.5f, 0 }, { -0.9f, 1.4f, 0.1f } };
			const glm::mat4 facing = glm::rotate(glm::mat4(1.0f), glm::radians(turn), glm::vec3(0, 1, 0));
			const glm::mat4 armature = zUp ? glm::rotate(glm::mat4(1.0f), glm::radians(-90.0f), glm::vec3(1, 0, 0)) : glm::mat4(1.0f);
			std::vector<glm::mat4> bind;
			for (size_t joint = 0; joint < Names.size(); joint++)
			{
				if (joint == 0)
				{
					bind.push_back(armature);
					InverseBind.push_back(std::nullopt);
					continue;
				}
				// Any axes: the bones of the two sides are not each other's mirror images.
				const float roll = static_cast<float>(joint) * 0.7f;
				const glm::mat4 axes = glm::mat4_cast(glm::angleAxis(roll, glm::normalize(glm::vec3(0.3f, 1.0f, roll))));
				bind.push_back(facing * glm::translate(glm::mat4(1.0f), positions[joint]) * axes);
				InverseBind.push_back(glm::inverse(glm::inverse(armature) * bind[joint]));
			}
			std::vector<JointPose> rest(Names.size());
			for (size_t joint = 0; joint < Names.size(); joint++)
			{
				const glm::mat4 local = joint == 0 ? bind[0] : glm::inverse(bind[Parents[joint]]) * bind[joint];
				rest[joint].Translation = glm::vec3(local[3]);
				rest[joint].Rotation = AnimationMath::Normalize(glm::quat_cast(glm::mat3(local)));
			}
			rest[2].Rotation = AnimationMath::Normalize(rest[2].Rotation * glm::angleAxis(0.5f, glm::vec3(1, 0, 0)));
			rest[8].Rotation = AnimationMath::Normalize(rest[8].Rotation * glm::angleAxis(-0.4f, glm::vec3(0, 0, 1)));
			std::string error;
			Rig = Skeleton::Create(Names, Parents, rest, 1, &error);
			REQUIRE_MESSAGE(Rig, error);
		}

		std::vector<glm::vec3> GetPositions(const AnimationClip& clip, float time) const
		{
			std::vector<JointPose> pose = Rig->GetRestPose();
			clip.Sample(clip.Bind(*Rig), time, pose);
			std::vector<glm::mat4> model(pose.size());
			Rig->ComputeModelTransforms(pose, model);
			std::vector<glm::vec3> positions;
			for (const glm::mat4& transform : model)
				positions.push_back(glm::vec3(transform[3]));
			return positions;
		}
	};

	// A sideways step: the hips move and lean, the left leg swings, the right arm turns.
	Ref<AnimationClip> CreateStep(const Figure& figure)
	{
		const std::vector<float> times = { 0.0f, 0.3f, 0.7f, 1.0f };
		auto turn = [&](JointIndex joint, const glm::vec3& axis, const std::vector<float>& angles)
		{
			std::vector<float> values;
			for (float angle : angles)
			{
				const glm::quat rotation = AnimationMath::Normalize(figure.Rig->GetRestPose()[joint].Rotation * glm::angleAxis(angle, glm::normalize(axis)));
				values.insert(values.end(), { rotation.x, rotation.y, rotation.z, rotation.w });
			}
			return Tests::MakeChannel(figure.Names[joint], AnimationPath::Rotation, AnimationInterpolation::Linear, times, values);
		};
		const glm::vec3 hips = figure.Rig->GetRestPose()[1].Translation;
		std::vector<float> moves;
		for (float step : { 0.0f, 0.1f, 0.25f, 0.0f })
			moves.insert(moves.end(), { hips.x + step, hips.y - step * 0.2f, hips.z + step * 0.5f });
		std::string error;
		Ref<AnimationClip> clip = AnimationClip::Create("Step", { Tests::MakeChannel("Hips", AnimationPath::Translation, AnimationInterpolation::Linear, times, moves),
			turn(1, { 0.2f, 1, 0.1f }, { 0.0f, 0.2f, -0.3f, 0.0f }), turn(2, { 1, 0.3f, 0 }, { 0.6f, -0.4f, 0.1f, 0.6f }), turn(3, { 0, 1, 1 }, { 0.1f, 0.5f, 0.0f, 0.1f }),
			turn(8, { 1, 1, 0 }, { -0.5f, 0.0f, 0.9f, -0.5f }) }, &error);
		REQUIRE_MESSAGE(clip, error);
		return clip;
	}

	Ref<AnimationClip> CreateMirrored(const ClipMirror& mirror, const AnimationClip& clip)
	{
		std::optional<std::vector<AnimationChannelData>> channels = mirror.Mirror(clip);
		REQUIRE(channels);
		std::string error;
		Ref<AnimationClip> mirrored = AnimationClip::Create("Mirrored", std::move(*channels), &error);
		REQUIRE_MESSAGE(mirrored, error);
		return mirrored;
	}

}

TEST_SUITE("Animation.ClipMirror")
{
	TEST_CASE("Joints pair by the names people and programs give them")
	{
		const std::vector<std::string> names = { "Hips", "Foot.L", "Foot.R", "l_hand", "r_hand", "mixamorig:LeftArm", "mixamorig:RightArm", "Index.L.001", "Index.R.001",
			"Bip01 L Thigh", "Bip01 R Thigh", "eye_left", "eye_right", "Cleft", "Tail.L", "L", "Rudder" };
		const std::vector<JointIndex> partners = ClipMirror::FindPartners(names);
		CHECK(partners == std::vector<JointIndex> { 0, 2, 1, 4, 3, 6, 5, 8, 7, 10, 9, 12, 11, 13, 14, 15, 16 });
	}

	TEST_CASE("A mirrored clip is the mirror image of its source, whatever the bones' axes")
	{
		for (const auto& [turn, zUp] : { std::pair<float, bool> { 0.0f, false }, { 0.0f, true }, { 90.0f, false } })
		{
			CAPTURE(turn);
			CAPTURE(zUp);
			const Figure figure(turn, zUp);
			const ClipMirror mirror(*figure.Rig, figure.InverseBind);
			CHECK(mirror.UsesBindPose());
			CHECK(mirror.GetSideAxis() == (turn == 0.0f ? 0 : 2));
			const Ref<AnimationClip> clip = CreateStep(figure);
			const Ref<AnimationClip> mirrored = CreateMirrored(mirror, *clip);
			CHECK(mirrored->GetDuration() == clip->GetDuration());
			const Ref<AnimationClip> twice = CreateMirrored(mirror, *mirrored);
			float imageError = 0.0f;
			float twiceError = 0.0f;
			for (int step = 0; step <= 50; step++)
			{
				const float time = static_cast<float>(step) / 50.0f;
				const std::vector<glm::vec3> source = figure.GetPositions(*clip, time);
				const std::vector<glm::vec3> image = figure.GetPositions(*mirrored, time);
				const std::vector<glm::vec3> back = figure.GetPositions(*twice, time);
				for (size_t joint = 1; joint < source.size(); joint++)
				{
					glm::vec3 expected = source[mirror.GetPartners()[joint]];
					expected[mirror.GetSideAxis()] *= -1.0f;
					imageError = std::max(imageError, glm::length(image[joint] - expected));
					twiceError = std::max(twiceError, glm::length(back[joint] - source[joint]));
				}
			}
			CHECK(imageError < 0.002f);
			CHECK(twiceError < 0.002f);
		}
	}

	TEST_CASE("A figure without bind matrices mirrors around its rest pose")
	{
		const Figure figure;
		const ClipMirror mirror(*figure.Rig, {});
		CHECK_FALSE(mirror.UsesBindPose());
		CHECK(mirror.GetSideAxis() == 0);
		// The rest pose of a clip that does nothing is its own mirror image.
		const JointPose& hips = figure.Rig->GetRestPose()[1];
		const Ref<AnimationClip> still = AnimationClip::Create("Still", { Tests::MakeChannel("Hips", AnimationPath::Scale, AnimationInterpolation::Linear, { 0.0f, 1.0f },
			{ hips.Scale.x, hips.Scale.y, hips.Scale.z, hips.Scale.x, hips.Scale.y, hips.Scale.z }) });
		REQUIRE(still);
		const Ref<AnimationClip> mirrored = CreateMirrored(mirror, *still);
		CHECK(mirrored->GetChannels().size() == 1);
		const std::vector<glm::vec3> a = figure.GetPositions(*still, 0.5f);
		const std::vector<glm::vec3> b = figure.GetPositions(*mirrored, 0.5f);
		for (size_t joint = 0; joint < a.size(); joint++)
			CHECK(glm::length(a[joint] - b[joint]) < 1e-4f);
	}

	TEST_CASE("Steps stay steps, other skeletons' clips give nothing and a cancelled mirror stops")
	{
		const Figure figure;
		const ClipMirror mirror(*figure.Rig, figure.InverseBind);
		const glm::vec3 rest = figure.Rig->GetRestPose()[1].Translation;
		const Ref<AnimationClip> jump = AnimationClip::Create("Jump", { Tests::MakeChannel("Hips", AnimationPath::Translation, AnimationInterpolation::Step, { 0.0f, 0.5f, 1.0f },
			{ rest.x, rest.y, rest.z, rest.x, rest.y + 1.0f, rest.z, rest.x, rest.y, rest.z }) });
		REQUIRE(jump);
		const Ref<AnimationClip> mirrored = CreateMirrored(mirror, *jump);
		const float before = figure.GetPositions(*mirrored, 0.495f)[1].y;
		const float after = figure.GetPositions(*mirrored, 0.505f)[1].y;
		CHECK(after - before == doctest::Approx(1.0f).epsilon(0.001));

		const Ref<AnimationClip> foreign = AnimationClip::Create("Foreign", { Tests::MakeChannel("Nobody", AnimationPath::Translation, AnimationInterpolation::Linear, { 0.0f }, { 0, 0, 0 }) });
		REQUIRE(foreign);
		CHECK_FALSE(mirror.Mirror(*foreign));
		uint32_t asked = 0;
		CHECK_FALSE(mirror.Mirror(*jump, [&asked]() { return ++asked == 3; }));
		CHECK(asked == 3);
	}
}
