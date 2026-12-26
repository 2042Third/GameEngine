#pragma once

#include "StrataScript/StrataScript.h"

#include <string>

// What the player sees while playing, on the root of the "HUD" prefab: a crosshair that brightens over what can be used, a
// hint under it ("[E]  Open the door"), and a message that shows for a moment and fades ("Game saved"). It decides nothing:
// other scripts tell it what to show, so it serves a player and a game of your own as well as the kit's (the prefab's texts
// are samples to style in the editor; none of them shows in the game):
//
//   if (HUD* hud = HUD::Find())
//       hud->ShowMessage("The gate opens");
class HUD : public Strata::Script
{
public:
	Strata::Entity Crosshair;           // A UIImage at the screen's center
	Strata::Entity Hint;                // A UIText under the crosshair
	Strata::Entity Message;             // A UIText for messages; its color is the prefab's, only its alpha fades
	glm::vec4 CrosshairColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.45f);
	glm::vec4 CrosshairUsableColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.95f); // Over what can be used
	float MessageSeconds = 2.5f;        // How long a message shows, its fade included
	float FadeSeconds = 0.6f;
	std::string LastMessage;            // The message shown last (to look at; the regression test reads it)

	void OnCreate() override;
	void OnReload() override;
	void OnUpdate(float deltaTime) override;

	// The hint's text (empty: none), and whether the crosshair is on something that can be used.
	void SetPrompt(const std::string& text, bool usable);
	// Shows a message for MessageSeconds, replacing the one before.
	void ShowMessage(const std::string& text);

	// The scene's HUD: `field` when it holds one, else the entity named "HUD". Null without one.
	static HUD* Find(Strata::Entity field = Strata::Entity());
private:
	// Takes the prefab's sample texts away, once: at the start, or as soon as a script shows something (one that brought the
	// HUD along does so before OnCreate).
	void ClearSamples();
	void SetMessageAlpha(float alpha);
	float m_MessageLeft = 0.0f;         // Seconds the message still shows
	bool m_Cleared = false;
};
