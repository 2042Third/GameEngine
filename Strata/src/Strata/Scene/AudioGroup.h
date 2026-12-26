#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Strata
{

	// The volume groups of a game's sound: every source and one-shot belongs to one, and a game gives its players a slider
	// for each (IAudioOutput::SetGroupVolume). Kept here, below the Audio module, because scripts name them through the scene
	// services. Values are stored by name in scenes and by number in the script ABI (StrataScriptAudioGroup): only append.
	enum class AudioGroup : uint8_t
	{
		Effects = 0, // Whatever is not music: impacts, footsteps, ambience, the interface
		Music
	};

	inline constexpr size_t c_AudioGroupCount = 2;
	inline constexpr std::array<std::string_view, c_AudioGroupCount> c_AudioGroupNames = { "Effects", "Music" };

	constexpr std::string_view GetAudioGroupName(AudioGroup group)
	{
		const size_t index = static_cast<size_t>(group);
		return index < c_AudioGroupCount ? c_AudioGroupNames[index] : std::string_view();
	}

}
