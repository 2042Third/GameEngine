// Scripts of the Physics.Character tests (StrataTests/src/Physics/PhysicsCharacterTests.cpp). They run on "Tester" in the
// character test scene: a static "Ground" box (top face at y = 0), "Hero", a character controller standing at the origin
// (1.8 m tall, 0.3 m in radius), and "Plain", an entity without physics.

#include "TestScripts.h"

#include <cstddef>
#include <limits>

using namespace Strata;
using namespace ScriptTests;

namespace
{

	constexpr float c_NaN = std::numeric_limits<float>::quiet_NaN();

}

// Walks, jumps and teleports "Hero" through the SDK over the fixed steps of two seconds (at 60 steps per second).
class CharacterAPI : public CheckingScript
{
public:
	int32_t Steps = 0;
	bool Done = false;

	void OnFixedUpdate(float) override
	{
		const Entity hero = Scene::FindEntityByName("Hero");
		CharacterController controller = hero.GetCharacterController();
		switch (Steps++)
		{
			case 0:
				// It stands on the ground from the start.
				Expect(controller.GetEntity() == hero, "CharacterController::GetEntity");
				Expect(controller.IsGrounded() && controller.GetGroundState() == GroundState::OnGround, "it starts on the ground");
				Expect(controller.GetGroundEntity() == Scene::FindEntityByName("Ground"), "it stands on the ground entity");
				Expect(Near(controller.GetGroundNormal(), glm::vec3(0.0f, 1.0f, 0.0f), 1e-3f), "the ground's normal points up");
				Expect(Near(controller.GetGroundVelocity(), glm::vec3(0.0f)), "the ground does not move");
				Expect(controller.Move({ 2.0f, 0.0f, 0.0f }), "Move");
				break;
			case 30:
				Expect(Near(controller.GetVelocity(), glm::vec3(2.0f, 0.0f, 0.0f), 1e-2f), "it walks at the velocity it was given");
				Expect(Near(hero.GetTransform().GetWorldPosition().x, 1.0f, 0.05f), "half a second at 2 m/s is a meter");
				Expect(controller.Jump(5.0f), "Jump");
				break;
			case 31:
				Expect(controller.GetGroundState() == GroundState::InAir && !controller.IsGrounded(), "a jump leaves the ground");
				Expect(controller.GetVelocity().y > 4.0f, "it rises");
				Expect(!controller.GetGroundEntity().IsValid() && controller.GetGroundNormal() == glm::vec3(0.0f), "nothing below it in the air");
				break;
			case 40:
				Expect(controller.Teleport({ 0.0f, 0.0f, 5.0f }), "Teleport");
				Expect(Near(hero.GetTransform().GetWorldPosition(), glm::vec3(0.0f, 0.0f, 5.0f)), "a teleport moves the entity at once");
				Expect(controller.Move(glm::vec3(0.0f)), "stop walking");
				break;
			case 100:
				Expect(controller.IsGrounded(), "it lands again");
				Expect(Near(hero.GetTransform().GetWorldPosition(), glm::vec3(0.0f, 0.0f, 5.0f), 0.02f), "it stands where it was teleported");
				Done = true;
				break;
			default:
				break;
		}
	}
};

ST_SCRIPT_CLASS(CharacterAPI)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Steps);
	ST_SCRIPT_FIELD(Done);
}

// Calls the character host functions with what the SDK never passes, and the SDK on entities without a controller and on
// engines without the functions: every call fails (or degrades) harmlessly.
class CharacterMisuse : public CheckingScript
{
public:
	bool Done = false;

	void OnFixedUpdate(float) override
	{
		if (Done)
			return;
		Done = true;

		const StrataScriptHostAPI* host = Detail::GetHost();
		StrataScriptContext* context = Detail::GetContext();
		const Entity hero = Scene::FindEntityByName("Hero");
		const Entity plain = Scene::FindEntityByName("Plain");
		const float notFinite[3] = { c_NaN, 0.0f, 0.0f };
		const float up[3] = { 0.0f, 1.0f, 0.0f };

		Expect(!host->CharacterMove(context, hero.GetID(), nullptr), "CharacterMove without a velocity");
		Expect(!host->CharacterMove(context, hero.GetID(), notFinite), "CharacterMove with a non-finite velocity");
		Expect(!host->CharacterJump(context, hero.GetID(), c_NaN), "CharacterJump with a non-finite speed");
		Expect(!host->CharacterTeleport(context, hero.GetID(), nullptr), "CharacterTeleport without a position");
		Expect(!host->CharacterTeleport(context, hero.GetID(), notFinite), "CharacterTeleport to a non-finite position");
		Expect(!host->CharacterGetState(context, hero.GetID(), nullptr), "CharacterGetState without an output");
		Expect(!host->CharacterMove(context, plain.GetID(), up), "an entity without a controller does not walk");
		Expect(!host->CharacterJump(context, 0, 1.0f), "the null entity");
		Expect(!host->CharacterJump(context, 0x51DE5u, 1.0f), "an entity that does not exist");
		StrataScriptCharacterState state = {};
		state.GroundState = 77;
		Expect(!host->CharacterGetState(context, plain.GetID(), &state) && state.GroundState == 77, "no state for an entity without a controller");

		CharacterController none = plain.GetCharacterController();
		Expect(!none.Move({ 1.0f, 0.0f, 0.0f }) && !none.Jump(1.0f) && !none.Teleport(glm::vec3(1.0f)), "the SDK fails without a controller");
		Expect(none.GetGroundState() == GroundState::InAir && !none.IsGrounded() && none.GetVelocity() == glm::vec3(0.0f), "and reads nothing");
		Expect(!Entity().GetCharacterController().Move({ 1.0f, 0.0f, 0.0f }), "the null entity has no controller");

		// An engine that predates the character functions, and a table whose character entries are null.
		StrataScriptHostAPI older = *host;
		older.StructSize = static_cast<uint32_t>(offsetof(StrataScriptHostAPI, CharacterMove));
		CheckUnavailable(hero, older, "an older engine");
		StrataScriptHostAPI missing = *host;
		missing.CharacterMove = nullptr;
		missing.CharacterJump = nullptr;
		missing.CharacterTeleport = nullptr;
		missing.CharacterGetState = nullptr;
		CheckUnavailable(hero, missing, "null entries");
		Expect(hero.GetCharacterController().IsGrounded(), "the engine's table is back");
	}
private:
	void CheckUnavailable(Entity hero, const StrataScriptHostAPI& host, const char* description)
	{
		const ScopedHost scope(&host);
		CharacterController controller = hero.GetCharacterController();
		const bool changed = controller.Move({ 1.0f, 0.0f, 0.0f }) || controller.Jump(1.0f) || controller.Teleport({ 0.0f, 5.0f, 0.0f });
		const bool read = controller.IsGrounded() || controller.GetGroundEntity().IsValid() || controller.GetVelocity() != glm::vec3(0.0f);
		Expect(!changed && !read, description);
	}
};

ST_SCRIPT_CLASS(CharacterMisuse)
{
	ST_SCRIPT_FIELD(Checks);
	ST_SCRIPT_FIELD(Failure);
	ST_SCRIPT_FIELD(Done);
}

// The lines the editor gives for a script whose character always turns to where it walks (PlayerStrafe::c_Lines, which
// Editor.ClipMovement.Player compares with these), after such a turn.
class StrafeLines : public Script
{
public:
	void OnUpdate(float) override
	{
		GetTransform().SetWorldRotation(glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
	// While Aim is held the character turns to where the camera looks, so it steps to the side and back.
	static float s_Aim = 0.0f; // How far it has turned there, 0 to 1: a sixth of a second each way
	const bool aims = Strata::Input::IsActionDown("Gameplay/Aim");
	s_Aim = glm::clamp(s_Aim + (aims ? 6.0f : -6.0f) * Strata::Time::GetDeltaTime(), 0.0f, 1.0f);
	if (s_Aim > 0.0f)
	{
		const glm::vec3 view = Strata::Scene::GetPrimaryCamera().GetTransform().GetForward();
		const glm::quat ahead = glm::angleAxis(glm::atan(-view.x, -view.z), glm::vec3(0.0f, 1.0f, 0.0f));
		GetTransform().SetWorldRotation(glm::slerp(GetTransform().GetWorldRotation(), ahead, s_Aim));
	}
	}
};

ST_SCRIPT_CLASS(StrafeLines)
{
}

// The lines animgraph.useClip gives for a state of the Third-Person sample's robot, whose script is on the entity above it
// (Editor.ClipMovement compares them with these).
class StarterLines : public Script
{
public:
	void OnUpdate(float) override
	{
// At the end of OnUpdate in a script on "Player". The key is an example.
if (Strata::Input::IsKeyPressed(Strata::Key::K))
	Strata::Scene::FindEntityByName("Robot").GetAnimator().SetBool("Sitting", true);
if (Strata::Input::IsKeyReleased(Strata::Key::K))
	Strata::Scene::FindEntityByName("Robot").GetAnimator().SetBool("Sitting", false);
	}
};

ST_SCRIPT_CLASS(StarterLines)
{
}

// Walks its entity's character controller toward -Z while W is down and jumps when Space is pressed (Editor.Input's
// input.sequence tests): input read in OnUpdate, as games read it.
class KeyboardWalker : public Script
{
public:
	float Speed = 3.0f;
	float JumpSpeed = 5.0f;
	int32_t Jumps = 0;

	void OnUpdate(float) override
	{
		CharacterController controller = GetEntity().GetCharacterController();
		controller.Move({ 0.0f, 0.0f, Input::IsKeyDown(Key::W) ? -Speed : 0.0f });
		if (Input::IsKeyPressed(Key::Space) && controller.Jump(JumpSpeed))
			Jumps++;
	}
};

ST_SCRIPT_CLASS(KeyboardWalker)
{
	ST_SCRIPT_FIELD(Speed);
	ST_SCRIPT_FIELD(JumpSpeed);
	ST_SCRIPT_FIELD(Jumps);
}
