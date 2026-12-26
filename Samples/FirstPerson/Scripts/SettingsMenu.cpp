#include "SettingsMenu.h"

#include "FirstPerson.h"

#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{
	// "Gameplay/Jump" -> "Jump".
	std::string_view GetActionTitle(std::string_view action)
	{
		const size_t slash = action.find('/');
		return slash == std::string_view::npos ? action : action.substr(slash + 1);
	}

	// Where the graphics preset comes from: the player, a run's --quality, or nobody's choice yet.
	GraphicsOptionSource GetGraphicsSource()
	{
		const std::optional<GraphicsOption> preset = Graphics::FindOption("Preset");
		return preset ? preset->Source : GraphicsOptionSource::Project;
	}

	bool IsGraphicsChosen()
	{
		const GraphicsOptionSource source = GetGraphicsSource();
		return source == GraphicsOptionSource::Player || source == GraphicsOptionSource::CommandLine;
	}

	// Whether the scenes' mirrors, waters and polished floors with a Planar Reflection show it.
	bool AreMirrorsOn()
	{
		return Graphics::Get<std::string>("PlanarReflections") != "Off";
	}

	// Whether they are off because the player said so: the game's own quality may leave them out too.
	bool AreMirrorsSwitchedOff()
	{
		return !AreMirrorsOn() && GetGraphicsSource() == GraphicsOptionSource::Player && Graphics::GetPreset() == QualityPreset::Custom;
	}

	constexpr std::string_view c_Recommended = "Recommended";
	constexpr std::string_view c_Custom = "Custom";

	// The preset with this name (Graphics::GetPresetName), except Custom.
	std::optional<QualityPreset> FindPreset(std::string_view name)
	{
		for (const QualityPreset preset : { QualityPreset::Low, QualityPreset::Medium, QualityPreset::High, QualityPreset::Ultra })
		{
			if (name == Graphics::GetPresetName(preset))
				return preset;
		}
		return std::nullopt;
	}

	// What the Graphics row shows: the choice in effect, or, while the mirrors are all that makes it Custom, the one they were
	// switched off from. A game that adds options of its own to this menu clears MirrorsOffFrom as it sets one.
	struct GraphicsChoice
	{
		bool Chosen = false; // By the player or the command line; else Recommended (or Default)
		QualityPreset Preset = QualityPreset::High;
		bool WithoutMirrors = false;
	};
	GraphicsChoice GetGraphicsChoice()
	{
		GraphicsChoice choice { IsGraphicsChosen(), Graphics::GetPreset().value_or(QualityPreset::High), AreMirrorsSwitchedOff() };
		if (!choice.WithoutMirrors)
			return choice;
		const std::string& from = FirstPerson::GetSettings().MirrorsOffFrom;
		if (from == c_Recommended)
			choice.Chosen = false;
		else if (const std::optional<QualityPreset> preset = FindPreset(from))
			choice.Preset = *preset;
		return choice;
	}

	// "Graphics: High, recommended for this computer".
	std::string DescribeGraphics()
	{
		const GraphicsChoice choice = GetGraphicsChoice();
		if (choice.WithoutMirrors)
			return "Graphics: " + (choice.Chosen ? std::string(Graphics::GetPresetName(choice.Preset)) : std::string(c_Recommended)) + " without mirror reflections";
		const std::string text = "Graphics: " + std::string(Graphics::GetPresetName(choice.Preset));
		if (choice.Chosen)
			return text;
		// In the editor, and in a game that ships a preset of its own, the project's.
		if (GetGraphicsSource() != GraphicsOptionSource::Recommended)
			return text + ", this game's default";
		// Many computers get High without its global illumination, which a player who chooses High themselves then gets.
		const bool reduced = choice.Preset == QualityPreset::High && Graphics::Get<std::string>("GlobalIllumination") == "Off";
		return text + (reduced ? " without global illumination" : "") + ", recommended for this computer";
	}
}

void SettingsMenu::OnCreate()
{
	if (ToggleSound)
		Assets::RequestLoad(ToggleSound);
	if (Panel.IsValid())
		Panel.SetActive(false);
	SetStatus("");
}

void SettingsMenu::OnReload()
{
	// A rebinding in progress is forgotten by the reload, but the engine would go on listening (and every action read as
	// up): end it, and show the bindings as they are.
	Input::CancelBindingCapture();
	m_CaptureAction.clear();
	m_CaptureButton = Entity();
	if (IsOpen())
	{
		SetStatus("");
		ShowValues();
	}
}

SettingsMenu* SettingsMenu::Find(Entity field)
{
	const Entity entity = field.IsValid() ? field : Scene::FindEntityByName("Settings Menu");
	return entity.IsValid() ? entity.GetScript<SettingsMenu>() : nullptr;
}

void SettingsMenu::OnUpdate(float)
{
	if (m_SavePending && Time::GetRealTime() - m_LastChange >= static_cast<double>(SaveDelaySeconds))
	{
		Save();
		// The music plays on and is heard changing; the effects' volume needs a sound to be judged by.
		if (m_PlaySample)
		{
			FirstPerson::PlayInterfaceSound(ToggleSound);
			Samples++;
		}
		m_PlaySample = false;
	}
	if (m_CaptureAction.empty())
		return;
	if (const std::optional<std::string> binding = Input::PollBindingCapture())
	{
		FinishCapture(*binding);
		return;
	}
	// The capture listens to the keyboard and mouse; the gamepad's back buttons still read as pressed, and cancel it.
	if (Input::IsGamepadButtonPressed(GamepadButton::B) || Input::IsGamepadButtonPressed(GamepadButton::Start))
	{
		CancelCapture("Cancelled");
		return;
	}
	m_CaptureLeft -= Time::GetUnscaledDeltaTime();
	if (m_CaptureLeft <= 0.0f)
		CancelCapture("Nothing pressed");
}

void SettingsMenu::FinishCapture(const std::string& binding)
{
	const std::string title(GetActionTitle(m_CaptureAction));
	// Esc is how every menu backs out: it cancels, and stays the pause key.
	if (binding == "Key/Escape")
	{
		EndCapture();
		SetStatus("Cancelled: " + title + " keeps its control");
		return;
	}
	const std::string control = FirstPerson::DescribeBinding(binding);
	if (const std::string user = FirstPerson::FindActionUsing(binding, m_CaptureAction); !user.empty())
	{
		EndCapture();
		SetStatus(control + " is " + user + "'s control: " + title + " keeps its own");
		Log::Info("FirstPerson: ", binding, " is already ", user, "'s");
		return;
	}
	// The key or mouse button replaces the action's keyboard and mouse bindings; its gamepad bindings stay.
	std::vector<std::string> bindings { binding };
	for (const std::string& existing : Input::GetActionBindings(m_CaptureAction))
	{
		if (FirstPerson::IsGamepadBinding(existing))
			bindings.push_back(existing);
	}
	const bool bound = Input::SetActionBindings(m_CaptureAction, bindings);
	const std::string action = m_CaptureAction;
	EndCapture();
	if (!bound)
	{
		SetStatus(control + " cannot be used for " + title);
		return;
	}
	Rebinds++;
	Log::Info("FirstPerson: ", title, " bound to ", binding);
	if (!Input::SaveBindings())
	{
		Log::Warn("FirstPerson: the controls could not be saved (", action, " is ", binding, " until the game ends)");
		SetStatus(title + " is now " + control + " (not saved)");
		return;
	}
	SetStatus(title + " is now " + control);
}

void SettingsMenu::CancelCapture(const std::string& reason)
{
	const std::string title(GetActionTitle(m_CaptureAction));
	Input::CancelBindingCapture();
	EndCapture();
	SetStatus(reason + ": " + title + " keeps its control");
}

void SettingsMenu::OnUIClick(Entity widget)
{
	if (IsCapturing())
		return;
	if (widget == BackButton)
	{
		Close();
		return;
	}
	if (widget == ResetButton)
	{
		if (!Input::ResetActionBindings())
		{
			Log::Warn("FirstPerson: the controls could not be reset");
			SetStatus("The controls could not be reset");
			return;
		}
		Log::Info("FirstPerson: controls reset");
		ShowValues();
		if (!Input::SaveBindings())
		{
			Log::Warn("FirstPerson: the reset controls could not be saved");
			SetStatus("Controls reset (not saved)");
			return;
		}
		SetStatus("Controls reset");
		return;
	}
	if (widget == JumpButton)
		StartCapture(widget, FirstPerson::c_JumpAction);
	else if (widget == RunButton)
		StartCapture(widget, FirstPerson::c_RunAction);
	else if (widget == InteractButton)
		StartCapture(widget, FirstPerson::c_InteractAction);
	else if (widget == ThrowButton)
		StartCapture(widget, FirstPerson::c_ThrowAction);
}

void SettingsMenu::OnUIValueChanged(Entity widget, float value)
{
	// The Graphics row is one toggle group: switching a toggle on switches the others off first, whose events are ignored
	// (acting on them would switch the clicked toggle off again).
	if (const std::optional<QualityPreset> preset = GetGraphicsPreset(widget))
	{
		if (value == 0.0f)
			return;
		ChooseGraphics(preset);
		return;
	}
	if (MirrorsToggle.IsValid() && widget == MirrorsToggle)
	{
		SetMirrors(value != 0.0f);
		return;
	}
	if (GraphicsRecommended.IsValid() && widget == GraphicsRecommended)
	{
		if (value == 0.0f)
			return;
		// Without a choice of the player's the game draws with what suits their graphics card.
		ChooseGraphics(std::nullopt);
		return;
	}
	FirstPerson::GameSettings& settings = FirstPerson::GetSettings();
	if (widget == VolumeSlider || widget == MusicSlider || widget == EffectsSlider || widget == MouseSlider || widget == GamepadSlider)
	{
		if (widget == VolumeSlider)
			settings.MasterVolume = value;
		else if (widget == MusicSlider)
			settings.MusicVolume = value;
		else if (widget == EffectsSlider)
			settings.EffectsVolume = value;
		else if (widget == MouseSlider)
			settings.MouseSensitivity = value;
		else
			settings.GamepadSensitivity = value;
		FirstPerson::ApplySettings();
		ShowSliderValues();
		m_SavePending = true;
		m_PlaySample = widget == VolumeSlider || widget == EffectsSlider;
		m_LastChange = Time::GetRealTime();
		return;
	}
	if (widget == InvertYToggle)
	{
		settings.InvertY = value != 0.0f;
		FirstPerson::PlayInterfaceSound(ToggleSound);
		Save();
	}
}

bool SettingsMenu::IsCapturing() const
{
	return !m_CaptureAction.empty() || (m_CaptureEndFrame && Time::GetFrameIndex() <= *m_CaptureEndFrame + 1);
}

bool SettingsMenu::IsOpen() const
{
	return Panel.IsValid() && Panel.IsActive();
}

void SettingsMenu::Open(Entity returnFocus, Entity hiddenPanel)
{
	if (!Panel.IsValid())
		return;
	ReturnFocus = returnFocus;
	HiddenPanel = hiddenPanel;
	if (HiddenPanel.IsValid())
		HiddenPanel.SetActive(false);
	Panel.SetActive(true);
	SetStatus(DescribeGraphics());
	ShowValues();
	if (VolumeSlider.IsValid())
		VolumeSlider.GetUI().Focus();
	Log::Info("FirstPerson: settings open");
}

void SettingsMenu::Close()
{
	if (!m_CaptureAction.empty())
	{
		Input::CancelBindingCapture();
		EndCapture();
	}
	if (m_SavePending)
		Save();
	m_PlaySample = false;
	if (Panel.IsValid())
		Panel.SetActive(false);
	if (HiddenPanel.IsValid())
		HiddenPanel.SetActive(true);
	if (ReturnFocus.IsValid())
		ReturnFocus.GetUI().Focus();
	HiddenPanel = Entity();
	ReturnFocus = Entity();
}

void SettingsMenu::ShowValues()
{
	// Values set here raise no OnUIValueChanged: only the player's changes save.
	const FirstPerson::GameSettings& settings = FirstPerson::GetSettings();
	if (VolumeSlider.IsValid())
		VolumeSlider.GetUI().SetValue(settings.MasterVolume);
	if (MusicSlider.IsValid())
		MusicSlider.GetUI().SetValue(settings.MusicVolume);
	if (EffectsSlider.IsValid())
		EffectsSlider.GetUI().SetValue(settings.EffectsVolume);
	if (MouseSlider.IsValid())
		MouseSlider.GetUI().SetValue(settings.MouseSensitivity);
	if (GamepadSlider.IsValid())
		GamepadSlider.GetUI().SetValue(settings.GamepadSensitivity);
	if (InvertYToggle.IsValid())
		InvertYToggle.GetUI().SetValue(settings.InvertY ? 1.0f : 0.0f);
	ShowSliderValues();
	ShowGraphics();
	ShowBinding(JumpButton, FirstPerson::c_JumpAction);
	ShowBinding(RunButton, FirstPerson::c_RunAction);
	ShowBinding(InteractButton, FirstPerson::c_InteractAction);
	ShowBinding(ThrowButton, FirstPerson::c_ThrowAction);
}

void SettingsMenu::ShowGraphics()
{
	// Recommended, or the preset chosen (a session's --quality included); Custom shows none of them.
	const GraphicsChoice choice = GetGraphicsChoice();
	const bool recommended = GraphicsRecommended.IsValid() && !choice.Chosen;
	if (GraphicsRecommended.IsValid())
		GraphicsRecommended.GetUI().SetValue(recommended ? 1.0f : 0.0f);
	ShowGraphicsDefault();
	if (MirrorsToggle.IsValid())
		MirrorsToggle.GetUI().SetValue(AreMirrorsOn() ? 1.0f : 0.0f);
	for (const Entity toggle : { GraphicsLow, GraphicsMedium, GraphicsHigh, GraphicsUltra })
	{
		if (toggle.IsValid())
			toggle.GetUI().SetValue(!recommended && GetGraphicsPreset(toggle) == choice.Preset ? 1.0f : 0.0f);
	}
}

void SettingsMenu::ShowGraphicsDefault()
{
	// Only without a choice of the player's the engine says which of the two it is; until then the name stays.
	const Entity label = GraphicsRecommended.IsValid() && !IsGraphicsChosen() ? FirstPerson::FindLabel(GraphicsRecommended) : Entity();
	if (label.IsValid())
		label.GetUI().SetText(GetGraphicsSource() == GraphicsOptionSource::Recommended ? "Recommended" : "Default");
}

void SettingsMenu::ShowSliderValues()
{
	const FirstPerson::GameSettings& settings = FirstPerson::GetSettings();
	char text[16];
	const std::pair<Entity, float> volumes[] = { { VolumeValue, settings.MasterVolume }, { MusicValue, settings.MusicVolume }, { EffectsValue, settings.EffectsVolume } };
	for (const auto& [entity, volume] : volumes)
	{
		if (!entity.IsValid())
			continue;
		std::snprintf(text, sizeof(text), "%d%%", static_cast<int>(std::lround(volume * 100.0f)));
		entity.GetUI().SetText(text);
	}
	if (MouseValue.IsValid())
	{
		std::snprintf(text, sizeof(text), "%.2fx", static_cast<double>(settings.MouseSensitivity));
		MouseValue.GetUI().SetText(text);
	}
	if (GamepadValue.IsValid())
	{
		std::snprintf(text, sizeof(text), "%.2fx", static_cast<double>(settings.GamepadSensitivity));
		GamepadValue.GetUI().SetText(text);
	}
}

void SettingsMenu::ShowBinding(Entity button, std::string_view action)
{
	const Entity label = button.IsValid() ? FirstPerson::FindLabel(button) : Entity();
	if (label.IsValid())
		label.GetUI().SetText(std::string(GetActionTitle(action)) + ":  " + FirstPerson::GetControlName(action, false));
}

void SettingsMenu::StartCapture(Entity button, std::string_view action)
{
	if (!Input::BeginBindingCapture(InputDevices::KeyboardAndMouse))
	{
		SetStatus("Rebinding is not available");
		return;
	}
	m_CaptureAction = std::string(action);
	m_CaptureButton = button;
	m_CaptureLeft = CaptureSeconds;
	if (const Entity label = FirstPerson::FindLabel(button); label.IsValid())
		label.GetUI().SetText(std::string(GetActionTitle(action)) + ":  press a key...");
	SetStatus("Press a key or mouse button for " + std::string(GetActionTitle(action)) + " (Esc cancels)");
}

void SettingsMenu::EndCapture()
{
	m_CaptureEndFrame = Time::GetFrameIndex();
	m_CaptureAction.clear();
	m_CaptureButton = Entity();
	ShowValues();
}

std::optional<QualityPreset> SettingsMenu::GetGraphicsPreset(Entity widget) const
{
	if (!widget.IsValid())
		return std::nullopt;
	if (widget == GraphicsLow)
		return QualityPreset::Low;
	if (widget == GraphicsMedium)
		return QualityPreset::Medium;
	if (widget == GraphicsHigh)
		return QualityPreset::High;
	if (widget == GraphicsUltra)
		return QualityPreset::Ultra;
	return std::nullopt;
}

void SettingsMenu::ChooseGraphics(std::optional<QualityPreset> preset)
{
	// Whoever switched the mirrors off wants them off at every quality.
	const bool mirrorsOff = AreMirrorsSwitchedOff();
	if (preset)
		Graphics::SetPreset(*preset);
	else
		Graphics::Reset("Preset");
	FirstPerson::GameSettings& settings = FirstPerson::GetSettings();
	settings.MirrorsOffFrom.clear();
	settings.MirrorsBefore.clear();
	if (mirrorsOff && AreMirrorsOn())
	{
		settings.MirrorsOffFrom = preset ? std::string(Graphics::GetPresetName(*preset)) : std::string(c_Recommended);
		settings.MirrorsBefore = Graphics::Get<std::string>("PlanarReflections").value_or(std::string());
		Graphics::Set("PlanarReflections", "Off");
	}
	SaveGraphics();
}

void SettingsMenu::SetMirrors(bool on)
{
	if (on == AreMirrorsOn())
		return;
	if (GetGraphicsSource() == GraphicsOptionSource::CommandLine)
	{
		// It would not show, and would replace the player's own choice.
		ShowGraphics();
		SetStatus("The command line (--quality) decides the graphics until the game ends");
		return;
	}
	FirstPerson::GameSettings& settings = FirstPerson::GetSettings();
	if (!on)
	{
		const std::optional<QualityPreset> preset = Graphics::GetPreset();
		settings.MirrorsOffFrom = !IsGraphicsChosen() ? c_Recommended : preset ? Graphics::GetPresetName(*preset) : c_Custom;
		settings.MirrorsBefore = Graphics::Get<std::string>("PlanarReflections").value_or(std::string());
		Graphics::Set("PlanarReflections", "Off");
		SaveGraphics();
		return;
	}
	if (AreMirrorsSwitchedOff() && settings.MirrorsOffFrom == c_Recommended)
		Graphics::Reset("Preset");
	else if (const std::optional<QualityPreset> preset = FindPreset(settings.MirrorsOffFrom); preset && AreMirrorsSwitchedOff())
		Graphics::SetPreset(*preset);
	else if (settings.MirrorsBefore.empty() || !Graphics::Set("PlanarReflections", std::string_view(settings.MirrorsBefore)))
		Graphics::Reset("PlanarReflections");
	// Off in the game's own quality too: the player asks for them.
	if (!AreMirrorsOn())
		Graphics::Set("PlanarReflections", "One");
	settings.MirrorsOffFrom.clear();
	settings.MirrorsBefore.clear();
	SaveGraphics();
}

void SettingsMenu::SaveGraphics()
{
	// What the mirrors were switched off from is the menu's own, beside the engine's options.
	const bool kept = FirstPerson::SaveSettings();
	if (Graphics::Save() && kept)
		GraphicsSaves++;
	FirstPerson::PlayInterfaceSound(ToggleSound);
	ShowGraphics();
	SetStatus(DescribeGraphics());
}

void SettingsMenu::SetStatus(const std::string& text)
{
	if (Status.IsValid())
		Status.GetUI().SetText(text);
}

void SettingsMenu::Save()
{
	m_SavePending = false;
	if (FirstPerson::SaveSettings())
		Saves++;
}

ST_SCRIPT_CLASS(SettingsMenu)
{
	ST_SCRIPT_FIELD(Panel);
	ST_SCRIPT_FIELD(GraphicsRecommended);
	ST_SCRIPT_FIELD(GraphicsLow);
	ST_SCRIPT_FIELD(GraphicsMedium);
	ST_SCRIPT_FIELD(GraphicsHigh);
	ST_SCRIPT_FIELD(GraphicsUltra);
	ST_SCRIPT_FIELD(MirrorsToggle);
	ST_SCRIPT_FIELD(VolumeSlider);
	ST_SCRIPT_FIELD(MusicSlider);
	ST_SCRIPT_FIELD(EffectsSlider);
	ST_SCRIPT_FIELD(MouseSlider);
	ST_SCRIPT_FIELD(GamepadSlider);
	ST_SCRIPT_FIELD(VolumeValue);
	ST_SCRIPT_FIELD(MusicValue);
	ST_SCRIPT_FIELD(EffectsValue);
	ST_SCRIPT_FIELD(MouseValue);
	ST_SCRIPT_FIELD(GamepadValue);
	ST_SCRIPT_FIELD(InvertYToggle);
	ST_SCRIPT_FIELD(JumpButton);
	ST_SCRIPT_FIELD(RunButton);
	ST_SCRIPT_FIELD(InteractButton);
	ST_SCRIPT_FIELD(ThrowButton);
	ST_SCRIPT_FIELD(ResetButton);
	ST_SCRIPT_FIELD(BackButton);
	ST_SCRIPT_FIELD(Status);
	ST_SCRIPT_FIELD(ToggleSound);
	ST_SCRIPT_FIELD(SaveDelaySeconds);
	ST_SCRIPT_FIELD(CaptureSeconds);
	ST_SCRIPT_FIELD(Saves);
	ST_SCRIPT_FIELD(GraphicsSaves);
	ST_SCRIPT_FIELD(Rebinds);
	ST_SCRIPT_FIELD(Samples);
	ST_SCRIPT_FIELD(HiddenPanel);
	ST_SCRIPT_FIELD(ReturnFocus);
}
