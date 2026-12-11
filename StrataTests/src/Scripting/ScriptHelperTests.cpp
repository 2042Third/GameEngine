#include <doctest/doctest.h>

#include "Scripting/ScriptTestUtils.h"
#include "Strata/Core/EngineServices.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/SaveFiles.h"
#include "Strata/Input/Input.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Scene.h"
#include "TestHelpers.h"

#include <filesystem>
#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

// The SDK's gameplay helpers (StrataScript/Gameplay.h and SaveData.h) are checked inside the API test module
// (StrataTests/Scripts/API/HelperScripts.cpp): the engine has classes named like some of them (Random, Timer), so they
// cannot be compiled into the test executable.
TEST_SUITE("Scripting.Helpers")
{
	TEST_CASE("Random and Timer behave as documented")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity entity = scene.CreateEntity("Helpers");
		AddScriptEntry(entity, "HelperChecks");
		scene.OnRuntimeStart();
		CheckScriptChecks(GetScriptSystem(scene), entity, "HelperChecks", 32);
		scene.OnRuntimeStop();
	}

	TEST_CASE("SaveData round trips values and records and restores entities through a save file")
	{
		// The action audit wrote its own format for which coins were gone (finding 11).
		const std::filesystem::path root = CreateTemporaryDirectory("ScriptSaveData");
		SaveDirectory saves(root / "Saves");
		EngineServices::ScopedProvider<IGameSaves> provider(saves);
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity entity = scene.CreateEntity("Saver");
		AddScriptEntry(entity, "SaveDataChecks");
		scene.OnRuntimeStart();
		RunFrames(scene, 4);
		const ScriptSystem& system = GetScriptSystem(scene);
		CHECK(GetField<bool>(system, entity, "SaveDataChecks", "Done"));
		CheckScriptChecks(system, entity, "SaveDataChecks", 38);
		scene.OnRuntimeStop();

		const std::optional<std::string> text = FileSystem::ReadText(root / "Saves" / "Progress.save");
		REQUIRE(text);
		CHECK(text->rfind("StrataSaveData 1\ni =Coins 2\ne ", 0) == 0);
		CHECK(text->find("\nt =Coin ") != std::string::npos);
	}

	TEST_CASE("SaveData written in one run of a scene restores its entities in a fresh run: collected coins stay gone")
	{
		// The coins are the scene's own, so each run's copy gives them the same ids (the audit's restart after a save).
		const std::filesystem::path root = CreateTemporaryDirectory("ScriptSaveAcrossRuns");
		SaveDirectory saves(root / "Saves");
		EngineServices::ScopedProvider<IGameSaves> provider(saves);
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Ref<Scene> edited = CreateRef<Scene>();
		Entity saver = edited->CreateEntity("Saver");
		AddScriptEntry(saver, "SaveAcrossRuns");
		const glm::vec3 keptAt(1.0f, 0.0f, 0.0f);
		Entity kept = edited->CreateEntity("Kept");
		kept.GetComponent<TransformComponent>().Translation = keptAt;
		kept.MarkModified<TransformComponent>();
		Entity taken = edited->CreateEntity("Taken");
		Entity pushed = edited->CreateEntity("Pushed");
		for (Entity coin : { kept, taken, pushed })
			coin.AddComponent<TagComponent>("Coin");

		// The first run collects one coin, pushes another and saves.
		{
			Ref<Scene> play = Scene::Copy(edited);
			play->OnRuntimeStart();
			RunFrames(*play, 3);
			const ScriptSystem& system = GetScriptSystem(*play);
			const Entity script = play->GetEntityByUUID(saver.GetUUID());
			CHECK(GetField<bool>(system, script, "SaveAcrossRuns", "Saved"));
			CHECK_FALSE(GetField<bool>(system, script, "SaveAcrossRuns", "Restored"));
			CheckScriptChecks(system, script, "SaveAcrossRuns", 2);
			play->OnRuntimeStop();
		}
		REQUIRE(FileSystem::IsRegularFile(root / "Saves" / "AcrossRuns.save"));

		// A fresh run starts with all three coins where the scene has them; the save takes it back to where it was.
		Ref<Scene> play = Scene::Copy(edited);
		REQUIRE(play->GetEntityByUUID(taken.GetUUID()));
		play->OnRuntimeStart();
		RunFrames(*play, 2);
		const ScriptSystem& system = GetScriptSystem(*play);
		const Entity script = play->GetEntityByUUID(saver.GetUUID());
		CHECK(GetField<bool>(system, script, "SaveAcrossRuns", "Restored"));
		CHECK_FALSE(GetField<bool>(system, script, "SaveAcrossRuns", "Saved"));
		CheckScriptChecks(system, script, "SaveAcrossRuns", 1);
		CHECK_FALSE(play->GetEntityByUUID(taken.GetUUID()));
		const Entity pushedAgain = play->GetEntityByUUID(pushed.GetUUID());
		REQUIRE(pushedAgain);
		CHECK(pushedAgain.GetComponent<TransformComponent>().Translation == glm::vec3(7.0f, 8.0f, 9.0f));
		const Entity keptAgain = play->GetEntityByUUID(kept.GetUUID());
		REQUIRE(keptAgain);
		CHECK(keptAgain.GetComponent<TransformComponent>().Translation == keptAt);
		play->OnRuntimeStop();
	}

	TEST_CASE("Motion's LookAt and SmoothDamp behave as documented")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity entity = scene.CreateEntity("Motion");
		AddScriptEntry(entity, "MotionChecks");
		scene.OnRuntimeStart();
		CheckScriptChecks(GetScriptSystem(scene), entity, "MotionChecks", 15);
		scene.OnRuntimeStop();
	}

	TEST_CASE("KeyRepeat fires on the press, after the delay and then at the interval while the key is held")
	{
		ScopedScriptEngine engine(GetTestScriptModule(STRATA_TEST_SCRIPTS_API));
		Scene scene;
		Entity probe = scene.CreateEntity("Probe");
		AddScriptEntry(probe, "KeyRepeatProbe");
		scene.OnRuntimeStart();

		// Leaves the global input state clean for other tests, also when a check fails.
		struct ScopedInput
		{
			ScopedInput() { Input::Reset(); }
			~ScopedInput() { Input::Reset(); }
		} input;

		// 1/32 s frames add up exactly, so the delay (4 frames) and the interval (2 frames) end exactly on frames.
		for (int32_t frame = 0; frame < 20; frame++)
		{
			Input::BeginFrame();
			if (frame == 2 || frame == 15)
				Input::ProcessKey(Key::Space, true);
			else if (frame == 13 || frame == 16)
				Input::ProcessKey(Key::Space, false);
			scene.OnUpdateRuntime(1.0f / 32.0f);
		}
		CHECK(GetField<std::string>(GetScriptSystem(scene), probe, "KeyRepeatProbe", "Fires") == "2,6,8,10,12,15,");
		scene.OnRuntimeStop();
	}
}
