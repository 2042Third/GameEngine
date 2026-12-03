#include <doctest/doctest.h>

#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Panels/AnimationGraphPanel.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>

using namespace Strata;
using namespace Strata::Tests;

// The skeleton's joints where the editor names one: the inspector's AttachToJoint, and the bone mask overlay of an animator
// nothing poses. The feature project's Arm Rig has the arm skeleton (Shoulder, Elbow, Wrist); Arm Tip attaches to its Wrist.
namespace
{

	constexpr AssetHandle c_ArmGraph = UUID(0xF7A0000000000013ull);

	std::string ProbeText(std::string_view probe)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probe);
		REQUIRE_MESSAGE(item.has_value(), "No item ", probe);
		return item->Text;
	}

	std::string FindEntity(HarnessEditor& editor, std::string_view name)
	{
		const nlohmann::json found = editor.Run("entity.find", { { "name", name } });
		REQUIRE(found["entities"].size() == 1);
		return found["entities"][0].get<std::string>();
	}

}

TEST_SUITE("Editor.UI.Inspector")
{
	TEST_CASE("AttachToJoint's Joint is picked from the animator's skeleton, one undo step per choice")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorAttachToJointPicker"));
		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*editor.Context().GetAssetManager());
		const std::string tip = FindEntity(editor, "Arm Tip");
		editor.Run("selection.set", { { "entities", { tip } } });
		editor.Layer->GetPanels().Focus(EditorPanels::c_Inspector);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Inspector.AttachToJoint.Joint").has_value(); }));
		CHECK(ProbeText("Inspector.AttachToJoint.Joint") == "Wrist");
		const Entity entity = editor.Context().GetEditScene()->GetEntityByUUID(UUID::FromString(tip).value());
		REQUIRE(entity);

		const size_t steps = editor.Context().GetUndoStack().GetHistory().size();
		REQUIRE(editor.Click("Inspector.AttachToJoint.Joint"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Inspector.AttachToJoint.Joint.Item.Elbow").has_value(); }));
		CHECK(UI::ItemProbe::Find("Inspector.AttachToJoint.Joint.Item.Shoulder").has_value());
		REQUIRE(editor.Click("Inspector.AttachToJoint.Joint.Item.Elbow"));
		editor.Frames(2);
		CHECK(entity.GetComponent<AttachToJointComponent>().Joint == "Elbow");
		CHECK(editor.Context().GetUndoStack().GetHistory().size() == steps + 1);
		CHECK(ProbeText("Inspector.AttachToJoint.Joint") == "Elbow");

		editor.RunToCompletion("edit.undo");
		editor.Frames(2);
		CHECK(entity.GetComponent<AttachToJointComponent>().Joint == "Wrist");

		// Without an animator there are no joints to offer: the name is typed.
		editor.Run("component.set", { { "entities", { tip } }, { "component", "AttachToJoint" }, { "values", { { "Animator", UUIDToJson(UUID::Null()) } } } });
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.AttachToJoint.Joint"));
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.AttachToJoint.Joint.Item.Elbow").has_value());
		CHECK(ImGui::GetIO().WantTextInput);
	}
}

TEST_SUITE("Editor.UI.AnimationGraph")
{
	TEST_CASE("The Scene view shows the bone mask on the edit pose of an animator nothing previews, and the Bone Masks panel says so")
	{
		HarnessEditor editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject("EditorBoneMaskRestPose"));
		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().IsSceneLoading(); }));
		LoadAllAssets(*editor.Context().GetAssetManager());
		const std::string rig = FindEntity(editor, "Arm Rig");
		editor.Run("selection.set", { { "entities", { rig } } });
		editor.Run("animgraph.setBoneMask", { { "controller", UUIDToJson(c_ArmGraph) }, { "name", "Upper" }, { "mask", { { "Default", 1.0 } } } });
		REQUIRE(editor.Context().SetInspectedAsset(c_ArmGraph));
		editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_BoneMasks);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.BoneMasks.Mask").has_value(); }));
		AnimationGraphPanel* graph = editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
		REQUIRE(graph != nullptr);
		graph->GetState().SetBoneMask("Upper");

		// Nothing previews or plays: the joints stand in the edit pose (the rest pose), colored by the mask, and the panel says
		// how to see them move.
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Viewport.BoneMask").has_value()
			&& UI::ItemProbe::Find("Viewport.BoneMask")->Text.starts_with("Upper "); }));
		CHECK(ProbeText("AnimationGraph.BoneMasks.ViewportHint").find("preview the graph from Parameters") != std::string::npos);

		// A preview poses it: the hint goes.
		editor.RunToCompletion("animation.preview", { { "entity", rig }, { "state", "Wave" }, { "time", 0.5 } });
		REQUIRE(editor.FramesUntil([]() { return !UI::ItemProbe::Find("AnimationGraph.BoneMasks.ViewportHint").has_value(); }));
		CHECK(UI::ItemProbe::Find("Viewport.BoneMask").has_value());

		// Nothing selected: the panel says to select an animator (the mask's skeleton is chosen in the panel meanwhile).
		editor.RunToCompletion("animation.preview", { { "entity", rig }, { "stop", true } });
		graph->GetState().SetMaskSkeleton(editor.Context().GetEditScene()->GetEntityByUUID(UUID::FromString(rig).value())
			.GetComponent<AnimatorComponent>().Skeleton);
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.BoneMasks.ViewportHint").has_value(); }));
		CHECK(ProbeText("AnimationGraph.BoneMasks.ViewportHint").starts_with("Select an entity with an Animator"));
	}
}
