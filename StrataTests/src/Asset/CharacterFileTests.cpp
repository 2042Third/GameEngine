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
		int Frames = 0; // At 30 a second
	};

	// The arm with clips that swing its elbow once around, keyed 30 times a second; `rate` other than 30: as a scene of Blender with
	// that frame rate exports them, keyed on its whole frames up to the last one within the clip.
	nlohmann::json MakeLoops(const std::vector<Loop>& loops, int rate)
	{
		nlohmann::json document = Tests::CreateSkinnedArmDocument({ .Animations = false });
		document["asset"]["generator"] = c_Blender;
		document["animations"] = nlohmann::json::array();
		for (const Loop& loop : loops)
		{
			const auto getAngle = [&loop](int frame) { return 0.6f * std::sin(6.2831853f * static_cast<float>(frame % loop.Frames) / static_cast<float>(loop.Frames)); };
			std::vector<float> times;
			std::vector<float> rotations;
			for (int key = 0; key * 30 <= loop.Frames * rate; key++)
			{
				times.push_back(static_cast<float>(key) / static_cast<float>(rate));
				const int before = key * 30 / rate;
				const float between = static_cast<float>(key * 30 % rate) / static_cast<float>(rate);
				const float angle = between > 0.0f ? glm::mix(getAngle(before), getAngle(before + 1), between) : getAngle(before);
				const glm::quat rotation = glm::angleAxis(angle, glm::vec3(0.0f, 0.0f, 1.0f));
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
