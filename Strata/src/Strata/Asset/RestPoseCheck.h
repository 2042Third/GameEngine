#pragma once

#if ST_WITH_ANIMATION

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class AnimationClip;
	class Skeleton;

	// Notices a model whose bones came back in another rest pose after an export from Blender: its glTF import guesses one unless
	// told not to (Guess Original Bind Pose), and exporting such a model over its file breaks every clip. Compared by the joints'
	// places relative to each other, so a model that was only moved, turned or scaled is the same.
	class RestPoseCheck
	{
	public:
		struct ModelClip
		{
			std::string Key; // Its sub-asset's
			const AnimationClip* Clip = nullptr;
		};

		struct Import
		{
			const Skeleton* Joints = nullptr;
			float Scale = 1.0f; // Baked into the joints and the clips
			std::string_view Generator;
			std::span<const ModelClip> Clips; // Of the file itself
			// What Run returned at the last import (null: nothing is known), and what that import stored.
			const nlohmann::json* Last = nullptr;
			std::function<std::optional<std::vector<uint8_t>>(std::string_view key)> ReadLastSubAsset;
			bool Accept = false; // The pose is the model's from now on, whatever it was
		};

		// What the next import compares with. `outWarning`: empty, or that the rest pose is not the model's: said when a file by Blender
		// moved it and most of the clips with it (a changed skeleton whose clips play as before is as it should be), or replaced one
		// by another program that has no clips to tell; and from then on until the old pose is back or the new one accepted.
		static nlohmann::json Run(const Import& import, std::string& outWarning);
	private:
		static constexpr float c_Tolerance = 0.02f; // Of the skeleton's size: exporters only round
	};

}

#endif
