#pragma once

#include <Strata/Animation/ClipFacts.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>

#include <glm/glm.hpp>

#include <optional>
#include <string>

namespace Strata
{

	class EditorAssetManager;

	// What the feet of a model's clip do (ClipAnalysis on the skeleton of its model), as commands and panels tell it.
	struct ClipMotion
	{
		AssetHandle Clip = UUID::Null(); // The imported clip (the one a clip setup plays)
		std::string Name;
		float Duration = 0.0f;
		Ref<const ClipFacts> Facts; // Null for a clip without steps
		std::string Reason;         // Then why, in one sentence

		// Loads and measures a clip or a clip setup; none, with the reason, when it does not load or has no skeleton.
		static std::optional<ClipMotion> Measure(const EditorAssetManager& assets, AssetHandle clip, std::string* outError = nullptr);
		// The skeleton imported with the clip; null for a clip that has none.
		static AssetHandle FindSkeleton(const EditorAssetManager& assets, AssetHandle clip);
		// Where a ground velocity goes: "forward", "forward and left", "left"... of a model that faces +z.
		static const char* DescribeDirection(glm::vec2 velocity);
	};

}
