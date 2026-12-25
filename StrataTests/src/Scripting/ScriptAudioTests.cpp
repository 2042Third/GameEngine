#include <doctest/doctest.h>

#include "Audio/AudioTestUtils.h"
#include "Scripting/ScriptTestUtils.h"
#include "Strata/Audio/AudioComponents.h"
#include "Strata/Audio/AudioSystem.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/SceneSystem.h"
#include "Strata/Scripting/ScriptingComponents.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The scene the audio test scripts expect (StrataTests/Scripts/API/AudioScripts.cpp): "Speaker" runs `className` with
	// the clip in its Clip field and plays it (looping, not on start); "Mute" has no AudioSource; "Sleeper" is inactive.
	Entity CreateAudioScene(Scene& scene, AssetHandle clip, const std::string& className)
	{
		Entity speaker = scene.CreateEntity("Speaker");
		AudioSourceComponent& source = speaker.AddComponent<AudioSourceComponent>();
		source.Clip = clip;
		source.PlayOnStart = false;
		source.Loop = true;
		source.Spatial = false;
		ScriptEntry& entry = AddScriptEntry(speaker, className);
		AddFieldOverride(entry, "Clip", PropertyType::Asset, PropertyValue(UUID(clip)));

		scene.CreateEntity("Mute");
		Entity sleeper = scene.CreateEntity("Sleeper");
		sleeper.AddComponent<AudioSourceComponent>().Clip = clip;
		sleeper.SetActive(false);
		return speaker;
	}

	// Restores the engine-wide volumes a test changed.
	struct ScopedMasterVolume
	{
		float Previous = AudioEngine::GetMasterVolume();
		float PreviousMusic = AudioEngine::GetGroupVolume(AudioGroup::Music);

		~ScopedMasterVolume()
		{
			AudioEngine::SetMasterVolume(Previous);
			AudioEngine::SetGroupVolume(AudioGroup::Music, PreviousMusic);
		}
	};

	// Scenes play without their audio system while this lives (as in simulate mode, where audio does not run).
	class ScopedWithoutAudioSystem
	{
	public:
		ScopedWithoutAudioSystem()
		{
			// Re-registering appends: the systems that update after Audio (Effects) go too and come back after it in their
			// order, so that the update order ends as it was.
			const std::vector<SceneSystemDescriptor> descriptors = SceneSystemRegistry::GetAll();
			const auto audio = std::find_if(descriptors.begin(), descriptors.end(), [](const SceneSystemDescriptor& descriptor) { return descriptor.Name == "Audio"; });
			REQUIRE(audio != descriptors.end());
			m_Descriptors.assign(audio, descriptors.end());
			for (auto descriptor = m_Descriptors.rbegin(); descriptor != m_Descriptors.rend(); ++descriptor)
				REQUIRE(SceneSystemRegistry::Unregister(descriptor->Name));
			for (size_t index = 1; index < m_Descriptors.size(); index++)
				REQUIRE(SceneSystemRegistry::Register(m_Descriptors[index]));
		}

		~ScopedWithoutAudioSystem()
		{
			for (size_t index = 1; index < m_Descriptors.size(); index++)
				CHECK(SceneSystemRegistry::Unregister(m_Descriptors[index].Name));
			for (const SceneSystemDescriptor& descriptor : m_Descriptors)
				CHECK(SceneSystemRegistry::Register(descriptor));
		}

		ScopedWithoutAudioSystem(const ScopedWithoutAudioSystem&) = delete;
		ScopedWithoutAudioSystem& operator=(const ScopedWithoutAudioSystem&) = delete;
	private:
		std::vector<SceneSystemDescriptor> m_Descriptors; // Audio, then the systems registered after it
	};

	// Plays `className` on the speaker for one frame and checks its checks.
	void RunAudioScript(AssetHandle clip, const std::string& className, int32_t minimumChecks, std::optional<int32_t> mode = std::nullopt)
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity speaker = CreateAudioScene(scene, clip, className);
		if (mode)
			AddFieldOverride(speaker.GetComponent<ScriptComponent>().Scripts.back(), "Mode", PropertyType::Int, PropertyValue(*mode));
		scene.OnRuntimeStart();
		RunFrames(scene, 1);

		const ScriptSystem& system = GetScriptSystem(scene);
		CHECK(GetField<bool>(system, speaker, className, "Done"));
		CheckScriptChecks(system, speaker, className, minimumChecks);
		CHECK_FALSE(engine->IsFaulted());
		scene.OnRuntimeStop();
	}

}

TEST_SUITE("Scripting.Audio")
{
	TEST_CASE("Scripts play sources and one-shots and set the volumes of the game and its groups")
	{
		ScopedAudioEngine audioEngine;
		REQUIRE(audioEngine.Initialized);
		ScopedMasterVolume masterVolume;
		AudioProject project;
		const AssetHandle clip = project.AddClip(2.0f);
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity speaker = CreateAudioScene(scene, clip, "AudioAPI");
		scene.OnRuntimeStart();
		RunFrames(scene, 1);

		const ScriptSystem& system = GetScriptSystem(scene);
		CHECK(GetField<bool>(system, speaker, "AudioAPI", "Done"));
		CheckScriptChecks(system, speaker, "AudioAPI", 18);
		CHECK_FALSE(engine->IsFaulted());

		// The engine plays what the script asked for: the looping source and five one-shots, at the restored volume.
		AudioSystem* audio = scene.GetSystem<AudioSystem>();
		REQUIRE(audio != nullptr);
		CHECK(audio->IsPlaying(speaker));
		CHECK(audio->GetStats().OneShotCount == 5);
		const std::vector<AudioVoiceInfo> voices = audio->GetVoices();
		CHECK(std::count_if(voices.begin(), voices.end(), [](const AudioVoiceInfo& voice) { return voice.Group == AudioGroup::Music; }) == 2);
		CHECK(voices.back().Spatial);
		CHECK(voices.back().Position == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(AudioEngine::GetGroupVolume(AudioGroup::Music) == 0.75f);
		CHECK(AudioEngine::GetMasterVolume() == 1.0f);
		CHECK(MeasureRms() > 0.1f);
		scene.OnRuntimeStop();
	}

	TEST_CASE("Audio functions refuse misuse harmlessly")
	{
		ScopedAudioEngine audioEngine;
		REQUIRE(audioEngine.Initialized);
		ScopedMasterVolume masterVolume;
		AudioProject project;
		const AssetHandle clip = project.AddClip(2.0f);
		RunAudioScript(clip, "AudioMisuse", 21);
	}

	TEST_CASE("On an engine without volume groups, sounds played in one are still heard")
	{
		ScopedAudioEngine audioEngine;
		REQUIRE(audioEngine.Initialized);
		ScopedMasterVolume masterVolume;
		AudioProject project;
		RunAudioScript(project.AddClip(2.0f), "AudioWithoutGroups", 3);
	}

	TEST_CASE("Audio functions play nothing without audio output, in scenes without audio and on older engines")
	{
		ScopedMasterVolume masterVolume;
		AudioProject project;
		const AssetHandle clip = project.AddClip(2.0f);

		SUBCASE("Without audio output")
		{
			REQUIRE_FALSE(AudioEngine::IsInitialized());
			RunAudioScript(clip, "AudioUnavailable", 4, 0);
		}
		SUBCASE("In a scene without its audio system")
		{
			ScopedAudioEngine audioEngine;
			REQUIRE(audioEngine.Initialized);
			ScopedWithoutAudioSystem withoutAudio;
			RunAudioScript(clip, "AudioUnavailable", 4, 1);
		}
		SUBCASE("On an engine without the audio functions")
		{
			ScopedAudioEngine audioEngine;
			REQUIRE(audioEngine.Initialized);
			RunAudioScript(clip, "AudioUnavailable", 4, 2);
		}
	}
}
