#include <doctest/doctest.h>

#include "Editor/BoxModel.h"
#include "Editor/CommandJournal.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "Editor/EditorNotifications.h"
#include "Editor/EditorViewport.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/SceneHierarchyPanel.h"
#include "TestHelpers.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/Widgets.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The Inspector's daily use through the harness, with real input: numbers shown whole at the widths people's windows give
// it.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr const char* c_Ellipsis = "\xE2\x80\xA6";

	// An editor without a project, past the launcher.
	struct InspectorEditor : HarnessEditor
	{
		explicit InspectorEditor(const ImGuiHarness::Specification& specification = {}, EditorOptions options = {})
			: HarnessEditor(specification, std::move(options))
		{
			if (!Context().HasProject())
				Layer->DismissLauncher();
			Frames(2);
		}

		UUID Create(const std::string& name, const nlohmann::json& extra = nlohmann::json::object())
		{
			nlohmann::json parameters = extra;
			parameters["name"] = name;
			return *UUIDFromJson(Run("entity.create", parameters)["id"]);
		}

		Entity Get(UUID id) { return Context().GetActiveScene()->GetEntityByUUID(id); }

		UI::ItemProbe::Item Probe(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return *item;
		}
	};

	// A plank as shot first-hour/16 showed it, with enough components below its transform that the Inspector scrolls.
	nlohmann::json PlankComponents()
	{
		return { { "components", {
			{ "Transform", { { "Translation", { 12.375, 0.5, -3.25 } }, { "Rotation", { 0, 37.5, 0 } }, { "Scale", { 4, 0.5, 1.25 } } } },
			{ "MeshRenderer", nlohmann::json::object() },
			{ "BoxCollider", { { "HalfExtents", { 0.5, 0.5, 0.5 } } } },
			{ "RigidBody", nlohmann::json::object() },
			{ "PointLight", nlohmann::json::object() },
			{ "SpotLight", nlohmann::json::object() },
			{ "AudioSource", nlohmann::json::object() } } } };
	}

}

TEST_SUITE("Editor.UI.Daily.Numbers")
{
	TEST_CASE("At the Inspector widths of 1280, 1920 and 2560 wide windows every transform number shows whole, also with a scroll bar")
	{
		const float widths[] = { 1280.0f, 1920.0f, 2560.0f };
		for (const float width : widths)
		{
			CAPTURE(width);
			InspectorEditor editor({ ImVec2(width, std::round(width * 9.0f / 16.0f)), 1.0f });
			const UUID id = editor.Create("Plank", PlankComponents());
			editor.Context().Select(id);
			editor.Frames(4);
			ImGuiWindow* inspector = editor.FindPanelWindow(EditorPanels::c_Inspector);
			REQUIRE(inspector);
			// The case of the shot: the scroll bar takes its width from the fields.
			CHECK(inspector->ScrollbarY);

			const std::pair<const char*, glm::vec3> vectors[] = { { "Translation", { 12.375f, 0.5f, -3.25f } }, { "Rotation", { 0.0f, 37.5f, 0.0f } },
				{ "Scale", { 4.0f, 0.5f, 1.25f } } };
			for (const auto& [property, expected] : vectors)
			{
				for (int axis = 0; axis < 3; axis++)
				{
					const std::string key = fmt::format("Inspector.Transform.{}.{}.Value", property, std::string(1, "XYZ"[axis]));
					CAPTURE(key);
					const UI::ItemProbe::Item field = editor.Probe(key);
					CHECK(field.Text.find(c_Ellipsis) == std::string::npos);
					CHECK(ImGui::CalcTextSize(field.Text.c_str()).x <= field.Max.x - field.Min.x);
					// Decimals may be cut, never the integer part: the value read back is within the last decimal shown.
					const size_t point = field.Text.find('.');
					const int decimals = point == std::string::npos ? 0 : static_cast<int>(field.Text.size() - point - 1);
					CHECK(std::abs(std::stof(field.Text) - expected[axis]) <= 0.5f * std::pow(10.0f, static_cast<float>(-decimals)) + 0.0001f);
				}
			}
			// The plank's height, the number the shot showed as an ellipsis.
			CHECK(editor.Probe("Inspector.Transform.Scale.Y.Value").Text == "0.5");
			CHECK(editor.Probe("Inspector.Transform.Translation.Y.Value").Text == "0.5");

			// Labels show whole: the label column fits the longest label of the transform.
			for (const char* property : { "Translation", "Rotation", "Scale" })
				CHECK(editor.Probe(fmt::format("Inspector.Transform.{}.Label", property)).Text == property);
		}
	}

	TEST_CASE("Fields too narrow for five digits stack their axes one under another, each as wide as the value column")
	{
		InspectorEditor editor({ ImVec2(1280.0f, 720.0f), 1.0f });
		const UUID id = editor.Create("Plank", PlankComponents());
		editor.Context().Select(id);
		editor.Frames(4);
		const UI::ItemProbe::Item x = editor.Probe("Inspector.Transform.Translation.X.Value");
		const UI::ItemProbe::Item y = editor.Probe("Inspector.Transform.Translation.Y.Value");
		const UI::ItemProbe::Item z = editor.Probe("Inspector.Transform.Translation.Z.Value");
		const float digits = ImGui::CalcTextSize("00000").x;
		// Either side by side with room for five digits each, or stacked.
		if (y.Min.y > x.Max.y - 1.0f)
		{
			CHECK(z.Min.y > y.Max.y - 1.0f);
			CHECK(x.Min.x == doctest::Approx(y.Min.x));
			CHECK(x.Max.x - x.Min.x >= digits);
		}
		else
		{
			CHECK(x.Max.x - x.Min.x >= digits);
		}
		CHECK(x.Text == "12.375");
		CHECK(z.Text == "-3.25");
	}

	TEST_CASE("Axes stand side by side where five digits fit each and stack where they do not")
	{
		const auto layout = [](const ImVec2& display)
		{
			InspectorEditor editor({ display, 1.0f });
			const UUID id = editor.Create("Plank", PlankComponents());
			editor.Context().Select(id);
			editor.Frames(4);
			const UI::ItemProbe::Item x = editor.Probe("Inspector.Transform.Translation.X.Value");
			const UI::ItemProbe::Item y = editor.Probe("Inspector.Transform.Translation.Y.Value");
			// Stacked: Y under X.
			return y.Min.y > x.Max.y - 1.0f;
		};
		CHECK_FALSE(layout(ImVec2(2560.0f, 1440.0f)));
		CHECK(layout(ImVec2(800.0f, 720.0f)));
	}

	TEST_CASE("Transforms of entities with long labels below (a sun, a post process volume) stay side by side at 1920")
	{
		InspectorEditor editor({ ImVec2(1920.0f, 1080.0f), 1.0f });
		for (const char* component : { "DirectionalLight", "PostProcess" })
		{
			CAPTURE(component);
			const UUID id = editor.Create(component, { { "components", { { component, nlohmann::json::object() } } } });
			editor.Context().Select(id);
			editor.Frames(4);
			const UI::ItemProbe::Item x = editor.Probe("Inspector.Transform.Translation.X.Value");
			const UI::ItemProbe::Item y = editor.Probe("Inspector.Transform.Translation.Y.Value");
			CHECK(y.Min.y < x.Max.y - 1.0f);
		}
	}

	TEST_CASE("A long label gets the label column it needs while the values keep their room, and a cut one names itself in its tooltip")
	{
		{
			// Where there is room the rigid body's longest label shows whole beside its value.
			InspectorEditor editor({ ImVec2(1920.0f, 1080.0f), 1.0f });
			const UUID id = editor.Create("Body", { { "components", { { "RigidBody", nlohmann::json::object() } } } });
			editor.Context().Select(id);
			editor.Frames(4);
			CHECK(editor.Probe("Inspector.RigidBody.ContinuousCollision.Label").Text == "Continuous Collision");
			const UI::ItemProbe::Item label = editor.Probe("Inspector.RigidBody.ContinuousCollision.Label");
			const UI::ItemProbe::Item value = editor.Probe("Inspector.RigidBody.ContinuousCollision");
			CHECK(label.Max.x <= value.Min.x);
		}
		// Between that and a narrow Inspector (whose vectors stack anyway) the column leaves the transform's three fields their
		// five digits side by side: the label is cut there, and its tooltip names it (a tall window: the rigid body's rows in
		// view, under the mouse). The windows narrow from one whose default Inspector shows the label whole to the first that
		// cuts it.
		bool cut = false;
		for (float width = 1280.0f; width >= 640.0f && !cut; width -= 32.0f)
		{
			CAPTURE(width);
			InspectorEditor editor({ ImVec2(width, 1400.0f), 1.0f });
			const UUID id = editor.Create("Body", { { "components", { { "RigidBody", nlohmann::json::object() } } } });
			editor.Context().Select(id);
			editor.Frames(4);
			const UI::ItemProbe::Item label = editor.Probe("Inspector.RigidBody.ContinuousCollision.Label");
			const UI::ItemProbe::Item value = editor.Probe("Inspector.RigidBody.ContinuousCollision");
			CHECK(label.Max.x <= value.Min.x);
			const std::string shown = label.Text;
			if (shown == "Continuous Collision")
				continue;
			cut = true;
			const UI::ItemProbe::Item x = editor.Probe("Inspector.Transform.Translation.X.Value");
			const UI::ItemProbe::Item y = editor.Probe("Inspector.Transform.Translation.Y.Value");
			CHECK(y.Min.y < x.Max.y - 1.0f);
			REQUIRE(shown.size() > std::string_view(c_Ellipsis).size());
			CHECK(shown.ends_with(c_Ellipsis));
			CHECK(std::string("Continuous Collision").starts_with(shown.substr(0, shown.size() - std::string_view(c_Ellipsis).size())));
			editor.Harness.MoveMouse(label.GetCenter());
			CHECK(editor.FramesUntil([]()
			{
				const ImGuiWindow* tooltip = ImGui::FindWindowByName("##Tooltip_00");
				return tooltip && tooltip->Active;
			}));
		}
		CHECK(cut);
	}
}

namespace
{

	// Types into a number field the way a person does: a click without movement, the text (it replaces what the field held),
	// then a key that confirms (Enter or Tab) or Escape.
	void TypeInto(InspectorEditor& editor, std::string_view probeKey, std::string_view text, ImGuiKey confirm = ImGuiKey_Enter)
	{
		editor.ClickAt(editor.Probe(probeKey).GetCenter());
		editor.Frames(2);
		editor.Harness.TypeText(text);
		editor.Frames(1);
		editor.Harness.SetKey(confirm, true);
		editor.Frames(1);
		editor.Harness.SetKey(confirm, false);
		editor.Frames(2);
	}

	glm::vec3 Translation(InspectorEditor& editor, UUID id)
	{
		return editor.Get(id).GetComponent<TransformComponent>().Translation;
	}

	// Presses a key, with a modifier held when one is given (ImGuiMod_Ctrl with ImGuiKey_LeftCtrl, ...), as a keyboard does.
	void Press(InspectorEditor& editor, ImGuiKey key, ImGuiKey modifier = ImGuiKey_None, ImGuiKey modifierKey = ImGuiKey_None)
	{
		if (modifier != ImGuiKey_None)
		{
			editor.Harness.SetKey(modifier, true);
			editor.Harness.SetKey(modifierKey, true);
			editor.Frames(1);
		}
		editor.Harness.SetKey(key, true);
		editor.Frames(1);
		editor.Harness.SetKey(key, false);
		if (modifier != ImGuiKey_None)
		{
			editor.Harness.SetKey(modifierKey, false);
			editor.Harness.SetKey(modifier, false);
		}
		editor.Frames(2);
	}

}

TEST_SUITE("Editor.UI.Daily.Typing")
{
	TEST_CASE("A click without movement types into a number field; expressions are evaluated and each confirmed value is one undo step")
	{
		InspectorEditor editor;
		const UUID id = editor.Create("Box", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } } } } } } });
		editor.Context().Select(id);
		editor.Frames(3);
		const size_t position = editor.Context().GetUndoStack().GetPosition();

		// The click alone changes nothing and shows a text field (the probe then records no shown text).
		editor.ClickAt(editor.Probe("Inspector.Transform.Translation.X.Value").GetCenter());
		editor.Frames(3);
		CHECK(editor.Probe("Inspector.Transform.Translation.X.Value").Text.empty());
		CHECK(ImGui::GetIO().WantTextInput);
		CHECK(Translation(editor, id) == glm::vec3(1.0f, 2.0f, 3.0f));
		editor.Harness.TypeText("2*3");
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(2);
		CHECK(Translation(editor, id) == glm::vec3(6.0f, 2.0f, 3.0f));
		CHECK(editor.Probe("Inspector.Transform.Translation.X.Value").Text == "6");
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);

		// Relative to the value, and with units.
		TypeInto(editor, "Inspector.Transform.Translation.Y.Value", "+0.5");
		CHECK(Translation(editor, id).y == doctest::Approx(2.5f));
		TypeInto(editor, "Inspector.Transform.Translation.Z.Value", "150cm");
		CHECK(Translation(editor, id).z == doctest::Approx(1.5f));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 3);

		// Garbage and Escape leave the value and the history as they were.
		TypeInto(editor, "Inspector.Transform.Translation.X.Value", "2+*");
		TypeInto(editor, "Inspector.Transform.Translation.X.Value", "1/0");
		TypeInto(editor, "Inspector.Transform.Translation.X.Value", "42", ImGuiKey_Escape);
		CHECK(Translation(editor, id).x == 6.0f);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 3);
		CHECK_FALSE(ImGui::GetIO().WantTextInput);

		// Rotations take degrees.
		TypeInto(editor, "Inspector.Transform.Rotation.Y.Value", "90/2");
		CHECK(editor.Probe("Inspector.Transform.Rotation.Y.Value").Text == "45");
	}

	TEST_CASE("Tab confirms a field and types into the next axis")
	{
		InspectorEditor editor;
		const UUID id = editor.Create("Box", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } } } } } } });
		editor.Context().Select(id);
		editor.Frames(3);
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		TypeInto(editor, "Inspector.Transform.Translation.X.Value", "4", ImGuiKey_Tab);
		CHECK(Translation(editor, id).x == 4.0f);
		// Y types now: its text replaced by what comes next.
		CHECK(ImGui::GetIO().WantTextInput);
		CHECK(editor.Probe("Inspector.Transform.Translation.Y.Value").Text.empty());
		editor.Harness.TypeText("5");
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Tab, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Tab, false);
		editor.Frames(2);
		editor.Harness.TypeText("6");
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(2);
		CHECK(Translation(editor, id) == glm::vec3(4.0f, 5.0f, 6.0f));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 3);
		CHECK_FALSE(ImGui::GetIO().WantTextInput);
	}

	TEST_CASE("A drag still drags, and types nothing")
	{
		InspectorEditor editor;
		const UUID id = editor.Create("Box", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } } } } } } });
		editor.Context().Select(id);
		editor.Frames(3);
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		const ImVec2 start = editor.Probe("Inspector.Transform.Translation.X.Value").GetCenter();
		editor.Harness.MoveMouse(start);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		for (int step = 1; step <= 4; step++)
		{
			editor.Harness.MoveMouse(ImVec2(start.x + 10.0f * static_cast<float>(step), start.y));
			editor.Frames(1);
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(Translation(editor, id).x > 1.5f);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);
		CHECK_FALSE(ImGui::GetIO().WantTextInput);
		CHECK_FALSE(editor.Probe("Inspector.Transform.Translation.X.Value").Text.empty());
	}

	TEST_CASE("What is typed belongs to the entity it was typed for: selecting another one drops it")
	{
		InspectorEditor editor;
		const UUID first = editor.Create("First", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } } } } } } });
		const UUID second = editor.Create("Second", { { "components", { { "Transform", { { "Translation", { 7, 8, 9 } } } } } } });
		editor.Context().Select(first);
		editor.Frames(3);
		editor.ClickAt(editor.Probe("Inspector.Transform.Translation.X.Value").GetCenter());
		editor.Frames(2);
		editor.Harness.TypeText("42");
		editor.Frames(1);
		REQUIRE(ImGui::GetIO().WantTextInput);
		// A click on the other entity's Hierarchy row.
		SceneHierarchyPanel* hierarchy = editor.Layer->GetPanels().Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		const std::optional<SceneHierarchyPanel::RowRect> row = hierarchy->FindRowRect(second);
		REQUIRE(row.has_value());
		editor.ClickAt(ImVec2((row->Min.x + row->Max.x) * 0.5f, (row->Min.y + row->Max.y) * 0.5f));
		editor.Frames(3);
		CHECK(editor.Context().GetPrimarySelection().GetUUID() == second);
		// The second entity never gets what was typed for the first; the first keeps it at most (a click away confirms).
		CHECK(Translation(editor, second) == glm::vec3(7.0f, 8.0f, 9.0f));
		CHECK((Translation(editor, first).x == 1.0f || Translation(editor, first).x == 42.0f));
		CHECK_FALSE(ImGui::GetIO().WantTextInput);
		CHECK(editor.Probe("Inspector.Transform.Translation.X.Value").Text == "7");

		// Selected from elsewhere (a command, the view) while typing: dropped, nothing written.
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		editor.ClickAt(editor.Probe("Inspector.Transform.Translation.Y.Value").GetCenter());
		editor.Frames(2);
		editor.Harness.TypeText("5");
		editor.Frames(1);
		editor.Context().Select(first);
		editor.Frames(2);
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(2);
		CHECK(Translation(editor, second) == glm::vec3(7.0f, 8.0f, 9.0f));
		CHECK(Translation(editor, first).y == 2.0f);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position);
	}

	TEST_CASE("Mixed values take an absolute number for every entity, not a relative one, and fields refuse units of another kind")
	{
		InspectorEditor editor;
		const UUID first = editor.Create("First", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } } } } } } });
		const UUID second = editor.Create("Second", { { "components", { { "Transform", { { "Translation", { 4, 2, 3 } } } } } } });
		editor.Context().SetSelection({ first, second });
		editor.Frames(3);
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		// "+1" of what? Each entity's own value would be a different edit than the one field shows: refused.
		TypeInto(editor, "Inspector.Transform.Translation.X.Value", "+1");
		CHECK(Translation(editor, first).x == 1.0f);
		CHECK(Translation(editor, second).x == 4.0f);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position);
		TypeInto(editor, "Inspector.Transform.Translation.X.Value", "5");
		CHECK(Translation(editor, first).x == 5.0f);
		CHECK(Translation(editor, second).x == 5.0f);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);
		// A shared value takes relative expressions.
		TypeInto(editor, "Inspector.Transform.Translation.Y.Value", "*2");
		CHECK(Translation(editor, first).y == 4.0f);
		CHECK(Translation(editor, second).y == 4.0f);
		// Degrees are no length, metres no angle.
		TypeInto(editor, "Inspector.Transform.Translation.Z.Value", "90deg");
		CHECK(Translation(editor, first).z == 3.0f);
		TypeInto(editor, "Inspector.Transform.Rotation.Y.Value", "2m");
		CHECK(editor.Get(first).GetComponent<TransformComponent>().Rotation.y == 0.0f);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 2);
	}

	TEST_CASE("A double click in a typing field selects its whole text, so what is typed replaces it")
	{
		InspectorEditor editor;
		const UUID id = editor.Create("Box", { { "components", { { "Transform", { { "Translation", { 1.25, 2, 3 } } } } } } });
		editor.Context().Select(id);
		editor.Frames(30);
		const ImVec2 center = editor.Probe("Inspector.Transform.Translation.X.Value").GetCenter();
		editor.Harness.MoveMouse(center);
		editor.Frames(1);
		for (int click = 0; click < 2; click++)
		{
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(1);
		}
		editor.Frames(1);
		REQUIRE(ImGui::GetIO().WantTextInput);
		editor.Harness.TypeText("8");
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(2);
		CHECK(Translation(editor, id).x == 8.0f);
	}

	TEST_CASE("Whole-number fields type expressions too, rounded")
	{
		InspectorEditor editor;
		const UUID id = editor.Create("Probe", { { "components", { { "ReflectionProbe", { { "Priority", 2 } } } } } });
		editor.Context().Select(id);
		editor.Frames(3);
		TypeInto(editor, "Inspector.ReflectionProbe.Priority", "2*3+0.4");
		const nlohmann::json values = editor.Run("component.get", { { "entity", UUIDToJson(id) }, { "component", "ReflectionProbe" } });
		CHECK(values["values"]["Priority"] == 6);
		TypeInto(editor, "Inspector.ReflectionProbe.Priority", "-1");
		CHECK(editor.Run("component.get", { { "entity", UUIDToJson(id) }, { "component", "ReflectionProbe" } })["values"]["Priority"] == -1);
	}
}

namespace
{

	// Right-clicks an item the probe recorded in the last frame (a property's label opens its field menu), once no menu is
	// open (the last one closed) and the click is no double click.
	void RightClick(InspectorEditor& editor, std::string_view probeKey)
	{
		const auto start = std::chrono::steady_clock::now();
		const auto doubleClick = std::chrono::duration<double>(ImGui::GetIO().MouseDoubleClickTime);
		REQUIRE(editor.FramesUntil([&]()
		{
			return ImGui::GetTopMostPopupModal() == nullptr && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)
				&& std::chrono::steady_clock::now() - start > doubleClick;
		}));
		editor.Harness.MoveMouse(editor.Probe(probeKey).GetCenter());
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
	}

}

TEST_SUITE("Editor.UI.Daily.FieldMenu")
{
	TEST_CASE("A field's menu copies its value, pastes it into a property of the same type and resets it, each one undo step")
	{
		InspectorEditor editor;
		const UUID id = editor.Create("Box", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } }, { "Scale", { 4, 5, 6 } } } },
			{ "PointLight", { { "Intensity", 7 } } } } } });
		editor.Context().Select(id);
		editor.Frames(3);
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		const auto transform = [&]() { return editor.Get(id).GetComponent<TransformComponent>(); };

		RightClick(editor, "Inspector.Transform.Translation.Label");
		REQUIRE(editor.Click("Inspector.Transform.Translation.Copy"));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position);
		// Pasted into another vector: the scale takes the translation.
		RightClick(editor, "Inspector.Transform.Scale.Label");
		REQUIRE(editor.Click("Inspector.Transform.Scale.Paste"));
		CHECK(transform().Scale == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);
		// A vector is no number: the light's intensity offers no Paste. A right-click on the value opens the menu too.
		RightClick(editor, "Inspector.PointLight.Intensity");
		REQUIRE(UI::ItemProbe::Find("Inspector.PointLight.Intensity.Paste").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PointLight.Intensity.Paste")->Enabled);
		REQUIRE(editor.Click("Inspector.PointLight.Intensity.Reset"));
		CHECK(editor.Get(id).GetComponent<PointLightComponent>().Intensity != 7.0f);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 2);

		RightClick(editor, "Inspector.Transform.Translation.Label");
		REQUIRE(editor.Click("Inspector.Transform.Translation.Reset"));
		CHECK(transform().Translation == glm::vec3(0.0f));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 3);
		// At its default already: nothing to reset.
		RightClick(editor, "Inspector.Transform.Translation.Label");
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Transform.Translation.Reset")->Enabled);

		REQUIRE(editor.Context().Undo());
		CHECK(transform().Translation == glm::vec3(1.0f, 2.0f, 3.0f));
	}

	TEST_CASE("With several entities selected the menu resets and pastes every one of them in one undo step")
	{
		InspectorEditor editor;
		const UUID first = editor.Create("First", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } }, { "Scale", { 2, 2, 2 } } } } } } });
		const UUID second = editor.Create("Second", { { "components", { { "Transform", { { "Translation", { 4, 5, 6 } }, { "Scale", { 2, 2, 2 } } } } } } });
		editor.Context().SetSelection({ first, second });
		editor.Frames(3);
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		const auto translation = [&](UUID id) { return editor.Get(id).GetComponent<TransformComponent>().Translation; };

		// Mixed values have nothing to copy.
		RightClick(editor, "Inspector.Transform.Translation.Label");
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Transform.Translation.Copy")->Enabled);
		REQUIRE(editor.Click("Inspector.Transform.Translation.Reset"));
		CHECK(translation(first) == glm::vec3(0.0f));
		CHECK(translation(second) == glm::vec3(0.0f));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);

		RightClick(editor, "Inspector.Transform.Scale.Label");
		REQUIRE(editor.Click("Inspector.Transform.Scale.Copy"));
		RightClick(editor, "Inspector.Transform.Translation.Label");
		REQUIRE(editor.Click("Inspector.Transform.Translation.Paste"));
		CHECK(translation(first) == glm::vec3(2.0f));
		CHECK(translation(second) == glm::vec3(2.0f));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 2);
		REQUIRE(editor.Context().Undo());
		CHECK(translation(first) == glm::vec3(0.0f));
		CHECK(translation(second) == glm::vec3(0.0f));
	}
}

TEST_SUITE("Editor.UI.Daily.ImportSize")
{
	TEST_CASE("A model's Asset tab shows its size, warns when it looks authored in centimetres and its Scale button fixes it")
	{
		InspectorEditor editor;
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("InspectorImportSize");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
		REQUIRE(FileSystem::WriteBytes(root / "Giant.glb", Tests::CreateBoxGlb(glm::vec3(60.0f, 180.0f, 40.0f))));
		const nlohmann::json imported = editor.Run("asset.import", { { "file", FileSystem::ToUTF8(root / "Giant.glb") } });
		REQUIRE(imported["warnings"].size() == 1);
		editor.Context().SetInspectedAsset(*UUIDFromJson(imported["asset"]));
		REQUIRE(Tests::WaitUntil([&]()
		{
			editor.Frames(1);
			return UI::ItemProbe::Find("AssetInspector.Model.SizeWarning").has_value();
		}, std::chrono::seconds(30)));
		CHECK(editor.Probe("AssetInspector.Model.Size").Text.find("180 m") != std::string::npos);
		CHECK(editor.Probe("AssetInspector.Model.SizeWarning").Text.find("centimetres") != std::string::npos);
		// A model is imported from its file: it has Reimport.
		CHECK(UI::ItemProbe::Find("AssetInspector.Reimport").has_value());

		REQUIRE(editor.Click("AssetInspector.Model.ApplyScale"));
		// A size that looks right is shown only under Scale, without the warning's line at the top.
		const bool resized = Tests::WaitUntil([&]()
		{
			UI::ItemProbe::Clear();
			editor.Frames(1);
			const std::optional<UI::ItemProbe::Item> size = UI::ItemProbe::Find("AssetInspector.Import.Size");
			return size && size->Text == "W 60 cm, H 1.8 m, D 40 cm" && !UI::ItemProbe::Find("AssetInspector.Model.Size");
		}, std::chrono::seconds(30));
		const std::optional<UI::ItemProbe::Item> shown = UI::ItemProbe::Find("AssetInspector.Import.Size");
		INFO((shown ? shown->Text : std::string("no size")));
		INFO(editor.Run("asset.info", { { "asset", imported["asset"] } }).dump());
		REQUIRE(resized);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Model.SizeWarning").has_value());
		auto scale = [&]() { return editor.Run("asset.info", { { "asset", imported["asset"] }, { "bounds", false } })["importSettings"]["Scale"].get<double>(); };
		CHECK(scale() == doctest::Approx(0.01));

		// A number with a fraction is found in the .meta as the step left it, and comes back.
		CHECK(editor.Context().GetUndoStack().GetUndoName() == "Set Scale of 'Giant.glb'");
		editor.Run("edit.undo");
		CHECK(scale() == 1.0);
		editor.Run("edit.redo");
		CHECK(scale() == doctest::Approx(0.01));
	}

	TEST_CASE("A model's import settings show its size under Scale and list its parts, whose check boxes leave them out")
	{
		// Tall enough for the Asset tab's Apply under the settings and the parts.
		ImGuiHarness::Specification specification;
		specification.DisplaySize = ImVec2(1600.0f, 2400.0f);
		InspectorEditor editor(specification);
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("InspectorModelParts");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
		REQUIRE(FileSystem::WriteBytes(root / "Figure.glb", Tests::CreateArmedFigureGlb()));
		const nlohmann::json imported = editor.Run("asset.import", { { "file", FileSystem::ToUTF8(root / "Figure.glb") } });
		const AssetHandle model = *UUIDFromJson(imported["asset"]);
		editor.Context().SetInspectedAsset(model);
		auto waitForText = [&](const char* probe, std::string_view text)
		{
			return Tests::WaitUntil([&]()
			{
				editor.Frames(1);
				const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probe);
				return item && item->Text.find(text) != std::string::npos;
			}, std::chrono::seconds(30));
		};
		REQUIRE(waitForText("AssetInspector.Import.Size", "W 7 m, H 2 m, D 1 m"));
		REQUIRE(waitForText("AssetInspector.Parts.Sword", "Imported"));
		CHECK(editor.Probe("AssetInspector.Import.Size").Text == "W 7 m, H 2 m, D 1 m");
		CHECK(editor.Probe("AssetInspector.Parts.Round_Shield").Text == "Imported");
		CHECK(editor.Probe("AssetInspector.Parts.Hand").Text == "Imported");
		// Parts are what draws: the hand, a folder, is a row but no part.
		CHECK(editor.Probe("AssetInspector.Parts").Text == "3 of 3");
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Parts.Problems").has_value());

		// Clearing the sword edits the draft's Exclude Nodes; the size says it changes after Apply, which imports the model
		// without it.
		REQUIRE(editor.Click("AssetInspector.Parts.Sword"));
		editor.Frames(2);
		CHECK(editor.Probe("AssetInspector.Parts.Sword").Text == "Left out");
		CHECK(editor.Probe("AssetInspector.Parts").Text == "2 of 3");
		CHECK(editor.Probe("AssetInspector.Import.Size").Text == "W 7 m, H 2 m, D 1 m (parts: after Apply)");
		CHECK(editor.Probe("AssetInspector.Apply").Enabled);
		REQUIRE(editor.Click("AssetInspector.Apply"));
		const bool applied = waitForText("AssetInspector.Import.Size", "W 4 m, H 2 m, D 1 m");
		const std::optional<UI::ItemProbe::Item> size = UI::ItemProbe::Find("AssetInspector.Import.Size");
		INFO((size ? size->Text : std::string("no size")));
		INFO(editor.Run("asset.info", { { "asset", imported["asset"] } }).dump());
		REQUIRE(applied);
		CHECK(editor.Run("asset.info", { { "asset", imported["asset"] }, { "bounds", false } })["importSettings"]["ExcludeNodes"] == "Sword");
		CHECK(editor.Probe("AssetInspector.Import.Size").Text == "W 4 m, H 2 m, D 1 m");
		// Checking it again takes it out of the list.
		REQUIRE(waitForText("AssetInspector.Parts.Sword", "Left out"));
		REQUIRE(editor.Click("AssetInspector.Parts.Sword"));
		editor.Frames(2);
		CHECK(editor.Probe("AssetInspector.Parts.Sword").Text == "Imported");
		REQUIRE(editor.Click("AssetInspector.Revert"));
		editor.Frames(2);
		CHECK(editor.Probe("AssetInspector.Parts.Sword").Text == "Left out");

		// A pattern that matches nothing (a typo) shows before Apply; so do lists that leave nothing to draw.
		editor.Run("asset.setImportSettings", { { "asset", imported["asset"] }, { "settings", { { "ExcludeNodes", "Sword, *_Sheild" } } } });
		REQUIRE(waitForText("AssetInspector.Parts.Problems", "\"*_Sheild\" matches no part"));
		editor.Run("asset.setImportSettings", { { "asset", imported["asset"] }, { "settings", { { "ExcludeNodes", "Knight" } } } });
		REQUIRE(waitForText("AssetInspector.Parts.Problems", "the model would be empty"));
		CHECK(editor.Probe("AssetInspector.Parts").Text == "0 of 3");

		// A name Exclude Nodes would read as a pattern has no check box to clear: it would leave out other parts. Nor has a
		// name other nodes share, in either case: Exclude Nodes would leave them all out.
		const nlohmann::json gemNodes = nlohmann::json::array({ { { "name", "Gem*" }, { "mesh", 0 } }, { { "name", "Gem2" }, { "mesh", 0 } },
			{ { "name", "Ruby" }, { "mesh", 0 } }, { { "name", "RUBY" }, { "mesh", 0 } } });
		REQUIRE(FileSystem::WriteBytes(root / "Gems.glb", Tests::CreateBoxGlb(glm::vec3(1.0f), "Gems", gemNodes, nlohmann::json::array({ 0, 1, 2, 3 }))));
		const nlohmann::json gems = editor.Run("asset.import", { { "file", FileSystem::ToUTF8(root / "Gems.glb") } });
		editor.Context().SetInspectedAsset(*UUIDFromJson(gems["asset"]));
		REQUIRE(waitForText("AssetInspector.Parts.Gem2", "Imported"));
		CHECK(editor.Probe("AssetInspector.Parts.Gem2").Enabled);
		CHECK(editor.Probe("AssetInspector.Parts.Gem*").Text == "Imported");
		CHECK_FALSE(editor.Probe("AssetInspector.Parts.Gem*").Enabled);
		CHECK(editor.Probe("AssetInspector.Parts.Ruby").Text == "Imported");
		CHECK_FALSE(editor.Probe("AssetInspector.Parts.Ruby").Enabled);
		CHECK_FALSE(editor.Probe("AssetInspector.Parts.RUBY").Enabled);
	}

	TEST_CASE("A model dropped on the Content Browser whose size looks wrong is logged, toasted and shown in the Asset tab")
	{
		InspectorEditor editor;
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("InspectorImportDrop");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
		REQUIRE(FileSystem::WriteBytes(root / "Giant.glb", Tests::CreateBoxGlb(glm::vec3(60.0f, 180.0f, 40.0f))));
		ContentBrowserPanel* browser = editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		REQUIRE(browser);
		editor.Context().SetInspectedAsset(UUID::Null());
		browser->ImportFiles(editor.Context(), editor.Layer->GetCommands(), editor.Layer->GetCommandRunner(), { root / "Giant.glb" });
		REQUIRE(Tests::WaitUntil([&]()
		{
			editor.Frames(1);
			return editor.Context().GetInspectedAsset().IsValid();
		}, std::chrono::seconds(30)));
		const std::optional<AssetMetadata> metadata = editor.Context().GetAssetManager()->GetMetadata(editor.Context().GetInspectedAsset());
		REQUIRE(metadata.has_value());
		CHECK(metadata->Type == AssetType::Model);
		bool toasted = false;
		for (const EditorNotification& notification : editor.Context().GetNotifications().GetActive())
			toasted |= notification.Level == NotificationLevel::Warning && notification.Message.find("centimetres") != std::string::npos;
		CHECK(toasted);
		REQUIRE(Tests::WaitUntil([&]()
		{
			editor.Frames(1);
			return UI::ItemProbe::Find("AssetInspector.Model.ApplyScale").has_value();
		}, std::chrono::seconds(30)));
		CHECK(editor.Probe("AssetInspector.Model.ApplyScale").Text.find("0.01") != std::string::npos);
	}

	TEST_CASE("A material's Asset tab shows its lit preview above its values and no Reimport")
	{
		InspectorEditor editor;
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("InspectorMaterialTab");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
		const nlohmann::json created = editor.Run("material.create", { { "path", "Materials/Red.stmat" } });
		editor.Context().SetInspectedAsset(*UUIDFromJson(created["asset"]));
		editor.Frames(4);
		const UI::ItemProbe::Item preview = editor.Probe("AssetInspector.Preview");
		const UI::ItemProbe::Item values = editor.Probe("AssetInspector.MaterialSection");
		CHECK(preview.Max.y <= values.Min.y);
		// The preview's image itself (drawn once rendered: its frame is there from the start) lies above the values.
		const UI::ItemProbe::Item thumbnail = editor.Probe("AssetInspector.Thumbnail");
		CHECK(thumbnail.Max.y <= values.Min.y);
		CHECK(thumbnail.Min.y >= preview.Max.y - 1.0f);
		// A material is its own document: importing it again would read what is loaded.
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Reimport").has_value());
	}
}

namespace
{

	// A point of the Scene view's image away from its center (where a selected entity's gizmo would be).
	ImVec2 ViewPoint(InspectorEditor& editor, float u = 0.25f, float v = 0.7f)
	{
		const UI::ItemProbe::Item image = editor.Probe("Viewport.Image");
		return ImVec2(image.Min.x + (image.Max.x - image.Min.x) * u, image.Min.y + (image.Max.y - image.Min.y) * v);
	}

	void RightClickAt(InspectorEditor& editor, const ImVec2& point)
	{
		editor.Harness.MoveMouse(point);
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(2);
	}

	size_t CountEntities(InspectorEditor& editor)
	{
		return editor.Context().GetActiveScene()->GetEntitiesInHierarchyOrder().size();
	}

	nlohmann::json CubeComponents(float x)
	{
		return { { "components", { { "Transform", { { "Translation", { x, 0.5, 0 } } } },
			{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } } } };
	}

}

TEST_SUITE("Editor.UI.Daily.ViewMenus")
{
	TEST_CASE("View > Scene Layout chooses the Scene view's layout and maximizes the active view, as the layout chip does")
	{
		InspectorEditor editor;
		editor.Frames(2);
		const EditorViewport& viewport = editor.Context().GetViewport();
		REQUIRE(viewport.GetLayout() == SceneLayout::Single);
		auto choose = [&editor](const char* item)
		{
			REQUIRE(editor.Click("Menu.View"));
			editor.Frames(1);
			REQUIRE(editor.Click("Menu.View.SceneLayout"));
			editor.Frames(1);
			REQUIRE(editor.Click(item));
			editor.Frames(2);
		};
		const uint64_t journaled = editor.Context().GetJournal().GetLatestId();
		choose("Menu.View.Layout.quad");
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		// Run as the UI's command: the activity journal shows it.
		const auto& entries = editor.Context().GetJournal().GetEntries();
		REQUIRE(editor.Context().GetJournal().GetLatestId() > journaled);
		REQUIRE_FALSE(entries.empty());
		CHECK(entries.back().Command == "viewport.setLayout");
		CHECK(entries.back().Source == CommandSource::UI);
		choose("Menu.View.Layout.Maximize");
		CHECK(viewport.GetLayout() == SceneLayout::Single);
		CHECK(viewport.GetMaximizedFrom() == SceneLayout::Quad);
		choose("Menu.View.Layout.Maximize");
		CHECK(viewport.GetLayout() == SceneLayout::Quad);
		CHECK_FALSE(viewport.GetMaximizedFrom().has_value());
		choose("Menu.View.Layout.sideBySide");
		CHECK(viewport.GetLayout() == SceneLayout::SideBySide);
	}

	TEST_CASE("A right click on the Scene view opens the selection's menu, whose Duplicate is one undo step; a right drag opens nothing")
	{
		InspectorEditor editor;
		const UUID cube = editor.Create("Cube", CubeComponents(0.0f));
		editor.Context().Select(cube);
		editor.Frames(5);
		const size_t entities = CountEntities(editor);
		const size_t position = editor.Context().GetUndoStack().GetPosition();

		RightClickAt(editor, ViewPoint(editor));
		REQUIRE(UI::ItemProbe::Find("ViewportMenu.Duplicate").has_value());
		CHECK(UI::ItemProbe::Find("ViewportMenu.Group").has_value());
		REQUIRE(editor.Click("ViewportMenu.Duplicate"));
		editor.Frames(2);
		CHECK(CountEntities(editor) == entities + 1);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);
		CHECK_FALSE(UI::ItemProbe::Find("ViewportMenu.Duplicate").has_value());

		// A right drag flies (the camera turns): no menu opens on its release.
		const float yaw = editor.Context().GetViewport().GetCamera().GetYaw();
		const ImVec2 start = ViewPoint(editor);
		editor.Harness.MoveMouse(start);
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		for (int step = 1; step <= 6; step++)
		{
			editor.Harness.MoveMouse(ImVec2(start.x + step * 8.0f, start.y));
			editor.Frames(1);
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(3);
		CHECK(editor.Context().GetViewport().GetCamera().GetYaw() != yaw);
		CHECK_FALSE(UI::ItemProbe::Find("ViewportMenu.Duplicate").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("Create.Cube").has_value());

		// Escape closes the menu and keeps the selection.
		RightClickAt(editor, ViewPoint(editor));
		REQUIRE(UI::ItemProbe::Find("ViewportMenu.Duplicate").has_value());
		const std::vector<UUID> selection = editor.Context().GetSelection();
		Press(editor, ImGuiKey_Escape);
		CHECK_FALSE(UI::ItemProbe::Find("ViewportMenu.Duplicate").has_value());
		CHECK(editor.Context().GetSelection() == selection);
		CHECK_FALSE(selection.empty());
	}

	TEST_CASE("The Scene view menu's Create Prefab over a group holding another prefab's instance asks first")
	{
		InspectorEditor editor;
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("ViewportPrefabGuard") / "Game") }, { "name", "Game" } });
		const UUID crate = editor.Create("Crate", CubeComponents(0.0f));
		const nlohmann::json crates = editor.Run("prefab.create", { { "entities", { UUIDToJson(crate) } }, { "path", "Prefabs/Crate.stprefab" } });
		const UUID corner = editor.Create("Corner");
		editor.Run("entity.setParent", { { "entity", UUIDToJson(crate) }, { "parent", UUIDToJson(corner) } });
		editor.Context().Select(corner);
		editor.Frames(5);

		RightClickAt(editor, ViewPoint(editor));
		REQUIRE(editor.Click("ViewportMenu.Prefab.Create"));
		editor.Frames(3);
		const CreatePrefabDialog& dialog = editor.Layer->GetCreatePrefabDialog();
		REQUIRE(dialog.IsOpen());
		CHECK(dialog.GetQuestion().starts_with("'Corner / Crate' is a placed copy of the prefab Crate."));
		CHECK(editor.Run("prefab.status", { { "entity", UUIDToJson(crate) } })["prefab"] == crates["asset"]);
		REQUIRE(editor.Click("CreatePrefab.Cancel"));
		editor.Frames(2);
		CHECK_FALSE(dialog.IsOpen());
	}

	TEST_CASE("Shift+A opens nothing while a field types (its A goes into the text) or while the view flies")
	{
		InspectorEditor editor;
		const UUID id = editor.Create("Box", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } } } } } } });
		editor.Context().Select(id);
		editor.Frames(3);
		editor.ClickAt(editor.Probe("Inspector.Transform.Translation.X.Value").GetCenter());
		REQUIRE(editor.FramesUntil([]() { return ImGui::GetIO().WantTextInput; }));
		editor.Harness.MoveMouse(ViewPoint(editor, 0.5f, 0.75f));
		editor.Frames(2);
		Press(editor, ImGuiKey_A, ImGuiMod_Shift, ImGuiKey_LeftShift);
		CHECK_FALSE(UI::ItemProbe::Find("Create.Cube").has_value());
		Press(editor, ImGuiKey_Escape);

		// Flying (the right button held past the drag threshold): the keys move the camera, no menu opens.
		const ImVec2 start = ViewPoint(editor);
		editor.Harness.MoveMouse(start);
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		for (int step = 1; step <= 4; step++)
		{
			editor.Harness.MoveMouse(ImVec2(start.x + step * 8.0f, start.y));
			editor.Frames(1);
		}
		Press(editor, ImGuiKey_A, ImGuiMod_Shift, ImGuiKey_LeftShift);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(3);
		CHECK_FALSE(UI::ItemProbe::Find("Create.Cube").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("ViewportMenu.Duplicate").has_value());
	}

	TEST_CASE("Shift+A over the Scene view opens the Create menu at the mouse, and its Cube rests on the ground under it")
	{
		InspectorEditor editor;
		editor.Frames(3);
		editor.Harness.MoveMouse(ViewPoint(editor, 0.5f, 0.75f));
		editor.Frames(2);
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		editor.Harness.SetKey(ImGuiKey_LeftShift, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_A, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_A, false);
		editor.Harness.SetKey(ImGuiKey_LeftShift, false);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Create.Cube").has_value());
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		REQUIRE(editor.Click("Create.Cube"));
		editor.Frames(2);
		const Entity created = editor.Context().GetPrimarySelection();
		REQUIRE(created);
		CHECK(created.GetName() == "Cube");
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);
		// On the grid below the view's center line (the empty scene's ground), its bottom on it.
		CHECK(created.GetComponent<TransformComponent>().Translation.y == doctest::Approx(0.5f).epsilon(1e-3));

		// With nothing selected, a right click opens the Create menu too.
		editor.Context().ClearSelection();
		editor.Frames(2);
		RightClickAt(editor, ViewPoint(editor, 0.75f, 0.75f));
		CHECK(UI::ItemProbe::Find("Create.Cube").has_value());
		CHECK_FALSE(UI::ItemProbe::Find("ViewportMenu.Duplicate").has_value());
	}
}

TEST_SUITE("Editor.UI.Daily.Grouping")
{
	TEST_CASE("Select Children, Hierarchy and Parent, Deselect All, Create Empty Child, Parent to Active and Clear Parent from the Edit menu and the row menu")
	{
		InspectorEditor editor;
		const UUID parent = editor.Create("Parent", CubeComponents(0.0f));
		const UUID child = editor.Create("Child", { { "parent", UUIDToJson(parent) } });
		const UUID grandchild = editor.Create("Grandchild", { { "parent", UUIDToJson(child) } });
		const UUID other = editor.Create("Other", CubeComponents(3.0f));
		EditorContext& context = editor.Context();

		context.SetSelection({ parent });
		EditorActions::SelectChildren(context);
		CHECK(context.GetSelection() == std::vector<UUID> { child });
		EditorActions::SelectParent(context);
		CHECK(context.GetSelection() == std::vector<UUID> { parent });
		EditorActions::SelectHierarchy(context);
		CHECK(context.GetSelection() == std::vector<UUID> { parent, child, grandchild });
		EditorActions::DeselectAll(context);
		CHECK(context.GetSelection().empty());

		// Parent to Active: the others go under the primary (the last selected), keeping where they are.
		const glm::vec3 before = glm::vec3(context.GetActiveScene()->GetWorldTransform(editor.Get(other))[3]);
		context.SetSelection({ other, child });
		size_t position = context.GetUndoStack().GetPosition();
		EditorActions::ParentToActive(context, editor.Layer->GetCommands());
		CHECK(editor.Get(other).GetParent().GetUUID() == child);
		CHECK(glm::vec3(context.GetActiveScene()->GetWorldTransform(editor.Get(other))[3]) == before);
		CHECK(context.GetUndoStack().GetPosition() == position + 1);
		context.SetSelection({ other });
		EditorActions::ClearParent(context, editor.Layer->GetCommands());
		CHECK_FALSE(editor.Get(other).GetParent());
		CHECK(glm::vec3(context.GetActiveScene()->GetWorldTransform(editor.Get(other))[3]) == before);

		// The row menu's items, with real clicks: its Select submenu, and Create Empty Child.
		SceneHierarchyPanel* hierarchy = editor.Layer->GetPanels().Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		const auto rightClickRow = [&](UUID id)
		{
			editor.Frames(3);
			const std::optional<SceneHierarchyPanel::RowRect> row = hierarchy->FindRowRect(id);
			REQUIRE(row.has_value());
			RightClickAt(editor, ImVec2((row->Min.x + row->Max.x) * 0.5f, (row->Min.y + row->Max.y) * 0.5f));
		};
		context.SetSelection({ parent });
		rightClickRow(parent);
		REQUIRE(editor.Click("Hierarchy.Select"));
		REQUIRE(editor.Click("Hierarchy.SelectChildren"));
		CHECK(context.GetSelection() == std::vector<UUID> { child });

		context.SetSelection({ other });
		rightClickRow(other);
		position = context.GetUndoStack().GetPosition();
		REQUIRE(editor.Click("Hierarchy.CreateEmptyChild"));
		editor.Frames(2);
		CHECK(context.GetUndoStack().GetPosition() == position + 1);
		REQUIRE(context.GetPrimarySelection());
		CHECK(context.GetPrimarySelection().GetParent().GetUUID() == other);
	}

	TEST_CASE("entity.group puts the entities under a new entity at their bounds' center, keeping their world placement, in one undo step")
	{
		InspectorEditor editor;
		const UUID left = editor.Create("Left", CubeComponents(-2.0f));
		const UUID right = editor.Create("Right", CubeComponents(4.0f));
		const UUID stays = editor.Create("Stays");
		EditorContext& context = editor.Context();
		Scene& scene = *context.GetActiveScene();
		const size_t position = context.GetUndoStack().GetPosition();

		context.SetSelection({ right, left });
		EditorActions::GroupSelection(context, editor.Layer->GetCommands());
		const Entity group = context.GetPrimarySelection();
		REQUIRE(group);
		CHECK(group.GetName() == "Group");
		CHECK(context.GetUndoStack().GetPosition() == position + 1);
		// Bounds from x = -2.5 to 4.5, y from 0 to 1.
		CHECK(glm::vec3(scene.GetWorldTransform(group)[3]) == glm::vec3(1.0f, 0.5f, 0.0f));
		const std::vector<Entity> children = group.GetChildren();
		REQUIRE(children.size() == 2);
		CHECK(children[0].GetUUID() == left); // The Hierarchy's order, not the selection's
		CHECK(children[1].GetUUID() == right);
		CHECK(glm::vec3(scene.GetWorldTransform(editor.Get(left))[3]) == glm::vec3(-2.0f, 0.5f, 0.0f));
		CHECK(glm::vec3(scene.GetWorldTransform(editor.Get(right))[3]) == glm::vec3(4.0f, 0.5f, 0.0f));
		// Where the first of them was: before the entity that was not grouped.
		CHECK(scene.GetSiblingIndex(group) < scene.GetSiblingIndex(editor.Get(stays)));

		REQUIRE(context.Undo());
		CHECK_FALSE(editor.Get(left).GetParent());
		CHECK(CountEntities(editor) == 3);

		// From the row menu the group is named at once (no level full of entities called "Group").
		context.SetSelection({ left, right });
		SceneHierarchyPanel* hierarchy = editor.Layer->GetPanels().Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy);
		REQUIRE(hierarchy);
		editor.Frames(3);
		const std::optional<SceneHierarchyPanel::RowRect> row = hierarchy->FindRowRect(left);
		REQUIRE(row.has_value());
		RightClickAt(editor, ImVec2((row->Min.x + row->Max.x) * 0.5f, (row->Min.y + row->Max.y) * 0.5f));
		REQUIRE(editor.Click("Hierarchy.Group"));
		editor.Frames(3);
		CHECK(UI::ItemProbe::Find("Hierarchy.Rename").has_value());
		Press(editor, ImGuiKey_Escape);
		REQUIRE(context.Undo());
		CHECK(CountEntities(editor) == 3);
		const EditorCommandResult empty = editor.Layer->GetCommands().Execute(context, "entity.group", { { "entities", nlohmann::json::array() } });
		CHECK(context.GetUndoStack().GetPosition() == position);
		CHECK_FALSE(empty.Success);
		CHECK_FALSE(empty.Error.empty());
		CHECK(context.GetUndoStack().GetPosition() == position);
	}
}

TEST_SUITE("Editor.UI.Daily.FieldShortcuts")
{
	TEST_CASE("Over a field Ctrl+C, Ctrl+V and Backspace copy, paste and reset its value, even with the Scene view focused")
	{
		InspectorEditor editor;
		const UUID id = editor.Create("Box", { { "components", { { "Transform", { { "Translation", { 1, 2, 3 } }, { "Scale", { 4, 5, 6 } } } },
			{ "PointLight", { { "Intensity", 7 } } } } } });
		editor.Context().Select(id);
		editor.Layer->GetPanels().Focus(EditorPanels::c_Viewport);
		editor.Frames(4);
		const size_t entities = CountEntities(editor);
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		const auto transform = [&]() { return editor.Get(id).GetComponent<TransformComponent>(); };

		editor.Harness.MoveMouse(editor.Probe("Inspector.Transform.Translation.Label").GetCenter());
		editor.Frames(2);
		Press(editor, ImGuiKey_C, ImGuiMod_Ctrl, ImGuiKey_LeftCtrl);
		editor.Harness.MoveMouse(editor.Probe("Inspector.Transform.Scale.Y.Value").GetCenter());
		editor.Frames(2);
		Press(editor, ImGuiKey_V, ImGuiMod_Ctrl, ImGuiKey_LeftCtrl);
		// The value, not the entity: nothing duplicated, the scale took the translation in one undo step.
		CHECK(CountEntities(editor) == entities);
		CHECK(transform().Scale == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);
		Press(editor, ImGuiKey_Backspace);
		CHECK(transform().Scale == glm::vec3(1.0f));
		CHECK(CountEntities(editor) == entities);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 2);
		// A value of another type does not paste.
		Press(editor, ImGuiKey_C, ImGuiMod_Ctrl, ImGuiKey_LeftCtrl);
		editor.Harness.MoveMouse(editor.Probe("Inspector.PointLight.Intensity.Label").GetCenter());
		editor.Frames(2);
		Press(editor, ImGuiKey_V, ImGuiMod_Ctrl, ImGuiKey_LeftCtrl);
		CHECK(editor.Get(id).GetComponent<PointLightComponent>().Intensity == 7.0f);
		CHECK(CountEntities(editor) == entities);
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 2);
	}

	TEST_CASE("Reset and paste write every selected entity, also those already at the value on some axes")
	{
		InspectorEditor editor;
		const UUID first = editor.Create("First", { { "components", { { "Transform", { { "Translation", { 0, 2, 3 } } } } } } });
		const UUID second = editor.Create("Second", { { "components", { { "Transform", { { "Translation", { 4, 0, 6 } } } } } } });
		editor.Context().SetSelection({ first, second });
		editor.Frames(3);
		const size_t position = editor.Context().GetUndoStack().GetPosition();
		RightClick(editor, "Inspector.Transform.Translation.Label");
		REQUIRE(editor.Click("Inspector.Transform.Translation.Reset"));
		CHECK(Translation(editor, first) == glm::vec3(0.0f));
		CHECK(Translation(editor, second) == glm::vec3(0.0f));
		CHECK(editor.Context().GetUndoStack().GetPosition() == position + 1);
		REQUIRE(editor.Context().Undo());
		CHECK(Translation(editor, first) == glm::vec3(0.0f, 2.0f, 3.0f));
		CHECK(Translation(editor, second) == glm::vec3(4.0f, 0.0f, 6.0f));
	}
}

TEST_SUITE("Editor.UI.Daily.Grouping")
{
	TEST_CASE("entity.group under a rotated, unevenly scaled parent keeps every child's world matrix and local rotation and scale")
	{
		InspectorEditor editor;
		const UUID parent = editor.Create("Parent", { { "components", { { "Transform", { { "Translation", { 3, 1, -2 } }, { "Rotation", { 0, 40, 20 } },
			{ "Scale", { 2, 0.5, 3 } } } } } } });
		const UUID first = editor.Create("First", { { "parent", UUIDToJson(parent) }, { "components", { { "Transform", { { "Translation", { 1, 0, 0 } },
			{ "Rotation", { 10, 0, 0 } }, { "Scale", { 1, 2, 1 } } } } } } });
		const UUID second = editor.Create("Second", { { "parent", UUIDToJson(parent) }, { "components", { { "Transform", { { "Translation", { -1, 2, 1 } } } } } } });
		EditorContext& context = editor.Context();
		Scene& scene = *context.GetActiveScene();
		const glm::mat4 firstWorld = scene.GetWorldTransform(editor.Get(first));
		const glm::mat4 secondWorld = scene.GetWorldTransform(editor.Get(second));
		const TransformComponent firstLocal = editor.Get(first).GetComponent<TransformComponent>();

		context.SetSelection({ first, second });
		EditorActions::GroupSelection(context, editor.Layer->GetCommands());
		const Entity group = context.GetPrimarySelection();
		REQUIRE(group);
		CHECK(group.GetParent().GetUUID() == parent);
		// The group only moves.
		CHECK(group.GetComponent<TransformComponent>().Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
		CHECK(group.GetComponent<TransformComponent>().Scale == glm::vec3(1.0f));
		const auto same = [](const glm::mat4& a, const glm::mat4& b)
		{
			for (int column = 0; column < 4; column++)
			{
				for (int row = 0; row < 4; row++)
				{
					if (std::abs(a[column][row] - b[column][row]) > 1e-4f)
						return false;
				}
			}
			return true;
		};
		CHECK(same(scene.GetWorldTransform(editor.Get(first)), firstWorld));
		CHECK(same(scene.GetWorldTransform(editor.Get(second)), secondWorld));
		CHECK(editor.Get(first).GetComponent<TransformComponent>().Rotation == firstLocal.Rotation);
		CHECK(editor.Get(first).GetComponent<TransformComponent>().Scale == firstLocal.Scale);
	}
}

TEST_SUITE("Editor.UI.Daily.Tooltips")
{
	TEST_CASE("At UI scale 1.5 a long tooltip wraps at about 35 text heights and stays inside the window")
	{
		// The rigid body's Center Of Mass Offset explains itself in about 140 characters: on one line, about 65 text heights.
		InspectorEditor editor({ ImVec2(2400.0f, 1350.0f), 1.5f }); // The owner's window at 150%
		const UUID id = editor.Create("Body", { { "components", { { "RigidBody", nlohmann::json::object() } } } });
		editor.Context().Select(id);
		editor.Frames(4);
		const UI::ItemProbe::Item label = editor.Probe("Inspector.RigidBody.CenterOfMassOffset.Label");
		editor.Harness.MoveMouse(label.GetCenter());
		ImGuiWindow* tooltip = nullptr;
		REQUIRE(editor.FramesUntil([&tooltip]()
		{
			tooltip = ImGui::FindWindowByName("##Tooltip_00");
			return tooltip && tooltip->Active && tooltip->DrawList->VtxBuffer.Size > 0;
		}));
		editor.Frames(2);
		const float em = tooltip->FontRefSize;
		CAPTURE(em);
		CAPTURE(tooltip->Size.x);
		CHECK(em > ImGui::GetStyle().FontSizeBase * 1.4f);
		CHECK(tooltip->Size.x <= em * 36.0f);
		// Its widest line is close to the wrap (the text fills more than one 35 text height line), not wrapped much shorter.
		CHECK(tooltip->Size.x >= em * 30.0f);
		// Wrapped onto more than one line, not cut.
		CHECK(tooltip->Size.y > em * 2.5f);
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		CHECK(tooltip->Pos.x >= 0.0f);
		CHECK(tooltip->Pos.y >= 0.0f);
		CHECK(tooltip->Pos.x + tooltip->Size.x <= display.x);
		CHECK(tooltip->Pos.y + tooltip->Size.y <= display.y);
	}

	TEST_CASE("A tooltip with content of its own wraps its text as plain ones do, and a null text shows no tooltip")
	{
		ImGuiHarness harness({ ImVec2(2400.0f, 1350.0f), 1.5f });
		std::string text;
		for (int word = 0; word < 60; word++)
			text += "streaming ";
		const char* none = nullptr;
		bool content = true;
		const auto draw = [&]()
		{
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
			ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 20.0f, ImGui::GetFontSize() * 10.0f));
			ImGui::Begin("Tooltips");
			ImGui::TextUnformatted("Target");
			if (content && UI::BeginTooltip())
			{
				ImGui::TextUnformatted(text.c_str());
				UI::EndTooltip();
			}
			else if (!content)
			{
				UI::Tooltip(none);
				UI::ItemTooltip(none);
			}
			ImGui::End();
		};
		harness.Frame(draw);
		harness.Frame(draw);
		ImGuiWindow* tooltip = ImGui::FindWindowByName("##Tooltip_00");
		REQUIRE(tooltip);
		CHECK(tooltip->Active);
		const float em = tooltip->FontRefSize;
		CAPTURE(em);
		CAPTURE(tooltip->Size.x);
		CHECK(tooltip->Size.x <= em * 36.0f);
		CHECK(tooltip->Size.x >= em * 30.0f);
		CHECK(tooltip->Size.y > em * 2.5f);

		content = false;
		harness.Frame(draw);
		harness.Frame(draw);
		CHECK_FALSE(tooltip->Active);
	}
}
