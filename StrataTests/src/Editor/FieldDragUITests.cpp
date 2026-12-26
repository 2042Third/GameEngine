#include <doctest/doctest.h>

#include "Editor/HarnessEditor.h"

#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/UndoStack.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Audio/AudioComponents.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/GameUI/GameUIComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Undo while the mouse drags a field: the drag is cancelled, and nothing else is undone.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	struct FieldDragEditor : HarnessEditor
	{
		ImVec2 Start; // Where the drag that is going on began

		FieldDragEditor()
			: HarnessEditor({ ImVec2(1920.0f, 1080.0f), 1.0f })
		{
			Layer->DismissLauncher();
			Frames(2);
		}

		UUID Create(const std::string& name, const nlohmann::json& components)
		{
			return *UUIDFromJson(Run("entity.create", { { "name", name }, { "components", components } })["id"]);
		}

		void Select(std::initializer_list<UUID> entities)
		{
			Context().SetSelection(std::vector<UUID>(entities));
			Frames(4);
		}

		Entity Get(UUID id) { return Context().GetActiveScene()->GetEntityByUUID(id); }
		const TransformComponent& Transform(UUID id) { return Get(id).GetComponent<TransformComponent>(); }

		UI::ItemProbe::Item Probe(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return *item;
		}

		// Presses the left button in the field, at this part of its width, and moves the mouse to the right by `pixels`; it stays
		// down.
		void BeginDrag(std::string_view field, float pixels, float place = 0.5f)
		{
			const UI::ItemProbe::Item item = Probe(field);
			Start = ImVec2(item.Min.x + (item.Max.x - item.Min.x) * place, (item.Min.y + item.Max.y) * 0.5f);
			Harness.MoveMouse(Start);
			Frames(2);
			Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Frames(1);
			for (int step = 1; step <= 5; step++)
				MoveBy(pixels * static_cast<float>(step) / 5.0f);
		}

		void MoveBy(float pixels)
		{
			Harness.MoveMouse(ImVec2(Start.x + pixels, Start.y));
			Frames(1);
		}

		void Release()
		{
			Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Frames(3);
		}

		void PressChord(ImGuiKey key)
		{
			Harness.SetKey(ImGuiMod_Ctrl, true);
			Harness.SetKey(key, true);
			Frames(1);
			Harness.SetKey(key, false);
			Harness.SetKey(ImGuiMod_Ctrl, false);
			Frames(1);
		}

		// Ctrl+Z with the button still down, then more movement and the release: `isAtStart` holds from the frame of the key on,
		// and the history is as it was before the drag, without a step to redo.
		template<typename Predicate>
		void CancelAndRelease(const std::vector<std::string>& history, Predicate&& isAtStart)
		{
			const UndoStack& undo = Context().GetUndoStack();
			PressChord(ImGuiKey_Z);
			CHECK(isAtStart());
			CHECK(undo.GetHistory() == history);
			CHECK_FALSE(undo.CanRedo());
			MoveBy(200.0f);
			MoveBy(-150.0f);
			CHECK(isAtStart());
			Release();
			CHECK(isAtStart());
			CHECK(undo.GetHistory() == history);
			CHECK(undo.GetPosition() == history.size());
			CHECK_FALSE(undo.CanRedo());
		}

		void PressKey(ImGuiKey key)
		{
			Harness.SetKey(key, true);
			Frames(1);
			Harness.SetKey(key, false);
			Frames(2);
		}
	};

}

TEST_SUITE("Editor.UI.FieldDrag")
{
	TEST_CASE("Ctrl+Z while a field is dragged puts its value back and undoes no earlier step; the next Ctrl+Z does")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } } } } });
		editor.Run("component.set", { { "entity", UUIDToJson(crate) }, { "component", "Transform" }, { "values", { { "Scale", { 2.0, 2.0, 2.0 } } } } });
		editor.Select({ crate });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		REQUIRE(history.size() == 2);

		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		CHECK(editor.Transform(crate).Translation.x > 1.5f);
		CHECK(editor.Context().GetUndoStack().GetHistory().size() == history.size() + 1);
		// Redo has nothing to do with a drag.
		editor.PressChord(ImGuiKey_Y);
		CHECK(editor.Transform(crate).Translation.x > 1.5f);
		editor.CancelAndRelease(history, [&]() { return editor.Transform(crate).Translation == glm::vec3(1.0f, 2.0f, 3.0f); });
		CHECK(editor.Transform(crate).Scale == glm::vec3(2.0f));

		// The field drags again, one step, and Ctrl+Z after the release takes that step, then the one before.
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		editor.Release();
		CHECK(editor.Transform(crate).Translation.x > 1.5f);
		CHECK(editor.Context().GetUndoStack().GetHistory().size() == history.size() + 1);
		editor.PressChord(ImGuiKey_Z);
		CHECK(editor.Transform(crate).Translation.x == 1.0f);
		editor.PressChord(ImGuiKey_Z);
		CHECK(editor.Transform(crate).Scale == glm::vec3(1.0f));
	}

	TEST_CASE("A drag that has not moved yet, or is back at its start, is cancelled without undoing anything")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } } } } });
		editor.Select({ crate });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 0.0f);
		editor.CancelAndRelease(history, [&]() { return editor.Get(crate) && editor.Transform(crate).Translation == glm::vec3(1.0f, 2.0f, 3.0f); });
	}

	TEST_CASE("A cancelled drag gives back what could be redone before it, and Redo waits for the end of a drag")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } } } } });
		editor.Run("component.set", { { "entity", UUIDToJson(crate) }, { "component", "Transform" }, { "values", { { "Translation", { 9.0, 2.0, 3.0 } } } } });
		editor.Select({ crate });
		UndoStack& undo = editor.Context().GetUndoStack();
		undo.MarkSaved();
		const std::vector<std::string> history = undo.GetHistory();
		editor.PressChord(ImGuiKey_Z);
		editor.Frames(3);
		const auto isAtStart = [&]()
		{
			CHECK(editor.Transform(crate).Translation == glm::vec3(1.0f, 2.0f, 3.0f));
			CHECK(undo.GetHistory() == history);
			CHECK(undo.GetPosition() == history.size() - 1);
			CHECK(undo.CanRedo());
		};
		isAtStart();

		// Held where it was pressed: neither key applies a step under the drag.
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 0.0f);
		editor.PressChord(ImGuiKey_Y);
		isAtStart();
		editor.PressChord(ImGuiKey_Z);
		isAtStart();
		editor.Release();
		isAtStart();
		// Moved: the drag is a step, which cut off the redo until it is cancelled.
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		CHECK_FALSE(undo.CanRedo());
		editor.PressChord(ImGuiKey_Z);
		isAtStart();
		editor.Release();
		isAtStart();
		CHECK(editor.Context().IsSceneModified());
		editor.PressChord(ImGuiKey_Y);
		CHECK(editor.Transform(crate).Translation.x == 9.0f);
		CHECK_FALSE(editor.Context().IsSceneModified());
	}

	TEST_CASE("A drag moved and brought back, or cancelled on a saved scene, leaves nothing to save")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } } } } });
		editor.Select({ crate });
		editor.Context().GetUndoStack().MarkSaved();
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		const auto isAtStart = [&]() { return editor.Transform(crate).Translation == glm::vec3(1.0f, 2.0f, 3.0f) && !editor.Context().IsSceneModified(); };
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		CHECK(editor.Context().IsSceneModified());
		editor.CancelAndRelease(history, isAtStart);
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		editor.MoveBy(0.0f);
		CHECK(isAtStart());
		editor.CancelAndRelease(history, isAtStart);
	}

	TEST_CASE("Escape cancels a drag as Ctrl+Z does, and closes nothing the field is in")
	{
		FieldDragEditor editor;
		const UUID lamp = editor.Create("Lamp", { { "PointLight", { { "Color", { 1.0, 0.5, 0.25 } } } } });
		editor.Select({ lamp });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		CHECK(editor.Transform(lamp).Translation.x > 0.5f);
		editor.PressKey(ImGuiKey_Escape);
		CHECK(editor.Transform(lamp).Translation.x == 0.0f);
		editor.MoveBy(200.0f);
		editor.Release();
		CHECK(editor.Transform(lamp).Translation.x == 0.0f);
		CHECK(editor.Context().GetUndoStack().GetHistory() == history);
		CHECK_FALSE(editor.Context().GetUndoStack().CanRedo());
		CHECK(static_cast<bool>(editor.Context().GetPrimarySelection()));

		REQUIRE(editor.Click("Inspector.PointLight.Color.Swatch"));
		editor.Frames(3);
		editor.BeginDrag("Inspector.PointLight.Color.PickerArea", 20.0f);
		CHECK(editor.Get(lamp).GetComponent<PointLightComponent>().Color != glm::vec3(1.0f, 0.5f, 0.25f));
		editor.PressKey(ImGuiKey_Escape);
		CHECK(editor.Get(lamp).GetComponent<PointLightComponent>().Color == glm::vec3(1.0f, 0.5f, 0.25f));
		CHECK(UI::ItemProbe::Find("Inspector.PointLight.Color.PickerArea").has_value());
		editor.Release();
		CHECK(editor.Context().GetUndoStack().GetHistory() == history);
		// The next Escape is the picker's.
		editor.PressKey(ImGuiKey_Escape);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.PointLight.Color.PickerArea").has_value());
	}

	TEST_CASE("A right click cancels a drag as Escape does, and opens or closes nothing")
	{
		FieldDragEditor editor;
		const UUID lamp = editor.Create("Lamp", { { "PointLight", { { "Color", { 1.0, 0.5, 0.25 } } } } });
		editor.Select({ lamp });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		auto rightClick = [&editor]()
		{
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			editor.Frames(2);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			editor.Frames(2);
		};
		auto hasPopup = []() { return ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel); };

		// Over the field, whose menu (copy, paste, reset) a right click opens at other times.
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 40.0f);
		CHECK(editor.Transform(lamp).Translation.x > 0.1f);
		editor.MoveBy(0.0f);
		editor.MoveBy(4.0f);
		rightClick();
		CHECK(editor.Transform(lamp).Translation.x == 0.0f);
		CHECK_FALSE(hasPopup());
		editor.MoveBy(200.0f);
		editor.Release();
		CHECK(editor.Transform(lamp).Translation.x == 0.0f);
		CHECK(editor.Context().GetUndoStack().GetHistory() == history);
		CHECK_FALSE(editor.Context().GetUndoStack().CanRedo());
		CHECK_FALSE(hasPopup());
		CHECK(static_cast<bool>(editor.Context().GetPrimarySelection()));

		// Over the Scene view, where the drag led: no menu there, no camera flying.
		const glm::mat4 view = editor.Context().GetViewport().GetCamera().GetViewMatrix();
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 40.0f);
		const UI::ItemProbe::Item image = editor.Probe("Viewport.Image");
		editor.Harness.MoveMouse(image.GetCenter());
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(2);
		editor.Harness.MoveMouse(ImVec2(image.GetCenter().x + 60.0f, image.GetCenter().y));
		editor.Frames(2);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Release();
		CHECK(editor.Transform(lamp).Translation.x == 0.0f);
		CHECK(editor.Context().GetUndoStack().GetHistory() == history);
		CHECK_FALSE(hasPopup());
		CHECK(editor.Context().GetViewport().GetCamera().GetViewMatrix() == view);

		// A popup the field is in stays; the next right click works as ever.
		REQUIRE(editor.Click("Inspector.PointLight.Color.Swatch"));
		editor.Frames(3);
		editor.BeginDrag("Inspector.PointLight.Color.PickerArea", 20.0f);
		CHECK(editor.Get(lamp).GetComponent<PointLightComponent>().Color != glm::vec3(1.0f, 0.5f, 0.25f));
		rightClick();
		CHECK(editor.Get(lamp).GetComponent<PointLightComponent>().Color == glm::vec3(1.0f, 0.5f, 0.25f));
		CHECK(UI::ItemProbe::Find("Inspector.PointLight.Color.PickerArea").has_value());
		editor.Release();
		CHECK(editor.Context().GetUndoStack().GetHistory() == history);
		editor.PressKey(ImGuiKey_Escape);
		CHECK_FALSE(hasPopup());
		const UI::ItemProbe::Item field = editor.Probe("Inspector.Transform.Translation.X.Value");
		editor.Harness.MoveMouse(field.GetCenter());
		editor.Frames(2);
		rightClick();
		CHECK(hasPopup());
	}

	TEST_CASE("A cancelled drag of a dimension, which applies when the drag ends, resizes nothing")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Scale", { 2.0, 1.0, 1.0 } } } }, { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } });
		editor.Select({ crate });
		const std::string size = editor.Probe("Inspector.Dimensions.X.Value").Text;
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("Inspector.Dimensions.X.Value", 100.0f);
		CHECK(editor.Probe("Inspector.Dimensions.X.Value").Text != size);
		editor.CancelAndRelease(history, [&]()
		{
			return editor.Transform(crate).Scale == glm::vec3(2.0f, 1.0f, 1.0f) && editor.Probe("Inspector.Dimensions.X.Value").Text == size;
		});
	}

	TEST_CASE("A step an agent records during a drag stays when the drag is cancelled")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } } } } });
		editor.Select({ crate });
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		const UUID other = editor.Create("Agent's Lamp", { { "PointLight", nlohmann::json::object() } });
		editor.PressChord(ImGuiKey_Z);
		CHECK(static_cast<bool>(editor.Get(other)));
		CHECK(editor.Transform(crate).Translation == glm::vec3(1.0f, 2.0f, 3.0f));
		editor.MoveBy(150.0f);
		editor.Release();
		CHECK(static_cast<bool>(editor.Get(other)));
		CHECK(editor.Transform(crate).Translation == glm::vec3(1.0f, 2.0f, 3.0f));
	}

	TEST_CASE("The latest step is dropped only where Undo would undo it")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", nlohmann::json::object());
		editor.Select({ crate });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.Run("play.start");
		std::string error;
		CHECK_FALSE(editor.Context().DropLatestStep(&error));
		CHECK_FALSE(error.empty());
		CHECK(editor.Context().GetUndoStack().GetHistory() == history);
		editor.Run("play.stop");
		REQUIRE(editor.Context().DropLatestStep(&error));
		CHECK_FALSE(static_cast<bool>(editor.Get(crate)));
		CHECK_FALSE(static_cast<bool>(editor.Context().GetPrimarySelection()));
		CHECK_FALSE(editor.Context().GetUndoStack().CanRedo());
	}

	TEST_CASE("Several entities get their own values back, those that differed too")
	{
		FieldDragEditor editor;
		const UUID first = editor.Create("First", { { "Transform", { { "Translation", { 1.0, 0.0, 0.0 } } } } });
		const UUID second = editor.Create("Second", { { "Transform", { { "Translation", { 5.0, 7.0, 0.0 } } } } });
		editor.Select({ first, second });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		CHECK(editor.Transform(first).Translation.x == editor.Transform(second).Translation.x);
		editor.CancelAndRelease(history, [&]()
		{
			return editor.Transform(first).Translation == glm::vec3(1.0f, 0.0f, 0.0f) && editor.Transform(second).Translation == glm::vec3(5.0f, 7.0f, 0.0f);
		});
		CHECK(editor.Probe("Inspector.Transform.Translation.X.Value").Text == "--");
	}

	TEST_CASE("A rotation shows the angles it showed before the drag")
	{
		FieldDragEditor editor;
		// A yaw of 135 degrees reads back from its rotation as other angles.
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Rotation", { 0.0, 135.0, 0.0 } } } } });
		editor.Select({ crate });
		const glm::quat rotation = editor.Transform(crate).Rotation;
		const std::string yaw = editor.Probe("Inspector.Transform.Rotation.Y.Value").Text;
		const std::string pitch = editor.Probe("Inspector.Transform.Rotation.X.Value").Text;
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("Inspector.Transform.Rotation.Y.Value", 100.0f);
		CHECK(editor.Transform(crate).Rotation != rotation);
		editor.CancelAndRelease(history, [&]() { return editor.Transform(crate).Rotation == rotation; });
		CHECK(editor.Probe("Inspector.Transform.Rotation.Y.Value").Text == yaw);
		CHECK(editor.Probe("Inspector.Transform.Rotation.X.Value").Text == pitch);
	}

	TEST_CASE("A slider's track and a color's picker are cancelled as fields are")
	{
		FieldDragEditor editor;
		const UUID speaker = editor.Create("Speaker", { { "AudioSource", { { "Volume", 1.0 } } } });
		const UUID lamp = editor.Create("Lamp", { { "PointLight", { { "Color", { 1.0, 0.5, 0.25 } } } } });
		editor.Select({ speaker });
		std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("Inspector.AudioSource.Volume.Track", 30.0f);
		CHECK(editor.Get(speaker).GetComponent<AudioSourceComponent>().Volume != 1.0f);
		editor.CancelAndRelease(history, [&]() { return editor.Get(speaker).GetComponent<AudioSourceComponent>().Volume == 1.0f; });

		editor.Select({ lamp });
		REQUIRE(editor.Click("Inspector.PointLight.Color.Swatch"));
		editor.Frames(3);
		editor.BeginDrag("Inspector.PointLight.Color.PickerArea", 20.0f);
		CHECK(editor.Get(lamp).GetComponent<PointLightComponent>().Color != glm::vec3(1.0f, 0.5f, 0.25f));
		editor.CancelAndRelease(history, [&]() { return editor.Get(lamp).GetComponent<PointLightComponent>().Color == glm::vec3(1.0f, 0.5f, 0.25f); });
	}

	TEST_CASE("The margins and the position of a stretched UI rect, which its own drawer edits, are cancelled too")
	{
		FieldDragEditor editor;
		const nlohmann::json canvas = editor.Run("ui.create", { { "type", "canvas" } });
		const UUID panel = *UUIDFromJson(editor.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] } })["entity"]);
		editor.Run("component.set", { { "entity", UUIDToJson(panel) }, { "component", "UIRect" },
			{ "values", { { "AnchorMin", { 0.0, 0.0 } }, { "AnchorMax", { 1.0, 0.0 } }, { "Position", { 10.0, 20.0 } }, { "Size", { -40.0, 50.0 } } } } });
		editor.Select({ panel });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		const auto rect = [&]() { return editor.Get(panel).GetComponent<UIRectComponent>(); };
		for (const char* field : { "Inspector.UIRect.PosY", "Inspector.UIRect.Left" })
		{
			CAPTURE(field);
			editor.BeginDrag(field, 60.0f);
			CHECK((rect().Position != glm::vec2(10.0f, 20.0f) || rect().Size != glm::vec2(-40.0f, 50.0f)));
			editor.CancelAndRelease(history, [&]() { return rect().Position == glm::vec2(10.0f, 20.0f) && rect().Size == glm::vec2(-40.0f, 50.0f); });
		}
	}

	TEST_CASE("While the game plays, the running scene's value goes back, though it has no undo step")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } } } } });
		editor.Run("play.start");
		editor.Frames(2);
		editor.Layer->GetPanels().Focus(EditorPanels::c_Inspector);
		editor.Select({ crate });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		CHECK(editor.Transform(crate).Translation.x > 1.5f);
		editor.CancelAndRelease(history, [&]() { return editor.Transform(crate).Translation == glm::vec3(1.0f, 2.0f, 3.0f); });
		editor.Run("play.stop");
	}

	TEST_CASE("The editor's own settings go back too, and the scene's latest step stays")
	{
		// The Scene view's camera and snap steps and the Content Browser's tile size, which have no undo steps: Ctrl+Z and Escape
		// left their drags going on.
		FieldDragEditor editor;
		const std::filesystem::path root = CreateTemporaryDirectory("FieldDragSettings");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
		editor.Create("Crate", nlohmann::json::object());
		editor.Frames(4);
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		REQUIRE_FALSE(history.empty());
		EditorViewport& viewport = editor.Context().GetViewport();
		const auto drag = [&](const char* popup, const char* field, const auto& read, float pixels = 30.0f, float place = 0.5f)
		{
			CAPTURE(std::string_view(field));
			if (popup)
			{
				REQUIRE(editor.Click(popup));
				editor.Frames(2);
			}
			const auto before = read();
			editor.BeginDrag(field, pixels, place);
			CHECK(read() != before);
			editor.CancelAndRelease(history, [&]() { return read() == before; });
			// The cancel closed nothing: the field drags again (later than a double click, which would type into it).
			editor.Frames(30);
			editor.BeginDrag(field, pixels, place);
			CHECK(read() != before);
			editor.PressKey(ImGuiKey_Escape);
			CHECK(read() == before);
			editor.Release();
			CHECK(editor.Context().GetUndoStack().GetHistory() == history);
			if (popup)
			{
				editor.PressKey(ImGuiKey_Escape);
				CHECK_FALSE(UI::ItemProbe::Find(field));
			}
		};
		drag("Viewport.Camera", "Viewport.Camera.FieldOfView", [&]() { return viewport.GetCamera().GetFOV(); });
		// The near plane, then the far one, whose three shown digits need a long drag to change.
		const auto clipPlanes = [&]() { return glm::vec2(viewport.GetCamera().GetNear(), viewport.GetCamera().GetFar()); };
		drag("Viewport.Camera", "Viewport.Camera.ClipPlanes", clipPlanes, 30.0f, 0.1f);
		drag("Viewport.Camera", "Viewport.Camera.ClipPlanes", clipPlanes, 200.0f);
		drag("Viewport.Camera", "Viewport.Camera.FlySpeed", [&]() { return viewport.GetCamera().GetFlySpeed(); });
		drag("Toolbar.SnapSteps", "Toolbar.SnapStep.Move", [&]() { return viewport.GetToolSettings().TranslateSnap; });
		drag("Toolbar.SnapSteps", "Toolbar.SnapStep.Rotate", [&]() { return viewport.GetToolSettings().RotateSnap; });
		drag("Toolbar.SnapSteps", "Toolbar.SnapStep.Scale", [&]() { return viewport.GetToolSettings().ScaleSnap; });
		editor.Layer->GetPanels().Focus(EditorPanels::c_ContentBrowser);
		editor.Frames(3);
		drag(nullptr, "ContentBrowser.TileSize", [&]() { return editor.Probe("ContentBrowser.TileSize").Text; });
	}

	TEST_CASE("While the game plays, a cancelled drag gives each of several entities its own value back")
	{
		FieldDragEditor editor;
		const UUID low = editor.Create("Low", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } }, { "Rotation", { 0.0, 20.0, 0.0 } } } }, { "PointLight", { { "Intensity", 5.0 } } } });
		const UUID high = editor.Create("High", { { "Transform", { { "Translation", { 7.0, 8.0, 9.0 } }, { "Rotation", { 0.0, 60.0, 0.0 } } } }, { "PointLight", { { "Intensity", 50.0 } } } });
		editor.Run("play.start");
		editor.Frames(2);
		editor.Layer->GetPanels().Focus(EditorPanels::c_Inspector);
		editor.Select({ low, high });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		const glm::quat rotations[] = { editor.Transform(low).Rotation, editor.Transform(high).Rotation };
		const auto isAtStart = [&]()
		{
			return editor.Transform(low).Translation == glm::vec3(1.0f, 2.0f, 3.0f) && editor.Transform(high).Translation == glm::vec3(7.0f, 8.0f, 9.0f)
				&& editor.Transform(low).Rotation == rotations[0] && editor.Transform(high).Rotation == rotations[1]
				&& editor.Get(low).GetComponent<PointLightComponent>().Intensity == 5.0f && editor.Get(high).GetComponent<PointLightComponent>().Intensity == 50.0f;
		};
		REQUIRE(isAtStart());
		for (const char* field : { "Inspector.Transform.Translation.X.Value", "Inspector.Transform.Rotation.Y.Value", "Inspector.PointLight.Intensity" })
		{
			CAPTURE(field);
			editor.BeginDrag(field, 100.0f);
			CHECK_FALSE(isAtStart());
			editor.CancelAndRelease(history, isAtStart);
		}
		// A drag that ends as an edit is none to go back to: the next one starts from what it left.
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		editor.Release();
		const float left = editor.Transform(low).Translation.x;
		CHECK(left > 1.5f);
		CHECK(editor.Transform(high).Translation.x == left);
		editor.BeginDrag("Inspector.Transform.Translation.X.Value", 100.0f);
		editor.CancelAndRelease(history, [&]() { return editor.Transform(low).Translation.x == left && editor.Transform(high).Translation.x == left; });
		editor.Run("play.stop");
		CHECK(isAtStart());
	}

	TEST_CASE("While the game plays, a cancelled drag gives back what it changed when the selection changes under it")
	{
		FieldDragEditor editor;
		const auto create = [&editor](const std::string& name, float x) { return editor.Create(name, { { "Transform", { { "Translation", { x, 0.0, 0.0 } } } } }); };
		const UUID low = create("Low", 1.0f);
		const UUID high = create("High", 7.0f);
		const UUID other = create("Other", 20.0f);
		constexpr const char* c_Field = "Inspector.Transform.Translation.X.Value";
		editor.Run("play.start");
		editor.Frames(2);
		editor.Layer->GetPanels().Focus(EditorPanels::c_Inspector);
		editor.Select({ low, high });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		const auto getX = [&editor](UUID id) { return editor.Transform(id).Translation.x; };

		// An agent selects another in place of the second while the mouse holds the field, and the drag goes on.
		editor.BeginDrag(c_Field, 100.0f);
		CHECK(getX(high) != 7.0f);
		editor.Run("selection.set", { { "entities", { UUIDToJson(low), UUIDToJson(other) } } });
		editor.MoveBy(120.0f);
		editor.MoveBy(140.0f);
		CHECK(getX(other) != 20.0f);
		editor.CancelAndRelease(history, [&]() { return getX(low) == 1.0f && getX(high) == 7.0f && getX(other) == 20.0f; });
		editor.Run("play.stop");

		// The game destroys the first one, whose value the field showed: the other gets its own back.
		editor.Run("play.start");
		editor.Frames(2);
		editor.Select({ low, high });
		editor.BeginDrag(c_Field, 100.0f);
		CHECK(getX(high) != 7.0f);
		REQUIRE(editor.Get(low));
		editor.Context().GetActiveScene()->DestroyEntity(editor.Get(low));
		editor.MoveBy(110.0f);
		CHECK_FALSE(editor.Get(low));
		editor.CancelAndRelease(history, [&]() { return getX(high) == 7.0f; });
		editor.Run("play.stop");
	}

	TEST_CASE("While the game plays, a cancelled drag of stretched UI rects gives each its own place back")
	{
		FieldDragEditor editor;
		const nlohmann::json canvas = editor.Run("ui.create", { { "type", "canvas" } });
		const auto create = [&](const nlohmann::json& position, const nlohmann::json& size)
		{
			const nlohmann::json panel = editor.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] } })["entity"];
			editor.Run("component.set", { { "entity", panel }, { "component", "UIRect" },
				{ "values", { { "AnchorMin", { 0.0, 0.0 } }, { "AnchorMax", { 1.0, 0.0 } }, { "Position", position }, { "Size", size } } } });
			return *UUIDFromJson(panel);
		};
		const UUID first = create({ 10.0, 20.0 }, { -40.0, 50.0 });
		const UUID second = create({ 30.0, 90.0 }, { -120.0, 70.0 });
		editor.Run("play.start");
		editor.Frames(2);
		editor.Layer->GetPanels().Focus(EditorPanels::c_Inspector);
		editor.Select({ first, second });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		const auto isAt = [&](UUID id, const glm::vec2& position, const glm::vec2& size)
		{
			const UIRectComponent& rect = editor.Get(id).GetComponent<UIRectComponent>();
			return rect.Position == position && rect.Size == size;
		};
		const auto isAtStart = [&]() { return isAt(first, { 10.0f, 20.0f }, { -40.0f, 50.0f }) && isAt(second, { 30.0f, 90.0f }, { -120.0f, 70.0f }); };
		REQUIRE(isAtStart());
		for (const char* field : { "Inspector.UIRect.Left", "Inspector.UIRect.Right", "Inspector.UIRect.PosY", "Inspector.UIRect.Height" })
		{
			CAPTURE(field);
			editor.BeginDrag(field, 60.0f);
			CHECK_FALSE(isAtStart());
			editor.CancelAndRelease(history, isAtStart);
		}
		// One that ends as an edit is none to go back to.
		editor.BeginDrag("Inspector.UIRect.PosY", 60.0f);
		editor.Release();
		const glm::vec2 left = editor.Get(second).GetComponent<UIRectComponent>().Position;
		CHECK(left.y != 90.0f);
		editor.BeginDrag("Inspector.UIRect.PosY", 60.0f);
		editor.CancelAndRelease(history, [&]() { return isAt(second, left, { -120.0f, 70.0f }); });
		editor.Run("play.stop");
	}

	TEST_CASE("A material's dragged value goes back and its file is not written")
	{
		FieldDragEditor editor;
		const std::filesystem::path root = CreateTemporaryDirectory("FieldDragUI");
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(root / "Game") }, { "name", "Game" } });
		const AssetHandle glass = *UUIDFromJson(editor.Run("material.create", { { "path", "Materials/Glass.stmat" }, { "properties", { { "IOR", 1.5 } } } })["asset"]);
		editor.Context().SetInspectedAsset(glass);
		editor.Run("editor.showPanel", { { "panel", "AssetInspector" } });
		editor.Frames(4);
		const auto roughness = [&]()
		{
			const Ref<Material> material = AssetManager::GetAsset<Material>(glass);
			REQUIRE(material);
			return material->GetProperties().Roughness;
		};
		const std::filesystem::path file = root / "Game" / "Assets" / "Materials" / "Glass.stmat";
		const std::optional<std::string> saved = FileSystem::ReadText(file);
		REQUIRE(saved);
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("AssetInspector.Material.Roughness", 60.0f);
		CHECK(roughness() != 0.5f);
		editor.CancelAndRelease(history, [&]() { return roughness() == 0.5f; });
		CHECK(FileSystem::ReadText(file) == saved);
	}

	TEST_CASE("The scene's gravity, which is applied when a drag ends, is not applied by a cancelled one")
	{
		FieldDragEditor editor;
		editor.Context().ClearSelection();
		editor.Frames(2);
		REQUIRE(editor.Click("Inspector.Physics"));
		editor.Frames(2);
		const std::string shown = editor.Probe("Inspector.Scene.Gravity.Y.Value").Text;
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		editor.BeginDrag("Inspector.Scene.Gravity.Y.Value", 100.0f);
		CHECK(editor.Probe("Inspector.Scene.Gravity.Y.Value").Text != shown);
		editor.CancelAndRelease(history, [&]() { return editor.Probe("Inspector.Scene.Gravity.Y.Value").Text == shown; });
		CHECK(editor.Context().GetActiveScene()->GetSettings().Gravity == SceneSettings().Gravity);
	}

	TEST_CASE("In a field that types, Ctrl+Z stays the text's")
	{
		FieldDragEditor editor;
		const UUID crate = editor.Create("Crate", { { "Transform", { { "Translation", { 1.0, 2.0, 3.0 } } } } });
		editor.Select({ crate });
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		const UI::ItemProbe::Item field = editor.Probe("Inspector.Transform.Translation.X.Value");
		editor.ClickAt(ImVec2((field.Min.x + field.Max.x) * 0.5f, (field.Min.y + field.Max.y) * 0.5f));
		editor.Frames(3);
		REQUIRE(ImGui::GetIO().WantTextInput);
		editor.Harness.TypeText("7");
		editor.Frames(1);
		// Text is selected with the mouse meanwhile.
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(2);
		editor.PressChord(ImGuiKey_Z);
		CHECK(ImGui::GetIO().WantTextInput);
		CHECK(editor.Context().GetUndoStack().GetHistory() == history);
		CHECK(static_cast<bool>(editor.Get(crate)));
		editor.Release();
	}
}
