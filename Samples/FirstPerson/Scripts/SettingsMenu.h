#pragma once

#include "StrataScript/StrataScript.h"

#include <optional>
#include <string>
#include <string_view>

// The settings menu, on the root of the "Settings Menu" prefab (its widgets send it their events): the Graphics row (Low,
// Medium, High, Ultra: one toggle group, the players' Graphics Quality preset), master volume, mouse and gamepad look
// sensitivity, invert look, and rebinding Jump, Run, Interact and Throw on the keyboard and mouse ("press a key"; their
// gamepad bindings stay), with a reset. Every change applies at once; sliders are saved once they rest, the rest at once,
// and the bindings with Input::SaveBindings. The main menu and the pause menu open it.
class SettingsMenu : public Strata::Script
{
public:
	Strata::Entity Panel;
	Strata::Entity GraphicsLow;
	Strata::Entity GraphicsMedium;
	Strata::Entity GraphicsHigh;
	Strata::Entity GraphicsUltra;
	Strata::Entity VolumeSlider;
	Strata::Entity MouseSlider;
	Strata::Entity GamepadSlider;
	Strata::Entity InvertYToggle;
	Strata::Entity JumpButton;         // Rebinding buttons: their label (first UIText child) shows the binding
	Strata::Entity RunButton;
	Strata::Entity InteractButton;
	Strata::Entity ThrowButton;
	Strata::Entity ResetButton;
	Strata::Entity BackButton;
	Strata::Entity Status;             // A UIText: "Press a key for Jump..."
	Strata::AssetHandle ToggleSound;
	float SaveDelaySeconds = 0.4f;     // How long a slider rests before its value is saved
	float CaptureSeconds = 6.0f;       // How long a rebinding waits for a key
	int32_t Saves = 0;                 // Times the settings were saved
	int32_t GraphicsSaves = 0;         // Times the graphics options were saved
	int32_t Rebinds = 0;               // Times a control was rebound

	void OnCreate() override;
	void OnUpdate(float deltaTime) override;
	void OnUIClick(Strata::Entity widget) override;
	void OnUIValueChanged(Strata::Entity widget, float value) override;

	bool IsOpen() const;
	bool IsCapturing() const { return !m_CaptureAction.empty(); }
	// Shows the menu with the current settings over `hiddenPanel` (hidden meanwhile); `returnFocus` gets the focus back
	// when it closes.
	void Open(Strata::Entity returnFocus, Strata::Entity hiddenPanel);
	void Close();

	// The settings menu of the scene: `field` when it holds one, else the entity named "Settings Menu" (a menu dropped into
	// a scene beside the settings prefab finds it without a field set).
	static SettingsMenu* Find(Strata::Entity field);
private:
	void ShowValues();
	void ShowBinding(Strata::Entity button, std::string_view action);
	void StartCapture(Strata::Entity button, std::string_view action);
	void EndCapture();
	std::optional<Strata::QualityPreset> GetGraphicsPreset(Strata::Entity widget) const;
	void SetStatus(const std::string& text);
	void Save();
private:
	Strata::Entity m_ReturnFocus;
	Strata::Entity m_HiddenPanel;
	std::string m_CaptureAction;
	Strata::Entity m_CaptureButton;
	float m_CaptureLeft = 0.0f;
	bool m_SavePending = false;
	double m_LastChange = 0.0;
};
