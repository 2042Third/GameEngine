#pragma once

#include "Editor/EditorPlacement.h"
#include "Editor/HierarchyView.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/MenuFilter.h"

#include <Strata/Core/UUID.h>

#include <imgui.h>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorCommandRunner;
	class EditorContext;
	class EditorShell;
	class Entity;
	class Scene;

	// The active scene's entities as a tree, drawn from the rows of a HierarchyView, so a frame draws only the rows in
	// view (ImGuiListClipper) however large the scene is. Every change goes through editor commands, so it is undoable and
	// identical to what automation can do.
	// - Selection through ImGui's multi-select: click, Ctrl+click toggles, Shift+click and Shift+arrows select ranges,
	//   Ctrl+A all rows, dragging in the empty space below the rows draws a selection box, Escape or a click there clears.
	//   While filtering, Ctrl+A, ranges and boxes select only the matches, not the ancestors shown dimmed for context.
	//   An entity selected elsewhere (the viewport, a tool) is revealed: its ancestors expand and the list scrolls to it.
	// - Drag and drop: the dragged entities (the selection when a selected row is dragged) go before the row under the
	//   mouse (its top quarter), after it (its bottom quarter) or into it (the middle), in one entity.setParent; dropped
	//   below the rows they go to the end of the top level. Prefabs and models dropped on a row are instantiated under it.
	// - Rows show the entity's icon, its name (dimmed while inactive in the hierarchy, in the info color for prefab
	//   instances), a badge on a prefab instance's root (a click shows the prefab in the Asset tab) and an eye that toggles
	//   the entity (entity.setActive). F2 or a double click renames in place (Enter commits, Escape cancels, clicking
	//   elsewhere commits).
	// - A '+' button and right clicks create entities; the search box filters by name, "c:<component>", "t:<tag>" and, in a
	//   world, "l:<layer>" and "cell:<x>,<z>"; an empty scene shows a hint with Cube, Light and Camera buttons; a banner says
	//   when play mode discards changes.
	// - Delete, Ctrl+D, Ctrl+C, Ctrl+X and Ctrl+V act on the selection while the panel has the keyboard focus
	//   (EditorActions::HandleSelectionShortcuts).
	class SceneHierarchyPanel : public EditorPanel
	{
	public:
		void OnImGuiRender(EditorPanelContext& context) override;
		void OnHidden(EditorPanelContext& context) override;

		// What a menu's chosen action is handed to (the Hierarchy runs it after its rows, so the scene never changes while they
		// are drawn); empty runs it at once.
		using MenuSchedule = std::function<void(std::function<void()>)>;

		// Menu items creating entity presets (entity.create) under `parent` (null: top level). With `schedule`, the
		// chosen action is handed to it instead of running immediately (callers that are iterating the scene). A top-level
		// entity rests on `at` (the surface under the mouse: the Scene view's Shift+A), else on the 3D cursor while it shows,
		// else on the surface under the view's pivot. At the top level, Room Probe (after the lights) adds a reflection probe a
		// meter off that surface, fitted to the room and baked until settled (lighting.addRoomProbe, through `runner`). Planar
		// Reflection goes onto the parent's mesh, else the selected one, else the surface, as large as its flat face.
		// With a `filter` that has a text, only the items it matches, in one list without submenus.
		static void DrawCreateMenu(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, UUID parent,
			const MenuSchedule& schedule = {}, const std::optional<EditorPlacement::Surface>& at = std::nullopt, UI::MenuFilter* filter = nullptr);

		// What only the Hierarchy offers in the entity menu: renaming in place and expanding a row's subtree (empty: the
		// items are left out).
		struct EntityMenuHooks
		{
			std::function<void(UUID)> Rename;
			std::function<void(UUID, bool)> SetExpanded;
		};
		// The items of an entity's menu (the Hierarchy's row menu and the Scene view's context menu, shared), what is done to
		// the selection first as in Blender's object menu: Rename, Duplicate, Copy, Cut, Paste, the selection's Select submenu
		// (Children, Hierarchy, Parent, Deselect All), Group, Parent to Active, Clear Parent, then Create Child, Create Empty
		// Child, the prefab items, Make Area Light and Delete. The items act on the selection (which holds the entity); recorded
		// as "<probePrefix>.<Item>" (the prefab items as "<probePrefix>.Prefab.<Item>"). `shell`, the editor window around the
		// menu, asks before Create Prefab drops another prefab's links (EditorShell::RequestCreatePrefab; without one, Create
		// Prefab runs prefab.create, which then refuses).
		static void DrawEntityMenuItems(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, Scene& scene,
			Entity entity, const MenuSchedule& schedule, std::string_view probePrefix, EditorShell* shell, const EntityMenuHooks& hooks = {});
		// Create Prefab, and for entities of prefab instances Apply, Revert, Unpack, Select Prefab Root and Show Prefab Asset.
		static void DrawPrefabMenuItems(EditorContext& context, const EditorCommandRegistry& commands, Scene& scene, Entity entity,
			const MenuSchedule& schedule, std::string_view probePrefix, EditorShell* shell);

		// Starts renaming an entity in place: its row is revealed and shows a text field from the next frame on.
		void BeginRename(UUID entity);
		bool IsRenaming() const { return m_Rename.Entity.IsValid(); }
		const HierarchyView& GetView() const { return m_View; }
		// Replaces the search field's text and filters by it, as if typed (editor.showPanel's search); empty clears it.
		void SetSearch(std::string_view text);

		// Where a row was drawn in the last frame (screen coordinates), when it was in view: for tests.
		struct RowRect
		{
			ImVec2 Min;
			ImVec2 Max;
		};
		std::optional<RowRect> FindRowRect(UUID entity) const;
		// What a row's prefab badge showed in the last frame (tests): None for rows without one (no instance root) or out of view.
		enum class PrefabBadge : uint8_t
		{
			None = 0,
			Linked,   // An instance with its prefab's values
			Modified, // Its values differ from the prefab's (the warning color)
			Outdated  // Modified, and made from an older version of the prefab (PrefabSync::IsOutdated)
		};
		PrefabBadge FindPrefabBadge(UUID entity) const;

		// What the world strip's map button does (the editor shows the Streaming panel's cell map).
		void SetShowCellMapHandler(std::function<void()> handler) { m_ShowCellMap = std::move(handler); }
	private:
		// While the edited scene is a world (edit mode): its name, the cells loaded and unsaved, the edit layer new top-level
		// entities go into (world.edit) and a button to the cell map.
		void DrawWorldStrip(EditorContext& context, const EditorCommandRegistry& commands);
		// In prefab edit mode: the breadcrumb "<scene> > <prefab>" with Save and Back (the scene's name also leads back).
		void DrawPrefabBreadcrumb(EditorContext& context, EditorCommandRunner& runner, const EditorCommandRegistry& commands);
		// Gives the view the world's cells for its "l:" and "cell:" terms, and has it look again when the world changes.
		void UpdateCellResolver(EditorContext& context);
		void DrawHeader(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner);
		// The contents of the panel's Create popups (the + and a right click below the rows), which filter as one types:
		// recorded as "HierarchyCreateMenu.Filter".
		void DrawCreatePopup(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner);
		void DrawEmptyScene(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner);
		void DrawRows(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, Scene& scene);
		void DrawRow(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, Scene& scene, size_t row);
		// `hiddenInView`: hidden in the Scene view for editing (on its own or with a parent): the name is greyed.
		void DrawRowName(Scene& scene, const HierarchyRow& row, float textX, float right, bool hiddenInView);
		void DrawRowContextMenu(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, Scene& scene, const HierarchyRow& row);
		void AcceptRowDrops(EditorContext& context, const EditorCommandRegistry& commands, Scene& scene, size_t row, const ImVec2& min, const ImVec2& max);
		void AcceptBackgroundDrops(EditorContext& context, const EditorCommandRegistry& commands, Scene& scene);
		void ApplySelectionRequests(EditorContext& context, const Scene& scene, const ImGuiMultiSelectIO& io);
		// The row of the entity a multi-select request names by its selection data (the entity's handle); nothing when the
		// entity is gone or has no row.
		std::optional<size_t> FindSelectionRow(const Scene& scene, ImGuiSelectionUserData data) const;
		// Reveals an entity selected outside the panel, and the entity being renamed.
		void UpdateReveal(EditorContext& context);
		// The rename field over its row (placed by DrawRowName), drawn after the rows.
		void DrawRenameField(EditorContext& context, const EditorCommandRegistry& commands);
		void EndRename(EditorContext& context, const EditorCommandRegistry& commands, bool commit);
	private:
		HierarchyView m_View;
		std::string m_FilterText;
		bool m_ReloadSearch = false; // SetSearch replaced the text: the field shows it even while being typed in
		bool m_CellResolverSet = false;
		const void* m_ResolvedWorld = nullptr;      // The EditorWorld the view's cell answers came from
		const void* m_ResolvedWorldAsset = nullptr; // Its World asset object then (a reload renames layers)
		std::function<void()> m_ShowCellMap;
		// Actions chosen while the rows are drawn run after them, so the scene never changes while they are drawn.
		std::vector<std::function<void()>> m_Deferred;
		UI::MenuFilter m_CreateFilter; // Of the Create popup that is open
		EditorShell* m_Shell = nullptr; // The window around the panel this frame (EditorPanelContext::Shell)

		// The primary selection when the panel last looked: another one (picked in the viewport, chosen by a tool) is revealed.
		UUID m_LastPrimary = UUID::Null();
		bool m_SelectionFromPanel = false; // The panel changed the selection itself (no reveal)
		std::optional<size_t> m_ScrollToRow;

		// The entities a drag carries, gathered when it starts (the topmost of the selection, in hierarchy order).
		std::vector<UUID> m_Dragged;

		struct RenameState
		{
			UUID Entity = UUID::Null();
			std::string Text;
			bool Focus = false;     // Give the field the keyboard focus when it is drawn next
			bool Activated = false; // The field has had the focus (so losing it commits)
		};
		RenameState m_Rename;
		std::optional<RowRect> m_RenameField; // Where this frame's rename field goes

		struct VisibleRow
		{
			UUID Entity;
			RowRect Rect;
			PrefabBadge Badge = PrefabBadge::None;
		};
		std::vector<VisibleRow> m_VisibleRows;
	};

}
