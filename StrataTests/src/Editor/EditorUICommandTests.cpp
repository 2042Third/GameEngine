#include <doctest/doctest.h>

#include "Editor/CanvasEdit.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/UIRectEdit.h"
#include "TestHelpers.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Timestep.h>
#include <Strata/GameUI/GameUIComponents.h>
#include <Strata/Input/Input.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	struct UICommandHarness
	{
		EditorContext Context;
		EditorCommandRegistry Commands;

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		nlohmann::json SceneSnapshot() const
		{
			return SceneSerializer::Serialize(*Context.GetEditScene())["Scene"]["Entities"];
		}

		EditorCommandResult Fail(std::string_view name, const nlohmann::json& parameters)
		{
			EditorCommandResult result = Commands.Execute(Context, name, parameters);
			REQUIRE_FALSE(result.IsPending());
			CHECK_FALSE(result.Success);
			return result;
		}

		Entity Find(const nlohmann::json& id)
		{
			return Context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(id));
		}
	};

	// A project that plays (input.click and input.type need a running game), with frames run as the application runs them:
	// input frame, editor update, then the pending commands.
	struct PlayingUIHarness
	{
		EditorContext Context { EditorContextSpecification { false, false } };
		EditorCommandRegistry Commands;
		EditorCommandRunner Runner;

		PlayingUIHarness()
		{
			Input::Reset();
			const std::filesystem::path directory = Tests::CreateTemporaryDirectory("EditorUIInput") / "UI Game";
			Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "UI Game" } });
		}

		~PlayingUIHarness()
		{
			Context.Stop();
			Input::Reset();
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		// Runs a command through the runner, a frame at a time, until it answers.
		EditorCommandResult RunFrames(std::string_view name, const nlohmann::json& parameters)
		{
			std::optional<EditorCommandResult> result;
			Runner.Run(Context, Commands, name, parameters, [&result](const EditorCommandResult& answer) { result = answer; });
			for (int frame = 0; frame < 120 && !result; frame++)
				Frame();
			REQUIRE(result.has_value());
			return *result;
		}

		void Frame()
		{
			Input::BeginFrame();
			Context.Update(Timestep(1.0f / 60.0f));
			Runner.Update(Context);
		}

		Entity Find(const nlohmann::json& id)
		{
			return Context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(id));
		}
	};

	glm::vec4 ToRect(const nlohmann::json& rect)
	{
		REQUIRE(rect.is_array());
		REQUIRE(rect.size() == 4);
		return { rect[0].get<float>(), rect[1].get<float>(), rect[2].get<float>(), rect[3].get<float>() };
	}

}

TEST_SUITE("Editor.UICommands")
{
	TEST_CASE("Adding a UI component adds the rect it requires in the same undo step")
	{
		UICommandHarness harness;
		const std::string id = harness.Run("entity.create", { { "name", "Badge" } })["id"].get<std::string>();
		const nlohmann::json before = harness.SceneSnapshot();

		harness.Run("component.add", { { "entity", id }, { "component", "UIImage" }, { "values", { { "CornerRadius", 4.0 } } } });
		const nlohmann::json badge = harness.Run("entity.get", { { "entity", id } });
		CHECK(badge["components"].contains("UIRect"));
		CHECK(badge["components"]["UIImage"]["CornerRadius"] == 4.0);
		const nlohmann::json added = harness.SceneSnapshot();

		harness.Run("edit.undo");
		CHECK(harness.SceneSnapshot() == before);
		harness.Run("edit.redo");
		CHECK(harness.SceneSnapshot() == added);

		// entity.create with a UI component adds the rect too.
		const std::string label = harness.Run("entity.create", { { "name", "Label" }, { "components", { { "UIText", { { "Text", "Hi" } } } } } })["id"].get<std::string>();
		CHECK(harness.Run("entity.get", { { "entity", label } })["components"].contains("UIRect"));
	}

	TEST_CASE("ui.create makes each element ready to use in one undo step, under a new canvas when its parent is outside one")
	{
		UICommandHarness harness;
		const nlohmann::json empty = harness.SceneSnapshot();
		const nlohmann::json button = harness.Run("ui.create", { { "type", "button" }, { "text", "Play" } });
		REQUIRE(button["created"].size() == 3); // Canvas, button, label
		CHECK(button["created"][0] == button["canvas"]);
		const Entity canvas = harness.Find(button["canvas"]);
		CHECK(canvas.HasComponent<UICanvasComponent>());
		CHECK(canvas.GetName() == "Canvas");
		const Entity play = harness.Find(button["entity"]);
		CHECK(play.GetName() == "Button");
		CHECK(play.GetParent() == canvas);
		CHECK((play.HasComponent<UIButtonComponent>() && play.HasComponent<UISelectableComponent>() && play.HasComponent<UIImageComponent>()));
		CHECK(harness.Find(button["parts"]["label"]).GetComponent<UITextComponent>().Text == "Play");
		// A neutral look rather than a saturated accent (the action audit's pause menu): a grey, framed button whose tints
		// brighten it under the pointer and darken it when pressed.
		const UIImageComponent& buttonImage = play.GetComponent<UIImageComponent>();
		const UISelectableComponent& buttonTints = play.GetComponent<UISelectableComponent>();
		const float saturation = std::max({ buttonImage.Color.r, buttonImage.Color.g, buttonImage.Color.b })
			- std::min({ buttonImage.Color.r, buttonImage.Color.g, buttonImage.Color.b });
		CHECK(saturation < 0.08f);
		CHECK(buttonImage.BorderWidth > 0.0f);
		CHECK(buttonTints.HoverColor.r > buttonTints.NormalColor.r);
		CHECK(buttonTints.PressedColor.r < buttonTints.NormalColor.r);
		// Keyboard and gamepad focus is the brightest, well apart from rest and from hover (the person review measured focus
		// 11 levels from rest): at least 24 of 255 brighter than rest and 16 than hover, before the display's encoding.
		CHECK(buttonTints.FocusedColor.r > buttonTints.HoverColor.r);
		CHECK((buttonTints.FocusedColor.r - buttonTints.NormalColor.r) * buttonImage.Color.r * 255.0f >= 24.0f);
		CHECK((buttonTints.FocusedColor.r - buttonTints.HoverColor.r) * buttonImage.Color.r * 255.0f >= 16.0f);
		// At the default screen (1920x1080) the 1920x1080 canvas has one unit per pixel: a 220x56 button in the middle.
		CHECK(ToRect(button["rect"]) == glm::vec4(850.0f, 512.0f, 220.0f, 56.0f));
		harness.Run("edit.undo");
		CHECK(harness.SceneSnapshot() == empty);
		harness.Run("edit.redo");

		// Under a canvas no new one; under an entity outside canvases a new one.
		const nlohmann::json toggle = harness.Run("ui.create", { { "type", "toggle" }, { "parent", button["canvas"] }, { "name", "Sound" } });
		CHECK(toggle["canvas"] == button["canvas"]);
		CHECK(toggle["created"].size() == 4); // Toggle, box, checkmark, label
		const Entity sound = harness.Find(toggle["entity"]);
		CHECK(sound.GetComponent<UIToggleComponent>().Checkmark == harness.Find(toggle["parts"]["checkmark"]).GetUUID());
		CHECK(sound.GetComponent<UISelectableComponent>().TargetImage == harness.Find(toggle["parts"]["background"]).GetUUID());
		const nlohmann::json slider = harness.Run("ui.create", { { "type", "slider" }, { "parent", toggle["entity"] } });
		CHECK(slider["canvas"] == button["canvas"]);
		const Entity sliderEntity = harness.Find(slider["entity"]);
		CHECK(sliderEntity.GetComponent<UISliderComponent>().Fill == harness.Find(slider["parts"]["fill"]).GetUUID());
		CHECK(sliderEntity.GetComponent<UISliderComponent>().Handle == harness.Find(slider["parts"]["handle"]).GetUUID());
		const std::string plain = harness.Run("entity.create", { { "name", "Plain" } })["id"].get<std::string>();
		const nlohmann::json image = harness.Run("ui.create", { { "type", "image" }, { "parent", plain } });
		CHECK(image["canvas"] != button["canvas"]);
		CHECK_FALSE(harness.Find(image["canvas"]).GetParent());
		// An input field shows its text through its label, and its placeholder (the text given) while the text is empty.
		const nlohmann::json name = harness.Run("ui.create", { { "type", "inputField" }, { "parent", button["canvas"] }, { "text", "Your name" } });
		const Entity nameField = harness.Find(name["entity"]);
		CHECK(nameField.GetComponent<UIInputFieldComponent>().TextElement == harness.Find(name["parts"]["label"]).GetUUID());
		CHECK(nameField.GetComponent<UIInputFieldComponent>().Placeholder == harness.Find(name["parts"]["placeholder"]).GetUUID());
		CHECK(harness.Find(name["parts"]["placeholder"]).GetComponent<UITextComponent>().Text == "Your name");
		CHECK((nameField.HasComponent<UISelectableComponent>() && nameField.HasComponent<UIMaskComponent>()));
		const nlohmann::json nameLayout = harness.Run("ui.layout", { { "entity", name["entity"] } });
		CHECK(nameLayout["elements"][0]["text"] == "");
		CHECK(nameLayout["elements"][0]["editing"] == false);

		// Every type, each one undo step.
		for (const char* type : { "canvas", "panel", "image", "text", "button", "toggle", "slider", "inputField", "horizontalLayout", "verticalLayout", "gridLayout" })
		{
			CAPTURE(type);
			const nlohmann::json before = harness.SceneSnapshot();
			const nlohmann::json created = harness.Run("ui.create", { { "type", type }, { "parent", button["canvas"] } });
			CHECK(harness.Find(created["entity"]).HasComponent<UIRectComponent>());
			CHECK(created["rect"].is_array());
			harness.Run("edit.undo");
			CHECK(harness.SceneSnapshot() == before);
		}
		CHECK(harness.Find(harness.Run("ui.create", { { "type", "verticalLayout" }, { "parent", button["canvas"] } })["entity"]).GetComponent<UILayoutComponent>().Type
			== UILayoutType::Vertical);
	}

	TEST_CASE("ui.create places elements by anchor, position and size, and refuses what it cannot make")
	{
		UICommandHarness harness;
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json corner = harness.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "anchor", "topLeft" },
			{ "position", { 16, 24 } }, { "size", { 200, 50 } } });
		CHECK(ToRect(corner["rect"]) == glm::vec4(16.0f, 24.0f, 200.0f, 50.0f));
		const UIRectComponent& rect = harness.Find(corner["entity"]).GetComponent<UIRectComponent>();
		CHECK(rect.Pivot == glm::vec2(0.0f));
		const nlohmann::json bar = harness.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "anchor", "bottomStretch" },
			{ "size", { -40, 60 } } });
		CHECK(ToRect(bar["rect"]) == glm::vec4(20.0f, 1020.0f, 1880.0f, 60.0f));
		const nlohmann::json fill = harness.Run("ui.create", { { "type", "image" }, { "parent", canvas["entity"] }, { "anchor", "stretch" } });
		CHECK(ToRect(fill["rect"]) == glm::vec4(0.0f, 0.0f, 1920.0f, 1080.0f));

		const nlohmann::json before = harness.SceneSnapshot();
		CHECK(harness.Fail("ui.create", { { "type", "dropdown" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("ui.create", { { "type", "image" }, { "anchor", "upperLeft" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("ui.create", { { "type", "image" }, { "size", { -5, 10 } } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Fail("ui.create", { { "type", "image" }, { "position", { "a", 1 } } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.SceneSnapshot() == before);
	}

	TEST_CASE("ui.layout reports where elements are at any screen, and the same fractions under ScaleWithScreen")
	{
		UICommandHarness harness;
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json score = harness.Run("ui.create", { { "type", "text" }, { "parent", canvas["entity"] }, { "anchor", "topRight" },
			{ "position", { -40, 30 } }, { "size", { 300, 60 } }, { "text", "Score: 0" } });
		const nlohmann::json button = harness.Run("ui.create", { { "type", "button" }, { "parent", canvas["entity"] } });

		const nlohmann::json at720 = harness.Run("ui.layout", { { "screen", { 1280, 720 } } });
		const nlohmann::json at1440 = harness.Run("ui.layout", { { "screen", { 2560, 1440 } } });
		REQUIRE(at720["canvases"].size() == 1);
		CHECK(at720["canvases"][0]["scale"].get<float>() == doctest::Approx(1280.0f / 1920.0f));
		CHECK(at1440["canvases"][0]["scale"].get<float>() == doctest::Approx(2560.0f / 1920.0f));
		auto findRect = [](const nlohmann::json& layout, const nlohmann::json& id)
		{
			for (const nlohmann::json& element : layout["elements"])
			{
				if (element["entity"] == id)
					return ToRect(element["rect"]);
			}
			FAIL("The element is not listed");
			return glm::vec4(0.0f);
		};
		const glm::vec4 rect720 = findRect(at720, score["entity"]) / glm::vec4(1280.0f, 720.0f, 1280.0f, 720.0f);
		const glm::vec4 rect1440 = findRect(at1440, score["entity"]) / glm::vec4(2560.0f, 1440.0f, 2560.0f, 1440.0f);
		for (int index = 0; index < 4; index++)
			CHECK(rect720[index] == doctest::Approx(rect1440[index]).epsilon(1e-5));

		// What each element is: texts, selectables and their states.
		const nlohmann::json subtree = harness.Run("ui.layout", { { "entity", button["entity"] } });
		REQUIRE(subtree["elements"].size() == 2); // The button and its label
		CHECK(subtree["elements"][0]["interactable"] == true);
		CHECK(subtree["elements"][0]["state"] == "normal");
		CHECK(subtree["elements"][0]["focused"] == false);
		CHECK(subtree["elements"][1]["text"] == "Button");
		CHECK(subtree["truncated"] == false);
		CHECK(harness.Fail("ui.layout", { { "screen", { 0, 100 } } }).ErrorKind == EditorCommandError::InvalidParameters);
		const std::string plain = harness.Run("entity.create", { { "name", "Plain" } })["id"].get<std::string>();
		CHECK(harness.Fail("ui.layout", { { "entity", plain } }).Error.find("'Plain'") != std::string::npos);

		// Long lists stop at 1,000 elements.
		Scene& scene = *harness.Context.GetEditScene();
		const Entity canvasEntity = harness.Find(canvas["entity"]);
		for (int index = 0; index < 1100; index++)
			scene.CreateChildEntity(canvasEntity, "Item").AddComponent<UIRectComponent>();
		const nlohmann::json full = harness.Run("ui.layout");
		CHECK(full["elements"].size() == 1000);
		CHECK(full["truncated"] == true);
	}

	TEST_CASE("ui.hitTest finds what a click would hit, and with all everything at the position")
	{
		UICommandHarness harness;
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json panel = harness.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] } });
		const nlohmann::json button = harness.Run("ui.create", { { "type", "button" }, { "parent", panel["entity"] }, { "name", "Play" } });

		const nlohmann::json hit = harness.Run("ui.hitTest", { { "position", { 960, 540 } } });
		CHECK(hit["entity"] == button["entity"]); // Its label is no raycast target
		CHECK(hit["path"] == "Canvas/Panel/Play");
		CHECK(hit["selectable"] == button["entity"]);
		CHECK(hit["interactable"] == true);
		const nlohmann::json onPanel = harness.Run("ui.hitTest", { { "position", { 800, 420 } } });
		CHECK(onPanel["entity"] == panel["entity"]);
		CHECK(onPanel["interactable"] == false);
		CHECK(harness.Run("ui.hitTest", { { "position", { 10, 10 } } })["entity"].is_null());

		const nlohmann::json all = harness.Run("ui.hitTest", { { "position", { 960, 540 } }, { "all", true } });
		REQUIRE(all["hits"].size() == 4); // Label, button, panel, canvas
		CHECK(all["hits"][0]["entity"] == button["parts"]["label"]);
		CHECK(all["hits"][3]["entity"] == canvas["entity"]);
		// Another screen: the same element at its place there.
		CHECK(harness.Run("ui.hitTest", { { "position", { 640, 360 } }, { "screen", { 1280, 720 } } })["entity"] == button["entity"]);
	}

	TEST_CASE("input.click clicks an element where the player sees it, and fails when something covers it")
	{
		PlayingUIHarness harness;
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json button = harness.Run("ui.create", { { "type", "button" }, { "parent", canvas["entity"] }, { "anchor", "topLeft" },
			{ "position", { 100, 100 } } });
		const nlohmann::json toggle = harness.Run("ui.create", { { "type", "toggle" }, { "parent", canvas["entity"] }, { "anchor", "topLeft" },
			{ "position", { 100, 300 } } });
		const nlohmann::json cover = harness.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "name", "Cover" } });
		CHECK_FALSE(harness.Commands.Execute(harness.Context, "input.click", { { "entity", button["entity"] } }).Success); // Not playing

		harness.Run("play.start");
		harness.Frame();
		const EditorCommandResult clicked = harness.RunFrames("input.click", { { "entity", button["entity"] } });
		INFO(clicked.Error);
		REQUIRE(clicked.Success);
		CHECK(clicked.Value["clicked"] == true);
		CHECK(clicked.Value["position"] == nlohmann::json { 210.0f, 128.0f });
		bool click = false;
		for (const nlohmann::json& event : clicked.Value["events"])
			click |= event["type"] == "click" && event["widget"] == button["entity"];
		CHECK(click);

		const EditorCommandResult flipped = harness.RunFrames("input.click", { { "entity", toggle["entity"] } });
		REQUIRE(flipped.Success);
		CHECK(flipped.Value["clicked"] == true);
		CHECK(harness.Find(toggle["entity"]).GetComponent<UIToggleComponent>().IsOn == false);

		// The panel in the middle of the screen covers nothing of those; a button moved under it is covered.
		Entity moved = harness.Context.GetActiveScene()->GetEntityByUUID(*UUIDFromJson(button["entity"]));
		UIRectComponent& rect = moved.GetComponent<UIRectComponent>();
		rect.AnchorMin = rect.AnchorMax = rect.Pivot = glm::vec2(0.5f);
		rect.Position = glm::vec2(0.0f);
		moved.MarkModified<UIRectComponent>();
		const EditorCommandResult covered = harness.Commands.Execute(harness.Context, "input.click", { { "entity", button["entity"] } });
		REQUIRE_FALSE(covered.IsPending());
		CHECK_FALSE(covered.Success);
		CHECK(covered.Error.find("Canvas/Cover") != std::string::npos);
		CHECK(covered.ErrorData["cover"] == cover["entity"]);
	}

	TEST_CASE("Taps end while time stands still: a pause menu at time scale 0 can be clicked")
	{
		PlayingUIHarness harness;
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json resume = harness.Run("ui.create", { { "type", "button" }, { "parent", canvas["entity"] }, { "anchor", "topLeft" },
			{ "position", { 100, 100 } }, { "name", "Resume" } });
		harness.Run("play.start");
		harness.Frame();

		// As a pause menu does: the game runs frames, but no fixed step while its time scale is 0.
		Scene& scene = *harness.Context.GetActiveScene();
		scene.SetTimeScale(0.0f);
		harness.Frame();
		const uint64_t steps = harness.Context.GetFixedStepCount();
		const EditorCommandResult key = harness.RunFrames("input.key", { { "key", "Escape" } });
		INFO(key.Error);
		REQUIRE(key.Success);
		CHECK(key.Value["seen"] == true);
		const EditorCommandResult clicked = harness.RunFrames("input.click", { { "entity", resume["entity"] } });
		INFO(clicked.Error);
		REQUIRE(clicked.Success);
		bool click = false;
		for (const nlohmann::json& event : clicked.Value["events"])
			click |= event["type"] == "click" && event["widget"] == resume["entity"];
		CHECK(click);
		CHECK(harness.Context.GetFixedStepCount() == steps); // No fixed step ran meanwhile
		CHECK(harness.Context.GetInputStepCount() > steps);

		// Time on again: fixed steps run, and taps count them.
		scene.SetTimeScale(1.0f);
		const EditorCommandResult again = harness.RunFrames("input.key", { { "key", "Space" }, { "steps", 3 } });
		REQUIRE(again.Success);
		CHECK(harness.Context.GetFixedStepCount() >= steps + 3);
	}

	TEST_CASE("input.click holds its button for fixed steps of the game, also as an event of input.sequence")
	{
		PlayingUIHarness harness;
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json toggle = harness.Run("ui.create", { { "type", "toggle" }, { "parent", canvas["entity"] }, { "anchor", "topLeft" },
			{ "position", { 100, 100 } } });
		harness.Run("play.start");
		harness.Frame();
		const Entity toggleEntity = harness.Find(toggle["entity"]);
		REQUIRE(toggleEntity.GetComponent<UIToggleComponent>().IsOn);

		// Steps like the other input commands: frames is their older name, seconds round up to whole steps; one of them only.
		const EditorCommandResult clicked = harness.RunFrames("input.click", { { "entity", toggle["entity"] }, { "steps", 3 } });
		INFO(clicked.Error);
		REQUIRE(clicked.Success);
		CHECK(clicked.Value["steps"] == 3);
		CHECK(clicked.Value["clicked"] == true);
		CHECK_FALSE(toggleEntity.GetComponent<UIToggleComponent>().IsOn);
		const EditorCommandResult older = harness.RunFrames("input.click", { { "entity", toggle["entity"] }, { "frames", 2 } });
		REQUIRE(older.Success);
		CHECK(older.Value["steps"] == 2);
		CHECK(toggleEntity.GetComponent<UIToggleComponent>().IsOn);
		const float fixedStep = harness.Context.GetActiveScene()->GetSettings().FixedTimestep;
		const EditorCommandResult timed = harness.RunFrames("input.click", { { "entity", toggle["entity"] }, { "seconds", fixedStep * 2.5f } });
		REQUIRE(timed.Success);
		CHECK(timed.Value["steps"] == 3);
		CHECK(harness.Commands.Execute(harness.Context, "input.click", { { "entity", toggle["entity"] }, { "steps", 2 }, { "frames", 2 } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		CHECK(harness.Commands.Execute(harness.Context, "input.click", { { "entity", toggle["entity"] }, { "steps", 0 } }).ErrorKind
			== EditorCommandError::InvalidParameters);

		// In a sequence the click is a command event: it lands in its step, whatever the frame rate.
		const bool before = toggleEntity.GetComponent<UIToggleComponent>().IsOn;
		const EditorCommandResult sequence = harness.RunFrames("input.sequence", { { "steps", 6 },
			{ "events", { { { "step", 2 }, { "command", "input.click" }, { "parameters", { { "entity", toggle["entity"] }, { "steps", 2 } } } } } },
			{ "observe", { { { "entity", toggle["entity"] }, { "component", "UIToggle" }, { "property", "IsOn" }, { "every", 1 } } } } });
		INFO(sequence.Error);
		REQUIRE(sequence.Success);
		CHECK(sequence.Value["stepsRun"] == 6);
		CHECK(sequence.Value["seen"] == nlohmann::json::array({ { { "step", 2 }, { "event", 0 } } }));
		// Samples follow each step: the button is down in steps 2 and 3 and up in step 4, whose update flips the toggle.
		const nlohmann::json& samples = sequence.Value["samples"];
		REQUIRE(samples.size() == 6);
		for (size_t index = 0; index < samples.size(); index++)
		{
			CAPTURE(index);
			CHECK(samples[index]["step"] == index + 1);
			CHECK(samples[index]["values"][0]["value"] == (index >= 4 ? !before : before));
		}
		CHECK(toggleEntity.GetComponent<UIToggleComponent>().IsOn == !before);

		// What only the click can check fails the sequence at its step: a toggle under a cover is not clicked.
		harness.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "anchor", "stretch" } });
		const EditorCommandResult covered = harness.RunFrames("input.sequence", { { "steps", 4 },
			{ "events", { { { "step", 1 }, { "command", "input.click" }, { "parameters", { { "entity", toggle["entity"] } } } } } } });
		CHECK_FALSE(covered.Success);
		CHECK(covered.Error.find("covered") != std::string::npos);
	}

	TEST_CASE("A canvas in the scene: ui.layout reports where the game camera shows it, ui.hitTest and input.click reach it through it")
	{
		PlayingUIHarness harness;
		// A 3.84 x 2.16 m sign at the origin, a button in its middle, and a camera 5 m in front of it, 0.6 m right and 0.3 m up:
		// the button shows left of and below the screen's center (187 pixels per meter at that distance, 60 degrees high).
		Entity camera = harness.Context.GetEditScene()->CreateEntity("Camera");
		camera.GetComponent<TransformComponent>().Translation = { 0.6f, 0.3f, 5.0f };
		camera.AddComponent<CameraComponent>();
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" }, { "name", "Sign" } });
		const nlohmann::json button = harness.Run("ui.create", { { "type", "button" }, { "parent", canvas["entity"] } });
		harness.Run("component.set", { { "entity", canvas["entity"] }, { "component", "UICanvas" },
			{ "values", { { "RenderMode", "WorldSpace" }, { "WorldUnitsPerUnit", 0.002 } } } });

		const nlohmann::json layout = harness.Run("ui.layout", { { "entity", button["entity"] } });
		REQUIRE(layout["canvases"].size() == 1);
		CHECK(layout["canvases"][0]["worldSpace"] == true);
		CHECK(layout["canvases"][0]["scale"] == 1.0f);
		const glm::vec4 rect = ToRect(layout["elements"][0]["rect"]); // Canvas units
		CHECK(rect.x + rect.z * 0.5f == doctest::Approx(960.0f));
		const glm::vec4 screenRect = ToRect(layout["elements"][0]["screenRect"]); // Pixels where the camera shows it
		const glm::vec2 shown(screenRect.x + screenRect.z * 0.5f, screenRect.y + screenRect.w * 0.5f);
		const float pixelsPerMeter = 540.0f / (5.0f * std::tan(glm::radians(30.0f)));
		CHECK(glm::length(shown - glm::vec2(960.0f - 0.6f * pixelsPerMeter, 540.0f + 0.3f * pixelsPerMeter)) < 1.0f);
		CHECK(screenRect.z == doctest::Approx(rect.z * 0.002f * pixelsPerMeter).epsilon(0.01)); // Far smaller than on the screen
		CHECK(harness.Run("ui.hitTest", { { "position", { shown.x, shown.y } } })["entity"] == button["entity"]);
		CHECK(harness.Run("ui.hitTest", { { "position", { 960, 540 } } })["entity"].is_null()); // The sign's own rect: no target
		const nlohmann::json above = harness.Run("ui.hitTest", { { "position", { shown.x, shown.y - screenRect.w } }, { "all", true } });
		REQUIRE(above["hits"].size() == 1);
		CHECK(above["hits"][0]["entity"] == canvas["entity"]);
		CHECK(harness.Run("ui.hitTest", { { "position", { 10, 10 } }, { "all", true } })["hits"].empty());

		harness.Run("play.start");
		harness.Frame();
		const EditorCommandResult clicked = harness.RunFrames("input.click", { { "entity", button["entity"] } });
		INFO(clicked.Error);
		REQUIRE(clicked.Success);
		CHECK(clicked.Value["clicked"] == true);
		const glm::vec2 position(clicked.Value["position"][0].get<float>(), clicked.Value["position"][1].get<float>());
		CHECK(glm::length(position - shown) < 1.0f);
		bool click = false;
		for (const nlohmann::json& event : clicked.Value["events"])
			click |= event["type"] == "click" && event["widget"] == button["entity"];
		CHECK(click);

		// Without a camera the scene's canvases are nowhere on the screen.
		harness.Context.GetActiveScene()->GetPrimaryCameraEntity().GetComponent<CameraComponent>().Primary = false;
		const EditorCommandResult unseen = harness.Commands.Execute(harness.Context, "input.click", { { "entity", button["entity"] } });
		REQUIRE_FALSE(unseen.IsPending());
		CHECK_FALSE(unseen.Success);
		CHECK(unseen.Error.find("camera") != std::string::npos);
		CHECK(harness.Run("ui.layout", { { "entity", button["entity"] } })["elements"][0]["screenRect"].is_null());
	}

	TEST_CASE("Under a mask, ui.layout, ui.hitTest, input.click and the editor's picking see only what the mask leaves")
	{
		PlayingUIHarness harness;
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json panel = harness.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "name", "Mask Panel" } });
		const nlohmann::json spill = harness.Run("ui.create", { { "type", "button" }, { "parent", panel["entity"] }, { "name", "Spill" } });
		const nlohmann::json hidden = harness.Run("ui.create", { { "type", "image" }, { "parent", panel["entity"] }, { "name", "Hidden" } });
		// In screen pixels (the canvas's unit is one at 1920x1080): the panel at (100, 100) 200 x 100, masking the button that
		// spills over its right edge (250-350) and an image entirely right of it.
		auto place = [&harness](const nlohmann::json& element, const glm::vec2& position, const glm::vec2& size)
		{
			harness.Run("component.set", { { "entity", element["entity"] }, { "component", "UIRect" }, { "values", { { "AnchorMin", { 0, 0 } },
				{ "AnchorMax", { 0, 0 } }, { "Pivot", { 0, 0 } }, { "Position", { position.x, position.y } }, { "Size", { size.x, size.y } } } } });
		};
		place(panel, { 100.0f, 100.0f }, { 200.0f, 100.0f });
		place(spill, { 150.0f, 20.0f }, { 100.0f, 40.0f });
		place(hidden, { 300.0f, 20.0f }, { 50.0f, 40.0f });
		harness.Run("component.add", { { "entity", panel["entity"] }, { "component", "UIMask" } });
		const nlohmann::json screen = { 1920, 1080 };

		// ui.layout: the rect, and the part the mask leaves.
		const nlohmann::json layout = harness.Run("ui.layout", { { "entity", panel["entity"] }, { "screen", screen } });
		auto findElement = [&layout](const nlohmann::json& id) -> nlohmann::json
		{
			for (const nlohmann::json& element : layout["elements"])
			{
				if (element["entity"] == id)
					return element;
			}
			FAIL("The element is not listed");
			return nullptr;
		};
		const nlohmann::json spilled = findElement(spill["entity"]);
		CHECK(ToRect(spilled["rect"]) == glm::vec4(250.0f, 120.0f, 100.0f, 40.0f));
		CHECK(ToRect(spilled["visibleRect"]) == glm::vec4(250.0f, 120.0f, 50.0f, 40.0f));
		CHECK(ToRect(findElement(hidden["entity"])["visibleRect"])[2] == 0.0f);
		CHECK_FALSE(findElement(panel["entity"]).contains("visibleRect")); // The mask clips its descendants, not itself

		// ui.hitTest: the clipped part is not there.
		const nlohmann::json inside = harness.Run("ui.hitTest", { { "position", { 275, 140 } }, { "screen", screen } });
		CHECK(inside["selectable"] == spill["entity"]);
		const nlohmann::json clipped = harness.Run("ui.hitTest", { { "position", { 325, 140 } }, { "screen", screen } });
		CHECK(clipped["entity"] != spill["entity"]);
		CHECK(clipped["entity"] != spill["parts"]["label"]);

		// The editor's picking (the viewport's with Game UI shown, the canvas mode's) picks only what is drawn.
		Scene& scene = *harness.Context.GetActiveScene();
		const UIScreen pickScreen { glm::vec2(1920.0f, 1080.0f), 1.0f };
		const Entity spillEntity = harness.Find(spill["entity"]);
		auto isSpill = [&spillEntity](Entity picked) { return picked && (picked == spillEntity || picked.GetParent() == spillEntity); };
		CHECK(isSpill(UIRectEdit::PickElement(scene, pickScreen, { 275.0f, 140.0f })));
		CHECK_FALSE(isSpill(UIRectEdit::PickElement(scene, pickScreen, { 325.0f, 140.0f })));
		CHECK_FALSE(UIRectEdit::PickElement(scene, pickScreen, { 325.0f, 140.0f }) == harness.Find(hidden["entity"]));
		const Entity canvasEntity = harness.Find(canvas["entity"]);
		CHECK(isSpill(CanvasEdit::PickElement(scene, canvasEntity, pickScreen, { 275.0f, 140.0f })));
		CHECK_FALSE(isSpill(CanvasEdit::PickElement(scene, canvasEntity, pickScreen, { 325.0f, 140.0f })));

		// input.click presses the middle of what is shown, and refuses an element the mask hides whole.
		harness.Run("play.start");
		harness.Frame();
		const EditorCommandResult clicked = harness.RunFrames("input.click", { { "entity", spill["entity"] } });
		INFO(clicked.Error);
		REQUIRE(clicked.Success);
		CHECK(clicked.Value["clicked"] == true);
		CHECK(clicked.Value["position"] == nlohmann::json { 275.0f, 140.0f });
		const EditorCommandResult refused = harness.Commands.Execute(harness.Context, "input.click", { { "entity", hidden["entity"] } });
		REQUIRE_FALSE(refused.IsPending());
		CHECK_FALSE(refused.Success);
		CHECK(refused.Error == "'Hidden' is outside the clip rect of a UI Mask above it: nothing of it is shown");
	}

	TEST_CASE("input.type types text the game reads in its next frame")
	{
		PlayingUIHarness harness;
		CHECK_FALSE(harness.Commands.Execute(harness.Context, "input.type", { { "text", "hi" } }).Success); // Not playing
		harness.Run("play.start");
		harness.Frame();
		CHECK(harness.Commands.Execute(harness.Context, "input.type", { { "text", "" } }).ErrorKind == EditorCommandError::InvalidParameters);
		CHECK(harness.Commands.Execute(harness.Context, "input.type", { { "text", std::string(1025, 'x') } }).ErrorKind
			== EditorCommandError::InvalidParameters);
		const EditorCommandResult typed = harness.RunFrames("input.type", { { "text", "Name \xC3\xA9" } });
		REQUIRE(typed.Success);
		CHECK(typed.Value["seen"] == true);
		CHECK(Input::GetTypedText() == "Name \xC3\xA9");
		harness.Frame();
		CHECK(Input::GetTypedText().empty());
	}

	TEST_CASE("An agent edits an input field: input.click focuses it, input.type types into it, ui.layout reads it")
	{
		PlayingUIHarness harness;
		const nlohmann::json canvas = harness.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json field = harness.Run("ui.create", { { "type", "inputField" }, { "parent", canvas["entity"] } });
		harness.Run("play.start");
		harness.Frame();
		const EditorCommandResult clicked = harness.RunFrames("input.click", { { "entity", field["entity"] } });
		INFO(clicked.Error);
		REQUIRE(clicked.Success);
		bool focused = false;
		for (const nlohmann::json& event : clicked.Value["events"])
			focused |= event["type"] == "focusChanged" && event["widget"] == field["entity"] && event["focused"] == true;
		CHECK(focused);

		const EditorCommandResult typed = harness.RunFrames("input.type", { { "text", "Ada" } });
		REQUIRE(typed.Success);
		CHECK(Input::GetTypedText().empty()); // The field has the keyboard
		harness.Frame();
		const nlohmann::json layout = harness.Run("ui.layout", { { "entity", field["entity"] } });
		CHECK(layout["elements"][0]["text"] == "Ada");
		CHECK(layout["elements"][0]["editing"] == true);
		CHECK(layout["elements"][1]["text"] == "Ada"); // Its text element shows it
		CHECK(layout["elements"][2]["visible"] == false); // The placeholder hides
	}
}
