#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNavDoors.h"
#include "Editor/EditorNavMesh.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <optional>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	std::string ProbeText(std::string_view key)
	{
		const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
		REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
		return item->Text;
	}

	const CommandJournalEntry* LastCommand(EditorContext& context)
	{
		const auto& entries = context.GetJournal().GetEntries();
		for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry)
		{
			if (!entry->Event)
				return &*entry;
		}
		return nullptr;
	}

}

TEST_SUITE("Editor.UI.Navigation")
{
	TEST_CASE("Create > Navigation > Surface fits the static geometry; the Inspector bakes it and shows its status; the view's chip shows it; "
		"Create > Navigation > Agent adds an agent")
	{
		ImGuiHarness::Specification display;
		display.DisplaySize = ImVec2(1600.0f, 1200.0f);
		HarnessEditor editor(display);
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("NavigationUI") / "Ruin") }, { "name", "Ruin" } });
		editor.Frames(2);
		editor.Run("entity.create", { { "name", "Floor" }, { "components", { { "Transform", { { "Translation", { 12.0, -0.25, 12.0 } } } },
			{ "BoxCollider", { { "HalfExtents", { 8.0, 0.25, 6.0 } } } } } } });
		editor.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		editor.Frames(2);
		// Without a surface the view has no NavMesh chip, and the Entity menu's bake says to add one.
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.Navigation").has_value());
		REQUIRE(editor.Click("Menu.Entity"));
		editor.Frames(1);
		const std::optional<UI::ItemProbe::Item> menuBake = UI::ItemProbe::Find("Menu.Entity.BakeNavigation");
		REQUIRE(menuBake);
		CHECK_FALSE(menuBake->Enabled);
		editor.Harness.SetKey(ImGuiKey_Escape, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Escape, false);
		editor.Frames(2);

		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Navigation"));
		REQUIRE(editor.Click("Create.Navigation.Surface"));
		editor.Frames(2);
		const Entity surface = editor.Context().GetPrimarySelection();
		REQUIRE(surface);
		REQUIRE(surface.HasComponent<NavMeshSurfaceComponent>());
		const NavMeshSurfaceComponent& component = surface.GetComponent<NavMeshSurfaceComponent>();
		CHECK(component.UseBounds);
		CHECK(component.BoundsSize.x == doctest::Approx(18.0f));
		CHECK(component.BoundsSize.z == doctest::Approx(14.0f));
		CHECK(surface.GetComponent<TransformComponent>().Translation.x == doctest::Approx(12.0f));
		CHECK(ProbeText("Inspector.NavMeshSurface.Status") == "Not baked yet");

		// Bake runs navigation.bake through the runner, as the person's; the status then counts the tiles.
		REQUIRE(editor.Click("Inspector.NavMeshSurface.Bake"));
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().GetNavMesh().IsBaking() && component.NavMesh.IsValid(); }, std::chrono::seconds(60)));
		editor.Frames(2);
		const CommandJournalEntry* bake = LastCommand(editor.Context());
		REQUIRE(bake);
		CHECK(bake->Command == "navigation.bake");
		CHECK(bake->Source == CommandSource::UI);
		CHECK(bake->Parameters["entity"] == UUIDToJson(surface.GetUUID()));
		// Only the tiles whose input changed are built again.
		CHECK(bake->Parameters["scope"] == "stale");
		const std::string status = ProbeText("Inspector.NavMeshSurface.Status");
		CHECK(status.find("1 tile,") != std::string::npos);
		CHECK(status.find("baked") != std::string::npos);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.NavMeshSurface.Stale").has_value());
		// A changed setting says to bake again.
		editor.Run("component.set", { { "entity", UUIDToJson(surface.GetUUID()) }, { "component", "NavMeshSurface" }, { "values", { { "MaxSlope", 30.0 } } } });
		editor.Frames(2);
		CHECK(UI::ItemProbe::Find("Inspector.NavMeshSurface.Stale").has_value());

		// The view's chip turns the overlay on; the selected surface shows it already.
		REQUIRE(UI::ItemProbe::Find("Viewport.Navigation").has_value());
		CHECK(ProbeText("Viewport.Navigation") == "NavMesh");
		CHECK_FALSE(editor.Context().GetViewport().GetSettings().Navigation);
		REQUIRE(editor.Click("Viewport.Navigation"));
		editor.Frames(2);
		CHECK(editor.Context().GetViewport().GetSettings().Navigation);

		// While playing the button waits for the edited scene.
		editor.Run("play.start");
		editor.Frames(2);
		const auto countBakes = [&]()
		{
			size_t bakes = 0;
			for (const CommandJournalEntry& entry : editor.Context().GetJournal().GetEntries())
				bakes += !entry.Event && entry.Command == "navigation.bake" ? 1 : 0;
			return bakes;
		};
		const size_t bakes = countBakes();
		REQUIRE(UI::ItemProbe::Find("Inspector.NavMeshSurface.Bake"));
		editor.Click("Inspector.NavMeshSurface.Bake");
		editor.Frames(2);
		CHECK(countBakes() == bakes);
		editor.Run("play.stop");
		editor.Frames(1);

		// Create > Navigation > Surface again selects the scene's surface instead of adding a second one.
		editor.Context().ClearSelection();
		editor.Frames(1);
		const size_t surfaces = editor.Context().GetActiveScene()->GetRegistry().view<NavMeshSurfaceComponent>().size();
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Navigation"));
		REQUIRE(editor.Click("Create.Navigation.Surface"));
		editor.Frames(2);
		CHECK(editor.Context().GetActiveScene()->GetRegistry().view<NavMeshSurfaceComponent>().size() == surfaces);
		CHECK(editor.Context().GetPrimarySelection().GetUUID() == surface.GetUUID());

		// Create > Navigation > Agent adds a capsule character with a NavAgent, selected, in one undo step.
		const size_t entities = editor.Context().GetActiveScene()->GetEntityCount();
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Navigation"));
		REQUIRE(editor.Click("Create.Navigation.Agent"));
		editor.Frames(2);
		const Entity agent = editor.Context().GetPrimarySelection();
		REQUIRE(agent);
		CHECK(agent.HasComponent<NavAgentComponent>());
		CHECK(agent.HasComponent<CharacterControllerComponent>());
		CHECK(agent.GetName() == "Agent");
		const Entity body = editor.Context().GetActiveScene()->FindEntityByName("Body");
		REQUIRE(body);
		CHECK(body.GetParent() == agent);
		CHECK(body.HasComponent<MeshRendererComponent>());
		CHECK(editor.Context().GetActiveScene()->GetEntityCount() == entities + 2);
		editor.Run("edit.undo");
		editor.Frames(1);
		CHECK(editor.Context().GetActiveScene()->GetEntityCount() == entities);
		editor.Run("edit.redo");
		editor.Frames(1);
		const Entity redone = editor.Context().GetActiveScene()->FindEntityByName("Agent");
		REQUIRE(redone);

		// Playing, the agent's Inspector says what it does, and why it waits when it does: here it has nowhere to go.
		editor.Context().Select(redone.GetUUID());
		editor.Run("play.start");
		editor.Frames(3);
		CHECK(ProbeText("Inspector.NavAgent.Status").find("Idle: no destination") == 0);
		editor.Run("play.stop");
		editor.Frames(1);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.NavAgent.Status").has_value());
	}

	TEST_CASE("The Inspector says whether the navigation mesh knows a Nav Door and what agents do at it, and which door an agent waits at")
	{
		ImGuiHarness::Specification display;
		display.DisplaySize = ImVec2(1600.0f, 1200.0f);
		HarnessEditor editor(display);
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("NavigationDoorUI") / "Ruin") }, { "name", "Ruin" } });
		editor.Frames(2);
		const auto addBox = [&editor](const char* name, const nlohmann::json& position, const nlohmann::json& halfExtents)
		{
			editor.Run("entity.create", { { "name", name }, { "components", { { "Transform", { { "Translation", position } } }, { "BoxCollider", { { "HalfExtents", halfExtents } } } } } });
		};
		addBox("Floor", { 0.0, -0.25, 0.0 }, { 6.0, 0.25, 6.0 });
		addBox("Wall North", { 0.0, 1.5, 3.5 }, { 0.2, 1.5, 2.5 });
		addBox("Wall South", { 0.0, 1.5, -3.5 }, { 0.2, 1.5, 2.5 });
		const nlohmann::json door = editor.Run("entity.create", { { "name", "Oak Door" }, { "components", { { "Transform", { { "Translation", { 0.0, 1.05, 0.0 } } } },
			{ "NavDoor", { { "Size", { 0.1, 2.1, 2.0 } } } } } } })["id"];
		editor.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		editor.Context().Select(*UUIDFromJson(door));
		editor.Frames(2);
		// A level without agents needs no surface: that is no problem to show.
		CHECK(ProbeText("Inspector.NavDoor.Status") == "Not used yet: this scene has no NavMesh Surface for agents (Create > Navigation > Surface)");
		CHECK_FALSE(DescribeNavDoor(editor.Context(), *editor.Context().GetActiveScene(), editor.Context().GetPrimarySelection()).Problem);
		CHECK_FALSE(UI::ItemProbe::Find("Inspector.NavDoor.Bake").has_value());
		const nlohmann::json surface = editor.Run("entity.create", { { "name", "Surface" }, { "components", { { "NavMeshSurface", nlohmann::json::object() } } } })["id"];
		editor.Context().Select(*UUIDFromJson(door));
		editor.Frames(2);
		CHECK(ProbeText("Inspector.NavDoor.Status") == "Not baked yet: the bake marks the doorway");
		CHECK(DescribeNavDoor(editor.Context(), *editor.Context().GetActiveScene(), editor.Context().GetPrimarySelection()).Problem);

		// Where a bake is all it takes, the door has the button.
		const auto bakeHere = [&]()
		{
			REQUIRE(editor.Click("Inspector.NavDoor.Bake"));
			REQUIRE(editor.FramesUntil([&]() { return !UI::ItemProbe::Find("Inspector.NavDoor.Bake").has_value(); }, std::chrono::seconds(60)));
			editor.Frames(2);
		};
		bakeHere();
		CHECK(ProbeText("Inspector.NavDoor.Status") == "Shut: agents go round it, or wait in front of it");
		const auto moveDoor = [&](const nlohmann::json& position)
		{
			editor.Run("component.set", { { "entity", door }, { "component", "Transform" }, { "values", { { "Translation", position } } } });
			editor.Frames(2);
			CHECK(ProbeText("Inspector.NavDoor.Status") == "Moved or resized since the bake: bake again");
		};
		moveDoor({ 0.0, 9.0, 0.0 });
		// The surface says so too.
		editor.Context().Select(*UUIDFromJson(surface));
		editor.Frames(2);
		CHECK(ProbeText("Inspector.NavMeshSurface.ChangedDoors") == "1 door changed since the bake: bake again");
		editor.Context().Select(*UUIDFromJson(door));
		editor.Frames(2);
		bakeHere();
		CHECK(ProbeText("Inspector.NavDoor.Status").find("The floor is not under this box") == 0);
		moveDoor({ 0.0, 1.05, 0.0 });
		bakeHere();
		CHECK(ProbeText("Inspector.NavDoor.Status") == "Shut: agents go round it, or wait in front of it");
		editor.Run("component.set", { { "entity", door }, { "component", "NavDoor" }, { "values", { { "Open", true } } } });
		editor.Frames(2);
		CHECK(ProbeText("Inspector.NavDoor.Status") == "Open: agents walk through");
		editor.Run("component.set", { { "entity", door }, { "component", "NavDoor" }, { "values", { { "Open", false } } } });

		// An agent whose Target is behind the door walks up to it and waits, and says at which.
		const nlohmann::json goal = editor.Run("entity.create", { { "name", "Goal" }, { "components", { { "Transform", { { "Translation", { 4.0, 0.0, 0.0 } } } } } } })["id"];
		const nlohmann::json agent = editor.Run("entity.create", { { "name", "Guard" }, { "components", { { "Transform", { { "Translation", { -4.0, 0.0, 0.0 } } } },
			{ "NavAgent", { { "Target", goal } } } } } })["id"];
		editor.Context().Select(*UUIDFromJson(agent));
		editor.Run("play.start");
		REQUIRE(editor.FramesUntil([]()
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Inspector.NavAgent.Status");
			return item && item->Text.find("m to go to the shut door 'Oak Door'") != std::string::npos;
		}, std::chrono::seconds(30)));
		REQUIRE(editor.FramesUntil([]()
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Inspector.NavAgent.Status");
			return item && item->Text.find("Waiting at the shut door 'Oak Door'") == 0;
		}, std::chrono::seconds(60)));
		editor.Run("component.set", { { "entity", door }, { "component", "NavDoor" }, { "values", { { "Open", true } } } });
		REQUIRE(editor.FramesUntil([]()
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find("Inspector.NavAgent.Status");
			return item && item->Text == "Arrived";
		}, std::chrono::seconds(60)));
		editor.Run("play.stop");

		// Its mesh cannot be loaded.
		editor.Context().Select(*UUIDFromJson(door));
		Entity broken = editor.Context().GetActiveScene()->GetEntityByUUID(*UUIDFromJson(surface));
		REQUIRE(broken);
		broken.GetComponent<NavMeshSurfaceComponent>().NavMesh = AssetHandle(0xDEAD0001);
		broken.MarkModified<NavMeshSurfaceComponent>();
		editor.Frames(3);
		CHECK(ProbeText("Inspector.NavDoor.Status") == "The navigation mesh could not be loaded: bake again");
	}

	TEST_CASE("Add Component > Nav Door fits the door's box, and Fit fits it again; in prefab edit mode a missing surface is no problem")
	{
		ImGuiHarness::Specification display;
		display.DisplaySize = ImVec2(1600.0f, 1200.0f);
		HarnessEditor editor(display);
		editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory("NavigationDoorFit") / "Ruin") }, { "name", "Ruin" } });
		const nlohmann::json door = editor.Run("entity.create", { { "name", "Door" }, { "components", { { "BoxCollider", { { "HalfExtents", { 0.6, 1.1, 0.05 } },
			{ "Offset", { 0.6, 1.1, 0.0 } } } } } } })["id"];
		editor.Context().Select(*UUIDFromJson(door));
		editor.Run("component.add", { { "entity", door }, { "component", "NavDoor" } });
		editor.Frames(2);
		const Entity entity = editor.Context().GetPrimarySelection();
		REQUIRE(entity.HasComponent<NavDoorComponent>());
		CHECK(entity.GetComponent<NavDoorComponent>().Size.x == doctest::Approx(1.2f));
		CHECK(entity.GetComponent<NavDoorComponent>().Offset.x == doctest::Approx(0.6f));
		editor.Run("component.set", { { "entity", door }, { "component", "BoxCollider" }, { "values", { { "HalfExtents", { 0.5, 1.0, 0.05 } } } } });
		REQUIRE(editor.Click("Inspector.NavDoor.Fit"));
		editor.Frames(2);
		CHECK(entity.GetComponent<NavDoorComponent>().Size.x == doctest::Approx(1.0f));
		const CommandJournalEntry* fit = LastCommand(editor.Context());
		REQUIRE(fit);
		CHECK(fit->Command == "navigation.fitDoor");
		CHECK(fit->Source == CommandSource::UI);

		editor.Run("scene.saveAs", { { "path", "Ruin.stscene" } });
		const nlohmann::json prefab = editor.Run("prefab.create", { { "entities", { door } }, { "path", "Door.stprefab" } });
		editor.Run("prefab.edit", { { "prefab", prefab["asset"] } });
		REQUIRE(editor.Context().IsEditingPrefab());
		const Entity root = editor.Context().GetActiveScene()->FindEntityByName("Door");
		REQUIRE(root);
		editor.Context().Select(root.GetUUID());
		editor.Frames(2);
		CHECK(ProbeText("Inspector.NavDoor.Status") == "Agents use it in scenes with a baked NavMesh Surface");
	}
}
