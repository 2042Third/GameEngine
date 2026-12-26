#pragma once

#include "Editor/ClipDrafts.h"

#include <Strata/Animation/ClipDraft.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	struct EditorPanelContext;

	// New Animation...: what the clip is for (it need not say) fills in its name and whether a mirrored one comes with it, then Pose
	// in Blender (blender.newClip). It stays open while the person poses, and shows the clip once a save brought it, with Use for
	// Movement for one that steps (whose dialog takes its place) and with Play, which closes it: the character plays behind it.
	// A step to a side or back starts as a draft of the model's walk (clip.derive), which the scene's character shows while its
	// settings are chosen: Use the Draft takes it as it is, Pose in Blender goes on from it there.
	class NewAnimationDialog
	{
	public:
		// `from`: the clip in whose pose at `seconds` it starts; null: the first pose of the one that suits (Idle).
		void Open(AssetHandle model, AssetHandle from, float seconds);
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open || m_OpenRequested; }

		static constexpr const char* c_Popup = "New Animation##NewAnimationDialog";
	private:
		enum class Phase : uint8_t
		{
			Form = 0,
			Opening, // Blender starts
			Posing,  // The person's turn, until a save brings the clip
			Arrived
		};
		// What the command answered; it can come after the dialog closed.
		struct Answer
		{
			bool Done = false;
			std::string Error;
			std::string Clip; // Its key
		};
		struct Pose
		{
			AssetHandle Clip = UUID::Null(); // Null: the rest pose
			float Seconds = 0.0f;
			std::string Name;
		};

		// Reads the model's clips again when they changed.
		void Refresh(EditorPanelContext& context);
		// Fills in what suits the use, over what was filled in before and not over what was typed.
		void FillIn();
		// The mirrored clip's name goes with the clip's until the person types one.
		void FollowName();
		// Whether a draft of the walk could be where it starts, and whether it is; the walk is looked for while its clips load.
		bool CanDraft() const;
		bool IsDrafting() const;
		void FindWalk(EditorPanelContext& context);
		void DrawForm(EditorPanelContext& context, float width);
		void DrawStart(EditorPanelContext& context, float width);
		void Submit(EditorPanelContext& context, bool inBlender);
		void DrawProgress(EditorPanelContext& context, float width);
	private:
		bool m_Open = false;
		bool m_OpenRequested = false;
		AssetHandle m_Model = UUID::Null();
		AssetHandle m_From = UUID::Null();
		float m_Seconds = 0.0f;
		std::string m_ModelName;
		bool m_OwnFile = false;
		uint64_t m_AssetsVersion = 0;
		std::vector<Pose> m_Poses;
		std::vector<std::string> m_Names; // Of the model's clips
		std::optional<size_t> m_Use; // None: the person did not say
		size_t m_Pose = 0;
		std::string m_Name;
		std::string m_FilledName;
		bool m_Mirror = false;
		std::string m_MirrorName;
		std::string m_FilledMirrorName;
		std::optional<ClipDrafts::Walk> m_Walk; // What a draft would be made from: none known yet, or none there
		std::string m_WalkName;
		std::string m_NoDraft; // Why none can be made of it for this character, the way it goes now
		bool m_WantsDraft = true; // Where there is one: a start of the person's choice sets it
		ClipDraftSettings m_Draft;
		bool m_UsualStride = true; // The preview finds the stride that suits the character, until it did or the person sets one
		ClipDraftPreview m_Preview;
		bool m_Drafted = false; // What was submitted
		bool m_InBlender = false;
		Phase m_Phase = Phase::Form;
		Ref<Answer> m_Answer;
	};

	// The settings of a drafted clip: the scene's character moves by them while they are chosen, and Change makes them the clip's
	// (clip.derive).
	class ClipDraftDialog
	{
	public:
		void Open(AssetHandle clip);
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open || m_OpenRequested; }

		static constexpr const char* c_Popup = "Clip Draft##ClipDraftDialog";
	private:
		struct Answer
		{
			bool Done = false;
			std::string Error;
		};

		bool m_Open = false;
		bool m_OpenRequested = false;
		AssetHandle m_Clip = UUID::Null();
		AssetHandle m_Source = UUID::Null(); // The clip it is made from
		ClipDraftSettings m_Before;
		ClipDraftSettings m_Settings;
		ClipDraftPreview m_Preview;
		std::string m_Error;
		Ref<Answer> m_Answer;
	};

	// Asks for the name of a clip: its new one (clip.rename), or that of a mirrored one (clip.mirror).
	class ClipNameDialog
	{
	public:
		void Open(AssetHandle clip, bool mirror);
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open || m_OpenRequested; }

		static constexpr const char* c_Popup = "Clip Name##ClipNameDialog";
	private:
		struct Answer
		{
			bool Done = false;
			std::string Error;
		};

		bool m_Open = false;
		bool m_OpenRequested = false;
		AssetHandle m_Clip = UUID::Null();
		bool m_Mirror = false;
		std::string m_Name;
		std::string m_Error;
		Ref<Answer> m_Answer;
	};

}
