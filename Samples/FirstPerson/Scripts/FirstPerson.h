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
		float MasterVolume = 0.8f;       // 0 to 1, as the two below: of everything the game plays
		float MusicVolume = 0.8f;        // Of the sources in the Music group (an Audio Source's Group)
		float EffectsVolume = 1.0f;      // Of all other sounds
		float MouseSensitivity = 1.0f;   // 0.25 to 3: times the player's degrees per pixel of mouse movement
		float GamepadSensitivity = 1.0f; // 0.25 to 3: times the player's turn speed with the right stick fully over
		bool InvertY = false;            // Mouse up and the stick pushed up look down
		// What the player switched mirror reflections off from (SettingsMenu), which makes their graphics Custom: "Recommended", a
		// preset's name or "Custom", empty while they did not; and the option's value then. The engine keeps the choice itself.
		std::string MirrorsOffFrom;
		std::string MirrorsBefore;
	};

	// The settings the game runs with: read from the save file the first time they are asked for (defaults for what the
	// file lacks or holds out of range, or without one).
	GameSettings& GetSettings();
	// Writes the settings to their save file and applies them; false when the write failed (logged).
	bool SaveSettings();
	// Applies what takes effect outside the scripts that read the settings: the volumes (silence while the player is away).
	void ApplySettings();
	// Every scene's menu (the main or the pause menu) calls this every update: as the player leaves the game for another
	// program it falls silent, its music included, and as they come back it sounds as the settings say, which never change.
	// True in the update they left in. Only leaving counts, so a game started behind other windows runs and is heard.
	bool FollowFocus();

	// A binding as a player reads it: "Key/E" -> "E", "Key/LeftShift" -> "Left Shift", "Key/D1" -> "1", "Mouse/Left" ->
	// "Left Mouse", "Gamepad/X" -> "Pad X", "Gamepad/RightTrigger+" -> "Pad RT", "Gamepad/LeftThumb" -> "Pad LS".
	std::string DescribeBinding(std::string_view binding);
	// The control a prompt names for an action: its first gamepad binding when `gamepad`, else its first keyboard or
	// mouse binding; "?" when it has none of those (the player unbound it).
	std::string GetControlName(std::string_view action, bool gamepad);
	// Whether a binding is a gamepad's (rebinding the keyboard keeps those).
	bool IsGamepadBinding(std::string_view binding);
	// The Gameplay action other than `except` that a keyboard or mouse binding already belongs to (also as a part of a
	// two-axis binding such as Move's "2D:Key/W,Key/S,Key/A,Key/D"); empty when none does.
	std::string FindActionUsing(std::string_view binding, std::string_view except);

	// What the player touched this frame, for prompts that name the device in use and for menus that wait for anyone: a
	// gamepad button pressed or a stick or trigger pushed, and a mouse movement, a mouse button, or a Gameplay or UI action
	// pressed while the gamepad is at rest (so rebound keys and the arrow keys count without a list of keys).
	bool WasGamepadUsed();
	bool WasKeyboardOrMouseUsed();

	// An entity's name as a prompt says it: "Crate 3" -> "Crate" (numbers that only tell copies apart are dropped).
	std::string GetDisplayName(const Strata::Entity& entity);

	// The demo the main menu starts after a while without input (MainMenu's AttractDelaySeconds): the level plays itself
	// (DemoTour) until it ends or the player touches anything. Kept in the script module while the scenes switch.
	bool IsDemo();
	// False while no demo runs (the main menu starts anew) also forgets that a level had none.
	void SetDemo(bool demo);
	// Starts the demo in `level` (the main menu calls it): false, doing nothing, when the level was just found to have none.
	bool StartDemo(Strata::AssetHandle level);
	// The level's Demo Tour is there to play it.
	void SetDemoPlayed();
	// A level of your own may have no Demo Tour: nobody would play it, and it would wait for input it does not take. What every
	// level has (the player, the pause menu) calls this in each update of the demo with the seconds since it was made: the demo
	// goes back to the main menu, which does not start it again.
	void EndDemoWithoutTour(float seconds);

	// A button's label: its first child with a UIText, or a null entity.
	Strata::Entity FindLabel(const Strata::Entity& button);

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
	// Every Gameplay action (rebinding checks them for a control another one already uses).
	inline constexpr std::string_view c_GameplayActions[] = { c_MoveAction, c_LookAction, c_JumpAction, c_RunAction, c_InteractAction,
		c_ThrowAction, c_RespawnAction, c_PauseAction };

}
