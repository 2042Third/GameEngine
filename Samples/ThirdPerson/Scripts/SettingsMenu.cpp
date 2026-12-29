#include "SettingsMenu.h"

#include "ThirdPerson.h"

using namespace Strata;

namespace
{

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

}

void SettingsMenu::OnCreate()
{
	Assets::RequestLoad(ToggleSound);
	if (Panel.IsValid())
		Panel.SetActive(false);
}

void SettingsMenu::OnUpdate(float)
{
	if (m_SavePending && Time::GetRealTime() - m_LastChange >= static_cast<double>(SaveDelaySeconds))
		Save(false);
	// The engine applies a graphics choice between frames: only then its source says what the fifth toggle is called.
	if (IsOpen())
		ShowGraphicsDefault();
}

void SettingsMenu::OnUIClick(Entity widget)
{
	if (widget == BackButton)
		Close();
}

void SettingsMenu::OnUIValueChanged(Entity widget, float value)
{
	// The Graphics row is one toggle group: switching a toggle on switches the others off first, whose events are ignored
	// (acting on them would switch the clicked toggle off again), and the one that is on cannot be switched off.
	if (const std::optional<QualityPreset> preset = GetGraphicsPreset(widget))
	{
		if (value == 0.0f)
			return;
		Graphics::SetPreset(*preset);
		if (Graphics::Save())
			GraphicsSaves++;
		ThirdPerson::PlayInterfaceSound(ToggleSound);
		return;
	}
	if (GraphicsRecommended.IsValid() && widget == GraphicsRecommended)
	{
		if (value == 0.0f)
			return;
		// Without a choice of the player's the game draws with what suits their graphics card.
		Graphics::Reset("Preset");
		if (Graphics::Save())
			GraphicsSaves++;
		ThirdPerson::PlayInterfaceSound(ToggleSound);
		return;
	}
	ThirdPerson::GameSettings& settings = ThirdPerson::GetSettings();
	if (widget == VolumeSlider || widget == SensitivitySlider)
	{
		if (widget == VolumeSlider)
			settings.MasterVolume = value;
		else
			settings.MouseSensitivity = value;
		ThirdPerson::ApplySettings(false);
		m_SavePending = true;
		m_LastChange = Time::GetRealTime();
		return;
	}
	if (widget != InvertYToggle && widget != FullscreenToggle && widget != VSyncToggle)
		return;
	const bool on = value != 0.0f;
	if (widget == InvertYToggle)
		settings.InvertY = on;
	else if (widget == FullscreenToggle)
		settings.Fullscreen = on;
	else
		settings.VSync = on;
	ThirdPerson::PlayInterfaceSound(ToggleSound);
	Save(widget != InvertYToggle);
}

bool SettingsMenu::IsOpen() const
{
	return Panel.IsValid() && Panel.IsActive();
}

void SettingsMenu::Open(Entity returnFocus)
{
	if (!Panel.IsValid())
		return;
	m_ReturnFocus = returnFocus;
	Panel.SetActive(true);
	ShowValues();
	if (VolumeSlider.IsValid())
		VolumeSlider.GetUI().Focus();
}

void SettingsMenu::Close()
{
	if (m_SavePending)
		Save(false);
	if (Panel.IsValid())
		Panel.SetActive(false);
	if (m_ReturnFocus.IsValid())
		m_ReturnFocus.GetUI().Focus();
}

void SettingsMenu::Toggle(Entity returnFocus)
{
	if (IsOpen())
		Close();
	else
		Open(returnFocus);
}

void SettingsMenu::ShowValues()
{
	// Values set here raise no OnUIValueChanged: only the player's changes save.
	const ThirdPerson::GameSettings& settings = ThirdPerson::GetSettings();
	if (VolumeSlider.IsValid())
		VolumeSlider.GetUI().SetValue(settings.MasterVolume);
	if (SensitivitySlider.IsValid())
		SensitivitySlider.GetUI().SetValue(settings.MouseSensitivity);
	if (InvertYToggle.IsValid())
		InvertYToggle.GetUI().SetValue(settings.InvertY ? 1.0f : 0.0f);
	if (FullscreenToggle.IsValid())
		FullscreenToggle.GetUI().SetValue(settings.Fullscreen ? 1.0f : 0.0f);
	if (VSyncToggle.IsValid())
		VSyncToggle.GetUI().SetValue(settings.VSync ? 1.0f : 0.0f);
	// The player's choice (a session's --quality included; Custom shows none of the four), or none: the fifth toggle.
	const bool chosen = IsGraphicsChosen() || !GraphicsRecommended.IsValid();
	const std::optional<QualityPreset> preset = chosen ? Graphics::GetPreset() : std::nullopt;
	if (GraphicsRecommended.IsValid())
		GraphicsRecommended.GetUI().SetValue(chosen ? 0.0f : 1.0f);
	ShowGraphicsDefault();
	for (const Entity toggle : { GraphicsLow, GraphicsMedium, GraphicsHigh, GraphicsUltra })
	{
		if (toggle.IsValid())
			toggle.GetUI().SetValue(preset && GetGraphicsPreset(toggle) == preset ? 1.0f : 0.0f);
	}
}

void SettingsMenu::ShowGraphicsDefault()
{
	// An exported game recommends a preset for the player's card, the editor plays with the project's; while the player's
	// choice stands the engine does not say which of the two would follow, and the name stays.
	if (!GraphicsRecommended.IsValid() || IsGraphicsChosen())
		return;
	for (const Entity child : GraphicsRecommended.GetChildren())
	{
		if (child.HasComponent("UIText"))
			child.GetUI().SetText(GetGraphicsSource() == GraphicsOptionSource::Recommended ? "Recommended" : "Default");
	}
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

void SettingsMenu::Save(bool display)
{
	m_SavePending = false;
	if (ThirdPerson::SaveSettings(display))
		Saves++;
}

ST_SCRIPT_CLASS(SettingsMenu)
{
	ST_SCRIPT_FIELD(Panel);
	ST_SCRIPT_FIELD(VolumeSlider);
	ST_SCRIPT_FIELD(SensitivitySlider);
	ST_SCRIPT_FIELD(InvertYToggle);
	ST_SCRIPT_FIELD(FullscreenToggle);
	ST_SCRIPT_FIELD(VSyncToggle);
	ST_SCRIPT_FIELD(BackButton);
	ST_SCRIPT_FIELD(GraphicsLow);
	ST_SCRIPT_FIELD(GraphicsMedium);
	ST_SCRIPT_FIELD(GraphicsHigh);
	ST_SCRIPT_FIELD(GraphicsUltra);
	ST_SCRIPT_FIELD(GraphicsRecommended);
	ST_SCRIPT_FIELD(ToggleSound);
	ST_SCRIPT_FIELD(SaveDelaySeconds);
	ST_SCRIPT_FIELD(Saves);
	ST_SCRIPT_FIELD(GraphicsSaves);
}
