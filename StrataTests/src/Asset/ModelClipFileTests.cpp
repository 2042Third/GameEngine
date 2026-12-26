#include <doctest/doctest.h>

#include "Strata/Asset/GltfImporter.h"
#include "Strata/Asset/ModelClipFiles.h"
#include "Strata/Core/Hash.h"
#include "Strata/Core/JsonUtils.h"
#include "TestHelpers.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;

namespace
{

	using Result = ModelClipFile::ActionResult;

	// The robot's clips, as its file names them.
	const std::vector<ModelOwnClip>& GetOwnClips()
	{
		static const std::vector<ModelOwnClip> s_Clips = { { "Idle", "Idle" }, { "Walking", "Walking" }, { "2", "Animation2" } };
		return s_Clips;
	}

	ModelClipFile::Action MakeAction(const std::string& name, const std::string& fingerprint, uint8_t keys = 0, const std::string& key = {})
	{
		ModelClipFile::Action action;
		action.Name = name;
		action.Key = key;
		action.Fingerprint = fingerprint;
		if (keys != 0)
			action.Keys = { keys, keys, keys };
		return action;
	}

	// The names of the clips the model has with the file.
	std::vector<std::string> GetNames(const ModelClipFile& file)
	{
		std::vector<std::string> names;
		for (const ModelClipFile::ListedClip& clip : file.List(GetOwnClips()))
			names.push_back(clip.Name);
		return names;
	}

	// A clip file around any list of clips, with the checksum a file written by hand or merged by a tool would carry. The format
	// is written out here, apart from ModelClipFile's own code.
	std::vector<uint8_t> Frame(const std::string& index, const std::vector<uint8_t>& keys = {}, uint32_t version = 1)
	{
		std::vector<uint8_t> bytes = { 'S', 'T', 'K', 'Y' };
		auto add = [&bytes](uint32_t value)
		{
			for (int shift = 0; shift < 32; shift += 8)
				bytes.push_back(static_cast<uint8_t>(value >> shift));
		};
		add(version);
		add(static_cast<uint32_t>(index.size()));
		add(Hash::CRC32C(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(index.data()), index.size())));
		bytes.insert(bytes.end(), index.begin(), index.end());
		bytes.insert(bytes.end(), keys.begin(), keys.end());
		return bytes;
	}

	nlohmann::json MakeEntry(const std::string& key, const std::string& origin = "Model")
	{
		return { { "Key", key }, { "Name", key }, { "Origin", origin } };
	}

	std::vector<ModelClipFile::ActionReport> Take(ModelClipFile& file, const std::vector<ModelClipFile::Action>& actions)
	{
		return file.TakeActions(actions, GetOwnClips());
	}

	ModelClipFile CreateFile()
	{
		ModelClipFile file;
		file.Blend = "Robot \xC3\xA4.blend";
		file.FrameRate = 24.0;
		Take(file, { MakeAction("Walking", "w1", 1), MakeAction("StrafeLeft", "s1", 2) });
		REQUIRE(file.AddMirror("StrafeLeft", "StrafeRight", GetOwnClips()) == "StrafeRight");
		REQUIRE(file.Rename("Idle", "Standing", GetOwnClips()));
		return file;
	}

	// With a draft of its walk and what mirrors it.
	ModelClipFile CreateFileWithDraft()
	{
		ModelClipFile file = CreateFile();
		REQUIRE(file.AddDraft("Walking", "SideStep", { .Turn = 90.0f, .Stride = 0.7f, .HipTurn = 10.0f }, GetOwnClips()) == "SideStep");
		REQUIRE(file.AddMirror("SideStep", "SideStepRight", GetOwnClips()) == "SideStepRight");
		return file;
	}

}

TEST_SUITE("Asset.ModelClipFile")
{
	TEST_CASE("A clip file reads back what it stored and names what is damaged")
	{
		const ModelClipFile file = CreateFile();
		const std::vector<uint8_t> bytes = file.Serialize();
		std::string error;
		std::vector<std::string> damaged;
		const std::optional<ModelClipFile> loaded = ModelClipFile::Deserialize(bytes, &error, &damaged);
		REQUIRE_MESSAGE(loaded, error);
		CHECK(*loaded == file);
		CHECK(damaged.empty());
		CHECK(ModelClipFile::Deserialize(ModelClipFile().Serialize()) == ModelClipFile());

		// The last byte belongs to StrafeLeft's keys: only that clip loses them.
		std::vector<uint8_t> broken = bytes;
		broken.back() ^= 0xFF;
		const std::optional<ModelClipFile> partial = ModelClipFile::Deserialize(broken, &error, &damaged);
		REQUIRE(partial);
		CHECK(damaged == std::vector<std::string> { "StrafeLeft" });
		CHECK(partial->Find("StrafeLeft")->Keys.empty());
		CHECK(partial->Find("Walking")->Keys == file.Find("Walking")->Keys);

		// A newer format is refused by name, not read wrongly.
		std::vector<uint8_t> newer = bytes;
		newer[4] = 3;
		CHECK_FALSE(ModelClipFile::Deserialize(newer, &error));
		CHECK(error.find("newer version") != std::string::npos);
		CHECK(GetModelClipFilePath("Models/Robot.glb") == std::filesystem::path("Models/Robot.glb.stkeys"));
	}

	TEST_CASE("A clip file names a Blender file by a relative path and nothing else")
	{
		for (const char* link : { "Robot.blend", "Work/Robot.blend", "../../Art/Robot v2.blend", "Robot \xC3\xA4.BLEND", "a/.b/Robot.blend" })
			CHECK_MESSAGE(ModelClipFile::IsLink(link), link);
		CHECK_FALSE(ModelClipFile::IsLink("Robot\xC3.blend"));
		const std::string tooLong = std::string(ModelClipFile::c_MaxLinkLength, 'a') + ".blend";
		for (const std::string& wrong : { std::string(), std::string("/Art/Robot.blend"), std::string("C:/Art/Robot.blend"), std::string("C:Robot.blend"),
			std::string("//host/share/Robot.blend"), std::string("\\\\host\\share\\Robot.blend"), std::string("..\\Robot.blend"), std::string("Run.bat"),
			std::string("Robot.blend/Run.bat"), std::string(".blend"), std::string("Work/.blend"), std::string("Work/"), std::string("Robot.blend "),
			std::string("https://host/Robot.blend"), std::string("Robot\n.blend"), std::string("NUL.blend"), std::string("com1.blend"),
			std::string("Work/CON/Robot.blend"), std::string("Work/aux .x.blend"), tooLong })
		{
			CAPTURE(wrong);
			CHECK_FALSE(ModelClipFile::IsLink(wrong));
			ModelClipFile file;
			file.Blend = wrong;
			file.FrameRate = 24.0;
			const std::optional<ModelClipFile> read = ModelClipFile::Deserialize(file.Serialize());
			REQUIRE(read);
			CHECK(read->Blend.empty());
			CHECK(read->FrameRate == 24.0);
			// Nor from an import's record, which lies in the project's folder.
			CHECK(GltfImporter::FindBlend({ { "CompanionDetails", { { "Blend", wrong } } } }).empty());
			CHECK(ModelClipFile::ResolveLink(wrong, "Games/Hero/Models").empty());
		}
		CHECK(GltfImporter::FindBlend({ { "CompanionDetails", { { "Blend", "Work/Robot.blend" } } } }) == "Work/Robot.blend");
	}

	TEST_CASE("A link to a Blender file leads up to a folder it shares with the model, never to the top of the drive")
	{
#if defined(ST_PLATFORM_WINDOWS)
		const std::filesystem::path root = "C:/";
#else
		const std::filesystem::path root = "/";
#endif
		const std::filesystem::path models = root / "Games" / "Hero" / "Models";
		CHECK(ModelClipFile::ResolveLink("Robot.blend", models) == (models / "Robot.blend").lexically_normal());
		CHECK(ModelClipFile::ResolveLink("../../Art/Robot.blend", models) == (root / "Games/Art/Robot.blend").lexically_normal());
		CHECK(ModelClipFile::ResolveLink("../../Art/Robot.blend", models / "") == (root / "Games/Art/Robot.blend").lexically_normal());
		CHECK(ModelClipFile::ResolveLink("a/../../Robot.blend", models) == (root / "Games/Hero/Robot.blend").lexically_normal());
		CHECK(ModelClipFile::ResolveLink("Robot.blend", root) == (root / "Robot.blend").lexically_normal());
		// Where some systems mount any machine that is named.
		for (const char* link : { "../../../net/host/Robot.blend", "../../../../../../net/host/Robot.blend", "x/../../../../net/host/Robot.blend", "../../../Robot.blend" })
			CHECK_MESSAGE(ModelClipFile::ResolveLink(link, models).empty(), link);
#if defined(ST_PLATFORM_WINDOWS)
		CHECK(ModelClipFile::ResolveLink("../../other/Robot.blend", "//host/share/Models").empty());
#endif
	}

	TEST_CASE("A new clip's key is found before anything is made, and a declined version is not taken")
	{
		ModelClipFile file = CreateFile();
		const ModelClipFile before = file;
		std::string error;
		CHECK(file.FindKeyForNewClip("  Crouch ", GetOwnClips()) == "Crouch");
		// The name went to another clip; the key stays with the one that had it first.
		CHECK(file.FindKeyForNewClip("Idle", GetOwnClips()) != "Idle");
		CHECK_FALSE(file.FindKeyForNewClip("Idle", GetOwnClips()).empty());
		CHECK(file.FindKeyForNewClip("strafeleft", GetOwnClips(), &error).empty());
		CHECK_FALSE(error.empty());
		CHECK(file.FindKeyForNewClip("   ", GetOwnClips(), &error).empty());
		CHECK(file == before);

		// The model's own clip, one from Blender, and one the model does not have.
		file.Decline("Idle", "Idle", "i1", GetOwnClips());
		file.Decline("StrafeLeft", "StrafeLeft", "s2", GetOwnClips());
		file.Decline("Jump", "Jump", "j1", GetOwnClips());
		CHECK(GetNames(file) == GetNames(before));
		const std::vector<ModelClipFile::Action> actions = { MakeAction("Idle", "i1", 5), MakeAction("StrafeLeft", "s2", 5), MakeAction("Walking", "w1", 1), MakeAction("Jump", "j1", 5) };
		for (const ModelClipFile::ActionReport& report : Take(file, actions))
			CHECK_MESSAGE(report.Result == (report.Key == "Walking" ? Result::Unchanged : Result::Declined), report.Key);
		CHECK(GetNames(file) == GetNames(before));
		CHECK(file.Find("StrafeLeft")->Keys == before.Find("StrafeLeft")->Keys);
		// Changed again they are welcome.
		for (const ModelClipFile::ActionReport& report : Take(file, { MakeAction("Idle", "i2", 6), MakeAction("StrafeLeft", "s3", 6), MakeAction("Walking", "w1", 1), MakeAction("Jump", "j2", 6) }))
			CHECK_MESSAGE(report.Result == (report.Key == "Walking" ? Result::Unchanged : report.Key == "Jump" ? Result::Added : Result::Changed), report.Key);
		CHECK(file.Find("StrafeLeft")->Keys == std::vector<uint8_t> { 6, 6, 6 });
	}

	TEST_CASE("A list of clips with a right checksum and wrong contents is refused with what is wrong")
	{
		const std::string unreadable = "its list of clips cannot be read";
		const std::string lacking = "a clip in it lacks its key, name or origin";
		nlohmann::json tooMany = nlohmann::json::array();
		for (size_t index = 0; index <= ModelClipFile::c_MaxClips; index++)
			tooMany.push_back(MakeEntry(std::to_string(index)));
		nlohmann::json noKey = MakeEntry("A");
		noKey.erase("Key");
		nlohmann::json noName = MakeEntry("A");
		noName["Name"] = 5;
		nlohmann::json noOrigin = MakeEntry("A");
		noOrigin.erase("Origin");
		nlohmann::json longName = MakeEntry("A");
		longName["Action"] = std::string(ModelClipFile::c_MaxNameLength + 1, 'x');
		nlohmann::json draft = MakeEntry("A", "Draft");
		draft["DraftOf"] = "Walking";
		draft["Draft"] = { { "Turn", 90.0f }, { "Stride", 40.0f } };
		const auto list = [](nlohmann::json clips) { return JsonUtils::Dump({ { "Clips", std::move(clips) } }); };
		const std::vector<std::pair<std::string, std::string>> cases = {
			{ "", unreadable }, { "{\"Clips\": [", unreadable }, { "[]", unreadable }, { "{}", unreadable }, { list(nlohmann::json::object()), unreadable },
			{ list(tooMany), unreadable }, { list({ 3 }), unreadable }, { list(nlohmann::json::array({ noKey })), lacking }, { list(nlohmann::json::array({ noName })), lacking },
			{ list(nlohmann::json::array({ noOrigin })), lacking }, { list(nlohmann::json::array({ MakeEntry("A", "Maya") })), lacking },
			{ list(nlohmann::json::array({ MakeEntry("A", "Mirror") })), lacking }, { list(nlohmann::json::array({ MakeEntry("A", "Draft") })), lacking },
			{ list(nlohmann::json::array({ draft })), "the draft 'A' has settings out of range" }, { list(nlohmann::json::array({ longName })), "a clip in it has a name that is too long" },
			{ list(nlohmann::json::array({ MakeEntry("A"), MakeEntry("B"), MakeEntry("A") })), "it holds the clip 'A' twice" } };
		for (const auto& [index, message] : cases)
		{
			CAPTURE(index.substr(0, 200));
			std::string error;
			CHECK_FALSE(ModelClipFile::Deserialize(Frame(index), &error));
			CHECK(error == message);
		}
	}

	TEST_CASE("Keys that do not lie in the file are damaged, and unknown fields and odd frame rates do no harm")
	{
		const std::vector<uint8_t> keys = { 1, 2, 3, 4 };
		const uint32_t checksum = Hash::CRC32C(keys);
		const auto load = [&](const nlohmann::json& stored, std::vector<std::string>& damaged)
		{
			nlohmann::json entry = MakeEntry("A", "Blender");
			entry["Keys"] = stored;
			std::string error;
			std::optional<ModelClipFile> file = ModelClipFile::Deserialize(Frame(JsonUtils::Dump({ { "Clips", nlohmann::json::array({ entry }) } }), keys), &error, &damaged);
			REQUIRE_MESSAGE(file, error);
			REQUIRE(file->Clips.size() == 1);
			return file->Clips[0].Keys;
		};
		std::vector<std::string> damaged;
		CHECK(load({ { "Offset", 0 }, { "Size", 4 }, { "Checksum", checksum } }, damaged) == keys);
		CHECK(damaged.empty());
		// Offset and size near 2^64 add up to something small.
		for (const nlohmann::json& stored : { nlohmann::json(7), nlohmann::json::object(), nlohmann::json { { "Offset", 0 }, { "Size", 5 }, { "Checksum", checksum } },
			nlohmann::json { { "Offset", 5 }, { "Size", 1 }, { "Checksum", checksum } }, nlohmann::json { { "Offset", 4 }, { "Size", 0 }, { "Checksum", 0 } },
			nlohmann::json { { "Offset", UINT64_MAX - 1 }, { "Size", 4 }, { "Checksum", checksum } }, nlohmann::json { { "Offset", 2 }, { "Size", UINT64_MAX }, { "Checksum", checksum } },
			nlohmann::json { { "Offset", -1 }, { "Size", 4 }, { "Checksum", checksum } }, nlohmann::json { { "Offset", 0 }, { "Size", 4 }, { "Checksum", checksum + 1 } } })
		{
			CAPTURE(stored.dump());
			damaged.clear();
			CHECK(load(stored, damaged).empty());
			CHECK(damaged == std::vector<std::string> { "A" });
		}

		nlohmann::json entry = MakeEntry("A");
		entry["Later"] = { 1, 2 };
		for (const nlohmann::json& rate : { nlohmann::json(-24), nlohmann::json("fast"), nlohmann::json(nullptr) })
		{
			CAPTURE(rate.dump());
			const std::optional<ModelClipFile> file = ModelClipFile::Deserialize(Frame(JsonUtils::Dump({ { "Clips", nlohmann::json::array({ entry }) }, { "FrameRate", rate }, { "New", true } })));
			REQUIRE(file);
			CHECK(file->FrameRate == 0.0);
			CHECK(file->Find("A"));
		}
	}

	TEST_CASE("Actions replace and add clips, and what is gone from Blender stays")
	{
		ModelClipFile file;
		// Listed without keys, nothing changes: the file has nothing to say.
		std::vector<ModelClipFile::ActionReport> report = Take(file, { MakeAction("Idle", "i0"), MakeAction("Walking", "w0") });
		REQUIRE(report.size() == 2);
		CHECK(report[0].Result == Result::Unchanged);
		CHECK(file.Clips.empty());

		report = Take(file, { MakeAction("Idle", "i0"), MakeAction("Walking", "w1", 1), MakeAction("StrafeLeft", "s1", 2) });
		CHECK(report[0].Result == Result::Unchanged);
		CHECK(report[1].Result == Result::Changed);
		CHECK(report[1].Key == "Walking");
		CHECK(report[2].Result == Result::Added);
		CHECK(report[2].Key == "StrafeLeft");
		CHECK(GetNames(file) == std::vector<std::string> { "Idle", "Walking", "Animation2", "StrafeLeft" });
		CHECK(file.Find("Walking")->Keys == std::vector<uint8_t> { 1, 1, 1 });

		// The same version again changes nothing; the action that is gone is reported and its clip kept.
		const ModelClipFile before = file;
		report = Take(file, { MakeAction("Walking", "w1", 1) });
		REQUIRE(report.size() == 2);
		CHECK(report[0].Result == Result::Unchanged);
		CHECK(report[1].Result == Result::Missing);
		CHECK(report[1].Key == "StrafeLeft");
		CHECK(file == before);
	}

	TEST_CASE("Renames in Blender follow the action, and names given in Strata stay")
	{
		ModelClipFile file = CreateFile();
		// Renamed, and renamed and edited, in one save: the keys they carry say which clips they are.
		std::vector<ModelClipFile::ActionReport> report = Take(file, { MakeAction("Stride", "w1", 0, "Walking"), MakeAction("SideStep", "s2", 5, "StrafeLeft") });
		REQUIRE(report.size() == 2);
		CHECK(report[0].Key == "Walking");
		CHECK(report[0].Result == Result::Unchanged);
		CHECK(report[0].RenamedFrom == "Walking");
		CHECK(report[0].Name == "Stride");
		CHECK(report[1].Key == "StrafeLeft");
		CHECK(report[1].Result == Result::Changed);
		CHECK(report[1].Name == "SideStep");
		CHECK(file.Find("StrafeLeft")->Keys == std::vector<uint8_t> { 5, 5, 5 });

		// Without keys on the actions, the same version under another name is a rename too.
		report = Take(file, { MakeAction("LongStride", "w1", 1), MakeAction("SideStep", "s2") });
		CHECK(report[0].Key == "Walking");
		CHECK(report[0].RenamedFrom == "Stride");

		// A name given in Strata leaves the action's alone, and a later rename in Blender does not take it away.
		REQUIRE(file.Rename("Walking", "Walk Forward", GetOwnClips()));
		CHECK(file.Find("Walking")->Action == "LongStride");
		report = Take(file, { MakeAction("Walk.fast", "w3", 7, "Walking") });
		CHECK(report[0].Name == "Walk Forward");
		CHECK(report[0].RenamedFrom.empty());
		CHECK(report[0].Result == Result::Changed);

		// So does an own clip that was renamed before Blender knew it.
		report = Take(file, { MakeAction("Idle", "i1", 9) });
		CHECK(report[0].Key == "Idle");
		CHECK(report[0].Name == "Standing");
	}

	TEST_CASE("A copied action is a new clip, whichever comes first")
	{
		ModelClipFile file = CreateFile();
		const std::vector<ModelClipFile::Action> actions = { MakeAction("Walking.001", "w1", 1, "Walking"), MakeAction("Walking", "w1", 0, "Walking") };
		std::vector<ModelClipFile::ActionReport> report = Take(file, actions);
		CHECK(report[0].Key == "Walking.001");
		CHECK(report[0].Result == Result::Added);
		CHECK(report[1].Key == "Walking");
		// The copy still carries its source's key in the next save, and is known by its name.
		report = Take(file, { MakeAction("Walking.001", "c2", 4, "Walking"), MakeAction("Walking", "w1", 0, "Walking") });
		CHECK(report[0].Key == "Walking.001");
		CHECK(report[0].Result == Result::Changed);
		CHECK(report[1].Result == Result::Unchanged);

		// A new clip never takes the key or the name of one there is.
		report = Take(file, { MakeAction("Standing", "n1", 3) });
		CHECK(report[0].Key == "Standing");
		CHECK(report[0].Name == "Standing 2");
	}

	TEST_CASE("A removed clip stays away until its action changes again")
	{
		ModelClipFile file = CreateFile();
		std::string error;
		// What a mirror follows, the model's own clips and unknown ones stay.
		CHECK_FALSE(file.Remove("StrafeLeft", GetOwnClips(), &error));
		CHECK(error.find("StrafeRight") != std::string::npos);
		CHECK_FALSE(file.Remove("Idle", GetOwnClips(), &error));
		CHECK(error.find("own file") != std::string::npos);
		CHECK_FALSE(file.Remove("2", GetOwnClips(), &error));
		CHECK_FALSE(file.Remove("Nothing", GetOwnClips(), &error));
		CHECK(error.find("no clip") != std::string::npos);

		REQUIRE(file.Remove("StrafeRight", GetOwnClips()));
		CHECK_FALSE(file.Find("StrafeRight"));
		REQUIRE(file.Remove("StrafeLeft", GetOwnClips()));
		REQUIRE(file.Remove("Walking", GetOwnClips()));
		CHECK(GetNames(file) == std::vector<std::string> { "Standing", "Walking", "Animation2" });
		CHECK_FALSE(file.Remove("StrafeLeft", GetOwnClips(), &error));
		CHECK_FALSE(file.Rename("StrafeLeft", "Other", GetOwnClips(), &error));
		// It is remembered across sessions.
		REQUIRE(ModelClipFile::Deserialize(file.Serialize()) == file);

		std::vector<ModelClipFile::ActionReport> report = Take(file, { MakeAction("Walking", "w1", 1), MakeAction("StrafeLeft", "s1", 2) });
		CHECK(report[0].Result == Result::Declined);
		CHECK(report[1].Result == Result::Declined);
		CHECK(GetNames(file).size() == 3);
		report = Take(file, { MakeAction("Walking", "w2", 3), MakeAction("StrafeLeft", "s2", 4) });
		CHECK(report[0].Result == Result::Changed);
		CHECK(report[1].Result == Result::Added);
		CHECK(report[1].Key == "StrafeLeft");
		CHECK(GetNames(file).size() == 4);
	}

	TEST_CASE("Going back to an earlier version declines the present one")
	{
		ModelClipFile file = CreateFile();
		const ModelClip earlier = *file.Find("Walking");
		Take(file, { MakeAction("Walking", "w2", 8) });
		REQUIRE(file.GoBack(earlier));
		CHECK(file.Find("Walking")->Keys == earlier.Keys);
		CHECK(Take(file, { MakeAction("Walking", "w2", 8) })[0].Result == Result::Declined);
		CHECK(file.Find("Walking")->Keys == earlier.Keys);
		CHECK(Take(file, { MakeAction("Walking", "w3", 9) })[0].Result == Result::Changed);
		CHECK_FALSE(file.GoBack(*file.Find("Idle")));
	}

	TEST_CASE("A renamed action beside its copy keeps its clip, by the version the clip has")
	{
		// Duplicated, then the original renamed: both carry the clip's key and neither its name.
		ModelClipFile file = CreateFile();
		std::vector<ModelClipFile::ActionReport> report = Take(file, { MakeAction("StrafeLeft.001", "c1", 7, "StrafeLeft"), MakeAction("SideStep", "s1", 0, "StrafeLeft") });
		CHECK(report[0].Key == "StrafeLeft.001");
		CHECK(report[0].Result == Result::Added);
		CHECK(report[1].Key == "StrafeLeft");
		CHECK(report[1].Result == Result::Unchanged);
		CHECK(report[1].RenamedFrom == "StrafeLeft");
		CHECK(file.Find("StrafeLeft")->Keys == std::vector<uint8_t> { 2, 2, 2 });
	}

	TEST_CASE("A full file takes no more clips and keeps the ones it has")
	{
		ModelClipFile file;
		for (size_t index = 0; index < ModelClipFile::c_MaxClips; index++)
		{
			ModelClip& clip = file.Clips.emplace_back();
			clip.Key = clip.Name = clip.Action = "Clip " + std::to_string(index);
			clip.Origin = ModelClipOrigin::Blender;
			clip.Fingerprint = "f";
			clip.Keys = { 1 };
		}
		const ModelClipFile full = file;
		std::string error;
		CHECK_FALSE(file.Rename("Idle", "Standing", GetOwnClips(), &error));
		CHECK_FALSE(error.empty());
		error.clear();
		CHECK(file.AddMirror("Clip 1", "Mirrored", GetOwnClips(), &error).empty());
		CHECK_FALSE(error.empty());
		const std::vector<ModelClipFile::ActionReport> report = Take(file, { MakeAction("New", "n", 2), MakeAction("Clip 5", "g", 3) });
		CHECK(report[0].Key.empty());
		CHECK(report[1].Result == Result::Changed);
		CHECK(file.Clips.size() == ModelClipFile::c_MaxClips);
		CHECK(file.Find("Clip 6")->Keys == full.Find("Clip 6")->Keys);
		CHECK(ModelClipFile::Deserialize(file.Serialize()) == file);
	}

	TEST_CASE("Names lose the blanks around them and are one line that people can tell from the others")
	{
		ModelClipFile file;
		std::string error;
		REQUIRE(file.Rename("Idle", "  Standing still ", GetOwnClips()));
		CHECK(file.Find("Idle")->Name == "Standing still");
		CHECK_FALSE(file.Rename("Idle", " \t", GetOwnClips(), &error));
		for (const std::string& name : { std::string("Two\nlines"), std::string("Tab\tbed"), std::string("Zero\0", 5), std::string("Del\x7F") })
		{
			CHECK_FALSE(file.Rename("Idle", name, GetOwnClips(), &error));
			CHECK_MESSAGE(error.find("control characters") != std::string::npos, error);
		}
		CHECK_FALSE(file.Rename("Idle", "WALKING", GetOwnClips(), &error));
		CHECK_MESSAGE(error.find("named 'Walking'") != std::string::npos, error);
		// Its own name in other letters is no other clip's.
		REQUIRE(file.Rename("Walking", "walking", GetOwnClips()));
		CHECK(file.AddMirror("Walking", "standing STILL", GetOwnClips(), &error).empty());
		// An action's name becomes a clip's name the same way.
		CHECK(Take(file, { MakeAction(" Side\nstep ", "s", 1) })[0].Name == "Side step");
	}

	TEST_CASE("Names are checked, and an entry that says nothing is dropped")
	{
		ModelClipFile file;
		std::string error;
		CHECK_FALSE(file.Rename("Idle", "", GetOwnClips(), &error));
		CHECK_FALSE(file.Rename("Idle", "  ", GetOwnClips(), &error));
		CHECK_FALSE(file.Rename("Idle", std::string(ModelClipFile::c_MaxNameLength + 1, 'x'), GetOwnClips(), &error));
		CHECK_FALSE(file.Rename("Idle", "Walking", GetOwnClips(), &error));
		CHECK(error.find("already has") != std::string::npos);
		CHECK_FALSE(file.Rename("Idle", "\xFF", GetOwnClips(), &error));
		CHECK_FALSE(file.Rename("Gone", "New", GetOwnClips(), &error));
		CHECK(file.Clips.empty());
		REQUIRE(file.Rename("Idle", "Rest", GetOwnClips()));
		CHECK(file.Clips.size() == 1);
		REQUIRE(file.Rename("Idle", "Idle", GetOwnClips()));
		CHECK(file.Clips.empty());

		CHECK(file.AddMirror("Idle", "Walking", GetOwnClips(), &error).empty());
		CHECK(file.AddMirror("Gone", "New", GetOwnClips(), &error).empty());
		REQUIRE(file.AddMirror("Walking", "WalkMirrored", GetOwnClips()) == "WalkMirrored");
		CHECK(file.AddMirror("WalkMirrored", "Again", GetOwnClips(), &error).empty());
		// Edited in Blender, a mirrored clip follows its source no longer.
		CHECK(Take(file, { MakeAction("WalkMirrored", "m1", 6, "WalkMirrored") })[0].Result == Result::Changed);
		CHECK(file.Find("WalkMirrored")->Origin == ModelClipOrigin::Blender);
		CHECK(file.Find("WalkMirrored")->MirrorOf.empty());
	}

	TEST_CASE("A draft follows its walk, takes other settings and can be mirrored, until Blender's keys replace it")
	{
		ModelClipFile file = CreateFileWithDraft();
		// Older versions of Strata read a file without drafts, and say of one with them that it is newer.
		CHECK(CreateFile().Serialize()[4] == 1);
		const std::vector<uint8_t> bytes = file.Serialize();
		CHECK(bytes[4] == 2);
		CHECK(ModelClipFile::Deserialize(bytes) == file);
		CHECK(file.Find("SideStep")->GetSource() == "Walking");
		CHECK(file.Find("SideStepRight")->GetSource() == "SideStep");

		std::string error;
		CHECK(file.AddDraft("SideStep", "Again", {}, GetOwnClips(), &error).empty());
		CHECK(error == "'SideStep' is itself made from another clip: draft from 'Walking' instead");
		CHECK(file.AddDraft("StrafeRight", "Again", {}, GetOwnClips(), &error).empty());
		CHECK(file.AddDraft("Gone", "Again", {}, GetOwnClips(), &error).empty());
		CHECK(file.AddDraft("Walking", "Idle Again", { .Stride = 9.0f }, GetOwnClips(), &error).empty());
		CHECK(file.AddDraft("Walking", "standing", {}, GetOwnClips(), &error).empty());
		CHECK(error == "The model already has a clip named 'Standing'");

		CHECK(file.SetDraft("SideStep", { .Turn = 90.0f, .Stride = 0.5f }));
		CHECK(file.Find("SideStep")->Draft.Stride == 0.5f);
		CHECK_FALSE(file.SetDraft("SideStep", { .Turn = 200.0f }, &error));
		CHECK_FALSE(file.SetDraft("Walking", {}, &error));
		CHECK(error == "The model has no draft 'Walking'");

		// Its source is the model's own walk, which stays when Blender's version of it goes.
		REQUIRE(file.Remove("Walking", GetOwnClips()));
		CHECK_FALSE(file.Remove("SideStep", GetOwnClips(), &error));
		CHECK(error == "'SideStepRight' is made from 'SideStep': remove it first");

		CHECK(Take(file, { MakeAction("SideStep", "d1", 6, "SideStep") })[0].Result == Result::Changed);
		const ModelClip& edited = *file.Find("SideStep");
		CHECK(edited.Origin == ModelClipOrigin::Blender);
		CHECK(edited.DraftOf.empty());
		CHECK(edited.Draft == ClipDraftSettings());
		CHECK(file.Find("SideStepRight")->GetSource() == "SideStep");
		REQUIRE(file.Remove("SideStepRight", GetOwnClips()));
		REQUIRE(file.Remove("SideStep", GetOwnClips()));
		CHECK(file.Serialize()[4] == 1);
	}

	TEST_CASE("Names and fingerprints longer than the file takes are cut the same way every time")
	{
		ModelClipFile file;
		const std::string name(5000, 'n');
		const std::string fingerprint(5000, 'f');
		CHECK(Take(file, { MakeAction(name, fingerprint, 1), MakeAction("", "e", 2) })[0].Result == Result::Added);
		REQUIRE(ModelClipFile::Deserialize(file.Serialize()) == file);
		const std::vector<ModelClipFile::ActionReport> report = Take(file, { MakeAction(name, fingerprint, 1), MakeAction("", "e", 2) });
		CHECK(report[0].Result == Result::Unchanged);
		CHECK(report[1].Result == Result::Unchanged);
		CHECK(file.Clips.size() == 2);

		// Repairing bytes that are no text makes them longer, and so does the number of a second clip with a long name. The keys
		// such clips got come back in the actions and still find them.
		ModelClipFile broken;
		std::vector<ModelClipFile::Action> actions = { MakeAction(std::string(1000, '\xFF'), std::string(1000, '\xFE'), 1), MakeAction(name, "a", 2), MakeAction(name, "b", 3) };
		Take(broken, actions);
		REQUIRE(broken.Clips.size() == 3);
		CHECK(ModelClipFile::Deserialize(broken.Serialize()) == broken);
		for (size_t index = 0; index < actions.size(); index++)
			actions[index].Key = broken.Clips[index].Key;
		for (const ModelClipFile::ActionReport& entry : Take(broken, actions))
			CHECK(entry.Result == Result::Unchanged);
		CHECK(broken.Clips.size() == 3);
		std::string error;
		REQUIRE_MESSAGE(broken.Rename(broken.Clips[1].Key, std::string(ModelClipFile::c_MaxNameLength, 'm'), {}, &error), error);
		CHECK(ModelClipFile::Deserialize(broken.Serialize()) == broken);
	}
}

TEST_SUITE("Asset.ModelClipFile.Sweep")
{
	TEST_CASE("Truncated, flipped and random clip files are refused, or load as valid ones")
	{
		const std::vector<uint8_t> bytes = CreateFileWithDraft().Serialize();
		auto check = [](const std::vector<uint8_t>& data)
		{
			std::string error;
			std::vector<std::string> damaged;
			const std::optional<ModelClipFile> file = ModelClipFile::Deserialize(data, &error, &damaged);
			if (!file)
			{
				CHECK_FALSE(error.empty());
				return;
			}
			const std::optional<ModelClipFile> again = ModelClipFile::Deserialize(file->Serialize());
			REQUIRE(again);
			CHECK(*again == *file);
		};
		for (const size_t length : Tests::SelectSweepOffsets(bytes.size(), { { 0, 32 } }, 0, 256))
			check(std::vector<uint8_t>(bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(length)));
		for (const size_t offset : Tests::SelectSweepOffsets(bytes.size(), { { 0, 32 } }, 0, 256))
		{
			for (const uint8_t flip : { uint8_t(0xFF), uint8_t(0x20), uint8_t(0x01) })
			{
				std::vector<uint8_t> flipped = bytes;
				flipped[offset] ^= flip;
				check(flipped);
			}
		}
		// The same flips in the list of clips with the checksum made again: what a tool that writes these files wrongly leaves.
		const size_t indexSize = bytes[8] | bytes[9] << 8 | bytes[10] << 16;
		const std::string index(bytes.begin() + 16, bytes.begin() + 16 + static_cast<ptrdiff_t>(indexSize));
		const std::vector<uint8_t> keys(bytes.begin() + 16 + static_cast<ptrdiff_t>(indexSize), bytes.end());
		REQUIRE(Frame(index, keys, bytes[4]) == bytes);
		for (const size_t offset : Tests::SelectSweepOffsets(index.size(), {}, 0, 256))
		{
			for (const uint8_t flip : { uint8_t(0xFF), uint8_t(0x20), uint8_t(0x01) })
			{
				std::string flipped = index;
				flipped[offset] = static_cast<char>(flipped[offset] ^ flip);
				check(Frame(flipped, keys, bytes[4]));
			}
			check(Frame(index.substr(0, offset), keys, bytes[4]));
		}
		uint32_t state = 0x5EED;
		for (uint32_t iteration = 0; iteration < Tests::SelectSweepIterations(200, 5000); iteration++)
		{
			std::vector<uint8_t> garbage(iteration % 97);
			for (uint8_t& value : garbage)
			{
				state = state * 1664525u + 1013904223u;
				value = static_cast<uint8_t>(state >> 24);
			}
			// Half of them start as clip files do.
			if (iteration % 2 == 0)
				std::copy_n(bytes.begin(), std::min<size_t>(garbage.size(), 8), garbage.begin());
			check(garbage);
		}
	}
}
