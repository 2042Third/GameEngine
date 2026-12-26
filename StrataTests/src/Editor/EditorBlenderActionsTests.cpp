#include <doctest/doctest.h>

#include "Animation/RobotGaitKeys.h"
#include "Animation/SkinnedGltf.h"
#include "Asset/AssetTestUtils.h"
#include "Editor/FakeBlender.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "TestHelpers.h"

#include "Editor/Blender/BlenderBridge.h"
#include "Editor/Blender/BlenderLink.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/ClipPlayback.h"
#include "Editor/SceneView.h"
#include "EditorLayer.h"
#include "Panels/AnimationGraphPanel.h"
#include "Panels/ClipTimelinePanel.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/SceneHierarchyPanel.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	std::string GetText(std::string_view key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		return item ? item->Text : std::string("(not drawn)");
	}

	bool IsEnabled(std::string_view key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		return item && item->Enabled;
	}

	EditorOptions MakeOptions(const std::filesystem::path& directory, bool hasBlender)
	{
		EditorOptions options;
		options.ProjectPath = CopyFeatureProject(directory / "Project");
		const std::filesystem::path models = options.ProjectPath.parent_path() / "Assets" / "Models";
		FileSystem::Remove(models / "Arm.gltf.stkeys");
		// A thing that moves without bones: a chest, a door.
		nlohmann::json chest = CreateSkinnedArmDocument();
		chest["nodes"][0].erase("skin");
		chest.erase("skins");
		REQUIRE(FileSystem::WriteText(models / "Chest.gltf", JsonUtils::Dump(chest)));
		// Clips exported alone.
		nlohmann::json moves = CreateSkinnedArmDocument();
		moves.erase("meshes");
		moves.erase("skins");
		moves["nodes"][0] = { { "name", "Arm" } };
		REQUIRE(FileSystem::WriteText(models / "Moves.gltf", JsonUtils::Dump(moves)));
		// The figure that walks as a character: its joints are a rig's bones, and there is something to see.
		std::optional<nlohmann::json> walker = JsonUtils::Parse(FileSystem::ReadText(models / "Walker.gltf").value_or(std::string()));
		REQUIRE(walker);
		(*walker)["skins"] = nlohmann::json::array({ { { "joints", { 0, 1, 2, 3, 4 } } } });
		const size_t triangle = AddGltfAccessor(*walker, { 0.0f, 0.0f, 0.0f, 0.2f, 0.0f, 0.0f, 0.0f, 0.2f, 0.0f }, "VEC3", 3);
		(*walker)["accessors"][triangle]["min"] = { 0.0f, 0.0f, 0.0f };
		(*walker)["accessors"][triangle]["max"] = { 0.2f, 0.2f, 0.0f };
		(*walker)["meshes"] = nlohmann::json::array({ { { "primitives", nlohmann::json::array({ { { "attributes", { { "POSITION", triangle } } } } }) } } });
		(*walker)["nodes"][1]["mesh"] = 0;
		REQUIRE(FileSystem::WriteText(models / "Walker.gltf", JsonUtils::Dump(*walker)));
		// The same one turned to its left, so that its step goes ahead: a walk without legs.
		(*walker)["nodes"][0]["rotation"] = { 0.0f, -0.70710678f, 0.0f, 0.70710678f };
		(*walker)["animations"][0]["name"] = "Glide";
		REQUIRE(FileSystem::WriteText(models / "Glider.gltf", JsonUtils::Dump(*walker)));
		options.Blenders = MakeFakeBlenderMachine(hasBlender);
		return options;
	}

	// The whole editor on the feature project, whose arm has its own clips Wave and Swing, with the test executable as Blender.
	struct BlenderEditor
	{
		std::filesystem::path Directory = CreateTemporaryDirectory("BlenderActions");
		ScopedEnvironmentVariable Fake { "STRATA_TEST_FAKE_BLENDER", "5.3.1" };
		ScopedEnvironmentVariable Session { "STRATA_SESSION_DIR", FileSystem::ToUTF8(Directory / "Session") };
		HarnessEditor Editor;
		std::string Name; // Of the model's file
		AssetHandle Model = UUID::Null();

		explicit BlenderEditor(bool hasBlender = true, const ImGuiHarness::Specification& specification = { ImVec2(1600.0f, 1400.0f), 1.0f }, const char* model = "Arm")
			: Editor(specification, MakeOptions(Directory, hasBlender)), Name(model)
		{
			Editor.Frames(3);
			Model = Editor.Context().GetAssetManager()->FindAssetByPath(std::string("Models/") + model + ".gltf");
			REQUIRE(Model.IsValid());
		}

		~BlenderEditor() { CloseFakeWindow(GetFolder()); }

		EditorAssetManager& Assets() { return *Editor.Context().GetAssetManager(); }
		std::filesystem::path GetFolder() { return BlenderWindow::GetFolder(Editor.Context().GetProject()->GetProjectDirectory(), Model); }
		std::filesystem::path GetBlend() { return Assets().GetAbsolutePath(Model).parent_path() / (Name + ".blend"); }
		AssetHandle GetClip(std::string_view key) const { return DeriveSubAssetHandle(Model, std::string(ModelClipFile::c_SubAssetPrefix) + std::string(key)); }

		void Save(const std::function<void(FakeBlend& blend)>& change, const std::vector<std::string>& opened) { SaveInFakeWindow(GetFolder(), GetBlend(), change, opened); }

		bool Wait(const std::function<bool()>& condition) { return Editor.FramesUntil(condition, std::chrono::seconds(30)); }
		bool WaitFor(std::string_view probe) { return Wait([probe]() { return UI::ItemProbe::Find(probe).has_value(); }); }
		bool WaitUntilGone(std::string_view probe) { return Wait([probe]() { return !UI::ItemProbe::Find(probe).has_value(); }); }

		void Inspect(AssetHandle asset)
		{
			Editor.Context().SetInspectedAsset(asset);
			Editor.Layer->GetPanels().Focus(EditorPanels::c_AssetInspector);
			Editor.Frames(3);
		}

		void RightClick(const ImVec2& position)
		{
			Editor.Harness.MoveMouse(position);
			Editor.Frames(1);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			Editor.Frames(1);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			Editor.Frames(2);
		}

		void RightClick(std::string_view probe)
		{
			// Rows move while an import ends: aim where it is once nothing is under way.
			REQUIRE(Wait([&]() { return !Editor.Context().GetBlenderBridge().IsBusy() && !Assets().HasPendingImports(); }));
			Editor.Frames(3);
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probe);
			REQUIRE_MESSAGE(item, probe);
			RightClick(ImVec2((item->Min.x + item->Max.x) * 0.5f, (item->Min.y + item->Max.y) * 0.5f));
		}

		void Press(ImGuiKey key)
		{
			Editor.Harness.SetKey(key, true);
			Editor.Frames(1);
			Editor.Harness.SetKey(key, false);
			Editor.Frames(2);
		}

		void RightClickInBrowser(AssetHandle asset)
		{
			Editor.Layer->GetPanels().Focus(EditorPanels::c_ContentBrowser);
			ContentBrowserPanel* browser = Editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
			REQUIRE(browser);
			browser->RevealAsset(Editor.Context(), asset);
			Editor.Frames(3);
			const std::optional<ContentBrowserPanel::ItemRect> rect = browser->FindItemRect(asset);
			REQUIRE(rect);
			RightClick(ImVec2((rect->Min.x + rect->Max.x) * 0.5f, (rect->Min.y + rect->Max.y) * 0.5f));
		}

		std::string GetClipName(std::string_view key)
		{
			const std::optional<AssetMetadata> metadata = Assets().GetMetadata(GetClip(key));
			return metadata ? metadata->Name : std::string("(none)");
		}
	};

}

TEST_SUITE("Editor.UI.BlenderActions")
{
	TEST_CASE("New Animation goes from the Content Browser over Blender to a clip that says it is not used yet")
	{
		BlenderEditor blender;
		HarnessEditor& editor = blender.Editor;
		blender.RightClickInBrowser(blender.Model);
		CHECK(IsEnabled("ContentBrowser.Menu.EditInBlender"));
		CHECK(IsEnabled("ContentBrowser.Menu.UseOwnFile"));
		CHECK_FALSE(UI::ItemProbe::Find("ContentBrowser.Menu.ShowBlend"));
		REQUIRE(editor.Click("ContentBrowser.Menu.NewAnimation"));
		REQUIRE(blender.WaitFor("NewAnimation.PoseInBlender"));

		// Nothing is assumed: it needs a name, and what it is for can be left out.
		CHECK(GetText("NewAnimation.Use") == "Choose...");
		CHECK(GetText("NewAnimation.Name").empty());
		CHECK(GetText("NewAnimation.Problem") == "The clip needs a name");
		CHECK_FALSE(IsEnabled("NewAnimation.PoseInBlender"));
		// What it is for fills in the rest, but never over what was typed.
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.stepLeft"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.Problem"));
		CHECK(GetText("NewAnimation.Name") == "StrafeLeft");
		CHECK(GetText("NewAnimation.MirrorName") == "StrafeRight");
		CHECK(GetText("NewAnimation.Mirror") == "Checked");
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.once"));
		editor.Frames(2);
		CHECK(GetText("NewAnimation.Name") == "Action");
		CHECK(GetText("NewAnimation.Mirror") == "Unchecked");
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.MirrorName"));
		REQUIRE(editor.ReplaceText("NewAnimation.Name", "Wave"));
		editor.Frames(2);
		CHECK(GetText("NewAnimation.Problem").find("already has a clip named Wave") != std::string::npos);
		CHECK_FALSE(IsEnabled("NewAnimation.PoseInBlender"));
		REQUIRE(editor.ReplaceText("NewAnimation.Name", "Sidestep"));
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.stepRight"));
		editor.Frames(2);
		CHECK(GetText("NewAnimation.Name") == "Sidestep");
		CHECK(GetText("NewAnimation.MirrorName") == "SidestepMirrored"); // The name follows the typed one until it is typed itself
		REQUIRE(editor.ReplaceText("NewAnimation.MirrorName", "StrafeLeft"));

		REQUIRE(editor.Click("NewAnimation.PoseInBlender"));
		REQUIRE(blender.WaitFor("NewAnimation.Posing"));
		CHECK(ReadAsked(blender.GetFolder()).value()["clip"] == "Sidestep");
		blender.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Sidestep", 40.0f)); }, { "Sidestep" });
		REQUIRE(blender.WaitFor("NewAnimation.Arrived"));
		CHECK(GetText("NewAnimation.Arrived") == "Sidestep");
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.Note.unused"));
		// It was to be a step, and an arm has no feet to step with: the button says why it cannot.
		REQUIRE(blender.WaitFor("NewAnimation.UseForMovement"));
		CHECK_FALSE(IsEnabled("NewAnimation.UseForMovement"));
		// Play shows it: the dialog goes, and the Scene view says what plays and ends it.
		REQUIRE(editor.Click("NewAnimation.Play"));
		REQUIRE(blender.WaitUntilGone("NewAnimation.Arrived"));
		REQUIRE(blender.WaitFor("Viewport.PlayingClip"));
		CHECK(GetText("Viewport.PlayingClip") == "Sidestep");
		CHECK(editor.Context().GetClipPlayback().GetClip() == blender.GetClip("Sidestep"));
		REQUIRE(editor.Click("Viewport.StopClip"));
		CHECK(blender.WaitUntilGone("Viewport.PlayingClip"));
		CHECK_FALSE(editor.Context().GetClipPlayback().IsPlaying());

		// The Asset tab says it until something uses the clip.
		blender.Inspect(blender.Model);
		REQUIRE(UI::ItemProbe::Find("AssetInspector.Note.unused"));
		CHECK(GetText("AssetInspector.Note.unused").find("Sidestep") != std::string::npos);
		CHECK(GetText("AssetInspector.Note.unused").find("StrafeLeft") != std::string::npos);
		// Each has a button that asks what it is for.
		CHECK(IsEnabled("AssetInspector.Note.unused.useOther"));
		CHECK(IsEnabled("AssetInspector.Note.unused.useOther2"));
		REQUIRE(editor.Click("AssetInspector.Note.unused.play.StrafeLeft"));
		REQUIRE(blender.WaitFor("Viewport.PlayingClip"));
		CHECK(GetText("Viewport.PlayingClip") == "StrafeLeft");
		// Escape in the Scene view ends it, and only then lets go of the selection.
		const UUID character = editor.Context().GetClipPlayback().GetEntity();
		editor.Context().Select(character);
		editor.Layer->GetPanels().Focus(EditorPanels::c_Viewport);
		editor.Frames(3);
		blender.Press(ImGuiKey_Escape);
		CHECK(blender.WaitUntilGone("Viewport.PlayingClip"));
		CHECK(editor.Context().GetPrimarySelection());
		blender.Inspect(blender.Model);
		CHECK(GetText("AssetInspector.Clips.Sidestep").find("new, not used yet") != std::string::npos);
		CHECK(GetText("AssetInspector.Clips.Wave").find("not used") == std::string::npos);
		CHECK(UI::ItemProbe::Find("AssetInspector.BlenderFile"));
		editor.RunToCompletion("animation.createController", { { "path", "Animations/Uses.stanimator" }, { "states", nlohmann::json::array({
			{ { "Name", "Right" }, { "Clip", UUIDToJson(blender.GetClip("Sidestep")) } }, { { "Name", "Left" }, { "Clip", UUIDToJson(blender.GetClip("StrafeLeft")) } } }) } });
		CHECK(blender.WaitUntilGone("AssetInspector.Note.unused"));
	}

	TEST_CASE("A step posed for a character with feet goes into its graph from the dialog, the other side with it")
	{
		BlenderEditor blender(true, { ImVec2(1600.0f, 1400.0f), 1.0f }, "Walker");
		HarnessEditor& editor = blender.Editor;
		// The walker's own step as Blender would export it, under the name the dialog gives.
		std::optional<nlohmann::json> step = JsonUtils::Parse(FileSystem::ReadText(blender.Assets().GetAbsolutePath(blender.Model)).value_or(std::string()));
		REQUIRE(step);
		step->erase("skins");
		step->erase("meshes");
		(*step)["nodes"][1].erase("mesh");
		const FakeAction posed { "StrafeLeft", {}, "Posed", JsonUtils::Dump(*step) };

		// Every clip that steps has it in its menu, whoever made it.
		blender.Inspect(blender.Model);
		REQUIRE(blender.WaitFor("AssetInspector.Clips.StepLeft"));
		blender.RightClick("AssetInspector.Clips.StepLeft");
		REQUIRE(blender.Wait([]() { return IsEnabled("AssetInspector.ClipMenu.UseForMovement"); }));
		blender.Press(ImGuiKey_Escape);

		blender.RightClickInBrowser(blender.Model);
		REQUIRE(editor.Click("ContentBrowser.Menu.NewAnimation"));
		REQUIRE(blender.WaitFor("NewAnimation.PoseInBlender"));
		CHECK(GetText("NewAnimation.Length").find("It lasts one second") != std::string::npos);
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.stepLeft"));
		editor.Frames(2);
		// It has feet and no walk to draft from: it says so and starts from a pose.
		REQUIRE(blender.WaitFor("NewAnimation.NoDraft"));
		CHECK(GetText("NewAnimation.NoDraft") == "No draft: this model has no clip that walks forward to make it from.");
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.NameFeet"));
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.UseDraft"));
		CHECK(IsEnabled("NewAnimation.PoseInBlender"));
		CHECK_FALSE(editor.Context().GetClipPlayback().IsPlaying());
		// Shorter than any other clip, as fast as people walk.
		CHECK(GetText("NewAnimation.Length").find("two thirds of a second") != std::string::npos);
		REQUIRE(editor.Click("NewAnimation.PoseInBlender"));
		REQUIRE(blender.WaitFor("NewAnimation.Posing"));
		blender.Save([&posed](FakeBlend& blend) { blend.Set(posed); }, { "StrafeLeft" });
		REQUIRE(blender.WaitFor("NewAnimation.UseForMovement"));
		REQUIRE(blender.Wait([]() { return IsEnabled("NewAnimation.UseForMovement"); }));
		editor.Frames(3);
		REQUIRE(editor.Click("NewAnimation.UseForMovement"));
		REQUIRE(blender.WaitFor("UseForMovement.Result"));
		// One dialog at a time.
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.Close"));
		CHECK(GetText("UseForMovement.Result").find("StrafeLeft plays while the character moves left and StrafeRight while it moves right") != std::string::npos);
		const std::string document = editor.Run("animgraph.info", { { "controller", "Animations/Walker.stanimator" } })["document"].dump();
		for (const char* clip : { "StrafeLeft", "StrafeRight" })
			CHECK(document.find(blender.GetClip(clip).ToString()) != std::string::npos);
		editor.Frames(3);
		REQUIRE(editor.Click("UseForMovement.ShowGraph"));
		REQUIRE(blender.WaitFor("AnimationGraph.Show.AnimationGraphProperties"));
		CHECK_FALSE(UI::ItemProbe::Find("UseForMovement.Result"));
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.Close"));
	}

	TEST_CASE("A step to a side starts as a draft of the walk that the character shows, and is made without Blender")
	{
		BlenderEditor blender(false, { ImVec2(1600.0f, 1400.0f), 1.0f }, "Strider");
		HarnessEditor& editor = blender.Editor;
		const nlohmann::json placed = editor.RunToCompletion("asset.place", { { "asset", "Models/Strider.gltf" }, { "point", { 0, 0, 0 } } });
		// The feature scene has a Strider too, and with nothing selected the one with the lower ID, a random number, shows the draft.
		Entity character = editor.Context().GetEditScene()->GetEntityByUUID(UUIDFromJson(placed["id"]).value());
		REQUIRE(character);
		editor.Context().Select(character.GetUUID());
		// The view is somewhere else, as a scene opens on its whole course.
		SceneView& view = editor.Context().GetViewport().GetActiveView();
		view.GetCamera().SetPosition(glm::vec3(0.0f, 300.0f, 900.0f));
		editor.Frames(2);
		editor.Layer->ShowNewAnimationDialog(blender.Model, UUID::Null(), 0.0f);
		REQUIRE(blender.WaitFor("NewAnimation.Use"));
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.UseDraft"));
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.stepLeft"));
		REQUIRE(blender.WaitFor("NewAnimation.DraftFacts"));
		CHECK(GetText("NewAnimation.Pose") == "A draft made from Walk");
		CHECK(GetText("NewAnimation.Stride") == "65");
		CHECK(GetText("NewAnimation.HipTurn") == "20");
		CHECK_MESSAGE(GetText("NewAnimation.DraftFacts").find("Steps left, covering 0.58 m a second. The character in the scene shows it.") != std::string::npos, GetText("NewAnimation.DraftFacts"));
		// A draft needs no Blender.
		CHECK(IsEnabled("NewAnimation.UseDraft"));
		CHECK_FALSE(IsEnabled("NewAnimation.PoseInBlender"));
		const ClipPlayback& playback = editor.Context().GetClipPlayback();
		REQUIRE(playback.GetUnsaved());
		CHECK(playback.GetUnsaved()->GetName() == "StrafeLeft");
		REQUIRE(playback.GetEntity() == character.GetUUID());
		// The view turned to the character, and can be turned, moved and zoomed beside the dialog, which stays.
		const auto findDistance = [&]() { return glm::length(view.GetCamera().GetPosition()); };
		REQUIRE(blender.Wait([&]() { return findDistance() < 30.0f; }));
		REQUIRE(blender.Wait([&, last = findDistance()]() mutable { return std::exchange(last, findDistance()) == findDistance(); })); // It arrived
		editor.HoverSceneView();
		const float distance = findDistance();
		editor.Harness.ScrollMouse(2.0f);
		editor.Frames(20);
		CHECK(findDistance() < distance * 0.95f);
		const std::optional<UI::ItemProbe::Item> image = UI::ItemProbe::Find("Viewport.Image");
		REQUIRE(image);
		const auto dragView = [&](ImGuiMouseButton button)
		{
			const ImVec2 from(image->Min.x + (image->Max.x - image->Min.x) * 0.5f, image->Min.y + (image->Max.y - image->Min.y) * 0.6f);
			editor.Harness.MoveMouse(from);
			editor.Frames(1);
			editor.Harness.SetMouseButton(button, true);
			editor.Frames(2);
			for (int move = 1; move <= 5; move++)
			{
				editor.Harness.MoveMouse(ImVec2(from.x + 16.0f * static_cast<float>(move), from.y));
				editor.Frames(1);
			}
			editor.Harness.SetMouseButton(button, false);
			editor.Frames(5);
		};
		const glm::vec3 before = view.GetCamera().GetPosition();
		dragView(ImGuiMouseButton_Middle);
		CHECK(glm::length(view.GetCamera().GetPosition() - before) > 0.05f);
		// Nothing else: a click selects nobody, and the draft's strip has no Stop, which would stop nothing.
		editor.Context().ClearSelection();
		dragView(ImGuiMouseButton_Left);
		CHECK_FALSE(editor.Context().GetPrimarySelection());
		CHECK(UI::ItemProbe::Find("Viewport.PlayingClip"));
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.StopClip"));
		CHECK(UI::ItemProbe::Find("NewAnimation.UseDraft"));
		// A character twice as large covers twice the ground.
		const glm::vec3 size = character.GetComponent<TransformComponent>().Scale;
		character.GetComponent<TransformComponent>().Scale = size * 2.0f;
		character.MarkModified<TransformComponent>();
		editor.Frames(2);
		CHECK_MESSAGE(GetText("NewAnimation.DraftFacts").find("Steps left, covering 1.1") != std::string::npos, GetText("NewAnimation.DraftFacts"));
		character.GetComponent<TransformComponent>().Scale = size;
		character.MarkModified<TransformComponent>();

		// The way of the use, and a pose in its place.
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.backward"));
		REQUIRE(blender.Wait([]() { return GetText("NewAnimation.DraftFacts").find("Steps back,") != std::string::npos; }));
		CHECK(GetText("NewAnimation.Stride") == "90");
		CHECK_FALSE(IsEnabled("NewAnimation.HipTurn")); // Its feet point ahead
		REQUIRE(editor.Click("NewAnimation.Pose"));
		REQUIRE(editor.Click("NewAnimation.Pose.Walk"));
		editor.Frames(2);
		CHECK(GetText("NewAnimation.Pose") == "Walk");
		CHECK_FALSE(playback.IsPlaying());
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.UseDraft"));
		REQUIRE(editor.Click("NewAnimation.Pose"));
		REQUIRE(editor.Click("NewAnimation.Pose.Draft"));
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.stepLeft"));
		REQUIRE(blender.Wait([]() { return GetText("NewAnimation.DraftFacts").find("Steps left,") != std::string::npos; }));
		CHECK(IsEnabled("NewAnimation.HipTurn"));
		// Between the sides and ahead or back.
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.backRight"));
		REQUIRE(blender.Wait([]() { return GetText("NewAnimation.DraftFacts").find("Steps back and right,") != std::string::npos; }));
		CHECK(GetText("NewAnimation.Name") == "StrafeBackRight");
		CHECK(GetText("NewAnimation.MirrorName") == "StrafeBackLeft");
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.stepLeft"));
		REQUIRE(blender.Wait([]() { return GetText("NewAnimation.DraftFacts").find("Steps left,") != std::string::npos; }));

		// Dragged longer, the character's steps follow.
		const std::optional<UI::ItemProbe::Item> stride = UI::ItemProbe::Find("NewAnimation.Stride");
		REQUIRE(stride);
		const Ref<const AnimationClip> shorter = playback.GetUnsaved();
		const float middle = (stride->Min.y + stride->Max.y) * 0.5f;
		editor.Harness.MoveMouse(ImVec2(stride->Min.x + (stride->Max.x - stride->Min.x) * 0.35f, middle));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(2);
		editor.Harness.MoveMouse(ImVec2(stride->Min.x + (stride->Max.x - stride->Min.x) * 0.45f, middle));
		CHECK(blender.Wait([&]() { return playback.GetUnsaved() && playback.GetUnsaved() != shorter; }));
		// Longer than its legs, it says so, and coming back from there there is a draft again.
		editor.Harness.MoveMouse(ImVec2(stride->Max.x + 40.0f, middle));
		REQUIRE(blender.WaitFor("NewAnimation.DraftProblem"));
		CHECK(GetText("NewAnimation.DraftProblem") == "No draft with these settings. Its legs do not reach that far: take shorter steps.");
		CHECK_FALSE(IsEnabled("NewAnimation.UseDraft"));
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.NoDraft"));
		editor.Harness.MoveMouse(ImVec2(stride->Min.x + (stride->Max.x - stride->Min.x) * 0.45f, middle));
		REQUIRE(blender.WaitFor("NewAnimation.DraftFacts"));
		CHECK(IsEnabled("NewAnimation.UseDraft"));
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		const float percent = std::stof(GetText("NewAnimation.Stride"));
		CHECK(percent > 70.0f);
		CHECK(percent < 90.0f);

		// The names are taken from the use; Enter in the untouched name is enough.
		REQUIRE(editor.Click("NewAnimation.Name"));
		editor.Frames(2);
		blender.Press(ImGuiKey_Enter);
		REQUIRE(blender.WaitFor("NewAnimation.Arrived"));
		CHECK_FALSE(playback.IsPlaying());
		CHECK(GetText("NewAnimation.Arrived") == "StrafeLeft");
		const nlohmann::json record = blender.Assets().GetImportRecord(blender.Model).value();
		const std::optional<ClipDraftSettings> made = GltfImporter::FindClipDraft(record, "Animation/StrafeLeft");
		REQUIRE(made);
		CHECK(std::abs(made->Stride * 100.0f - percent) < 1.0f);
		REQUIRE(blender.Wait([]() { return IsEnabled("NewAnimation.UseForMovement"); }));
		editor.Frames(3);
		REQUIRE(editor.Click("NewAnimation.UseForMovement"));
		REQUIRE(blender.WaitFor("UseForMovement.Result"));
		// No character has a graph here: the dialog makes the first one with the draft in it.
		CHECK_MESSAGE(GetText("UseForMovement.Result").find("Make It Walk makes the first one") != std::string::npos, GetText("UseForMovement.Result"));
		CHECK(IsEnabled("UseForMovement.MakeItWalk"));
		blender.Press(ImGuiKey_Escape);

		// Its menu changes the settings; it is told from a clip of the person's own.
		blender.Inspect(blender.Model);
		REQUIRE(blender.WaitFor("AssetInspector.Clips.StrafeLeft"));
		blender.RightClick("AssetInspector.Clips.StrafeLeft");
		REQUIRE(blender.WaitFor("AssetInspector.ClipMenu.ChangeDraft"));
		REQUIRE(editor.Click("AssetInspector.ClipMenu.ChangeDraft"));
		REQUIRE(blender.WaitFor("ClipDraft.DraftFacts"));
		CHECK(GetText("ClipDraft.Stride") == fmt::format("{:.0f}", percent));
		CHECK_FALSE(IsEnabled("ClipDraft.Confirm"));
		const std::optional<UI::ItemProbe::Item> turn = UI::ItemProbe::Find("ClipDraft.HipTurn");
		REQUIRE(turn);
		editor.Harness.MoveMouse(ImVec2(turn->Min.x + (turn->Max.x - turn->Min.x) * 0.5f, (turn->Min.y + turn->Max.y) * 0.5f));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		REQUIRE(blender.Wait([]() { return IsEnabled("ClipDraft.Confirm"); }));
		REQUIRE(editor.Click("ClipDraft.Confirm"));
		REQUIRE(blender.WaitUntilGone("ClipDraft.Confirm"));
		CHECK_FALSE(playback.IsPlaying());
		const std::optional<ClipDraftSettings> changed = GltfImporter::FindClipDraft(blender.Assets().GetImportRecord(blender.Model).value(), "Animation/StrafeLeft");
		REQUIRE(changed);
		CHECK(changed->HipTurn == doctest::Approx(30.0f).epsilon(0.05));
		CHECK(changed->Stride == made->Stride);

		// The list says where it is from, and what it follows cannot go. While the game runs nothing is shown on the character.
		blender.Inspect(blender.Model);
		REQUIRE(blender.WaitFor("AssetInspector.Clips.StrafeLeft"));
		CHECK_MESSAGE(GetText("AssetInspector.Clips.StrafeLeft").find("drafted from Walk") != std::string::npos, GetText("AssetInspector.Clips.StrafeLeft"));
		blender.RightClick("AssetInspector.Clips.StrafeLeft");
		CHECK(GetText("AssetInspector.ClipMenu.Remove") == "StrafeRight is mirrored from it: remove that one first");
		REQUIRE(editor.Click("AssetInspector.ClipMenu.Rename"));
		REQUIRE(blender.WaitFor("ClipName.Confirm"));
		// Enter in the name it has is no change; in another one it is enough.
		REQUIRE(editor.ReplaceText("ClipName.Name", "Sidle"));
		blender.Press(ImGuiKey_Enter);
		REQUIRE(blender.WaitUntilGone("ClipName.Confirm"));
		REQUIRE(blender.Wait([&]() { return blender.GetClipName("StrafeLeft") == "Sidle"; }));
		editor.RunToCompletion("play.start");
		editor.Layer->ShowNewAnimationDialog(blender.Model, UUID::Null(), 0.0f);
		REQUIRE(blender.WaitFor("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use"));
		REQUIRE(editor.Click("NewAnimation.Use.stepLeft"));
		REQUIRE(blender.WaitFor("NewAnimation.DraftUnseen"));
		CHECK(GetText("NewAnimation.DraftUnseen") == "Stop the game to see it on the character.");
		CHECK(IsEnabled("NewAnimation.UseDraft"));
		blender.Press(ImGuiKey_Escape);
		editor.RunToCompletion("play.stop");
	}

	TEST_CASE("A draft is posed on in Blender from the dialog, and a character without one says what is missing")
	{
		BlenderEditor blender(true, { ImVec2(1600.0f, 1400.0f), 1.0f }, "Strider");
		HarnessEditor& editor = blender.Editor;
		const auto openStep = [&](const char* model)
		{
			const AssetHandle asset = blender.Assets().FindAssetByPath(std::string("Models/") + model + ".gltf");
			REQUIRE(asset.IsValid());
			editor.Layer->ShowNewAnimationDialog(asset, UUID::Null(), 0.0f);
			REQUIRE(blender.WaitFor("NewAnimation.Use"));
			editor.Frames(3);
			REQUIRE(editor.Click("NewAnimation.Use"));
			REQUIRE(editor.Click("NewAnimation.Use.stepLeft"));
		};
		std::optional<nlohmann::json> posed = JsonUtils::Parse(FileSystem::ReadText(blender.Assets().GetAbsolutePath(blender.Model)).value_or(std::string()));
		REQUIRE(posed);
		posed->erase("skins");
		posed->erase("meshes");
		for (nlohmann::json& node : (*posed)["nodes"])
		{
			node.erase("mesh");
			node.erase("skin");
		}
		openStep("Strider");
		REQUIRE(blender.WaitFor("NewAnimation.DraftFacts"));
		REQUIRE(blender.Wait([]() { return IsEnabled("NewAnimation.PoseInBlender"); }));
		REQUIRE(editor.Click("NewAnimation.PoseInBlender"));
		// Both clips are there at once, and Blender opens on the one.
		REQUIRE(blender.WaitFor("NewAnimation.Arrived"));
		REQUIRE(blender.Wait([&]() { return ReadAsked(blender.GetFolder()).has_value(); }));
		CHECK(GltfImporter::FindClipOrigin(blender.Assets().GetImportRecord(blender.Model).value(), "Animation/StrafeLeft") == ModelClipOrigin::Draft);
		const nlohmann::json asked = ReadAsked(blender.GetFolder()).value();
		CHECK(asked["clip"] == "StrafeLeft");
		CHECK(asked["create"][0]["numbers"]["frames"].size() > 10);
		blender.Save([&](FakeBlend& blend) { blend.Set(FakeAction { "StrafeLeft", "StrafeLeft", "Posed", JsonUtils::Dump(*posed) }); }, { "StrafeLeft" });
		const auto findOrigin = [&](const char* key) { return GltfImporter::FindClipOrigin(blender.Assets().GetImportRecord(blender.Model).value(), key); };
		REQUIRE(blender.Wait([&]() { return findOrigin("Animation/StrafeLeft") == ModelClipOrigin::Blender; }));
		CHECK(GetText("NewAnimation.Arrived") == "StrafeLeft");
		CHECK(findOrigin("Animation/StrafeRight") == ModelClipOrigin::Mirror);
		blender.Press(ImGuiKey_Escape);
		REQUIRE(blender.WaitUntilGone("NewAnimation.Arrived"));

		// Feet that walk, and no legs.
		openStep("Glider");
		REQUIRE(blender.WaitFor("NewAnimation.NoDraft"));
		CHECK_MESSAGE(GetText("NewAnimation.NoDraft").find("No draft can be made from Glide for this character. No thigh and shin") == 0, GetText("NewAnimation.NoDraft"));
		CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.NameFeet"));
		blender.Press(ImGuiKey_Escape);
		REQUIRE(blender.WaitUntilGone("NewAnimation.NoDraft"));
		// No feet: the button leads to where they are named.
		openStep("Arm");
		REQUIRE(blender.WaitFor("NewAnimation.NameFeet"));
		CHECK_MESSAGE(GetText("NewAnimation.NoDraft").find("Strata finds no feet, because no bone is called foot or ankle") != std::string::npos, GetText("NewAnimation.NoDraft"));
		editor.Frames(2);
		REQUIRE(editor.Click("NewAnimation.NameFeet"));
		REQUIRE(blender.WaitUntilGone("NewAnimation.NoDraft"));
		CHECK(editor.Context().GetInspectedAsset() == blender.Assets().FindAssetByPath("Models/Arm.gltf"));
		REQUIRE(blender.WaitFor("AssetInspector.Import.LeftFoot.Hint"));
		CHECK(GetText("AssetInspector.Import.LeftFoot.Hint") == "Not found by the names");
		blender.Inspect(blender.Model);
		REQUIRE(blender.Wait([]() { return GetText("AssetInspector.Import.RightFoot.Hint") == "Foot.R, by its name"; }));
	}

	TEST_CASE("A Blender that is closed before the first save says so in the dialog, and a clip's pose starts the next one")
	{
		BlenderEditor blender;
		HarnessEditor& editor = blender.Editor;
		editor.Layer->ShowNewAnimationDialog(blender.Model, blender.GetClip("Wave"), 0.5f);
		REQUIRE(blender.WaitFor("NewAnimation.PoseInBlender"));
		CHECK(GetText("NewAnimation.Use") == "Once: a jump, a hit, a wave");
		CHECK(GetText("NewAnimation.Pose") == "Wave, at 0.50 s");
		REQUIRE(editor.ReplaceText("NewAnimation.Name", "Nod"));
		editor.Frames(2);
		REQUIRE(editor.Click("NewAnimation.PoseInBlender"));
		REQUIRE(blender.WaitFor("NewAnimation.Posing"));
		const nlohmann::json asked = ReadAsked(blender.GetFolder()).value();
		CHECK(asked["clip"] == "Nod");
		CHECK(asked["create"][0]["key"] == "Nod");
		CHECK(asked["create"][0]["frames"] == 24);
		CHECK(asked["create"][0]["from"] == "Wave");
		CHECK(asked["create"][0]["fromFrame"] == 12); // Half a second at the file's 24 frames
		CloseFakeWindow(blender.GetFolder());
		REQUIRE(blender.WaitFor("NewAnimation.Note.unsaved.Nod"));
		CHECK(UI::ItemProbe::Find("NewAnimation.Waiting"));
		REQUIRE(editor.Click("NewAnimation.Note.unsaved.Nod.again"));
		REQUIRE(blender.WaitUntilGone("NewAnimation.Note.unsaved.Nod"));
		REQUIRE(blender.WaitFor("NewAnimation.Posing"));
		REQUIRE(blender.Wait([&]() { return ReadAsked(blender.GetFolder()).has_value() && !editor.Context().GetBlenderBridge().IsBusy(); }));
		CloseFakeWindow(blender.GetFolder());
		REQUIRE(blender.WaitFor("NewAnimation.Note.unsaved.Nod"));
		// Given up: the dialog has nothing more to wait for.
		REQUIRE(editor.Click("NewAnimation.Note.unsaved.Nod.leave"));
		CHECK(blender.WaitUntilGone("NewAnimation.Close"));
		CHECK(blender.GetClipName("Nod") == "(none)");
	}

	TEST_CASE("Enter in a name nobody typed over confirms New Animation, also in the mirrored clip's name")
	{
		for (const char* field : { "NewAnimation.Name", "NewAnimation.MirrorName" })
		{
			CAPTURE(field);
			BlenderEditor blender;
			HarnessEditor& editor = blender.Editor;
			blender.RightClickInBrowser(blender.Model);
			REQUIRE(editor.Click("ContentBrowser.Menu.NewAnimation"));
			REQUIRE(blender.WaitFor("NewAnimation.PoseInBlender"));
			// While the button is off, Enter does nothing either.
			REQUIRE(editor.Click("NewAnimation.Name"));
			blender.Press(ImGuiKey_Enter);
			CHECK_FALSE(IsEnabled("NewAnimation.PoseInBlender"));
			CHECK_FALSE(UI::ItemProbe::Find("NewAnimation.Posing"));

			REQUIRE(editor.Click("NewAnimation.Use"));
			REQUIRE(editor.Click("NewAnimation.Use.stepLeft"));
			REQUIRE(blender.Wait([]() { return IsEnabled("NewAnimation.PoseInBlender"); }));
			REQUIRE(editor.Click(field));
			editor.Frames(1);
			// Escape leaves the field, and only that.
			blender.Press(ImGuiKey_Escape);
			CHECK(IsEnabled("NewAnimation.PoseInBlender"));
			REQUIRE(editor.Click(field));
			editor.Frames(1);
			blender.Press(ImGuiKey_Enter);
			CHECK(blender.WaitFor("NewAnimation.Posing"));
		}
	}

	TEST_CASE("Enter in the proposed name adds the mirrored clip, and in a clip's present name renames nothing")
	{
		BlenderEditor blender;
		HarnessEditor& editor = blender.Editor;
		blender.Inspect(blender.Model);
		REQUIRE(blender.WaitFor("AssetInspector.Clips.Wave"));
		blender.RightClick("AssetInspector.Clips.Wave");
		REQUIRE(editor.Click("AssetInspector.ClipMenu.Mirror"));
		REQUIRE(blender.WaitFor("ClipName.Confirm"));
		// The field has the keyboard as the dialog opens.
		REQUIRE(blender.Wait([]() { return ImGui::GetIO().WantTextInput; }));
		CHECK(GetText("ClipName.Name") == "WaveMirrored");
		blender.Press(ImGuiKey_Enter);
		REQUIRE(blender.WaitUntilGone("ClipName.Confirm"));
		REQUIRE(blender.WaitFor("AssetInspector.Clips.WaveMirrored"));

		blender.RightClick("AssetInspector.Clips.WaveMirrored");
		REQUIRE(editor.Click("AssetInspector.ClipMenu.Rename"));
		REQUIRE(blender.WaitFor("ClipName.Confirm"));
		REQUIRE(blender.Wait([]() { return ImGui::GetIO().WantTextInput; }));
		blender.Press(ImGuiKey_Enter);
		CHECK(UI::ItemProbe::Find("ClipName.Confirm"));
		CHECK_FALSE(IsEnabled("ClipName.Confirm"));
		blender.Press(ImGuiKey_Escape);
		CHECK(blender.WaitUntilGone("ClipName.Confirm"));
	}

	TEST_CASE("The Asset tab edits, mirrors, renames, goes back to and removes clips")
	{
		BlenderEditor blender;
		HarnessEditor& editor = blender.Editor;
		blender.Inspect(blender.Model);
		CHECK(IsEnabled("AssetInspector.NewAnimation"));
		REQUIRE(editor.Click("AssetInspector.EditInBlender"));
		REQUIRE(blender.Wait([&]() { return ReadAsked(blender.GetFolder()).has_value(); }));
		REQUIRE(blender.Wait([&]() { return !editor.Context().GetBlenderBridge().IsBusy(); }));
		blender.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); }, { "Wave" });
		REQUIRE(blender.Wait([&]() { return GetText("AssetInspector.Clips.Wave").find("from Blender") != std::string::npos; }));

		blender.RightClick("AssetInspector.Clips.Wave");
		// Nothing steps in it: the menu says why it moves nobody.
		REQUIRE(blender.Wait([]() { return GetText("AssetInspector.ClipMenu.UseForMovement").find("It cannot move a character.") == 0; }));
		CHECK_FALSE(IsEnabled("AssetInspector.ClipMenu.UseForMovement"));
		CHECK(IsEnabled("AssetInspector.ClipMenu.Play"));
		// Use... asks what it is for.
		REQUIRE(editor.Click("AssetInspector.ClipMenu.Use"));
		REQUIRE(blender.WaitFor("UseClip.Confirm"));
		CHECK(GetText("UseClip.As.Gesture") == "Chosen");
		CHECK_FALSE(IsEnabled("UseClip.As.Moving"));
		CHECK_FALSE(GetText("UseClip.Target").empty());
		editor.Frames(2);
		REQUIRE(editor.Click("UseClip.Cancel"));
		REQUIRE(blender.WaitUntilGone("UseClip.Confirm"));
		blender.RightClick("AssetInspector.Clips.Wave");
		REQUIRE(editor.Click("AssetInspector.ClipMenu.Mirror"));
		REQUIRE(blender.WaitFor("ClipName.Confirm"));
		CHECK(GetText("ClipName.Name") == "WaveMirrored");
		REQUIRE(editor.ReplaceText("ClipName.Name", "Swing"));
		REQUIRE(editor.Click("ClipName.Confirm"));
		// Refused: the dialog stays with the reason.
		REQUIRE(blender.WaitFor("ClipName.Error"));
		REQUIRE(editor.ReplaceText("ClipName.Name", "WaveLeft"));
		REQUIRE(editor.Click("ClipName.Confirm"));
		REQUIRE(blender.WaitUntilGone("ClipName.Confirm"));
		REQUIRE(blender.WaitFor("AssetInspector.Clips.WaveLeft"));

		// What a mirrored clip follows cannot go, and says so instead of failing.
		blender.RightClick("AssetInspector.Clips.Wave");
		REQUIRE(UI::ItemProbe::Find("AssetInspector.ClipMenu.Remove"));
		CHECK(IsEnabled("AssetInspector.ClipMenu.Remove")); // Back to the model's own Wave, which the mirrored one follows then
		CHECK(IsEnabled("AssetInspector.ClipMenu.GoBack"));
		blender.Press(ImGuiKey_Escape);
		blender.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Kick", 40.0f)); }, { "Wave", "Kick" });
		REQUIRE(blender.WaitFor("AssetInspector.Clips.Kick"));
		REQUIRE(editor.RunToCompletion("clip.mirror", { { "clip", UUIDToJson(blender.GetClip("Kick")) }, { "name", "KickRight" } }).is_object());
		REQUIRE(blender.WaitFor("AssetInspector.Clips.KickRight"));
		blender.RightClick("AssetInspector.Clips.Kick");
		CHECK_FALSE(IsEnabled("AssetInspector.ClipMenu.Remove"));
		CHECK(GetText("AssetInspector.ClipMenu.Remove") == "KickRight is mirrored from it: remove that one first");
		REQUIRE(blender.Wait([]() { return !IsEnabled("AssetInspector.ClipMenu.GoBack"); }));
		CHECK(GetText("AssetInspector.ClipMenu.GoBack") == "No earlier version of Kick is kept on this machine");
		blender.Press(ImGuiKey_Escape);

		// A mirrored clip follows another one: that one is offered, and one of its own apart from it.
		blender.RightClick("AssetInspector.Clips.WaveLeft");
		CHECK(IsEnabled("AssetInspector.ClipMenu.EditInBlender"));
		CHECK(IsEnabled("AssetInspector.ClipMenu.Detach"));
		CHECK_FALSE(IsEnabled("AssetInspector.ClipMenu.Mirror"));
		REQUIRE(editor.Click("AssetInspector.ClipMenu.Rename"));
		REQUIRE(blender.WaitFor("ClipName.Confirm"));
		CHECK_FALSE(IsEnabled("ClipName.Confirm"));
		REQUIRE(editor.ReplaceText("ClipName.Name", "Waving"));
		REQUIRE(editor.Click("ClipName.Confirm"));
		REQUIRE(blender.WaitFor("AssetInspector.Clips.Waving"));
		blender.RightClick("AssetInspector.Clips.Waving");
		REQUIRE(editor.Click("AssetInspector.ClipMenu.Remove"));
		REQUIRE(blender.WaitUntilGone("AssetInspector.Clips.Waving"));

		blender.RightClick("AssetInspector.Clips.Swing");
		CHECK_FALSE(IsEnabled("AssetInspector.ClipMenu.Remove"));
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.ClipMenu.GoBack"));
		blender.Press(ImGuiKey_Escape);

		// The clip itself in the Asset tab.
		blender.Inspect(blender.GetClip("Wave"));
		REQUIRE(editor.Click("AssetInspector.PlayClip"));
		REQUIRE(blender.Wait([&]() { return editor.Context().GetClipPlayback().IsPlaying(); }));
		REQUIRE(editor.Click("AssetInspector.PlayClip"));
		REQUIRE(blender.Wait([&]() { return !editor.Context().GetClipPlayback().IsPlaying(); }));
		CHECK(GetText("AssetInspector.Clip.Origin").find("From Blender") != std::string::npos);
		REQUIRE(editor.Click("AssetInspector.MoreAnimation"));
		REQUIRE(editor.Click("AssetInspector.Menu.GoBack"));
		CHECK(blender.WaitUntilGone("AssetInspector.Clip.Origin"));
		CHECK(blender.GetClipName("Wave") == "Wave");
	}

	TEST_CASE("The notes' buttons and the Hierarchy's Animation menu do what they say")
	{
		BlenderEditor blender;
		HarnessEditor& editor = blender.Editor;
		editor.RunToCompletion("blender.edit", { { "asset", UUIDToJson(blender.Model) }, { "open", false } });
		const nlohmann::json placed = editor.RunToCompletion("asset.place", { { "asset", UUIDToJson(blender.Model) }, { "point", { 0, 0, 0 } } });
		// A save of another program waits.
		ChangeFakeBlend(blender.GetBlend(), [](FakeBlend& blend) { blend.Set(FakeAction::Turn("Wave", 40.0f)); });
		blender.Inspect(blender.Model);
		REQUIRE(blender.WaitFor("AssetInspector.Note.changed"));
		editor.Context().SetInspectedAsset(UUID::Null());

		// The character in the scene leads to its model: Bring In takes it and shows the Asset tab.
		editor.Layer->GetPanels().Focus(EditorPanels::c_Hierarchy);
		SceneHierarchyPanel* hierarchy = editor.Layer->GetPanels().Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		const Entity character = editor.Context().GetActiveScene()->GetEntityByUUID(UUIDFromJson(placed["id"]).value());
		REQUIRE(character);
		// Selected elsewhere, it is scrolled into the Hierarchy's view.
		editor.RunToCompletion("selection.set", { { "entities", { placed["id"] } } });
		editor.Frames(3);
		const std::optional<SceneHierarchyPanel::RowRect> row = hierarchy->FindRowRect(character.GetUUID());
		REQUIRE(row);
		blender.RightClick(ImVec2((row->Min.x + row->Max.x) * 0.5f, (row->Min.y + row->Max.y) * 0.5f));
		REQUIRE(editor.Click("Hierarchy.Animation"));
		editor.Frames(2);
		CHECK(IsEnabled("Hierarchy.Animation.EditInBlender"));
		CHECK(IsEnabled("Hierarchy.Animation.ShowBlend"));
		REQUIRE(editor.Click("Hierarchy.Animation.BringIn"));
		REQUIRE(blender.Wait([&]() { return GetText("AssetInspector.Clips.Wave").find("from Blender") != std::string::npos; }));
		CHECK(editor.Context().GetInspectedAsset() == blender.Model);
		CHECK(blender.WaitUntilGone("AssetInspector.Note.changed"));

		// Left alone.
		ChangeFakeBlend(blender.GetBlend(), [](FakeBlend& blend) { blend.Set(FakeAction::Turn("Swing", 60.0f)); blend.WholeObject = { "Slide" }; });
		REQUIRE(blender.WaitFor("AssetInspector.Note.changed"));
		REQUIRE(editor.Click("AssetInspector.Note.changed.bringIn"));
		REQUIRE(blender.WaitFor("AssetInspector.Note.wholeObject"));
		REQUIRE(editor.Click("AssetInspector.Note.wholeObject.leave"));
		CHECK(blender.WaitUntilGone("AssetInspector.Note.wholeObject"));
	}

	TEST_CASE("Showing the Blender file a project names never runs what the project put in its place")
	{
		BlenderEditor blender;
		HarnessEditor& editor = blender.Editor;
		const std::filesystem::path models = blender.GetBlend().parent_path();
		REQUIRE(FileSystem::WriteText(models / "Run.bat", "@echo ran> \"%~dp0Ran.txt\"\n"));
		ModelClipFile clips;
		clips.Blend = "Run.bat/Hero.blend"; // A relative path to a .blend, whose folder is a program
		REQUIRE(FileSystem::WriteBytes(models / "Arm.gltf.stkeys", clips.Serialize()));
		editor.RunToCompletion("asset.reimport", { { "asset", UUIDToJson(blender.Model) } });
		blender.Inspect(blender.Model);
		REQUIRE(blender.WaitFor("AssetInspector.BlenderFile"));
		REQUIRE(editor.Click("AssetInspector.BlenderFile"));
		blender.RightClickInBrowser(blender.Model);
		REQUIRE(editor.Click("ContentBrowser.Menu.ShowBlend"));
		const auto start = std::chrono::steady_clock::now();
		REQUIRE(editor.FramesUntil([&]() { return std::chrono::steady_clock::now() - start > std::chrono::seconds(1); }, std::chrono::seconds(30)));
		CHECK_FALSE(FileSystem::Exists(models / "Ran.txt"));
	}

	TEST_CASE("A model without bones says why it cannot be posed, and without a Blender the dialog says what to do")
	{
		BlenderEditor blender(false);
		HarnessEditor& editor = blender.Editor;
		const AssetHandle chest = blender.Assets().FindAssetByPath("Models/Chest.gltf");
		REQUIRE(chest.IsValid());
		blender.Inspect(chest);
		CHECK_FALSE(IsEnabled("AssetInspector.EditInBlender"));
		CHECK_FALSE(IsEnabled("AssetInspector.NewAnimation"));
		blender.RightClickInBrowser(chest);
		CHECK_FALSE(IsEnabled("ContentBrowser.Menu.EditInBlender"));
		CHECK(GetText("ContentBrowser.Menu.EditInBlender").find("has no bones") != std::string::npos);
		blender.Press(ImGuiKey_Escape);
		CHECK(BlenderBridge::DescribeUnavailable(editor.Context(), blender.Assets().FindAssetByPath("Models/Moves.gltf")).find("only animations") != std::string::npos);

		blender.RightClickInBrowser(blender.Model);
		REQUIRE(editor.Click("ContentBrowser.Menu.NewAnimation"));
		REQUIRE(blender.WaitFor("NewAnimation.NoBlender"));
		CHECK_FALSE(IsEnabled("NewAnimation.PoseInBlender"));
		blender.Press(ImGuiKey_Escape);
		REQUIRE(blender.WaitUntilGone("NewAnimation.PoseInBlender"));
		// The command itself says it too, and leaves nothing.
		blender.Inspect(blender.Model);
		REQUIRE(editor.Click("AssetInspector.EditInBlender"));
		REQUIRE(blender.Wait([&]() { return !editor.Context().GetNotifications().IsEmpty(); }));
		CHECK_FALSE(FileSystem::Exists(blender.GetBlend()));
	}

	TEST_CASE("The clip timeline and a graph's Clip node open their clip in Blender, at the playhead")
	{
		BlenderEditor blender;
		HarnessEditor& editor = blender.Editor;
		const nlohmann::json setup = editor.RunToCompletion("clip.create", { { "path", "Animations/Wave.stclip" }, { "source", UUIDToJson(blender.GetClip("Wave")) } });
		LoadAllAssets(blender.Assets());
		editor.Context().SetInspectedAsset(UUIDFromJson(setup["asset"]).value());
		editor.Layer->GetPanels().Focus(EditorPanels::c_ClipTimeline);
		REQUIRE(blender.WaitFor("ClipTimeline.Blender"));
		ClipTimelinePanel* timeline = editor.Layer->GetPanels().Get<ClipTimelinePanel>(EditorPanels::c_ClipTimeline);
		REQUIRE(timeline);
		editor.Frames(3);
		const std::optional<UI::ItemProbe::Item> ruler = UI::ItemProbe::Find("ClipTimeline.Ruler");
		REQUIRE(ruler);
		editor.ClickAt(ImVec2(timeline->GetTimeline().GetTimeX(0.5f), ruler->GetCenter().y));
		editor.Frames(3);
		REQUIRE(timeline->GetTimeline().GetPlayhead() == doctest::Approx(0.5f).epsilon(0.02));
		REQUIRE(editor.Click("ClipTimeline.Blender"));
		editor.Frames(1);
		CHECK(IsEnabled("ClipTimeline.Menu.Play"));
		REQUIRE(editor.Click("ClipTimeline.Menu.EditInBlender"));
		REQUIRE(blender.Wait([&]() { return ReadAsked(blender.GetFolder()).has_value() && !editor.Context().GetBlenderBridge().IsBusy(); }));
		CHECK(ReadAsked(blender.GetFolder()).value()["clip"] == "Wave");
		CHECK(ReadAsked(blender.GetFolder()).value()["frame"] == 12); // Half a second at the file's 24 frames

		const AssetHandle graph = blender.Assets().FindAssetByPath("Animations/ArmGraph.stanimator");
		const Ref<AnimationController> controller = blender.Assets().GetAsset<AnimationController>(graph);
		REQUIRE((controller && controller->IsGraph()));
		std::string node;
		AssetHandle clip = UUID::Null();
		for (const AnimationGraphNode& candidate : controller->GetGraphData()->Graphs[0].Nodes)
		{
			if (candidate.Type != "Clip")
				continue;
			node = candidate.Id;
			for (const PropertyValue& value : candidate.Properties)
			{
				if (const AssetHandle* handle = std::get_if<AssetHandle>(&value))
					clip = *handle;
			}
		}
		const std::optional<AssetMetadata> metadata = blender.Assets().GetMetadata(clip);
		REQUIRE((metadata && metadata->IsSubAsset()));
		const std::string key = metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size());
		REQUIRE_FALSE(node.empty());
		editor.Context().SetInspectedAsset(graph);
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_Graph);
		AnimationGraphPanel* panel = editor.Layer->GetPanels().Get<AnimationGraphPanel>(AnimationGraphPanels::c_Graph);
		REQUIRE(panel);
		REQUIRE(blender.Wait([&]() { return panel->GetCanvas().FindNodeRect(node).has_value(); }));
		editor.Frames(3);
		const auto rect = panel->GetCanvas().FindNodeRect(node).value();
		blender.RightClick(ImVec2((rect.first.x + rect.second.x) * 0.5f, rect.first.y + ImGui::GetFontSize() * 0.5f));
		CHECK(GetText("AnimationGraph.Menu.Header") == node);
		CHECK(IsEnabled("AnimationGraph.Menu.Play"));
		const int64_t before = ReadAsked(blender.GetFolder()).value().value("id", int64_t(0));
		REQUIRE(editor.Click("AnimationGraph.Menu.EditInBlender"));
		const std::filesystem::path folder = blender.GetFolder();
		REQUIRE(blender.Wait([&]() { return ReadAsked(folder).value_or(nlohmann::json::object()).value("id", int64_t(0)) > before && !editor.Context().GetBlenderBridge().IsBusy(); }));
		CHECK(ReadAsked(blender.GetFolder()).value()["clip"] == key);
	}
}
