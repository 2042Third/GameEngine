#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/EditorContext.h"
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
}
