#include <doctest/doctest.h>

#include "Strata/Asset/ModelClipFiles.h"
#include "TestHelpers.h"

#include <algorithm>
#include <string>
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
		newer[4] = 2;
		CHECK_FALSE(ModelClipFile::Deserialize(newer, &error));
		CHECK(error.find("newer version") != std::string::npos);
		CHECK(GetModelClipFilePath("Models/Robot.glb") == std::filesystem::path("Models/Robot.glb.stkeys"));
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
		const std::vector<uint8_t> bytes = CreateFile().Serialize();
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
