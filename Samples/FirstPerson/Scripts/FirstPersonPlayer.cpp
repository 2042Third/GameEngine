#include "FirstPersonPlayer.h"

#include "Door.h"
#include "FirstPerson.h"
#include "Lever.h"

#include <algorithm>
#include <cmath>
#include <optional>

using namespace Strata;

namespace
{
	// RigidBody's Type as scripts read it (Static, Dynamic, Kinematic).
	constexpr int32_t c_DynamicBody = 1;
	constexpr float c_Gravity = 9.81f;

	// A stick's tilt eased near its center (the square of its length, its direction kept): small tilts aim finely, full
	// tilt turns at full speed.
	glm::vec2 EaseStick(const glm::vec2& stick)
	{
		return stick * glm::length(stick);
	}

	glm::vec3 MoveTowards(const glm::vec3& current, const glm::vec3& target, float maxStep)
	{
		const glm::vec3 difference = target - current;
		const float distance = glm::length(difference);
		if (distance <= maxStep || distance == 0.0f)
			return target;
		return current + difference * (maxStep / distance);
	}
}

void FirstPersonPlayer::OnCreate()
{
	if (ThrowSound)
		Assets::RequestLoad(ThrowSound);
	if (LandSound)
		Assets::RequestLoad(LandSound);
	FirstPerson::ApplySettings();
	Input::SetCursorMode(CursorMode::Locked);
	m_Spawn = GetTransform().GetWorldPosition();
	m_SpawnYaw = Yaw;
	Pitch = std::clamp(Pitch, -MaxPitch, MaxPitch);
	SetPrompt("", "", false);
	Log::Info("FirstPerson: the player is ready");
}

void FirstPersonPlayer::OnReload()
{
	// Grabs end on a hot reload: what was held falls, and its layer goes back.
	m_Grab = Grab();
	m_Held = Entity();
	Holding = false;
}

void FirstPersonPlayer::OnUpdate(float deltaTime)
{
	// Paused (the pause menu stops time): the menu has the input. The frame that resumes takes no presses either, or the
	// click on Resume would throw what the player holds.
	const bool paused = Time::GetTimeScale() == 0.0f;
	const bool resumed = m_WasPaused && !paused;
	m_WasPaused = paused;
	if (paused || resumed)
		return;

	TrackDevice();
	Look(deltaTime);
	Walk(deltaTime);
	if (GetTransform().GetWorldPosition().y < KillHeight || Input::IsActionPressed(FirstPerson::c_RespawnAction))
		Respawn();
	Interact();
}

void FirstPersonPlayer::OnLateUpdate(float)
{
	// After the frame's fixed steps: the hand's target follows the view as it is now.
	UpdateHeld();
}

void FirstPersonPlayer::Look(float deltaTime)
{
	const FirstPerson::GameSettings& settings = FirstPerson::GetSettings();
	const float invert = settings.InvertY ? -1.0f : 1.0f;
	const glm::vec2 mouse = Input::GetMouseDelta() * (LookDegreesPerPixel * settings.MouseSensitivity);
	const glm::vec2 stick = EaseStick(Input::GetActionValue(FirstPerson::c_LookAction)) *
		(StickDegreesPerSecond * settings.GamepadSensitivity * deltaTime);
	// Mouse +Y is down the screen; the stick's +Y is pushed up. Both look up unless inverted.
	Yaw -= mouse.x + stick.x;
	Yaw = std::fmod(Yaw, 360.0f);
	Pitch = std::clamp(Pitch + invert * (stick.y - mouse.y), -MaxPitch, MaxPitch);
	GetTransform().SetEulerAngles(glm::vec3(0.0f, glm::radians(Yaw), 0.0f));
	if (Camera.IsValid())
		Camera.GetTransform().SetEulerAngles(glm::vec3(glm::radians(Pitch), 0.0f, 0.0f));
}

void FirstPersonPlayer::Walk(float deltaTime)
{
	CharacterController controller = GetEntity().GetCharacterController();
	const bool wasGrounded = Grounded;
	Grounded = controller.IsGrounded();

	const glm::vec2 move = Input::GetActionValue(FirstPerson::c_MoveAction);
	const glm::vec3 forward = GetTransform().GetForward();
	const glm::vec3 flatForward = glm::length(glm::vec2(forward.x, forward.z)) > 0.0f
		? glm::normalize(glm::vec3(forward.x, 0.0f, forward.z)) : glm::vec3(0.0f, 0.0f, -1.0f);
	const glm::vec3 right = glm::cross(flatForward, glm::vec3(0.0f, 1.0f, 0.0f));
	const float speed = Input::IsActionDown(FirstPerson::c_RunAction) ? RunSpeed : WalkSpeed;
	const glm::vec3 wanted = (flatForward * move.y + right * move.x) * speed;
	const float acceleration = Acceleration * (Grounded ? 1.0f : AirControl);
	m_Velocity = MoveTowards(m_Velocity, wanted, acceleration * deltaTime);
	// Against a wall the controller slides: keep asking for what it actually manages, so stepping away is immediate.
	if (Grounded)
	{
		const glm::vec3 actual = controller.GetVelocity();
		const glm::vec2 actualFlat(actual.x, actual.z);
		if (glm::length(actualFlat) + 0.5f < glm::length(glm::vec2(m_Velocity.x, m_Velocity.z)))
			m_Velocity = MoveTowards(m_Velocity, glm::vec3(actual.x, 0.0f, actual.z), acceleration * deltaTime);
	}
	controller.Move(m_Velocity);

	// Jumps: a press waits JumpGrace for the ground, and the ground stays JumpGrace after a ledge.
	m_SinceGrounded = Grounded ? 0.0f : m_SinceGrounded + deltaTime;
	m_SinceJumpPressed = Input::IsActionPressed(FirstPerson::c_JumpAction) ? 0.0f : m_SinceJumpPressed + deltaTime;
	if (m_SinceJumpPressed <= JumpGrace && m_SinceGrounded <= JumpGrace)
	{
		controller.Jump(JumpSpeed);
		m_SinceJumpPressed = JumpGrace + 1.0f;
		m_SinceGrounded = JumpGrace + 1.0f;
		Jumps++;
	}

	if (!Grounded)
		m_FallSpeed = std::max(m_FallSpeed, -controller.GetVelocity().y);
	else if (!wasGrounded)
	{
		if (m_FallSpeed > 3.0f && LandSound)
			Audio::PlayOneShotAt(LandSound, GetTransform().GetWorldPosition(), std::min(1.0f, m_FallSpeed / 8.0f));
		m_FallSpeed = 0.0f;
	}
}

void FirstPersonPlayer::Interact()
{
	const bool interact = Input::IsActionPressed(FirstPerson::c_InteractAction);
	const std::string use = FirstPerson::GetControlName(FirstPerson::c_InteractAction, UsingGamepad);
	if (Holding)
	{
		const std::string throwControl = FirstPerson::GetControlName(FirstPerson::c_ThrowAction, UsingGamepad);
		SetPrompt("Drop      [" + throwControl + "]  Throw", use, true);
		if (Input::IsActionPressed(FirstPerson::c_ThrowAction))
			Drop(true);
		else if (interact)
			Drop(false);
		return;
	}

	glm::vec3 origin;
	glm::vec3 direction;
	GetEyeRay(origin, direction);
	const std::optional<RaycastHit> hit = Physics::Raycast(origin, direction, InteractDistance, Physics::c_AllLayers, GetEntity());
	Target = hit ? hit->HitEntity : Entity();
	if (!Target.IsValid())
	{
		SetPrompt("", "", false);
		return;
	}
	if (Door* door = Target.GetScript<Door>())
	{
		const bool locked = door->IsLocked();
		SetPrompt(door->GetPrompt(), locked ? "" : use, !locked);
		if (interact)
			door->Use();
		return;
	}
	if (Lever* lever = Target.GetScript<Lever>())
	{
		SetPrompt(lever->GetPrompt(), use, true);
		if (interact)
			lever->Use();
		return;
	}
	// Walls and the ground are static colliders without a RigidBody: asking them for one would report a problem.
	if (!Target.HasComponent("RigidBody") || Target.GetProperty<int32_t>("RigidBody", "Type").value_or(0) != c_DynamicBody)
	{
		SetPrompt("", "", false);
		return;
	}
	if (Target.GetProperty<float>("RigidBody", "Mass").value_or(0.0f) > MaxCarryMass)
	{
		SetPrompt("Too heavy to carry", "", false);
		return;
	}
	SetPrompt("Pick up " + Target.GetName(), use, true);
	if (interact)
		PickUp(Target, hit->Point);
}

bool FirstPersonPlayer::PickUp(Entity body, const glm::vec3& point)
{
	const float mass = body.GetProperty<float>("RigidBody", "Mass").value_or(1.0f);
	m_Grab = Physics::Grab(body, point, mass * c_Gravity * HoldStrength, true);
	if (!m_Grab.IsValid())
		return false;
	m_Held = body;
	Holding = true;
	m_Stuck = 0.0f;
	const TransformComponent bodyTransform = body.GetTransform();
	m_HoldPoint = glm::inverse(bodyTransform.GetWorldRotation()) * (point - bodyTransform.GetWorldPosition());
	// Relative to the player's facing, not the view: what is carried turns with the player but stays as level as it lay when
	// the player looks up or down.
	m_HoldOffset = glm::inverse(GetTransform().GetWorldRotation()) * bodyTransform.GetWorldRotation();
	// What the player holds never collides with the player: it cannot be stood on, and it does not push the player.
	m_HeldLayer = body.GetProperty<uint32_t>("RigidBody", "Layer").value_or(0u);
	const int32_t heldLayer = Physics::GetLayerIndex("Held");
	if (heldLayer >= 0)
		body.SetProperty("RigidBody", "Layer", static_cast<uint32_t>(heldLayer));
	Pickups++;
	Log::Info("FirstPerson: picked up ", body.GetName());
	return true;
}

void FirstPersonPlayer::UpdateHeld()
{
	if (!Holding || Time::GetTimeScale() == 0.0f)
		return;
	glm::vec3 origin;
	glm::vec3 direction;
	GetEyeRay(origin, direction);
	const glm::vec3 hand = origin + direction * HoldDistance;
	// MoveTo fails once the grab ended (the body was destroyed): let go of the handle.
	if (!m_Held.IsValid() || !m_Grab.MoveTo(hand, GetTransform().GetWorldRotation() * m_HoldOffset))
	{
		Drop(false);
		return;
	}
	// Caught behind something for a moment: it drops rather than dragging along.
	const TransformComponent bodyTransform = m_Held.GetTransform();
	const glm::vec3 grabbed = bodyTransform.GetWorldPosition() + bodyTransform.GetWorldRotation() * m_HoldPoint;
	m_Stuck = glm::length(grabbed - hand) > 1.0f ? m_Stuck + Time::GetDeltaTime() : 0.0f;
	if (m_Stuck > 0.4f)
		Drop(false);
}

void FirstPersonPlayer::Drop(bool thrown)
{
	if (m_Grab.IsValid())
		m_Grab.Release();
	m_Grab = Grab();
	Holding = false;
	const Entity body = m_Held;
	m_Held = Entity();
	if (!body.IsValid())
		return;
	body.SetProperty("RigidBody", "Layer", m_HeldLayer);
	if (!thrown)
	{
		Log::Info("FirstPerson: dropped ", body.GetName());
		return;
	}
	glm::vec3 origin;
	glm::vec3 direction;
	GetEyeRay(origin, direction);
	const float mass = body.GetProperty<float>("RigidBody", "Mass").value_or(1.0f);
	body.GetRigidBody().AddImpulse(direction * std::min(ThrowImpulse, ThrowSpeed * mass));
	if (ThrowSound)
		Audio::PlayOneShotAt(ThrowSound, origin, 0.5f);
	Throws++;
	Log::Info("FirstPerson: threw ", body.GetName());
}

void FirstPersonPlayer::Respawn()
{
	Drop(false);
	GetEntity().GetCharacterController().Teleport(m_Spawn);
	m_Velocity = glm::vec3(0.0f);
	GetEntity().GetCharacterController().Move(m_Velocity);
	Yaw = m_SpawnYaw;
	Pitch = 0.0f;
	Respawns++;
	Log::Info("FirstPerson: respawned (", Respawns, ")");
}

void FirstPersonPlayer::TrackDevice()
{
	// The prompts name the controls of what the player used last: a gamepad's sticks and buttons, or the mouse and keys.
	const bool gamepad = Input::IsGamepadConnected() &&
		(glm::length(Input::GetGamepadStick(GamepadStick::Left)) > 0.3f || glm::length(Input::GetGamepadStick(GamepadStick::Right)) > 0.3f ||
			Input::IsGamepadButtonPressed(GamepadButton::A) || Input::IsGamepadButtonPressed(GamepadButton::B) ||
			Input::IsGamepadButtonPressed(GamepadButton::X) || Input::IsGamepadButtonPressed(GamepadButton::Y));
	const bool keyboard = glm::length(Input::GetMouseDelta()) > 2.0f || Input::IsKeyDown(Key::W) || Input::IsKeyDown(Key::A) ||
		Input::IsKeyDown(Key::S) || Input::IsKeyDown(Key::D) || Input::IsMouseButtonPressed(Mouse::ButtonLeft);
	if (gamepad)
		UsingGamepad = true;
	else if (keyboard)
		UsingGamepad = false;
}

void FirstPersonPlayer::SetPrompt(const std::string& action, std::string_view control, bool usable)
{
	const std::string text = action.empty() || control.empty() ? action : "[" + std::string(control) + "]  " + action;
	if (text != Prompt)
	{
		Prompt = text;
		if (Hint.IsValid())
			Hint.GetUI().SetText(Prompt);
	}
	const int32_t crosshairState = usable ? 1 : 0;
	if (Crosshair.IsValid() && crosshairState != m_CrosshairState)
	{
		m_CrosshairState = crosshairState;
		Crosshair.GetUI().SetColor(usable ? glm::vec4(1.0f, 1.0f, 1.0f, 0.95f) : glm::vec4(1.0f, 1.0f, 1.0f, 0.45f));
	}
}

void FirstPersonPlayer::GetEyeRay(glm::vec3& origin, glm::vec3& direction) const
{
	const TransformComponent eye = Camera.IsValid() ? Camera.GetTransform() : GetTransform();
	origin = eye.GetWorldPosition();
	direction = eye.GetForward();
}

ST_SCRIPT_CLASS(FirstPersonPlayer)
{
	ST_SCRIPT_FIELD(Camera);
	ST_SCRIPT_FIELD(Hint);
	ST_SCRIPT_FIELD(Crosshair);
	ST_SCRIPT_FIELD(WalkSpeed);
	ST_SCRIPT_FIELD(RunSpeed);
	ST_SCRIPT_FIELD(Acceleration);
	ST_SCRIPT_FIELD(AirControl);
	ST_SCRIPT_FIELD(JumpSpeed);
	ST_SCRIPT_FIELD(JumpGrace);
	ST_SCRIPT_FIELD(LookDegreesPerPixel);
	ST_SCRIPT_FIELD(StickDegreesPerSecond);
	ST_SCRIPT_FIELD(MaxPitch);
	ST_SCRIPT_FIELD(InteractDistance);
	ST_SCRIPT_FIELD(HoldDistance);
	ST_SCRIPT_FIELD(MaxCarryMass);
	ST_SCRIPT_FIELD(HoldStrength);
	ST_SCRIPT_FIELD(ThrowSpeed);
	ST_SCRIPT_FIELD(ThrowImpulse);
	ST_SCRIPT_FIELD(KillHeight);
	ST_SCRIPT_FIELD(ThrowSound);
	ST_SCRIPT_FIELD(LandSound);
	ST_SCRIPT_FIELD(Yaw);
	ST_SCRIPT_FIELD(Pitch);
	ST_SCRIPT_FIELD(Grounded);
	ST_SCRIPT_FIELD(Holding);
	ST_SCRIPT_FIELD(Prompt);
	ST_SCRIPT_FIELD(Target);
	ST_SCRIPT_FIELD(Pickups);
	ST_SCRIPT_FIELD(Throws);
	ST_SCRIPT_FIELD(Respawns);
	ST_SCRIPT_FIELD(Jumps);
	ST_SCRIPT_FIELD(UsingGamepad);
}
