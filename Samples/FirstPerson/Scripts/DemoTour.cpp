// The level's demo, which the main menu starts after a while without input (MainMenu's AttractDelaySeconds): the player
// walks to the lever and pulls it, walks to the door it unlocked and opens it, and walks into the room; then the game goes
// back to the main menu. Any input ends it at once (the arcade convention). It drives the player through
// FirstPersonPlayer::SetDemoInput, so what it shows is the player's own walking and interaction. Outside the demo it does
// nothing.

#include "Door.h"
#include "FirstPerson.h"
#include "FirstPersonPlayer.h"
#include "Lever.h"

#include <algorithm>
#include <cmath>

using namespace Strata;

class DemoTour : public Script
{
public:
	Entity Player;                   // The entity with the FirstPersonPlayer script
	Entity Lever;                    // The lever's handle (the Lever script)
	Entity LeverAim;                 // Where the player looks to use the lever (its rod)
	Entity Door;                     // The door's body (the Door script)
	glm::vec3 LeverStation = glm::vec3(1.0f, 0.0f, -2.5f); // Where the player stands for each step
	glm::vec3 DoorStation = glm::vec3(0.0f, 0.0f, -2.4f);
	glm::vec3 Inside = glm::vec3(0.0f, 0.0f, -7.0f);
	float StepTimeout = 12.0f;       // Seconds a step may take before the demo gives up
	float EndSeconds = 3.0f;         // Seconds it stays inside before going back
	AssetHandle MainMenuScene;       // Where it ends (none: the scene starts again)
	int32_t Step = 0;                // What it does (the regression test reads it)

	void OnCreate() override
	{
		FirstPerson::SetDemoPlayed();
	}

	void OnUpdate(float) override
	{
		if (!FirstPerson::IsDemo() || m_Ending)
			return;
		const float deltaTime = Time::GetUnscaledDeltaTime();
		m_Seconds += deltaTime;
		m_StepSeconds += deltaTime;
		if (m_Seconds > 0.5f && (FirstPerson::WasKeyboardOrMouseUsed() || FirstPerson::WasGamepadUsed()))
		{
			End("FirstPerson: demo over (input)");
			return;
		}
		FirstPersonPlayer* player = Player.IsValid() ? Player.GetScript<FirstPersonPlayer>() : nullptr;
		::Lever* lever = Lever.IsValid() ? Lever.GetScript<::Lever>() : nullptr;
		::Door* door = Door.IsValid() ? Door.GetScript<::Door>() : nullptr;
		if (!player || !lever || !door)
		{
			Log::Warn("FirstPerson: the demo needs its Player, Lever and Door fields");
			End("FirstPerson: demo over");
			return;
		}
		if (m_StepSeconds > StepTimeout)
		{
			Log::Warn("FirstPerson: the demo gave up at step ", Step);
			End("FirstPerson: demo over");
			return;
		}
		switch (Step)
		{
			case 0: Advance(WalkTo(*player, LeverStation)); break;
			case 1: Advance(LookAndUse(*player, LeverAim.IsValid() ? LeverAim : Lever)); break;
			case 2: player->SetDemoInput(glm::vec2(0.0f), false); Advance(lever->On); break;
			case 3: Advance(WalkTo(*player, DoorStation)); break;
			case 4: Advance(LookAndUse(*player, Door)); break;
			case 5: player->SetDemoInput(glm::vec2(0.0f), false); Advance(door->IsOpen && door->Angle > 80.0f); break;
			case 6: Advance(WalkTo(*player, Inside)); break;
			default:
				player->SetDemoInput(glm::vec2(0.0f), false);
				if (m_StepSeconds > EndSeconds)
					End("FirstPerson: demo over");
				break;
		}
	}
private:
	void Advance(bool done)
	{
		if (!done)
			return;
		Step++;
		m_StepSeconds = 0.0f;
	}

	// Turns the player towards a point and walks there, slowing down near it; true once it is there.
	bool WalkTo(FirstPersonPlayer& player, const glm::vec3& target)
	{
		const glm::vec3 position = player.GetEntity().GetTransform().GetWorldPosition();
		const glm::vec2 offset(target.x - position.x, target.z - position.z);
		const float distance = glm::length(offset);
		if (distance < 0.08f)
		{
			player.SetDemoInput(glm::vec2(0.0f), false);
			return true;
		}
		player.Yaw = glm::degrees(std::atan2(-offset.x, -offset.y));
		player.Pitch = 0.0f;
		player.SetDemoInput(glm::vec2(0.0f, std::clamp(distance / 0.8f, 0.15f, 1.0f)), false);
		return false;
	}

	// Looks at an entity's position from where the player stands, and uses it once the view has been on it a moment.
	bool LookAndUse(FirstPersonPlayer& player, Entity target)
	{
		const glm::vec3 eye = player.Camera.IsValid() ? player.Camera.GetTransform().GetWorldPosition() : player.GetEntity().GetTransform().GetWorldPosition();
		const glm::vec3 direction = target.GetTransform().GetWorldPosition() - eye;
		const float flat = glm::length(glm::vec2(direction.x, direction.z));
		player.Yaw = glm::degrees(std::atan2(-direction.x, -direction.z));
		player.Pitch = glm::degrees(std::atan2(direction.y, flat));
		const bool use = m_StepSeconds > 0.5f;
		player.SetDemoInput(glm::vec2(0.0f), use);
		return use;
	}

	void End(const char* message)
	{
		m_Ending = true;
		FirstPerson::SetDemo(false);
		Log::Info(message);
		if (!MainMenuScene || !Game::LoadScene(MainMenuScene))
			Game::ReloadScene();
	}

	float m_Seconds = 0.0f;
	float m_StepSeconds = 0.0f;
	bool m_Ending = false;
};

ST_SCRIPT_CLASS(DemoTour)
{
	ST_SCRIPT_FIELD(Player);
	ST_SCRIPT_FIELD(Lever);
	ST_SCRIPT_FIELD(LeverAim);
	ST_SCRIPT_FIELD(Door);
	ST_SCRIPT_FIELD(LeverStation);
	ST_SCRIPT_FIELD(DoorStation);
	ST_SCRIPT_FIELD(Inside);
	ST_SCRIPT_FIELD(StepTimeout);
	ST_SCRIPT_FIELD(EndSeconds);
	ST_SCRIPT_FIELD(MainMenuScene);
	ST_SCRIPT_FIELD(Step);
}
