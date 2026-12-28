// The main menu, on the root of the "Main Menu" prefab (its buttons send it their clicks), under the game's own title.
// Continue goes on with the saved game (SaveGame) and shows only while there is one; Play loads FirstScene, and with a save
// reads "New Game" and asks first, for that game's next save replaces the old one: the question takes the menu's place, and
// Back or Cancel takes it back. Settings opens the settings menu in the menu's place, Quit ends the game. Cancel (Esc or the
// gamepad's B) closes the settings too. After AttractDelaySeconds without input it starts the demo: FirstScene plays itself
// (its DemoTour) and comes back here.

#include "FirstPerson.h"
#include "SaveGame.h"
#include "SettingsMenu.h"

#include <algorithm>
#include <string_view>

using namespace Strata;

namespace
{

	// The prefab's title, which makes way for the game's own; another text is the developer's, and stays.
	constexpr std::string_view c_TitlePlaceholder = "Your Game";
	// A click right after the question is the end of a double click on Play, not an answer.
	constexpr double c_AnswerDelaySeconds = 0.5;
	constexpr float c_SmallestTitle = 24.0f;

	// About how wide the longest word of `text` is, in font sizes (a little on the wide side of the default font: a script
	// cannot measure text). Characters beyond ASCII count as one each.
	float EstimateLongestWord(std::string_view text)
	{
		float longest = 0.0f;
		float width = 0.0f;
		for (const char character : text)
		{
			const unsigned char byte = static_cast<unsigned char>(character);
			if (byte == ' ' || byte == '\n')
				width = 0.0f;
			else if (byte >= 0xC0)
				width += 1.0f; // The first byte of a longer character
			else if (byte < 0x80)
			{
				if (std::string_view("iljtfrI.,:;'!|-()").find(character) != std::string_view::npos)
					width += 0.42f;
				else if (std::string_view("mwMW@%&").find(character) != std::string_view::npos)
					width += 0.98f;
				else
					width += byte >= 'A' && byte <= 'Z' ? 0.74f : 0.62f;
			}
			longest = std::max(longest, width);
		}
		return longest;
	}

}

class MainMenu : public Script
{
public:
	Entity Panel;
	Entity Title;                    // A UIText that shows the game's title while it reads "Your Game"
	Entity Notice;                   // A UIText for the question before a new game, and for a save that cannot be opened
	Entity ContinueButton;
	Entity PlayButton;
	Entity SettingsButton;
	Entity QuitButton;
	Entity BackButton;               // Takes the question back; shows with it
	Entity Settings;                 // The scene's settings menu (none: the entity named "Settings Menu")
	AssetHandle FirstScene;          // What Play loads (a scene field keeps it in pruned exports)
	AssetHandle ClickSound;
	std::string NewGameText = "New Game";                // What Play reads while there is a save
	std::string StartOverText = "Start Over";            // And while the question waits for its answer
	// What the menu says before a new game while there is a save (empty: it does not ask).
	std::string OverwriteText = "Your saved game will be replaced the next time the game saves.";
	std::string UnreadableText = "The saved game cannot be opened.";
	float AttractDelaySeconds = 0.0f; // Seconds without input before the demo (0: never; a FirstScene without a Demo Tour comes back at once)
	bool Loading = false;            // Play was chosen (the regression test reads it)
	float IdleSeconds = 0.0f;        // Since the player last touched anything

	void OnCreate() override
	{
		if (ClickSound)
			Assets::RequestLoad(ClickSound);
		Time::SetTimeScale(1.0f);
		Input::SetCursorMode(CursorMode::Normal);
		FirstPerson::ApplySettings();
		FirstPerson::SetDemo(false); // Forgets a level without a tour, unless the menu is just back from there
		Loading = false;
		IdleSeconds = 0.0f;
		ShowTitle();
		m_Save = SaveGame::GetSaveState();
		if (m_Save == SaveGame::SaveState::Damaged)
			Log::Warn("FirstPerson: the saved game cannot be opened (its file is damaged)");
		ShowMenu();
		if (const Entity first = CanContinue() && ContinueButton.IsValid() ? ContinueButton : PlayButton; first.IsValid())
			first.GetUI().Focus();
		Log::Info("FirstPerson: main menu ready");
	}

	void OnReload() override
	{
		m_Save = SaveGame::GetSaveState();
		ShowMenu();
	}

	void OnUpdate(float) override
	{
		FirstPerson::FollowFocus();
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
			Loading = FirstPerson::StartDemo(FirstScene);
			if (Loading)
			{
				SaveGame::BeginNewGame();
				Log::Info("FirstPerson: demo starts");
				return;
			}
			IdleSeconds = 0.0f;
		}
		if (Loading || !UI::IsActionPressed(UIAction::Cancel))
			return;
		if (SettingsMenu* settings = SettingsMenu::Find(Settings); settings && settings->IsOpen())
		{
			if (!settings->IsCapturing())
				settings->Close();
		}
		else if (m_Asked)
		{
			TakeQuestionBack();
		}
	}

	void OnUIClick(Entity widget) override
	{
		if (Loading || (m_Asked && Time::GetRealTime() - m_AskedAt < c_AnswerDelaySeconds))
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
			m_Save = SaveGame::SaveState::Damaged;
			ShowMenu();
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
			if (m_Save != SaveGame::SaveState::None && !m_Asked && !OverwriteText.empty())
			{
				m_Asked = true;
				m_AskedAt = Time::GetRealTime();
				ShowMenu();
				// The safe answer has the focus: pressing on without reading loses nothing.
				if (BackButton.IsValid())
					BackButton.GetUI().Focus();
				return;
			}
			SaveGame::BeginNewGame();
			Loading = Game::LoadScene(FirstScene);
			if (Loading)
				Log::Info("FirstPerson: starting the game");
		}
		else if (widget == BackButton)
		{
			TakeQuestionBack();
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
private:
	bool CanContinue() const { return m_Save == SaveGame::SaveState::Ready; }

	void TakeQuestionBack()
	{
		m_Asked = false;
		ShowMenu();
		if (PlayButton.IsValid())
			PlayButton.GetUI().Focus();
	}

	// The title of Project Settings > Game, or the project's name, in a size whose longest word fits its box.
	void ShowTitle()
	{
		const std::string title = Game::GetTitle();
		if (!Title.IsValid() || title.empty() || Title.GetUI().GetText() != c_TitlePlaceholder)
			return;
		Title.GetUI().SetText(title);
		const float size = Title.GetProperty<float>("UIText", "FontSize").value_or(0.0f);
		const glm::vec2 box = Title.GetProperty<glm::vec2>("UIRect", "Size").value_or(glm::vec2(0.0f));
		const float longest = EstimateLongestWord(title);
		if (size > c_SmallestTitle && box.x > 0.0f && longest * size > box.x)
			Title.SetProperty("UIText", "FontSize", std::max(box.x / longest, c_SmallestTitle));
	}

	// What shows, by the save and whether the menu asks: the menu's buttons, or the question with its two answers.
	void ShowMenu()
	{
		Show(ContinueButton, CanContinue() && !m_Asked);
		Show(SettingsButton, !m_Asked);
		Show(QuitButton, !m_Asked);
		Show(BackButton, m_Asked);
		const std::string notice = m_Asked ? OverwriteText : m_Save == SaveGame::SaveState::Damaged ? UnreadableText : std::string();
		if (Notice.IsValid())
			Notice.GetUI().SetText(notice);
		Show(Notice, !notice.empty());
		// Without a save Play keeps the text it has in the prefab.
		const Entity label = m_Save != SaveGame::SaveState::None && PlayButton.IsValid() ? FirstPerson::FindLabel(PlayButton) : Entity();
		if (label.IsValid())
			label.GetUI().SetText(m_Asked ? StartOverText : NewGameText);
	}

	static void Show(Entity entity, bool shown)
	{
		if (entity.IsValid())
			entity.SetActive(shown);
	}

	SaveGame::SaveState m_Save = SaveGame::SaveState::None;
	bool m_Asked = false;            // The question shows
	double m_AskedAt = 0.0;
};

ST_SCRIPT_CLASS(MainMenu)
{
	ST_SCRIPT_FIELD(Panel);
	ST_SCRIPT_FIELD(Title);
	ST_SCRIPT_FIELD(Notice);
	ST_SCRIPT_FIELD(ContinueButton);
	ST_SCRIPT_FIELD(PlayButton);
	ST_SCRIPT_FIELD(SettingsButton);
	ST_SCRIPT_FIELD(QuitButton);
	ST_SCRIPT_FIELD(BackButton);
	ST_SCRIPT_FIELD(Settings);
	ST_SCRIPT_FIELD(FirstScene);
	ST_SCRIPT_FIELD(ClickSound);
	ST_SCRIPT_FIELD(NewGameText);
	ST_SCRIPT_FIELD(StartOverText);
	ST_SCRIPT_FIELD(OverwriteText);
	ST_SCRIPT_FIELD(UnreadableText);
	ST_SCRIPT_FIELD(AttractDelaySeconds);
	ST_SCRIPT_FIELD(Loading);
	ST_SCRIPT_FIELD(IdleSeconds);
}
