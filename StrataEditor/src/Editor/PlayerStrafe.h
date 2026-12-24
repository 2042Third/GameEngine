#pragma once

#include <Strata/Asset/AssetTypes.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;

	// What a game's player lacks to move to the side and back without turning, which clips that step there need to show: a script
	// that turns the character by something else than its way, here while the action Aim is held (script.strafe). A copy of the
	// Third-Person sample made before it strafed takes the sample's player of today when nobody changed its own
	// (script.updatePlayer); every other script gets lines to paste.
	struct PlayerStrafe
	{
		std::string File;  // The script that turns the character, relative to the project ('/' separators); empty: none was found
		std::string Class;
		uint32_t Line = 1; // Where it does
		bool Strafes = false;      // Its scripts read the action already
		bool CanUpdate = false;    // The script is a released sample's, unchanged, and the newer one is at hand
		bool HasAimAction = false; // The project has the action
		bool HasAimMap = false;    // And its map
		std::string AimControls;   // What the player holds for it: "Mouse/Right, Gamepad/LeftTrigger+"

		static constexpr const char* c_AimMap = "Gameplay";
		static constexpr const char* c_AimAction = "Gameplay/Aim";
		// For the end of OnUpdate of any script on the character's entity. The API test module compiles them (StrataTests/Scripts/API).
		static constexpr std::string_view c_Lines =
			"\t// While Aim is held the character faces where the camera looks, so it steps to the side and back.\n"
			"\tif (Strata::Input::IsActionDown(\"Gameplay/Aim\"))\n"
			"\t{\n"
			"\t\tconst glm::vec3 view = Strata::Scene::GetPrimaryCamera().GetTransform().GetForward();\n"
			"\t\tGetTransform().SetWorldRotation(glm::angleAxis(glm::atan(-view.x, -view.z), glm::vec3(0.0f, 1.0f, 0.0f)));\n"
			"\t}\n";

		// Reads the project's script directory. `controller`: the graph the character plays; the scripts are looked for on it and
		// what is above it in the edited scene. Null, or a character without scripts: the script of the sample's player, if the
		// project has it.
		static PlayerStrafe Find(const EditorContext& context, AssetHandle controller);
		// Replaces an unchanged player script of the sample by today's and adds the action Aim, in one undo step; the files that
		// were there also go to the trash.
		static bool Update(EditorContext& context, std::string* outError);
		// The controls the editor gives the action when it adds it.
		static std::vector<std::string> GetAimControls() { return { "Mouse/Right", "Gamepad/LeftTrigger+" }; }
	};

}
