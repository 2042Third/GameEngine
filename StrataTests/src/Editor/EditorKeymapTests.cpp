#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/EditorCamera.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/ViewportKeys.h"
#include "Panels/ViewportMenuTools.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportTool.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/KeymapInput.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Input/InputNames.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	std::string Print(std::string_view text)
	{
		const std::optional<KeyChord> chord = KeyChord::Parse(text);
		return chord ? chord->ToString() : std::string("<invalid>");
	}

	std::string Display(std::string_view text)
	{
		const std::optional<KeyChord> chord = KeyChord::Parse(text);
		return chord ? chord->ToDisplayString() : std::string("<invalid>");
	}

	std::string ParseError(std::string_view text)
	{
		std::string error;
		CHECK_FALSE(KeyChord::Parse(text, &error).has_value());
		return error;
	}

	// A tool of the Scene view that counts, per action, the frames in which KeymapInput::IsPressed took it. It claims
	// nothing.
	class ProbeTool : public ViewportTool
	{
	public:
		explicit ProbeTool(std::vector<std::string> actions)
			: m_Actions(std::move(actions))
		{
		}

		ViewportToolInput HandleInput(const ViewportToolContext&) override
		{
			for (const std::string& action : m_Actions)
			{
				if (KeymapInput::IsPressed(action))
					m_Presses[action]++;
			}
			return {};
		}

		bool IsActive() const override { return false; }
		void Reset(EditorContext&) override {}

		// How often each action was pressed since the last call.
		std::map<std::string, int> Take() { return std::exchange(m_Presses, {}); }
	private:
		std::vector<std::string> m_Actions;
		std::map<std::string, int> m_Presses;
	};

	std::string JoinChords(std::span<const KeyChord> chords)
	{
		std::string result;
		for (const KeyChord& chord : chords)
			result += (result.empty() ? "" : ", ") + chord.ToString();
		return result;
	}

}

TEST_SUITE("Editor.Keymap")
{
	TEST_CASE("Chords read and print back, and show as a person reads them")
	{
		CHECK(Print("Ctrl+Shift+Z") == "Ctrl+Shift+Z");
		CHECK(Print("shift+ctrl+z") == "Ctrl+Shift+Z");
		CHECK(Print("Super+Alt+Shift+Ctrl+F5") == "Ctrl+Shift+Alt+Super+F5");
		CHECK(Print("F2") == "F2");
		CHECK(Print("Delete") == "Delete");
		CHECK(Print("Left") == "Left");
		CHECK(Print("KPDecimal") == "KPDecimal");
		CHECK(Print("Alt+LeftDrag") == "Alt+LeftDrag");
		CHECK(Print("middledrag") == "MiddleDrag");
		CHECK(Print("RightClick") == "RightClick");
		CHECK(Print("RightPress") == "RightPress");
		CHECK(Print("Wheel") == "Wheel");
		CHECK(Print("Ctrl+Wheel") == "Ctrl+Wheel");
		CHECK(Print("Shift+Ctrl") == "Ctrl+Shift");
		CHECK(Print("Ctrl+Any+RightDrag") == "Any+Ctrl+RightDrag");

		const std::optional<KeyChord> redo = KeyChord::Parse("Ctrl+Shift+Z");
		REQUIRE(redo);
		CHECK(*redo == KeyChord::FromKey(Key::Z, KeyModifier::Ctrl | KeyModifier::Shift));
		CHECK(KeyChord::Parse("Alt+LeftDrag") == KeyChord::FromMouseDrag(Mouse::ButtonLeft, KeyModifier::Alt));
		CHECK(KeyChord::Parse("MiddleClick") == KeyChord::FromMouseClick(Mouse::ButtonMiddle));
		CHECK(KeyChord::Parse("RightPress") == KeyChord::FromMousePress(Mouse::ButtonRight));
		CHECK(KeyChord::Parse("Wheel") == KeyChord::FromWheel());
		CHECK(KeyChord::Parse("Ctrl") == KeyChord::FromModifiers(KeyModifier::Ctrl));
		CHECK(KeyChord::Parse("Any+Shift+F1") == KeyChord::FromKey(Key::F1, KeyModifier::Shift).WithAnyModifiers());
		// "Left" alone is the arrow key, never the mouse button.
		CHECK(KeyChord::Parse("Left") == KeyChord::FromKey(Key::Left));

		// As menus and tooltips show them: no code names, and no "Any".
		CHECK(Display("Ctrl+Shift+Z") == "Ctrl+Shift+Z");
		CHECK(Display("Any+Alt+LeftDrag") == "Alt+Left drag");
		CHECK(Display("MiddleDrag") == "Middle drag");
		CHECK(Display("Shift+RightClick") == "Shift+Right click");
		CHECK(Display("RightPress") == "Right button");
		CHECK(Display("Any+Wheel") == "Mouse wheel");
		CHECK(Display("Left") == "Left arrow");
		CHECK(Display("KPDecimal") == "Numpad .");
		CHECK(Display("KP7") == "Numpad 7");
		CHECK(Display("Ctrl") == "Ctrl");
		CHECK(Display("Any+Shift+F1") == "Shift+F1");

		// Every key InputNames names reads back as itself, with and without modifiers.
		for (int code = 0; code <= 400; code++)
		{
			const KeyCode key = static_cast<KeyCode>(code);
			if (!InputNames::GetKeyName(key))
				continue;
			for (KeyModifier modifiers : { KeyModifier::None, KeyModifier::Ctrl | KeyModifier::Alt })
			{
				const KeyChord chord = KeyChord::FromKey(key, modifiers);
				INFO(chord.ToString());
				CHECK(KeyChord::Parse(chord.ToString()) == chord);
				CHECK(KeyChord::Parse(chord.WithAnyModifiers().ToString()) == chord.WithAnyModifiers());
				CHECK_FALSE(chord.ToDisplayString().empty());
			}
		}
	}

	TEST_CASE("Chords that name nothing are refused with the reason")
	{
		CHECK(ParseError("").find("no key") != std::string::npos);
		CHECK(ParseError("Ctrl+").find("no key") != std::string::npos);
		CHECK(ParseError("Any").find("no key") != std::string::npos);
		CHECK(ParseError("Any+Ctrl").find("Any needs") != std::string::npos);
		CHECK(ParseError("Any+Any+A").find("twice") != std::string::npos);
		CHECK(ParseError("Hyper+A").find("'Hyper'") != std::string::npos);
		CHECK(ParseError("+A").find("no modifier") != std::string::npos);
		CHECK(ParseError("Ctrl+Ctrl+A").find("twice") != std::string::npos);
		CHECK(ParseError("Ctrl+NoSuchKey").find("'NoSuchKey'") != std::string::npos);
		CHECK(ParseError("ForwardDrag").find("'ForwardDrag'") != std::string::npos);
		CHECK(ParseError("RightMouse").find("'RightMouse'") != std::string::npos);
		CHECK(ParseError("A+Ctrl").find("'A'") != std::string::npos);
		// Without a place for the reason.
		CHECK_FALSE(KeyChord::Parse("Ctrl+").has_value());
	}

	TEST_CASE("Actions bind chords for every preset or one, and lookups follow the active preset")
	{
		EditorKeymap keymap;
		CHECK(keymap.GetPresets() == std::vector<std::string> { "Strata", "Blender" });
		CHECK(keymap.GetPreset() == "Strata");
		REQUIRE(keymap.AddAction("test.run", "Run", KeymapScope::Global));
		CHECK_FALSE(keymap.AddAction("test.run", "Again", KeymapScope::Viewport));
		CHECK_FALSE(keymap.AddAction("", "Empty", KeymapScope::Global));
		CHECK(keymap.FindAction("test.run")->DisplayName == "Run");
		CHECK(keymap.FindAction("test.missing") == nullptr);

		uint64_t version = keymap.GetVersion();
		CHECK(keymap.Bind("test.run", KeyChord::FromKey(Key::R, KeyModifier::Ctrl)));
		CHECK(keymap.GetVersion() != version);
		CHECK_FALSE(keymap.Bind("test.run", KeyChord::FromKey(Key::R, KeyModifier::Ctrl)));
		CHECK_FALSE(keymap.Bind("test.missing", KeyChord::FromKey(Key::R)));
		CHECK_FALSE(keymap.Bind("test.run", KeyChord::FromKey(Key::R), "Maya"));
		CHECK(keymap.GetDisplay("test.run") == "Ctrl+R");
		CHECK(keymap.GetChords("test.run", "Blender").size() == 1);

		// A preset's own chords replace the shared ones there only.
		CHECK(keymap.Bind("test.run", KeyChord::FromKey(Key::F5), "Blender"));
		CHECK(keymap.GetChords("test.run", "Strata").front() == KeyChord::FromKey(Key::R, KeyModifier::Ctrl));
		REQUIRE(keymap.GetChords("test.run", "Blender").size() == 1);
		CHECK(keymap.GetChords("test.run", "Blender").front() == KeyChord::FromKey(Key::F5));
		version = keymap.GetVersion();
		CHECK(keymap.SetPreset("Blender"));
		CHECK(keymap.GetVersion() != version);
		CHECK(keymap.GetDisplay("test.run") == "F5");
		CHECK(keymap.GetChords("test.run").front() == KeyChord::FromKey(Key::F5));
		CHECK_FALSE(keymap.SetPreset("Maya"));
		CHECK(keymap.GetPreset() == "Blender");
		CHECK(keymap.GetDisplay("test.missing").empty());
		CHECK(keymap.GetChords("test.missing").empty());

		// Unbound in one preset, on purpose: the other keeps its chords.
		CHECK(keymap.Unbind("test.run", "Blender"));
		CHECK(keymap.GetChords("test.run", "Blender").empty());
		CHECK(keymap.GetDisplay("test.run").empty());
		CHECK(keymap.GetChords("test.run", "Strata").size() == 1);
		CHECK_FALSE(keymap.Unbind("test.run", "Maya"));
		CHECK_FALSE(keymap.Unbind("test.missing", "Blender"));
		CHECK(keymap.Bind("test.run", KeyChord::FromKey(Key::F6), "Blender"));
		CHECK(keymap.GetDisplay("test.run") == "F6");
	}

	TEST_CASE("The most specific chord takes an input, and a click is never a drag")
	{
		// Blender's navigation and the right button's three uses (fly, menu, cursor), as later presets and tools bind them.
		EditorKeymap keymap;
		for (const char* id : { "orbit", "pan", "zoom", "fly", "menu", "cursor" })
			REQUIRE(keymap.AddAction(id, id, KeymapScope::Viewport));
		REQUIRE(keymap.AddAction("graph.pan", "Pan Graph", KeymapScope::Graph));
		keymap.Bind("orbit", KeyChord::FromMouseDrag(Mouse::ButtonMiddle).WithAnyModifiers());
		keymap.Bind("pan", KeyChord::FromMouseDrag(Mouse::ButtonMiddle, KeyModifier::Shift));
		keymap.Bind("zoom", KeyChord::FromMouseDrag(Mouse::ButtonMiddle, KeyModifier::Ctrl));
		keymap.Bind("fly", KeyChord::FromMouseDrag(Mouse::ButtonRight).WithAnyModifiers());
		keymap.Bind("menu", KeyChord::FromMouseClick(Mouse::ButtonRight));
		keymap.Bind("cursor", KeyChord::FromMouseClick(Mouse::ButtonRight, KeyModifier::Shift));
		// Read in another panel: it never competes with the Scene view's.
		keymap.Bind("graph.pan", KeyChord::FromMouseDrag(Mouse::ButtonMiddle, KeyModifier::Alt | KeyModifier::Shift));
		for (const EditorKeymap::Conflict& conflict : keymap.FindConflicts())
			FAIL_CHECK(keymap.DescribeConflict(conflict));

		const auto middle = [](KeyModifier held) { return KeyChord::FromMouseDrag(Mouse::ButtonMiddle, held); };
		CHECK(keymap.Takes("orbit", middle(KeyModifier::None)));
		CHECK_FALSE(keymap.Takes("pan", middle(KeyModifier::None)));
		CHECK(keymap.Takes("pan", middle(KeyModifier::Shift)));
		CHECK_FALSE(keymap.Takes("orbit", middle(KeyModifier::Shift)));
		CHECK(keymap.Takes("zoom", middle(KeyModifier::Ctrl)));
		CHECK_FALSE(keymap.Takes("orbit", middle(KeyModifier::Ctrl)));
		// Modifiers nothing more specific takes leave the chord that takes any.
		CHECK(keymap.Takes("orbit", middle(KeyModifier::Alt)));
		CHECK(keymap.Takes("orbit", middle(KeyModifier::Ctrl | KeyModifier::Shift)));
		CHECK(keymap.Takes("orbit", middle(KeyModifier::Alt | KeyModifier::Shift)));
		CHECK_FALSE(keymap.Takes("pan", middle(KeyModifier::Ctrl | KeyModifier::Shift)));
		// A press is the start of a drag of its button.
		CHECK(keymap.Takes("orbit", KeyChord::FromMousePress(Mouse::ButtonMiddle)));

		// A click is a release that never moved past the drag threshold: another input than the drag.
		CHECK(keymap.Takes("menu", KeyChord::FromMouseClick(Mouse::ButtonRight)));
		CHECK_FALSE(keymap.Takes("fly", KeyChord::FromMouseClick(Mouse::ButtonRight)));
		CHECK_FALSE(keymap.Takes("menu", KeyChord::FromMouseDrag(Mouse::ButtonRight)));
		CHECK(keymap.Takes("fly", KeyChord::FromMouseDrag(Mouse::ButtonRight, KeyModifier::Shift)));
		CHECK(keymap.Takes("cursor", KeyChord::FromMouseClick(Mouse::ButtonRight, KeyModifier::Shift)));
		CHECK_FALSE(keymap.Takes("menu", KeyChord::FromMouseClick(Mouse::ButtonRight, KeyModifier::Shift)));
		CHECK_FALSE(keymap.Takes("missing", KeyChord::FromMouseClick(Mouse::ButtonRight)));

		// Chords that would both take one input with the same specificity are conflicts: two exact ones with the same
		// modifiers, and two that take any with as many (Ctrl+Shift held reaches both).
		REQUIRE(keymap.AddAction("twin", "Twin", KeymapScope::Viewport));
		keymap.Bind("twin", KeyChord::FromMouseDrag(Mouse::ButtonMiddle, KeyModifier::Shift));
		REQUIRE(keymap.AddAction("anyCtrl", "Any Ctrl", KeymapScope::Viewport));
		REQUIRE(keymap.AddAction("anyShift", "Any Shift", KeymapScope::Viewport));
		keymap.Bind("anyCtrl", KeyChord::FromMousePress(Mouse::ButtonLeft, KeyModifier::Ctrl).WithAnyModifiers());
		keymap.Bind("anyShift", KeyChord::FromMouseDrag(Mouse::ButtonLeft, KeyModifier::Shift).WithAnyModifiers());
		std::vector<std::string> found;
		for (const EditorKeymap::Conflict& conflict : keymap.FindConflicts())
		{
			if (conflict.Preset == EditorKeymap::c_StrataPreset)
				found.push_back(conflict.First + "/" + conflict.Second);
		}
		CHECK(found == std::vector<std::string> { "pan/twin", "anyCtrl/anyShift" });
	}

	TEST_CASE("A running operation's chords take their keys from more specific chords of other scopes")
	{
		// Ctrl snaps during a modal transform, so Ctrl+Z constrains it to Z: the editor's undo waits until it ends.
		EditorKeymap keymap;
		REQUIRE(keymap.AddAction("undo", "Undo", KeymapScope::Global));
		REQUIRE(keymap.AddAction("axisZ", "Axis Z", KeymapScope::ViewportOperation));
		REQUIRE(keymap.AddAction("planeZ", "Plane Z", KeymapScope::ViewportOperation));
		keymap.Bind("undo", KeyChord::FromKey(Key::Z, KeyModifier::Ctrl));
		keymap.Bind("axisZ", KeyChord::FromKey(Key::Z).WithAnyModifiers());
		keymap.Bind("planeZ", KeyChord::FromKey(Key::Z, KeyModifier::Shift).WithAnyModifiers());
		CHECK(keymap.FindConflicts().empty());
		CHECK(keymap.Takes("axisZ", KeyChord::FromKey(Key::Z, KeyModifier::Ctrl)));
		CHECK(keymap.Takes("undo", KeyChord::FromKey(Key::Z, KeyModifier::Ctrl)));
		// Within the operation's scope the most specific chord still wins.
		CHECK_FALSE(keymap.Takes("axisZ", KeyChord::FromKey(Key::Z, KeyModifier::Shift)));
		CHECK(keymap.Takes("planeZ", KeyChord::FromKey(Key::Z, KeyModifier::Shift | KeyModifier::Ctrl)));
	}

	TEST_CASE("A chord bound twice where both actions can be read is a conflict")
	{
		CHECK(KeymapScopesOverlap(KeymapScope::Viewport, KeymapScope::Viewport));
		CHECK(KeymapScopesOverlap(KeymapScope::Global, KeymapScope::Graph));
		CHECK(KeymapScopesOverlap(KeymapScope::Timeline, KeymapScope::Global));
		CHECK(KeymapScopesOverlap(KeymapScope::Selection, KeymapScope::Viewport));
		CHECK(KeymapScopesOverlap(KeymapScope::Hierarchy, KeymapScope::Selection));
		CHECK_FALSE(KeymapScopesOverlap(KeymapScope::Selection, KeymapScope::Graph));
		CHECK_FALSE(KeymapScopesOverlap(KeymapScope::Viewport, KeymapScope::ViewportFly));
		CHECK_FALSE(KeymapScopesOverlap(KeymapScope::Viewport, KeymapScope::ViewportOperation));
		CHECK_FALSE(KeymapScopesOverlap(KeymapScope::Timeline, KeymapScope::Performance));

		EditorKeymap keymap;
		keymap.AddAction("global.save", "Save", KeymapScope::Global);
		keymap.AddAction("graph.save", "Save Graph", KeymapScope::Graph);
		keymap.AddAction("timeline.delete", "Delete Key", KeymapScope::Timeline);
		keymap.AddAction("graph.delete", "Delete Node", KeymapScope::Graph);
		keymap.Bind("global.save", KeyChord::FromKey(Key::S, KeyModifier::Ctrl));
		keymap.Bind("graph.save", KeyChord::FromKey(Key::S, KeyModifier::Ctrl), "Strata");
		keymap.Bind("graph.save", KeyChord::FromKey(Key::S, KeyModifier::Ctrl | KeyModifier::Alt), "Blender");
		// Delete in two panels that are never read together: no conflict.
		keymap.Bind("timeline.delete", KeyChord::FromKey(Key::Delete));
		keymap.Bind("graph.delete", KeyChord::FromKey(Key::Delete));

		const std::vector<EditorKeymap::Conflict> conflicts = keymap.FindConflicts();
		REQUIRE(conflicts.size() == 1);
		CHECK(conflicts[0].Preset == "Strata");
		CHECK(conflicts[0].First == "global.save");
		CHECK(conflicts[0].Second == "graph.save");
		CHECK(keymap.DescribeConflict(conflicts[0]) == "Strata: Ctrl+S is bound to global.save (global) and graph.save (graph)");
	}

	TEST_CASE("The built-in presets bind every action without a conflict: Strata's keys, and Blender's where they differ")
	{
		const EditorKeymap keymap = EditorKeymap::CreateDefault();
		for (const EditorKeymap::Conflict& conflict : keymap.FindConflicts())
			FAIL_CHECK(keymap.DescribeConflict(conflict));

		// Every action's chords in the Strata preset, as Parse reads them: a changed or swapped chord changes a line here.
		const std::map<std::string, std::string> strata = {
			{ "editor.play", "Ctrl+P" }, { "edit.undo", "Ctrl+Z" }, { "edit.redo", "Ctrl+Y, Ctrl+Shift+Z" }, { "file.saveScene", "Ctrl+S" },
			{ "file.saveSceneAs", "Ctrl+Shift+S" }, { "file.openScene", "Ctrl+O" }, { "navigation.bake", "" }, { "scripts.build", "Ctrl+B" },
			{ "editor.searchActions", "Ctrl+Shift+P, F3" }, { "help.openManual", "F1" },
			{ "selection.delete", "Delete" }, { "selection.duplicate", "Ctrl+D" }, { "selection.copy", "Ctrl+C" }, { "selection.cut", "Ctrl+X" },
			{ "selection.paste", "Ctrl+V" }, { "selection.selectAll", "Ctrl+A" }, { "selection.dropToGround", "End" }, { "selection.rename", "F2" },
			{ "selection.deselectAll", "Escape" }, { "selection.parentToActive", "" }, { "selection.clearParent", "" },
			{ "selection.hide", "H" }, { "selection.hideUnselected", "Shift+H" }, { "selection.reveal", "Alt+H" }, { "selection.selectLinked", "" },
			{ "viewport.gizmoNone", "Q" }, { "viewport.gizmoMove", "W" }, { "viewport.gizmoRotate", "E" }, { "viewport.gizmoScale", "R" },
			{ "viewport.frameSelection", "F, KPDecimal" }, { "viewport.frameAll", "Home" }, { "viewport.gameCamera", "F8, KP0" },
			{ "viewport.flipPathTraced", "F9" },
			{ "viewport.viewFront", "KP1" }, { "viewport.viewBack", "Ctrl+KP1" }, { "viewport.viewRight", "KP3" }, { "viewport.viewLeft", "Ctrl+KP3" },
			{ "viewport.viewTop", "KP7" }, { "viewport.viewBottom", "Ctrl+KP7" }, { "viewport.toggleProjection", "KP5" },
			{ "viewport.orbitStepLeft", "KP4" }, { "viewport.orbitStepRight", "KP6" }, { "viewport.orbitStepUp", "KP8" },
			{ "viewport.orbitStepDown", "KP2" }, { "viewport.viewOpposite", "KP9" }, { "viewport.toggleQuadView", "Ctrl+Alt+Q" },
			{ "viewport.maximizeView", "Ctrl+Space" }, { "viewport.zoomStepIn", "KPAdd" }, { "viewport.zoomStepOut", "KPSubtract" },
			{ "viewport.panStepLeft", "Ctrl+KP4" }, { "viewport.panStepRight", "Ctrl+KP6" }, { "viewport.panStepUp", "Ctrl+KP8" },
			{ "viewport.panStepDown", "Ctrl+KP2" },
			{ "viewport.orbit", "Any+Alt+LeftDrag" }, { "viewport.pan", "Any+MiddleDrag" }, { "viewport.fly", "Any+RightDrag" },
			{ "viewport.zoomDrag", "Any+Alt+RightDrag" }, { "viewport.dolly", "Any+Wheel" }, { "viewport.select", "LeftClick" },
			{ "viewport.selectExtend", "Shift+LeftClick" }, { "viewport.selectToggle", "Ctrl+LeftClick" }, { "viewport.snapInvert", "Ctrl" },
			{ "viewport.toggleSnap", "" }, { "viewport.toolMenu", "" }, { "viewport.pivotMenu", "" }, { "viewport.togglePrefabEdit", "" },
			{ "viewport.modalMove", "" }, { "viewport.modalRotate", "" }, { "viewport.modalScale", "" }, { "viewport.duplicateMove", "" },
			{ "viewport.repeatLast", "" }, { "viewport.clearTranslation", "" }, { "viewport.clearRotation", "" }, { "viewport.clearScale", "" },
			{ "viewport.resizeTool", "T" }, { "viewport.measureTool", "" }, { "viewport.snapSurface", "Shift" },
			{ "viewport.placeCursor", "Shift+RightClick" }, { "viewport.cursorMenu", "Shift+S" }, { "viewport.contextMenu", "RightClick" },
			{ "viewport.addMenu", "Shift+A" }, { "viewport.localView", "KPDivide" }, { "viewport.boxSelect", "LeftDrag" },
			{ "viewport.boxSelectExtend", "Shift+LeftDrag" }, { "viewport.boxSelectSubtract", "Ctrl+LeftDrag" }, { "viewport.boxSelectKey", "" },
			{ "viewport.selectThrough", "" }, { "viewport.selectMenu", "" }, { "viewport.selectSimilar", "" }, { "viewport.connectMenu", "" },
			{ "viewport.flyForward", "W" }, { "viewport.flyBackward", "S" }, { "viewport.flyLeft", "A" }, { "viewport.flyRight", "D" },
			{ "viewport.flyUp", "E" }, { "viewport.flyDown", "Q" }, { "viewport.flyFast", "Shift" },
			{ "viewport.cancelOperation", "Escape, RightPress" }, { "viewport.confirmOperation", "Any+Enter, Any+KPEnter, Any+LeftPress" },
			{ "transform.axisX", "Any+X" }, { "transform.axisY", "Any+Y" }, { "transform.axisZ", "Any+Z" }, { "transform.planeX", "Shift+X" },
			{ "transform.planeY", "Shift+Y" }, { "transform.planeZ", "Shift+Z" }, { "transform.erase", "Any+Backspace" }, { "transform.precise", "Shift" }, { "transform.trackball", "" }, { "gameView.releaseInput", "Any+Shift+F1" },
			{ "timeline.play", "Space" }, { "timeline.previousFrame", "Left" }, { "timeline.nextFrame", "Right" }, { "timeline.delete", "Delete" },
			{ "contentBrowser.parentFolder", "Backspace" }, { "contentBrowser.delete", "Delete" }, { "contentBrowser.rename", "F2" },
			{ "graph.delete", "Delete" }, { "graph.copy", "Ctrl+C" }, { "graph.paste", "Ctrl+V" }, { "graph.frameAll", "F" }, { "graph.addNode", "Shift+A" },
			{ "graph.upLevel", "Alt+Up" }, { "graph.enterOrLeave", "" },
			{ "curve.delete", "Delete" }, { "curve.frameAll", "F" }, { "curve.addPoint", "Ctrl+LeftClick" }, { "curve.pan", "Any+MiddleDrag" },
			{ "curve.zoom", "Wheel" }, { "curve.zoomHorizontal", "Ctrl+Wheel" }, { "curve.zoomVertical", "Alt+Wheel" },
			{ "performance.pause", "Space" }, { "inspector.copyValue", "Ctrl+C" }, { "inspector.pasteValue", "Ctrl+V" },
			{ "inspector.resetValue", "Backspace" } };
		// Blender's where they differ: Play on F5 (its Ctrl+P parents), Redo shown as Ctrl+Shift+Z, Shift+click toggles, X deletes,
		// A selects all, the middle button navigates (Alt+left emulates it), G/R/S transform at once instead of picking gizmos
		// (Shift+Space's tool menu picks them), Shift+D duplicates and grabs, Shift+R repeats that, Alt+G/R/S clear, Shift+Tab toggles
		// snapping, Tab enters and leaves prefab edit mode and the levels of an animation graph, Alt+A
		// deselects, Ctrl+P and Alt+P parent and clear the parent, Shift+L selects the linked, B starts a box, Alt+Z selects through,
		// Alt+click lists what is under the mouse, Shift+G selects the similar, F3 alone searches actions and R during a rotation
		// turns it into the trackball; in the curve editors X deletes and Home frames, as its Graph Editor.
		const std::map<std::string, std::string> blender = {
			{ "editor.play", "F5" }, { "edit.redo", "Ctrl+Shift+Z, Ctrl+Y" }, { "editor.searchActions", "F3" }, { "viewport.selectExtend", "" },
			{ "viewport.selectToggle", "Shift+LeftClick" }, { "selection.delete", "Delete, X" },
			{ "selection.selectAll", "A" }, { "viewport.gizmoNone", "" }, { "viewport.gizmoMove", "" }, { "viewport.gizmoRotate", "" },
			{ "viewport.gizmoScale", "" }, { "viewport.orbit", "Any+MiddleDrag, Any+Alt+LeftDrag" }, { "viewport.pan", "Shift+MiddleDrag" },
			{ "viewport.zoomDrag", "Ctrl+MiddleDrag" }, { "viewport.toggleSnap", "Shift+Tab" }, { "viewport.togglePrefabEdit", "Tab" }, { "graph.enterOrLeave", "Tab" }, { "viewport.toolMenu", "Shift+Space" }, { "viewport.pivotMenu", "Period" },
			{ "viewport.modalMove", "G" }, { "viewport.modalRotate", "R" }, { "viewport.modalScale", "S" }, { "viewport.duplicateMove", "Shift+D" },
			{ "viewport.repeatLast", "Shift+R" }, { "viewport.clearTranslation", "Alt+G" }, { "viewport.clearRotation", "Alt+R" }, { "viewport.clearScale", "Alt+S" },
			{ "selection.deselectAll", "Alt+A" }, { "selection.parentToActive", "Ctrl+P" }, { "selection.clearParent", "Alt+P" },
			{ "selection.selectLinked", "Shift+L" }, { "viewport.boxSelectKey", "B" }, { "viewport.selectThrough", "Alt+Z" },
			{ "viewport.selectMenu", "Alt+LeftClick" }, { "viewport.selectSimilar", "Shift+G" }, { "transform.trackball", "R" },
			{ "curve.delete", "X, Delete" }, { "curve.frameAll", "Home, F" } };
		// The actions a preset leaves without chords, on purpose: what the preset does instead is in the comments above. Any
		// other action is bound in both presets.
		const std::map<std::string, std::vector<std::string>> unbound = {
			{ EditorKeymap::c_StrataPreset, { "graph.enterOrLeave", "navigation.bake", "selection.clearParent", "selection.parentToActive", "selection.selectLinked",
				"transform.trackball", "viewport.boxSelectKey", "viewport.clearRotation", "viewport.clearScale", "viewport.clearTranslation",
				"viewport.connectMenu", "viewport.duplicateMove", "viewport.measureTool", "viewport.modalMove", "viewport.modalRotate",
				"viewport.modalScale", "viewport.pivotMenu", "viewport.repeatLast", "viewport.selectMenu", "viewport.selectSimilar",
				"viewport.selectThrough", "viewport.togglePrefabEdit", "viewport.toggleSnap", "viewport.toolMenu" } },
			{ EditorKeymap::c_BlenderPreset, { "navigation.bake", "viewport.connectMenu", "viewport.gizmoMove", "viewport.gizmoNone",
				"viewport.gizmoRotate", "viewport.gizmoScale", "viewport.measureTool", "viewport.selectExtend" } } };
		for (const auto& [preset, expected] : unbound)
		{
			INFO(preset);
			std::vector<std::string> found;
			for (const KeymapAction& action : keymap.GetActions())
			{
				if (keymap.GetChords(action.Id, preset).empty())
					found.push_back(action.Id);
			}
			std::sort(found.begin(), found.end());
			CHECK(found == expected);
		}
		CHECK(keymap.GetActions().size() == strata.size());
		for (const KeymapAction& action : keymap.GetActions())
		{
			INFO(action.Id);
			CHECK_FALSE(action.DisplayName.empty());
			const auto expected = strata.find(action.Id);
			REQUIRE(expected != strata.end());
			CHECK(JoinChords(keymap.GetChords(action.Id, EditorKeymap::c_StrataPreset)) == expected->second);
			const auto differs = blender.find(action.Id);
			CHECK(JoinChords(keymap.GetChords(action.Id, EditorKeymap::c_BlenderPreset)) == (differs != blender.end() ? differs->second : expected->second));
		}

		// Menus and tooltips show the first chord as a person reads it.
		CHECK(keymap.GetDisplay(KeymapActions::c_Play) == "Ctrl+P");
		CHECK(keymap.GetDisplay(KeymapActions::c_Redo) == "Ctrl+Y");
		CHECK(keymap.GetDisplay(KeymapActions::c_Orbit) == "Alt+Left drag");
		CHECK(keymap.GetDisplay(KeymapActions::c_Fly) == "Right drag");
		CHECK(keymap.GetDisplay(KeymapActions::c_Dolly) == "Mouse wheel");
		CHECK(keymap.GetDisplay(KeymapActions::c_ReleaseGameInput) == "Shift+F1");
		CHECK(keymap.GetDisplay(KeymapActions::c_TimelinePreviousFrame) == "Left arrow");
		EditorKeymap blenderKeymap = EditorKeymap::CreateDefault();
		REQUIRE(blenderKeymap.SetPreset(EditorKeymap::c_BlenderPreset));
		CHECK(blenderKeymap.GetDisplay(KeymapActions::c_Redo) == "Ctrl+Shift+Z");
		CHECK(blenderKeymap.GetDisplay(KeymapActions::c_Play) == "F5");
	}
}

TEST_SUITE("Editor.UI.Keymap")
{
	TEST_CASE("The Scene view's keys and camera drags do what they did before the keymap, with exactly their modifiers")
	{
		ViewportKeys view;
		EditorContext& context = view.GetContext();
		ViewportToolSettings& tools = context.GetViewport().GetToolSettings();
		EditorCamera& camera = view.GetCamera();

		// Q, W, E and R pick the gizmo; with a modifier held they are other chords (as in Blender, a chord's modifiers are
		// exactly its own).
		view.Tap(ImGuiKey_E);
		CHECK(tools.Gizmo == GizmoOperation::Rotate);
		view.Tap(ImGuiKey_R);
		CHECK(tools.Gizmo == GizmoOperation::Scale);
		view.Tap(ImGuiKey_Q);
		CHECK(tools.Gizmo == GizmoOperation::None);
		view.Tap(ImGuiKey_W);
		CHECK(tools.Gizmo == GizmoOperation::Translate);
		view.Tap(ImGuiKey_E, { ImGuiMod_Alt });
		CHECK(tools.Gizmo == GizmoOperation::Translate);
		view.Tap(ImGuiKey_E, { ImGuiMod_Shift });
		CHECK(tools.Gizmo == GizmoOperation::Translate);

		// F8 toggles the game camera.
		const bool pilot = context.GetViewport().GetSettings().PilotGameCamera;
		view.Tap(ImGuiKey_F8);
		CHECK(context.GetViewport().GetSettings().PilotGameCamera != pilot);
		view.Tap(ImGuiKey_F8);
		CHECK(context.GetViewport().GetSettings().PilotGameCamera == pilot);

		// Alt+left drag orbits.
		float yaw = camera.GetYaw();
		view.DragWith(ImGuiMouseButton_Left, { ImGuiMod_Alt });
		CHECK(camera.GetYaw() != yaw);

		// A middle drag pans, also with Shift held.
		glm::vec3 target = camera.GetTarget();
		view.Drag(ImGuiMouseButton_Middle);
		CHECK(glm::length(camera.GetTarget() - target) > 1e-4f);
		target = camera.GetTarget();
		view.DragWith(ImGuiMouseButton_Middle, { ImGuiMod_Shift });
		CHECK(glm::length(camera.GetTarget() - target) > 1e-4f);

		// Alt+right drag zooms (Unity's), and turns nothing.
		yaw = camera.GetYaw();
		target = camera.GetTarget();
		float distance = camera.GetDistance();
		view.DragWith(ImGuiMouseButton_Right, { ImGuiMod_Alt });
		CHECK(camera.GetDistance() != distance);
		CHECK(camera.GetYaw() == yaw);
		CHECK(camera.GetTarget() == target);

		// A right drag looks around, and the fly keys held meanwhile fly along the camera's axes; Shift flies faster.
		yaw = camera.GetYaw();
		const glm::vec3 position = camera.GetPosition();
		const auto fly = [&view, &camera](ImGuiKey key, bool fast)
		{
			const glm::vec3 before = camera.GetPosition();
			if (fast)
				view.GetEditor().Harness.SetKey(ImGuiMod_Shift, true);
			view.GetEditor().Harness.SetKey(key, true);
			view.GetEditor().Frames(3);
			view.GetEditor().Harness.SetKey(key, false);
			if (fast)
				view.GetEditor().Harness.SetKey(ImGuiMod_Shift, false);
			view.GetEditor().Frames(1);
			return camera.GetPosition() - before;
		};
		std::map<ImGuiKey, glm::vec3> flown;
		glm::vec3 forward(0.0f);
		glm::vec3 right(0.0f);
		glm::vec3 fastForward(0.0f);
		view.Drag(ImGuiMouseButton_Right, [&]()
		{
			forward = camera.GetForward();
			right = camera.GetRight();
			for (ImGuiKey key : { ImGuiKey_W, ImGuiKey_S, ImGuiKey_A, ImGuiKey_D, ImGuiKey_E, ImGuiKey_Q })
				flown[key] = fly(key, false);
			fastForward = fly(ImGuiKey_W, true);
		});
		CHECK(camera.GetYaw() != yaw);
		CHECK(camera.GetPosition() != position);
		const glm::vec3 up(0.0f, 1.0f, 0.0f);
		const auto along = [](const glm::vec3& moved, const glm::vec3& axis)
		{
			return glm::length(moved) > 1e-5f && glm::dot(glm::normalize(moved), axis) > 0.99f;
		};
		CHECK(along(flown[ImGuiKey_W], forward));
		CHECK(along(flown[ImGuiKey_S], -forward));
		CHECK(along(flown[ImGuiKey_A], -right));
		CHECK(along(flown[ImGuiKey_D], right));
		CHECK(along(flown[ImGuiKey_E], up));
		CHECK(along(flown[ImGuiKey_Q], -up));
		CHECK(along(fastForward, forward));
		CHECK(glm::length(fastForward) > 2.0f * glm::length(flown[ImGuiKey_W]));

		// The wheel dollies.
		distance = camera.GetDistance();
		view.GetEditor().Harness.ScrollMouse(1.0f);
		view.GetEditor().Frames(2);
		CHECK(camera.GetDistance() < distance);

		// F frames the selection, Home the scene.
		camera.SetTarget(camera.GetTarget() + glm::vec3(50.0f, 0.0f, 0.0f));
		view.Tap(ImGuiKey_F);
		const Entity entity = context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(view.GetEntity()));
		CHECK(glm::length(camera.GetTarget() - entity.GetComponent<TransformComponent>().Translation) < 1.0f);
		camera.SetTarget(camera.GetTarget() + glm::vec3(50.0f, 0.0f, 0.0f));
		const glm::vec3 away = camera.GetTarget();
		view.Tap(ImGuiKey_Home);
		CHECK(camera.GetTarget() != away);
	}

	TEST_CASE("A right click and a right drag reach different actions, and Shift+right click yet another")
	{
		ViewportKeys view;
		EditorKeymap& keymap = view.GetContext().GetKeymap();
		// The menu and the 3D cursor of later tools, bound as they will be.
		REQUIRE(keymap.AddAction("test.menu", "Menu", KeymapScope::Viewport));
		REQUIRE(keymap.Bind("test.menu", KeyChord::FromMouseClick(Mouse::ButtonRight)));
		REQUIRE(keymap.AddAction("test.cursor", "Cursor", KeymapScope::Viewport));
		REQUIRE(keymap.Bind("test.cursor", KeyChord::FromMouseClick(Mouse::ButtonRight, KeyModifier::Shift)));
		std::vector<Scope<ViewportTool>>& tools = view.GetPanel().GetTools();
		// The view's own menu (viewport.contextMenu) would open on the click and take the next press, as a menu does: this
		// test is about where the chords go (the menu itself: Editor.UI.Daily.ViewMenus).
		std::erase_if(tools, [](const Scope<ViewportTool>& tool) { return dynamic_cast<const ViewportContextMenuTool*>(tool.get()) != nullptr; });
		tools.push_back(CreateScope<ProbeTool>(std::vector<std::string> { "test.menu", "test.cursor" }));
		ProbeTool& probe = static_cast<ProbeTool&>(*tools.back());
		EditorCamera& camera = view.GetCamera();
		probe.Take();

		// A click: the menu's, and the camera stays.
		float yaw = camera.GetYaw();
		view.Click(ImGuiMouseButton_Right);
		std::map<std::string, int> presses = probe.Take();
		CHECK(presses["test.menu"] == 1);
		CHECK(presses["test.cursor"] == 0);
		CHECK(camera.GetYaw() == yaw);

		// A drag flies, and is no click.
		view.Drag(ImGuiMouseButton_Right);
		presses = probe.Take();
		CHECK(presses["test.menu"] == 0);
		CHECK(camera.GetYaw() != yaw);

		// Shift+click: the cursor's, not the menu's; a Shift+right drag still flies (the fly takes any modifiers).
		view.Click(ImGuiMouseButton_Right, { ImGuiMod_Shift });
		presses = probe.Take();
		CHECK(presses["test.cursor"] == 1);
		CHECK(presses["test.menu"] == 0);
		yaw = camera.GetYaw();
		view.DragWith(ImGuiMouseButton_Right, { ImGuiMod_Shift });
		presses = probe.Take();
		CHECK(presses["test.cursor"] == 0);
		CHECK(camera.GetYaw() != yaw);
		tools.pop_back();
	}

	TEST_CASE("Blender's navigation drives the camera: middle orbits, Shift+middle pans, Ctrl+middle zooms, Alt+left orbits too")
	{
		ViewportKeys view;
		EditorKeymap& keymap = view.GetContext().GetKeymap();
		REQUIRE(keymap.SetPreset(EditorKeymap::c_BlenderPreset));
		for (const EditorKeymap::Conflict& conflict : keymap.FindConflicts())
			FAIL_CHECK(keymap.DescribeConflict(conflict));
		EditorCamera& camera = view.GetCamera();

		float yaw = camera.GetYaw();
		glm::vec3 target = camera.GetTarget();
		float distance = camera.GetDistance();
		view.Drag(ImGuiMouseButton_Middle);
		CHECK(camera.GetYaw() != yaw);
		CHECK(camera.GetTarget() == target);
		CHECK(camera.GetDistance() == distance);

		yaw = camera.GetYaw();
		view.DragWith(ImGuiMouseButton_Middle, { ImGuiMod_Shift });
		CHECK(glm::length(camera.GetTarget() - target) > 1e-4f);
		CHECK(camera.GetYaw() == yaw);

		target = camera.GetTarget();
		view.DragWith(ImGuiMouseButton_Middle, { ImGuiMod_Ctrl });
		CHECK(camera.GetDistance() != distance);
		CHECK(camera.GetYaw() == yaw);
		CHECK(camera.GetTarget() == target);

		// Alt+left orbits as Blender's "Emulate 3 Button Mouse" does; a right drag still flies (the camera turns where it is).
		view.DragWith(ImGuiMouseButton_Left, { ImGuiMod_Alt });
		CHECK(camera.GetYaw() != yaw);
		CHECK(camera.GetTarget() == target);
		yaw = camera.GetYaw();
		const glm::vec3 position = camera.GetPosition();
		view.Drag(ImGuiMouseButton_Right);
		CHECK(camera.GetYaw() != yaw);
		CHECK(glm::length(camera.GetPosition() - position) < 1e-3f);

		// A middle drag that starts on the gizmo (the selected entity moved to the camera's target, at the view's center)
		// orbits too: the gizmo takes only the left button.
		const glm::vec3 viewTarget = camera.GetTarget();
		view.GetEditor().Run("component.set", { { "entity", view.GetEntity() }, { "component", "Transform" },
			{ "values", { { "Translation", { viewTarget.x, viewTarget.y, viewTarget.z } } } } });
		const ViewportImageArea& image = view.GetPanel().GetImageArea();
		const ImVec2 center(image.Min.x + image.Size.x * 0.5f, image.Min.y + image.Size.y * 0.5f);
		view.GetEditor().Harness.MoveMouse(center);
		view.GetEditor().Frames(2);
		REQUIRE(view.GetPanel().IsOverToolHandle());
		yaw = camera.GetYaw();
		view.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Middle, true);
		view.GetEditor().Frames(1);
		for (int step = 1; step <= 3; step++)
		{
			view.GetEditor().Harness.MoveMouse(ImVec2(center.x + 12.0f * static_cast<float>(step), center.y + 8.0f * static_cast<float>(step)));
			view.GetEditor().Frames(1);
		}
		view.GetEditor().Harness.SetMouseButton(ImGuiMouseButton_Middle, false);
		view.GetEditor().Frames(2);
		CHECK(camera.GetYaw() != yaw);
		REQUIRE(keymap.SetPreset(EditorKeymap::c_StrataPreset));
	}

	TEST_CASE("The global and selection shortcuts still edit, and a preset's chords replace them")
	{
		ViewportKeys view;
		EditorContext& context = view.GetContext();
		// A middle click gives the Scene view the keyboard focus without picking.
		view.Drag(ImGuiMouseButton_Middle);
		const size_t entities = view.CountEntities();

		// Ctrl+D duplicates the selection, Ctrl+Z undoes it, Ctrl+Y and Ctrl+Shift+Z redo.
		view.Tap(ImGuiKey_D, { ImGuiMod_Ctrl });
		CHECK(view.CountEntities() == entities + 1);
		view.Tap(ImGuiKey_Z, { ImGuiMod_Ctrl });
		CHECK(view.CountEntities() == entities);
		view.Tap(ImGuiKey_Y, { ImGuiMod_Ctrl });
		CHECK(view.CountEntities() == entities + 1);
		view.Tap(ImGuiKey_Z, { ImGuiMod_Ctrl });
		view.Tap(ImGuiKey_Z, { ImGuiMod_Ctrl, ImGuiMod_Shift });
		CHECK(view.CountEntities() == entities + 1);

		// End drops the selection to the ground.
		view.GetEditor().Run("selection.set", { { "entities", nlohmann::json::array({ view.GetEntity() }) } });
		CHECK_FALSE(view.HasRun("entity.dropToGround"));
		view.Tap(ImGuiKey_End);
		CHECK(view.HasRun("entity.dropToGround"));

		// Delete removes the selection; with Ctrl held it is another chord.
		view.Tap(ImGuiKey_Delete, { ImGuiMod_Ctrl });
		CHECK(view.CountEntities() == entities + 1);
		view.Tap(ImGuiKey_Delete);
		CHECK(view.CountEntities() == entities);

		// The menus show the active preset's chords; the Blender preset plays on F5, not on Ctrl+P.
		CHECK(std::string(KeymapInput::GetShortcutText(KeymapActions::c_Play)) == "Ctrl+P");
		CHECK(std::string(KeymapInput::WithShortcut("Play", KeymapActions::c_Play)) == "Play (Ctrl+P)");
		REQUIRE(context.GetKeymap().SetPreset(EditorKeymap::c_BlenderPreset));
		CHECK(std::string(KeymapInput::GetShortcutText(KeymapActions::c_Play)) == "F5");
		CHECK(std::string(KeymapInput::WithShortcut("Play", KeymapActions::c_Play)) == "Play (F5)");
		CHECK(std::string(KeymapInput::GetShortcutText(KeymapActions::c_Redo)) == "Ctrl+Shift+Z");
		view.Tap(ImGuiKey_P, { ImGuiMod_Ctrl });
		CHECK_FALSE(context.IsPlaying());
		view.Tap(ImGuiKey_F5);
		CHECK(view.GetEditor().FramesUntil([&context]() { return context.IsPlaying(); }));
		view.Tap(ImGuiKey_F5);
		CHECK(view.GetEditor().FramesUntil([&context]() { return !context.IsPlaying(); }));
		REQUIRE(context.GetKeymap().SetPreset(EditorKeymap::c_StrataPreset));
	}
}
