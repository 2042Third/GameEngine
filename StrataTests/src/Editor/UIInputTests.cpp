#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/ViewportKeys.h"
#include "UI/ItemProbe.h"
#include "UI/UIInput.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <deque>
#include <memory>
#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// The editor's result of a command run through its runner, after frames until it answered.
	EditorCommandResult RunThroughRunner(HarnessEditor& editor, const std::string& name, const nlohmann::json& parameters)
	{
		auto completed = std::make_shared<std::optional<EditorCommandResult>>();
		editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), name, parameters,
			[completed](const EditorCommandResult& result) { *completed = result; });
		REQUIRE(editor.FramesUntil([&completed]() { return completed->has_value(); }));
		return **completed;
	}

	std::string GetHeader()
	{
		const std::optional<UI::ItemProbe::Item> header = UI::ItemProbe::Find("Viewport.ModalHeader");
		return header ? header->Text : std::string();
	}

	nlohmann::json ToPixels(const ImVec2& point)
	{
		return { point.x, point.y };
	}

}

TEST_SUITE("Editor.UI.Input")
{
	TEST_CASE("editor.uiInput presses G, X, types 2 and Enter over the Scene view: the selection moves 2 along X in one undo step")
	{
		ViewportKeys view;
		HarnessEditor& editor = view.GetEditor();
		editor.Host->Window = true;
		editor.Run("preferences.set", { { "section", EditorKeymapSettings::c_SettingsSection },
			{ "value", { { EditorKeymapSettings::c_PresetField, EditorKeymap::c_BlenderPreset } } } });
		editor.Frames(1);
		const std::optional<UUID> id = UUIDFromJson(view.GetEntity());
		REQUIRE(id.has_value());
		const Entity entity = editor.Context().GetActiveScene()->GetEntityByUUID(*id);
		REQUIRE(entity);
		const glm::vec3 start = entity.GetComponent<TransformComponent>().Translation;
		const size_t steps = editor.Context().GetUndoStack().GetHistory().size();
		// The pointer elsewhere: the input puts it over the view.
		editor.Harness.MoveMouse(ImVec2(2.0f, 2.0f));
		editor.Frames(2);

		// The backend may place the system's cursor: not while an agent's input runs, and again afterwards.
		ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_HasSetMousePos;
		bool cursorHeldMeanwhile = true;
		auto completed = std::make_shared<std::optional<EditorCommandResult>>();
		editor.Layer->GetCommandRunner().Run(editor.Context(), editor.Layer->GetCommands(), "editor.uiInput",
			{ { "events", { { { "mouse", ToPixels(view.GetPoint()) } }, { { "key", "G" } }, { { "key", "X" } }, { { "text", "2" } } } } },
			[completed](const EditorCommandResult& result) { *completed = result; });
		// A second call while the first gives its input waits its turn.
		const EditorCommandResult second = RunThroughRunner(editor, "editor.uiInput", { { "events", nlohmann::json::array() } });
		CHECK_FALSE(second.Success);
		CHECK(second.Error.find("Another editor.uiInput") != std::string::npos);
		// The first poll, a frame later, gives the first event.
		editor.Frames(1);
		REQUIRE(editor.FramesUntil([&]()
		{
			if (!completed->has_value() && (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasSetMousePos))
				cursorHeldMeanwhile = false;
			return completed->has_value();
		}));
		INFO((*completed)->Error);
		REQUIRE((*completed)->Success);
		CHECK((*completed)->Value["events"] == 4);
		// Each event in a frame of its own (G and X a press and a release each), then the frames after.
		CHECK((*completed)->Value["frames"].get<int>() == 6 + 1 + static_cast<int>(UIInput::c_DefaultFramesAfter));
		CHECK(cursorHeldMeanwhile);
		CHECK((ImGui::GetIO().BackendFlags & ImGuiBackendFlags_HasSetMousePos) != 0);

		// The header strip of the running move, as a screenshot shows it.
		CHECK(GetHeader() == "Move X: 2 m");
		CHECK(entity.GetComponent<TransformComponent>().Translation.x == doctest::Approx(start.x + 2.0f));

		editor.RunToCompletion("editor.uiInput", { { "events", { { { "key", "Enter" } } } } });
		CHECK(GetHeader().empty());
		CHECK(entity.GetComponent<TransformComponent>().Translation.x == doctest::Approx(start.x + 2.0f));
		CHECK(entity.GetComponent<TransformComponent>().Translation.y == doctest::Approx(start.y));
		CHECK(editor.Context().GetUndoStack().GetHistory().size() == steps + 1);

		// The calls are in the activity journal.
		const std::deque<CommandJournalEntry>& entries = editor.Context().GetJournal().GetEntries();
		CHECK(std::count_if(entries.begin(), entries.end(), [](const CommandJournalEntry& entry) { return entry.Command == "editor.uiInput"; }) >= 2);
	}

	TEST_CASE("editor.uiInput holds a key or button with down, holds modifiers around a key, turns the wheel and waits frames")
	{
		HarnessEditor editor;
		editor.Host->Window = true;
		editor.Frames(2);
		editor.RunToCompletion("editor.uiInput", { { "events", { { { "mouse", { 100, 80 } } }, { { "button", "Right" }, { "down", true } },
			{ { "key", "Shift" }, { "down", true } } } }, { "frames", 0 } });
		const ImGuiIO& io = ImGui::GetIO();
		CHECK(io.MousePos.x == doctest::Approx(100.0f));
		CHECK(io.MousePos.y == doctest::Approx(80.0f));
		CHECK(ImGui::IsMouseDown(ImGuiMouseButton_Right));
		CHECK(io.KeyShift);
		editor.RunToCompletion("editor.uiInput", { { "events", { { { "button", "Right" }, { "down", false } }, { { "key", "Shift" }, { "down", false } },
			{ { "key", "Ctrl+A" }, { "down", true } } } }, { "frames", 0 } });
		CHECK_FALSE(ImGui::IsMouseDown(ImGuiMouseButton_Right));
		CHECK_FALSE(io.KeyShift);
		CHECK(io.KeyCtrl);
		CHECK(ImGui::IsKeyDown(ImGuiKey_A));
		editor.RunToCompletion("editor.uiInput", { { "events", { { { "key", "Ctrl+A" }, { "down", false } } } }, { "frames", 0 } });
		CHECK_FALSE(io.KeyCtrl);
		CHECK_FALSE(ImGui::IsKeyDown(ImGuiKey_A));

		const nlohmann::json waited = editor.RunToCompletion("editor.uiInput", { { "events", { { { "wait", 5 } }, { { "wheel", { 0.5, -2 } } } } },
			{ "frames", 3 } });
		CHECK(waited["events"] == 2);
		CHECK(waited["frames"] == 5 + 1 + 3 + 1);
	}

	TEST_CASE("editor.uiInput refuses invalid events, giving nothing, and works only in an editor with a window")
	{
		HarnessEditor editor;
		editor.Frames(2);
		const EditorCommandResult windowless = RunThroughRunner(editor, "editor.uiInput", { { "events", { { { "key", "G" } } } } });
		CHECK_FALSE(windowless.Success);
		CHECK(windowless.Error.find("without a window") != std::string::npos);

		editor.Host->Window = true;
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		const nlohmann::json invalid[] = {
			nlohmann::json::object(),
			{ { "events", "G" } },
			{ { "events", { 5 } } },
			{ { "events", { nlohmann::json::object() } } },
			{ { "events", { { { "key", "G" }, { "text", "g" } } } } },
			{ { "events", { { { "key", "NoSuchKey" } } } } },
			{ { "events", { { { "key", "Any+G" } } } } },
			{ { "events", { { { "key", "LeftDrag" } } } } },
			{ { "events", { { { "key", "G" }, { "down", "yes" } } } } },
			{ { "events", { { { "text", "a" }, { "down", true } } } } },
			{ { "events", { { { "key", "G" }, { "repeat", true } } } } },
			{ { "events", { { { "button", "Button7" } } } } },
			{ { "events", { { { "mouse", { -1, 10 } } } } } },
			{ { "events", { { { "mouse", { display.x + 1.0f, 10 } } } } } },
			{ { "events", { { { "mouse", { 10 } } } } } },
			{ { "events", { { { "wheel", 1000 } } } } },
			{ { "events", { { { "text", "" } } } } },
			{ { "events", { { { "text", std::string(UIInput::c_MaxTextBytes + 1, 'a') } } } } },
			{ { "events", { { { "text", "\xff" } } } } },
			{ { "events", { { { "wait", 0 } } } } },
			{ { "events", nlohmann::json::array() }, { "frames", -1 } },
			{ { "events", nlohmann::json::array() }, { "frames", UIInput::c_MaxFramesAfter + 1 } } };
		for (const nlohmann::json& parameters : invalid)
		{
			INFO(parameters.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			const EditorCommandResult result = editor.Layer->GetCommands().Execute(editor.Context(), "editor.uiInput", parameters);
			CHECK_FALSE(result.Success);
			CHECK(result.ErrorKind == EditorCommandError::InvalidParameters);
			editor.Frames(1);
			CHECK(ImGui::GetIO().MousePos.x == mouse.x);
		}
		nlohmann::json tooMany = nlohmann::json::array();
		for (size_t index = 0; index <= UIInput::c_MaxEvents; index++)
			tooMany.push_back({ { "wait", 1 } });
		CHECK_FALSE(editor.Layer->GetCommands().Execute(editor.Context(), "editor.uiInput", { { "events", tooMany } }).Success);
	}
}
