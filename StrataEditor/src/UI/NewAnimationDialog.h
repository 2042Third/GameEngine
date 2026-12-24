#pragma once

#include "UI/UseForMovement.h"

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
	// Movement for one that steps, and with Play, which closes it: the character plays behind it.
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
		void DrawForm(EditorPanelContext& context, float width);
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
		Phase m_Phase = Phase::Form;
		Ref<Answer> m_Answer;
		UseForMovementButton m_UseForMovement;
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
