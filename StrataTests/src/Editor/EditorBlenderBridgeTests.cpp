#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/FakeBlender.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/Blender/BlenderBridge.h"
#include "Editor/Blender/BlenderBridgeParts.h"
#include "Editor/Blender/BlenderJob.h"
#include "Editor/Blender/BlenderLink.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "Editor/EditorPreferences.h"
#include "Editor/ModelClipEdit.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/Crypto.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Platform.h>
#include <Strata/Reflection/PropertyJson.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr const char* c_Arm = "Models/Arm.gltf";

	// An editor on the feature project, whose arm has the clips of its own file only, with the test executable as Blender.
	struct BridgeHarness
	{
		std::filesystem::path Directory = CreateTemporaryDirectory("BlenderBridge");
		ScopedEnvironmentVariable Fake { "STRATA_TEST_FAKE_BLENDER", "5.3.1" };
		ScopedEnvironmentVariable Session { "STRATA_SESSION_DIR", FileSystem::ToUTF8(Directory / "Session") };
		ScopedJobSystem Jobs { 2, 2 };
		Scope<EditorContext> Editor;
		EditorCommandRegistry Commands;
		std::filesystem::path ProjectFile;
		std::filesystem::path Clips; // The file beside the arm
		std::filesystem::path Blend; // The one Strata makes
		AssetHandle Model = UUID::Null();

		explicit BridgeHarness(bool hasBlender = true)
		{
			ProjectFile = CopyFeatureProject(Directory / "Project");
			const std::filesystem::path models = ProjectFile.parent_path() / "Assets" / "Models";
			Clips = models / "Arm.gltf.stkeys";
			Blend = models / "Arm.blend";
			REQUIRE(FileSystem::Remove(Clips));
			Open(hasBlender);
		}

		~BridgeHarness()
		{
			// What an open window leaves would keep the test's folder.
			CloseFakeWindow(GetFolder());
		}

		void Open(bool hasBlender = true, bool isFirstTime = false)
		{
			Editor.reset();
			if (isFirstTime)
				REQUIRE(FileSystem::Remove(ProjectFile.parent_path() / ".strata" / "Cache"));
			EditorContextSpecification specification;
			specification.WatchAssetFiles = false;
			specification.HotReloadScripts = false;
			specification.ImportInBackground = isFirstTime;
			specification.Blenders = MakeFakeBlenderMachine(hasBlender);
			Editor = CreateScope<EditorContext>(specification);
			Run("project.open", { { "path", FileSystem::ToUTF8(ProjectFile) } });
			REQUIRE(Wait([&]() { Model = Editor->GetAssetManager()->FindAssetByPath(c_Arm); return Model.IsValid(); }));
		}

		EditorAssetManager& GetAssets() { return *Editor->GetAssetManager(); }
		BlenderBridge& GetBridge() { return Editor->GetBlenderBridge(); }
		std::filesystem::path GetFolder() const { return BlenderWindow::GetFolder(ProjectFile.parent_path(), Model); }

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(*Editor, Commands, name, parameters);
		}

		EditorCommandResult Try(std::string_view name, const nlohmann::json& parameters)
		{
			return CompleteCommand(*Editor, Commands.Execute(*Editor, name, parameters));
		}

		bool Wait(const std::function<bool()>& condition)
		{
			return WaitUntil([&]() { Editor->Update(0.016f); return condition(); }, std::chrono::milliseconds(20000));
		}

		// Long enough for a change on disk to be seen, and until everything it set off is done.
		void Settle()
		{
			const auto start = std::chrono::steady_clock::now();
			CHECK(Wait([&]()
			{
				if (GetBridge().IsBusy() || Editor->HasSavesInFlight() || GetAssets().IsImportPending(Model))
					return false;
				return std::chrono::steady_clock::now() - start > std::chrono::milliseconds(1500);
			}));
		}

		// Ctrl+S in the window: the file, then the word that it was this window (strata_session.py). `opened`: the clips it showed.
		void Save(const std::function<void(FakeBlend& blend)>& change, const std::vector<std::string>& opened, const std::filesystem::path& file = {})
		{
			SaveInFakeWindow(GetFolder(), file.empty() ? Blend : file, change, opened);
		}

		// The file changes, and nobody says who did it: another Blender, version control.
		void SaveElsewhere(const std::function<void(FakeBlend& blend)>& change, const std::filesystem::path& file = {})
		{
			ChangeFakeBlend(file.empty() ? Blend : file, change);
		}

		ModelClipFile ReadClips() const
		{
			const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(Clips);
			return bytes ? ModelClipFile::Deserialize(*bytes).value_or(ModelClipFile()) : ModelClipFile();
		}

		// "Wave (Model), Swing (Blender)": the model's clips as the project has them.
		std::string ListClips()
		{
			std::string text;
			const std::optional<nlohmann::json> record = GetAssets().GetImportRecord(Model);
			for (AssetHandle subAsset : GetAssets().GetImportInfo(Model).SubAssets)
			{
				const std::optional<AssetMetadata> metadata = GetAssets().GetMetadata(subAsset);
				if (metadata && metadata->Type == AssetType::AnimationClip)
					text += (text.empty() ? "" : ", ") + metadata->Name + " (" + ModelClipOriginToString(GltfImporter::FindClipOrigin(*record, metadata->SubAssetKey)) + ")";
			}
			return text;
		}

		// A failed test says what the bridge had to say.
		bool WaitForVersion(const std::string& key, const FakeAction& version)
		{
			const bool arrived = Wait([&]() { return GetFingerprint(key) == version.Fingerprint; });
			if (!arrived)
				MESSAGE(Run("blender.status", { { "asset", c_Arm } })["model"].dump());
			return arrived;
		}

		std::string GetFingerprint(const std::string& key) const
		{
			const ModelClipFile file = ReadClips();
			const ModelClip* clip = file.Find(key);
			return clip ? clip->Fingerprint : std::string();
		}

		const BlenderNote* FindNote(const std::string& id)
		{
			for (const BlenderNote& note : GetBridge().GetNotes(*Editor, Model))
			{
				if (note.ID == id)
					return &note;
			}
			return nullptr;
		}

		// Presses a note's button.
		nlohmann::json Press(const std::string& id, const std::string& button)
		{
			const BlenderNote* note = FindNote(id);
			REQUIRE(note);
			const auto found = std::find_if(note->Buttons.begin(), note->Buttons.end(), [&button](const BlenderNote::Button& candidate) { return candidate.ID == button; });
			REQUIRE(found != note->Buttons.end());
			return Run(std::string(found->Command), nlohmann::json(found->Parameters));
		}

		std::vector<std::string> GetMessages()
		{
			std::vector<std::string> messages;
			for (const EditorNotification& notification : Editor->GetNotifications().GetActive())
				messages.push_back(notification.Message);
			return messages;
		}
	};

}

TEST_SUITE("Editor.BlenderBridge")
{
	TEST_CASE("What is known of a model's Blender file reads back, and damaged text leads nowhere")
	{
		BlenderLinkState state;
		state.Blend = "C:/Art/Robot \xC3\xA4.blend";
		state.Own = true;
		state.OtherRest = true;
		state.Sha256 = "ab12";
		state.Seen = { 123456789012ull, -5 };
		state.Baselines = { { { "Idle", "Idle", "i1" }, "Idle.glb" } };
		state.Same = { { "Walking", "Walking", "w1" } };
		state.Planned = { { "StrafeLeft", "StrafeLeft", "StrafeRight", "stepLeft" } };
		state.Uses = { { "StrafeLeft", "stepLeft" } };
		state.KeptRate = 30.0;
		state.WarnedAboutScript = true;
		state.Changed = true;
		state.ChangedInWindow = true;
		state.AskedRate = 29.97;
		state.Waiting = { { { "Jump", "Jump", "j1" }, "Jump", true, false, 0.0f }, { { "Idle", "Idle", "i2" }, "Idle", false, true, 0.5f } };
		state.WholeObject = { "Spin" };
		state.Missing = { "Walking" };
		state.Problem = "Blender ended by itself.";
		const nlohmann::json json = state.ToJson();
		CHECK(BlenderLinkState::FromJson(json) == state);
		REQUIRE(state.FindBaseline("Idle"));
		CHECK(state.FindBaseline("Idle")->File == "Idle.glb");
		CHECK_FALSE(state.FindBaseline("Walking"));

		// The project may come from someone else.
		for (const char* file : { "../Idle.glb", "..\\Idle.glb", "C:Idle.glb", "/Idle.glb", "" })
		{
			nlohmann::json changed = json;
			changed["Baselines"][0]["File"] = file;
			CHECK_MESSAGE(BlenderLinkState::FromJson(changed).Baselines.empty(), file);
		}
		// Every value of another type: what can be read stays, and nothing throws.
		for (const auto& [key, value] : json.items())
		{
			for (const nlohmann::json& wrong : { nlohmann::json(nullptr), nlohmann::json(-1), nlohmann::json("x"), nlohmann::json::array({ 1, "x", nullptr }), nlohmann::json { { "Key", 5 } } })
			{
				nlohmann::json changed = json;
				changed[key] = wrong;
				const BlenderLinkState read = BlenderLinkState::FromJson(changed);
				CHECK_MESSAGE(BlenderLinkState::FromJson(read.ToJson()) == read, key);
			}
		}
		CHECK(BlenderLinkState::FromJson("text") == BlenderLinkState());

		// What nothing has to be exported for, but for a clip the person asked for.
		ModelClipFile clips;
		clips.Decline("Walking", "Walking", "w0", {});
		const std::vector<std::string> wanted = { "Jump", "Walking" };
		CHECK(state.MakeKnown(clips, {}).size() == 5);
		CHECK(state.MakeKnown(clips, wanted).size() == 3);
		state.ClearReport();
		CHECK_FALSE(state.Changed);
		CHECK(state.Problem.empty());
		CHECK(state.Waiting.size() == 2);

		const std::vector<std::string> names = { "Idle", "Walking", "Run", "Jump", "Wave" };
		CHECK(Blender::ListNames(std::span(names).first(1)) == "Idle");
		CHECK(Blender::ListNames(std::span(names).first(2)) == "Idle and Walking");
		CHECK(Blender::ListNames(names, 3) == "Idle, Walking and 3 more");
		CHECK(Blender::ToString(24.0) == "24");
		CHECK(Blender::ToString(29.97) == "29.97");
	}

	TEST_CASE("Edit in Blender makes the file once, opens a window on the clip and frame, and changes the clip in an open one")
	{
		BridgeHarness harness;
		CHECK(harness.Run("blender.status", { { "asset", c_Arm } })["model"]["blend"].is_null());
		const uint64_t steps = harness.Editor->GetUndoStack().GetHistory().size();
		const nlohmann::json made = harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" }, { "frame", 7 } });
		CHECK(made["made"] == true);
		CHECK(made["opened"] == "newWindow");
		CHECK(made["clip"] == "Wave");
		CHECK(FileSystem::Exists(harness.Blend));
		CHECK(harness.ReadClips().Blend == "Arm.blend");
		CHECK(harness.ReadClips().FrameRate == doctest::Approx(24.0));
		CHECK(harness.GetBridge().IsWindowOpen(harness.Model));
		CHECK_FALSE(harness.GetBridge().IsOwnFile(harness.Model));
		const nlohmann::json first = ReadAsked(harness.GetFolder()).value();
		CHECK(first["clip"] == "Wave");
		CHECK(first["frame"] == 7);
		// The model's own clips are as they were, and making the file is nothing to undo.
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model)");
		CHECK(harness.Editor->GetUndoStack().GetHistory().size() == steps);

		const std::optional<std::string> file = FileSystem::ReadText(harness.Blend);
		const nlohmann::json again = harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Swing" }, { "time", 0.5 } });
		CHECK(again["made"] == false);
		CHECK(again["opened"] == "openWindow");
		const nlohmann::json second = ReadAsked(harness.GetFolder()).value();
		CHECK(second["clip"] == "Swing");
		CHECK(second["frame"] == 12);
		CHECK(FileSystem::ReadText(harness.Blend) == file);
		harness.Settle();
		CHECK(harness.GetBridge().GetNotes(*harness.Editor, harness.Model).empty());
	}

	TEST_CASE("A save in the window reaches the project by itself, also two in a row and one made while the project was closed")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		const uint64_t steps = harness.Editor->GetUndoStack().GetHistory().size();
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); }, { "Wave" });
		CHECK(harness.Wait([&]() { return harness.ListClips() == "Wave (Blender), Swing (Model)"; }));
		harness.Settle();
		// A save is no undo step: the clip's earlier versions are blender.restore's.
		CHECK(harness.Editor->GetUndoStack().GetHistory().size() == steps);
		CHECK(harness.GetMessages() == std::vector<std::string> { "Wave changed." });
		const std::optional<nlohmann::json> taken = JsonUtils::Parse(FileSystem::ReadText(harness.GetFolder() / "taken.json").value_or(std::string()));
		REQUIRE(taken);
		CHECK((*taken)["text"] == "Wave changed.");
		CHECK((*taken)["problem"] == false);

		// The second one comes while Blender still reads the first.
		const std::filesystem::path go = harness.Directory / "go";
		harness.Save([&go](FakeBlend& blend) { blend.Wait = FileSystem::ToUTF8(go); blend.Set(FakeAction::Turn("Wave", 50.0f)); }, { "Wave" });
		REQUIRE(harness.Wait([&]() { return harness.GetBridge().IsBusy(); }));
		const FakeAction last = FakeAction::Turn("Wave", 60.0f);
		harness.Save([&last](FakeBlend& blend) { blend.Wait.clear(); blend.Set(last); }, { "Wave" });
		REQUIRE(FileSystem::WriteText(go, ""));
		CHECK(harness.WaitForVersion("Wave", last));
		harness.Settle();
		// One message about the character, the latest.
		CHECK(harness.GetMessages().size() == 1);

		// Saved again without a change: nothing happens.
		const std::optional<std::vector<uint8_t>> before = FileSystem::ReadBytes(harness.Clips);
		harness.Save([](FakeBlend& blend) { blend.WholeObject.clear(); }, { "Wave" });
		harness.Settle();
		CHECK(FileSystem::ReadBytes(harness.Clips) == before);

		harness.Editor.reset();
		const FakeAction closed = FakeAction::Turn("Swing", 70.0f);
		harness.Save([&closed](FakeBlend& blend) { blend.Set(closed); }, { "Swing" });
		harness.Open();
		CHECK(harness.WaitForVersion("Swing", closed));
	}

	TEST_CASE("The window's word that a save was its own may come after the save was seen")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		const FakeAction late = FakeAction::Turn("Wave", 40.0f);
		harness.SaveElsewhere([&late](FakeBlend& blend) { blend.Set(late); });
		CHECK(harness.Wait([&]() { return harness.GetBridge().IsBusy(); }));
		const auto seen = std::chrono::steady_clock::now();
		CHECK(harness.Wait([&]() { return std::chrono::steady_clock::now() - seen > std::chrono::milliseconds(700); }));
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model)");
		harness.Save([](FakeBlend&) {}, { "Wave" });
		CHECK(harness.WaitForVersion("Wave", late));
		harness.Settle();
		CHECK(harness.GetMessages() == std::vector<std::string> { "Wave changed." });

		// No word at all: something else wrote it while the window is open.
		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 60.0f)); });
		CHECK(harness.Wait([&]() { return harness.FindNote("changed") != nullptr; }));
		CHECK(harness.GetFingerprint("Wave") == late.Fingerprint);
	}

	TEST_CASE("A new clip and its mirror come with the first save and are named until something uses them")
	{
		BridgeHarness harness;
		// Refused before anything is made.
		for (const nlohmann::json& parameters : { nlohmann::json { { "asset", c_Arm }, { "name", "wave" } }, nlohmann::json { { "asset", c_Arm }, { "name", "Strafe" }, { "mirror", "strafe" } },
			nlohmann::json { { "asset", c_Arm }, { "name", "Strafe" }, { "from", "Nobody" } }, nlohmann::json { { "asset", c_Arm }, { "name", " " } } })
		{
			CAPTURE(parameters.dump());
			CHECK_FALSE(harness.Try("blender.newClip", parameters).Success);
			CHECK_FALSE(FileSystem::Exists(harness.Blend));
		}
		harness.Run("blender.newClip", { { "asset", c_Arm }, { "name", "StrafeLeft" }, { "from", "Wave" }, { "mirror", "StrafeRight" }, { "use", "stepLeft" } });
		const nlohmann::json asked = ReadAsked(harness.GetFolder()).value();
		CHECK(asked["clip"] == "StrafeLeft");
		REQUIRE(asked["create"].size() == 1);
		// The pose goes as numbers: the file Strata made holds the clip on its leg controls.
		CHECK(asked["create"][0].contains("numbers"));
		CHECK(asked["create"][0]["frames"] == 24);
		// Not saved yet: the project has nothing of it.
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model)");
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("StrafeLeft", 20.0f, "StrafeLeft")); }, { "StrafeLeft" });
		CHECK(harness.Wait([&]() { return harness.ListClips() == "Wave (Model), Swing (Model), StrafeLeft (Blender), StrafeRight (Mirror)"; }));
		harness.Settle();
		CHECK(harness.GetMessages() == std::vector<std::string> { "StrafeLeft and StrafeRight are new." });
		CHECK(harness.GetBridge().GetUse(harness.Model, "StrafeLeft") == "stepLeft");
		CHECK(harness.GetBridge().GetUse(harness.Model, "StrafeRight") == "stepRight");
		CHECK(harness.GetBridge().GetUse(harness.Model, "Wave").empty());

		const auto readUnused = [&]() { const BlenderNote* note = harness.FindNote("unused"); return note ? note->Text : std::string(); };
		CHECK(readUnused() == "New, not used yet: StrafeLeft and StrafeRight");
		harness.Open();
		harness.Settle();
		CHECK(readUnused() == "New, not used yet: StrafeLeft and StrafeRight");
		CHECK(harness.GetBridge().GetUse(harness.Model, "StrafeLeft") == "stepLeft");
		// The scene uses one of them, saved or not.
		const AssetHandle clip = DeriveSubAssetHandle(harness.Model, "Animation/StrafeLeft");
		const nlohmann::json entity = harness.Run("entity.create", { { "name", "Player" } });
		harness.Run("component.add", { { "entity", entity["id"] }, { "component", "Animator" }, { "values", { { "Clip", UUIDToJson(clip) } } } });
		CHECK(harness.Wait([&]() { return readUnused() == "New, not used yet: StrafeRight"; }));
	}

	TEST_CASE("A file changed by something else waits for the person, and nothing starts for one that is not linked")
	{
		BridgeHarness harness;
		// A .blend that lies in the project.
		FakeBlend stray;
		stray.Actions.push_back(FakeAction::Turn("Evil", 10.0f));
		REQUIRE(stray.Write(harness.Blend));
		harness.Settle();
		CHECK(harness.Editor->GetBlenderJobs().GetRunningID() == 0);
		CHECK(harness.GetBridge().GetBlendFile(harness.Model).empty());
		const EditorCommandResult refused = harness.Try("blender.edit", { { "asset", c_Arm } });
		CHECK_FALSE(refused.Success);
		CHECK_MESSAGE(refused.Error.find("already beside the model") != std::string::npos, refused.Error);
		CHECK_FALSE(harness.Try("blender.sync", { { "asset", c_Arm } }).Success);
		REQUIRE(FileSystem::Remove(harness.Blend));

		harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } });
		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); });
		REQUIRE(harness.Wait([&]() { return harness.FindNote("changed") != nullptr; }));
		harness.Settle();
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model)");
		// The hint about Blender dropping actions comes once.
		CHECK(harness.GetMessages().size() == 1);
		harness.Editor->GetNotifications().Clear();
		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 45.0f)); });
		harness.Settle();
		CHECK(harness.GetMessages().empty());
		CHECK(harness.Press("changed", "bringIn")["changed"] == nlohmann::json { "Wave" });
		CHECK(harness.ListClips() == "Wave (Blender), Swing (Model)");
		CHECK(harness.FindNote("changed") == nullptr);

		// Two at once are named, not replaced.
		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 50.0f)); blend.Set(FakeAction::Turn("Swing", 50.0f)); });
		harness.Settle();
		const nlohmann::json asked = harness.Press("changed", "bringIn");
		CHECK(asked["changed"].empty());
		CHECK(asked["waiting"].size() == 2);
		REQUIRE(harness.FindNote("replaces"));
		CHECK(harness.FindNote("replaces")->Text.find("Wave and Swing") != std::string::npos);
		harness.Run("blender.sync", { { "asset", c_Arm }, { "leave", { "Wave" } } });
		CHECK(harness.Press("replaces", "bringIn")["changed"] == nlohmann::json { "Swing" });
		CHECK(harness.FindNote("replaces") == nullptr);
		// What was left stays as it is until it changes again.
		CHECK(harness.Run("blender.sync", { { "asset", c_Arm } })["changed"].empty());
		CHECK_FALSE(harness.Try("blender.sync", { { "asset", c_Arm }, { "clips", { "Nobody" } } }).Success);
		CHECK_FALSE(harness.Try("blender.sync", { { "asset", c_Arm }, { "leave", { "Wave" } } }).Success);
	}

	TEST_CASE("A save names the clips the window never showed instead of replacing them, and those that moved by a hair do nothing")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		harness.Save([](FakeBlend& blend)
		{
			blend.Set(FakeAction::Turn("Wave", 40.0f));
			blend.Set(FakeAction::Turn("Swing", 40.0f));
			blend.Set(FakeAction::Turn("Kick", 40.0f));
			blend.WholeObject = { "Slide" };
		}, { "Wave" });
		CHECK(harness.Wait([&]() { return harness.ListClips() == "Wave (Blender), Swing (Model), Kick (Blender)"; }));
		harness.Settle();
		REQUIRE(harness.FindNote("replaces"));
		REQUIRE(harness.FindNote("wholeObject"));
		CHECK(harness.FindNote("wholeObject")->Text == "Slide moves the whole object, not its bones. Press Ctrl+Tab for Pose Mode.");
		// The same motion under another fingerprint: a rig that changed.
		const std::string fingerprint = harness.GetFingerprint("Wave");
		harness.Save([](FakeBlend& blend) { blend.Find("Wave")->Fingerprint = "the rig changed"; blend.WholeObject.clear(); blend.Actions.erase(blend.Actions.begin() + 2); }, { "Wave" });
		harness.Settle();
		CHECK(harness.GetFingerprint("Wave") == fingerprint);
		CHECK(harness.FindNote("wholeObject") == nullptr);
		// Swing waits on, and Kick is kept though its action is gone.
		CHECK(harness.FindNote("replaces"));
		CHECK(harness.FindNote("missing"));
		CHECK(harness.ListClips() == "Wave (Blender), Swing (Model), Kick (Blender)");
	}

	TEST_CASE("A clip the person removed or went back from stays so when something else is saved")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		const FakeAction first = FakeAction::Turn("Wave", 40.0f);
		harness.Save([&first](FakeBlend& blend) { blend.Set(first); blend.Set(FakeAction::Turn("Kick", 40.0f)); }, { "Wave", "Kick" });
		REQUIRE(harness.Wait([&]() { return harness.ListClips() == "Wave (Blender), Swing (Model), Kick (Blender)"; }));
		harness.Settle();
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 80.0f)); }, { "Wave" });
		REQUIRE(harness.WaitForVersion("Wave", FakeAction::Turn("Wave", 80.0f)));
		harness.Settle();
		harness.Run("clip.remove", { { "clip", UUIDToJson(DeriveSubAssetHandle(harness.Model, "Animation/Kick")) } });
		harness.Run("blender.restore", { { "clip", UUIDToJson(DeriveSubAssetHandle(harness.Model, "Animation/Wave")) } });
		CHECK(harness.GetFingerprint("Wave") == first.Fingerprint);
		const FakeAction other = FakeAction::Turn("Swing", 40.0f);
		harness.Save([&other](FakeBlend& blend) { blend.Set(other); }, { "Wave", "Kick", "Swing" });
		REQUIRE(harness.WaitForVersion("Swing", other));
		harness.Settle();
		CHECK(harness.GetFingerprint("Wave") == first.Fingerprint);
		CHECK(harness.ListClips() == "Wave (Blender), Swing (Blender)");
		// Changed again in Blender, it comes.
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 90.0f)); }, { "Wave" });
		CHECK(harness.Wait([&]() { return harness.GetFingerprint("Wave") != first.Fingerprint; }));
		harness.Settle();

		// Before the first version from Blender comes the one of the model's own file. It stays, too.
		harness.Run("blender.restore", { { "clip", UUIDToJson(DeriveSubAssetHandle(harness.Model, "Animation/Swing")) } });
		CHECK(harness.ListClips() == "Wave (Blender), Swing (Model)");
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 95.0f)); }, { "Wave", "Swing" });
		CHECK(harness.WaitForVersion("Wave", FakeAction::Turn("Wave", 95.0f)));
		harness.Settle();
		CHECK(harness.ListClips() == "Wave (Blender), Swing (Model)");
	}

	TEST_CASE("A command given while the project's models are still importing waits for them")
	{
		BridgeHarness harness;
		harness.Open(true, true);
		const nlohmann::json made = harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } });
		CHECK(made["made"] == true);
		CHECK(FileSystem::Exists(harness.Blend));
	}

	TEST_CASE("Another frame rate takes nothing until the person says what becomes of the speed")
	{
		for (const bool keep : { true, false })
		{
			CAPTURE(keep);
			BridgeHarness harness;
			harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
			harness.Save([](FakeBlend& blend) { blend.Rate = 30.0; blend.Set(FakeAction::Turn("Wave", 40.0f)); }, { "Wave" });
			REQUIRE(harness.Wait([&]() { return harness.FindNote("rate") != nullptr; }));
			harness.Settle();
			CHECK(harness.ListClips() == "Wave (Model), Swing (Model)");
			CHECK_FALSE(harness.Try("blender.sync", { { "asset", c_Arm } }).Success);
			harness.Press("rate", keep ? "keep" : "use");
			CHECK(harness.FindNote("rate") == nullptr);
			CHECK(harness.ReadClips().Find("Wave"));
			CHECK(harness.ReadClips().FrameRate == doctest::Approx(keep ? 24.0 : 30.0));
			if (keep)
			{
				// The open window goes back, and the answer holds for the next save.
				CHECK(harness.Wait([&]() { const auto asked = ReadAsked(harness.GetFolder()); return asked && asked->contains("rate") && (*asked)["rate"] == 24.0; }));
			}
			const FakeAction next = FakeAction::Turn("Wave", 50.0f);
			harness.Save([&next](FakeBlend& blend) { blend.Set(next); }, { "Wave" });
			CHECK(harness.WaitForVersion("Wave", next));
		}
	}

	TEST_CASE("A mirrored clip is edited on its source, or becomes one of its own when the person says so")
	{
		BridgeHarness harness;
		harness.Run("clip.mirror", { { "clip", UUIDToJson(DeriveSubAssetHandle(harness.Model, "Animation/Wave")) }, { "name", "WaveRight" } });
		const EditorCommandResult refused = harness.Try("blender.edit", { { "asset", c_Arm }, { "clip", "WaveRight" } });
		CHECK_FALSE(refused.Success);
		CHECK_MESSAGE(refused.Error.find("will no longer follow Wave") != std::string::npos, refused.Error);
		CHECK_FALSE(FileSystem::Exists(harness.Blend));
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "WaveRight" }, { "detach", true } });
		const nlohmann::json asked = ReadAsked(harness.GetFolder()).value();
		CHECK(asked["clip"] == "WaveRight");
		REQUIRE(asked["create"].size() == 1);
		CHECK(asked["create"][0]["numbers"]["frames"].size() > 10);
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model), WaveRight (Mirror)");
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("WaveRight", 15.0f, "WaveRight")); }, { "WaveRight" });
		CHECK(harness.Wait([&]() { return harness.ListClips() == "Wave (Model), Swing (Model), WaveRight (Blender)"; }));
	}

	TEST_CASE("Blender can save while Strata still reads the file")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("BlenderSaveWhileRead");
		const std::filesystem::path file = directory / "Character.blend";
		const std::string text(size_t(32) << 20, 'x');
		REQUIRE(FileSystem::WriteText(file, text));
		std::optional<std::string> hash;
		std::thread reads([&]() { hash = BlenderBridgeParts::HashFile(file, directory / "Copy.blend"); });
		const bool started = Tests::WaitUntil([&]() { return FileSystem::GetFileSize(directory / "Copy.blend").value_or(0) > 0; }, std::chrono::seconds(30));
		std::error_code error;
		std::filesystem::rename(file, directory / "Character.blend1", error);
		reads.join();
		CHECK(started);
		CHECK_MESSAGE(!error, error.message());
		// What it read is the file it opened, whole.
		CHECK(hash == Crypto::ToHex(Sha256::Hash(text)));
		CHECK(FileSystem::ReadText(directory / "Copy.blend") == text);
	}

	TEST_CASE("A file of the person's own is linked after a look at it, and only named clips come in")
	{
		BridgeHarness harness;
		const std::filesystem::path own = harness.Directory / "Work" / "Character.blend";
		REQUIRE(FileSystem::CreateDirectories(own.parent_path()));
		FakeBlend blend;
		blend.Actions.push_back(FakeAction::Turn("Wave", 40.0f));
		blend.Actions.push_back(FakeAction::Turn("Kick", 40.0f));
		blend.Refuse = "The skeleton in the Blender file is not the model's: Elbow is missing.";
		REQUIRE(blend.Write(own));
		const nlohmann::json link = { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(own) } };
		const EditorCommandResult refused = harness.Try("blender.link", link);
		CHECK_FALSE(refused.Success);
		CHECK(refused.Error == blend.Refuse);
		CHECK_FALSE(FileSystem::Exists(harness.Clips));
		CHECK(harness.GetBridge().GetBlendFile(harness.Model).empty());
		for (const char* wrong : { "Nowhere.blend", "Arm.gltf" })
			CHECK_FALSE(harness.Try("blender.link", { { "asset", c_Arm }, { "blend", wrong } }).Success);

		blend.Refuse.clear();
		REQUIRE(blend.Write(own));
		const std::optional<std::string> bytes = FileSystem::ReadText(own);
		const nlohmann::json linked = harness.Run("blender.link", link);
		CHECK(linked["own"] == true);
		CHECK(linked["waiting"].size() == 2);
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model)");
		CHECK(FileSystem::ReadText(own) == bytes);
		CHECK(harness.ReadClips().Blend.starts_with("../"));
		harness.Settle();
		CHECK(harness.Press("newInFile", "bringIn")["added"] == nlohmann::json { "Kick" });
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model), Kick (Blender)");
		CHECK(harness.FindNote("replaces"));
		// A new clip there starts from an action of the file.
		CHECK_FALSE(harness.Try("blender.newClip", { { "asset", c_Arm }, { "name", "Strafe" } }).Success);

		// Undo takes the link back; unlinking is a step of its own.
		harness.Run("blender.link", { { "asset", c_Arm }, { "blend", "" } });
		harness.Settle();
		CHECK(harness.GetBridge().GetBlendFile(harness.Model).empty());
		CHECK(harness.Editor->GetUndoStack().Undo());
		CHECK(harness.Wait([&]() { return harness.GetBridge().GetBlendFile(harness.Model) == own.lexically_normal(); }));
		CHECK(harness.GetBridge().IsOwnFile(harness.Model));
	}

	TEST_CASE("A file whose bones rest elsewhere is linked when a clip of the model shows that it is the same character")
	{
		// As one that a person made with Blender's own import, whose default moves the rest pose.
		BridgeHarness harness;
		const std::filesystem::path own = harness.Directory / "Mine.blend";
		FakeBlend blend;
		blend.RestsElsewhere = "Shoulder and Elbow stand elsewhere in the rest pose";
		blend.Actions.push_back(FakeAction::Turn("Wave", 40.0f));
		blend.Actions.push_back(FakeAction::Turn("StrafeLeft", 40.0f));
		REQUIRE(blend.Write(own));
		const nlohmann::json link = { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(own) } };
		const EditorCommandResult refused = harness.Try("blender.link", link);
		CHECK_FALSE(refused.Success);
		CHECK_MESSAGE(refused.Error.find("Shoulder and Elbow stand elsewhere") != std::string::npos, refused.Error);
		CHECK(harness.GetBridge().GetBlendFile(harness.Model).empty());

		FakeAction wave = FakeAction::Turn("Wave", 0.0f);
		wave.Clip = FileSystem::ReadText(harness.ProjectFile.parent_path() / "Assets" / "Models" / "Arm.gltf").value();
		blend.Set(wave);
		REQUIRE(blend.Write(own));
		const nlohmann::json linked = harness.Run("blender.link", link);
		REQUIRE(linked["waiting"].size() == 1);
		CHECK(linked["waiting"][0]["name"] == "StrafeLeft");
		// The same when Strata made a file before: the first export of that one, a hair off by its leg controls, says nothing here.
		harness.Run("blender.link", { { "asset", c_Arm }, { "blend", "" } });
		harness.Settle();
		harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } });
		const std::filesystem::path baselines = ModelClipEdit::GetLocalDirectory(*harness.Editor, harness.Model) / BlenderLinkState::c_BaselineFolder;
		std::vector<std::filesystem::path> files;
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(baselines))
			files.push_back(entry.path());
		REQUIRE(files.size() == 2);
		for (const std::filesystem::path& file : files)
			REQUIRE(FileSystem::WriteText(file, FakeAction::Turn("Wave", 5.0f).Clip));
		CHECK(harness.Run("blender.link", link)["waiting"].size() == 1);
		// Later looks take the file as it is, also after a restart.
		harness.Open();
		harness.Settle();
		CHECK(harness.Run("blender.sync", { { "asset", c_Arm }, { "clips", { "StrafeLeft" } } })["added"] == nlohmann::json { "StrafeLeft" });
	}

	TEST_CASE("What cannot be edited in Blender says why, and nothing is left behind")
	{
		{
			BridgeHarness harness(false);
			const EditorCommandResult none = harness.Try("blender.edit", { { "asset", c_Arm } });
			CHECK_FALSE(none.Success);
			CHECK_MESSAGE(none.Error.find("found no Blender") != std::string::npos, none.Error);
			CHECK_FALSE(FileSystem::Exists(harness.Blend));
			CHECK_FALSE(FileSystem::Exists(harness.Clips));
		}
		BridgeHarness harness;
		for (const nlohmann::json& parameters : { nlohmann::json { { "asset", c_Arm }, { "clip", "Nobody" } }, nlohmann::json { { "asset", c_Arm }, { "frame", 3 } },
			nlohmann::json { { "asset", c_Arm }, { "clip", "Wave" }, { "frame", 3 }, { "time", 0.1 } }, nlohmann::json { { "asset", c_Arm }, { "clip", "Wave" }, { "frame", -1 } },
			nlohmann::json { { "asset", "Nowhere.glb" } } })
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult result = harness.Try("blender.edit", parameters);
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
		}
		CHECK_FALSE(FileSystem::Exists(harness.Blend));
		CHECK_FALSE(harness.GetBridge().IsBusy());
	}

	TEST_CASE("With taking every save turned off a save waits, and closing the project ends what is under way")
	{
		BridgeHarness harness;
		CHECK(Blender::TakesEverySave(harness.Editor->GetPreferences()));
		REQUIRE(harness.Editor->GetPreferences().Set(Blender::c_SettingsSection, Blender::MakePreferences(harness.Editor->GetBlenderPrograms().GetUserProgram(), false)));
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); }, { "Wave" });
		REQUIRE(harness.Wait([&]() { return harness.FindNote("changed") != nullptr; }));
		CHECK(harness.GetMessages().empty());
		harness.Press("changed", "bringIn");
		CHECK(harness.ListClips() == "Wave (Blender), Swing (Model)");

		harness.Save([&harness](FakeBlend& blend) { blend.Wait = FileSystem::ToUTF8(harness.Directory / "never"); blend.Set(FakeAction::Turn("Wave", 50.0f)); }, { "Wave" });
		EditorCommandResult pending = harness.Commands.Execute(*harness.Editor, "blender.sync", { { "asset", c_Arm } });
		REQUIRE(harness.Wait([&]() { return harness.Editor->GetBlenderJobs().GetRunningID() != 0; }));
		harness.Run("project.close");
		const EditorCommandResult ended = CompleteCommand(*harness.Editor, std::move(pending));
		CHECK_FALSE(ended.Success);
		CHECK(ended.ErrorKind == EditorCommandError::Cancelled);
		CHECK(harness.Editor->GetBlenderJobs().GetRunningID() == 0);
	}
}
