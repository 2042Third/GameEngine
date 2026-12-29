#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/PlanarReflectionFit.h"
#include "Editor/PlanarReflectionStatus.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererComponents.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <string>
#include <string_view>

// lighting.addMirror and the Create menu's Mirror: a mirror on a wall, with its reflection, in one step.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	struct MirrorHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		explicit MirrorHarness(const std::string& name)
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory(name) / "Game") }, { "name", "Game" } });
			Context.GetUndoStack().Clear();
		}

		EditorCommandResult Try(const nlohmann::json& parameters, std::string_view command = "lighting.addMirror")
		{
			return CompleteCommand(Context, Commands.Execute(Context, command, parameters));
		}

		nlohmann::json Run(std::string_view command, const nlohmann::json& parameters = nlohmann::json::object())
		{
			const EditorCommandResult result = Try(parameters, command);
			INFO(command, ": ", result.Error);
			REQUIRE(result.Success);
			return result.Value;
		}

		Scene& GetScene() { return *Context.GetEditScene(); }
		Entity Find(const nlohmann::json& id) { return GetScene().GetEntityByUUID(*UUIDFromJson(id)); }
		size_t GetSteps() { return Context.GetUndoStack().GetPosition(); }
	};

	PlanarReflectionOrder::Plane GetPlane(Entity reflection)
	{
		PlanarReflectionOrder::Plane plane;
		REQUIRE(PlanarReflectionOrder::MakePlane(reflection.GetScene()->GetWorldTransform(reflection), reflection.GetComponent<PlanarReflectionComponent>().Size, plane));
		return plane;
	}

}

TEST_SUITE("Editor.Mirror")
{
	TEST_CASE("lighting.addMirror hangs a mirror whose reflection is as large as it on a wall, in one step")
	{
		MirrorHarness harness("Mirror");
		const size_t entities = harness.GetScene().GetEntityCount();
		for (const glm::vec3 direction : { glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(-2.0f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 1.0f), glm::vec3(0.0f, -1.0f, 0.0f) })
		{
			CAPTURE(direction.x);
			CAPTURE(direction.y);
			CAPTURE(direction.z);
			const nlohmann::json added = harness.Run("lighting.addMirror", { { "point", { 3.0, 1.5, -2.0 } }, { "direction", { direction.x, direction.y, direction.z } } });
			CHECK(harness.GetSteps() == 1);
			CHECK(harness.GetScene().GetEntityCount() == entities + 2);
			const Entity mirror = harness.Find(added["entity"]);
			const Entity reflection = harness.Find(added["reflection"]);
			REQUIRE(mirror);
			REQUIRE(reflection);
			CHECK(mirror.GetName() == "Mirror");
			CHECK(mirror.GetComponent<MeshRendererComponent>().Material == BuiltinAssets::MirrorMaterial);
			CHECK(mirror.HasComponent<BoxColliderComponent>()); // Nobody walks through it
			CHECK(reflection.GetParent() == mirror);
			const glm::dvec3 out = glm::normalize(glm::dvec3(direction));
			const PlanarReflectionOrder::Plane plane = GetPlane(reflection);
			CHECK(glm::dot(glm::dvec3(plane.Normal), out) > 0.9999);
			// Its glass 2 cm off the wall, 1 m wide and 1.6 m high whichever way the plane's own axes lie.
			CHECK(glm::length(plane.Center - (glm::dvec3(3.0, 1.5, -2.0) + out * 0.02)) < 1.0e-3);
			CHECK(4.0f * glm::length(plane.HalfX) * glm::length(plane.HalfZ) == doctest::Approx(1.6f).epsilon(0.001));
			if (direction.y == 0.0f)
				CHECK(std::abs(plane.HalfX.y) + std::abs(plane.HalfZ.y) == doctest::Approx(0.8f).epsilon(0.001));
			// It shows the room: nothing to warn of.
			CHECK(PlanarReflectionFit::Describe(PlanarReflectionFit::JudgeSurface(harness.GetScene(), reflection)).empty());
			harness.Run("edit.undo");
			CHECK(harness.GetScene().GetEntityCount() == entities);
		}
	}

	TEST_CASE("A mirror's size and name are its own, and asks that make no mirror change nothing")
	{
		MirrorHarness harness("MirrorRefused");
		const nlohmann::json tall = harness.Run("lighting.addMirror", { { "point", { 0.0, 1.0, 0.0 } }, { "size", { 0.5, 2.0 } }, { "name", "Wardrobe" } });
		CHECK(harness.Find(tall["entity"]).GetName() == "Wardrobe");
		CHECK(harness.Find(tall["entity"]).GetComponent<TransformComponent>().Scale.y == doctest::Approx(2.0f));
		const size_t steps = harness.GetSteps();
		const size_t entities = harness.GetScene().GetEntityCount();
		const auto refuse = [&](const nlohmann::json& parameters, std::string_view reason)
		{
			const EditorCommandResult result = harness.Try(parameters);
			CHECK_FALSE(result.Success);
			CHECK_MESSAGE(result.Error.find(reason) != std::string::npos, result.Error);
			CHECK(harness.GetSteps() == steps);
			CHECK(harness.GetScene().GetEntityCount() == entities);
		};
		refuse(nlohmann::json::object(), "point");
		refuse({ { "point", { 0.0, 1.0 } } }, "point");
		refuse({ { "point", { 0.0, 1.0, 0.0 } }, { "direction", { 0.0, 0.0, 0.0 } } }, "direction");
		refuse({ { "point", { 0.0, 1.0, 0.0 } }, { "size", { 0.0, 1.0 } } }, "size");
		harness.Run("play.start", { { "build", false } });
		refuse({ { "point", { 0.0, 1.0, 0.0 } } }, "Stop playing first");
		harness.Run("play.stop");
		// A scene being opened is read-only.
		const nlohmann::json saved = harness.Run("scene.saveAs", { { "path", "Scenes/Hall.stscene" } });
		harness.Run("scene.new");
		EditorCommandResult opening = harness.Commands.Execute(harness.Context, "scene.open", { { "scene", saved["scene"] } });
		REQUIRE(opening.IsPending());
		const EditorCommandResult early = harness.Commands.Execute(harness.Context, "lighting.addMirror", { { "point", { 0.0, 1.0, 0.0 } } });
		CHECK_FALSE(early.Success);
		CHECK_MESSAGE(early.Error.find("being opened") != std::string::npos, early.Error);
		opening = CompleteCommand(harness.Context, std::move(opening));
		REQUIRE_MESSAGE(opening.Success, opening.Error);
		CHECK(harness.GetScene().GetEntityCount() == entities);
	}

	TEST_CASE("More mirrors than a view draws are said to be too many, and a plate finds the reflection it shows")
	{
		MirrorHarness harness("MirrorsTooMany");
		RendererQualitySettings quality;
		const auto describe = [&](PlanarReflectionsLevel level)
		{
			quality.PlanarReflections = level;
			return PlanarReflectionStatus::DescribeTooMany(harness.GetScene(), quality);
		};
		CHECK(describe(PlanarReflectionsLevel::Off).empty()); // No mirror, nothing missing
		const nlohmann::json first = harness.Run("lighting.addMirror", { { "point", { 0.0, 1.0, 0.0 } } });
		CHECK(describe(PlanarReflectionsLevel::One).empty());
		CHECK(describe(PlanarReflectionsLevel::Off).find("This graphics quality draws no mirrors") == 0);
		harness.Run("lighting.addMirror", { { "point", { 3.0, 1.0, 0.0 } } });
		CHECK(describe(PlanarReflectionsLevel::One).find("The scene has 2 mirrors and planar reflections, and this graphics quality draws one at once") == 0);
		CHECK(describe(PlanarReflectionsLevel::Two).empty());
		harness.Run("lighting.addMirror", { { "point", { 6.0, 1.0, 0.0 } } });
		CHECK(describe(PlanarReflectionsLevel::Two).find("The scene has 3 mirrors and planar reflections, and this graphics quality draws 2 at once") == 0);

		const Entity plate = harness.Find(first["entity"]);
		const Entity reflection = harness.Find(first["reflection"]);
		CHECK(PlanarReflectionStatus::FindOfSurface(plate) == reflection);
		CHECK_FALSE(PlanarReflectionStatus::FindOfSurface(reflection));
		CHECK_FALSE(PlanarReflectionStatus::FindOfSurface({}));
	}
}

TEST_SUITE("Editor.UI.Daily.Mirror")
{
	TEST_CASE("Shift+A, mirror, Enter: a mirror flat on the wall under the mouse, standing up on a floor")
	{
		HarnessEditor editor({ ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("AddMirrorUI"));
		editor.Frames(3);
		const auto press = [&editor](ImGuiKey key)
		{
			editor.Harness.SetKey(key, true);
			editor.Frames(1);
			editor.Harness.SetKey(key, false);
			editor.Frames(1);
		};
		for (const bool wall : { true, false })
		{
			CAPTURE(wall);
			editor.Run("scene.new", { { "force", true } });
			// A wall that fills the view's middle, or a wide floor.
			const nlohmann::json transform = wall ? nlohmann::json { { "Translation", { 0.0, 0.0, -20.5 } }, { "Scale", { 400.0, 400.0, 1.0 } } }
				: nlohmann::json { { "Translation", { 0.0, -0.5, 0.0 } }, { "Scale", { 400.0, 1.0, 400.0 } } };
			editor.Run("entity.create", { { "name", "Surface" }, { "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } }, { "Transform", transform } } } });
			editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
			editor.Context().GetViewport().GetView(1).GetCamera().LookAt(glm::vec3(0.0f, 3.0f, 6.0f), glm::vec3(0.0f, wall ? 3.0f : 0.0f, -10.0f));
			editor.Frames(2);
			editor.HoverSceneView();
			const size_t steps = editor.Context().GetUndoStack().GetPosition();
			editor.Harness.SetKey(ImGuiMod_Shift, true);
			press(ImGuiKey_A);
			editor.Harness.SetKey(ImGuiMod_Shift, false);
			editor.Frames(2);
			editor.Harness.TypeText("mirror");
			editor.Frames(2);
			// First of the two that a mirror may mean, so Enter takes it.
			REQUIRE(UI::ItemProbe::Find("Create.Mirror"));
			REQUIRE(UI::ItemProbe::Find("Create.Planar Reflection"));
			CHECK(UI::ItemProbe::Find("Create.Mirror")->Min.y < UI::ItemProbe::Find("Create.Planar Reflection")->Min.y);
			press(ImGuiKey_Enter);
			REQUIRE(editor.FramesUntil([&]() { return editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
			editor.Frames(1);
			CHECK(editor.Context().GetUndoStack().GetPosition() == steps + 1);
			const Entity mirror = editor.Context().GetPrimarySelection();
			REQUIRE(mirror);
			CHECK(mirror.GetName() == "Mirror");
			const glm::mat4& world = mirror.GetScene()->GetWorldTransform(mirror);
			CHECK(glm::normalize(glm::vec3(world[2])).z > (wall ? 0.9999f : 0.5f)); // Out of the wall, or at the camera
			CHECK(glm::normalize(glm::vec3(world[1])).y > 0.9999f);
			if (wall)
				CHECK(world[3].z == doctest::Approx(-20.0f + 0.01f));
			else
				CHECK(world[3].y == doctest::Approx(0.8f)); // Its lower edge on the floor
		}
	}

	TEST_CASE("A mirror's plate says what keeps it from showing the room, and one mirror too many is announced with the setting")
	{
		HarnessEditor editor({ ImVec2(1920.0f, 1080.0f), 1.0f }, WithFeatureProject("MirrorStatusUI"));
		editor.Run("scene.new", { { "force", true } });
		editor.Run("project.setSettings", { { "section", "Renderer.Quality" }, { "value", { { "Preset", "Low" } } } });
		editor.Frames(3);
		const auto hang = [&editor]()
		{
			editor.HoverSceneView();
			editor.Harness.SetKey(ImGuiMod_Shift, true);
			editor.Harness.SetKey(ImGuiKey_A, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_A, false);
			editor.Harness.SetKey(ImGuiMod_Shift, false);
			editor.Frames(2);
			editor.Harness.TypeText("mirror");
			editor.Frames(2);
			REQUIRE(editor.Click("Create.Mirror"));
			REQUIRE(editor.FramesUntil([&]() { return editor.Layer->GetCommandRunner().GetPendingCount() == 0; }));
			editor.Frames(2);
		};
		const auto findNotice = [&editor]() -> const EditorNotification*
		{
			for (const EditorNotification& notification : editor.Context().GetNotifications().GetActive())
			{
				if (notification.Group == "TooManyMirrors")
					return &notification;
			}
			return nullptr;
		};
		// Nothing under the mouse: it hangs before the camera.
		hang();
		const UUID first = editor.Context().GetPrimarySelection().GetUUID();
		CHECK_FALSE(findNotice());
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.Mirror.State"));

		// The plate alone selected, as a click on the mirror in the Scene view does, tells what is wrong with it.
		editor.Run("component.set", { { "entity", UUIDToJson(first) }, { "component", "MeshRenderer" }, { "values", { { "Material", nullptr } } } });
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Inspector.Mirror.State").has_value(); }));
		CHECK_MESSAGE(UI::ItemProbe::Find("Inspector.Mirror.State")->Text.find("is too rough to mirror") != std::string::npos, UI::ItemProbe::Find("Inspector.Mirror.State")->Text);
		REQUIRE(editor.Click("Inspector.Mirror.Select"));
		editor.Frames(2);
		CHECK(editor.Context().GetPrimarySelection().HasComponent<PlanarReflectionComponent>());
		CHECK(editor.Context().GetPrimarySelection().GetParent().GetUUID() == first);

		// A second one is more than the project's quality draws: said when it is added, with the way to the setting.
		hang();
		const EditorNotification* notice = findNotice();
		REQUIRE(notice);
		CHECK(notice->Message.find("The scene has 2 mirrors") == 0);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Toast.0.Setting").has_value(); }));
		REQUIRE(editor.Click("Toast.0.Setting"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("ProjectSettings.Title").has_value(); }));
		CHECK(UI::ItemProbe::Find("ProjectSettings.Title")->Text == "Graphics Quality");
	}
}
