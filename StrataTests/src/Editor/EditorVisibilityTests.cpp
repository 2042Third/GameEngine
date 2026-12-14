#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymap.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorPlacement.h"
#include "Editor/EditorViewport.h"
#include "Editor/EditorVisibility.h"
#include "Editor/PlacementPreview.h"
#include "Editor/SceneView.h"
#include "Editor/UndoStack.h"
#include "Editor/ViewportSelection.h"
#include "TestHelpers.h"

#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Input/KeyCodes.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/ProxyVisibility.h>
#include <Strata/Renderer/RenderScene.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;

namespace
{

	// A headless editor in a new empty project, with commands.
	struct VisibilityEditor
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;
		std::filesystem::path Directory;

		explicit VisibilityEditor(const char* name)
			: Directory(Tests::CreateTemporaryDirectory(name) / name)
		{
			Run("project.create", { { "directory", FileSystem::ToUTF8(Directory) }, { "name", name } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return Tests::RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Try(std::string_view name, const nlohmann::json& parameters)
		{
			return Tests::CompleteCommand(Context, Commands.Execute(Context, name, parameters));
		}

		// A unit cube at `position` (under `parent` when given).
		std::string AddCube(const char* name, const glm::vec3& position, const std::string& parent = {}, const char* tag = nullptr)
		{
			nlohmann::json components = { { "Transform", { { "Translation", { position.x, position.y, position.z } } } },
				{ "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::CubeMesh) } } } };
			if (tag)
				components["Tag"] = { { "Tag", tag } };
			nlohmann::json parameters = { { "name", name }, { "components", std::move(components) } };
			if (!parent.empty())
				parameters["parent"] = parent;
			return Run("entity.create", parameters)["id"].get<std::string>();
		}

		Entity Find(const std::string& id)
		{
			const std::optional<UUID> uuid = UUIDFromJson(id);
			REQUIRE(uuid);
			return Context.GetActiveScene()->GetEntityByUUID(*uuid);
		}

		uint32_t Bits(const std::string& id)
		{
			return RenderScene::Get(*Context.GetActiveScene()).GetVisibilityBits(Find(id));
		}

		EditorVisibility& Visibility() { return Context.GetViewport().GetVisibility(); }
	};

	std::vector<std::string> ToStrings(const nlohmann::json& ids)
	{
		std::vector<std::string> strings;
		for (const nlohmann::json& id : ids)
			strings.push_back(id.get<std::string>());
		std::sort(strings.begin(), strings.end());
		return strings;
	}

	std::vector<std::string> Sorted(std::vector<std::string> strings)
	{
		std::sort(strings.begin(), strings.end());
		return strings;
	}

	std::vector<std::string> SelectionStrings(const EditorContext& context)
	{
		std::vector<std::string> strings;
		for (const UUID id : context.GetSelection())
			strings.push_back(UUIDToJson(id).get<std::string>());
		return strings;
	}

}

TEST_SUITE("Editor.Visibility")
{
	TEST_CASE("viewport.hide hides entities with their children for the Scene views only, leaves the selection and reveal brings them back")
	{
		VisibilityEditor editor("HideProject");
		const std::string wall = editor.AddCube("Wall", glm::vec3(0.0f));
		const std::string brick = editor.AddCube("Brick", glm::vec3(0.0f, 1.0f, 0.0f), wall);
		const std::string crate = editor.AddCube("Crate", glm::vec3(3.0f, 0.0f, 0.0f));
		editor.Run("selection.set", { { "entities", { wall, crate } } });
		const size_t undoPosition = editor.Context.GetUndoStack().GetPosition();

		const nlohmann::json hidden = editor.Run("viewport.hide", { { "entities", { wall } } });
		CHECK(ToStrings(hidden["changed"]) == std::vector<std::string> { wall });
		CHECK(ToStrings(hidden["hidden"]) == std::vector<std::string> { wall });
		CHECK(hidden["hiddenEntities"] == 2);
		// The render scene's bits: the wall and its brick are hidden for editing, the crate is not; the game draws all three
		// (its renderers exclude no bits) and the scene is unchanged.
		CHECK(editor.Bits(wall) == ProxyVisibilityBits::EditorHidden);
		CHECK(editor.Bits(brick) == ProxyVisibilityBits::EditorHidden);
		CHECK(editor.Bits(crate) == 0);
		CHECK(editor.Context.GetUndoStack().GetPosition() == undoPosition);
		// What is hidden leaves the selection.
		CHECK(SelectionStrings(editor.Context) == std::vector<std::string> { crate });
		// editor.status counts them.
		const nlohmann::json status = editor.Run("editor.status");
		CHECK(status["scene"]["hidden"] == 1);
		CHECK(status["scene"]["locked"] == 0);

		// Hiding again changes nothing; a child hidden on its own stays hidden when its parent shows again.
		CHECK(editor.Run("viewport.hide", { { "entities", { wall } } })["changed"].empty());
		editor.Run("viewport.hide", { { "entities", { brick } } });
		editor.Run("viewport.hide", { { "entities", { wall } }, { "hidden", false } });
		CHECK(editor.Bits(wall) == 0);
		CHECK(editor.Bits(brick) == ProxyVisibilityBits::EditorHidden);

		// Reveal shows everything and names what it showed.
		const nlohmann::json revealed = editor.Run("viewport.reveal");
		CHECK(ToStrings(revealed["revealed"]) == std::vector<std::string> { brick });
		CHECK(editor.Bits(brick) == 0);
		CHECK(revealed["hiddenEntities"] == 0);

		// Invalid input changes nothing.
		CHECK_FALSE(editor.Try("viewport.hide", { { "entities", nlohmann::json::array() } }).Success);
		CHECK_FALSE(editor.Try("viewport.hide", { { "entities", { "not an id" } } }).Success);
		CHECK_FALSE(editor.Try("viewport.hide", { { "entities", { crate } }, { "hidden", false }, { "unselected", true } }).Success);
		CHECK(editor.Visibility().GetHidden().empty());
	}

	TEST_CASE("Hide Unselected hides everything but the entities, their descendants and their ancestors")
	{
		VisibilityEditor editor("HideUnselectedProject");
		const std::string group = editor.AddCube("Group", glm::vec3(0.0f));
		const std::string kept = editor.AddCube("Kept", glm::vec3(1.0f, 0.0f, 0.0f), group);
		const std::string keptChild = editor.AddCube("KeptChild", glm::vec3(1.0f, 1.0f, 0.0f), kept);
		const std::string sibling = editor.AddCube("Sibling", glm::vec3(2.0f, 0.0f, 0.0f), group);
		const std::string other = editor.AddCube("Other", glm::vec3(5.0f, 0.0f, 0.0f));
		const std::string otherChild = editor.AddCube("OtherChild", glm::vec3(5.0f, 1.0f, 0.0f), other);

		const nlohmann::json result = editor.Run("viewport.hide", { { "entities", { kept } }, { "unselected", true } });
		// As few as cover the rest: the sibling and the other root (its child with it).
		CHECK(ToStrings(result["hidden"]) == Sorted({ sibling, other }));
		CHECK(editor.Bits(group) == 0);
		CHECK(editor.Bits(kept) == 0);
		CHECK(editor.Bits(keptChild) == 0);
		CHECK(editor.Bits(sibling) == ProxyVisibilityBits::EditorHidden);
		CHECK(editor.Bits(otherChild) == ProxyVisibilityBits::EditorHidden);
	}

	TEST_CASE("Framing everything (Home, camera.focus) frames what the view shows: hidden entities and those outside its local view stay out")
	{
		VisibilityEditor editor("VisibilityFrameAll");
		editor.AddCube("Near", glm::vec3(0.0f));
		const std::string far = editor.AddCube("Far", glm::vec3(200.0f, 0.0f, 0.0f));
		editor.Run("camera.focus");
		CHECK(editor.Run("camera.get")["target"][0].get<float>() == doctest::Approx(100.0f).epsilon(0.05));

		editor.Run("viewport.hide", { { "entities", { far } } });
		editor.Run("camera.focus");
		CHECK(std::abs(editor.Run("camera.get")["target"][0].get<float>()) < 1.0f);

		// In view 1's local view of the far cube, the view's everything is the far cube.
		editor.Run("viewport.reveal");
		editor.Run("viewport.localView", { { "view", 1 }, { "entities", { far } }, { "frame", false } });
		editor.Run("camera.focus", { { "view", 1 } });
		CHECK(editor.Run("camera.get", { { "view", 1 } })["target"][0].get<float>() == doctest::Approx(200.0f).epsilon(0.01));
	}

	TEST_CASE("Rays the editor casts without a view go through hidden entities: scene.raycast, asset.place and dropping to the ground")
	{
		VisibilityEditor editor("HiddenRaysProject");
		const std::string front = editor.AddCube("Front", glm::vec3(0.0f, 0.0f, 0.0f));
		const std::string back = editor.AddCube("Back", glm::vec3(0.0f, 0.0f, -3.0f));
		const nlohmann::json ray = { { "origin", { 0.0, 0.0, 5.0 } }, { "direction", { 0.0, 0.0, -1.0 } } };

		CHECK(editor.Run("scene.raycast", ray)["entity"] == front);
		nlohmann::json all = ray;
		all["all"] = true;
		const nlohmann::json hits = editor.Run("scene.raycast", all)["hits"];
		REQUIRE(hits.size() == 2);
		CHECK(hits[0]["entity"] == front);
		CHECK(hits[1]["entity"] == back);

		editor.Run("viewport.hide", { { "entities", { front } } });
		CHECK(editor.Run("scene.raycast", ray)["entity"] == back);
		const nlohmann::json throughHidden = editor.Run("scene.raycast", all)["hits"];
		REQUIRE(throughHidden.size() == 1);
		CHECK(throughHidden[0]["entity"] == back);

		// A crate dropped above the hidden front cube falls past it to the ground plane's nothing: onto the back cube when
		// above it.
		const std::string crate = editor.AddCube("Crate", glm::vec3(0.0f, 5.0f, -3.0f));
		const std::string above = editor.AddCube("Above", glm::vec3(0.0f, 5.0f, 0.0f));
		editor.Run("entity.dropToGround", { { "entities", { crate, above } } });
		CHECK(editor.Find(crate).GetComponent<TransformComponent>().Translation.y == doctest::Approx(1.0f).epsilon(0.01));
		// Nothing but the hidden cube is under it: it stays where it was.
		CHECK(editor.Find(above).GetComponent<TransformComponent>().Translation.y == doctest::Approx(5.0f));

		// asset.place along the ray rests on the back cube's face, not on the hidden front one.
		const nlohmann::json placed = editor.Run("asset.place", { { "asset", UUIDToJson(BuiltinAssets::CubeMesh) }, { "ray", ray }, { "requireSurface", true } });
		CHECK(placed["hitEntity"] == back);
		CHECK(placed["point"][2].get<float>() == doctest::Approx(-2.5f).epsilon(0.01));
		editor.Run("entity.delete", { { "entities", { placed["id"] } } });
		// The Scene view's ghost too: the same request, from a pointer over view 1.
		PlacementPointer pointer;
		pointer.Asset = BuiltinAssets::CubeMesh;
		pointer.PointerRay = Ray(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		pointer.MaxDistance = 1000.0f;
		pointer.FallbackDistance = 10.0f;
		PlacementPreview& preview = editor.Context.GetViewport().GetPlacementPreview();
		preview.Update(editor.Context, pointer);
		REQUIRE(preview.GetKind() == PlacementPreview::Kind::Place);
		REQUIRE(preview.GetPlacement());
		CHECK(preview.GetPlacement()->HitEntity == editor.Find(back));
		preview.Clear();
	}

	TEST_CASE("Placing through a view in local view rests only on what it shows, the ghost likewise; locked and other views' entities are surfaces")
	{
		VisibilityEditor editor("LocalPlacementProject");
		const std::string front = editor.AddCube("Front", glm::vec3(0.0f, 0.0f, 0.0f));
		const std::string back = editor.AddCube("Back", glm::vec3(0.0f, 0.0f, -3.0f));
		const nlohmann::json ray = { { "origin", { 0.0, 0.0, 5.0 } }, { "direction", { 0.0, 0.0, -1.0 } } };
		const auto place = [&](std::optional<int> view)
		{
			nlohmann::json parameters = { { "asset", UUIDToJson(BuiltinAssets::CubeMesh) }, { "ray", ray }, { "requireSurface", true } };
			if (view)
				parameters["view"] = *view;
			const nlohmann::json placed = editor.Run("asset.place", parameters);
			// Each placed cube out of the way of the next ray.
			editor.Run("entity.delete", { { "entities", { placed["id"] } } });
			return placed;
		};
		editor.Run("viewport.setLayout", { { "layout", "quad" } });
		editor.Run("viewport.localView", { { "view", 1 }, { "entities", { back } }, { "frame", false } });

		// Through view 1, which shows the back cube alone: on it. Without a view, or through view 2: on the front one.
		nlohmann::json placed = place(1);
		CHECK(placed["hitEntity"] == back);
		CHECK(placed["view"] == 1);
		CHECK(place(std::nullopt)["hitEntity"] == front);
		CHECK(place(2)["hitEntity"] == front);
		// A point names no view.
		CHECK_FALSE(editor.Try("asset.place", { { "asset", UUIDToJson(BuiltinAssets::CubeMesh) }, { "point", { 0, 0, 0 } }, { "view", 1 } }).Success);

		// The ghost of a pointer over view 1 rests on the back cube, over view 2 on the front one.
		PlacementPointer pointer;
		pointer.Asset = BuiltinAssets::CubeMesh;
		pointer.PointerRay = Ray(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		pointer.MaxDistance = 1000.0f;
		pointer.FallbackDistance = 10.0f;
		PlacementPreview& preview = editor.Context.GetViewport().GetPlacementPreview();
		for (const auto& [slot, expected] : { std::pair<uint32_t, std::string> { 1u, back }, { 2u, front } })
		{
			CAPTURE(slot);
			pointer.Slot = slot;
			preview.Update(editor.Context, pointer);
			REQUIRE(preview.GetPlacement());
			CHECK(preview.GetPlacement()->HitEntity == editor.Find(expected));
		}
		preview.Clear();

		// A locked entity is still a surface to place on (a locked floor).
		editor.Run("viewport.localView", { { "view", 1 }, { "off", true } });
		editor.Run("viewport.lock", { { "entities", { front } } });
		CHECK(place(1)["hitEntity"] == front);
	}

	TEST_CASE("viewport.lock keeps entities drawn and selectable from the Hierarchy, and box selection through skips them")
	{
		VisibilityEditor editor("LockProject");
		const std::string wall = editor.AddCube("Wall", glm::vec3(0.0f, 0.0f, 0.0f));
		const std::string crate = editor.AddCube("Crate", glm::vec3(0.0f, 0.0f, -3.0f));
		const nlohmann::json locked = editor.Run("viewport.lock", { { "entities", { wall } } });
		CHECK(ToStrings(locked["locked"]) == std::vector<std::string> { wall });
		CHECK(editor.Bits(wall) == 0);
		CHECK(editor.Visibility().IsLockedInScene(editor.Find(wall)));
		// The Hierarchy still selects it.
		editor.Run("selection.set", { { "entities", { wall } } });
		CHECK(SelectionStrings(editor.Context) == std::vector<std::string> { wall });

		// A box over both, through: only the crate.
		editor.Run("camera.set", { { "position", { 0.0, 0.0, 10.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		const nlohmann::json box = editor.Run("selection.box", { { "rect", { { "x", 0 }, { "y", 0 }, { "width", 1280 }, { "height", 720 } } },
			{ "through", true } });
		CHECK(ToStrings(box["found"]) == std::vector<std::string> { crate });
		CHECK(SelectionStrings(editor.Context) == std::vector<std::string> { crate });

		// The view's image is needed without through: a headless editor has none.
		CHECK_FALSE(editor.Try("selection.box", { { "rect", { { "x", 0 }, { "y", 0 }, { "width", 10 }, { "height", 10 } } } }).Success);
		CHECK_FALSE(editor.Try("selection.box", { { "rect", { { "x", 0 }, { "y", 0 }, { "width", 0 }, { "height", 10 } } }, { "through", true } }).Success);
		CHECK_FALSE(editor.Try("selection.box", { { "rect", { { "x", 0 }, { "y", 0 }, { "width", 5 }, { "height", 10 } } }, { "mode", "toggle" } }).Success);

		CHECK(editor.Run("editor.status")["scene"]["locked"] == 1);
		// Invalid input changes nothing.
		CHECK_FALSE(editor.Try("viewport.lock", { { "entities", nlohmann::json::array() } }).Success);
		CHECK_FALSE(editor.Try("viewport.lock", { { "entities", { "not an id" } } }).Success);
		CHECK_FALSE(editor.Try("selection.box", { { "rect", "everything" }, { "through", true } }).Success);
		CHECK_FALSE(editor.Try("selection.box", { { "rect", { { "x", 0 }, { "y", 0 }, { "width", 10 }, { "height", 10 } } }, { "through", true },
			{ "view", 9 } }).Success);
		CHECK(editor.Visibility().GetLocked().size() == 1);
		CHECK(SelectionStrings(editor.Context) == std::vector<std::string> { crate });

		editor.Run("viewport.lock", { { "entities", { wall } }, { "locked", false } });
		const nlohmann::json removed = editor.Run("selection.box", { { "rect", { { "x", 0 }, { "y", 0 }, { "width", 1280 }, { "height", 720 } } },
			{ "through", true }, { "mode", "remove" } });
		CHECK(ToStrings(removed["found"]) == Sorted({ wall, crate }));
		CHECK(editor.Context.GetSelection().empty());
	}

	TEST_CASE("Local view isolates entities in one view only and returns its camera when it ends")
	{
		VisibilityEditor editor("LocalViewProject");
		const std::string a = editor.AddCube("A", glm::vec3(0.0f));
		const std::string b = editor.AddCube("B", glm::vec3(4.0f, 0.0f, 0.0f));
		editor.Run("viewport.setLayout", { { "layout", "quad" } });
		EditorViewport& viewport = editor.Context.GetViewport();
		const EditorCamera before = viewport.GetView(3).GetCamera();

		const nlohmann::json local = editor.Run("viewport.localView", { { "view", 3 }, { "entities", { a } } });
		CHECK(local["view"] == 3);
		CHECK(ToStrings(local["entities"]) == std::vector<std::string> { a });
		CHECK(editor.Bits(a) == ProxyVisibilityBits::InLocalView(2));
		CHECK(editor.Bits(b) == 0);
		// View 3 requires the bit, the others nothing.
		CHECK(editor.Visibility().GetViewFilter(3).Require == ProxyVisibilityBits::InLocalView(2));
		CHECK(editor.Visibility().GetViewFilter(1).Require == 0);
		CHECK_FALSE(viewport.GetView(3).GetCamera() == before);

		// Without entities and without off, with both, or for a view that does not exist it fails, changing nothing.
		CHECK_FALSE(editor.Try("viewport.localView", { { "view", 3 } }).Success);
		CHECK_FALSE(editor.Try("viewport.localView", { { "view", 3 }, { "entities", { b } }, { "off", true } }).Success);
		CHECK_FALSE(editor.Try("viewport.localView", { { "view", 0 }, { "entities", { b } } }).Success);
		CHECK_FALSE(editor.Try("viewport.localView", { { "view", 5 }, { "entities", { b } } }).Success);
		CHECK(editor.Visibility().IsLocalView(3));
		CHECK(editor.Bits(b) == 0);

		editor.Run("viewport.localView", { { "view", 3 }, { "off", true } });
		CHECK_FALSE(editor.Visibility().IsLocalView(3));
		CHECK(editor.Bits(a) == 0);
		CHECK(viewport.GetView(3).GetCamera() == before);
		CHECK(editor.Run("viewport.getHidden")["localViews"].empty());
	}

	TEST_CASE("What is made and selected in a view in local view joins it; a local view ends with its last entity or another scene")
	{
		VisibilityEditor editor("LocalViewJoinProject");
		const std::string a = editor.AddCube("A", glm::vec3(0.0f));
		const std::string b = editor.AddCube("B", glm::vec3(4.0f, 0.0f, 0.0f));
		EditorViewport& viewport = editor.Context.GetViewport();
		const EditorCamera before = viewport.GetView(1).GetCamera();
		editor.Run("viewport.localView", { { "view", 1 }, { "entities", { a } } });
		const auto sync = [&]() { viewport.SyncVisibility(editor.Context); };

		// A duplicate (made and selected, as the editor selects what it makes) joins view 1's local view, with its children.
		const std::string copy = editor.Run("entity.duplicate", { { "entities", { a } } })["id"].get<std::string>();
		editor.Run("selection.set", { { "entities", { copy } } });
		sync();
		CHECK(editor.Bits(copy) == ProxyVisibilityBits::InLocalView(0));
		// Made but not selected (a script, an agent's batch): it stays out.
		const std::string other = editor.AddCube("Other", glm::vec3(8.0f, 0.0f, 0.0f));
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		sync();
		CHECK(editor.Bits(other) == 0);
		CHECK(editor.Bits(b) == 0);
		CHECK(viewport.GetVisibility().IsLocalView(1));

		// Once none of its entities is left, it ends and the camera comes back.
		editor.Run("entity.delete", { { "entities", { a, copy } } });
		sync();
		CHECK_FALSE(viewport.GetVisibility().IsLocalView(1));
		CHECK(viewport.GetView(1).GetCamera() == before);
		CHECK(editor.Run("viewport.getHidden")["localViews"].empty());

		// Another scene ends it too.
		editor.Run("viewport.localView", { { "view", 1 }, { "entities", { b } } });
		editor.Run("scene.new", { { "force", true } });
		sync();
		CHECK_FALSE(viewport.GetVisibility().IsLocalView(1));
		CHECK(editor.Run("viewport.getHidden")["localViews"].empty());
	}

	TEST_CASE("A box through the view takes lights and cameras by their origin while the view draws their icons, each once")
	{
		VisibilityEditor editor("IconBoxProject");
		const auto create = [&](const char* name, const glm::vec3& position, nlohmann::json components)
		{
			components["Transform"] = { { "Translation", { position.x, position.y, position.z } } };
			return editor.Run("entity.create", { { "name", name }, { "components", std::move(components) } })["id"].get<std::string>();
		};
		const std::string lamp = create("Lamp", glm::vec3(-3.0f, 0.0f, 0.0f), { { "PointLight", nlohmann::json::object() } });
		// A camera that carries a light: taken once.
		const std::string camera = create("Camera", glm::vec3(3.0f, 0.0f, 0.0f), { { "Camera", nlohmann::json::object() },
			{ "PointLight", nlohmann::json::object() } });
		create("Behind", glm::vec3(0.0f, 0.0f, 20.0f), { { "PointLight", nlohmann::json::object() } });
		editor.Run("camera.set", { { "position", { 0.0, 0.0, 10.0 } }, { "target", { 0.0, 0.0, 0.0 } } });
		editor.Context.GetViewport().GetView(1).GetSettings().ShowSceneGizmos = true;
		const auto box = [&](int x, int y, int width, int height)
		{
			return ToStrings(editor.Run("selection.box", { { "rect", { { "x", x }, { "y", y }, { "width", width }, { "height", height } } },
				{ "through", true } })["found"]);
		};

		// The whole view (1280 x 720): both in front, never the light behind the camera.
		CHECK(box(0, 0, 1280, 720) == Sorted({ lamp, camera }));
		// The left half holds the lamp's origin, the right half the camera's; a strip above them neither.
		CHECK(box(0, 0, 640, 720) == std::vector<std::string> { lamp });
		CHECK(box(640, 0, 640, 720) == std::vector<std::string> { camera });
		CHECK(box(0, 0, 1280, 100).empty());
		// Hidden or locked: not taken.
		editor.Run("viewport.hide", { { "entities", { lamp } } });
		editor.Run("viewport.lock", { { "entities", { camera } } });
		CHECK(box(0, 0, 1280, 720).empty());
		editor.Run("viewport.reveal");
		editor.Run("viewport.lock", { { "entities", { camera } }, { "locked", false } });
		// Without the view's gizmos there are no icons to box.
		editor.Context.GetViewport().GetView(1).GetSettings().ShowSceneGizmos = false;
		CHECK(box(0, 0, 1280, 720).empty());
	}

	TEST_CASE("Hidden and locked sets are saved with the project, never in the scene, and pruned for deleted entities")
	{
		std::filesystem::path directory;
		std::string kept;
		std::string deleted;
		std::string locked;
		{
			VisibilityEditor editor("VisibilityPersistence");
			directory = editor.Directory;
			kept = editor.AddCube("Kept", glm::vec3(0.0f));
			deleted = editor.AddCube("Deleted", glm::vec3(2.0f, 0.0f, 0.0f));
			locked = editor.AddCube("Locked", glm::vec3(4.0f, 0.0f, 0.0f));
			editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
			editor.Run("viewport.hide", { { "entities", { kept, deleted } } });
			editor.Run("viewport.lock", { { "entities", { locked } } });
			editor.Run("entity.delete", { { "entities", { deleted } } });
			editor.Run("scene.save");
			// The scene's file knows nothing of it.
			std::ifstream scene(editor.Directory / "Assets" / "Scenes" / "Main.stscene");
			const std::string text((std::istreambuf_iterator<char>(scene)), std::istreambuf_iterator<char>());
			CHECK(text.find("Hidden") == std::string::npos);
			editor.Run("project.close", { { "force", true } });
		}
		{
			EditorContext context(EditorContextSpecification { false });
			EditorCommandRegistry commands;
			Tests::RunCommandToCompletion(context, commands, "project.open", { { "path", FileSystem::ToUTF8(directory) } });
			Tests::RunCommandToCompletion(context, commands, "scene.open", { { "scene", "Scenes/Main.stscene" } });
			const nlohmann::json state = Tests::RunCommandToCompletion(context, commands, "viewport.getHidden");
			CHECK(ToStrings(state["hidden"]) == std::vector<std::string> { kept });
			CHECK(ToStrings(state["locked"]) == std::vector<std::string> { locked });
			const std::optional<UUID> keptId = UUIDFromJson(kept);
			REQUIRE(keptId);
			CHECK(RenderScene::Get(*context.GetActiveScene()).GetVisibilityBits(context.GetActiveScene()->GetEntityByUUID(*keptId))
				== ProxyVisibilityBits::EditorHidden);
		}
	}

	TEST_CASE("What is hidden in an untitled scene moves with it to the handle Save As gives it, and survives a reopen")
	{
		std::filesystem::path directory;
		std::string crate;
		{
			VisibilityEditor editor("VisibilitySaveAs");
			directory = editor.Directory;
			crate = editor.AddCube("Crate", glm::vec3(0.0f));
			editor.Run("viewport.hide", { { "entities", { crate } } });
			editor.Run("scene.saveAs", { { "path", "Scenes/Later.stscene" } });
			editor.Context.GetViewport().SyncVisibility(editor.Context);
			CHECK(ToStrings(editor.Run("viewport.getHidden")["hidden"]) == std::vector<std::string> { crate });
			editor.Run("project.close", { { "force", true } });
		}
		EditorContext context(EditorContextSpecification { false });
		EditorCommandRegistry commands;
		Tests::RunCommandToCompletion(context, commands, "project.open", { { "path", FileSystem::ToUTF8(directory) } });
		Tests::RunCommandToCompletion(context, commands, "scene.open", { { "scene", "Scenes/Later.stscene" } });
		CHECK(ToStrings(Tests::RunCommandToCompletion(context, commands, "viewport.getHidden")["hidden"]) == std::vector<std::string> { crate });
	}

	TEST_CASE("A malformed Visibility block is refused whole, keeping the sets there were")
	{
		VisibilityEditor editor("VisibilityFile");
		const std::string crate = editor.AddCube("Crate", glm::vec3(0.0f));
		editor.Run("scene.saveAs", { { "path", "Scenes/Main.stscene" } });
		editor.Run("viewport.hide", { { "entities", { crate } } });
		EditorVisibility& visibility = editor.Visibility();
		const nlohmann::json saved = visibility.ToJson();
		REQUIRE(saved.size() == 1);
		const std::string scene = saved.begin().key();
		for (const nlohmann::json& bad : { nlohmann::json::array(), nlohmann::json { { "not a handle", nlohmann::json::object() } },
			nlohmann::json { { scene, { { "Hidden", "everything" } } } }, nlohmann::json { { scene, { { "Locked", { "not an id" } } } } },
			nlohmann::json { { scene, 3 } } })
		{
			CAPTURE(bad.dump());
			std::string error;
			CHECK_FALSE(visibility.FromJson(bad, &error));
			CHECK_FALSE(error.empty());
			CHECK(visibility.ToJson() == saved);
		}
		CHECK(visibility.FromJson(saved));
		CHECK(visibility.ToJson() == saved);
	}

	TEST_CASE("A play run keeps the Scene view's hiding on the running copy and the game unchanged; the edited scene keeps it after")
	{
		VisibilityEditor editor("VisibilityPlay");
		const std::string crate = editor.AddCube("Crate", glm::vec3(0.0f));
		editor.Run("viewport.hide", { { "entities", { crate } } });
		editor.Run("play.start");
		REQUIRE(editor.Context.IsPlaying());
		editor.Context.GetViewport().SyncVisibility(editor.Context);
		const Entity running = editor.Find(crate);
		REQUIRE(running);
		CHECK(running.GetScene() != editor.Context.GetEditScene().get());
		// Still active and drawn by the game (its renderers exclude nothing); the Scene view leaves it out.
		CHECK(editor.Context.GetActiveScene()->IsActiveInHierarchy(running));
		CHECK(editor.Bits(crate) == ProxyVisibilityBits::EditorHidden);
		editor.Run("play.stop");
		editor.Context.GetViewport().SyncVisibility(editor.Context);
		CHECK(editor.Bits(crate) == ProxyVisibilityBits::EditorHidden);
		CHECK(ToStrings(editor.Run("viewport.getHidden")["hidden"]) == std::vector<std::string> { crate });
	}

	TEST_CASE("selection.similar adds the entities like the selected ones, by prefab, mesh, material and tag")
	{
		VisibilityEditor editor("SimilarProject");
		const std::string a = editor.AddCube("A", glm::vec3(0.0f), {}, "Crate");
		const std::string b = editor.AddCube("B", glm::vec3(2.0f, 0.0f, 0.0f), {}, "Crate");
		const std::string c = editor.AddCube("C", glm::vec3(4.0f, 0.0f, 0.0f), {}, "Wall");
		const std::string sphere = editor.Run("entity.create", { { "name", "Sphere" },
			{ "components", { { "MeshRenderer", { { "Mesh", UUIDToJson(BuiltinAssets::SphereMesh) } } } } } })["id"].get<std::string>();

		editor.Run("selection.set", { { "entities", { a } } });
		const nlohmann::json byTag = editor.Run("selection.similar", { { "by", "tag" } });
		CHECK(ToStrings(byTag["found"]) == std::vector<std::string> { b });
		// The primary selection stays the primary.
		CHECK(SelectionStrings(editor.Context).back() == a);

		editor.Run("selection.set", { { "entities", { a } } });
		CHECK(ToStrings(editor.Run("selection.similar", { { "by", "mesh" } })["found"]) == Sorted({ b, c }));
		// What is locked is left out.
		editor.Run("viewport.lock", { { "entities", { b } } });
		editor.Run("selection.set", { { "entities", { a } } });
		CHECK(ToStrings(editor.Run("selection.similar", { { "by", "mesh" } })["found"]) == std::vector<std::string> { c });
		editor.Run("viewport.lock", { { "entities", { b } }, { "locked", false } });
		// What is hidden is left out.
		editor.Run("viewport.hide", { { "entities", { c } } });
		editor.Run("selection.set", { { "entities", { a } } });
		CHECK(ToStrings(editor.Run("selection.similar", { { "by", "material" } })["found"]) == std::vector<std::string> { b });

		// By material: one override is like the other, never like a renderer that draws the mesh's own materials.
		editor.Run("viewport.reveal");
		const nlohmann::json material = editor.Run("material.create", { { "path", "Materials/Paint.stmat" } })["asset"];
		for (const std::string& id : { a, c })
			editor.Run("component.set", { { "entity", id }, { "component", "MeshRenderer" }, { "values", { { "Material", material } } } });
		editor.Run("selection.set", { { "entities", { a } } });
		CHECK(ToStrings(editor.Run("selection.similar", { { "by", "material" } })["found"]) == std::vector<std::string> { c });
		CHECK(ViewportSelection::CanFindSimilar(*editor.Context.GetActiveScene(), editor.Context.GetSelection(), SimilarKind::Material));
		CHECK_FALSE(ViewportSelection::CanFindSimilar(*editor.Context.GetActiveScene(), editor.Context.GetSelection(), SimilarKind::Prefab));

		// Prefab: the instances' roots of the selected entity's prefab.
		const nlohmann::json prefab = editor.Run("prefab.create", { { "entities", { sphere } }, { "path", "Prefabs/Ball.stprefab" } });
		const nlohmann::json second = editor.Run("prefab.instantiate", { { "prefab", prefab["asset"] } });
		editor.Run("selection.set", { { "entities", { sphere } } });
		CHECK(ViewportSelection::HasPrefabInstance(*editor.Context.GetActiveScene(), editor.Context.GetSelection()));
		const nlohmann::json linked = editor.Run("selection.similar", { { "by", "prefab" } });
		REQUIRE(linked["found"].size() == 1);
		CHECK(linked["found"][0] == second["id"]);

		CHECK_FALSE(editor.Try("selection.similar", { { "by", "colour" } }).Success);
		editor.Run("selection.set", { { "entities", nlohmann::json::array() } });
		CHECK_FALSE(editor.Try("selection.similar", { { "by", "mesh" } }).Success);
	}

	TEST_CASE("Click cycling picks the next hit along the ray after the selected one, wrapping")
	{
		VisibilityEditor editor("CycleProject");
		editor.AddCube("Front", glm::vec3(0.0f));
		editor.AddCube("Back", glm::vec3(0.0f, 0.0f, -3.0f));
		Scene& scene = *editor.Context.GetActiveScene();
		const std::vector<SceneRayHit> hits = SceneQuery::CastAll(scene, Ray(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, -1.0f)));
		REQUIRE(hits.size() == 2);
		CHECK(ViewportSelection::FindNextAlongRay(hits, hits[0].HitEntity.GetUUID()) == hits[1].HitEntity);
		CHECK(ViewportSelection::FindNextAlongRay(hits, hits[1].HitEntity.GetUUID()) == hits[0].HitEntity);
		CHECK_FALSE(ViewportSelection::FindNextAlongRay(hits, UUID()));
		CHECK_FALSE(ViewportSelection::FindNextAlongRay({}, hits[0].HitEntity.GetUUID()));
	}

	TEST_CASE("A click on a decal picks the topmost decal covering the spot, the surface where none does")
	{
		VisibilityEditor editor("DecalPickProject");
		const std::string wall = editor.AddCube("Wall", glm::vec3(0.0f));
		// Decals 0.4 m wide over the wall's front face (z = 0.5), turned to project along -Z onto it (+Y out of the wall): the
		// lower one over x -0.3 to 0.1, the upper one over -0.1 to 0.3, one turned the other way over -0.5 to -0.1.
		const std::string material = editor.Run("material.create", { { "path", "Materials/Stain.stmat" } })["asset"].get<std::string>();
		const auto addDecal = [&](const char* name, float x, int32_t sortOrder, float turn = 90.0f)
		{
			const nlohmann::json components = { { "Transform", { { "Translation", { x, 0.0f, 0.5f } }, { "Rotation", { turn, 0.0f, 0.0f } } } },
				{ "Decal", { { "Material", material }, { "SortOrder", sortOrder }, { "Size", { 0.4, 1.0, 0.4 } } } } };
			return editor.Run("entity.create", { { "name", name }, { "components", components } })["id"].get<std::string>();
		};
		const std::string lower = addDecal("Lower", -0.1f, 0);
		const std::string upper = addDecal("Upper", 0.1f, 1);
		addDecal("Turned Away", -0.3f, 2, -90.0f);
		Scene& scene = *editor.Context.GetActiveScene();
		scene.UpdateWorldTransforms();
		const auto pickAt = [&](float x)
		{
			const std::optional<SceneRayHit> hit = SceneRaycast::Cast(scene, Ray(glm::vec3(x, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, -1.0f)));
			REQUIRE(hit);
			REQUIRE(hit->HitEntity == editor.Find(wall));
			const Entity picked = ViewportSelection::FindDecalAt(scene, *hit, editor.Visibility(), 1);
			return picked ? UUIDToJson(picked.GetUUID()).get<std::string>() : std::string();
		};

		// Where both lie, the upper one (by SortOrder); where only the lower one does, it; outside both, the wall's surface.
		CHECK(pickAt(0.0f) == upper);
		CHECK(pickAt(-0.2f) == lower); // The decal turned away from the wall covers nothing there
		CHECK(pickAt(0.4f) == std::string());
		// Hidden or locked in the view: passed over.
		editor.Run("viewport.hide", { { "entities", { upper } } });
		CHECK(pickAt(0.0f) == lower);
		editor.Run("viewport.reveal");
		editor.Run("viewport.lock", { { "entities", { upper } } });
		CHECK(pickAt(0.0f) == lower);
		editor.Run("viewport.lock", { { "entities", { upper } }, { "locked", false } });
		// A decal that changes nothing (every switch off) or has no material: not seen, not picked.
		editor.Run("component.set", { { "entity", upper }, { "component", "Decal" }, { "values", { { "AffectsColor", false }, { "AffectsNormal", false },
			{ "AffectsSurface", false }, { "AffectsEmission", false } } } });
		CHECK(pickAt(0.0f) == lower);
		editor.Run("component.set", { { "entity", lower }, { "component", "Decal" }, { "values", { { "Material", UUIDToJson(UUID::Null()) } } } });
		CHECK(pickAt(0.0f) == std::string());
		editor.Run("component.set", { { "entity", lower }, { "component", "Decal" }, { "values", { { "Material", material } } } });
		CHECK(pickAt(0.0f) == lower);
		// A surface that receives no decals shows none: the click takes it.
		editor.Run("component.set", { { "entity", wall }, { "component", "MeshRenderer" }, { "values", { { "ReceiveDecals", false } } } });
		CHECK(pickAt(0.0f) == std::string());
	}

	TEST_CASE("The hiding and selection keys are Blender's in both presets, and Alt+click lists while Alt+left drag orbits")
	{
		const EditorKeymap keymap = EditorKeymap::CreateDefault();
		CHECK(keymap.FindConflicts().empty());
		using namespace KeymapActions;
		for (const char* preset : { EditorKeymap::c_StrataPreset, EditorKeymap::c_BlenderPreset })
		{
			CAPTURE(preset);
			const auto chords = [&](const char* action) { return keymap.GetChords(action, preset); };
			REQUIRE(chords(c_Hide).size() == 1);
			CHECK(chords(c_Hide)[0] == KeyChord::FromKey(Key::H));
			CHECK(chords(c_HideUnselected)[0] == KeyChord::FromKey(Key::H, KeyModifier::Shift));
			CHECK(chords(c_Reveal)[0] == KeyChord::FromKey(Key::H, KeyModifier::Alt));
			CHECK(chords(c_LocalView)[0] == KeyChord::FromKey(Key::KPDivide));
			CHECK(chords(c_BoxSelect)[0] == KeyChord::FromMouseDrag(Mouse::ButtonLeft));
		}
		EditorKeymap blender = EditorKeymap::CreateDefault();
		REQUIRE(blender.SetPreset(EditorKeymap::c_BlenderPreset));
		CHECK(blender.Takes(c_SelectMenu, KeyChord::FromMouseClick(Mouse::ButtonLeft, KeyModifier::Alt)));
		CHECK_FALSE(blender.Takes(c_SelectMenu, KeyChord::FromMouseDrag(Mouse::ButtonLeft, KeyModifier::Alt)));
		CHECK(blender.Takes(c_Orbit, KeyChord::FromMouseDrag(Mouse::ButtonLeft, KeyModifier::Alt)));
		CHECK_FALSE(blender.Takes(c_BoxSelect, KeyChord::FromMouseDrag(Mouse::ButtonLeft, KeyModifier::Alt)));
		CHECK(blender.Takes(c_BoxSelectExtend, KeyChord::FromMouseDrag(Mouse::ButtonLeft, KeyModifier::Shift)));
		CHECK(blender.Takes(c_BoxSelectSubtract, KeyChord::FromMouseDrag(Mouse::ButtonLeft, KeyModifier::Ctrl)));
		CHECK(blender.Takes(c_SelectSimilar, KeyChord::FromKey(Key::G, KeyModifier::Shift)));
		CHECK(blender.Takes(c_SelectLinked, KeyChord::FromKey(Key::L, KeyModifier::Shift)));
		CHECK(blender.Takes(c_SelectThrough, KeyChord::FromKey(Key::Z, KeyModifier::Alt)));
		CHECK(blender.Takes(c_BoxSelectKey, KeyChord::FromKey(Key::B)));
		// Strata's preset leaves the Blender-only ones unbound.
		const EditorKeymap strata = EditorKeymap::CreateDefault();
		for (const char* action : { c_SelectMenu, c_SelectSimilar, c_SelectLinked, c_SelectThrough, c_BoxSelectKey })
		{
			CAPTURE(action);
			CHECK(strata.GetChords(action, EditorKeymap::c_StrataPreset).empty());
		}
	}
}
