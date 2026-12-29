#pragma once

#include "Strata/Core/EngineServices.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <optional>

namespace Strata
{

	class Window;

	// The game's window (IGameWindow) in a shipped game: StrataRuntime provides it while the game runs. Requests are kept
	// and applied by ApplyRequests, which the runtime calls once per frame after the game's update and before it draws, so the
	// window never changes while the game runs its frame, and that frame is drawn as the window is then
	// (GraphicsModule::FollowWindow): the options a game applies as it starts are in its first picture. Without a window
	// (headless) requests are accepted, logged and reflected in the state reported back. Main thread only.
	class GameWindowService final : public IGameWindow
	{
	public:
		// `window` may be null (headless); it must outlive the service.
		explicit GameWindowService(Window* window);

		bool SetWindowMode(GameWindowMode mode) override;
		bool SetResolution(uint32_t width, uint32_t height) override;
		bool SetVSync(bool enabled) override;
		GameWindowState GetState() override;

		// Applies the requests made since the last call (the latest of each kind). What the window already is changes nothing
		// and is not logged, so a game may apply its options every frame. Also ends what OnFocusLost started: the game's
		// update has seen it. True when it changed the window (never in a headless game).
		bool ApplyRequests();
		// The window lost the focus (its WindowLostFocusEvent): the state reports it unfocused at least until the next
		// ApplyRequests, so that every loss is seen by one update of the game. A fullscreen window minimizes as it loses the
		// focus (Alt+Tab) and no frame runs until it is back, focused again: read later, the loss never happened.
		void OnFocusLost() { m_FocusLost = true; }
		bool HasPendingRequests() const;
		// How many times ApplyRequests changed the window.
		uint64_t GetChangeCount() const { return m_ChangeCount; }
	private:
		Window* m_Window = nullptr;
		std::optional<GameWindowMode> m_PendingMode;
		std::optional<uint32_t> m_PendingWidth;
		std::optional<uint32_t> m_PendingHeight;
		std::optional<bool> m_PendingVSync;
		bool m_FocusLost = false; // Since the last ApplyRequests
		uint64_t m_ChangeCount = 0;
		// The resolution applied last, and the framebuffer's size after the last change: the same resolution asked for again
		// is applied only when the window was resized since.
		std::optional<glm::uvec2> m_AppliedResolution;
		glm::uvec2 m_FramebufferAfterApply = glm::uvec2(0);
		GameWindowState m_HeadlessState; // What a headless game asked for
	};

}
