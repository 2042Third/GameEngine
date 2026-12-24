#pragma once

#include <Strata/Asset/AssetTypes.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	struct EditorPanelContext;

	// The button "Use for Movement" of clips that step (animgraph.useClip with as: "Moving"), for every place that shows such
	// clips. A click puts them into the graph that a character of the edited scene with the clips' skeleton plays (asks
	// which when several graphs do) and then says where they went and what to do next. One object per place. Probe keys: `key`, with
	// ".Controller.<name>" (the choices), ".Result" (what it did or why it cannot) and ".ShowGraph".
	class UseForMovementButton
	{
	public:
		// `disabled` (when not empty): why the clips cannot be used, in the tooltip of the button then drawn disabled.
		void Draw(EditorPanelContext& context, std::string_view key, std::span<const AssetHandle> clips, bool primary = false, std::string_view disabled = {});
	private:
		void Use(EditorPanelContext& context, AssetHandle controller, std::span<const AssetHandle> clips);
	private:
		std::vector<AssetHandle> m_Choices; // The graphs asked about
		AssetHandle m_Used = UUID::Null();  // The graph the clips went into
		std::string m_Node;                 // The first one's node there
		std::vector<std::string> m_Lines;   // What the popup says
	};

}
