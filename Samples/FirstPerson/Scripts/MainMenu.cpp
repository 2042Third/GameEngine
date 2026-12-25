// The main menu, on the root of the "Main Menu" prefab (its buttons send it their clicks), under the game's own title.
// Continue goes on with the saved game (SaveGame) and shows only while there is one; Play loads FirstScene, and with a save
// reads "New Game" and asks once before a new game may overwrite it; Settings opens the settings menu in its place, Quit
// ends the game. Cancel (Esc or the gamepad's B) closes the settings. After AttractDelaySeconds without input it starts the
// demo: FirstScene plays itself (its DemoTour) and comes back here.

#include "FirstPerson.h"
#include "SaveGame.h"
#include "SettingsMenu.h"

using namespace Strata;

class MainMenu : public Script
{
public:
	Entity Panel;
	Entity Title;                    // A UIText that shows the game's title (none: write a title of your own)
	Entity ContinueButton;
	Entity PlayButton;
	Entity SettingsButton;
	Entity QuitButton;
	Entity Settings;                 // The scene's settings menu (none: the entity named "Settings Menu")
	AssetHandle FirstScene;          // What Play loads (a scene field keeps it in pruned exports)
	AssetHandle ClickSound;
	std::string NewGameText = "New Game";                // What Play reads while there is a save
	std::string OverwriteText = "Overwrite your save?";  // What it asks before a new game (empty: it does not ask)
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
		// The title of Project Settings > Game, or the project's name.
		if (const std::string title = Game::GetTitle(); Title.IsValid() && !title.empty())
			Title.GetUI().SetText(title);
		m_HasSave = SaveGame::HasSave();
		if (ContinueButton.IsValid())
			ContinueButton.SetActive(m_HasSave);
		ShowPlayText(false);
		if (const Entity first = m_HasSave && ContinueButton.IsValid() ? ContinueButton : PlayButton; first.IsValid())
			first.GetUI().Focus();
		Log::Info("FirstPerson: main menu ready");
	}

	void OnReload() override
	{
		m_HasSave = SaveGame::HasSave();
		ShowPlayText(false);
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
			SaveGame::BeginNewGame();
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
		if (widget == ContinueButton)
		{
			Loading = SaveGame::Continue();
			if (Loading)
			{
				Log::Info("FirstPerson: continuing the game");
				return;
			}
			Log::Warn("FirstPerson: the saved game cannot go on: its level is not in the game any more");
			ContinueButton.SetActive(false);
			if (PlayButton.IsValid())
				PlayButton.GetUI().Focus();
		}
		else if (widget == PlayButton)
		{
			if (!FirstScene)
			{
				Log::Warn("FirstPerson: the main menu's FirstScene is not set");
				return;
			}
			if (m_HasSave && !m_Asked && !OverwriteText.empty())
			{
				ShowPlayText(true);
				return;
			}
			SaveGame::BeginNewGame();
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

	void OnUIFocusChanged(Entity widget, bool focused) override
	{
		// Turned away from the question: that was a no.
		if (m_Asked && widget == PlayButton && !focused)
			ShowPlayText(false);
	}
private:
	// Play's label while there is a save: NewGameText, or the question.
	void ShowPlayText(bool ask)
	{
		m_Asked = ask;
		const Entity label = m_HasSave && PlayButton.IsValid() ? FirstPerson::FindLabel(PlayButton) : Entity();
		if (label.IsValid())
			label.GetUI().SetText(ask ? OverwriteText : NewGameText);
	}

	bool m_HasSave = false;
	bool m_Asked = false;            // Play asks whether to overwrite the save
};

ST_SCRIPT_CLASS(MainMenu)
{
	ST_SCRIPT_FIELD(Panel);
	ST_SCRIPT_FIELD(Title);
	ST_SCRIPT_FIELD(ContinueButton);
	ST_SCRIPT_FIELD(PlayButton);
	ST_SCRIPT_FIELD(SettingsButton);
	ST_SCRIPT_FIELD(QuitButton);
	ST_SCRIPT_FIELD(Settings);
	ST_SCRIPT_FIELD(FirstScene);
	ST_SCRIPT_FIELD(ClickSound);
	ST_SCRIPT_FIELD(NewGameText);
	ST_SCRIPT_FIELD(OverwriteText);
	ST_SCRIPT_FIELD(AttractDelaySeconds);
	ST_SCRIPT_FIELD(Loading);
	ST_SCRIPT_FIELD(IdleSeconds);
}
