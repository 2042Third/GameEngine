// The gameplay helpers (Random, Timer, KeyRepeat, SaveData), scene streaming (a sub-scene loaded and unloaded, a model instantiated
// many times once everything it uses is in), the game's window, save files and graphics options, and the game flow (Game)
// on "Game Features". Every runner provides a window (the editor records the requests, the runtime applies them after the
// frame or, headless, reports them), a save directory (the editor's project, the runners' temporary directories, a shipped
// game's user data: the script deletes what it saved) and graphics options (the script leaves no choice saved). The in-process runners set
// QuitFrame to the frame they play after the scenario (PlayFeatureQuitFrame): in it, the script asks for scene loads and
// then to quit with QuitCode (set by the scene), and the runners check that whoever runs the scene (the headless scene
// itself, the editor, the game runtime) honors the quit. The real executables' runs never set it, so their games keep
// running for as many frames as they play.

#include "FeatureScript.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace FeatureTest;

class GameFeatures : public FeatureScript
{
public:
	// The helpers are members, not fields: the hot reload (after frame 100) starts them over, so they finish before.
	static constexpr int32_t c_TickFrames = 60;
	static constexpr int32_t c_CheckFrame = 90;

	int32_t QuitFrame = -1; // Never, unless a runner sets it
	int32_t QuitCode = 0;
	int32_t CountdownFrame = -1; // The frame the one-shot timer elapsed in
	int32_t Ticks = 0;           // Times the repeating timer elapsed during the first c_TickFrames frames
	int32_t KeyRepeats = 0;      // Frames KeyRepeat fired in
	// Streaming: 0 while the sub-scene and the model load, 1 once both were used and the sub-scene unloaded, 2 once its
	// entities are gone.
	int32_t StreamPhase = 0;
	Entity SubSceneFloor;      // The sub-scene's top-level entity
	int32_t InstancesMade = 0; // Model instances InstantiateMany made

	void OnCreate() override
	{
		Journal(*this, "GameFeatures", "OnCreate");
		Expect(QuitCode != 0, "the scene sets the exit code");
		CheckRandom();
		CheckWindow();
		CheckSaves();
		CheckGraphics();
		m_Countdown.Start(0.5f);
		m_Ticker.Start(0.1f, true);
		StartStreaming();
	}

	void OnUpdate(float deltaTime) override
	{
		const int32_t frame = GetFrame();
		if (m_Countdown.Update(deltaTime) > 0)
		{
			CountdownFrame = frame;
			Expect(!m_Countdown.IsRunning() && m_Countdown.GetRemaining() == 0.0f && m_Countdown.GetProgress() == 1.0f, "a one-shot Timer stops when it elapses");
		}
		if (frame < c_TickFrames)
		{
			Ticks += m_Ticker.Update(deltaTime);
		}
		else if (frame == c_TickFrames)
		{
			m_Ticker.Stop();
			Expect(!m_Ticker.IsRunning() && m_Ticker.Update(deltaTime) == 0, "Timer::Stop");
		}
		// The runners hold Space for two frames (see InputFeatures): the press, and the repeat after the short delay.
		if (m_KeyRepeat.Update(deltaTime))
			KeyRepeats++;
		UpdateStreaming();

		if (frame == c_CheckFrame)
		{
			Expect(StreamPhase == 2, "the sub-scene loads and unloads, and the model instances are made, in time");
			// Game time: frames of 1/60 s, one of them at half speed (see TimeFeatures).
			Expect(CountdownFrame >= 29 && CountdownFrame <= 31, "a Timer of 0.5 s elapses after 30 frames");
			Expect(Ticks >= 9 && Ticks <= 10, "a repeating Timer of 0.1 s elapses about ten times a second");
			Expect(KeyRepeats == 2, "KeyRepeat fires on the press and after the delay");
			Completed = true;
		}
		else if (frame == QuitFrame)
		{
			const AssetHandle scene = Assets::Find("Scenes/Feature.stscene");
			Expect(Game::LoadScene(scene), "Game::LoadScene(handle)");
			Expect(Game::LoadScene("Scenes/Feature.stscene"), "Game::LoadScene(path)");
			Expect(Game::ReloadScene(), "Game::ReloadScene");
			Game::Quit(QuitCode);
			Journal(*this, "GameFeatures", "Quit");
		}
	}
private:
	// A sub-scene and a model's whole closure start loading; no scene switch is under way.
	void StartStreaming()
	{
		m_Model = Assets::Find("Models/Platform.gltf");
		const float progress = Assets::GetLoadProgress(m_Model);
		Expect(progress >= 0.0f && progress <= 1.0f, "Assets::GetLoadProgress loads what a model uses");
		m_SubScene = Scene::LoadAdditive("Scenes/FeatureSub.stscene");
		Expect(m_SubScene.IsValid() && m_SubScene.GetID() != 0, "Scene::LoadAdditive");
		Expect(Game::GetSceneLoadProgress() < 0.0f, "Game::GetSceneLoadProgress without a scene switch");
		Expect(Game::GetScene() == Assets::Find("Scenes/Feature.stscene"), "Game::GetScene is the running scene's asset");
		Journal(*this, "GameFeatures", "LoadAdditive");
	}

	void UpdateStreaming()
	{
		if (StreamPhase == 0)
		{
			if (!m_SubScene.IsLoaded() || Assets::GetLoadProgress(m_Model) < 1.0f)
				return;
			SubSceneFloor = Scene::FindEntityByName("Sub Floor");
			Expect(SubSceneFloor.IsValid() && Scene::FindEntitiesByTag("Streamed").size() == 2, "a loaded sub-scene's entities are in the scene");
			Journal(*this, "GameFeatures", "SubSceneLoaded");

			// Three model instances in one call, under this entity, far from the scenario; destroyed at once.
			std::vector<glm::mat4> transforms;
			for (int index = 0; index < 3; index++)
				transforms.push_back(glm::translate(glm::mat4(1.0f), glm::vec3(-40.0f - 4.0f * static_cast<float>(index), 0.0f, 40.0f)));
			const std::vector<Entity> instances = Scene::InstantiateMany(m_Model, transforms, GetEntity());
			InstancesMade = static_cast<int32_t>(instances.size());
			Expect(instances.size() == 3 && instances[2].GetParent() == GetEntity() && instances[2].GetName() == "Platform", "Scene::InstantiateMany");
			if (instances.size() == 3)
				Expect(Near(instances[1].GetTransform().GetTranslation(), glm::vec3(-44.0f, 0.0f, 40.0f)), "each instance gets its transform");
			for (Entity instance : instances)
				instance.Destroy();

			Expect(m_SubScene.Unload(), "SubScene::Unload");
			Expect(!m_SubScene.IsLoaded(), "an unloaded sub-scene is not loaded");
			StreamPhase = 1;
		}
		else if (StreamPhase == 1)
		{
			Expect(!SubSceneFloor.IsValid() && Scene::FindEntitiesByTag("Streamed").empty(), "an unloaded sub-scene's entities are gone");
			Expect(!m_SubScene.Unload(), "a sub-scene unloads once");
			Journal(*this, "GameFeatures", "SubSceneUnloaded");
			StreamPhase = 2;
		}
	}

	void CheckWindow()
	{
		Expect(Game::GetTitle() == "Strata Feature Test", "Game::GetTitle is the project's title");
		Expect(Game::SetWindowMode(WindowMode::Windowed), "Game::SetWindowMode");
		Expect(Game::SetResolution(1280, 720), "Game::SetResolution");
		Expect(Game::SetVSync(true), "Game::SetVSync");
		// The size before the requests apply: the window's, the editor's game view, or zero for a headless game.
		const glm::uvec2 size = Game::GetWindowSize();
		Expect(size.x <= 16384 && size.y <= 16384, "Game::GetWindowSize");
		// Whoever runs the test may be in another program: either answer is right in a window.
		Expect(Game::IsFocused() || size != glm::uvec2(0), "Game::IsFocused: a game without a window is never left");
	}

	void CheckSaves()
	{
		const std::string progress = "checkpoint " + std::to_string(QuitCode);
		const std::vector<uint8_t> bytes = { 0, 1, 2, 254, 255 };
		Expect(Game::WriteSaveFile("Feature Progress", progress), "Game::WriteSaveFile(text)");
		Expect(Game::WriteSaveFile("Feature.bin", std::span<const uint8_t>(bytes)), "Game::WriteSaveFile(bytes)");
		Expect(Game::ReadSaveText("Feature Progress") == progress, "Game::ReadSaveText");
		Expect(Game::ReadSaveFile("Feature.bin") == bytes, "Game::ReadSaveFile");
		const std::vector<std::string> saves = Game::ListSaveFiles();
		const auto listed = [&saves](const char* name) { return std::find(saves.begin(), saves.end(), name) != saves.end(); };
		Expect(listed("Feature Progress") && listed("Feature.bin"), "Game::ListSaveFiles");
		Expect(Game::DeleteSaveFile("Feature Progress") && Game::DeleteSaveFile("Feature.bin"), "Game::DeleteSaveFile");
		Expect(!Game::ReadSaveText("Feature Progress") && !Game::DeleteSaveFile("Feature.bin"), "deleted saves are gone");

		// SaveData: a value and this entity's record through a save file, restored into the entity as it was.
		const Entity self = GetEntity();
		const glm::vec3 position = self.GetTransform().GetTranslation();
		SaveData save;
		save.SetInt("QuitCode", QuitCode);
		save.SetFloat("Volume", 0.8f);
		save.SetString("Name", "Feature Hero");
		save.SetVector("Checkpoint", position);
		save.SetInt("Scratch", 1);
		Expect(save.Has("Scratch") && save.Remove("Scratch") && !save.Has("Scratch"), "SaveData::Has, Remove");
		Expect(save.RecordEntity(self) && save.HasEntity(self), "SaveData::RecordEntity, HasEntity");
		Expect(save.RecordEntities("Feature SaveData Nothing") == 0, "SaveData::RecordEntities of a tag no entity has");
		Expect(save.Write("Feature SaveData"), "SaveData::Write");
		SaveData loaded;
		Expect(loaded.Read("Feature SaveData") && loaded.GetInt("QuitCode", 0) == QuitCode, "SaveData::Read, GetInt");
		Expect(loaded.GetFloat("Volume", 0.0f) == 0.8f && loaded.GetString("Name", "") == "Feature Hero" && loaded.GetVector("Checkpoint", glm::vec3(0.0f)) == position,
			"SaveData::GetFloat, GetString, GetVector");
		Expect(loaded.RestoreEntities("Feature SaveData Nothing") == 0, "SaveData::RestoreEntities of the tag");
		Expect(loaded.RestoreEntities() == 1 && self.GetTransform().GetTranslation() == position && self.IsActive(), "SaveData::RestoreEntities");
		SaveData copy;
		Expect(copy.FromText(loaded.ToText()) && copy.ToText() == save.ToText(), "SaveData::ToText, FromText");
		copy.Clear();
		Expect(!copy.Has("QuitCode"), "SaveData::Clear");
		Expect(Game::DeleteSaveFile("Feature SaveData"), "the SaveData file is deleted");
	}

	// The players' graphics options over the feature project's Custom quality (FeatureTest.stproj: 3 cascades of 1024).
	void CheckGraphics()
	{
		const std::vector<GraphicsOption> options = Graphics::Options();
		Expect(!options.empty() && options.front().Name == "Preset" && options.front().Type == GraphicsOptionType::Choice
			&& options.front().Choices.size() == 5 && options.front().Choices[4] == "Custom", "Graphics::Options lists Preset first with its five choices");
		const std::optional<GraphicsOption> cascades = Graphics::FindOption("shadowcascades");
		Expect(cascades && cascades->Name == "ShadowCascades" && cascades->Type == GraphicsOptionType::Int && cascades->Min == 1.0 && cascades->Max >= 3.0
			&& !cascades->Title.empty() && !cascades->Description.empty(), "Graphics::FindOption ignores case");
		const std::optional<GraphicsOption> lodError = Graphics::FindOption("LODErrorPixels");
		Expect(lodError && lodError->Type == GraphicsOptionType::Float, "a Float option");
		Expect(Graphics::Get<std::string>("Preset").has_value() && Graphics::Get<int32_t>("ShadowCascades").has_value()
			&& Graphics::Get<float>("LODErrorPixels").has_value(), "Graphics::Get reads the value in effect");
		Expect(Graphics::GetPreset().has_value() && Graphics::GetPresetName(QualityPreset::Ultra) == "Ultra", "Graphics::GetPreset, GetPresetName");

		// A player's preset, then a row, which switches to Custom from the look in effect (unless the program's command line
		// fixes the preset for the session: the choices are kept, the source says so).
		Expect(Graphics::SetPreset(QualityPreset::Low), "Graphics::SetPreset");
		const std::optional<GraphicsOption> preset = Graphics::FindOption("Preset");
		const bool commandLine = preset && preset->Source == GraphicsOptionSource::CommandLine;
		Expect(commandLine || (preset && preset->Source == GraphicsOptionSource::Player && Graphics::GetPreset() == QualityPreset::Low),
			"the player's preset applies");
		// A run with --quality says so (StrataRuntime.FeatureTestQuality expects the line: the runtime hands the preset to the
		// game's graphics options, where scripts see it, not to the renderer alone).
		if (commandLine)
			Log::Info("FeatureTest graphics: the command line fixes the preset (", Graphics::GetPresetName(Graphics::GetPreset().value_or(QualityPreset::Custom)),
				") over the player's choice");
		Expect(Graphics::Set<int32_t>("ShadowCascades", 2), "Graphics::Set<int32_t>");
		Expect(commandLine || (Graphics::GetPreset() == QualityPreset::Custom && Graphics::Get<int32_t>("ShadowCascades") == 2
			&& Graphics::Get<std::string>("ShadowResolution") == std::string("1024")), "a row switches the preset to Custom from Low's look");
		Expect(Graphics::Set("ShadowResolution", "2048") && Graphics::Set("ShadowResolution", std::string_view("AutoFine")), "Graphics::Set of a choice");
		Expect(!commandLine || Graphics::FindOption("ShadowResolution").value_or(GraphicsOption {}).Source == GraphicsOptionSource::CommandLine, "the command line's source");
		Expect(Graphics::Reset("ShadowCascades") && Graphics::Reset(), "Graphics::Reset");
		Expect(commandLine || Graphics::FindOption("Preset").value_or(GraphicsOption {}).Source == GraphicsOptionSource::Project, "the project's quality applies again");
		// No choice is left saved in the runner's save directory.
		Expect(Graphics::Save(), "Graphics::Save");
	}

	void CheckRandom()
	{
		Random random(static_cast<uint64_t>(QuitCode));
		Random replay;
		replay.Seed(static_cast<uint64_t>(QuitCode));
		bool same = true;
		for (int index = 0; index < 16; index++)
			same &= random.NextUInt() == replay.NextUInt();
		Expect(same, "Random: a seed fixes the sequence");
		const int32_t die = random.Range(1, 6);
		const float unit = random.NextFloat();
		const float offset = random.Range(-1.0f, 1.0f);
		Expect(die >= 1 && die <= 6 && unit >= 0.0f && unit < 1.0f && offset >= -1.0f && offset < 1.0f, "Random ranges");
		Expect(random.Chance(1.0f) && !random.Chance(0.0f), "Random::Chance");
	}
private:
	Timer m_Countdown;
	Timer m_Ticker;
	KeyRepeat m_KeyRepeat { Key::Space, 0.01f, 1.0f };
	AssetHandle m_Model;
	SubScene m_SubScene;
};

ST_SCRIPT_CLASS(GameFeatures)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Completed);
	ST_SCRIPT_FIELD(QuitFrame);
	ST_SCRIPT_FIELD(QuitCode);
	ST_SCRIPT_FIELD(CountdownFrame);
	ST_SCRIPT_FIELD(Ticks);
	ST_SCRIPT_FIELD(KeyRepeats);
	ST_SCRIPT_FIELD(StreamPhase);
	ST_SCRIPT_FIELD(SubSceneFloor);
	ST_SCRIPT_FIELD(InstancesMade);
}
