#pragma once

#include "UI/StrafeHelp.h"

#include "Editor/AnimationGraphMovement.h"

#include <Strata/Asset/AssetTypes.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;
	struct EditorPanelContext;

	// "Use for Movement" for clips that step (animgraph.useClip with as: "Moving"): the button of every place that shows such
	// clips, whose click opens the one dialog there is for it (EditorShell::ShowUseForMovement).
	namespace UseForMovement
	{

		// `disabled` (when not empty): why the clips cannot be used, in the tooltip of the button then drawn disabled.
		void DrawButton(EditorPanelContext& context, std::string_view key, std::span<const AssetHandle> clips, std::string_view disabled = {});

		// Those of a model's clips that can move a character. Without any, but one that New Animation made for it: why that one cannot.
		struct Stepping
		{
			std::vector<AssetHandle> Clips;
			std::string Reason;
		};
		Stepping FindStepping(EditorContext& context, AssetHandle model, std::span<const AssetHandle> clips);
		std::string GetTooltip(std::string_view disabled);
		// Of "Use...", which asks what a clip is for (EditorShell::ShowUseClip).
		inline constexpr const char* c_UseTooltip = "Puts it into the animation graph of the character in the scene: for moving, as a state it stays in, for something it does "
			"once or as a gesture (animgraph.useClip)";

	}

	// Use for Movement, and Use..., which asks first what the clip is for: "UseClip.As.<purpose>", ".Parameter" (the switch or
	// trigger's name), ".Joint" (where a gesture begins, when the character's upper body is not found by name), ".Controller", ".Target" (which character
	// and graph), ".Problem" (why it could not be used), ".ShowGraph" beside it, ".Confirm" and ".Cancel"; its result has the lines that start the clip (".Script", ".Copy").
	//
	// Puts clips that step into the graph that a character of the edited scene with their skeleton plays (asks which when several
	// graphs do), then says what that changed, what is still missing and what to do next: for clips to the side and back what the
	// character's script needs (StrafeHelp), else Play the Game. The mirror image of a clip goes along while nothing in the graph
	// steps its way; while something else does, a button offers it. Probe keys: "UseForMovement" with ".Controller.<name>" (the
	// choices), ".Result" (what it did or why it cannot), ".Note.<n>", ".SelectMover" (the entity whose speed a note speaks of), ".Details" (the header, with their text), ".OtherSide",
	// ".Strafe" (StrafeHelp's), ".Undo", ".Close", ".ShowGraph" and ".Play".
	class UseForMovementDialog
	{
	public:
		void Open(std::vector<AssetHandle> clips);
		void OpenUse(AssetHandle clip);
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open || m_OpenRequested; }

		static constexpr const char* c_Popup = "Use for Movement##UseForMovementDialog";
	private:
		// Finds the graphs that can take the clips, and uses them when there is one.
		void Start(EditorPanelContext& context);
		// Use...: what the clip is most likely for.
		void StartAsking(EditorPanelContext& context);
		// Uses the clip for what was chosen; false when it failed, with the reason in m_Problem.
		bool UseAsked(EditorPanelContext& context);
		// The graph it goes into, of m_Choices, and what is to be asked and told for it.
		void Choose(EditorPanelContext& context, size_t choice);
		// "On Robot, in the graph Robot.", and when the clip is another model's.
		std::string DescribeTarget(EditorContext& context, AssetHandle controller) const;
		void DrawTarget(float width) const;
		void DrawQuestion(EditorPanelContext& context, float width);
		// What an answer of animgraph.useClip says besides where the clips are.
		void ReadAnswer(const nlohmann::json& value);
		// animgraph.useClip. Null when it fails, which a toast tells, and the dialog's own line (m_Problem) while it asks: a toast
		// is dimmed behind it.
		nlohmann::json RunUseClip(EditorPanelContext& context, const nlohmann::json& parameters);
		// False when it failed (RunUseClip).
		bool Use(EditorPanelContext& context, AssetHandle controller);
		// The mirror images of the clips asked for that go along, and the one to offer.
		void AddOtherSides(EditorPanelContext& context, AssetHandle controller);
		void DrawChoice(EditorPanelContext& context);
		void DrawResult(EditorPanelContext& context, float width);
	private:
		bool m_Open = false;
		bool m_OpenRequested = false;
		std::vector<AssetHandle> m_Clips;   // Asked for
		std::vector<AssetHandle> m_Choices; // The graphs asked about
		AssetHandle m_Model = UUID::Null(); // Without any: the clips' model, whose first graph Make It Walk makes
		AssetHandle m_Used = UUID::Null();  // The graph the clips went into
		std::string m_Node;                 // The first one's node there
		std::string m_Result;               // Where they went, or why they cannot; empty: the person still chooses
		std::vector<std::string> m_Notes;   // What is missing or slides
		AnimationGraphMovement::ScriptReach m_Mover; // Whose speed a clip that slides asks for; without an ID: none does
		std::vector<std::string> m_Details;
		AssetHandle m_OtherSide = UUID::Null(); // A mirror image that something else steps in place of
		std::string m_OtherSideName;
		bool m_Aside = false;               // Some step to the side or back
		bool m_Plays = false;               // The graph compiles and plays the clips' state
		StrafeHelp m_StrafeHelp;
		bool m_Asking = false;              // Use...: until the person said what for
		AnimationGraphMovement::Purpose m_Purpose = AnimationGraphMovement::Purpose::Moving;
		std::string m_ClipName;
		std::string m_CannotMove;           // Why the clip is none for moving; empty: it is
		std::string m_Parameter;            // Its switch or trigger
		bool m_ParameterTyped = false;      // The person's; else one the graph does not have yet
		std::vector<std::string> m_Joints;  // The character's, while its upper body is not found by name
		std::string m_Joint;                // Of these: where the gesture begins
		std::string m_Target;               // Which character and graph
		std::string m_Problem;              // Why the last try failed, until something else is chosen
		size_t m_Choice = 0;                // Of m_Choices
		std::string m_Script;               // The lines that start the clip
		double m_CopiedUntil = 0.0;
	};

}
