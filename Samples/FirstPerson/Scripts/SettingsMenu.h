#pragma once

#include "StrataScript/StrataScript.h"

#include <optional>
#include <string>
#include <string_view>

// The settings menu, on the root of the "Settings Menu" prefab (its widgets send it their events): the Graphics rows
// (Recommended, what the game chose for this computer, or Default, the project's quality, where it chose nothing; under it
// Low, Medium, High, Ultra: one toggle group, the players' Graphics Quality preset), mirror reflections (off: the
// scene's Planar Reflections show nothing, which spares the graphics card a second drawing of the scene), the volumes of everything, of the
// music and of all other sounds, mouse and gamepad look sensitivity (each slider beside its value), invert look, and rebinding Jump, Run, Interact and Throw on the keyboard
// and mouse ("press a key"; their gamepad bindings stay), with a reset. A rebinding is cancelled by Esc, the gamepad's B
// or Start, or nothing pressed for CaptureSeconds, and refuses a control another Gameplay action uses (naming it). Every
// change applies at once; sliders are saved once they rest, the rest at once, and the bindings with Input::SaveBindings.
// The main menu and the pause menu open it.
class SettingsMenu : public Strata::Script
{
public:
	Strata::Entity Panel;
	Strata::Entity GraphicsRecommended; // On while the player chose no preset; choosing it drops theirs
	Strata::Entity GraphicsLow;
	Strata::Entity GraphicsMedium;
	Strata::Entity GraphicsHigh;
	Strata::Entity GraphicsUltra;
	Strata::Entity MirrorsToggle;       // Off: no planar reflections; on: as many as the graphics quality draws
	Strata::Entity VolumeSlider;       // Of everything the game plays
	Strata::Entity MusicSlider;        // Of the Music group
	Strata::Entity EffectsSlider;      // Of the Effects group: every sound that is not music
	Strata::Entity MouseSlider;
	Strata::Entity GamepadSlider;
	Strata::Entity VolumeValue;        // UITexts beside the sliders: "80%", "1.00x"
	Strata::Entity MusicValue;
	Strata::Entity EffectsValue;
	Strata::Entity MouseValue;
	Strata::Entity GamepadValue;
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
	int32_t Samples = 0;               // Times a sound was played to judge a volume by
	// While it is open: the panel it hides and the widget that gets the focus back (fields: a hot reload keeps them).
	Strata::Entity HiddenPanel;
	Strata::Entity ReturnFocus;

	void OnCreate() override;
	void OnReload() override;
	void OnUpdate(float deltaTime) override;
	void OnUIClick(Strata::Entity widget) override;
	void OnUIValueChanged(Strata::Entity widget, float value) override;

	bool IsOpen() const;
	// Rebinding a control, or in the frame after a rebinding ended: the gamepad button that cancelled it reads as pressed
	// for actions then, and must not also close the menu.
	bool IsCapturing() const;
	// Shows the menu with the current settings over `hiddenPanel` (hidden meanwhile); `returnFocus` gets the focus back
	// when it closes.
	void Open(Strata::Entity returnFocus, Strata::Entity hiddenPanel);
	void Close();

	// The settings menu of the scene: `field` when it holds one, else the entity named "Settings Menu" (a menu dropped into
	// a scene beside the settings prefab finds it without a field set).
	static SettingsMenu* Find(Strata::Entity field);
private:
	void ShowValues();
	void ShowGraphics();
	void ShowGraphicsDefault(); // The name of the choice that is none: Recommended or Default
	void ShowSliderValues();
	void ShowBinding(Strata::Entity button, std::string_view action);
	void StartCapture(Strata::Entity button, std::string_view action);
	void FinishCapture(const std::string& binding);
	void CancelCapture(const std::string& reason);
	void EndCapture();
	std::optional<Strata::QualityPreset> GetGraphicsPreset(Strata::Entity widget) const;
	void SetMirrors(bool on);
	void SaveGraphics();
	void SetStatus(const std::string& text);
	void Save();
private:
	std::string m_CaptureAction;
	Strata::Entity m_CaptureButton;
	float m_CaptureLeft = 0.0f;
	std::optional<uint64_t> m_CaptureEndFrame;
	bool m_SavePending = false;
	bool m_PlaySample = false; // Once the slider rests, a sound at the volume it was left at
	double m_LastChange = 0.0;
	// The Graphics row as it was when the player switched the mirrors off, which makes their quality Custom: switched on again,
	// that comes back. Empty: a choice was made since, or the mirrors were off when the game started.
	struct GraphicsChoice
	{
		bool Chosen = false; // Else Recommended (or Default)
		Strata::QualityPreset Preset = Strata::QualityPreset::High;
	};
	std::optional<GraphicsChoice> m_BeforeMirrors;
};
