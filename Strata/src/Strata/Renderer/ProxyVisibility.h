#pragma once

#include <cstdint>

namespace Strata
{

	// Visibility bits of an entity (RenderScene::SetVisibilityBits): the editor's meanings. A renderer leaves out the mesh
	// renderers and world-space texts its ProxyVisibilityFilter excludes; games and the Game view filter none.
	namespace ProxyVisibilityBits
	{
		constexpr uint32_t EditorHidden = 1u << 0; // Hidden for editing (H): left out of every Scene view
		constexpr uint32_t LocalViewCount = 4;     // The Scene view's panes, each with a local view of its own
		constexpr uint32_t FirstLocalViewBit = 1;  // InLocalView(0)'s bit
		// In pane `view`'s local view (Numpad /): a pane in local view requires its bit, so it draws only what has it, and the
		// editor marks only what it isolates. 0 for a view at or beyond LocalViewCount (no pane has it).
		constexpr uint32_t InLocalView(uint32_t view)
		{
			return view < LocalViewCount ? 1u << (FirstLocalViewBit + view) : 0u;
		}
	}

	// What a frame or a query leaves out by the entities' visibility bits (SceneRenderOptions::ExcludeProxyBits and
	// RequireProxyBits): those with any bit of Exclude, and those without every bit of Require. The default leaves out nothing.
	struct ProxyVisibilityFilter
	{
		uint32_t Exclude = 0;
		uint32_t Require = 0;

		bool IsActive() const { return (Exclude | Require) != 0; }
		bool Excludes(uint32_t bits) const { return (bits & Exclude) != 0 || (bits & Require) != Require; }
		bool operator==(const ProxyVisibilityFilter&) const = default;
	};

}
