#include "FirstPerson.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <utility>
#include <vector>

using namespace Strata;

namespace FirstPerson
{

	namespace
	{
		// The save file of the settings (a SaveData: keyed values, written bit-exactly).
		constexpr std::string_view c_SettingsFile = "Settings";

		GameSettings s_Settings;
		bool s_Loaded = false;
		bool s_Demo = false;
		bool s_DemoPlayed = false;     // The running level has a Demo Tour
		AssetHandle s_DemoMenu;        // The scene the demo was started from
		AssetHandle s_LevelWithoutDemo; // The level that was found to have no Demo Tour
		bool s_Focused = false; // Game::IsFocused in the last update; false first, so a start behind other windows is no loss
		bool s_Away = false;    // The player left for another program: the game is silent

		// Gamepad controls a player knows by their short names.
		constexpr std::pair<std::string_view, std::string_view> c_GamepadNames[] = {
			{ "LeftBumper", "LB" }, { "RightBumper", "RB" }, { "LeftTrigger", "LT" }, { "RightTrigger", "RT" },
			{ "LeftThumb", "LS" }, { "RightThumb", "RS" }, { "LeftStick", "Left Stick" }, { "RightStick", "Right Stick" },
			{ "LeftX", "Left Stick" }, { "LeftY", "Left Stick" }, { "RightX", "Right Stick" }, { "RightY", "Right Stick" },
			{ "DPadUp", "D-pad Up" }, { "DPadDown", "D-pad Down" }, { "DPadLeft", "D-pad Left" }, { "DPadRight", "D-pad Right" } };

		constexpr GamepadButton c_GamepadButtons[] = { GamepadButton::A, GamepadButton::B, GamepadButton::X, GamepadButton::Y,
			GamepadButton::LeftBumper, GamepadButton::RightBumper, GamepadButton::Back, GamepadButton::Start, GamepadButton::LeftThumb,
			GamepadButton::RightThumb, GamepadButton::DPadUp, GamepadButton::DPadRight, GamepadButton::DPadDown, GamepadButton::DPadLeft };

		// "LeftShift" -> "Left Shift", "PageUp" -> "Page Up": a space before each capital that follows a lowercase letter.
		std::string SplitWords(std::string_view name)
		{
			std::string words;
			for (size_t index = 0; index < name.size(); index++)
			{
				const unsigned char character = static_cast<unsigned char>(name[index]);
				if (index > 0 && std::isupper(character) && std::islower(static_cast<unsigned char>(name[index - 1])))
					words += ' ';
				words += name[index];
			}
			return words;
		}

		std::string DescribeKey(std::string_view key)
		{
			if (key.size() == 2 && key[0] == 'D' && std::isdigit(static_cast<unsigned char>(key[1])))
				return std::string(key.substr(1));
			if (key == "Escape")
				return "Esc";
			if (key == "LeftControl" || key == "RightControl")
				return key[0] == 'L' ? "Left Ctrl" : "Right Ctrl";
			if (key.rfind("KP", 0) == 0 && key.size() > 2)
				return "Keypad " + SplitWords(key.substr(2));
			return SplitWords(key);
		}

		// The keyboard and mouse bindings a binding text holds: itself, or the parts of a two-axis one ("2D:Key/W,Key/S,...").
		std::vector<std::string_view> GetBindingParts(std::string_view binding)
		{
			std::vector<std::string_view> parts;
			if (binding.rfind("2D:", 0) != 0)
			{
				parts.push_back(binding);
				return parts;
			}
			std::string_view rest = binding.substr(3);
			while (!rest.empty())
			{
				const size_t comma = rest.find(',');
				parts.push_back(rest.substr(0, comma));
				if (comma == std::string_view::npos)
					break;
				rest = rest.substr(comma + 1);
			}
			return parts;
		}

		float ReadRange(const SaveData& save, std::string_view key, float fallback, float low, float high)
		{
			const std::optional<float> value = save.GetFloat(key);
			if (!value || !(*value >= low && *value <= high))
				return fallback;
			return *value;
		}
	}

	GameSettings& GetSettings()
	{
		if (s_Loaded)
			return s_Settings;
		s_Loaded = true;
		SaveData save;
		if (!save.Read(c_SettingsFile))
			return s_Settings;
		const GameSettings defaults;
		s_Settings.MasterVolume = ReadRange(save, "MasterVolume", defaults.MasterVolume, 0.0f, 1.0f);
		s_Settings.MusicVolume = ReadRange(save, "MusicVolume", defaults.MusicVolume, 0.0f, 1.0f);
		s_Settings.EffectsVolume = ReadRange(save, "EffectsVolume", defaults.EffectsVolume, 0.0f, 1.0f);
		s_Settings.MouseSensitivity = ReadRange(save, "MouseSensitivity", defaults.MouseSensitivity, 0.25f, 3.0f);
		s_Settings.GamepadSensitivity = ReadRange(save, "GamepadSensitivity", defaults.GamepadSensitivity, 0.25f, 3.0f);
		s_Settings.InvertY = save.GetInt("InvertY").value_or(0) != 0;
		s_Settings.MirrorsOffFrom = save.GetString("MirrorsOffFrom", "");
		s_Settings.MirrorsBefore = save.GetString("MirrorsBefore", "");
		return s_Settings;
	}

	bool SaveSettings()
	{
		const GameSettings& settings = GetSettings();
		SaveData save;
		save.SetFloat("MasterVolume", settings.MasterVolume);
		save.SetFloat("MusicVolume", settings.MusicVolume);
		save.SetFloat("EffectsVolume", settings.EffectsVolume);
		save.SetFloat("MouseSensitivity", settings.MouseSensitivity);
		save.SetFloat("GamepadSensitivity", settings.GamepadSensitivity);
		save.SetInt("InvertY", settings.InvertY ? 1 : 0);
		save.SetString("MirrorsOffFrom", settings.MirrorsOffFrom);
		save.SetString("MirrorsBefore", settings.MirrorsBefore);
		ApplySettings();
		if (!save.Write(c_SettingsFile))
		{
			Log::Warn("FirstPerson: the settings could not be saved");
			return false;
		}
		Log::Info("FirstPerson: settings saved");
		return true;
	}

	void ApplySettings()
	{
		const GameSettings& settings = GetSettings();
		Audio::SetMasterVolume(s_Away ? 0.0f : settings.MasterVolume);
		Audio::SetGroupVolume(AudioGroup::Music, settings.MusicVolume);
		Audio::SetGroupVolume(AudioGroup::Effects, settings.EffectsVolume);
	}

	bool FollowFocus()
	{
		const bool focused = Game::IsFocused();
		if (focused == s_Focused)
			return false;
		s_Focused = focused;
		s_Away = !focused;
		ApplySettings();
		return s_Away;
	}

	bool IsGamepadBinding(std::string_view binding)
	{
		return binding.rfind("Gamepad/", 0) == 0;
	}

	std::string DescribeBinding(std::string_view binding)
	{
		if (binding.rfind("Key/", 0) == 0)
			return DescribeKey(binding.substr(4));
		if (binding.rfind("Mouse/", 0) == 0)
			return SplitWords(binding.substr(6)) + " Mouse";
		if (IsGamepadBinding(binding))
		{
			std::string_view name = binding.substr(8);
			// A half axis ("RightTrigger+") is pressed by pulling it: the sign says nothing to a player.
			if (!name.empty() && (name.back() == '+' || name.back() == '-'))
				name.remove_suffix(1);
			for (const auto& [control, shortName] : c_GamepadNames)
			{
				if (name == control)
					return "Pad " + std::string(shortName);
			}
			return "Pad " + SplitWords(name);
		}
		return std::string(binding);
	}

	std::string FindActionUsing(std::string_view binding, std::string_view except)
	{
		for (const std::string_view action : c_GameplayActions)
		{
			if (action == except)
				continue;
			for (const std::string& existing : Input::GetActionBindings(action))
			{
				for (const std::string_view part : GetBindingParts(existing))
				{
					if (part == binding)
						return std::string(action.substr(action.find('/') + 1));
				}
			}
		}
		return {};
	}

	bool WasGamepadUsed()
	{
		if (!Input::IsGamepadConnected())
			return false;
		for (const GamepadButton button : c_GamepadButtons)
		{
			if (Input::IsGamepadButtonPressed(button))
				return true;
		}
		return glm::length(Input::GetGamepadStick(GamepadStick::Left)) > 0.3f || glm::length(Input::GetGamepadStick(GamepadStick::Right)) > 0.3f
			|| Input::GetGamepadAxis(GamepadAxis::LeftTrigger) > 0.5f || Input::GetGamepadAxis(GamepadAxis::RightTrigger) > 0.5f;
	}

	bool WasKeyboardOrMouseUsed()
	{
		if (glm::length(Input::GetMouseDelta()) > 2.0f || Input::IsMouseButtonPressed(Mouse::ButtonLeft)
			|| Input::IsMouseButtonPressed(Mouse::ButtonRight) || Input::IsMouseButtonPressed(Mouse::ButtonMiddle))
			return true;
		// An action without a gamepad at work: a key did it, whichever key the player bound.
		if (Input::IsGamepadConnected())
		{
			for (const GamepadButton button : c_GamepadButtons)
			{
				if (Input::IsGamepadButtonDown(button))
					return false;
			}
			if (glm::length(Input::GetGamepadStick(GamepadStick::Left)) > 0.0f || glm::length(Input::GetGamepadStick(GamepadStick::Right)) > 0.0f
				|| Input::GetGamepadAxis(GamepadAxis::LeftTrigger) > 0.0f || Input::GetGamepadAxis(GamepadAxis::RightTrigger) > 0.0f)
				return false;
		}
		for (const std::string_view action : c_GameplayActions)
		{
			if (action == c_LookAction)
				continue;
			if (action == c_MoveAction ? glm::length(Input::GetActionValue(action)) > 0.0f : Input::IsActionPressed(action))
				return true;
		}
		return UI::IsActionPressed(UIAction::Submit) || UI::IsActionPressed(UIAction::Cancel) || UI::IsActionPressed(UIAction::Up)
			|| UI::IsActionPressed(UIAction::Down) || UI::IsActionPressed(UIAction::Left) || UI::IsActionPressed(UIAction::Right);
	}

	std::string GetDisplayName(const Entity& entity)
	{
		std::string name = entity.GetName();
		const size_t space = name.find_last_of(' ');
		if (space != std::string::npos && space > 0 && space + 1 < name.size()
			&& std::all_of(name.begin() + static_cast<std::ptrdiff_t>(space) + 1, name.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
			name.resize(space);
		return name;
	}

	bool IsDemo()
	{
		return s_Demo;
	}

	void SetDemo(bool demo)
	{
		// The module outlives a play in the editor: the person may have put a Demo Tour into the level since.
		if (!demo && !s_Demo)
			s_LevelWithoutDemo = AssetHandle();
		s_Demo = demo;
	}

	bool StartDemo(AssetHandle level)
	{
		if (!level || level == s_LevelWithoutDemo || !Game::LoadScene(level))
			return false;
		s_Demo = true;
		s_DemoPlayed = false;
		s_DemoMenu = Game::GetScene();
		return true;
	}

	void SetDemoPlayed()
	{
		s_DemoPlayed = true;
		if (Game::GetScene() == s_LevelWithoutDemo)
			s_LevelWithoutDemo = AssetHandle();
	}

	void EndDemoWithoutTour(float seconds)
	{
		constexpr float c_TourSeconds = 1.0f; // More than the scripts of a level need to be made in any order
		if (!s_Demo || s_DemoPlayed || seconds < c_TourSeconds)
			return;
		s_DemoPlayed = true; // Said once: the demo is over, though nothing is saved until the menu is back (its OnCreate ends it)
		s_LevelWithoutDemo = Game::GetScene();
		Log::Warn("FirstPerson: this level has no Demo Tour, so the main menu's demo has nothing to show and ends. For a game without a "
			"demo set Attract Delay Seconds of the Main Menu script to 0");
		if (s_DemoMenu && Game::LoadScene(s_DemoMenu))
			return;
		s_Demo = false;
		Game::ReloadScene();
	}

	std::string GetControlName(std::string_view action, bool gamepad)
	{
		for (const std::string& binding : Input::GetActionBindings(action))
		{
			if (IsGamepadBinding(binding) == gamepad)
				return DescribeBinding(binding);
		}
		return "?";
	}

	Entity FindLabel(const Entity& button)
	{
		for (const Entity child : button.GetChildren())
		{
			if (child.HasComponent("UIText"))
				return child;
		}
		return Entity();
	}

	void PlayInterfaceSound(AssetHandle clip, float volume)
	{
		if (clip)
			Audio::PlayOneShot(clip, volume);
	}

}
