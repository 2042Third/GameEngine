#pragma once

#include "Strata/Core/Base.h"

#include <chrono>
#include <vector>

namespace Strata
{

	class AssetManagerBase;
	class Scene;
	class Texture;
	struct TextureHold;

	// Streams the captures of a loaded scene's reflection probes in whole before the scene is shown
	// (RenderScene::PrepareLoadedScene). A scene's load brings a texture in with its mip tail only, and a renderer converts a
	// capture once it is whole: without this the open sky lights the rooms of the first frames. Only captures the load brought
	// in count (one the budgets had no room for is the renderer's to request), those of the probes nearest the scene's primary
	// camera, as many as a renderer keeps, and they are waited for at most c_MaxWait (a level that cannot be read must not keep
	// a game from its scene). The levels outlive the preload (TextureStreamer's idle drop time), so the first frame finds them.
	// Main thread only.
	class ReflectionProbePreload
	{
	public:
		static constexpr std::chrono::milliseconds c_MaxWait { 1000 };

		// The scene's world transforms are current (RenderScene::Prepare synced them).
		ReflectionProbePreload(Scene& scene, const Ref<AssetManagerBase>& assets);

		// Whether every capture is whole, or the wait is over.
		bool IsDone() const;
	private:
		std::vector<Ref<Texture>> m_Textures;
		std::vector<Ref<TextureHold>> m_Holds; // Keep them whole while the preload lives
		std::chrono::steady_clock::time_point m_Start = std::chrono::steady_clock::now();
	};

}
