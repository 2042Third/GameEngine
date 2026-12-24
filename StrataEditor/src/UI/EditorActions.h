#pragma once

#include "Editor/EditorPlacement.h"
#include "Editor/TransformEdit.h"

#include <Strata/Asset/AssetRegistration.h>
#include <Strata/Core/UUID.h>
#include <Strata/Reflection/Property.h>

#include <nlohmann/json.hpp>

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorCommandRunner;
	class EditorContext;
	struct ComponentInfo;

	// Runs a command from the UI and logs failures (the UI shows no modal errors for routine operations). Returns the
	// result value, or null on failure. Only for commands that finish at once: commands that take frames go through the
	// EditorCommandRunner.
	nlohmann::json RunEditorCommand(EditorContext& context, const EditorCommandRegistry& commands, std::string_view name,
		const nlohmann::json& parameters = nlohmann::json::object());
	// Runs a command from the UI through the runner, for commands that may take frames (scene.open), and logs a failure when
	// it ends (not a cancellation, e.g. by a later scene.open). Both run it as the person's (CommandSource::UI): the
	// activity journal records it so, and toasts show its failure or warning.
	void RunEditorCommandDeferred(EditorCommandRunner& runner, EditorContext& context, const EditorCommandRegistry& commands, std::string_view name,
		const nlohmann::json& parameters = nlohmann::json::object());
	// Like RunEditorCommandDeferred, for UI that shows the failures it can (a dialog, the launcher): returns the error of a
	// command that failed at once (project.open of a file that is no project) without logging it; empty when the command
	// succeeded or is still pending. A later failure (not a cancellation) is logged.
	std::string StartEditorCommand(EditorCommandRunner& runner, EditorContext& context, const EditorCommandRegistry& commands, std::string_view name,
		const nlohmann::json& parameters = nlohmann::json::object());
	// While a scene is being opened outside play mode (EditorContext::IsSceneLoading: scene.open, a project's start scene) the
	// edited scene is read-only: draws a banner naming the scene that opens and returns true, so that the panel draws its
	// contents disabled. Draws nothing and returns false otherwise.
	bool DrawSceneLoadBanner(const char* id, const EditorContext& context);
	// The Hierarchy's and the Inspector's banner while playing: the running copy's changes go at Stop, while edits of assets (a
	// material's values, which undo and redo reach in play) stay.
	const char* GetPlayBannerText(const EditorContext& context);
	// The scene being opened as people read it: its path, or "the start scene" while it waits for the asset scan.
	std::string DescribeOpeningScene(const EditorContext& context);
	// The background scan of the project's assets as the status bar and the Content Browser show it: "Scanning 12,345 /
	// 30,000" (while the directory is walked, the files found so far: "Scanning 1,234 files found").
	std::string FormatAssetScan(const AssetScanProgress& progress);

	// What the Edit menu and the focus-scoped shortcuts of the Hierarchy and the Viewport do with the selected entities:
	// delete, duplicate, cut, copy, paste and select all. Each runs commands, so it is one undo step and the same operation
	// automation has. The clipboard holds JSON text (ImGui's clipboard: the system's in the editor, the harness's own in
	// tests): entity.copy's data for entities, and {"Strata": {"Format": "ComponentValues"}, "Component", "Values"} for the
	// values of a component (the inspector's Copy Values and Paste Values).
	namespace EditorActions
	{

		constexpr const char* c_ComponentValuesFormat = "ComponentValues";

		// entity.delete of the selected entities (with their descendants).
		void DeleteSelection(EditorContext& context, const EditorCommandRegistry& commands);
		// entity.duplicate of the selected entities (those below another selected one are copied with it); the copies become
		// the selection. False, the selection unchanged, when nothing was selected or the duplicate failed.
		bool DuplicateSelection(EditorContext& context, const EditorCommandRegistry& commands);
		// Repeat Last (Blender's Shift+R, Edit > Repeat Last): duplicates the selection again and moves the copies as the last
		// confirmed Shift+D moved (EditorViewport::GetRepeat), one undo step, while the history still ends with that step. When
		// there is nothing to repeat, or the copies could not move there (a parent of zero scale), it changes nothing and says
		// why in a notification. Returns whether it made copies.
		bool RepeatLast(EditorContext& context, const EditorCommandRegistry& commands);
		// Remembers the latest undo step as a duplicate and move by `delta` around `pivot`, which RepeatLast repeats.
		void RecordRepeat(EditorContext& context, const TransformDelta& delta, TransformPivot pivot);
		// entity.copy of the selected entities into the clipboard. False when nothing is selected or the copy failed.
		bool CopySelection(EditorContext& context, const EditorCommandRegistry& commands);
		// Copies the selected entities, then deletes them (one undo step: copying changes nothing).
		void CutSelection(EditorContext& context, const EditorCommandRegistry& commands);
		// Whether the clipboard holds entities (entity.copy's data).
		bool CanPaste();
		// entity.paste of the clipboard's entities right after the primary selection, under its parent (at the end of the
		// top level when nothing is selected); the pasted entities become the selection.
		void Paste(EditorContext& context, const EditorCommandRegistry& commands);
		// Selects every entity of the active scene, in hierarchy order.
		void SelectAll(EditorContext& context);
		// Selection and grouping (the Hierarchy's row menu, the Scene view's context menu and the Edit menu). The selecting ones
		// change only the selection (no undo step); the others run one command each (one undo step).
		// Clears the selection.
		void DeselectAll(EditorContext& context);
		// The direct children of the selected entities become the selection (nothing changes when they have none).
		void SelectChildren(EditorContext& context);
		// The selected entities and every entity below them, in hierarchy order.
		void SelectHierarchy(EditorContext& context);
		// The parents of the selected entities (a top-level one stays selected) become the selection.
		void SelectParent(EditorContext& context);
		// Whether a selected entity has children, or a parent: the menus' enabled states (worked out again only when the
		// selection or the scene's hierarchy changed).
		bool SelectionHasChildren(const EditorContext& context);
		bool SelectionHasParent(const EditorContext& context);
		// entity.create of an empty entity under the primary selection, which becomes the selection.
		void CreateEmptyChild(EditorContext& context, const EditorCommandRegistry& commands);
		// entity.setParent of the other selected entities under the primary (active) one, keeping their world placement
		// (Blender's Ctrl+P, Object).
		void ParentToActive(EditorContext& context, const EditorCommandRegistry& commands);
		// entity.setParent of the selected entities to the top level, keeping their world placement (Blender's Alt+P).
		void ClearParent(EditorContext& context, const EditorCommandRegistry& commands);
		// entity.group of the selected entities; the group becomes the selection, and `rename` (when given: the Hierarchy's
		// rename) starts naming it, so a level does not fill up with entities called "Group".
		void GroupSelection(EditorContext& context, const EditorCommandRegistry& commands, const std::function<void(UUID)>& rename = {});
		// The Edit menu's selection and grouping items (Deselect All, Select Children, Select Hierarchy, Select Parent, Group,
		// Parent to Active, Clear Parent), recorded as "Menu.Edit.<Item>". `editable`: the scene takes edits now.
		void DrawSelectionMenuItems(EditorContext& context, const EditorCommandRegistry& commands, bool editable);
		// entity.dropToGround of the selected entities (those below another selected one move with it).
		void DropSelectionToGround(EditorContext& context, const EditorCommandRegistry& commands);
		// prefab.instantiate of a prefab or model, its first root selected: under a parent where the prefab puts it, or at the
		// top level resting on the surface under the view's pivot (EditorPlacement::FindPivotSurface and RestOn with its
		// bounds, GetPlacementBounds). Returns the root's id, nothing when it failed.
		std::optional<UUID> InstantiatePrefab(EditorContext& context, const EditorCommandRegistry& commands, UUID prefab, UUID parent = UUID::Null());
		// asset.place for the person (the Scene view's drop) through the runner, since it waits while its asset loads: its
		// root is selected once it is placed; a failure or a warning shows as a notification.
		void PlaceAsset(EditorCommandRunner& runner, EditorContext& context, const EditorCommandRegistry& commands, const nlohmann::json& parameters);

		// viewport.hide of the selected entities (H), or of everything else (Shift+H: `unselected`); nothing without a selection.
		void HideSelection(EditorContext& context, const EditorCommandRegistry& commands, bool unselected);
		// viewport.reveal of every hidden entity (Alt+H): what it showed becomes the selection, as in Blender.
		void RevealHidden(EditorContext& context, const EditorCommandRegistry& commands);
		// viewport.lock of the selected entities: locked when any of them is not, else unlocked.
		void ToggleLockSelection(EditorContext& context, const EditorCommandRegistry& commands);
		// selection.similar: the selection and what is like it (Blender's Shift+G): `by` "prefab", "mesh", "material" or "tag".
		void SelectSimilar(EditorContext& context, const EditorCommandRegistry& commands, std::string_view by);
		// Whether a selected entity has what `by` compares (the menus' items are enabled only then).
		bool CanSelectSimilar(const EditorContext& context, std::string_view by);
		// Every instance of the selection's prefabs (Blender's Select Linked, Shift+L there): selection.similar {by: prefab}.
		void SelectLinked(EditorContext& context, const EditorCommandRegistry& commands);
		// Whether a selected entity belongs to a prefab instance (the row menu's Linked item).
		bool SelectionHasPrefab(const EditorContext& context);
		// The prefab (not a model) whose instance the primary selection belongs to, for Edit Prefab; null when there is none.
		AssetHandle FindSelectedPrefab(const EditorContext& context);
		// viewport.localView of view `slot` (numpad /): the selection alone, framed; in local view already, or with nothing
		// selected, everything again.
		void ToggleLocalView(EditorContext& context, const EditorCommandRegistry& commands, uint32_t slot);

		// lighting.keepHazeOut of the rooms the haze hint names (RoomHaze). A toast then offers to bake those that hold a picture,
		// taken with the haze in it.
		void KeepHazeOut(EditorContext& context, const EditorCommandRegistry& commands, std::span<const UUID> probes);

		constexpr const char* c_PropertyValueFormat = "PropertyValue";

		// Puts one property's value into the clipboard ({"Strata": {"Format": "PropertyValue"}, "Type", "AssetType", "Value"}:
		// the Inspector's per-field Copy).
		void CopyPropertyValue(const PropertyInfo& property, const PropertyValue& value);
		// The value in the clipboard when it was copied from a property of this one's type (assets: of its asset type, enums:
		// one of its values) and is valid for it; nothing otherwise.
		std::optional<PropertyValue> ReadPropertyValue(const PropertyInfo& property);

		// Puts a component's values (component.get's form) into the clipboard: those component.set can set (read-only and
		// transient ones are left out).
		void CopyComponentValues(const ComponentInfo& component, const nlohmann::json& values);
		// The settable values in the clipboard when they are values of this component (Paste Values); nothing when there are
		// none.
		std::optional<nlohmann::json> ReadComponentValues(const ComponentInfo& component);

		// The selection shortcuts for the current window (call between its Begin and End): Delete, Ctrl+D, Ctrl+C, Ctrl+X,
		// Ctrl+V, End (drop to the ground), Deselect All (Esc; Blender: Alt+A), Parent to Active and Clear Parent (Blender: Ctrl+P
		// and Alt+P), Hide, Hide Unselected and Reveal (H, Shift+H, Alt+H), Select Linked (Blender:
		// Shift+L) and, with selectAll, Ctrl+A. They are routed to the window only while it has the keyboard focus
		// (ImGuiInputFlags_RouteFocused), and an active text field keeps its keys, so a key pressed in another panel (Delete
		// in the Content Browser) or while typing never edits the scene. Nothing happens behind a modal dialog or while the
		// running game has the input (EditorContext::AcceptsEditShortcuts).
		void HandleSelectionShortcuts(EditorContext& context, const EditorCommandRegistry& commands, bool selectAll);

	}

}
