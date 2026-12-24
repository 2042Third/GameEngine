#pragma once

#include "UI/StrafeHelp.h"

#include <Strata/Asset/AssetTypes.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;
	struct EditorPanelContext;

	// The button "Use for Movement" of clips that step (animgraph.useClip with as: "Moving"), for every place that shows such
	// clips. A click puts them into the graph that a character of the edited scene with the clips' skeleton plays (asks
	// which when several graphs do) and then says where they went and what to do next; for clips to the side and back also how the
	// character's script comes to use them (StrafeHelp). One object per place. Probe keys: `key`, with ".Controller.<name>" (the
	// choices), ".Result" (what it did or why it cannot), ".ShowGraph" and ".Strafe" (StrafeHelp's).
	class UseForMovementButton
	{
	public:
		// `disabled` (when not empty): why the clips cannot be used, in the tooltip of the button then drawn disabled.
		void Draw(EditorPanelContext& context, std::string_view key, std::span<const AssetHandle> clips, bool primary = false, std::string_view disabled = {});

		// Its two halves, for places whose button looks otherwise or goes once the clips are used: what a click does, and what it
		// then says, drawn every frame in the button's window. DrawPopup is true when the person went on to the graph.
		void Start(EditorPanelContext& context, std::span<const AssetHandle> clips);
		bool DrawPopup(EditorPanelContext& context, std::string_view key);

		// Those of a model's clips that can move a character. Without any, but one that New Animation made for it: why that one cannot.
		struct Stepping
		{
			std::vector<AssetHandle> Clips;
			std::string Reason;
		};
		static Stepping FindStepping(EditorContext& context, AssetHandle model, std::span<const AssetHandle> clips);
		static std::string GetTooltip(std::string_view disabled);
	private:
		void Use(EditorPanelContext& context, AssetHandle controller, std::span<const AssetHandle> clips);
	private:
		std::vector<AssetHandle> m_Choices; // The graphs asked about
		AssetHandle m_Used = UUID::Null();  // The graph the clips went into
		std::string m_Node;                 // The first one's node there
		std::vector<std::string> m_Lines;   // What the popup says
		std::vector<AssetHandle> m_Clips;   // Asked for
		bool m_OpenRequested = false;
		bool m_Aside = false;               // Some step to the side or back
		StrafeHelp m_StrafeHelp;
	};

}
