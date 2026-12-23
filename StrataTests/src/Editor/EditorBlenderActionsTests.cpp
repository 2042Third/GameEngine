#include <doctest/doctest.h>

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
#include "EditorLayer.h"
#include "Panels/AnimationGraphPanel.h"
#include "Panels/ClipTimelinePanel.h"
#include "Panels/ContentBrowserPanel.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/PropertyJson.h>

#include <chrono>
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
		AssetHandle Model = UUID::Null();

		explicit BlenderEditor(bool hasBlender = true, const ImGuiHarness::Specification& specification = { ImVec2(1600.0f, 1400.0f), 1.0f })
			: Editor(specification, MakeOptions(Directory, hasBlender))
		{
			Editor.Frames(3);
			Model = Editor.Context().GetAssetManager()->FindAssetByPath("Models/Arm.gltf");
			REQUIRE(Model.IsValid());
		}

		~BlenderEditor() { CloseFakeWindow(GetFolder()); }

		EditorAssetManager& Assets() { return *Editor.Context().GetAssetManager(); }
		std::filesystem::path GetFolder() { return BlenderWindow::GetFolder(Editor.Context().GetProject()->GetProjectDirectory(), Model); }
		std::filesystem::path GetBlend() { return Assets().GetAbsolutePath(Model).parent_path() / "Arm.blend"; }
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

		// What it is for fills in the rest, but never over what was typed.
		CHECK(GetText("NewAnimation.Use") == "Moving: step left");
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
		CHECK(GetText("NewAnimation.MirrorName") == "StrafeLeft");

		REQUIRE(editor.Click("NewAnimation.PoseInBlender"));
		REQUIRE(blender.WaitFor("NewAnimation.Posing"));
		CHECK(ReadAsked(blender.GetFolder()).value()["clip"] == "Sidestep");
		blender.Save([](FakeBlend& blend) { blend.Set(FakeAction::Turn("Sidestep", 40.0f)); }, { "Sidestep" });
		REQUIRE(blender.WaitFor("NewAnimation.Arrived"));
		CHECK(GetText("NewAnimation.Arrived") == "Sidestep");
		REQUIRE(blender.WaitFor("NewAnimation.Note.unused"));
		CHECK(GetText("NewAnimation.Note.unused").find("Sidestep") != std::string::npos);
		CHECK(GetText("NewAnimation.Note.unused").find("StrafeLeft") != std::string::npos);
		REQUIRE(editor.Click("NewAnimation.Note.unused.play"));
		CHECK(blender.Wait([&]() { return editor.Context().GetClipPlayback().IsPlaying(); }));
		CHECK(editor.Context().GetClipPlayback().GetClip() == blender.GetClip("Sidestep"));
		REQUIRE(editor.Click("NewAnimation.Close"));
		REQUIRE(blender.WaitUntilGone("NewAnimation.Arrived"));

		// The Asset tab says it until something uses the clip.
		blender.Inspect(blender.Model);
		CHECK(UI::ItemProbe::Find("AssetInspector.Note.unused"));
		CHECK(GetText("AssetInspector.Clips.Sidestep").find("new, not used yet") != std::string::npos);
		CHECK(GetText("AssetInspector.Clips.Wave").find("not used") == std::string::npos);
		CHECK(UI::ItemProbe::Find("AssetInspector.BlenderFile"));
		editor.RunToCompletion("animation.createController", { { "path", "Animations/Uses.stanimator" }, { "states", nlohmann::json::array({
			{ { "Name", "Right" }, { "Clip", UUIDToJson(blender.GetClip("Sidestep")) } }, { { "Name", "Left" }, { "Clip", UUIDToJson(blender.GetClip("StrafeLeft")) } } }) } });
		CHECK(blender.WaitUntilGone("AssetInspector.Note.unused"));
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
		CHECK(IsEnabled("AssetInspector.ClipMenu.Play"));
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
		REQUIRE(editor.Click("AssetInspector.MoreAnimation"));
		REQUIRE(editor.Click("AssetInspector.Menu.GoBack"));
		CHECK(blender.Wait([&]() { return !FileSystem::Exists(blender.Assets().GetAbsolutePath(blender.Model).string() + ".stkeys")
			|| GetText("AssetInspector.Clip.Origin") == "(not drawn)"; }));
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
		editor.Frames(3);
		REQUIRE(editor.Click("ClipTimeline.Blender"));
		editor.Frames(1);
		CHECK(IsEnabled("ClipTimeline.Menu.Play"));
		REQUIRE(UI::ItemProbe::Find("ClipTimeline.Menu.EditInBlender"));
		blender.Press(ImGuiKey_Escape);

		const AssetHandle graph = blender.Assets().FindAssetByPath("Animations/ArmGraph.stanimator");
		const Ref<AnimationController> controller = blender.Assets().GetAsset<AnimationController>(graph);
		REQUIRE((controller && controller->IsGraph()));
		std::string node;
		for (const AnimationGraphNode& candidate : controller->GetGraphData()->Graphs[0].Nodes)
		{
			if (candidate.Type == "Clip")
				node = candidate.Id;
		}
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
		REQUIRE(editor.Click("AnimationGraph.Menu.EditInBlender"));
		REQUIRE(blender.Wait([&]() { return FileSystem::Exists(BlenderWindow::GetDirectory()) && !editor.Context().GetBlenderBridge().IsBusy(); }));
	}
}
