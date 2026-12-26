#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>

#include <chrono>
#include <cstdint>
#include <vector>

namespace Strata
{

	class EditorContext;
	struct AnimationGraphData;

	// Tells a person why the clips to the side and back they put into an animation graph never show: the game turns the character
	// to wherever it walks (AnimationSystem::FindAlwaysFacing), so it never moves aside. Watches the running game and says so
	// once per play in a notification that leads to the graph, again when play stops and the mouse is the editor's; the
	// Animation Graph panel shows it (IsShown) until the graph or the script module changes or the character does move aside.
	class MovementHint
	{
	public:
		// Once per frame, after the running scene's update (EditorContext::Update); looks twice a second.
		void Update(EditorContext& context);
		// Forgets everything (another project).
		void Clear();
		// Whether the hint holds for a controller whose graph is this one.
		bool IsShown(AssetHandle controller, const Ref<const AnimationGraphData>& graph);
	private:
		struct Finding
		{
			AssetHandle Controller = UUID::Null();
			Ref<const AnimationGraphData> Graph; // As it played
		};

		void Look(EditorContext& context);
		void Notify(EditorContext& context);
	private:
		std::vector<Finding> m_Findings;
		uint64_t m_Session = 0;      // The play session looked at (EditorContext::GetPlaySession)
		uint64_t m_ScriptLoads = 0;  // The script module the findings are of (ScriptEngine::GetLoadCount)
		uint64_t m_Notification = 0; // This session's; 0: none yet
		bool m_Playing = false;
		std::chrono::steady_clock::time_point m_NextLook;
	};

}
