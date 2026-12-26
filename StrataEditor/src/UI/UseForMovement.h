#pragma once

#include "UI/StrafeHelp.h"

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

	}

	// Puts clips that step into the graph that a character of the edited scene with their skeleton plays (asks which when several
	// graphs do), then says what that changed, what is still missing and what to do next: for clips to the side and back what the
	// character's script needs (StrafeHelp), else Play the Game. The mirror image of a clip goes along while nothing in the graph
	// steps its way; while something else does, a button offers it. Probe keys: "UseForMovement" with ".Controller.<name>" (the
	// choices), ".Result" (what it did or why it cannot), ".Note.<n>", ".Details" (the header, with their text), ".OtherSide",
	// ".Strafe" (StrafeHelp's), ".Undo", ".Close", ".ShowGraph" and ".Play".
	class UseForMovementDialog
	{
	public:
		void Open(std::vector<AssetHandle> clips);
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open || m_OpenRequested; }

		static constexpr const char* c_Popup = "Use for Movement##UseForMovementDialog";
	private:
		// Finds the graphs that can take the clips, and uses them when there is one.
		void Start(EditorPanelContext& context);
		// False when it failed, which a toast tells.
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
		std::vector<std::string> m_Details;
		AssetHandle m_OtherSide = UUID::Null(); // A mirror image that something else steps in place of
		std::string m_OtherSideName;
		bool m_Aside = false;               // Some step to the side or back
		bool m_Plays = false;               // The graph compiles and plays the clips' state
		StrafeHelp m_StrafeHelp;
	};

}
