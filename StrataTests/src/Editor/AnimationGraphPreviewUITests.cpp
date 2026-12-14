#include <doctest/doctest.h>

#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/EditorCommands.h"
#include "EditorLayer.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Panels/AnimationGraphPanel.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/AnimationGraphPreview.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Animation/AnimationTypes.h>
#include <Strata/Core/UUID.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The graph editor's preview: the Parameters panel runs the edited graph live on the selected animator through the edited
// scene's AnimationPreview (the runtime stream's live request) with the panel's preview values.
namespace
{

	constexpr AssetHandle c_ArmGraph = UUID(0xF7A0000000000013ull);

	// The feature project with its scene open, the Graph Rig (an animator of ArmGraph) selected and ArmGraph's Parameters
	// panel shown.
	struct PreviewEditor
	{
		explicit PreviewEditor(const char* name)
			: Editor({ ImVec2(1600.0f, 900.0f), 1.0f }, WithFeatureProject(name))
		{
			Editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" } });
			REQUIRE(Editor.FramesUntil([&]() { return !Editor.Context().IsSceneLoading(); }));
			LoadAllAssets(*Editor.Context().GetAssetManager());
			Rig = Editor.Run("entity.find", { { "name", "Graph Rig" } })["entities"][0].get<std::string>();
			Editor.Run("selection.set", { { "entities", { Rig } } });
			REQUIRE(Editor.Context().SetInspectedAsset(c_ArmGraph));
			Editor.Layer->GetPanels().Focus(AnimationGraphPanels::c_Parameters);
			Panel = Editor.Layer->GetPanels().Get<AnimationGraphParametersPanel>(AnimationGraphPanels::c_Parameters);
			REQUIRE(Panel != nullptr);
			Graph = Editor.Layer->GetPanels().Get<AnimationGraphPanel>(EditorPanels::c_AnimationGraph);
			REQUIRE(Graph != nullptr);
		}

		Entity GetRig() { return Editor.Context().GetEditScene()->GetEntityByUUID(UUIDFromJson(Rig).value_or(UUID::Null())); }
		AnimationPreview& Preview() { return Editor.Context().GetAnimationPreview(); }

		bool HasLiveRequest()
		{
			const Entity rig = GetRig();
			for (const auto& [handle, request] : Preview().GetRequests())
			{
				if (handle == rig.GetHandle() && request.Live)
					return true;
			}
			return false;
		}

		// The value the running graph was given for a parameter (null while none runs).
		const AnimationPreviewParameter* FindLiveValue(std::string_view name)
		{
			const std::vector<AnimationPreviewParameter>* values = Preview().GetLiveValues(GetRig());
			if (!values)
				return nullptr;
			for (const AnimationPreviewParameter& value : *values)
			{
				if (value.Name == name)
					return &value;
			}
			return nullptr;
		}

		void SetPreviewValue(std::string_view name, bool value)
		{
			AnimationGraphPreviewValue* preview = Graph->GetState().FindPreviewValue(name);
			REQUIRE(preview != nullptr);
			preview->Bool = value;
			Graph->GetState().MarkPreviewChanged();
		}

		HarnessEditor Editor;
		std::string Rig;
		AnimationGraphParametersPanel* Panel = nullptr;
		AnimationGraphPanel* Graph = nullptr;
	};

}

TEST_SUITE("Editor.UI.AnimationGraphPreview")
{
	TEST_CASE("The Parameters panel runs the graph live on the selected animator, and preview values reach the running graph")
	{
		PreviewEditor editor("EditorAnimationGraphPreviewLive");
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.HasLiveRequest(); }));
		CHECK(editor.Panel->GetPreview().GetPreviewedEntity() == UUIDFromJson(editor.Rig).value_or(UUID::Null()));
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.Preview().GetStatus(editor.GetRig()) == AnimationPreview::Status::Posed; }));

		// A changed value reaches the graph that runs (Raised is true by default): the preview is not set again from its start.
		REQUIRE(editor.FindLiveValue("Raised") != nullptr);
		CHECK(editor.FindLiveValue("Raised")->Value.Bool);
		editor.SetPreviewValue("Raised", false);
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.FindLiveValue("Raised") && !editor.FindLiveValue("Raised")->Value.Bool; }));
		CHECK(editor.HasLiveRequest());

		// Paused, the graph updates only when given something: a fired trigger is given once, consumed, and shows "Fire"
		// again; fired again, it is given again.
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Preview.Pause").has_value());
		editor.Editor.ClickAt(UI::ItemProbe::Find("AnimationGraph.Preview.Pause")->GetCenter());
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.Preview().IsPaused(editor.GetRig()); }));
		editor.Editor.Frames(2);
		for (int fire = 0; fire < 2; fire++)
		{
			CAPTURE(fire);
			const uint64_t updates = editor.Preview().GetStats().GraphUpdates;
			editor.SetPreviewValue("Swing", true);
			REQUIRE(editor.Editor.FramesUntil([&]() { return !editor.Graph->GetState().FindPreviewValue("Swing")->Bool; }));
			CHECK(editor.Preview().GetStats().GraphUpdates == updates + 1);
			REQUIRE(editor.FindLiveValue("Swing") != nullptr);
			CHECK_FALSE(editor.FindLiveValue("Swing")->Value.Bool);
		}

		// Step advances the paused graph by one update.
		const uint64_t updates = editor.Preview().GetStats().GraphUpdates;
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Preview.Step").has_value());
		editor.Editor.ClickAt(UI::ItemProbe::Find("AnimationGraph.Preview.Step")->GetCenter());
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.Preview().GetStats().GraphUpdates > updates; }));
		editor.Editor.Frames(2);
		CHECK(editor.Preview().GetStats().GraphUpdates == updates + 1);
		CHECK(editor.Preview().IsPaused(editor.GetRig()));
	}

	TEST_CASE("A running graph preview keeps the editor at its busy frame rate, and a paused one lets it idle")
	{
		PreviewEditor editor("EditorAnimationGraphPreviewBusy");
		// The feature scene's effects play in the Scene view (Play All) and keep the editor at its busy rate; this checks other
		// activity, so only the selection's effects play (none is selected).
		editor.Editor.Run("vfx.preview", { { "all", false } });
		REQUIRE(editor.Editor.Layer->IsThrottlingEnabled());
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.HasLiveRequest(); }));
		// Seconds without input or commands: the graph still plays, so the editor does not idle (it would show the pose
		// at the idle rate).
		editor.Editor.Frames(3, 1.0f);
		CHECK_FALSE(editor.Editor.Layer->IsIdle());
		CHECK(editor.Preview().IsAnimating());

		// Paused, nothing moves: the editor idles once the click is old enough.
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Preview.Pause").has_value());
		editor.Editor.ClickAt(UI::ItemProbe::Find("AnimationGraph.Preview.Pause")->GetCenter());
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.Preview().IsPaused(editor.GetRig()); }));
		CHECK_FALSE(editor.Preview().IsAnimating());
		editor.Editor.Frames(3, 1.0f);
		CHECK(editor.Editor.Layer->IsIdle());
	}

	TEST_CASE("The graph preview ends when the selection leaves the controller's animators, when switched off and when the panel closes")
	{
		PreviewEditor editor("EditorAnimationGraphPreviewEnds");
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.HasLiveRequest(); }));

		// An animator of another controller: no preview, and the panel says why.
		const std::string other = editor.Editor.Run("entity.find", { { "name", "Arm Rig" } })["entities"][0].get<std::string>();
		editor.Editor.Run("selection.set", { { "entities", { other } } });
		REQUIRE(editor.Editor.FramesUntil([&]() { return !editor.HasLiveRequest(); }));
		CHECK(editor.Preview().GetCount() == 0);
		REQUIRE(editor.Editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Preview.Note").has_value(); }));
		CHECK(UI::ItemProbe::Find("AnimationGraph.Preview.Note")->Text.find("select an entity") != std::string::npos);

		// Back on the rig it runs again; a pose an agent asks for meanwhile is left alone.
		editor.Editor.Run("selection.set", { { "entities", { editor.Rig } } });
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.HasLiveRequest(); }));
		editor.Editor.RunToCompletion("animation.preview", { { "entity", editor.Rig }, { "time", 0.25 } });
		editor.Editor.Frames(3);
		CHECK_FALSE(editor.HasLiveRequest());
		CHECK(editor.Preview().GetCount() == 1);
		REQUIRE(editor.Editor.FramesUntil([]() { return UI::ItemProbe::Find("AnimationGraph.Preview.Note").has_value(); }));
		CHECK(UI::ItemProbe::Find("AnimationGraph.Preview.Note")->Text.find("Another preview") != std::string::npos);
		// Restart takes it back.
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Preview.Restart").has_value());
		editor.Editor.ClickAt(UI::ItemProbe::Find("AnimationGraph.Preview.Restart")->GetCenter());
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.HasLiveRequest(); }));

		// Switched off, the request ends; on again, it runs.
		REQUIRE(UI::ItemProbe::Find("AnimationGraph.Preview").has_value());
		editor.Editor.ClickAt(UI::ItemProbe::Find("AnimationGraph.Preview")->GetCenter());
		REQUIRE(editor.Editor.FramesUntil([&]() { return !editor.HasLiveRequest(); }));
		CHECK_FALSE(editor.Panel->GetPreview().IsEnabled());
		editor.Editor.ClickAt(UI::ItemProbe::Find("AnimationGraph.Preview")->GetCenter());
		REQUIRE(editor.Editor.FramesUntil([&]() { return editor.HasLiveRequest(); }));

		// Closed, the panel ends it.
		editor.Editor.Layer->GetPanels().SetOpen(AnimationGraphPanels::c_Parameters, false);
		REQUIRE(editor.Editor.FramesUntil([&]() { return !editor.HasLiveRequest(); }));
		CHECK(editor.Preview().GetCount() == 0);
	}

	TEST_CASE("animation.preview takes ids back as animation.info reports them, and its vectors have three numbers")
	{
		PreviewEditor editor("EditorAnimationGraphPreviewIDs");
		// The panel's preview would take the rig over: it is switched off.
		editor.Panel->GetPreview().SetEnabled(false);
		editor.Editor.Frames(2);
		editor.Editor.RunToCompletion("animation.preview", { { "entity", editor.Rig }, { "live", true }, { "parameters", { { "Stance", "Tense" } } } });
		REQUIRE(editor.FindLiveValue("Stance") != nullptr);
		const AnimationID tense = editor.FindLiveValue("Stance")->Value.ID;
		CHECK(tense == MakeAnimationID("Tense"));
		// The text animation.info gives an id ("#" and its hash) names the same id.
		const std::string reported = fmt::format("#{:016X}", tense);
		editor.Editor.RunToCompletion("animation.preview", { { "entity", editor.Rig }, { "live", true }, { "parameters", { { "Stance", "Calm" } } } });
		REQUIRE(editor.FindLiveValue("Stance") != nullptr);
		CHECK(editor.FindLiveValue("Stance")->Value.ID == MakeAnimationID("Calm"));
		editor.Editor.RunToCompletion("animation.preview", { { "entity", editor.Rig }, { "live", true }, { "parameters", { { "Stance", reported } } } });
		REQUIRE(editor.FindLiveValue("Stance") != nullptr);
		CHECK(editor.FindLiveValue("Stance")->Value.ID == tense);

		const EditorCommand* command = editor.Editor.Layer->GetCommands().Find("animation.preview");
		REQUIRE(command != nullptr);
		const nlohmann::json& values = command->Parameters["properties"]["parameters"]["additionalProperties"];
		CHECK(values["minItems"] == 3);
		CHECK(values["maxItems"] == 3);
	}
}
