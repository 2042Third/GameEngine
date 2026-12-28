#include "FirstPersonPlayer.h"

#include "Door.h"
#include "FirstPerson.h"
#include "HUD.h"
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
	if (HudPrefab)
		Assets::RequestLoad(HudPrefab);
	FirstPerson::ApplySettings();
	Input::SetCursorMode(FirstPerson::IsDemo() ? CursorMode::Normal : CursorMode::Locked);
	// The facing the player was placed with (the rotation gizmo's turn about +Y) is where it looks and respawns facing.
	const glm::vec3 forward = GetTransform().GetForward();
	if (glm::length(glm::vec2(forward.x, forward.z)) > 0.001f)
		Yaw = glm::degrees(std::atan2(-forward.x, -forward.z));
	SpawnPosition = GetTransform().GetWorldPosition();
	SpawnYaw = Yaw;
	Pitch = std::clamp(Pitch, -MaxPitch, MaxPitch);
	SetPrompt("", "", false);
	TakeOverSceneView();
	Log::Info("FirstPerson: the player is ready");
}

void FirstPersonPlayer::TakeOverSceneView()
{
	if (!TakeOverView || !Camera.IsValid() || !Camera.IsActiveInHierarchy())
		return;
	// A few at most: a scene with more primary cameras before the player than that was not made for it.
	constexpr int c_MaxCameras = 4;
	for (int switchedOff = 0; switchedOff < c_MaxCameras; switchedOff++)
	{
		const Entity shown = Scene::GetPrimaryCamera();
		if (!shown.IsValid() || shown == Camera)
			return;
		// Only its camera and its ears give way: the entity stays active, with what it carries (a light, a sound, the player
		// itself if it was placed below it).
		if (!shown.SetProperty("Camera", "Primary", false))
			return;
		if (shown.HasComponent("AudioListener"))
			shown.SetProperty("AudioListener", "Active", false);
		Log::Info("FirstPerson: the player's camera takes over from ", shown.GetName());
	}
}

void FirstPersonPlayer::OnReload()
{
	// Grabs end on a hot reload: what was held falls, back on its own collision layer (the fields kept which one).
	m_Grab = Grab();
	if (HeldBody.IsValid())
	{
		HeldBody.SetProperty("RigidBody", "Layer", static_cast<uint32_t>(HeldLayer));
		Log::Info("FirstPerson: dropped ", HeldBody.GetName(), " (the scripts were reloaded)");
	}
	HeldBody = Entity();
	Holding = false;
}

void FirstPersonPlayer::SetDemoInput(const glm::vec2& move, bool interact)
{
	m_DemoMove = move;
	m_DemoInteract = m_DemoInteract || interact;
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

	if (FirstPerson::IsDemo())
	{
		m_DemoSeconds += Time::GetUnscaledDeltaTime();
		FirstPerson::EndDemoWithoutTour(m_DemoSeconds);
	}
	TrackDevice();
	Look(deltaTime);
	Walk(deltaTime);
	if (GetTransform().GetWorldPosition().y < KillHeight)
		Respawn();
	Interact();
	UpdateRespawn(deltaTime);
	m_DemoInteract = false;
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
	SetView(Yaw, Pitch + invert * (stick.y - mouse.y));
}

void FirstPersonPlayer::SetView(float yaw, float pitch)
{
	Yaw = std::fmod(yaw, 360.0f);
	Pitch = std::clamp(pitch, -MaxPitch, MaxPitch);
	GetTransform().SetEulerAngles(glm::vec3(0.0f, glm::radians(Yaw), 0.0f));
	if (Camera.IsValid())
		Camera.GetTransform().SetEulerAngles(glm::vec3(glm::radians(Pitch), 0.0f, 0.0f));
}

void FirstPersonPlayer::Walk(float deltaTime)
{
	CharacterController controller = GetEntity().GetCharacterController();
	const bool wasGrounded = Grounded;
	Grounded = controller.IsGrounded();

	const glm::vec2 move = FirstPerson::IsDemo() ? m_DemoMove : Input::GetActionValue(FirstPerson::c_MoveAction);
	const glm::vec3 forward = GetTransform().GetForward();
	const glm::vec3 flatForward = glm::length(glm::vec2(forward.x, forward.z)) > 0.0f
		? glm::normalize(glm::vec3(forward.x, 0.0f, forward.z)) : glm::vec3(0.0f, 0.0f, -1.0f);
	const glm::vec3 right = glm::cross(flatForward, glm::vec3(0.0f, 1.0f, 0.0f));
	const float speed = Input::IsActionDown(FirstPerson::c_RunAction) ? RunSpeed : WalkSpeed;
	const glm::vec3 wanted = (flatForward * move.y + right * move.x) * speed;
	const float acceleration = Acceleration * (Grounded ? 1.0f : AirControl);
	// Against a wall the controller slides: when it managed much less than the last frame asked, ask from what it actually
	// managed, so stepping away is immediate. The comparison is with the last request, before this frame's acceleration,
	// and allows what one fixed step's acceleration adds before the controller reports it (frames between steps): compared
	// after the acceleration, a frame longer than 0.5 / Acceleration seconds (below about 56 frames per second, or at 30
	// steps per second) asked for more than the standing player's 0 + 0.5 and took it all back, so the player never walked.
	if (Grounded)
	{
		const glm::vec3 actual = controller.GetVelocity();
		const glm::vec2 actualFlat(actual.x, actual.z);
		const float tolerance = 0.5f + acceleration * Time::GetFixedDeltaTime();
		if (glm::length(actualFlat) + tolerance < glm::length(glm::vec2(m_Velocity.x, m_Velocity.z)))
			m_Velocity = glm::vec3(actual.x, 0.0f, actual.z);
	}
	m_Velocity = MoveTowards(m_Velocity, wanted, acceleration * deltaTime);
	controller.Move(m_Velocity);

	// Jumps: a press waits JumpGrace for the ground, and the ground stays JumpGrace after a ledge.
	m_SinceGrounded = Grounded ? 0.0f : m_SinceGrounded + deltaTime;
	m_SinceJumpPressed = Input::IsActionPressed(FirstPerson::c_JumpAction) ? 0.0f : m_SinceJumpPressed + deltaTime;
	if (m_SinceJumpPressed <= JumpGrace && m_SinceGrounded <= JumpGrace)
	{
		controller.Jump(JumpSpeed);
		m_SinceJumpPressed = c_Never;
		m_SinceGrounded = c_Never;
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
	const bool interact = FirstPerson::IsDemo() ? m_DemoInteract : Input::IsActionPressed(FirstPerson::c_InteractAction);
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
	SetPrompt("Pick up " + FirstPerson::GetDisplayName(Target), use, true);
	if (interact)
		PickUp(Target, hit->Point);
}

bool FirstPersonPlayer::PickUp(Entity body, const glm::vec3& point)
{
	const float mass = body.GetProperty<float>("RigidBody", "Mass").value_or(1.0f);
	m_Grab = Physics::Grab(body, point, mass * c_Gravity * HoldStrength, true);
	if (!m_Grab.IsValid())
		return false;
	HeldBody = body;
	Holding = true;
	m_Stuck = 0.0f;
	const TransformComponent bodyTransform = body.GetTransform();
	m_HoldPoint = glm::inverse(bodyTransform.GetWorldRotation()) * (point - bodyTransform.GetWorldPosition());
	// Relative to the player's facing, not the view: what is carried turns with the player but stays as level as it lay when
	// the player looks up or down.
	m_HoldOffset = glm::inverse(GetTransform().GetWorldRotation()) * bodyTransform.GetWorldRotation();
	// What the player holds never collides with the player: it cannot be stood on, and it does not push the player.
	HeldLayer = static_cast<int32_t>(body.GetProperty<uint32_t>("RigidBody", "Layer").value_or(0u));
	const int32_t heldLayer = Physics::GetLayerIndex("Held");
	if (heldLayer >= 0)
		body.SetProperty("RigidBody", "Layer", static_cast<uint32_t>(heldLayer));
	else if (!m_WarnedNoHeldLayer)
	{
		m_WarnedNoHeldLayer = true;
		Log::Warn("FirstPerson: the project has no \"Held\" collision layer (Project Settings > Physics): what the player carries collides "
			"with the player");
	}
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
	if (!HeldBody.IsValid() || !m_Grab.MoveTo(hand, GetTransform().GetWorldRotation() * m_HoldOffset))
	{
		Drop(false);
		return;
	}
	// Caught behind something for a moment: it drops rather than dragging along.
	const TransformComponent bodyTransform = HeldBody.GetTransform();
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
	const Entity body = HeldBody;
	HeldBody = Entity();
	if (!body.IsValid())
		return;
	body.SetProperty("RigidBody", "Layer", static_cast<uint32_t>(HeldLayer));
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

void FirstPersonPlayer::UpdateRespawn(float deltaTime)
{
	// Held, not pressed: a slip of the finger beside the use key does not throw the player back. One hold is one respawn:
	// the control is let go before the next.
	if (FirstPerson::IsDemo() || !Input::IsActionDown(FirstPerson::c_RespawnAction))
	{
		m_RespawnHeld = 0.0f;
		m_RespawnDone = false;
		return;
	}
	if (m_RespawnDone)
		return;
	m_RespawnHeld += deltaTime;
	if (m_RespawnHeld >= RespawnHoldSeconds)
	{
		m_RespawnDone = true;
		Respawn();
		return;
	}
	SetPrompt("Hold to respawn", FirstPerson::GetControlName(FirstPerson::c_RespawnAction, UsingGamepad), false);
}

void FirstPersonPlayer::Respawn()
{
	Drop(false);
	GetEntity().GetCharacterController().Teleport(SpawnPosition);
	m_Velocity = glm::vec3(0.0f);
	GetEntity().GetCharacterController().Move(m_Velocity);
	SetView(SpawnYaw, 0.0f);
	Respawns++;
	Log::Info("FirstPerson: respawned (", Respawns, ")");
}

void FirstPersonPlayer::TrackDevice()
{
	// The prompts name the controls of what the player used last: the gamepad, or the mouse and keys. Only the other
	// device is asked about.
	if (UsingGamepad ? FirstPerson::WasKeyboardOrMouseUsed() : FirstPerson::WasGamepadUsed())
		UsingGamepad = !UsingGamepad;
}

void FirstPersonPlayer::SetPrompt(const std::string& action, std::string_view control, bool usable)
{
	const std::string text = action.empty() || control.empty() ? action : "[" + std::string(control) + "]  " + action;
	if (m_PromptShown && text == Prompt && usable == m_Usable)
		return;
	Prompt = text;
	m_Usable = usable;
	ShowPrompt();
}

void FirstPersonPlayer::ShowPrompt()
{
	HUD* hud = HUD::Find();
	if (!hud && HudPrefab && !m_HudBrought)
	{
		if (!Assets::IsLoaded(HudPrefab))
		{
			Assets::RequestLoad(HudPrefab); // The next update asks again
		}
		else if (Scene::Instantiate(HudPrefab).IsValid())
		{
			m_HudBrought = true;
			hud = HUD::Find();
		}
	}
	if (hud)
		hud->SetPrompt(Prompt, m_Usable);
	m_PromptShown = hud || !HudPrefab;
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
	ST_SCRIPT_FIELD(HudPrefab);
	ST_SCRIPT_FIELD(TakeOverView);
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
	ST_SCRIPT_FIELD(RespawnHoldSeconds);
	ST_SCRIPT_FIELD(ThrowSound);
	ST_SCRIPT_FIELD(LandSound);
	ST_SCRIPT_FIELD(Yaw);
	ST_SCRIPT_FIELD(Pitch);
	ST_SCRIPT_FIELD(SpawnPosition);
	ST_SCRIPT_FIELD(SpawnYaw);
	ST_SCRIPT_FIELD(Grounded);
	ST_SCRIPT_FIELD(Holding);
	ST_SCRIPT_FIELD(HeldBody);
	ST_SCRIPT_FIELD(HeldLayer);
	ST_SCRIPT_FIELD(Prompt);
	ST_SCRIPT_FIELD(Target);
	ST_SCRIPT_FIELD(Pickups);
	ST_SCRIPT_FIELD(Throws);
	ST_SCRIPT_FIELD(Respawns);
	ST_SCRIPT_FIELD(Jumps);
	ST_SCRIPT_FIELD(UsingGamepad);
}
