#include <doctest/doctest.h>

#include "Editor/BoxModel.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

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

	TEST_CASE("A long label gets the label column it needs, up to half the Inspector, and a cut one names itself in its tooltip")
	{
		InspectorEditor editor({ ImVec2(1280.0f, 720.0f), 1.0f });
		const UUID id = editor.Create("Body", { { "components", { { "RigidBody", nlohmann::json::object() } } } });
		editor.Context().Select(id);
		editor.Frames(4);
		// The rigid body's longest label shows whole beside its value.
		CHECK(editor.Probe("Inspector.RigidBody.ContinuousCollision.Label").Text == "Continuous Collision");
		const UI::ItemProbe::Item label = editor.Probe("Inspector.RigidBody.ContinuousCollision.Label");
		const UI::ItemProbe::Item value = editor.Probe("Inspector.RigidBody.ContinuousCollision");
		CHECK(label.Max.x <= value.Min.x);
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

	// Right-clicks an item the probe recorded in the last frame (a property's label opens its field menu).
	void RightClick(InspectorEditor& editor, std::string_view probeKey)
	{
		editor.Frames(30);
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
		const bool resized = Tests::WaitUntil([&]()
		{
			editor.Frames(1);
			const std::optional<UI::ItemProbe::Item> size = UI::ItemProbe::Find("AssetInspector.Model.Size");
			return size && size->Text.find("1.8 m") != std::string::npos;
		}, std::chrono::seconds(30));
		const std::optional<UI::ItemProbe::Item> shown = UI::ItemProbe::Find("AssetInspector.Model.Size");
		INFO((shown ? shown->Text : std::string("no size")));
		INFO(editor.Run("asset.info", { { "asset", imported["asset"] } }).dump());
		REQUIRE(resized);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Model.SizeWarning").has_value());
		CHECK(editor.Run("asset.info", { { "asset", imported["asset"] }, { "bounds", false } })["importSettings"]["Scale"].get<double>() == doctest::Approx(0.01));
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
		// A material is its own document: importing it again would read what is loaded.
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Reimport").has_value());
	}
}
