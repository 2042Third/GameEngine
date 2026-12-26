#include <doctest/doctest.h>

#include "Animation/RobotGaitKeys.h"
#include "Animation/SkinnedGltf.h"
#include "Asset/PartsGltf.h"
#include "TestHelpers.h"

#include <Strata/Asset/GltfImporter.h>
#include <Strata/Core/FileSystem.h>

#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

// What an import says about a character that went through a new scene of Blender: its clips cut to the scene's frames
// (ResampledClipCheck) and the cube every such scene starts with.

using namespace Strata;

namespace
{

	constexpr const char* c_Blender = "Khronos glTF Blender I/O v5.3.43";

	std::vector<std::string> ImportWarnings(const nlohmann::json& document, const nlohmann::json& settings = nlohmann::json::object())
	{
		const std::filesystem::path path = Tests::CreateTemporaryDirectory("CharacterFile") / "Arm.gltf";
		REQUIRE(FileSystem::WriteBytes(path, Tests::ToGltfBytes(document)));
		GltfImporter importer;
		ImportContext context;
		context.Handle = UUID(0xA11);
		context.SourcePath = path;
		context.AssetDirectory = path.parent_path();
		context.Settings = importer.GetDefaultSettings(path);
		context.Settings.update(settings);
		ImportResult result;
		std::string error;
		REQUIRE_MESSAGE(importer.Import(context, result, &error), error);
		return result.Warnings;
	}

	bool Mentions(const std::vector<std::string>& warnings, const std::string& text)
	{
		return std::any_of(warnings.begin(), warnings.end(), [&text](const std::string& warning) { return warning.find(text) != std::string::npos; });
	}

	struct Loop
	{
		std::string Name;
		int Frames = 0;        // At the rate it was made at
		float Drift = 0.0f;    // Radians by which it turns another way until its end
		bool Unclosed = false; // Without its last key, which repeats the first
	};

	// The arm with clips that swing its elbow once around, made at `source` frames a second; `rate` other than that: as a scene of
	// Blender with that frame rate exports them, keyed on its whole frames up to the last one within the clip.
	nlohmann::json MakeLoops(const std::vector<Loop>& loops, int rate, int source = 30)
	{
		nlohmann::json document = Tests::CreateSkinnedArmDocument({ .Animations = false });
		document["asset"]["generator"] = c_Blender;
		document["animations"] = nlohmann::json::array();
		for (const Loop& loop : loops)
		{
			const auto getAngle = [&loop](int frame) { return 0.6f * std::sin(6.2831853f * static_cast<float>(frame % loop.Frames) / static_cast<float>(loop.Frames)); };
			std::vector<float> times;
			std::vector<float> rotations;
			const int end = loop.Frames * rate - (loop.Unclosed ? source : 0);
			for (int key = 0; key * source <= end; key++)
			{
				times.push_back(static_cast<float>(key) / static_cast<float>(rate));
				const int before = key * source / rate;
				const float between = static_cast<float>(key * source % rate) / static_cast<float>(rate);
				const float angle = between > 0.0f ? glm::mix(getAngle(before), getAngle(before + 1), between) : getAngle(before);
				const float drift = loop.Drift * static_cast<float>(key * source) / static_cast<float>(loop.Frames * rate);
				const glm::quat rotation = glm::angleAxis(drift, glm::vec3(1.0f, 0.0f, 0.0f)) * glm::angleAxis(angle, glm::vec3(0.0f, 0.0f, 1.0f));
				rotations.insert(rotations.end(), { rotation.x, rotation.y, rotation.z, rotation.w });
			}
			const size_t input = Tests::AddGltfAccessor(document, times, "SCALAR", 1);
			const size_t output = Tests::AddGltfAccessor(document, rotations, "VEC4", 4);
			document["animations"].push_back({ { "name", loop.Name }, { "samplers", { { { "input", input }, { "output", output }, { "interpolation", "LINEAR" } } } },
				{ "channels", { { { "sampler", 0 }, { "target", { { "node", 3 }, { "path", "rotation" } } } } } } });
		}
		return document;
	}

	// The knight's: 32, 24 and 38 frames are 25.6, 19.2 and 30.4 of 24 a second; 20 and 40 are whole ones.
	const std::vector<Loop> c_Loops = { { "Idle", 32 }, { "Run", 24 }, { "Walk", 38 }, { "Wave", 20 }, { "Cheer", 40 } };

	// Adds a mesh at the top of the file, without a skin.
	size_t AddMesh(nlohmann::json& document, const std::string& name)
	{
		nlohmann::json mesh = document["meshes"][0];
		mesh["name"] = name;
		mesh["primitives"][0]["attributes"].erase("JOINTS_0");
		mesh["primitives"][0]["attributes"].erase("WEIGHTS_0");
		document["meshes"].push_back(std::move(mesh));
		document["nodes"].push_back({ { "name", name }, { "mesh", document["meshes"].size() - 1 } });
		document["scenes"][0]["nodes"].push_back(document["nodes"].size() - 1);
		return document["nodes"].size() - 1;
	}

}

TEST_SUITE("Asset.CharacterFile")
{
	TEST_CASE("Clips of 30 frames a second that Blender exported from a scene of 24 are told, with the way to fix them")
	{
		const std::vector<std::string> warnings = ImportWarnings(MakeLoops(c_Loops, 24));
		REQUIRE(warnings.size() == 1);
		INFO(warnings.front());
		// The one that hitches most first: a fast one that lacks much of its last frame.
		CHECK(warnings.front().find("The clips 'Walk', 'Run' and 'Idle' end a part of a frame early") != std::string::npos);
		CHECK(warnings.front().find("made at 30 frames a second, and Blender cut them to the 24 of its scene") != std::string::npos);
		CHECK(warnings.front().find("set Frame Rate to 30") != std::string::npos);

		std::vector<Loop> many = c_Loops;
		many.push_back({ "Limp", 33 });
		many.push_back({ "Strafe", 36 });
		CHECK(Mentions(ImportWarnings(MakeLoops(many, 24)), " and 2 more end a part of a frame early"));
	}

	TEST_CASE("Clips cut to a scene of 25 frames a second, and clips of 24 in one of 30, are told with their rates")
	{
		const std::vector<std::string> pal = ImportWarnings(MakeLoops(c_Loops, 25));
		REQUIRE(pal.size() == 1);
		CHECK(pal.front().find("made at 30 frames a second, and Blender cut them to the 25 of its scene") != std::string::npos);
		// 33, 19 and 29 frames are 41.25, 23.75 and 36.25 of 30 a second.
		const std::vector<std::string> film = ImportWarnings(MakeLoops({ { "Idle", 33 }, { "Run", 19 }, { "Walk", 29 }, { "Wave", 16 } }, 30, 24));
		REQUIRE(film.size() == 1);
		CHECK(film.front().find("made at 24 frames a second, and Blender cut them to the 30 of its scene. In Blender set Frame Rate to 24") != std::string::npos);
	}

	TEST_CASE("Loops an artist left open are not told as cut: those without their last frame, nor those that end elsewhere")
	{
		// Two are cut. Without the repeated last key a loop lacks a whole frame, which no change of rate takes.
		std::vector<Loop> loops = { { "Idle", 32 }, { "Walk", 38 }, { "A", 25, 0.0f, true }, { "B", 30, 0.0f, true } };
		CHECK(Mentions(ImportWarnings(MakeLoops(loops, 24)), "'Walk' and 'Idle' end a part of a frame early"));
		loops.push_back({ "C", 35, 0.0f, true });
		CHECK(ImportWarnings(MakeLoops(loops, 24)).empty()); // Most of the open ones are the artist's

		CHECK(ImportWarnings(MakeLoops({ { "Idle", 32, 0.25f }, { "Run", 24, 0.25f }, { "Walk", 38, 0.25f } }, 24)).empty());
	}

	TEST_CASE("Clips that close are not told as cut, nor what another program wrote, nor one alone")
	{
		CHECK(ImportWarnings(MakeLoops(c_Loops, 30)).empty());
		// Made at 24: they close wherever they end.
		nlohmann::json made = MakeLoops({ { "Idle", 40 }, { "Run", 24 }, { "Walk", 20 } }, 24);
		CHECK(ImportWarnings(made).empty());

		nlohmann::json other = MakeLoops(c_Loops, 24);
		other["asset"]["generator"] = "FBX2glTF";
		CHECK(ImportWarnings(other).empty());
		CHECK(ImportWarnings(MakeLoops({ { "Idle", 32 }, { "Wave", 20 } }, 24)).empty());

		// One that closes at a length a cut would have spoiled: the others are the artist's.
		nlohmann::json mixed = MakeLoops(c_Loops, 24);
		const nlohmann::json whole = MakeLoops({ { "Turn", 24 } }, 30); // 24 frames
		nlohmann::json turn = whole["animations"][0];
		std::vector<float> times;
		std::vector<float> rotations;
		for (int key = 0; key <= 25; key++)
		{
			times.push_back(static_cast<float>(key) / 24.0f);
			const glm::quat rotation = glm::angleAxis(0.6f * std::sin(6.2831853f * static_cast<float>(key % 25) / 25.0f), glm::vec3(0.0f, 0.0f, 1.0f));
			rotations.insert(rotations.end(), { rotation.x, rotation.y, rotation.z, rotation.w });
		}
		turn["samplers"][0]["input"] = Tests::AddGltfAccessor(mixed, times, "SCALAR", 1);
		turn["samplers"][0]["output"] = Tests::AddGltfAccessor(mixed, rotations, "VEC4", 4);
		mixed["animations"].push_back(std::move(turn));
		CHECK(ImportWarnings(mixed).empty());
	}

	TEST_CASE("A mesh beside the armature that is no part of the character is told, with the way to leave it out")
	{
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		document["asset"]["generator"] = c_Blender;
		CHECK(ImportWarnings(document).empty());
		AddMesh(document, "Cube");
		const std::vector<std::string> warnings = ImportWarnings(document);
		REQUIRE(warnings.size() == 1);
		INFO(warnings.front());
		CHECK(warnings.front().find("'Cube' is a mesh beside the armature") != std::string::npos);
		CHECK(warnings.front().find("the cube a new scene in Blender starts with") != std::string::npos);
		CHECK(warnings.front().find("Exclude Nodes") != std::string::npos);
		CHECK(ImportWarnings(document, { { "ExcludeNodes", "Cube" } }).empty());

		AddMesh(document, "Lamp");
		CHECK(Mentions(ImportWarnings(document), "'Lamp' is a mesh beside the armature and no part of the character, but comes into every scene with it. Delete"));
		// Many of them are a scene somebody put a character into.
		AddMesh(document, "Floor");
		AddMesh(document, "Wall");
		CHECK(ImportWarnings(document).empty());
	}

	TEST_CASE("A stray mesh without a name is told by the name that leaves it out")
	{
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		const size_t cube = AddMesh(document, "Cube");
		document["nodes"][cube].erase("name");
		const std::string name = "Node" + std::to_string(cube);
		CHECK(Mentions(ImportWarnings(document), "'" + name + "' is a mesh beside the armature"));
		CHECK(ImportWarnings(document, { { "ExcludeNodes", name } }).empty());
	}

	TEST_CASE("What a character holds, what a clip moves and a model without a skin are no stray meshes")
	{
		// Held: the hand's child.
		nlohmann::json held = Tests::CreateSkinnedArmDocument();
		const size_t sword = AddMesh(held, "Sword");
		held["scenes"][0]["nodes"].erase(held["scenes"][0]["nodes"].size() - 1);
		held["nodes"][4]["children"] = { sword };
		CHECK(ImportWarnings(held).empty());

		nlohmann::json moved = Tests::CreateSkinnedArmDocument();
		moved["animations"][0]["channels"][0]["target"]["node"] = AddMesh(moved, "Hat");
		CHECK_FALSE(Mentions(ImportWarnings(moved), "beside the armature"));

		// The armature below a mesh.
		nlohmann::json below = Tests::CreateSkinnedArmDocument();
		const size_t stand = AddMesh(below, "Stand");
		below["nodes"][stand]["children"] = { 1 };
		below["scenes"][0]["nodes"] = { 0, stand };
		CHECK_FALSE(Mentions(ImportWarnings(below), "beside the armature"));

		CHECK(ImportWarnings(Tests::CreatePartsDocument()).empty());
	}
}
