// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_Skeleton.cpp (bone mask
// editing: weights per bone, feathering, colors on the skeleton)
#pragma once

#include "UI/AnimationGraphEditor.h"
#include "UI/AnimationGraphViews.h"

#include <Strata/Animation/AnimationTypes.h>
#include <Strata/Reflection/Property.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class Scene;
	class Skeleton;

	// The pose the Scene view colors by the mask shown: of the selected animator (None: no animator selected), standing still
	// (the edit pose: the scene is edited and no preview poses it) or moving (the game plays, or a preview poses it).
	enum class AnimationBoneMaskPose
	{
		None,
		Still,
		Moving
	};

	// The Bone Masks panel's contents (Esoterica's bone mask editor, a tab of the graph editor as the research decided): the
	// document's masks (add, rename with the properties naming them, delete: asked first when properties name it, which are
	// cleared; choose one), and for the chosen mask a skeleton's joints as a tree with each joint's
	// weight (0 to 1, or feathered: interpolated along the chain between its weighted ancestor and descendants), the mask's
	// default for joints it does not list, and the weight every joint ends up with as a color (GetWeightColor), which the
	// Scene view draws on the selected animator's joints too (AnimationGraphEditorState::GetBoneMaskOverlay). Every finished
	// change is one setBoneMask edit of the whole mask; a drag of a weight shows it and commits when it ends. The rows are
	// built once per skeleton and drawn through ImGuiListClipper.
	class AnimationBoneMaskView
	{
	public:
		// `skeleton` is the skeleton to show the mask on (null: none chosen or not loaded yet). The rows and weights are cached for
		// it, held weakly: a skeleton reimported at the same address is another one. `pose` is what the Scene view colors: a
		// line under the mask says to select an animator, or that its pose stands still until the game plays or the graph is
		// previewed.
		void Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene, const Ref<const Skeleton>& skeleton,
			AnimationBoneMaskPose pose = AnimationBoneMaskPose::Moving);

		// The color of a joint's final weight: the disabled text color at 0 to the accent at 1.
		static ImVec4 GetWeightColor(float weight);
		// The final weights of a mask on a skeleton (feathered as the runtime does: AnimationGraphBinding::FeatherWeights), one
		// per joint.
		static std::vector<float> ComputeWeights(const AnimationGraphBoneMask& mask, const Skeleton& skeleton);
		const std::vector<float>& GetWeights() const { return m_Weights; }
	private:
		struct PendingEdit
		{
			std::string Action; // setBoneMask or renameBoneMask
			nlohmann::json Parameters;
		};

		struct JointRow
		{
			JointIndex Joint = 0;
			uint32_t Depth = 0;
		};

		void BuildRows(const Ref<const Skeleton>& skeleton);
		void DrawMasks(AnimationGraphEditorState& state, const AnimationGraphDocument& document);
		void DrawDeleteQuestion(AnimationGraphEditorState& state, const AnimationGraphData& data);
		void Request(std::string action, nlohmann::json parameters);
		void DrawJoints(const AnimationGraphBoneMask& mask, const Skeleton& skeleton, Scene& scene);
		void DrawViewportHint(AnimationBoneMaskPose pose);
		// Asks for the mask with this joint's entry changed (a weight, AnimationGraphBoneMaskWeight::c_Feather, or none: back to
		// the default).
		void RequestJoint(const AnimationGraphBoneMask& mask, const std::string& joint, std::optional<float> weight);
		void RequestMask(const AnimationGraphBoneMask& mask);
	private:
		std::vector<JointRow> m_Rows;
		WeakRef<const Skeleton> m_RowsSkeleton;
		std::vector<float> m_Weights;
		uint64_t m_WeightsVersion = ~0ull;
		WeakRef<const Skeleton> m_WeightsSkeleton;
		std::string m_WeightsMask;
		std::string m_ValueKey; // A weight being dragged: its joint and the value shown meanwhile
		PropertyValue m_Value;
		std::optional<PendingEdit> m_Pending;
		UI::CommitTextField m_Name;
		// The mask whose deletion is asked about, and the properties that name it.
		std::string m_DeleteName;
		std::vector<AnimationGraphEdit::Reference> m_DeleteUses;
		bool m_OpenDeleteQuestion = false;
		bool m_ShowInViewport = true;
	};

}
