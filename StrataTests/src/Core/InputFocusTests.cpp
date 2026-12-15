#include <doctest/doctest.h>

#include "Strata/Core/Application.h"
#include "Strata/Core/EngineServices.h"
#include "Strata/Core/Layer.h"
#include "Strata/Core/ProjectSettings.h"
#include "Strata/Core/SettingsRegistry.h"
#include "Strata/Core/Window.h"
#include "Strata/Input/Input.h"
#include "Strata/Input/InputActions.h"
#include "Strata/Input/InputActionSet.h"
#include "StubWindow.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

using namespace Strata;
using namespace Strata::Tests;

// A program reads its devices only while its window has the system's focus: Application decides it every frame right after
// the window's events, before the input actions take them (Input::SetWindowFocused), so the game, its actions and a binding
// capture all see the frame's focus. A control held as the focus comes back presses nothing until it is let go.
namespace
{

	// The game's input actions (the project's Input.Actions section), provided while it lives.
	class FocusActionsProject
	{
	public:
		FocusActionsProject()
		{
			REQUIRE(m_Registry.Register(InputActionSet::MakeSection()));
			const nlohmann::json actions = { { "Maps", nlohmann::json::array({ {
				{ "Name", "Gameplay" },
				{ "Actions", nlohmann::json::array({
					{ { "Name", "Jump" }, { "Kind", "Button" }, { "Bindings", { "Key/Space", "Gamepad/A" } } },
					{ { "Name", "Throw" }, { "Kind", "Button" }, { "Bindings", { "Mouse/Left", "Gamepad/RightTrigger+" } } },
					{ { "Name", "Move" }, { "Kind", "Vector2" }, { "Bindings", { "Gamepad/LeftStick" } } } }) } } }) } };
			std::string error;
			REQUIRE_MESSAGE(m_Values.Set(InputActionSet::c_SectionId, actions, m_Registry, &error), error);
		}

		~FocusActionsProject()
		{
			Input::Reset();
		}
	private:
		SettingsRegistry m_Registry;
		ProjectSettingsValues m_Values;
		EngineServices::ScopedProvider<IProjectSettings> m_Provider { m_Values };
	};

	// Calls a function in every update with the update's number (from 1).
	class FrameLayer final : public Layer
	{
	public:
		explicit FrameLayer(std::function<void(uint32_t)> onFrame)
			: Layer("FocusFrames"), m_OnFrame(std::move(onFrame))
		{
		}

		void OnUpdate(Timestep) override { m_OnFrame(++m_Updates); }
	private:
		std::function<void(uint32_t)> m_OnFrame;
		uint32_t m_Updates = 0;
	};

	// A windowed program on a stub window the test scripts (StubWindow::OnProcessEvents: call N is update N + 1's frame).
	struct StubProgram
	{
		explicit StubProgram(uint64_t frames)
		{
			ApplicationSpecification specification;
			specification.Name = "InputFocusTest";
			specification.Jobs.WorkerThreadCount = 1;
			specification.Jobs.IOThreadCount = 1;
			specification.MaxFrames = frames;
			specification.WindowFactory = [this](const WindowSpecification&) -> Scope<Window>
			{
				Scope<StubWindow> window = CreateScope<StubWindow>();
				Stub = window.get();
				return window;
			};
			App.emplace(specification);
			REQUIRE(App->IsRunning());
			REQUIRE(Stub);
		}

		StubWindow* Stub = nullptr;
		std::optional<Application> App;
	};

	StubWindow::GamepadState MakeHeldPad()
	{
		StubWindow::GamepadState pad;
		pad.Buttons[static_cast<size_t>(GamepadButton::A)] = true;
		pad.Axes[static_cast<size_t>(GamepadAxis::LeftX)] = 0.9f;
		pad.Axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = 1.0f;
		return pad;
	}

	// The pad, Input's reads and the game's actions read nothing held.
	void CheckNothingHeld()
	{
		CHECK_FALSE(Input::IsGamepadButtonDown(0, GamepadButton::A));
		CHECK_FALSE(Input::IsGamepadButtonPressed(0, GamepadButton::A));
		CHECK(Input::GetGamepadAxis(0, GamepadAxis::LeftX) == 0.0f);
		CHECK(Input::GetGamepadAxis(0, GamepadAxis::RightTrigger) == 0.0f);
		CHECK_FALSE(InputActions::IsDown("Jump"));
		CHECK_FALSE(InputActions::IsPressed("Jump"));
		CHECK_FALSE(InputActions::IsDown("Throw"));
		CHECK(InputActions::GetValue("Move") == glm::vec2(0.0f));
	}

}

TEST_SUITE("Core.InputFocus")
{
	TEST_CASE("A game in the background reads neutral gamepads from the frame it loses the focus, and a pad held as it comes back presses nothing")
	{
		FocusActionsProject project;
		StubProgram program(9);
		StubWindow& stub = *program.Stub;
		stub.OnProcessEvents = [](StubWindow& window, uint32_t call)
		{
			switch (call)
			{
				case 0: window.SetGamepad(0, StubWindow::GamepadState {}); break;
				case 1: window.SetGamepad(0, MakeHeldPad()); break;
				case 2: window.QueueFocus(false); break; // The player switches to another program, the pad still held
				case 5: window.QueueFocus(true); break;  // And comes back holding it
				case 7: window.SetGamepad(0, StubWindow::GamepadState {}); break;
				case 8: window.SetGamepad(0, MakeHeldPad()); break;
				default: break;
			}
		};
		uint32_t checkedFrames = 0;
		program.App->PushLayer(new FrameLayer([&](uint32_t update)
		{
			INFO("Update ", update);
			checkedFrames++;
			switch (update)
			{
				case 1:
					// A first-person game locks the cursor.
					CHECK(Input::IsWindowFocused());
					Input::SetGameCursorMode(CursorMode::Locked);
					CHECK(stub.Cursor == CursorMode::Locked);
					break;
				case 2:
					CHECK(InputActions::IsDown("Jump"));
					CHECK(InputActions::GetValue("Move").x > 0.5f);
					break;
				case 3:
					// The frame the focus goes: Input and the actions agree that nothing is held (the actions report Jump's
					// release), and the cursor is given back.
					CHECK_FALSE(Input::IsWindowFocused());
					CHECK(Input::IsEnabled());
					CHECK(stub.Cursor == CursorMode::Normal);
					CHECK(Input::IsGamepadConnected(0));
					CheckNothingHeld();
					CHECK(InputActions::IsReleased("Jump"));
					CHECK_FALSE(Input::IsRawGamepadButtonDown(0, GamepadButton::A));
					// Simulated input (tools, tests) reaches a game in the background.
					Input::SimulateGamepadButton(0, GamepadButton::B, true);
					break;
				case 4:
					CHECK(Input::IsGamepadButtonPressed(0, GamepadButton::B));
					Input::SimulateGamepadButton(0, GamepadButton::B, false);
					CheckNothingHeld();
					break;
				case 5:
					CHECK(Input::IsGamepadButtonReleased(0, GamepadButton::B));
					CheckNothingHeld();
					break;
				case 6:
				case 7:
					// Back, the pad still held: nothing presses, moves or throws until it is let go; the cursor is locked again.
					CHECK(Input::IsWindowFocused());
					CHECK(stub.Cursor == CursorMode::Locked);
					CheckNothingHeld();
					break;
				case 8:
					// Let go: no release of what the game never saw pressed.
					CHECK_FALSE(Input::IsGamepadButtonReleased(0, GamepadButton::A));
					CHECK_FALSE(InputActions::IsReleased("Jump"));
					break;
				case 9:
					// The next press is the player's.
					CHECK(Input::IsGamepadButtonPressed(0, GamepadButton::A));
					CHECK(Input::GetGamepadAxis(0, GamepadAxis::LeftX) == doctest::Approx(0.9f));
					CHECK(Input::GetGamepadAxis(0, GamepadAxis::RightTrigger) == doctest::Approx(1.0f));
					CHECK(InputActions::IsPressed("Jump"));
					CHECK(InputActions::IsPressed("Throw"));
					CHECK(InputActions::GetValue("Move").x > 0.5f);
					break;
				default:
					break;
			}
		}));
		program.App->Run();
		CHECK(checkedFrames == 9);
		program.App.reset();
		CHECK(Input::IsWindowFocused());
	}

	TEST_CASE("The click that brings the window forward is the game's in that frame, and actions see the release as the focus goes")
	{
		FocusActionsProject project;
		StubProgram program(3);
		program.Stub->Focused = false;
		program.Stub->OnProcessEvents = [](StubWindow& window, uint32_t call)
		{
			if (call == 1)
			{
				window.QueueFocus(true);
				window.QueueMouseButton(Mouse::ButtonLeft, true);
			}
			else if (call == 2)
			{
				// GLFW lets go of the keys and buttons a window held as it loses the focus.
				window.QueueFocus(false);
				window.QueueMouseButton(Mouse::ButtonLeft, false);
			}
		};
		uint32_t checkedFrames = 0;
		program.App->PushLayer(new FrameLayer([&](uint32_t update)
		{
			INFO("Update ", update);
			checkedFrames++;
			if (update == 1)
			{
				CHECK_FALSE(Input::IsWindowFocused());
			}
			else if (update == 2)
			{
				CHECK(Input::IsMouseButtonPressed(Mouse::ButtonLeft));
				CHECK(InputActions::IsPressed("Throw"));
			}
			else if (update == 3)
			{
				CHECK_FALSE(Input::IsMouseButtonDown(Mouse::ButtonLeft));
				CHECK(InputActions::IsReleased("Throw"));
			}
		}));
		program.App->Run();
		CHECK(checkedFrames == 3);
	}

	TEST_CASE("A binding capture takes no pad touched in the background, nor one still held as the focus comes back")
	{
		FocusActionsProject project;
		StubProgram program(6);
		program.Stub->OnProcessEvents = [](StubWindow& window, uint32_t call)
		{
			StubWindow::GamepadState pressed;
			pressed.Buttons[static_cast<size_t>(GamepadButton::A)] = true;
			switch (call)
			{
				case 0: window.SetGamepad(0, StubWindow::GamepadState {}); break;
				case 1:
					window.QueueFocus(false);
					window.SetGamepad(0, pressed);
					break;
				case 3: window.QueueFocus(true); break;
				case 4: window.SetGamepad(0, StubWindow::GamepadState {}); break;
				case 5: window.SetGamepad(0, pressed); break;
				default: break;
			}
		};
		uint32_t checkedFrames = 0;
		program.App->PushLayer(new FrameLayer([&](uint32_t update)
		{
			INFO("Update ", update);
			checkedFrames++;
			if (update == 1)
			{
				REQUIRE(InputActions::BeginCapture(InputCaptureDevices { .Keyboard = false, .Mouse = false, .Gamepad = true }));
			}
			else if (update < 6)
			{
				CHECK(InputActions::IsCapturing());
			}
			else
			{
				CHECK_FALSE(InputActions::IsCapturing());
				CHECK(InputActions::GetCapturedBinding() == std::optional<std::string>("Gamepad/A"));
			}
		}));
		program.App->Run();
		CHECK(checkedFrames == 6);
		InputActions::CancelCapture();
	}

	TEST_CASE("A program without a window keeps its input")
	{
		Input::SetWindowFocused(false);
		ApplicationSpecification specification;
		specification.Name = "InputFocusHeadless";
		specification.Headless = true;
		specification.Jobs.WorkerThreadCount = 1;
		specification.Jobs.IOThreadCount = 1;
		specification.MaxFrames = 1;
		Application application(specification);
		REQUIRE(application.IsRunning());
		bool focused = false;
		application.PushLayer(new FrameLayer([&](uint32_t) { focused = Input::IsWindowFocused() && Input::IsEnabled(); }));
		application.Run();
		CHECK(focused);
	}
}
