#pragma once

#include "StrataScript/StrataScript.h"

#include <limits>
#include <string>

// The first-person player, on an entity with a CharacterController whose child is the primary camera at eye height.
// Walks and runs with the Move and Run actions (eased, a little steering in the air), jumps with a moment of grace after
// leaving a ledge and before landing, looks with the mouse and the Look action (the right stick, eased near its center),
// and respawns where it started (facing as it was placed) when it falls below KillHeight or holds Respawn. Interact uses
// what the crosshair is on: a Door or a Lever script, or a dynamic body light enough to carry, which Physics::Grab holds in
// front of the camera (its turn relative to the player's facing kept, so it stays level); Interact again drops it, Throw
// throws it. The scene's HUD (HudPrefab when it has none) names the control and what it does, for the device used last, and
// brightens its crosshair over what can be used. In the main menu's demo (FirstPerson::IsDemo) a DemoTour drives it
// through SetDemoInput instead of the player's input.
class FirstPersonPlayer : public Strata::Script
{
public:
	Strata::Entity Camera;              // A child at eye height: it pitches, the player yaws
	Strata::AssetHandle HudPrefab;      // The HUD to bring along when the scene has no entity named "HUD" (none: no HUD)
	// The game shows the first primary camera of the scene's hierarchy, and hears through the first audio listener: in a scene
	// of your own that has a camera before the player (a new scene's "Main Camera"), the player makes it no longer primary
	// and silences its listener while it plays, so the game shows and hears Camera. Untick to keep the scene's cameras as
	// they are.
	bool TakeOverView = true;
	float WalkSpeed = 3.2f;             // Meters per second
	float RunSpeed = 5.8f;
	float Acceleration = 28.0f;         // Meters per second squared on the ground
	float AirControl = 0.35f;           // The share of Acceleration in the air
	float JumpSpeed = 4.6f;
	float JumpGrace = 0.12f;            // Seconds a jump still works after leaving a ledge, and a press waits for landing
	float LookDegreesPerPixel = 0.08f;  // Times the player's mouse sensitivity setting
	float StickDegreesPerSecond = 170.0f; // Turn speed with the right stick fully over (times the gamepad setting)
	float MaxPitch = 85.0f;
	float InteractDistance = 2.6f;      // Meters from the eye
	float HoldDistance = 1.5f;          // Where a carried body is held
	float MaxCarryMass = 40.0f;         // Kilograms; heavier bodies are only pushed
	float HoldStrength = 8.0f;          // The grab's force limit, in the carried body's weights
	float ThrowSpeed = 7.0f;            // Meters per second a light body leaves the hand with
	float ThrowImpulse = 90.0f;         // Newton-seconds at most (heavier bodies fly slower)
	float KillHeight = -10.0f;          // Falling below this respawns
	float RespawnHoldSeconds = 0.6f;    // How long Respawn is held before it respawns (0: at once)
	Strata::AssetHandle ThrowSound;
	Strata::AssetHandle LandSound;

	// What the player does, as of the latest update (fields: the regression test and the Inspector read them, and a hot
	// reload keeps them).
	float Yaw = 0.0f;                   // Degrees about +Y from -Z; at start, the way the player was placed facing
	float Pitch = 0.0f;
	glm::vec3 SpawnPosition = glm::vec3(0.0f); // Where Respawn returns to: where the player stood at start
	float SpawnYaw = 0.0f;
	bool Grounded = false;
	bool Holding = false;
	Strata::Entity HeldBody;            // What is carried
	int32_t HeldLayer = 0;              // Its collision layer before it was picked up (it is on "Held" while carried)
	std::string Prompt;                 // The hint's text
	Strata::Entity Target;              // What the crosshair is on (within reach)
	int32_t Pickups = 0;
	int32_t Throws = 0;
	int32_t Respawns = 0;
	int32_t Jumps = 0;
	bool UsingGamepad = false;          // The prompts name gamepad controls (the device used last)

	void OnCreate() override;
	void OnReload() override;
	void OnUpdate(float deltaTime) override;
	void OnLateUpdate(float deltaTime) override;

	// Turns the player and its camera at once (degrees, as Yaw and Pitch): a respawn, a restored save. The fields alone show
	// a frame later, once Look has read them.
	void SetView(float yaw, float pitch);
	// The demo's input for the next update (used only while FirstPerson::IsDemo()): the Move action's value and an Interact
	// press.
	void SetDemoInput(const glm::vec2& move, bool interact);
private:
	// Makes the scene's primary cameras that the game would show instead of Camera no longer primary (TakeOverView).
	void TakeOverSceneView();
	void Look(float deltaTime);
	void Walk(float deltaTime);
	void Interact();
	void UpdateHeld();
	bool PickUp(Strata::Entity body, const glm::vec3& point);
	void Drop(bool thrown);
	void UpdateRespawn(float deltaTime);
	void Respawn();
	void TrackDevice();
	void SetPrompt(const std::string& action, std::string_view control, bool usable);
	// Shows the prompt in the scene's HUD; makes one from HudPrefab when the scene has none.
	void ShowPrompt();
	void GetEyeRay(glm::vec3& origin, glm::vec3& direction) const;
private:
	static constexpr float c_Never = std::numeric_limits<float>::infinity();
	glm::vec3 m_Velocity = glm::vec3(0.0f);   // The walk velocity asked of the controller
	float m_SinceGrounded = c_Never;          // Seconds since the controller last stood on ground
	float m_SinceJumpPressed = c_Never;       // Seconds since Jump was pressed and not used
	float m_FallSpeed = 0.0f;                 // Downward speed while in the air (a landing's sound)
	float m_RespawnHeld = 0.0f;               // Seconds Respawn has been held
	bool m_RespawnDone = false;               // This hold respawned already
	bool m_WasPaused = false;
	bool m_WarnedNoHeldLayer = false;
	Strata::Grab m_Grab;                      // Not a field: grabs end on a hot reload
	glm::quat m_HoldOffset = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); // The held body's rotation relative to the player
	glm::vec3 m_HoldPoint = glm::vec3(0.0f);  // Where it was grabbed, in the body's space
	float m_Stuck = 0.0f;                     // Seconds the held body has been far from the hand
	bool m_Usable = false;                    // The prompt is of something that can be used
	bool m_PromptShown = false;               // The HUD shows the prompt as it is
	bool m_HudBrought = false;                // The scene's HUD was made from HudPrefab
	glm::vec2 m_DemoMove = glm::vec2(0.0f);
	bool m_DemoInteract = false;
	float m_DemoSeconds = 0.0f;               // In the demo, since the level began
};
