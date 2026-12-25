#pragma once

#include <Strata/Animation/ClipFacts.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>

#include <glm/glm.hpp>

#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class AnimationClip;
	class EditorAssetManager;
	class Skeleton;

	// What the feet of a model's clip do (ClipAnalysis on the skeleton of its model), as commands and panels tell it.
	struct ClipMotion
	{
		AssetHandle Clip = UUID::Null(); // The imported clip (the one a clip setup plays)
		std::string Name;
		float Duration = 0.0f;
		Ref<const ClipFacts> Facts; // Null for a clip without steps
		std::string Reason;         // Then why, in one sentence

		// Loads and measures a clip or a clip setup on its model's skeleton, or on `character`, which plays it; none, with the
		// reason, when it does not load or there is no skeleton.
		static std::optional<ClipMotion> Measure(const EditorAssetManager& assets, AssetHandle clip, std::string* outError = nullptr,
			const Skeleton* character = nullptr);
		// Measure for views that ask every frame: nothing while the clip or its skeleton still loads. The first time costs a few
		// milliseconds.
		static std::optional<ClipMotion> Find(const EditorAssetManager& assets, AssetHandle clip);
		// The clip or its skeleton is not loaded yet, or a newer version of it is on its way: what Find tells may be an old story.
		static bool IsLoading(const EditorAssetManager& assets, AssetHandle clip);
		// The clip itself: loads it, and for a clip setup the clip it plays. Null, with the reason, when it does not load.
		static Ref<AnimationClip> LoadClip(const EditorAssetManager& assets, AssetHandle clip, std::string* outError = nullptr);
		// The joints a clip moves that the skeleton does not have.
		static std::vector<std::string> FindUnknownJoints(const AnimationClip& clip, const Skeleton& skeleton);
		// The skeleton imported with the clip (for a clip setup, with the clip it plays, once that is loaded); null without one.
		static AssetHandle FindSkeleton(const EditorAssetManager& assets, AssetHandle clip);
		// Where a ground velocity goes: "forward", "forward and left", "left"... of a model that faces +z.
		static const char* DescribeDirection(glm::vec2 velocity);
	};

}
