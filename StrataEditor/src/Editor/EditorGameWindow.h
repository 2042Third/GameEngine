#pragma once

#include <Strata/Core/EngineServices.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace Strata
{

	// The game's window in the editor's play mode (IGameWindow, provided by EditorContext): the game plays in the Game view,
	// so what it asks of its window (fullscreen, a resolution, vsync) is recorded and reported instead of applied to the
	// editor's window (editor.status, a notice over the Game view); the Game view's "Game's request" mode renders at the
	// resolution it asked for. The game's view of its window is the Game view: GetState reports the resolution it renders
	// at (Input::GetViewportSize, in pixels) and the display's content scale, with the mode and vsync the game asked for,
	// and whether the editor's window has the system's focus: tuning values beside a running game does not take it.
	// A request equal to the last one of its kind changes nothing and is not logged again (games that apply their options
	// every frame). Requests are forgotten when play starts and stops (Clear). Main thread only.
	class EditorGameWindow final : public IGameWindow
	{
	public:
		bool SetWindowMode(GameWindowMode mode) override;
		bool SetResolution(uint32_t width, uint32_t height) override;
		bool SetVSync(bool enabled) override;
		GameWindowState GetState() override;

		void Clear();
		// The editor's window lost the focus: the game reads it unfocused at least until its next update ran (OnGameUpdated),
		// so that it sees every loss, also one the window was minimized for and came back from between two frames.
		void OnFocusLost() { m_FocusLost = true; }
		void OnGameUpdated() { m_FocusLost = false; }
		// What the game reads as its focus instead of the window's (input.focus: tools have the player leave and come back);
		// nullopt: the window's. Forgotten by Clear.
		void SetSimulatedFocus(std::optional<bool> focused) { m_SimulatedFocus = focused; }
		std::optional<bool> GetSimulatedFocus() const { return m_SimulatedFocus; }
		bool HasRequests() const;
		// The resolution the game asked for, or nothing.
		std::optional<glm::uvec2> GetRequestedResolution() const
		{
			return m_Width && m_Height ? std::optional<glm::uvec2>(glm::uvec2(*m_Width, *m_Height)) : std::nullopt;
		}
		// The content scale of the display the editor's window is on, which the game's state reports (the editor's
		// application sets it every frame; 1 until it does).
		void SetContentScale(float contentScale) { m_ContentScale = contentScale > 0.0f ? contentScale : 1.0f; }
		// Changes with every request and Clear, so that what shows them is rebuilt only then.
		uint64_t GetVersion() const { return m_Version; }
		// The requests as editor.status reports them ({"mode", "resolution": [w, h], "vsync"}, each only when asked for), or
		// null without any.
		nlohmann::json Describe() const;
		// One sentence for people: "The game asked for fullscreen at 1920 x 1080 pixels with vsync off; play mode keeps the
		// editor's window." (empty without requests).
		std::string DescribeForPeople() const;
	private:
		std::optional<GameWindowMode> m_Mode;
		std::optional<uint32_t> m_Width;
		std::optional<uint32_t> m_Height;
		std::optional<bool> m_VSync;
		std::optional<bool> m_SimulatedFocus;
		bool m_FocusLost = false;
		uint64_t m_Version = 0;
		float m_ContentScale = 1.0f;
	};

}
