#include "FirstPerson.h"

#include <algorithm>
#include <optional>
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
		s_Settings.MouseSensitivity = ReadRange(save, "MouseSensitivity", defaults.MouseSensitivity, 0.25f, 3.0f);
		s_Settings.GamepadSensitivity = ReadRange(save, "GamepadSensitivity", defaults.GamepadSensitivity, 0.25f, 3.0f);
		s_Settings.InvertY = save.GetInt("InvertY").value_or(0) != 0;
		return s_Settings;
	}

	bool SaveSettings()
	{
		const GameSettings& settings = GetSettings();
		SaveData save;
		save.SetFloat("MasterVolume", settings.MasterVolume);
		save.SetFloat("MouseSensitivity", settings.MouseSensitivity);
		save.SetFloat("GamepadSensitivity", settings.GamepadSensitivity);
		save.SetInt("InvertY", settings.InvertY ? 1 : 0);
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
		Audio::SetMasterVolume(GetSettings().MasterVolume);
	}

	bool IsGamepadBinding(std::string_view binding)
	{
		return binding.rfind("Gamepad/", 0) == 0;
	}

	std::string DescribeBinding(std::string_view binding)
	{
		if (binding.rfind("Key/", 0) == 0)
			return std::string(binding.substr(4));
		if (binding.rfind("Mouse/", 0) == 0)
			return std::string(binding.substr(6)) + " Mouse";
		if (IsGamepadBinding(binding))
		{
			std::string name(binding.substr(8));
			// A half axis ("RightTrigger+") is pressed by pulling it: the sign says nothing to a player.
			if (!name.empty() && (name.back() == '+' || name.back() == '-'))
				name.pop_back();
			return "Pad " + name;
		}
		return std::string(binding);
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

	void PlayInterfaceSound(AssetHandle clip, float volume)
	{
		if (clip)
			Audio::PlayOneShot(clip, volume);
	}

}
