// The main menu, on the root of the "Main Menu" prefab (its buttons send it their clicks): Play loads FirstScene, Settings
// opens the settings menu in its place, Quit ends the game. Cancel (Esc or the gamepad's B) closes the settings. After
// AttractDelaySeconds without input it starts the demo: FirstScene plays itself (its DemoTour) and comes back here.

#include "FirstPerson.h"
#include "SettingsMenu.h"

using namespace Strata;

class MainMenu : public Script
{
public:
	Entity Panel;
	Entity PlayButton;
	Entity SettingsButton;
	Entity QuitButton;
	Entity Settings;                 // The scene's settings menu (none: the entity named "Settings Menu")
	AssetHandle FirstScene;          // What Play loads (a scene field keeps it in pruned exports)
	AssetHandle ClickSound;
	float AttractDelaySeconds = 0.0f; // Seconds without input before the demo (0: never; FirstScene needs a DemoTour)
	bool Loading = false;            // Play was chosen (the regression test reads it)
	float IdleSeconds = 0.0f;        // Since the player last touched anything

	void OnCreate() override
	{
		if (ClickSound)
			Assets::RequestLoad(ClickSound);
		Time::SetTimeScale(1.0f);
		Input::SetCursorMode(CursorMode::Normal);
		FirstPerson::ApplySettings();
		FirstPerson::SetDemo(false);
		Loading = false;
		IdleSeconds = 0.0f;
		if (PlayButton.IsValid())
			PlayButton.GetUI().Focus();
		Log::Info("FirstPerson: main menu ready");
	}

	void OnUpdate(float) override
	{
		if (FirstPerson::WasKeyboardOrMouseUsed() || FirstPerson::WasGamepadUsed())
			IdleSeconds = 0.0f;
		else
			IdleSeconds += Time::GetUnscaledDeltaTime();
		if (!Loading && FirstScene && AttractDelaySeconds > 0.0f && IdleSeconds >= AttractDelaySeconds)
		{
			// Not over the settings: someone reading them is not gone.
			if (SettingsMenu* settings = SettingsMenu::Find(Settings); settings && settings->IsOpen())
			{
				IdleSeconds = 0.0f;
				return;
			}
			FirstPerson::SetDemo(true);
			Loading = Game::LoadScene(FirstScene);
			if (Loading)
				Log::Info("FirstPerson: demo starts");
			else
				FirstPerson::SetDemo(false);
			return;
		}
		if (!UI::IsActionPressed(UIAction::Cancel))
			return;
		if (SettingsMenu* settings = SettingsMenu::Find(Settings); settings && settings->IsOpen() && !settings->IsCapturing())
			settings->Close();
	}

	void OnUIClick(Entity widget) override
	{
		if (Loading)
			return;
		FirstPerson::PlayInterfaceSound(ClickSound);
		if (widget == PlayButton)
		{
			if (!FirstScene)
			{
				Log::Warn("FirstPerson: the main menu's FirstScene is not set");
				return;
			}
			Loading = Game::LoadScene(FirstScene);
			if (Loading)
				Log::Info("FirstPerson: starting the game");
		}
		else if (widget == SettingsButton)
		{
			if (SettingsMenu* settings = SettingsMenu::Find(Settings))
				settings->Open(SettingsButton, Panel);
		}
		else if (widget == QuitButton)
		{
			Game::Quit(0);
		}
	}
};

ST_SCRIPT_CLASS(MainMenu)
{
	ST_SCRIPT_FIELD(Panel);
	ST_SCRIPT_FIELD(PlayButton);
	ST_SCRIPT_FIELD(SettingsButton);
	ST_SCRIPT_FIELD(QuitButton);
	ST_SCRIPT_FIELD(Settings);
	ST_SCRIPT_FIELD(FirstScene);
	ST_SCRIPT_FIELD(ClickSound);
	ST_SCRIPT_FIELD(AttractDelaySeconds);
	ST_SCRIPT_FIELD(Loading);
	ST_SCRIPT_FIELD(IdleSeconds);
}
