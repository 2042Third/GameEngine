#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/KeymapHints.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/ViewportRuler.h"
#include "Editor/ViewportToolSettings.h"
#include "Panels/ViewportMeasureTool.h"
#include "Panels/ViewportPanel.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

// The Scene view's rulers (Editor/ViewportRuler) and the Measure tool that leaves them (Panels/ViewportMeasureTool).
namespace
{

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-4f)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	glm::vec3 ReadVec3(const nlohmann::json& value)
	{
		REQUIRE(value.is_array());
		REQUIRE(value.size() == 3);
		return glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
	}

	// Two unit cubes 4 m apart along X ("Left" at the editor camera's target, "Right"), seen from the front and above, with
	// the Measure tool on.
	class RulerRig
	{
	public:
		explicit RulerRig(float uiScale = 1.0f)
			: m_Editor(ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), uiScale }, WithFeatureProject("EditorRuler"))
		{
			m_Editor.Frames(2);
			m_Center = m_Editor.Context().GetViewport().GetCamera().GetTarget();
			m_Left = CreateCube("Left", m_Center);
			m_Right = CreateCube("Right", m_Center + glm::vec3(4.0f, 0.0f, 0.0f));
			m_Panel = m_Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(m_Panel);
			EditorCamera& camera = m_Editor.Context().GetViewport().GetCamera();
			camera.SetTarget(m_Center + glm::vec3(2.0f, 0.0f, 0.0f));
			camera.SetOrientation(20.0f, -25.0f);
			camera.SetDistance(10.0f);
			m_Editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
			m_Editor.Run("viewport.setSettings", { { "gizmo", "Measure" } });
			m_Editor.Frames(3);
			m_Editor.Context().GetUndoStack().Clear();
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		const glm::vec3& GetCenter() const { return m_Center; }
		ViewportPanel& GetPanel() { return *m_Panel; }

		// A cube's top corner nearest the camera.
		glm::vec3 GetNearTopCorner(const glm::vec3& cubeCenter)
		{
			const glm::vec3 eye = m_Editor.Context().GetViewport().GetCamera().GetPosition();
			glm::vec3 best(0.0f);
			float nearest = std::numeric_limits<float>::max();
			for (uint32_t corner = 0; corner < 8; corner++)
			{
				const glm::vec3 point = cubeCenter + glm::vec3(corner & 1 ? 0.5f : -0.5f, corner & 2 ? 0.5f : -0.5f, corner & 4 ? 0.5f : -0.5f);
				if (point.y > cubeCenter.y && glm::distance(point, eye) < nearest)
				{
					nearest = glm::distance(point, eye);
					best = point;
				}
			}
			return best;
		}

		glm::vec2 ToScreen(const glm::vec3& point)
		{
			const ViewportImageArea& image = m_Panel->GetImageArea();
			const glm::uvec2 pixels = image.GetPixelSize();
			const std::optional<ViewportView> view = ResolveSceneView(m_Editor.Context(), static_cast<float>(pixels.x) / static_cast<float>(pixels.y));
			REQUIRE(view);
			const glm::vec4 clip = view->Camera.Projection * view->Camera.View * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return image.Min + glm::vec2((ndc.x * 0.5f + 0.5f) * image.Size.x, (0.5f - ndc.y * 0.5f) * image.Size.y);
		}

		void MoveMouse(const glm::vec2& position, int frames = 1)
		{
			m_Editor.Harness.MoveMouse(ImVec2(position.x, position.y));
			m_Editor.Frames(frames);
		}

		// A left drag from one point of the screen to another in steps, Ctrl held throughout with `snap`.
		void Drag(const glm::vec2& from, const glm::vec2& to, bool snap = false)
		{
			MoveMouse(from, 2);
			if (snap)
			{
				m_Editor.Harness.SetKey(ImGuiMod_Ctrl, true);
				m_Editor.Frames(1);
			}
			m_Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			m_Editor.Frames(1);
			constexpr int c_Steps = 6;
			for (int step = 1; step <= c_Steps; step++)
				MoveMouse(from + (to - from) * (static_cast<float>(step) / static_cast<float>(c_Steps)));
			m_Editor.Frames(1);
			m_Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			m_Editor.Frames(1);
			if (snap)
				m_Editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			m_Editor.Frames(2);
		}

		ViewportMeasureTool* FindMeasureTool()
		{
			for (const Scope<ViewportTool>& tool : m_Panel->GetTools())
			{
				if (ViewportMeasureTool* measure = dynamic_cast<ViewportMeasureTool*>(tool.get()))
					return measure;
			}
			return nullptr;
		}
	private:
		UUID CreateCube(const std::string& name, const glm::vec3& position)
		{
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", name }, { "components", {
				{ "Transform", { { "Translation", { position.x, position.y, position.z } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } });
			const std::optional<UUID> id = UUIDFromJson(created["id"]);
			REQUIRE(id);
			return *id;
		}
	private:
		HarnessEditor m_Editor;
		ViewportPanel* m_Panel = nullptr;
		glm::vec3 m_Center { 0.0f };
		UUID m_Left;
		UUID m_Right;
	};

}

TEST_SUITE("Editor.Shaping.Ruler")
{
	TEST_CASE("A ruler reads its length, its runs along the axes and its slope, and is kept as JSON")
	{
		const ViewportRuler level { glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(5.0f, 2.0f, 3.0f) };
		CHECK(level.GetLength() == doctest::Approx(4.0f));
		CHECK(level.GetLengthText() == "4.00 m");
		CHECK(level.GetSlopeDegrees() == doctest::Approx(0.0f));
		CHECK(level.GetDetailText() == "rise 0.00  run 4.00 (x 4.00, z 0.00)  slope 0.0\xc2\xb0");
		// A ramp rising 1 over 1: 45 degrees, whichever way it is measured; runs are signed.
		const ViewportRuler ramp { glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f) };
		CHECK(ramp.GetSlopeDegrees() == doctest::Approx(45.0f));
		CHECK(ramp.GetLengthText() == "1.41 m");
		CHECK(ramp.GetDetailText() == "rise -1.00  run 1.00 (x 0.00, z -1.00)  slope 45.0\xc2\xb0");
		// The vertical is named as the height, whatever the person's axes: a jump to a ledge 1 m up and 2.24 m away.
		CHECK(ViewportRuler { glm::vec3(0.0f), glm::vec3(1.0f, 1.0f, -2.0f) }.GetDetailText() == "rise 1.00  run 2.24 (x 1.00, z -2.00)  slope 24.1\xc2\xb0");
		CHECK(ViewportRuler { glm::vec3(0.0f), glm::vec3(0.0f, 2.5f, 0.0f) }.GetSlopeDegrees() == doctest::Approx(90.0f));
		CHECK(ViewportRuler {}.GetSlopeDegrees() == 0.0f);
		// Runs that round to nothing never read "-0.00".
		CHECK(ViewportRuler { glm::vec3(0.0f), glm::vec3(2.0f, -0.001f, 0.0f) }.GetDetailText() == "rise 0.00  run 2.00 (x 2.00, z 0.00)  slope 0.0\xc2\xb0");

		std::string error;
		const std::optional<ViewportRuler> back = ViewportRuler::FromJson(ramp.ToJson(), &error);
		REQUIRE_MESSAGE(back, error);
		CHECK(*back == ramp);
		const nlohmann::json described = ramp.Describe();
		CHECK(described["length"].get<float>() == doctest::Approx(std::sqrt(2.0f)));
		CHECK(Near(ReadVec3(described["delta"]), glm::vec3(0.0f, -1.0f, -1.0f)));
		CHECK(described["slope"].get<float>() == doctest::Approx(45.0f));
		for (const nlohmann::json& bad : { nlohmann::json::array(), nlohmann::json { { "start", { 0, 0, 0 } } },
				 nlohmann::json { { "start", { 0, 0, 0 } }, { "end", { 0, "x", 0 } } }, nlohmann::json { { "start", { 0, 0 } }, { "end", { 0, 0, 0 } } },
				 nlohmann::json { { "start", { 0, 0, 0 } }, { "end", { 0, 1e300, 0 } } } })
		{
			CAPTURE(bad.dump());
			error.clear();
			CHECK_FALSE(ViewportRuler::FromJson(bad, &error));
			CHECK_FALSE(error.empty());
		}
		nlohmann::json tooMany = nlohmann::json::array();
		for (size_t index = 0; index <= ViewportRuler::c_MaxPerScene; index++)
			tooMany.push_back(level.ToJson());
		CHECK_FALSE(RulersFromJson(tooMany, &error));
		CHECK_FALSE(RulersFromJson(nlohmann::json::object(), &error));
		tooMany.erase(tooMany.begin());
		CHECK(RulersFromJson(tooMany)->size() == ViewportRuler::c_MaxPerScene);
	}

	TEST_CASE("viewport.addRuler, getRulers and clearRulers keep the edited scene's rulers as a view change, never an undo step")
	{
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		EditorCommandResult added = commands.Execute(context, "viewport.addRuler", { { "start", { 0.0, 0.0, 0.0 } }, { "end", { 0.0, 3.0, 4.0 } } });
		REQUIRE_MESSAGE(added.Success, added.Error);
		CHECK(added.Value["index"] == 0);
		CHECK(added.Value["count"] == 1);
		CHECK(added.Value["ruler"]["length"].get<float>() == doctest::Approx(5.0f));
		CHECK(added.Value["ruler"]["slope"].get<float>() == doctest::Approx(glm::degrees(std::atan2(3.0f, 4.0f))));
		REQUIRE(commands.Execute(context, "viewport.addRuler", { { "start", { 1.0, 0.0, 0.0 } }, { "end", { 3.0, 0.0, 0.0 } } }).Success);
		REQUIRE(commands.Execute(context, "viewport.addRuler", { { "start", { 0.0, 0.0, 0.0 } }, { "end", { 0.0, 0.0, -2.0 } } }).Success);
		CHECK(context.GetUndoStack().GetHistory().empty());
		CHECK_FALSE(context.IsSceneModified());

		EditorCommandResult got = commands.Execute(context, "viewport.getRulers", nlohmann::json::object());
		REQUIRE(got.Success);
		REQUIRE(got.Value["rulers"].size() == 3);
		CHECK(got.Value["rulers"][1]["length"].get<float>() == doctest::Approx(2.0f));
		CHECK(Near(ReadVec3(got.Value["rulers"][2]["end"]), glm::vec3(0.0f, 0.0f, -2.0f)));

		// One ruler by its place in the list: the later ones move up.
		EditorCommandResult cleared = commands.Execute(context, "viewport.clearRulers", { { "index", 1 } });
		REQUIRE_MESSAGE(cleared.Success, cleared.Error);
		REQUIRE(cleared.Value["rulers"].size() == 2);
		CHECK(Near(ReadVec3(cleared.Value["rulers"][1]["end"]), glm::vec3(0.0f, 0.0f, -2.0f)));
		const std::vector<ViewportRuler> before = context.GetViewport().GetRulers();
		for (const nlohmann::json& parameters : { nlohmann::json { { "start", { 0, 0, 0 } } }, nlohmann::json { { "end", { 0, 0, 0 } } },
				 nlohmann::json { { "start", { 0, 0 } }, { "end", { 1, 1, 1 } } }, nlohmann::json { { "start", { 0, 0, 0 } }, { "end", { 1, "x", 1 } } },
				 nlohmann::json { { "start", { -3e38, 0, 0 } }, { "end", { 3e38, 0, 0 } } } })
		{
			CAPTURE(parameters.dump());
			const EditorCommandResult refused = commands.Execute(context, "viewport.addRuler", parameters);
			CHECK_FALSE(refused.Success);
			CHECK(refused.ErrorKind == EditorCommandError::InvalidParameters);
		}
		for (const nlohmann::json& parameters : { nlohmann::json { { "index", 2 } }, nlohmann::json { { "index", -1 } }, nlohmann::json { { "index", "all" } } })
		{
			CAPTURE(parameters.dump());
			CHECK_FALSE(commands.Execute(context, "viewport.clearRulers", parameters).Success);
		}
		CHECK(context.GetViewport().GetRulers() == before);

		// All of them; and a scene keeps at most 64, a further one replacing the oldest.
		REQUIRE(commands.Execute(context, "viewport.clearRulers", nlohmann::json::object()).Success);
		CHECK(context.GetViewport().GetRulers().empty());
		for (size_t index = 0; index <= ViewportRuler::c_MaxPerScene; index++)
		{
			REQUIRE(commands.Execute(context, "viewport.addRuler", { { "start", { static_cast<double>(index), 0.0, 0.0 } },
				{ "end", { static_cast<double>(index), 1.0, 0.0 } } }).Success);
		}
		REQUIRE(context.GetViewport().GetRulers().size() == ViewportRuler::c_MaxPerScene);
		CHECK(context.GetViewport().GetRulers().front().Start.x == 1.0f);
		CHECK(context.GetViewport().GetRulers().back().Start.x == static_cast<float>(ViewportRuler::c_MaxPerScene));

		const EditorCommand* add = commands.Find("viewport.addRuler");
		const EditorCommand* get = commands.Find("viewport.getRulers");
		const EditorCommand* clear = commands.Find("viewport.clearRulers");
		REQUIRE(add);
		REQUIRE(get);
		REQUIRE(clear);
		CHECK(add->Kind == EditorCommandKind::Session);
		CHECK(get->Kind == EditorCommandKind::Query);
		CHECK(clear->Kind == EditorCommandKind::Session);
	}

	TEST_CASE("Each scene keeps its own rulers, saved with the editor's viewport state; the Measure tool is kept too")
	{
		const AssetHandle first = UUID();
		const AssetHandle second = UUID();
		EditorViewport viewport;
		const ViewportRuler gap { glm::vec3(0.0f), glm::vec3(4.0f, 0.0f, 0.0f) };
		const ViewportRuler door { glm::vec3(1.0f, 0.0f, 2.0f), glm::vec3(1.0f, 2.2f, 2.0f) };
		viewport.AddRuler(gap);
		viewport.AddRuler(door);
		const uint64_t version = viewport.GetRulersVersion();
		// Another scene opens: it starts without rulers; the first keeps its own.
		viewport.StoreSceneCamera(first);
		viewport.RestoreSceneCursor(second);
		CHECK(viewport.GetRulers().empty());
		CHECK(viewport.GetRulersVersion() != version);
		viewport.StoreSceneCamera(second);
		CHECK(viewport.GetSceneRulers().size() == 1);
		viewport.RestoreSceneCursor(first);
		REQUIRE(viewport.GetRulers().size() == 2);
		CHECK(viewport.GetRulers()[1] == door);

		viewport.GetToolSettings().Gizmo = GizmoOperation::Measure;
		const nlohmann::json saved = viewport.ToJson();
		REQUIRE(saved.contains("Rulers"));
		// Older editors know no Measure tool: they read no gizmo.
		CHECK(saved["Settings"]["Gizmo"] == "None");
		EditorViewport loaded;
		std::string error;
		REQUIRE_MESSAGE(loaded.FromJson(saved, &error), error);
		CHECK(loaded.GetToolSettings().Gizmo == GizmoOperation::Measure);
		CHECK(loaded.GetRulers().empty());
		loaded.RestoreSceneCursor(first);
		REQUIRE(loaded.GetRulers().size() == 2);
		CHECK(Near(loaded.GetRulers()[0].End, gap.End));
		CHECK(Near(loaded.GetRulers()[1].End, door.End));

		// Files from before the rulers load; a bad one fails the load and changes nothing.
		nlohmann::json old = saved;
		old.erase("Rulers");
		old["Settings"].erase("MeasureTool");
		EditorViewport fromOld;
		REQUIRE(fromOld.FromJson(old, &error));
		CHECK(fromOld.GetSceneRulers().empty());
		CHECK(fromOld.GetToolSettings().Gizmo == GizmoOperation::None);
		for (const nlohmann::json& bad : { nlohmann::json { { "not-a-handle", nlohmann::json::array() } },
				 nlohmann::json { { first.ToString(), { { { "start", { 0, 0, 0 } } } } } }, nlohmann::json::array() })
		{
			nlohmann::json broken = saved;
			broken["Rulers"] = bad;
			EditorViewport kept;
			kept.AddRuler(gap);
			kept.StoreSceneCamera(second);
			CHECK_FALSE(kept.FromJson(broken, &error));
			CHECK(kept.GetSceneRulers().size() == 1);
		}
		nlohmann::json badTool = saved;
		badTool["Settings"]["MeasureTool"] = "yes";
		CHECK_FALSE(EditorViewport().FromJson(badTool, &error));

		// Scenes deleted since lose their rulers, as their cameras.
		viewport.PruneSceneCameras([](AssetHandle) { return false; });
		CHECK(viewport.GetSceneRulers().empty());
		viewport.ResetState();
		CHECK(viewport.GetRulers().empty());
	}
}

TEST_SUITE("Editor.UI.Shaping.Ruler")
{
	TEST_CASE("A drag between two boxes 4 m apart leaves a ruler reading 4.00 m; with Ctrl its ends snap to the corners")
	{
		RulerRig rig;
		EditorContext& context = rig.GetContext();
		const glm::vec3 left = rig.GetCenter() + glm::vec3(0.0f, 0.5f, 0.0f);
		const glm::vec3 right = rig.GetCenter() + glm::vec3(4.0f, 0.5f, 0.0f);
		// The hint says what the tool does; no gizmo shows.
		REQUIRE(UI::ItemProbe::Find("Viewport.MeasureHint").has_value());
		rig.Drag(rig.ToScreen(left), rig.ToScreen(right));
		REQUIRE(context.GetViewport().GetRulers().size() == 1);
		const ViewportRuler& ruler = context.GetViewport().GetRulers()[0];
		// The mouse lands on whole pixels: the ends are on the top faces within a few centimeters of the points aimed at.
		CHECK(Near(ruler.Start, left, 0.05f));
		CHECK(Near(ruler.End, right, 0.05f));
		CHECK(ruler.GetLength() == doctest::Approx(4.0f).epsilon(0.01));
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Ruler.0");
		REQUIRE(label.has_value());
		CHECK(label->Text == ruler.GetLengthText());
		CHECK(context.GetUndoStack().GetHistory().empty());
		CHECK(context.GetSelection().empty());

		// Ctrl: the ends land on the corners nearest the mouse, exactly.
		const glm::vec3 leftCorner = rig.GetNearTopCorner(rig.GetCenter());
		const glm::vec3 rightCorner = rig.GetNearTopCorner(rig.GetCenter() + glm::vec3(4.0f, 0.0f, 0.0f));
		const glm::vec2 offset(4.0f, -3.0f);
		ViewportMeasureTool* tool = rig.FindMeasureTool();
		REQUIRE(tool);
		rig.MoveMouse(rig.ToScreen(leftCorner) + offset, 2);
		rig.GetEditor().Harness.SetKey(ImGuiMod_Ctrl, true);
		rig.GetEditor().Frames(2);
		// Before the press the marker shows where the end goes.
		const std::optional<UI::ItemProbe::Item> marker = UI::ItemProbe::Find("Viewport.SnapMarker");
		REQUIRE(marker.has_value());
		CHECK(marker->Text == "vertex");
		rig.GetEditor().Harness.SetKey(ImGuiMod_Ctrl, false);
		rig.GetEditor().Frames(1);
		rig.Drag(rig.ToScreen(leftCorner) + offset, rig.ToScreen(rightCorner) + offset, true);
		REQUIRE(context.GetViewport().GetRulers().size() == 2);
		const ViewportRuler& snapped = context.GetViewport().GetRulers()[1];
		CHECK(Near(snapped.Start, leftCorner));
		CHECK(Near(snapped.End, rightCorner));
		CHECK(snapped.GetLength() == doctest::Approx(4.0f).epsilon(1e-5));
		REQUIRE(UI::ItemProbe::Find("Viewport.Ruler.1").has_value());
		CHECK(UI::ItemProbe::Find("Viewport.Ruler.1")->Text == "4.00 m");
		CHECK(context.GetSelection().empty());
	}

	TEST_CASE("While dragging the ruler reads its length; Escape drops it; a click leaves none; the x on a label removes it")
	{
		RulerRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		const glm::vec2 from = rig.ToScreen(rig.GetCenter() + glm::vec3(0.0f, 0.5f, 0.0f));
		const glm::vec2 to = rig.ToScreen(rig.GetCenter() + glm::vec3(4.0f, 0.5f, 0.0f));
		rig.MoveMouse(from, 2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		rig.MoveMouse((from + to) * 0.5f);
		rig.MoveMouse(to, 2);
		ViewportMeasureTool* tool = rig.FindMeasureTool();
		REQUIRE(tool);
		CHECK(tool->IsActive());
		const std::optional<UI::ItemProbe::Item> live = UI::ItemProbe::Find("Viewport.Ruler.Drag");
		REQUIRE(live.has_value());
		REQUIRE(live->Text.ends_with(" m"));
		CHECK(std::stof(live->Text) == doctest::Approx(4.0f).epsilon(0.01));
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK_FALSE(tool->IsActive());
		CHECK(context.GetViewport().GetRulers().empty());
		// The Escape ended the drag only: the selection and the tool stay.
		CHECK(context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Measure);

		// A click without a drag measures nothing.
		editor.ClickAt(ImVec2(from.x, from.y));
		editor.Frames(2);
		CHECK(context.GetViewport().GetRulers().empty());

		// Two rulers; the first one's x removes it.
		rig.Drag(from, to);
		rig.Drag(rig.ToScreen(rig.GetCenter() + glm::vec3(0.0f, 0.5f, 0.0f)), rig.ToScreen(rig.GetCenter() + glm::vec3(3.6f, 0.5f, 0.2f)));
		REQUIRE(context.GetViewport().GetRulers().size() == 2);
		const std::optional<UI::ItemProbe::Item> remove = UI::ItemProbe::Find("Viewport.Ruler.0.Remove");
		REQUIRE(remove.has_value());
		rig.MoveMouse(glm::vec2(remove->GetCenter().x, remove->GetCenter().y), 2);
		editor.ClickAt(remove->GetCenter());
		editor.Frames(2);
		REQUIRE(context.GetViewport().GetRulers().size() == 1);
		CHECK(context.GetViewport().GetRulers()[0].GetLength() == doctest::Approx(std::sqrt(3.6f * 3.6f + 0.2f * 0.2f)).epsilon(0.005));

		// With another tool on the rulers stay in sight, without remove buttons.
		editor.Run("viewport.setSettings", { { "gizmo", "Translate" } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Viewport.Ruler.0").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.Ruler.0.Remove").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.MeasureHint").has_value());
	}

	TEST_CASE("The toolbar and the tool menu pick the Measure tool, the menu clears the rulers, and the Game view never shows them")
	{
		RulerRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		editor.Run("viewport.setSettings", { { "gizmo", "Translate" } });
		editor.Frames(2);
		REQUIRE(editor.Click("Toolbar.Measure"));
		editor.Frames(1);
		CHECK(context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Measure);
		// Strata's keys leave the tool without a key, as Blender's do.
		CHECK(context.GetKeymap().GetChords(KeymapActions::c_MeasureTool, EditorKeymap::c_StrataPreset).empty());
		CHECK(context.GetKeymap().GetChords(KeymapActions::c_MeasureTool, EditorKeymap::c_BlenderPreset).empty());

		editor.Run("viewport.addRuler", { { "start", { 0.0, 0.0, 0.0 } }, { "end", { 0.0, 2.2, 0.0 } } });
		editor.Frames(2);
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Ruler.0");
		REQUIRE(label.has_value());
		CHECK(label->Text == "2.20 m");

		// The Game view shows the scene's camera without the editor's rulers.
		editor.Run("editor.showPanel", { { "panel", "Game" } });
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.Ruler.0").has_value());
		editor.Run("editor.showPanel", { { "panel", "Scene" } });
		editor.Frames(3);
		CHECK(UI::ItemProbe::Find("Viewport.Ruler.0").has_value());

		// The tool menu (the Blender preset's Shift+Space) clears them, and picks the tool.
		editor.Run("viewport.setSettings", { { "gizmo", "Translate" } });
		editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		editor.Frames(1);
		rig.MoveMouse(rig.ToScreen(rig.GetCenter() + glm::vec3(2.0f, -1.0f, 0.0f)), 2);
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		editor.Harness.SetKey(ImGuiKey_Space, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Space, false);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Frames(2);
		const std::optional<UI::ItemProbe::Item> clear = UI::ItemProbe::Find("Viewport.ToolMenu.ClearRulers");
		REQUIRE(clear.has_value());
		REQUIRE(clear->Enabled);
		editor.ClickAt(clear->GetCenter());
		editor.Frames(2);
		CHECK(context.GetViewport().GetRulers().empty());
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		editor.Harness.SetKey(ImGuiKey_Space, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Space, false);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Viewport.ToolMenu.Measure").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.ToolMenu.ClearRulers")->Enabled);
		editor.ClickAt(UI::ItemProbe::Find("Viewport.ToolMenu.Measure")->GetCenter());
		editor.Frames(2);
		CHECK(context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Measure);
	}

	TEST_CASE("A view's Rulers overlay hides the rulers unless the Measure tool is on, and View > Clear Rulers removes them")
	{
		RulerRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		editor.Run("viewport.setSettings", { { "gizmo", "Translate" } });
		editor.Run("viewport.addRuler", { { "start", { 0.0, 0.0, 0.0 } }, { "end", { 0.0, 2.2, 0.0 } } });
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Viewport.Ruler.0").has_value());
		CHECK(editor.Run("viewport.getSettings")["rulers"] == true);

		editor.Run("viewport.setSettings", { { "rulers", false } });
		editor.Frames(2);
		CHECK_FALSE(context.GetViewport().GetView(1).GetSettings().ShowRulers);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.Ruler.0").has_value());
		// What the tool measures shows while it is on, whatever the overlay.
		editor.Run("viewport.setSettings", { { "gizmo", "Measure" } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Viewport.Ruler.0").has_value());
		editor.Run("viewport.setSettings", { { "gizmo", "Translate" }, { "rulers", true } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Viewport.Ruler.0").has_value());

		// View > Clear Rulers, offered while there are any.
		REQUIRE(editor.Click("Menu.View"));
		REQUIRE(UI::ItemProbe::Find("Menu.View.ClearRulers").has_value());
		REQUIRE(UI::ItemProbe::Find("Menu.View.ClearRulers")->Enabled);
		REQUIRE(editor.Click("Menu.View.ClearRulers"));
		editor.Frames(2);
		CHECK(context.GetViewport().GetRulers().empty());
		REQUIRE(editor.Click("Menu.View"));
		CHECK_FALSE(UI::ItemProbe::Find("Menu.View.ClearRulers")->Enabled);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(1);
	}

	TEST_CASE("The Measure tool's hint names the way back to Move and shortens in a narrow view; the status bar shows its keys")
	{
		RulerRig rig;
		HarnessEditor& editor = rig.GetEditor();
		editor.Run("viewport.setSettings", { { "gizmo", "Measure" } });
		rig.MoveMouse(rig.ToScreen(rig.GetCenter() + glm::vec3(2.0f, -1.0f, 0.0f)), 2);
		const std::optional<UI::ItemProbe::Item> hint = UI::ItemProbe::Find("Viewport.MeasureHint");
		REQUIRE(hint.has_value());
		const char* move = KeymapInput::GetShortcutText(KeymapActions::c_GizmoMove);
		REQUIRE(move);
		CHECK(hint->Text.find(fmt::format("({}: back to Move)", move)) != std::string::npos);
		CHECK(editor.Layer->FindKeymapHintArea() == KeymapHintArea::Measure);
		CHECK(KeymapHints::Build(KeymapInput::GetKeymap(), KeymapHintArea::Measure).front().ends_with("Snap the ends"));
	}

	TEST_CASE("A ruler's label fits its text at every UI scale")
	{
		// The label's box at 150% is 1.5 times as wide as at 100%: its smaller detail line is measured at the size it is drawn.
		float widths[2] = {};
		const float scales[2] = { 1.0f, 1.5f };
		for (int index = 0; index < 2; index++)
		{
			RulerRig rig(scales[index]);
			rig.GetEditor().Run("viewport.addRuler", { { "start", { 0.0, 0.0, 0.0 } }, { "end", { 1.7, 0.0, 4.18 } } });
			rig.GetEditor().Frames(2);
			const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Ruler.0");
			REQUIRE(label.has_value());
			widths[index] = label->Max.x - label->Min.x;
			// Wide enough for its detail line, drawn at 0.85 of the text height.
			const std::string detail = ViewportRuler { glm::vec3(0.0f), glm::vec3(1.7f, 0.0f, 4.18f) }.GetDetailText();
			float detailWidth = 0.0f;
			rig.GetEditor().FrameWith([&]()
			{
				detailWidth = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize() * 0.85f, std::numeric_limits<float>::max(), 0.0f, detail.c_str()).x;
			});
			CHECK(detailWidth > 0.0f);
			CHECK(widths[index] >= detailWidth);
		}
		CHECK(widths[1] / widths[0] == doctest::Approx(1.5f).epsilon(0.08));

		// A short slanted ruler: its label sits below its end ticks, never over them.
		RulerRig rig;
		const glm::vec3 start(0.0f, 0.0f, 0.0f);
		const glm::vec3 end(0.3f, 0.3f, 0.0f);
		rig.GetEditor().Run("viewport.addRuler", { { "start", { start.x, start.y, start.z } }, { "end", { end.x, end.y, end.z } } });
		rig.GetEditor().Frames(2);
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.Ruler.0");
		REQUIRE(label.has_value());
		// The label is two lines (the length, and the details at 0.85 of its size): a text height is at most its height / 1.85.
		const float font = (label->Max.y - label->Min.y) / 1.85f;
		const float reach = font * ViewportMeasureTool::c_TickInFontSizes;
		for (const glm::vec3& point : { start, end })
		{
			const glm::vec2 screen = rig.ToScreen(point);
			if (screen.x + reach >= label->Min.x && screen.x - reach <= label->Max.x)
				CHECK(label->Min.y >= screen.y + reach);
		}
	}

	TEST_CASE("Each scene gets its rulers back when it opens again")
	{
		RulerRig rig;
		EditorContext& context = rig.GetContext();
		HarnessEditor& editor = rig.GetEditor();
		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" }, { "force", true } });
		editor.Frames(2);
		editor.Run("viewport.addRuler", { { "start", { 0.0, 0.0, 0.0 } }, { "end", { 4.0, 0.0, 0.0 } } });

		editor.Run("scene.new", { { "force", true } });
		editor.Frames(2);
		CHECK(context.GetViewport().GetRulers().empty());
		editor.Run("viewport.addRuler", { { "start", { 0.0, 0.0, 0.0 } }, { "end", { 0.0, 3.0, 0.0 } } });
		editor.Run("scene.saveAs", { { "path", "Scenes/Second.stscene" } });

		editor.Run("scene.open", { { "scene", "Scenes/Feature.stscene" }, { "force", true } });
		editor.Frames(2);
		REQUIRE(context.GetViewport().GetRulers().size() == 1);
		CHECK(context.GetViewport().GetRulers()[0].GetLength() == doctest::Approx(4.0f));
		editor.Run("scene.open", { { "scene", "Scenes/Second.stscene" }, { "force", true } });
		editor.Frames(2);
		REQUIRE(context.GetViewport().GetRulers().size() == 1);
		CHECK(context.GetViewport().GetRulers()[0].GetLength() == doctest::Approx(3.0f));
	}
}
