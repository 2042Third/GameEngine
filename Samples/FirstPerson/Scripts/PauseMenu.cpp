// The pause menu, on the root of the "Pause Menu" prefab (its buttons send it their clicks): the Pause action (Esc or the
// gamepad's Start) stops time (Time::SetTimeScale(0)) and shows the menu with the cursor free: Resume, Settings (the
// settings menu in its place), Restart, Main Menu and Quit; the last two save the game first where the level has a Save
// Game. Pause again, or the UI's Cancel (Esc or the gamepad's B), closes the settings, then resumes with the cursor locked
// for mouse look. The main menu's demo cannot be paused (any input ends it).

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
	AssetHandle MainMenuScene;       // None: the Main Menu button is hidden
	AssetHandle ClickSound;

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
		Paused = false;
	}

	void OnUpdate(float) override
	{
		TimeScale = Time::GetTimeScale();
		if (FirstPerson::IsDemo())
			return;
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
			Log::Info("FirstPerson: restart");
			Game::ReloadScene();
		}
		else if (widget == MainMenuButton && MainMenuScene)
		{
			SaveBeforeLeaving();
			Time::SetTimeScale(1.0f);
			Log::Info("FirstPerson: back to the main menu");
			Game::LoadScene(MainMenuScene);
		}
		else if (widget == QuitButton)
		{
			SaveBeforeLeaving();
			Game::Quit(0);
		}
	}
private:
	void SaveBeforeLeaving()
	{
		if (SaveGame* game = SaveGame::Find())
			game->Leave();
	}

	void Pause()
	{
		Paused = true;
		Pauses++;
		Time::SetTimeScale(0.0f);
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
	ST_SCRIPT_FIELD(MainMenuScene);
	ST_SCRIPT_FIELD(ClickSound);
	ST_SCRIPT_FIELD(Paused);
	ST_SCRIPT_FIELD(Pauses);
	ST_SCRIPT_FIELD(TimeScale);
}
