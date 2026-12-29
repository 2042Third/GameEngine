// The pause menu, on the root of the "Pause Menu" prefab (its buttons send it their clicks): the Pause action (Esc or the
// gamepad's Start) stops time (Time::SetTimeScale(0)) and shows the menu with the cursor free: Resume, Settings (the
// settings menu in its place), Restart, Main Menu and Quit; the last two save the game first where the level has a Save
// Game, and when that fails say so and leave only when pressed again. Restart goes back to the save of this level where there
// is one ("Back to Last Save": starting it as it was made would let the next save replace the player's progress), else it
// starts the level as it was made. Pause again, or the UI's Cancel (Esc or the gamepad's B), closes the settings, then
// resumes with the cursor locked for mouse look. The menu also opens when the player leaves the game for another program
// (Alt+Tab), and waits for them there. The main menu's demo cannot be paused (any input ends it).

#include "FirstPerson.h"
#include "SaveGame.h"
#include "SettingsMenu.h"

using namespace Strata;

class PauseMenu : public Script
{
public:
	Entity Panel;
	Entity ResumeButton;
	Entity SettingsButton;
	Entity RestartButton;
	Entity MainMenuButton;
	Entity QuitButton;
	Entity Settings;                 // The scene's settings menu (none: the entity named "Settings Menu")
	Entity Notice;                   // A UIText for what went wrong (none: the menu then leaves even when saving failed)
	AssetHandle MainMenuScene;       // None: the Main Menu button is hidden
	AssetHandle ClickSound;
	std::string RestartText = "Restart";            // What Restart reads while this play of the level is in no save
	std::string LastSaveText = "Back to Last Save"; // And while it is

	bool Paused = false;             // What the menu does (the regression test reads it)
	int32_t Pauses = 0;
	float TimeScale = 1.0f;          // The game's time scale, as of the latest update

	void OnCreate() override
	{
		if (ClickSound)
			Assets::RequestLoad(ClickSound);
		if (Panel.IsValid())
			Panel.SetActive(false);
		if (MainMenuButton.IsValid())
			MainMenuButton.SetActive(static_cast<bool>(MainMenuScene));
		SetNotice("");
		Paused = false;
	}

	void OnUpdate(float) override
	{
		TimeScale = Time::GetTimeScale();
		const bool left = FirstPerson::FollowFocus();
		if (FirstPerson::IsDemo())
		{
			m_DemoSeconds += Time::GetUnscaledDeltaTime();
			FirstPerson::EndDemoWithoutTour(m_DemoSeconds);
			return;
		}
		// The player switched to another program: the game waits for them.
		if (left && !Paused)
		{
			Pause();
			TimeScale = Time::GetTimeScale();
			return;
		}
		// Esc is both Pause and Cancel: one press is one step back.
		const bool back = Input::IsActionPressed(FirstPerson::c_PauseAction) || (Paused && UI::IsActionPressed(UIAction::Cancel));
		if (!back)
			return;
		SettingsMenu* settings = SettingsMenu::Find(Settings);
		if (!Paused)
			Pause();
		else if (settings && settings->IsOpen())
		{
			if (!settings->IsCapturing())
				settings->Close();
		}
		else
			Resume();
		TimeScale = Time::GetTimeScale();
	}

	void OnUIClick(Entity widget) override
	{
		if (!Paused)
			return;
		FirstPerson::PlayInterfaceSound(ClickSound);
		if (widget != m_LeavesUnsaved)
			SetNotice("");
		if (widget == ResumeButton)
		{
			Resume();
		}
		else if (widget == SettingsButton)
		{
			if (SettingsMenu* settings = SettingsMenu::Find(Settings))
				settings->Open(SettingsButton, Panel);
		}
		else if (widget == RestartButton)
		{
			Time::SetTimeScale(1.0f);
			if (SaveGame* game = SaveGame::Find(); game && game->ReturnToSave())
			{
				Log::Info("FirstPerson: back to the last save");
				return;
			}
			Log::Info("FirstPerson: restart");
			SaveGame::BeginNewGame();
			Game::ReloadScene();
		}
		else if (widget == MainMenuButton && MainMenuScene)
		{
			if (!SaveBeforeLeaving(widget))
				return;
			Time::SetTimeScale(1.0f);
			Log::Info("FirstPerson: back to the main menu");
			Game::LoadScene(MainMenuScene);
		}
		else if (widget == QuitButton)
		{
			if (SaveBeforeLeaving(widget))
				Game::Quit(0);
		}
	}
private:
	// Whether the player may leave with `button`: saved, nothing to save, or told already that it cannot be saved.
	bool SaveBeforeLeaving(Entity button)
	{
		SaveGame* game = SaveGame::Find();
		std::string problem;
		if (!game || game->Leave(problem) || !Notice.IsValid() || button == m_LeavesUnsaved)
			return true;
		SetNotice(problem + "\nPress again to leave without saving");
		m_LeavesUnsaved = button;
		return false;
	}

	void SetNotice(const std::string& text)
	{
		m_LeavesUnsaved = Entity();
		if (Notice.IsValid())
			Notice.GetUI().SetText(text);
	}

	void ShowRestartText()
	{
		const Entity label = RestartButton.IsValid() ? FirstPerson::FindLabel(RestartButton) : Entity();
		if (!label.IsValid())
			return;
		const SaveGame* game = SaveGame::Find();
		label.GetUI().SetText(game && game->CanReturnToSave() ? LastSaveText : RestartText);
	}

	void Pause()
	{
		Paused = true;
		Pauses++;
		Time::SetTimeScale(0.0f);
		SetNotice("");
		ShowRestartText();
		if (Panel.IsValid())
			Panel.SetActive(true);
		if (ResumeButton.IsValid())
			ResumeButton.GetUI().Focus();
		Input::SetCursorMode(CursorMode::Normal);
		Log::Info("FirstPerson: paused");
	}

	void Resume()
	{
		Paused = false;
		if (SettingsMenu* settings = SettingsMenu::Find(Settings); settings && settings->IsOpen())
			settings->Close();
		if (Panel.IsValid())
			Panel.SetActive(false);
		UI::ClearFocus();
		Time::SetTimeScale(1.0f);
		Input::SetCursorMode(CursorMode::Locked);
		Log::Info("FirstPerson: resumed");
	}

	Entity m_LeavesUnsaved;          // The button that leaves although the game could not be saved: the player was told
	float m_DemoSeconds = 0.0f;      // In the main menu's demo, since the level began
};

ST_SCRIPT_CLASS(PauseMenu)
{
	ST_SCRIPT_FIELD(Panel);
	ST_SCRIPT_FIELD(ResumeButton);
	ST_SCRIPT_FIELD(SettingsButton);
	ST_SCRIPT_FIELD(RestartButton);
	ST_SCRIPT_FIELD(MainMenuButton);
	ST_SCRIPT_FIELD(QuitButton);
	ST_SCRIPT_FIELD(Settings);
	ST_SCRIPT_FIELD(Notice);
	ST_SCRIPT_FIELD(MainMenuScene);
	ST_SCRIPT_FIELD(ClickSound);
	ST_SCRIPT_FIELD(RestartText);
	ST_SCRIPT_FIELD(LastSaveText);
	ST_SCRIPT_FIELD(Paused);
	ST_SCRIPT_FIELD(Pauses);
	ST_SCRIPT_FIELD(TimeScale);
}
