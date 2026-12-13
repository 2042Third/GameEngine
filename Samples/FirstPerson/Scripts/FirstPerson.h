#pragma once

// What the kit's scripts share across its scenes: the player's settings (read from their save file once, kept in the
// script module while the game switches scenes), how prompts and the settings menu name controls, and the names of the
// project's input actions.

#include "StrataScript/StrataScript.h"

#include <string>
#include <string_view>

namespace FirstPerson
{

	struct GameSettings
	{
		float MasterVolume = 0.8f;       // 0 to 1
		float MouseSensitivity = 1.0f;   // 0.25 to 3: times the player's degrees per pixel of mouse movement
		float GamepadSensitivity = 1.0f; // 0.25 to 3: times the player's turn speed with the right stick fully over
		bool InvertY = false;            // Mouse up and the stick pushed up look down
	};

	// The settings the game runs with: read from the save file the first time they are asked for (defaults for what the
	// file lacks or holds out of range, or without one).
	GameSettings& GetSettings();
	// Writes the settings to their save file and applies them; false when the write failed (logged).
	bool SaveSettings();
	// Applies what takes effect outside the scripts that read the settings: the master volume.
	void ApplySettings();

	// "Key/E" -> "E", "Mouse/Left" -> "Left Mouse", "Gamepad/X" -> "Pad X", "Gamepad/RightTrigger+" -> "Pad RightTrigger".
	std::string DescribeBinding(std::string_view binding);
	// The control a prompt names for an action: its first gamepad binding when `gamepad`, else its first keyboard or
	// mouse binding; "?" when it has none of those (the player unbound it).
	std::string GetControlName(std::string_view action, bool gamepad);
	// Whether a binding is a gamepad's (rebinding the keyboard keeps those).
	bool IsGamepadBinding(std::string_view binding);

	// Plays an interface sound (clicks, toggles) if it is set.
	void PlayInterfaceSound(Strata::AssetHandle clip, float volume = 0.6f);

	// The project's input actions (Project Settings > Input Actions, the Gameplay map).
	inline constexpr std::string_view c_MoveAction = "Gameplay/Move";
	inline constexpr std::string_view c_LookAction = "Gameplay/Look";
	inline constexpr std::string_view c_JumpAction = "Gameplay/Jump";
	inline constexpr std::string_view c_RunAction = "Gameplay/Run";
	inline constexpr std::string_view c_InteractAction = "Gameplay/Interact";
	inline constexpr std::string_view c_ThrowAction = "Gameplay/Throw";
	inline constexpr std::string_view c_RespawnAction = "Gameplay/Respawn";
	inline constexpr std::string_view c_PauseAction = "Gameplay/Pause";

}
