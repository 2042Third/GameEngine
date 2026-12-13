#include "SettingsMenu.h"

#include "FirstPerson.h"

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

	Entity FindLabel(Entity button)
	{
		for (const Entity child : button.GetChildren())
		{
			if (child.HasComponent("UIText"))
				return child;
		}
		return Entity();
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

SettingsMenu* SettingsMenu::Find(Entity field)
{
	const Entity entity = field.IsValid() ? field : Scene::FindEntityByName("Settings Menu");
	return entity.IsValid() ? entity.GetScript<SettingsMenu>() : nullptr;
}

void SettingsMenu::OnUpdate(float)
{
	if (m_SavePending && Time::GetRealTime() - m_LastChange >= static_cast<double>(SaveDelaySeconds))
		Save();
	if (!IsCapturing())
		return;
	if (const std::optional<std::string> binding = Input::PollBindingCapture())
	{
		// The key or mouse button replaces the action's keyboard and mouse bindings; its gamepad bindings stay.
		std::vector<std::string> bindings { *binding };
		for (const std::string& existing : Input::GetActionBindings(m_CaptureAction))
		{
			if (FirstPerson::IsGamepadBinding(existing))
				bindings.push_back(existing);
		}
		const std::string title(GetActionTitle(m_CaptureAction));
		if (Input::SetActionBindings(m_CaptureAction, bindings) && Input::SaveBindings())
		{
			Rebinds++;
			SetStatus(title + " is now " + FirstPerson::DescribeBinding(*binding));
			Log::Info("FirstPerson: ", title, " bound to ", *binding);
		}
		else
		{
			SetStatus(FirstPerson::DescribeBinding(*binding) + " cannot be used for " + title);
		}
		EndCapture();
		return;
	}
	m_CaptureLeft -= Time::GetUnscaledDeltaTime();
	if (m_CaptureLeft <= 0.0f)
	{
		Input::CancelBindingCapture();
		SetStatus("Nothing pressed: " + std::string(GetActionTitle(m_CaptureAction)) + " keeps its control");
		EndCapture();
	}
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
		Input::ResetActionBindings();
		Input::SaveBindings();
		SetStatus("Controls reset");
		Log::Info("FirstPerson: controls reset");
		ShowValues();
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
		Graphics::SetPreset(*preset);
		if (Graphics::Save())
			GraphicsSaves++;
		FirstPerson::PlayInterfaceSound(ToggleSound);
		SetStatus("Graphics: " + std::string(Graphics::GetPresetName(*preset)));
		return;
	}
	FirstPerson::GameSettings& settings = FirstPerson::GetSettings();
	if (widget == VolumeSlider || widget == MouseSlider || widget == GamepadSlider)
	{
		if (widget == VolumeSlider)
			settings.MasterVolume = value;
		else if (widget == MouseSlider)
			settings.MouseSensitivity = value;
		else
			settings.GamepadSensitivity = value;
		FirstPerson::ApplySettings();
		m_SavePending = true;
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

bool SettingsMenu::IsOpen() const
{
	return Panel.IsValid() && Panel.IsActive();
}

void SettingsMenu::Open(Entity returnFocus, Entity hiddenPanel)
{
	if (!Panel.IsValid())
		return;
	m_ReturnFocus = returnFocus;
	m_HiddenPanel = hiddenPanel;
	if (m_HiddenPanel.IsValid())
		m_HiddenPanel.SetActive(false);
	Panel.SetActive(true);
	SetStatus("");
	ShowValues();
	if (VolumeSlider.IsValid())
		VolumeSlider.GetUI().Focus();
	Log::Info("FirstPerson: settings open");
}

void SettingsMenu::Close()
{
	if (IsCapturing())
	{
		Input::CancelBindingCapture();
		EndCapture();
	}
	if (m_SavePending)
		Save();
	if (Panel.IsValid())
		Panel.SetActive(false);
	if (m_HiddenPanel.IsValid())
		m_HiddenPanel.SetActive(true);
	if (m_ReturnFocus.IsValid())
		m_ReturnFocus.GetUI().Focus();
	m_HiddenPanel = Entity();
	m_ReturnFocus = Entity();
}

void SettingsMenu::ShowValues()
{
	// Values set here raise no OnUIValueChanged: only the player's changes save.
	const FirstPerson::GameSettings& settings = FirstPerson::GetSettings();
	if (VolumeSlider.IsValid())
		VolumeSlider.GetUI().SetValue(settings.MasterVolume);
	if (MouseSlider.IsValid())
		MouseSlider.GetUI().SetValue(settings.MouseSensitivity);
	if (GamepadSlider.IsValid())
		GamepadSlider.GetUI().SetValue(settings.GamepadSensitivity);
	if (InvertYToggle.IsValid())
		InvertYToggle.GetUI().SetValue(settings.InvertY ? 1.0f : 0.0f);
	// The preset in effect (a session's --quality included); Custom shows none of the four.
	const std::optional<QualityPreset> preset = Graphics::GetPreset();
	for (const Entity toggle : { GraphicsLow, GraphicsMedium, GraphicsHigh, GraphicsUltra })
	{
		if (toggle.IsValid())
			toggle.GetUI().SetValue(preset && GetGraphicsPreset(toggle) == preset ? 1.0f : 0.0f);
	}
	ShowBinding(JumpButton, FirstPerson::c_JumpAction);
	ShowBinding(RunButton, FirstPerson::c_RunAction);
	ShowBinding(InteractButton, FirstPerson::c_InteractAction);
	ShowBinding(ThrowButton, FirstPerson::c_ThrowAction);
}

void SettingsMenu::ShowBinding(Entity button, std::string_view action)
{
	const Entity label = button.IsValid() ? FindLabel(button) : Entity();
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
	if (const Entity label = FindLabel(button); label.IsValid())
		label.GetUI().SetText(std::string(GetActionTitle(action)) + ":  press a key...");
	SetStatus("Press a key or mouse button for " + std::string(GetActionTitle(action)));
}

void SettingsMenu::EndCapture()
{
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
	ST_SCRIPT_FIELD(GraphicsLow);
	ST_SCRIPT_FIELD(GraphicsMedium);
	ST_SCRIPT_FIELD(GraphicsHigh);
	ST_SCRIPT_FIELD(GraphicsUltra);
	ST_SCRIPT_FIELD(VolumeSlider);
	ST_SCRIPT_FIELD(MouseSlider);
	ST_SCRIPT_FIELD(GamepadSlider);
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
}
