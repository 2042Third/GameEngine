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

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/Crypto.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Platform.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneServices.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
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

		// Until the bridge looked at the file as it is on the disk now, and everything that set off is done and written. Without a
		// file nothing tells that it looked: then for longer than it takes between two looks.
		void Settle()
		{
			const auto start = std::chrono::steady_clock::now();
			CHECK(Wait([&]()
			{
				if (GetBridge().IsBusy() || GetBridge().IsWriting() || Editor->HasSavesInFlight() || GetAssets().IsImportPending(Model))
					return false;
				const std::filesystem::path blend = GetBridge().GetBlendFile(Model);
				const std::optional<BlenderFileStamp> stamp = blend.empty() ? std::nullopt : BlenderBridgeParts::GetStamp(blend);
				return stamp ? ReadState().Seen == *stamp : std::chrono::steady_clock::now() - start > std::chrono::milliseconds(1500);
			}));
		}

		// What this machine remembers of the model's file.
		BlenderLinkState ReadState() const
		{
			const std::optional<std::string> text = FileSystem::ReadText(ModelClipEdit::GetLocalDirectory(*Editor, Model) / BlenderLinkState::c_FileName);
			const std::optional<nlohmann::json> json = text ? JsonUtils::Parse(*text) : std::nullopt;
			return json ? BlenderLinkState::FromJson(*json) : BlenderLinkState();
		}

		AssetHandle GetClip(const std::string& key) const { return DeriveSubAssetHandle(Model, "Animation/" + key); }

		// How long a clip from Blender is, by its keys beside the model.
		float GetLength(const std::string& key) const
		{
			const ModelClipFile file = ReadClips();
			const ModelClip* clip = file.Find(key);
			const Ref<AnimationClip> read = clip && !clip->Keys.empty() ? GltfImporter::ReadClip(clip->Keys, key) : nullptr;
			return read ? read->GetDuration() : 0.0f;
		}

		// Blender is closed by the person.
		void CloseWindow()
		{
			CloseFakeWindow(GetFolder());
			REQUIRE(Wait([&]() { return !GetBridge().IsWindowOpen(Model); }));
		}

		// An action of the .blend by the clip it carries; empty: none does.
		std::string FindAction(const std::string& key) const
		{
			const std::optional<FakeBlend> blend = FakeBlend::Read(Blend);
			for (const FakeAction& action : blend ? blend->Actions : std::vector<FakeAction>())
			{
				if (action.Key == key)
					return action.Name;
			}
			return {};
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
		state.Link = "../Art/Robot.blend";
		state.Baselines = { { { "Idle", "Idle", "i1" }, "Idle.glb", {} }, { { "Turn", "Turn", "t1" }, "Turn.glb", "t0" } };
		state.Same = { { "Walking", "Walking", "w1" } };
		state.Planned = { { "StrafeLeft", "StrafeLeft", "StrafeRight", "stepLeft", "Idle", 0.5, 48, true } };
		state.Uses = { { "StrafeLeft", "stepLeft" } };
		state.Lost = { { "Bow", "Take a Bow" } };
		state.KeptRate = 30.0;
		state.WarnedAboutScript = true;
		state.Changed = true;
		state.ChangedInWindow = true;
		state.AskedRate = 29.97;
		state.Waiting = { { { "Jump", "Jump", "j1" }, "Jump", true, false, 0.0f }, { { "Idle", "Idle", "i2" }, "Idle", false, true, 0.5f } };
		state.WholeObject = { { {}, "Spin", "s1" } };
		state.Missing = { "Walking" };
		state.WholeObjectLeft = { { {}, "Lift", "l1" } };
		state.MissingLeft = { "Run" };
		state.Problem = "Blender ended by itself.";
		const nlohmann::json json = state.ToJson();
		CHECK(BlenderLinkState::FromJson(json) == state);
		REQUIRE(state.FindBaseline("Idle"));
		CHECK(state.FindBaseline("Idle")->File == "Idle.glb");
		CHECK_FALSE(state.FindBaseline("Walking"));

		// The project may come from someone else.
		for (const char* file : { "../Idle.glb", "..\\Idle.glb", "C:Idle.glb", "/Idle.glb", "NUL", "con.glb", "" })
		{
			nlohmann::json changed = json;
			changed["Baselines"][0]["File"] = file;
			const BlenderLinkState read = BlenderLinkState::FromJson(changed);
			CHECK_MESSAGE(!read.FindBaseline("Idle"), file);
			CHECK(read.FindBaseline("Turn"));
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
		// A baseline holds for the version it was made of.
		ModelClip& turn = clips.Clips.emplace_back();
		turn.Key = turn.Action = "Turn";
		turn.Origin = ModelClipOrigin::Blender;
		turn.Fingerprint = "t0";
		CHECK(state.MakeKnown(clips, {}).size() == 6);
		turn.Fingerprint = "t2";
		CHECK(state.MakeKnown(clips, {}).size() == 5);
		CHECK(BlenderLinkState::IsPresent(*state.FindBaseline("Idle"), clips));
		CHECK_FALSE(BlenderLinkState::IsPresent(*state.FindBaseline("Turn"), clips));

		state.ClearReport();
		CHECK_FALSE(state.Changed);
		CHECK(state.Problem.empty());
		CHECK(state.Waiting.size() == 2);
		// Another file: what is about the clips stays, what is about the file does not.
		const BlenderLinkState other = state.StartOver("C:/Art/Other.blend", "Other.blend");
		CHECK(other.Uses == state.Uses);
		CHECK(other.Lost == state.Lost);
		CHECK((other.Baselines.empty() && other.Waiting.empty() && other.Missing.empty() && other.Sha256.empty() && !other.Own));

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
		CHECK(harness.GetMessages() == std::vector<std::string> { "Blender shows Swing" });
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
		std::optional<nlohmann::json> taken;
		REQUIRE(harness.Wait([&]()
		{
			taken = JsonUtils::Parse(FileSystem::ReadText(harness.GetFolder() / "taken.json").value_or(std::string()));
			return taken.has_value();
		}));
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
		// The window copies the pose from the clip's action, which holds it on the file's leg controls; also in a file just made.
		CHECK(asked["create"][0]["from"] == "Wave");
		CHECK(asked["create"][0]["fromFrame"] == 0);
		CHECK_FALSE(asked["create"][0].contains("numbers"));
		CHECK(asked["create"][0]["frames"] == 16); // A step: two thirds of a second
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
		CHECK(harness.FindNote("wholeObject")->Text == "Slide moves the whole object, not its bones. In Blender, press Ctrl+Tab for Pose Mode, pose the bones there, and delete Slide.");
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
			// 24 frames: as long as they were, or as long as they last in Blender now; then every clip of the file has the new speed.
			CHECK(harness.GetLength("Wave") == doctest::Approx(keep ? 1.0f : 0.8f));
			CHECK(harness.ListClips() == (keep ? "Wave (Blender), Swing (Model)" : "Wave (Blender), Swing (Blender)"));
			if (keep)
			{
				// The open window goes back, and the answer holds for the next save.
				CHECK(harness.Wait([&]() { const auto asked = ReadAsked(harness.GetFolder()); return asked && asked->contains("rate") && (*asked)["rate"] == 24.0; }));
			}
			const FakeAction next = FakeAction::Turn("Wave", 50.0f);
			harness.Save([&next](FakeBlend& blend) { blend.Set(next); }, { "Wave" });
			CHECK(harness.WaitForVersion("Wave", next));
			CHECK(harness.GetLength("Wave") == doctest::Approx(keep ? 1.0f : 0.8f));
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
		// It becomes one in Blender's window alone.
		const EditorCommandResult closed = harness.Try("blender.edit", { { "asset", c_Arm }, { "clip", "WaveRight" }, { "detach", true }, { "open", false } });
		CHECK_FALSE(closed.Success);
		CHECK_MESSAGE(closed.Error.find("detach does not go with open false") != std::string::npos, closed.Error);
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "WaveRight" }, { "detach", true } });
		const nlohmann::json asked = ReadAsked(harness.GetFolder()).value();
		CHECK(asked["clip"] == "WaveRight");
		REQUIRE(asked["create"].size() == 1);
		CHECK(asked["create"][0]["numbers"]["frames"].size() > 10);
		// The file has no action for a mirrored clip whose pose could be copied: that one goes as numbers, and so does the rest pose.
		for (const bool fromMirror : { true, false })
		{
			CAPTURE(fromMirror);
			nlohmann::json wanted = { { "asset", c_Arm }, { "name", fromMirror ? "Nod" : "Bow" }, { "frames", 30 } };
			if (fromMirror)
				wanted.update({ { "from", "WaveRight" }, { "time", 0.5 } });
			harness.Run("blender.newClip", wanted);
			const nlohmann::json frames = ReadAsked(harness.GetFolder()).value()["create"][0]["numbers"]["frames"];
			REQUIRE(frames.size() == 2);
			CHECK(frames[1][0] == 30);
			for (const nlohmann::json& frame : frames)
				CHECK(std::abs(frame[1]["Elbow"][1][2].get<float>()) == doctest::Approx(fromMirror ? std::sin(glm::radians(45.0f)) : 0.0f).epsilon(0.01)); // Wave half way: 90 degrees
		}
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "WaveRight" }, { "detach", true } });
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model), WaveRight (Mirror)");
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("WaveRight", 15.0f, "WaveRight")); }, { "WaveRight" });
		CHECK(harness.Wait([&]() { return harness.ListClips() == "Wave (Model), Swing (Model), WaveRight (Blender)"; }));
	}

	TEST_CASE("A draft becomes a clip of its own in Blender when the person says so, and its mirror image follows that")
	{
		BridgeHarness harness;
		constexpr const char* c_Strider = "Models/Strider.gltf";
		harness.Model = harness.GetAssets().FindAssetByPath(c_Strider);
		REQUIRE(harness.Model.IsValid());
		harness.Clips = harness.ProjectFile.parent_path() / "Assets" / "Models" / "Strider.gltf.stkeys";
		harness.Blend = harness.ProjectFile.parent_path() / "Assets" / "Models" / "Strider.blend";
		harness.Run("clip.derive", { { "clip", UUIDToJson(harness.GetClip("Walk")) }, { "name", "StrafeLeft" }, { "mirror", "StrafeRight" } });
		REQUIRE(harness.ListClips().find("StrafeLeft (Draft), StrafeRight (Mirror)") != std::string::npos);
		const EditorCommandResult refused = harness.Try("blender.edit", { { "asset", c_Strider }, { "clip", "StrafeLeft" } });
		CHECK_FALSE(refused.Success);
		CHECK_MESSAGE(refused.Error.find("StrafeLeft is drafted from Walk. Edited on its own, StrafeLeft will no longer follow Walk") != std::string::npos, refused.Error);
		CHECK(refused.Error.find("or edit") == std::string::npos);
		CHECK(refused.ErrorData["draftOf"] == "Walk");
		CHECK_FALSE(refused.ErrorData.contains("mirrorOf"));
		CHECK_FALSE(FileSystem::Exists(harness.Blend));

		harness.Run("blender.edit", { { "asset", c_Strider }, { "clip", "StrafeLeft" }, { "detach", true } });
		const nlohmann::json asked = ReadAsked(harness.GetFolder()).value();
		CHECK(asked["clip"] == "StrafeLeft");
		REQUIRE(asked["create"].size() == 1);
		CHECK(asked["create"][0]["numbers"]["frames"].size() > 10);
		// A new clip that starts in a pose of it has that pose as numbers.
		harness.Run("blender.newClip", { { "asset", c_Strider }, { "name", "Lean" }, { "frames", 30 }, { "from", "StrafeLeft" }, { "time", 0.25 } });
		CHECK(ReadAsked(harness.GetFolder()).value()["create"][0]["numbers"]["frames"].size() == 2);
		harness.Run("blender.edit", { { "asset", c_Strider }, { "clip", "StrafeLeft" }, { "detach", true } });
		// The walk itself, as Blender would export it under the draft's name.
		nlohmann::json posed = JsonUtils::Parse(FileSystem::ReadText(harness.GetAssets().GetAbsolutePath(harness.Model)).value()).value();
		posed.erase("skins");
		posed.erase("meshes");
		for (nlohmann::json& node : posed["nodes"])
		{
			node.erase("mesh");
			node.erase("skin");
		}
		harness.Save([&](FakeBlend& blend) { blend.Set(FakeAction { "StrafeLeft", "StrafeLeft", "Posed", JsonUtils::Dump(posed) }); }, { "StrafeLeft" });
		CHECK(harness.Wait([&]() { return harness.ListClips().find("StrafeLeft (Blender), StrafeRight (Mirror)") != std::string::npos; }));
		harness.Settle();
		CHECK(harness.Run("clip.analyze", { { "clip", UUIDToJson(harness.GetClip("StrafeLeft")) } })["direction"] == "forward");
		CHECK(harness.Run("clip.analyze", { { "clip", UUIDToJson(harness.GetClip("StrafeRight")) } })["direction"] == "forward");
		CHECK_FALSE(harness.ReadClips().Find("StrafeLeft")->Keys.empty());
	}

	TEST_CASE("A draft of a model with a file of the person's own is not added to that file")
	{
		BridgeHarness harness;
		constexpr const char* c_Strider = "Models/Strider.gltf";
		harness.Model = harness.GetAssets().FindAssetByPath(c_Strider);
		REQUIRE(harness.Model.IsValid());
		const std::filesystem::path own = harness.Directory / "Work" / "Strider.blend";
		REQUIRE(FileSystem::CreateDirectories(own.parent_path()));
		FakeBlend blend;
		blend.Actions.push_back(FakeAction::Turn("Walk", 40.0f));
		REQUIRE(blend.Write(own));
		REQUIRE(harness.Run("blender.link", { { "asset", c_Strider }, { "blend", FileSystem::ToUTF8(own) } })["own"] == true);
		harness.Run("clip.derive", { { "clip", UUIDToJson(harness.GetClip("Walk")) }, { "name", "StrafeLeft" } });
		for (const bool detach : { false, true })
		{
			const EditorCommandResult refused = harness.Try("blender.edit", { { "asset", c_Strider }, { "clip", "StrafeLeft" }, { "detach", detach } });
			CHECK_FALSE(refused.Success);
			CHECK_MESSAGE(refused.Error.find("StrafeLeft is drafted from Walk by Strata, and your own Blender file has no action for it. Make an action for it in Blender") != std::string::npos,
				refused.Error);
		}
		CHECK(harness.ListClips().find("StrafeLeft (Draft)") != std::string::npos);
	}

	TEST_CASE("Blender can save while Strata still reads the file")
	{
		const std::filesystem::path directory = Tests::CreateTemporaryDirectory("BlenderSaveWhileRead");
		const std::filesystem::path file = directory / "Character.blend";
		const std::string text(size_t(64) << 20, 'x');
		REQUIRE(FileSystem::WriteText(file, text));
		std::optional<std::string> hash;
		std::atomic<bool> done = false;
		std::thread reads([&]() { hash = BlenderBridgeParts::HashFile(file, directory / "Copy.blend"); done = true; });
		const bool started = Tests::WaitUntil([&]() { return FileSystem::GetFileSize(directory / "Copy.blend").value_or(0) > 0; }, std::chrono::seconds(30));
		std::error_code error;
		std::filesystem::rename(file, directory / "Character.blend1", error);
		const bool wasReading = !done;
		reads.join();
		CHECK(started);
		CHECK_MESSAGE(wasReading, "The file was read before it was moved: it proves nothing");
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

		// From the bones of one of the file's actions; an action for a mirrored clip only the person can make.
		harness.Run("clip.mirror", { { "clip", UUIDToJson(harness.GetClip("Kick")) }, { "name", "KickRight" } });
		const EditorCommandResult mirrored = harness.Try("blender.edit", { { "asset", c_Arm }, { "clip", "KickRight" }, { "detach", true } });
		CHECK_FALSE(mirrored.Success);
		CHECK_MESSAGE(mirrored.Error.find("your own Blender file has no action for it") != std::string::npos, mirrored.Error);
		harness.Run("blender.newClip", { { "asset", c_Arm }, { "name", "Strafe" }, { "from", "Kick" }, { "time", 0.5 } });
		const nlohmann::json asked = ReadAsked(harness.GetFolder()).value();
		CHECK(asked["clip"] == "Strafe");
		CHECK(asked["create"][0]["from"] == "Kick");
		CHECK(asked["create"][0]["fromFrame"] == 12);
		CHECK_FALSE(asked["create"][0].contains("numbers"));
		harness.CloseWindow();
		CHECK(FileSystem::ReadText(own) == bytes);

		// Undo takes the link back; unlinking is a step of its own.
		harness.Run("blender.link", { { "asset", c_Arm }, { "blend", "" } });
		harness.Settle();
		CHECK(harness.GetBridge().GetBlendFile(harness.Model).empty());
		CHECK(harness.Editor->GetUndoStack().Undo());
		CHECK(harness.Wait([&]() { return harness.GetBridge().GetBlendFile(harness.Model) == own.lexically_normal(); }));
		CHECK(harness.GetBridge().IsOwnFile(harness.Model));

		// Only the person can bring it back.
		REQUIRE(FileSystem::Remove(own));
		REQUIRE(harness.Wait([&]() { return harness.FindNote("gone") != nullptr; }));
		CHECK(harness.FindNote("gone")->Buttons.empty());
		CHECK(harness.FindNote("gone")->Text.find("Use My .blend") != std::string::npos);
		const EditorCommandResult gone = harness.Try("blender.edit", { { "asset", c_Arm } });
		CHECK_FALSE(gone.Success);
		CHECK_MESSAGE(gone.Error.find("is not there. Bring it back") != std::string::npos, gone.Error);
		CHECK_FALSE(FileSystem::Exists(harness.Blend));
	}

	TEST_CASE("A link that is undone or replaced at once leads nowhere, and Edit in Blender makes the character's own file again")
	{
		for (const bool waits : { true, false })
		{
			for (const bool undoes : { true, false })
			{
				CAPTURE(waits);
				CAPTURE(undoes);
				BridgeHarness harness;
				const std::filesystem::path own = harness.Directory / "Mine.blend";
				FakeBlend blend;
				blend.Actions.push_back(FakeAction::Turn("Wave", 40.0f));
				REQUIRE(blend.Write(own));
				harness.Run("blender.link", { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(own) } });
				if (waits)
					harness.Settle();
				if (undoes)
					REQUIRE(harness.Editor->GetUndoStack().Undo());
				else
					harness.Run("blender.link", { { "asset", c_Arm }, { "blend", "" } });
				if (waits)
				{
					// An undone link is read from the import that follows it.
					CHECK(harness.Wait([&]() { return harness.GetBridge().GetBlendFile(harness.Model).empty(); }));
					harness.Settle();
					CHECK_FALSE(harness.GetBridge().IsOwnFile(harness.Model));
					harness.Open();
				}
				const nlohmann::json made = harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } });
				CHECK(made["made"] == true);
				CHECK(made["blend"] == FileSystem::ToUTF8(harness.Blend));
				CHECK_FALSE(harness.GetBridge().IsOwnFile(harness.Model));
				CHECK(FakeBlend::Read(own)->Actions.size() == 1);
			}
		}
	}

	TEST_CASE("A command right after an undone link looks at the file the project names now")
	{
		BridgeHarness harness;
		const std::filesystem::path own = harness.Directory / "Mine.blend";
		FakeBlend blend;
		blend.Actions.push_back(FakeAction::Turn("Kick", 40.0f));
		REQUIRE(blend.Write(own));
		harness.Run("blender.link", { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(own) } });
		harness.Run("blender.link", { { "asset", c_Arm }, { "blend", "" } });
		harness.Settle();
		REQUIRE(harness.Editor->GetUndoStack().Undo());
		// Without a frame between: the undo is not even written yet.
		const nlohmann::json taken = harness.Run("blender.sync", { { "asset", c_Arm }, { "clips", { "*" } } });
		CHECK(taken["added"] == nlohmann::json { "Kick" });
		CHECK(taken["blend"] == FileSystem::ToUTF8(own));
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

	TEST_CASE("What an earlier process left says nothing of a window")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } });
		const std::filesystem::path folder = harness.GetFolder();
		// The process of that number runs, but it is another one than wrote the file.
		std::string error;
		REQUIRE_MESSAGE(BlenderWindow::Write(folder, "state.json", { { "process", Platform::GetProcessID() }, { "file", FileSystem::ToUTF8(harness.Blend) },
			{ "answered", 9000000000000000 }, { "problem", "" } }, &error), error);
		CHECK(BlenderWindow::ReadState(folder, harness.Blend).Open);
		std::filesystem::last_write_time(folder / "state.json", std::filesystem::file_time_type::clock::now() - std::chrono::hours(48));
		CHECK_FALSE(BlenderWindow::ReadState(folder, harness.Blend).Open);
		CHECK(harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } })["opened"] == "newWindow");
		CHECK(ReadAsked(folder).value()["clip"] == "Wave");
	}

	TEST_CASE("Clips that cannot be written leave everything as it was, to be tried again")
	{
		BridgeHarness harness;
		// The clips beside a model are written only while the model is there.
		const std::filesystem::path model = harness.Clips.parent_path() / "Arm.gltf";
		const std::filesystem::path away = harness.Directory / "Arm.gltf";
		const auto failsWithoutModel = [&](const char* command, const nlohmann::json& parameters)
		{
			REQUIRE(FileSystem::Rename(model, away));
			const EditorCommandResult result = harness.Try(command, parameters);
			REQUIRE(FileSystem::Rename(away, model));
			CHECK_FALSE(result.Success);
			CHECK_MESSAGE(result.Error.find("is no longer where it was") != std::string::npos, result.Error);
		};
		// The new file is there, and its link cannot be written.
		EditorCommandResult pending = harness.Commands.Execute(*harness.Editor, "blender.edit", { { "asset", c_Arm }, { "open", false } });
		REQUIRE(harness.Wait([&]() { return FileSystem::Exists(harness.Blend); }));
		REQUIRE(FileSystem::Rename(model, away));
		const EditorCommandResult unlinked = CompleteCommand(*harness.Editor, std::move(pending));
		REQUIRE(FileSystem::Rename(away, model));
		CHECK_FALSE(unlinked.Success);
		CHECK(harness.Wait([&]() { return !FileSystem::Exists(harness.Blend); }));
		CHECK(harness.GetBridge().GetBlendFile(harness.Model).empty());
		CHECK(harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } })["made"] == true);

		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); });
		harness.Settle();
		failsWithoutModel("blender.sync", { { "asset", c_Arm } });
		REQUIRE(harness.FindNote("changed"));
		CHECK(harness.Press("changed", "bringIn")["changed"] == nlohmann::json { "Wave" });

		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 50.0f)); blend.Set(FakeAction::Turn("Swing", 50.0f)); });
		harness.Settle();
		CHECK(harness.Press("changed", "bringIn")["waiting"].size() == 2);
		failsWithoutModel("blender.sync", { { "asset", c_Arm }, { "leave", { "Wave" } } });
		CHECK(harness.Run("blender.status", { { "asset", c_Arm } })["model"]["waiting"].size() == 2);
		harness.Run("blender.sync", { { "asset", c_Arm }, { "leave", { "Wave" } } });
		CHECK(harness.Run("blender.status", { { "asset", c_Arm } })["model"]["waiting"].size() == 1);

		const std::filesystem::path own = harness.Directory / "Mine.blend";
		FakeBlend blend;
		blend.Actions.push_back(FakeAction::Turn("Kick", 40.0f));
		REQUIRE(blend.Write(own));
		failsWithoutModel("blender.link", { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(own) } });
		CHECK(harness.GetBridge().GetBlendFile(harness.Model) == harness.Blend);
		CHECK_FALSE(harness.GetBridge().IsOwnFile(harness.Model));
		CHECK(harness.Run("blender.status", { { "asset", c_Arm } })["model"]["waiting"].size() == 1);
		CHECK(harness.Run("blender.link", { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(own) } })["own"] == true);
	}

	TEST_CASE("What is known of a Blender file holds when the project moves or its folders are spelled otherwise")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } });
		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); });
		harness.Settle();
		harness.Press("changed", "bringIn");
		harness.Settle();
		const BlenderLinkState before = harness.ReadState();
		REQUIRE_FALSE(before.Sha256.empty());
		REQUIRE(before.Baselines.size() == 2);
		const auto moveProject = [&harness](const char* name)
		{
			harness.Editor.reset();
			const std::filesystem::path project = harness.Directory / name;
			REQUIRE(FileSystem::Rename(harness.ProjectFile.parent_path(), project));
			harness.ProjectFile = project / harness.ProjectFile.filename();
			harness.Clips = project / "Assets" / "Models" / "Arm.gltf.stkeys";
			harness.Blend = project / "Assets" / "Models" / "Arm.blend";
			harness.Open();
			harness.Settle();
		};
		std::vector<const char*> names = { "Elsewhere" };
#if defined(ST_PLATFORM_WINDOWS)
		names.push_back("ELSEWHERE");
#endif
		for (const char* name : names)
		{
			CAPTURE(name);
			moveProject(name);
			CHECK(harness.GetBridge().GetBlendFile(harness.Model) == harness.Blend);
			// The state moved with the project, and is written in the background once its file is found at the new place.
			CHECK(harness.Wait([&]() { return harness.ReadState().Blend == FileSystem::ToUTF8(harness.Blend); }));
			const BlenderLinkState now = harness.ReadState();
			CHECK(now.Blend == FileSystem::ToUTF8(harness.Blend));
			CHECK(now.Sha256 == before.Sha256);
			CHECK(now.Baselines == before.Baselines);
			CHECK(harness.FindNote("changed") == nullptr);
		}
#if defined(ST_PLATFORM_WINDOWS)
		// A link is written as the folders are called, however the person spells them.
		const std::filesystem::path own = harness.Directory / "Work" / "Character.blend";
		REQUIRE(FileSystem::CreateDirectories(own.parent_path()));
		FakeBlend blend;
		blend.Actions.push_back(FakeAction::Turn("Kick", 40.0f));
		REQUIRE(blend.Write(own));
		harness.Run("blender.link", { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(harness.Directory / "WORK" / "character.blend") } });
		CHECK(harness.ReadClips().Blend == "../../../Work/Character.blend");
#endif
	}

	TEST_CASE("A model that moves keeps its Blender file, where it is, and undo and a folder's move do too")
	{
		for (const bool isOwn : { false, true })
		{
			CAPTURE(isOwn);
			BridgeHarness harness;
			std::filesystem::path blend = harness.Blend;
			if (isOwn)
			{
				blend = harness.Directory / "Mine.blend";
				FakeBlend file;
				file.Actions.push_back(FakeAction::Turn("Kick", 40.0f));
				REQUIRE(file.Write(blend));
				harness.Run("blender.link", { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(blend) } });
			}
			else
				harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } });
			harness.Settle();
			const std::string sha256 = harness.ReadState().Sha256;
			const std::filesystem::path assets = harness.ProjectFile.parent_path() / "Assets";
			const auto isThere = [&](const std::string& folder)
			{
				harness.Clips = assets / FileSystem::FromUTF8(folder) / "Arm.gltf.stkeys";
				harness.Settle();
				CHECK(harness.GetBridge().GetBlendFile(harness.Model) == blend);
				CHECK((harness.Clips.parent_path() / FileSystem::FromUTF8(harness.ReadClips().Blend)).lexically_normal() == blend.lexically_normal());
				CHECK(harness.ReadState().Sha256 == sha256);
				const nlohmann::json edited = harness.Run("blender.edit", { { "asset", UUIDToJson(harness.Model) }, { "open", false } });
				CHECK(edited["made"] == false);
				CHECK(edited["blend"] == FileSystem::ToUTF8(blend));
			};
			harness.Run("asset.move", { { "asset", c_Arm }, { "path", "Heroes/Big/Arm.gltf" } });
			isThere("Heroes/Big");
			harness.Run("asset.moveFolder", { { "path", "Heroes" }, { "to", "Characters" } });
			isThere("Characters/Big");
			REQUIRE(harness.Editor->GetUndoStack().Undo());
			isThere("Heroes/Big");
			REQUIRE(harness.Editor->GetUndoStack().Undo());
			isThere("Models");
			// Its clips still come from there.
			harness.SaveElsewhere([](FakeBlend& file) { file.Set(FakeAction::Turn("Bow", 40.0f)); }, blend);
			harness.Settle();
			const nlohmann::json taken = harness.Run("blender.sync", { { "asset", c_Arm }, { "clips", { "*" } } });
			CHECK(std::find(taken["added"].begin(), taken["added"].end(), "Bow") != taken["added"].end());
		}
	}

	TEST_CASE("A cloned project starts nothing by itself and takes what the person asks for")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } });
		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); });
		harness.Settle();
		harness.Press("changed", "bringIn");
		harness.Editor.reset();
		REQUIRE(FileSystem::Remove(harness.ProjectFile.parent_path() / ".strata" / "Blender"));
		harness.Open();
		harness.Settle();
		CHECK(harness.GetBridge().GetBlendFile(harness.Model) == harness.Blend);
		CHECK(harness.Editor->GetBlenderJobs().GetRunningID() == 0);
		CHECK(harness.GetMessages().empty());
		CHECK(harness.FindNote("changed") == nullptr);
		harness.SaveElsewhere([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 60.0f)); });
		harness.Settle();
		CHECK(harness.ListClips() == "Wave (Blender), Swing (Model)");
		CHECK(harness.Press("changed", "bringIn")["changed"] == nlohmann::json { "Wave" });
	}

	TEST_CASE("A project's text cannot make Strata look at a Blender file on another machine, drive or device")
	{
		BridgeHarness harness;
		// The file is there each time: only its name keeps it out.
		const std::filesystem::path other = harness.Directory / "Mine.blend";
		FakeBlend blend;
		blend.Actions.push_back(FakeAction::Turn("Kick", 40.0f));
		REQUIRE(blend.Write(other));
		std::string climbs;
		for (const std::filesystem::path& part : harness.Clips.parent_path().relative_path())
			climbs += part.empty() ? "" : "../";
		const std::string whole = FileSystem::ToUTF8(other);
		for (const std::string& link : { whole, climbs + FileSystem::ToUTF8(other.relative_path()), std::string("//localhost/share/Mine.blend"), std::string("NUL.blend") })
		{
			CAPTURE(link);
			harness.Editor.reset();
			ModelClipFile clips;
			clips.Blend = link;
			REQUIRE(FileSystem::WriteBytes(harness.Clips, clips.Serialize()));
			harness.Open(true, true);
			harness.Settle();
			CHECK(harness.GetBridge().GetBlendFile(harness.Model).empty());
			CHECK(harness.Run("blender.status", { { "asset", c_Arm } })["model"]["blend"].is_null());
			CHECK(harness.Editor->GetBlenderJobs().GetRunningID() == 0);
		}
		// Edit in Blender makes the character's own file, and the link names that one from then on.
		CHECK(harness.Run("blender.edit", { { "asset", c_Arm }, { "open", false } })["blend"] == FileSystem::ToUTF8(harness.Blend));
		CHECK(harness.ReadClips().Blend == "Arm.blend");
	}

	TEST_CASE("A file the project cannot name is known on this machine, until another is linked")
	{
		BridgeHarness harness;
		const std::filesystem::path own = harness.Directory / "Mine.blend";
		FakeBlend blend;
		blend.Actions.push_back(FakeAction::Turn("Kick", 40.0f));
		REQUIRE(blend.Write(own));
		std::string error;
		REQUIRE_MESSAGE(BlenderWindow::Write(harness.GetFolder(), "link.json", { { "blend", FileSystem::ToUTF8(own) } }, &error), error);
		harness.Open();
		harness.Settle();
		CHECK(harness.GetBridge().GetBlendFile(harness.Model) == own);
		CHECK(harness.GetBridge().IsOwnFile(harness.Model));
		CHECK(harness.Run("blender.sync", { { "asset", c_Arm }, { "clips", { "*" } } })["added"] == nlohmann::json { "Kick" });
		CHECK(harness.ReadClips().Blend.empty());
		const nlohmann::json unlinked = harness.Run("blender.link", { { "asset", c_Arm }, { "blend", "" } });
		CHECK(unlinked["undoable"] == false);
		CHECK(BlenderWindow::ReadElsewhere(harness.GetFolder()).empty());
		harness.Open();
		harness.Settle();
		CHECK(harness.GetBridge().GetBlendFile(harness.Model).empty());
	}

	TEST_CASE("A small edit is taken from the file Strata made, and named without one to compare it with")
	{
		{
			BridgeHarness harness;
			// The model's own Wave turns the elbow by 90 degrees and back: by a hair more it is the same, by half a degree it is an edit.
			harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
			harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 90.01f)); }, { "Wave" });
			harness.Settle();
			CHECK(harness.ListClips() == "Wave (Model), Swing (Model)");
			const FakeAction edited = FakeAction::Turn("Wave", 90.4f);
			harness.Save([&edited](FakeBlend& blend) { blend.Set(edited); }, { "Wave" });
			CHECK(harness.WaitForVersion("Wave", edited));
			harness.Settle();
			// So does the next one, against the version from Blender.
			const FakeAction again = FakeAction::Turn("Wave", 90.8f);
			harness.Save([&again](FakeBlend& blend) { blend.Set(again); }, { "Wave" });
			CHECK(harness.WaitForVersion("Wave", again));
		}

		BridgeHarness linked;
		const std::filesystem::path own = linked.Directory / "Mine.blend";
		FakeBlend blend;
		blend.Actions.push_back(FakeAction::Turn("Wave", 90.4f));
		REQUIRE(blend.Write(own));
		const nlohmann::json link = linked.Run("blender.link", { { "asset", c_Arm }, { "blend", FileSystem::ToUTF8(own) } });
		REQUIRE(link["waiting"].size() == 1);
		CHECK(link["waiting"][0]["small"] == true);
		CHECK(link["waiting"][0]["degrees"].get<float>() == doctest::Approx(0.4f).epsilon(0.1));
		REQUIRE(linked.FindNote("small"));
		CHECK(linked.FindNote("small")->Text.starts_with("Wave differs a little in the Blender file"));
		CHECK(linked.FindNote("replaces") == nullptr);
		CHECK(linked.Press("small", "bringIn")["changed"] == nlohmann::json { "Wave" });
		CHECK(linked.ListClips() == "Wave (Blender), Swing (Model)");
	}

	TEST_CASE("What is known of a Blender file is written once whoever reads the file lets go of it")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		harness.Settle();
		const std::string before = harness.ReadState().Sha256;
		{
			// As a virus scanner does; Windows then refuses to replace the file.
			const std::ifstream reader(ModelClipEdit::GetLocalDirectory(*harness.Editor, harness.Model) / BlenderLinkState::c_FileName, std::ios::binary);
			REQUIRE(reader);
			harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); }, { "Wave" });
			REQUIRE(harness.Wait([&]() { return harness.ListClips() == "Wave (Blender), Swing (Model)" && !harness.GetBridge().IsBusy(); }));
			const auto start = std::chrono::steady_clock::now();
			harness.Wait([&start]() { return std::chrono::steady_clock::now() - start > std::chrono::milliseconds(300); });
		}
		harness.Settle();
		CHECK(harness.ReadState().Sha256 != before);
	}

	TEST_CASE("A lost Blender file is made again from the model and its clips, and nothing in it counts as changed")
	{
		BridgeHarness harness;
		const std::filesystem::path model = harness.Clips.parent_path() / "Arm.gltf";
		const std::optional<std::vector<uint8_t>> bytes = FileSystem::ReadBytes(model);
		harness.Run("blender.newClip", { { "asset", c_Arm }, { "name", "StrafeLeft" }, { "mirror", "StrafeRight" } });
		harness.Save([](FakeBlend& blend)
		{
			blend.Set(FakeAction::Turn("StrafeLeft", 20.0f, "StrafeLeft"));
			blend.Set(FakeAction::Turn("Wave", 40.0f));
		}, { "StrafeLeft", "Wave" });
		const std::string clips = "Wave (Blender), Swing (Model), StrafeLeft (Blender), StrafeRight (Mirror)";
		REQUIRE(harness.Wait([&]() { return harness.ListClips() == clips; }));
		harness.Settle();
		harness.CloseWindow();
		const std::optional<std::vector<uint8_t>> kept = FileSystem::ReadBytes(harness.Clips);
		REQUIRE(FileSystem::Remove(harness.Blend));
		REQUIRE(harness.Wait([&]() { return harness.FindNote("gone") != nullptr; }));
		const EditorCommandResult gone = harness.Try("blender.sync", { { "asset", c_Arm } });
		CHECK_FALSE(gone.Success);
		CHECK_MESSAGE(gone.Error.find("'Arm.blend' is gone") != std::string::npos, gone.Error);
		CHECK(harness.Press("gone", "make")["made"] == true);
		CHECK(harness.FindNote("gone") == nullptr);
		CHECK(harness.FindAction("StrafeLeft") == "StrafeLeft");
		CHECK(harness.FindAction("Wave") == "Wave");
		CHECK(harness.FindAction("StrafeRight").empty());
		CHECK(FileSystem::ReadBytes(harness.Clips) == kept);

		// The leg controls of the new file moved every clip a little; the person changed one.
		const FakeAction changed = FakeAction::Turn("Swing", 40.0f);
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Swing" } });
		harness.Save([&changed](FakeBlend& blend)
		{
			blend.Set(changed);
			for (const char* name : { "Wave", "StrafeLeft" })
				blend.Find(name)->Fingerprint += " and touched";
		}, { "Swing" });
		CHECK(harness.WaitForVersion("Swing", changed));
		harness.Settle();
		CHECK(harness.GetMessages() == std::vector<std::string> { "Swing changed." });
		CHECK(harness.Run("blender.status", { { "asset", c_Arm } })["model"]["waiting"].empty());
		// And one of the clips that were made again is taken when it changes.
		const FakeAction wave = FakeAction::Turn("Wave", 60.0f);
		harness.Save([&wave](FakeBlend& blend) { blend.Set(wave); }, { "Wave" });
		CHECK(harness.WaitForVersion("Wave", wave));
		CHECK(FileSystem::ReadBytes(model) == bytes); // The model's own file is only ever read
	}

	TEST_CASE("A window that was closed or cannot show the clip says so, and the next Edit opens another")
	{
		BridgeHarness harness;
		harness.Run("blender.newClip", { { "asset", c_Arm }, { "name", "Kick" }, { "from", "Wave" }, { "time", 0.25 }, { "use", "once" }, { "frames", 30 } });
		CHECK(ReadAsked(harness.GetFolder()).value()["create"][0]["frames"] == 30);
		// Without a length: a second, and for a step two thirds of one, as fast as people walk.
		for (const auto& [use, frames] : { std::pair("stepLeft", 16), std::pair("backward", 16), std::pair("loop", 24) })
		{
			harness.Run("blender.newClip", { { "asset", c_Arm }, { "name", std::string("New ") + use }, { "from", "Wave" }, { "time", 0.25 }, { "use", use } });
			const nlohmann::json created = ReadAsked(harness.GetFolder()).value()["create"];
			CHECK_MESSAGE(created.back()["frames"].get<int>() == frames, created.dump().substr(0, 300));
		}
		CHECK(harness.FindNote("unsaved.Kick") == nullptr);
		harness.CloseWindow();
		REQUIRE(harness.Wait([&]() { return harness.FindNote("unsaved.Kick") != nullptr; }));
		CHECK(harness.FindNote("unsaved.Kick")->Text == "Blender was closed before Kick was saved");
		// Also after a restart. It starts as it was asked for.
		harness.Open();
		REQUIRE(harness.Wait([&]() { return harness.FindNote("unsaved.Kick") != nullptr; }));
		CHECK(harness.FindNote("unsaved.Kick")->Buttons.front().Parameters
			== nlohmann::json { { "asset", UUIDToJson(harness.Model) }, { "name", "Kick" }, { "from", "Wave" }, { "time", 0.25 }, { "use", "once" }, { "frames", 30 } });
		CHECK(harness.Press("unsaved.Kick", "again")["opened"] == "newWindow");
		CHECK(harness.FindNote("unsaved.Kick") == nullptr);
		CHECK(ReadAsked(harness.GetFolder()).value()["clip"] == "Kick");
		harness.CloseWindow();
		REQUIRE(harness.Wait([&]() { return harness.FindNote("unsaved.Kick") != nullptr; }));
		harness.Press("unsaved.Kick", "leave");
		CHECK(harness.FindNote("unsaved.Kick") == nullptr);

		// An action the person deleted.
		CHECK(harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } })["opened"] == "newWindow");
		harness.SaveElsewhere([](FakeBlend& blend) { std::erase_if(blend.Actions, [](const FakeAction& action) { return action.Name == "Swing"; }); });
		const EditorCommandResult none = harness.Try("blender.edit", { { "asset", c_Arm }, { "clip", "Swing" } });
		CHECK_FALSE(none.Success);
		CHECK(none.Error == "The Blender file has no clip called Swing.");
		CHECK(harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } })["opened"] == "openWindow");
	}

	TEST_CASE("What is gone from the Blender file or moves no bones is settled by a button and stays settled")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		harness.Save([](FakeBlend& blend)
		{
			blend.Set(FakeAction::Turn("Kick", 40.0f));
			blend.Set(FakeAction::Turn("Bow", 40.0f));
			blend.WholeObject = { "Slide" };
		}, { "Kick", "Bow" });
		REQUIRE(harness.Wait([&]() { return harness.ListClips() == "Wave (Model), Swing (Model), Kick (Blender), Bow (Blender)"; }));
		harness.Settle();
		harness.Press("wholeObject", "leave");
		CHECK(harness.FindNote("wholeObject") == nullptr);

		harness.Save([](FakeBlend& blend) { std::erase_if(blend.Actions, [](const FakeAction& action) { return action.Name == "Kick" || action.Name == "Bow"; }); }, {});
		harness.Settle();
		CHECK(harness.FindNote("wholeObject") == nullptr);
		REQUIRE(harness.FindNote("missing"));
		CHECK(harness.FindNote("missing")->Text == "Kick and Bow are no longer in the Blender file; Strata keeps them");
		// By the names the clips have now.
		harness.Run("clip.rename", { { "clip", UUIDToJson(harness.GetClip("Kick")) }, { "name", "High Kick" } });
		REQUIRE(harness.Wait([&]() { const BlenderNote* note = harness.FindNote("missing"); return note && note->Text.starts_with("High Kick and Bow"); }));
		harness.Press("missing", "remove.Bow");
		REQUIRE(harness.Wait([&]() { const BlenderNote* note = harness.FindNote("missing"); return note && note->Text == "High Kick is no longer in the Blender file; Strata keeps it"; }));
		harness.Press("missing", "keep");
		CHECK(harness.FindNote("missing") == nullptr);
		CHECK(harness.ListClips() == "Wave (Model), Swing (Model), High Kick (Blender)");

		harness.Save([](FakeBlend& blend) { blend.WholeObject = { "Slide=2" }; blend.Set(FakeAction::Turn("Wave", 40.0f)); }, { "Wave" });
		harness.Settle();
		CHECK(harness.FindNote("missing") == nullptr);
		CHECK(harness.FindNote("wholeObject")); // Another motion than the one that was left
	}

	TEST_CASE("A save that renames a clip, whose mirrored clip has no name, or that Strata cannot take says so")
	{
		BridgeHarness harness;
		harness.Run("blender.newClip", { { "asset", c_Arm }, { "name", "StrafeLeft" }, { "mirror", "StrafeRight" } });
		// The name goes to another clip while the person poses.
		harness.Run("clip.mirror", { { "clip", UUIDToJson(harness.GetClip("Wave")) }, { "name", "StrafeRight" } });
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("StrafeLeft", 20.0f, "StrafeLeft")); }, { "StrafeLeft" });
		REQUIRE(harness.Wait([&]() { return harness.ListClips() == "Wave (Model), Swing (Model), StrafeRight (Mirror), StrafeLeft (Blender)"; }));
		harness.Settle();
		REQUIRE(harness.GetMessages().size() == 1);
		CHECK_MESSAGE(harness.GetMessages()[0].starts_with("StrafeLeft is new. The mirrored clip StrafeRight was not made: "), harness.GetMessages()[0]);

		harness.Save([](FakeBlend& blend) { blend.Find("StrafeLeft")->Name = "Sidestep"; }, { "Sidestep" });
		REQUIRE(harness.Wait([&]() { return harness.ListClips() == "Wave (Model), Swing (Model), StrafeRight (Mirror), Sidestep (Blender)"; }));
		harness.Settle();
		CHECK(harness.GetMessages() == std::vector<std::string> { "StrafeLeft is now Sidestep." });

		const FakeAction next = FakeAction::Turn("Wave", 40.0f);
		harness.Save([&next](FakeBlend& blend) { blend.Refuse = "The skeleton in the Blender file is not the model's: Elbow is missing."; blend.Set(next); }, { "Wave" });
		REQUIRE(harness.Wait([&]() { return harness.FindNote("changed") != nullptr; }));
		CHECK(harness.FindNote("changed")->Level == NotificationLevel::Warning);
		CHECK(harness.FindNote("changed")->Text.find("Elbow is missing") != std::string::npos);
		CHECK(harness.FindNote("changed")->Buttons.front().Label == "Try Again");
		CHECK(harness.GetMessages()[0].find("Elbow is missing") != std::string::npos);
		// The person asks, and it is still so: the note stays.
		CHECK_FALSE(harness.Try("blender.sync", { { "asset", c_Arm } }).Success);
		REQUIRE(harness.FindNote("changed"));
		harness.Save([](FakeBlend& blend) { blend.Refuse.clear(); }, { "Wave" });
		CHECK(harness.WaitForVersion("Wave", next));
		harness.Settle();
		CHECK(harness.FindNote("changed") == nullptr);
	}

	TEST_CASE("Clips that went from the model's file while something uses them are named, also after a restart, until nothing does")
	{
		BridgeHarness harness;
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		harness.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Kick", 40.0f)); }, { "Kick" });
		REQUIRE(harness.Wait([&]() { return harness.ListClips() == "Wave (Model), Swing (Model), Kick (Blender)"; }));
		harness.Settle();
		const nlohmann::json controller = harness.Run("animation.createController", { { "path", "Animations/Uses.stanimator" },
			{ "states", nlohmann::json::array({ { { "Name", "Kick" }, { "Clip", UUIDToJson(harness.GetClip("Kick")) } } }) } });
		harness.CloseWindow();
		// Version control brings back the model without it.
		REQUIRE(FileSystem::Remove(harness.Clips));
		harness.Run("asset.reimport", { { "asset", c_Arm } });
		REQUIRE(harness.Wait([&]() { return harness.FindNote("lost") != nullptr; }));
		CHECK(harness.FindNote("lost")->Text == "The model's file no longer has Kick, which something still uses");
		harness.Settle();
		harness.Open();
		REQUIRE(harness.Wait([&]() { return harness.FindNote("lost") != nullptr; }));
		harness.Run("asset.delete", { { "asset", controller["asset"] } });
		CHECK(harness.Wait([&]() { return harness.FindNote("lost") == nullptr; }));
	}

	TEST_CASE("A save reaches the running game, which goes on with the clip where it was and loads nothing else again")
	{
		BridgeHarness harness;
		harness.Editor->NewScene();
		harness.Run("asset.place", { { "asset", c_Arm }, { "point", { 0, 0, 0 } } });
		Entity character;
		for (const entt::entity handle : harness.Editor->GetEditScene()->GetRegistry().view<AnimatorComponent>())
			character = Entity(handle, harness.Editor->GetEditScene().get());
		REQUIRE(character);
		harness.Run("component.set", { { "entity", UUIDToJson(character.GetUUID()) }, { "component", "Animator" }, { "values", { { "Clip", UUIDToJson(harness.GetClip("Wave")) } } } });
		harness.Run("blender.edit", { { "asset", c_Arm }, { "clip", "Wave" } });
		harness.Run("play.start");
		const Ref<Scene> game = harness.Editor->GetActiveScene();
		IAnimatorControl* control = game->GetService<IAnimatorControl>();
		REQUIRE(control);
		const Entity player = game->GetEntityByUUID(character.GetUUID());
		REQUIRE(player);
		// Where the wrist is when the elbow is turned the furthest, half way through: half a unit from the elbow, to the left of +Y.
		const auto reaches = [&](float degrees)
		{
			const float time = control->GetNormalizedTime(player);
			const std::optional<glm::mat4> wrist = control->GetJointTransform(player, "Wrist");
			const std::optional<glm::mat4> elbow = control->GetJointTransform(player, "Elbow");
			if (!wrist || !elbow || std::abs(time - std::floor(time) - 0.5f) > 0.03f)
				return false;
			return glm::distance(glm::vec3((*wrist)[3] - (*elbow)[3]), glm::vec3(-std::sin(glm::radians(degrees)), std::cos(glm::radians(degrees)), 0.0f) * 0.5f) < 0.05f;
		};
		REQUIRE(harness.Wait([&]() { return reaches(90.0f); }));
		std::map<AssetHandle, Ref<Asset>> loaded;
		for (AssetHandle subAsset : harness.GetAssets().GetImportInfo(harness.Model).SubAssets)
		{
			if (const Ref<Asset> asset = harness.GetAssets().PeekLoadedAsset(subAsset))
				loaded[subAsset] = asset;
		}
		REQUIRE(loaded.contains(harness.GetClip("Wave")));
		REQUIRE(loaded.size() > 2); // The mesh and the skeleton
		float last = control->GetNormalizedTime(player);
		bool goesOn = true;
		const FakeAction changed = FakeAction::Turn("Wave", 20.0f);
		harness.Save([&changed](FakeBlend& blend) { blend.Set(changed); }, { "Wave" });
		CHECK(harness.Wait([&]()
		{
			const float time = control->GetNormalizedTime(player);
			goesOn &= time >= last;
			last = time;
			return reaches(20.0f);
		}));
		CHECK(goesOn);
		CHECK(harness.Editor->IsPlaying());
		CHECK(harness.Editor->GetActiveScene() == game);
		for (const auto& [handle, asset] : loaded)
		{
			CAPTURE(harness.GetAssets().GetMetadata(handle)->Name);
			CHECK((harness.GetAssets().PeekLoadedAsset(handle) != asset) == (handle == harness.GetClip("Wave")));
		}
		harness.Run("play.stop");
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
		CHECK(harness.GetMessages() == std::vector<std::string> { "Blender shows Wave" }); // Nothing about the save: it is the person's own choice
		harness.Press("changed", "bringIn");
		CHECK(harness.ListClips() == "Wave (Blender), Swing (Model)");
		CHECK(harness.GetMessages() == std::vector<std::string> { "Wave changed." });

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
