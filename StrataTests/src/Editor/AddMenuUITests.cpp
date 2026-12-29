#include <doctest/doctest.h>

#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/HarnessEditor.h"
#include "Editor/UndoStack.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"
#include "UI/MenuFilter.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <string_view>

// Shift+A in the Scene view: typing leaves the items the text names, as in Blender's Add menu.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	struct AddMenu
	{
		HarnessEditor Editor;

		explicit AddMenu(const ImVec2& window = ImVec2(1920.0f, 1080.0f))
			: Editor({ window, 1.0f }, WithFeatureProject("AddMenuUI"))
		{
			Editor.Frames(3);
			Editor.Run("scene.new", { { "force", true } });
			Editor.Frames(2);
			Editor.HoverSceneView();
		}

		static bool Has(std::string_view key) { return UI::ItemProbe::Find(key).has_value(); }

		static std::string GetText()
		{
			const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find("ViewportAddMenu.Filter");
			REQUIRE_MESSAGE(field.has_value(), "the menu is not open");
			return field->Text;
		}

		static float GetY(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return item->Min.y;
		}

		void Press(ImGuiKey key)
		{
			Editor.Harness.SetKey(key, true);
			Editor.Frames(1);
			Editor.Harness.SetKey(key, false);
			Editor.Frames(1);
		}

		// Shift+A as a keyboard sends it, the letter with the key and, held a moment, again.
		void Open(int heldFrames = 0)
		{
			Editor.Harness.SetKey(ImGuiMod_Shift, true);
			Editor.Harness.SetKey(ImGuiKey_LeftShift, true);
			Editor.Frames(1);
			Editor.Harness.SetKey(ImGuiKey_A, true);
			Editor.Harness.TypeText("A");
			Editor.Frames(1);
			for (int frame = 0; frame < heldFrames; frame++)
			{
				Editor.Harness.TypeText("A");
				Editor.Frames(1);
			}
			Editor.Harness.SetKey(ImGuiKey_A, false);
			Editor.Harness.SetKey(ImGuiKey_LeftShift, false);
			Editor.Harness.SetKey(ImGuiMod_Shift, false);
			Editor.Frames(2);
			REQUIRE(GetText().empty());
		}

		void Type(std::string_view text)
		{
			for (const char character : text)
			{
				// The key and its letter: the letters are keys of the keymap too.
				const bool letter = character >= 'a' && character <= 'z';
				const ImGuiKey key = letter ? static_cast<ImGuiKey>(ImGuiKey_A + (character - 'a')) : ImGuiKey_Space;
				Editor.Harness.SetKey(key, true);
				Editor.Harness.TypeText(std::string(1, character));
				Editor.Frames(1);
				Editor.Harness.SetKey(key, false);
				Editor.Frames(1);
			}
		}

		std::string GetSelectedName()
		{
			const Entity primary = Editor.Context().GetPrimarySelection();
			return primary ? std::string(primary.GetName()) : std::string();
		}

		size_t GetSteps() { return Editor.Context().GetUndoStack().GetHistory().size(); }
	};

}

TEST_SUITE("Editor.UI.AddMenu")
{
	TEST_CASE("Typing in the Shift+A menu lists the items the text names, those of the submenus too, and Enter adds the first")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		const size_t steps = menu.GetSteps();
		menu.Open(3);
		CHECK(menu.Has("Create.Sphere"));
		CHECK(menu.Has("Create.MeshOnly"));
		CHECK_FALSE(menu.Has("Create.MeshOnly.Cube"));

		menu.Type("cu");
		CHECK(menu.GetText() == "cu");
		CHECK(menu.Has("Create.Cube"));
		CHECK(menu.Has("Create.MeshOnly.Cube"));
		CHECK_FALSE(menu.Has("Create.Sphere"));
		CHECK_FALSE(menu.Has("Create.MeshOnly"));
		CHECK(menu.GetY("Create.Cube") < menu.GetY("Create.MeshOnly.Cube"));
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		CHECK_FALSE(menu.Has("ViewportAddMenu.Filter"));
		CHECK(menu.GetSelectedName() == "Cube");
		CHECK(menu.GetSteps() == steps + 1);
		CHECK(editor.Context().GetPrimarySelection().HasComponent<TransformComponent>());

		// The next one opens empty; Down takes the second, the plain mesh.
		editor.HoverSceneView();
		menu.Open();
		menu.Type("cube");
		menu.Press(ImGuiKey_DownArrow);
		menu.Press(ImGuiKey_DownArrow); // The last row stays the last
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		CHECK(menu.GetSteps() == steps + 2);
		const nlohmann::json info = editor.Run("entity.get", { { "entity", UUIDToJson(editor.Context().GetPrimarySelection().GetUUID()) } });
		CHECK(info["components"].contains("MeshRenderer"));
		CHECK_FALSE(info["components"].contains("BoxCollider"));
	}

	TEST_CASE("The filter finds Blender's names, and its letters, arrows and Enter are nobody else's while it types")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		const nlohmann::json kept = editor.Run("entity.create", { { "name", "Kept" } })["id"];
		editor.Run("selection.set", { { "entities", nlohmann::json::array({ kept }) } });
		REQUIRE(editor.Context().GetKeymap().SetPreset(EditorKeymap::c_BlenderPreset));
		editor.Frames(2);
		const size_t steps = menu.GetSteps();
		menu.Open();
		// Blender's Sun. S, U, N, G, X and H are keys that would scale, move, delete or hide the selection.
		menu.Type("sun");
		CHECK(menu.Has("Create.Directional Light"));
		CHECK_FALSE(menu.Has("Create.Point Light"));
		for (int key = 0; key < 3; key++)
			menu.Press(ImGuiKey_Backspace);
		CHECK(menu.GetText().empty());
		CHECK(menu.Has("Create.Sphere")); // The whole menu again
		menu.Type("gxh");
		CHECK(menu.GetText() == "gxh");
		CHECK(menu.Has("ViewportAddMenu.NothingFound"));
		menu.Press(ImGuiKey_Enter);
		CHECK(menu.GetText() == "gxh");
		CHECK(menu.GetSteps() == steps);
		CHECK(menu.GetSelectedName() == "Kept");
		for (int key = 0; key < 3; key++)
			menu.Press(ImGuiKey_Backspace);

		// Words in any order, a space between them (which chooses nothing while a text is typed).
		menu.Type("light sky");
		CHECK(menu.GetText() == "light sky");
		CHECK(menu.Has("Create.Sky Light"));
		CHECK_FALSE(menu.Has("Create.Spot Light"));
		menu.Press(ImGuiKey_Escape);
		editor.Frames(1);
		CHECK_FALSE(menu.Has("ViewportAddMenu.Filter"));
		CHECK(menu.GetSteps() == steps);
		CHECK(menu.GetSelectedName() == "Kept");
	}

	TEST_CASE("A sun and a sky added to an empty scene light it: the sun shines down, the sky is the air it lights")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		menu.Open();
		menu.Type("sun");
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		const Entity sun = editor.Context().GetPrimarySelection();
		REQUIRE(sun);
		REQUIRE(sun.HasComponent<DirectionalLightComponent>());
		const glm::vec3 shines = -glm::normalize(glm::vec3(sun.GetScene()->GetWorldTransform(sun)[2]));
		CHECK(shines.y < -0.5f);
		menu.Open();
		menu.Type("sky");
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		const Entity sky = editor.Context().GetPrimarySelection();
		REQUIRE(sky);
		REQUIRE(sky.HasComponent<SkyLightComponent>());
		CHECK(sky.GetComponent<SkyLightComponent>().Source == SkyLightSource::Atmosphere);
	}

	TEST_CASE("A mirror, water and a wet floor are found by those names, and the item is off while the game plays")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		for (const char* const text : { "mirror", "water", "wet floor" })
		{
			CAPTURE(text);
			menu.Open();
			menu.Type(text);
			CHECK(menu.Has("Create.Planar Reflection"));
			CHECK_FALSE(menu.Has("Create.Point Light"));
			menu.Press(ImGuiKey_Escape);
			editor.Frames(1);
		}
		editor.RunToCompletion("play.start", { { "build", false } });
		editor.Frames(2);
		REQUIRE(editor.Click("Hierarchy.Create"));
		editor.Frames(2);
		REQUIRE(menu.Has("Create.Planar Reflection"));
		CHECK_FALSE(UI::ItemProbe::Find("Create.Planar Reflection")->Enabled);
		menu.Press(ImGuiKey_Escape);
		editor.Run("play.stop");
	}

	TEST_CASE("Typing over an open submenu lists its items, a click adds one, and the mouse takes the highlight only by moving")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		const size_t steps = menu.GetSteps();
		menu.Open();
		REQUIRE(editor.Click("Create.UI"));
		editor.Frames(2);
		REQUIRE(menu.Has("Create.UI.Button"));
		menu.Type("agent");
		CHECK(menu.GetText() == "agent");
		CHECK(menu.Has("Create.Navigation.Agent"));
		CHECK_FALSE(menu.Has("Create.UI.Button"));
		CHECK_FALSE(menu.Has("Create.Navigation"));
		REQUIRE(editor.Click("Create.Navigation.Agent"));
		editor.Frames(2);
		CHECK_FALSE(menu.Has("ViewportAddMenu.Filter"));
		CHECK(menu.GetSteps() == steps + 1);
		CHECK(editor.Context().GetPrimarySelection());

		editor.HoverSceneView();
		menu.Open();
		menu.Type("light");
		const std::optional<UI::ItemProbe::Item> spot = UI::ItemProbe::Find("Create.Spot Light");
		REQUIRE(spot);
		editor.Harness.MoveMouse(spot->GetCenter());
		editor.Frames(2);
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		CHECK(menu.GetSelectedName() == "Spot Light");

		// The mouse rests on a row: the arrows move on from it, and Enter runs where they led.
		editor.HoverSceneView();
		menu.Open();
		menu.Type("light");
		editor.Harness.MoveMouse(UI::ItemProbe::Find("Create.Spot Light")->GetCenter());
		editor.Frames(2);
		menu.Press(ImGuiKey_DownArrow);
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		CHECK(menu.GetSelectedName() == "Rect Light");
	}

	TEST_CASE("In a window shorter than the list, the arrows scroll to the highlighted item and back to the text")
	{
		AddMenu menu(ImVec2(1280.0f, 420.0f));
		HarnessEditor& editor = menu.Editor;
		menu.Open();
		menu.Type("e");
		// The UI's elements come last: the slider is far below the window's end until the highlight gets there.
		const float height = ImGui::GetIO().DisplaySize.y;
		REQUIRE(menu.GetY("Create.UI.Slider") > height);
		for (int press = 0; press < 60; press++)
			menu.Press(ImGuiKey_DownArrow);
		editor.Frames(2);
		CHECK(menu.GetY("Create.UI.Slider") < height);
		CHECK(menu.GetY("ViewportAddMenu.Filter") < 0.0f);
		for (int press = 0; press < 60; press++)
			menu.Press(ImGuiKey_UpArrow);
		editor.Frames(2);
		CHECK(menu.GetY("ViewportAddMenu.Filter") >= 0.0f);
	}

	TEST_CASE("Every word of the text is looked for in an item's name, its group and its other words, the starts of words first")
	{
		using UI::MenuFilter;
		CHECK(MenuFilter::Rank("", "Cube", "", "") == 0);
		CHECK(MenuFilter::Rank("CU", "Cube", "", "") == 0);
		CHECK(MenuFilter::Rank("text", "3D Text", "", "") == 0);
		CHECK(MenuFilter::Rank("te 3", "3D Text", "", "") == 0);
		CHECK(MenuFilter::Rank("cube  only", "Cube", "Mesh only", "") == 1);
		CHECK(MenuFilter::Rank("lamp ", "Point Light", "", "lamp bulb") == 1);
		CHECK(MenuFilter::Rank("t", "Empty", "", "") == 2);
		CHECK(MenuFilter::Rank("ube only", "Cube", "Mesh only", "") == 2);
		CHECK(MenuFilter::Rank("ulb", "Point Light", "", "lamp bulb") == 2);
		CHECK_FALSE(MenuFilter::Rank("cube light", "Cube", "Mesh only", "").has_value());
		CHECK_FALSE(MenuFilter::Rank("cubemesh", "Cube", "Mesh only", "").has_value());
		// A letter of another script is no gap between words.
		CHECK(MenuFilter::Rank("b", "\xC3\xA9" "b", "", "") == 2);
	}

	TEST_CASE("Enter adds the item whose name has a word the text starts, not one with the text inside a word")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		// "Empty" is the menu's first item and has a t; the UI's Text comes after the 3D one, whose name starts with a number.
		menu.Open();
		menu.Type("t");
		CHECK(menu.GetY("Create.Torus") < menu.GetY("Create.Empty"));
		menu.Type("ext");
		CHECK(menu.GetY("Create.3D Text") < menu.GetY("Create.UI.Text"));
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		REQUIRE(editor.Context().GetPrimarySelection());
		CHECK(editor.Context().GetPrimarySelection().HasComponent<TextComponent>());

		// Blender's names of the shapes.
		editor.HoverSceneView();
		menu.Open();
		menu.Type("uv sphere");
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		CHECK(menu.GetSelectedName() == "Sphere");
	}

	TEST_CASE("A held letter, accents and shortcuts: only what was typed since the menu opened is the text")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		menu.Open();
		// Backspace takes a whole letter.
		editor.Harness.TypeText("c\xC3\xA9");
		editor.Frames(2);
		CHECK(menu.GetText() == "c\xC3\xA9");
		menu.Press(ImGuiKey_Backspace);
		CHECK(menu.GetText() == "c");
		// A shortcut's letter is no text.
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Frames(1);
		menu.Type("c");
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		CHECK(menu.GetText() == "c");
		menu.Press(ImGuiKey_Escape);
		editor.Frames(1);
		REQUIRE_FALSE(menu.Has("ViewportAddMenu.Filter"));
		CHECK_FALSE(menu.Has("Create.Cube"));

		// The A that opened the menu is still down when the next letter comes: that letter counts.
		editor.HoverSceneView();
		editor.Harness.SetKey(ImGuiMod_Shift, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_A, true);
		editor.Harness.TypeText("A");
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiMod_Shift, false);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_C, true);
		editor.Harness.TypeText("c");
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_C, false);
		editor.Harness.SetKey(ImGuiKey_A, false);
		editor.Frames(2);
		CHECK(menu.GetText() == "c");
	}

	TEST_CASE("The Hierarchy's Create menu and the Scene view's right-click one filter as one types, too")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		const size_t steps = menu.GetSteps();
		auto text = [](std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(field.has_value(), "No ", std::string(key), " in the last frame");
			return field->Text;
		};
		for (int opening = 0; opening < 2; opening++)
		{
			CAPTURE(opening);
			REQUIRE(editor.Click("Hierarchy.Create"));
			editor.Frames(2);
			CHECK(text("HierarchyCreateMenu.Filter").empty()); // Each opening starts anew
			menu.Type("spot");
			CHECK(text("HierarchyCreateMenu.Filter") == "spot");
			CHECK_FALSE(menu.Has("Create.Cube"));
			menu.Press(ImGuiKey_Enter);
			editor.Frames(2);
			CHECK_FALSE(menu.Has("HierarchyCreateMenu.Filter"));
			CHECK(menu.GetSelectedName().starts_with("Spot Light"));
		}
		CHECK(menu.GetSteps() == steps + 2);

		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		editor.HoverSceneView();
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Frames(3);
		REQUIRE(menu.Has("ViewportContextMenu.Filter"));
		menu.Type("wedge");
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		CHECK(menu.GetSelectedName() == "Wedge");
		CHECK(menu.GetSteps() == steps + 3);
	}

	TEST_CASE("Enter on an item that is off, Room Probe while the game plays, runs nothing and keeps the menu open")
	{
		AddMenu menu;
		HarnessEditor& editor = menu.Editor;
		editor.RunToCompletion("play.start", { { "build", false } });
		editor.Frames(2);
		const size_t count = editor.Context().GetActiveScene()->GetEntityCount();
		REQUIRE(editor.Click("Hierarchy.Create"));
		editor.Frames(2);
		menu.Type("room probe");
		REQUIRE(menu.Has("Create.Room Probe"));
		CHECK_FALSE(UI::ItemProbe::Find("Create.Room Probe")->Enabled);
		menu.Press(ImGuiKey_Enter);
		editor.Frames(2);
		CHECK(menu.Has("HierarchyCreateMenu.Filter"));
		CHECK(editor.Context().GetActiveScene()->GetEntityCount() == count);
		menu.Press(ImGuiKey_Escape);
		editor.Run("play.stop");
	}
}
