#pragma once

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class EditorCommandRegistry;

	// editor.uiInput: mouse, keys, wheel and text given to the editor's own UI as a person gives them, for agents that show the
	// person an interaction in progress (a modal move, a menu, a drag) or test one end to end. The input goes into ImGui's IO
	// through the calls the platform backend (ImGuiPlatform) makes for the window's events, one event per frame, so that
	// every event is seen in a frame of its own as with real hands (a key pressed is down for a frame, then up). Positions are
	// the window's pixels, as editor.screenshot's regions are. The system's cursor and focus are left alone: while it runs,
	// the backend cannot move the cursor (ImGuiBackendFlags_HasSetMousePos is cleared), so a modal move does not wrap it.
	// Main thread only.
	namespace UIInput
	{

		// One call into ImGui's IO.
		struct InputEvent
		{
			enum class Kind : uint8_t
			{
				MousePosition, // Position, in the window's pixels
				MouseButton,   // Button, Down
				Key,           // Key (a key or an ImGuiMod_ modifier), Down
				Wheel,         // Position: the wheel's horizontal and vertical steps
				Text           // Text: typed characters (UTF-8)
			};

			Kind Type = Kind::MousePosition;
			glm::vec2 Position = glm::vec2(0.0f);
			int Button = 0;
			ImGuiKey Key = ImGuiKey_None;
			bool Down = false;
			std::string Text;
		};

		// The events given in one frame (none: a frame that only waits).
		struct Step
		{
			std::vector<InputEvent> Events;
		};

		// What a call of editor.uiInput gives, frame by frame.
		struct Script
		{
			std::vector<Step> Steps;
			uint32_t FramesAfter = 0; // Frames to wait after the last step before answering
			size_t EventCount = 0;    // The events of the parameters (a key press is one, given in two steps)
		};

		// The most events, frames of one wait, frames after the events, and bytes of one text event a call takes.
		inline constexpr size_t c_MaxEvents = 512;
		inline constexpr uint32_t c_MaxWaitFrames = 600;
		inline constexpr uint32_t c_MaxFramesAfter = 600;
		inline constexpr size_t c_MaxTextBytes = 256;
		inline constexpr uint32_t c_DefaultFramesAfter = 2;
		// The most wheel steps of one event.
		inline constexpr float c_MaxWheel = 100.0f;

		// Reads editor.uiInput's parameters ({events, frames}) for a window of `windowPixels`: nullopt with the reason for
		// anything it does not take (an unknown key or button, a position outside the window, too many events).
		std::optional<Script> Parse(const nlohmann::json& parameters, const glm::vec2& windowPixels, std::string& outError);
		// Gives one step's events to the current ImGui context's IO, positions converted from the window's pixels to ImGui's
		// units (DisplayFramebufferScale).
		void Apply(const Step& step);

		// Registers editor.uiInput. `checkWindow` says why the editor has no UI to give input to (no window: headless or
		// --no-gpu), or nothing when it has one.
		void RegisterCommand(EditorCommandRegistry& commands, std::function<std::optional<std::string>()> checkWindow);

	}

}
