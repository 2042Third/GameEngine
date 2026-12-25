#pragma once

#include "Editor/AssetBrowserView.h"
#include "UI/DeleteAssetDialog.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ScriptBrowser.h"

#include <Strata/Asset/Asset.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorAssetManager;
	class EditorCommandRegistry;
	class EditorCommandRunner;
	class EditorContext;

	// The project's asset directory in two panes: a folder tree and the current folder's items as a grid of tiles (type icons,
	// or thumbnails once they are rendered) or a list, both clipped to what is in view. Above them: breadcrumbs of the folder,
	// a search (below the folder), type filter chips, the grid's tile size, New and Import. The rows come from
	// AssetBrowserView, rebuilt only when the asset manager's change version (or the folder, search or filter) changed, so an
	// idle frame lists nothing.
	//
	// Tiles keep the slider's width, so names keep their room; in a short pane their pictures get lower. An expanded model
	// and its sub-assets share a band, and a sub-asset shows its type in a corner. Clicks and the keyboard's arrows select
	// (Enter opens, F2 renames, Delete deletes the selection, also a folder selected in the tree).
	//
	// Assets are drag sources (the inspector's asset fields, the viewport, the hierarchy), and so are an expanded model's
	// sub-assets; folders (tree rows, tiles, breadcrumbs) take assets and folders dropped on them (asset.move,
	// asset.moveFolder) and entities dragged from the Hierarchy (a linked prefab, prefab.create). Every change runs a command;
	// Delete asks first (DeleteAssetDialog). Files and folders dropped onto the editor window are imported into the current
	// folder. Double-click opens: a folder, a scene (asking about unsaved changes), any other asset in the Asset tab.
	// Inspecting an asset elsewhere (selection.set {asset}, the Streaming panel) reveals it: its folder opens in the tree and
	// the grid scrolls to it.
	//
	// Below the asset folders the tree has a second root, Scripts: the project's script sources with the classes each registers
	// (UI/ScriptBrowser, listed only while that root shows), with New Script... and Open in IDE in the toolbar and a search of
	// its own. A folder, the Up button, Backspace, a revealed asset or another project return to the assets.
	class ContentBrowserPanel : public EditorPanel
	{
	public:
		void OnUpdate(EditorPanelContext& context) override;
		void OnImGuiRender(EditorPanelContext& context) override;

		// Opening a scene replaces the edited one: the editor decides how (e.g. after asking about unsaved changes).
		void SetOpenSceneHandler(std::function<void(AssetHandle)> handler) { m_OpenScene = std::move(handler); }

		// Imports external files and folders into the current folder (asset.import through the runner: copied and imported in
		// the background).
		void ImportFiles(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner, const std::vector<std::filesystem::path>& paths);
		// What an import's answer warns about (models of a size that looks like a mistake of units): logged, a toast, and the
		// first such model's Asset tab shown, whose Scale button fixes it.
		static void ReportImportWarnings(EditorContext& context, const nlohmann::json& imported);
		const std::string& GetCurrentDirectory() const { return m_View.GetFolder(); }

		// Shows an asset of the project: opens its folder (expanding the tree to it), selects it (a sub-asset: inside its
		// expanded model) and scrolls to it. False, changing nothing, for assets without a file in the project (built-in and
		// memory assets).
		bool RevealAsset(EditorContext& context, AssetHandle asset);
		AssetHandle GetRevealedAsset() const { return m_Revealed; }

		// Shows a folder of the asset directory ('/' separators, empty for the root) from the next frame on.
		void SetCurrentDirectory(std::string directory);

		// Shows the Scripts root (the project's script sources) instead of the asset folders, or the assets again, for the
		// project open now: also when the browser has not drawn that project yet (another project opens on its assets).
		void ShowScripts(const EditorContext& context, bool show);
		bool IsShowingScripts() const { return m_ShowingScripts; }
		const ScriptBrowser& GetScriptBrowser() const { return m_Scripts; }

		enum class ViewMode : uint8_t
		{
			Grid = 0,
			List
		};
		void SetViewMode(ViewMode mode) { m_Mode = mode; }
		ViewMode GetViewMode() const { return m_Mode; }

		// Where an item was drawn in the last frame (screen coordinates), when it was in view: for tests.
		struct ItemRect
		{
			AssetHandle Asset;
			ImVec2 Min;
			ImVec2 Max;
		};
		std::optional<ItemRect> FindItemRect(AssetHandle asset) const;
		// The part of a folder's tile, list row or tree row shown in the last frame, when it was in view; of a folder shown in
		// the tree and as a tile, the larger part.
		std::optional<ItemRect> FindFolderRect(const std::string& folder) const;
		// The tile, list row or folder tree row of the item being renamed that the rename field opens over, from the last frame
		// it drew (the tree's row for a rename started there, else the tile or list row, else the tree's row); nullopt while
		// none of them is in view.
		std::optional<ItemRect> GetRenameTileRect() const;
		// The name a grid tile of the asset showed in the last frame it was drawn, cut to the tile's width, a '\n' between two
		// lines (empty when it was not drawn): for tests.
		std::string GetShownTileTitle(AssetHandle asset) const;
		// The selection: an asset (null when a folder or nothing is selected) and a folder (empty when none is).
		AssetHandle GetSelectedAsset() const { return m_Selected; }
		const std::string& GetSelectedFolder() const { return m_SelectedFolder; }
		const AssetBrowserView& GetView() const { return m_View; }

		// The grid's tile edge in font sizes, and its range.
		static constexpr float c_MinTileScale = 4.0f;
		static constexpr float c_MaxTileScale = 12.0f;
		static constexpr float c_DefaultTileScale = 6.5f;
		// A browser too short for a whole tile of the slider's size (a laptop's docked panel) shrinks its tiles to the height
		// in view, down to this.
		static constexpr float c_MinFitTileScale = 3.0f;
		// Payload of a folder dragged from the browser: its path ('/' separators), without a terminator.
		static constexpr const char* c_FolderPayload = "STRATA_ASSET_FOLDER";
	private:
		// What the UI shows of an item, made when the view rebuilds (not every frame).
		struct ItemLabels
		{
			std::string Icon;
			std::string Title;    // The name a tile shows (without the file's extension)
			std::string ListName; // The list's name column: icon and file name
			std::string TypeName;
			std::string TypeTooltip; // Its type, and what it holds where that is less than usual
			std::string Unplaceable; // Why a model cannot be added to the scene; empty: it can
		};

		void DrawToolbar(EditorPanelContext& context, EditorAssetManager& assets);
		// The toolbar while the Scripts root shows: back to the assets, its name, its actions and its search.
		void DrawScriptsToolbar(EditorPanelContext& context);
		void DrawBreadcrumbs(EditorPanelContext& context);
		// The type chips, leaving `reservedWidth` at the row's end: with their labels while they fit, else their icons only.
		void DrawFilters(float reservedWidth);
		void DrawFolderTree(EditorPanelContext& context);
		// The tree's Scripts root, below the asset folders (which scroll above it, so that it stays in view).
		void DrawScriptsRoot(const EditorContext& context);
		void DrawItems(EditorPanelContext& context);
		void DrawGrid(EditorPanelContext& context);
		void DrawList(EditorPanelContext& context);
		void DrawEmptyState();
		// The interactions of an item just drawn (its selectable is the last item; `activated`: what it returned): selection,
		// double-click, drag and drop, context menu, tooltip.
		void HandleItem(EditorPanelContext& context, size_t index, bool activated);
		void DrawItemMenu(EditorPanelContext& context, const AssetBrowserItem& item, const ItemLabels& labels);
		// A folder's context menu; `inTree` for the folder tree's (its Rename opens the name field over the tree's row).
		void DrawFolderMenu(EditorPanelContext& context, const std::string& folder, bool inTree = false);
		void DrawBackgroundMenu(EditorPanelContext& context);
		// Takes what is dropped on a folder: assets and folders move into it, entities become a linked prefab in it.
		void AcceptDrops(EditorPanelContext& context, const std::string& folder);
		// The same inside a drop target begun already.
		void AcceptPayloads(EditorPanelContext& context, const std::string& folder);
		void DrawRenamePopup(EditorPanelContext& context);
		void HandleShortcuts(EditorPanelContext& context);
		void Open(EditorPanelContext& context, const AssetBrowserItem& item);
		// Selects an item and shows an asset in the Asset tab; with `onRelease` (a press of the left button) only once the button
		// is released without a drag, so that a drag onto another panel (the Inspector's fields, the Asset tab's material)
		// leaves that panel in front.
		void Select(EditorContext& context, const AssetBrowserItem& item, bool onRelease = false);
		void BeginRename(const AssetBrowserItem& item, bool inTree = false);
		bool IsRenaming(const AssetBrowserItem& item) const;
		// Puts the rename popup (opened or open) over the renamed item's tile, inside the panel.
		void PlaceRenamePopup() const;
		void CreateFolder(EditorPanelContext& context);
		// A new material in the open folder (material.create), selected and renamed in place.
		void CreateMaterial(EditorPanelContext& context, EditorAssetManager& assets);
		// A new animation graph controller (animgraph.create) in the open folder, selected (the Asset tab offers Edit Graph) and
		// renamed in place.
		void CreateAnimationGraph(EditorPanelContext& context, EditorAssetManager& assets);
		// What CreateMaterial and CreateAnimationGraph share: runs `command` with {path} for a free path of `name` and `extension`,
		// then selects the asset its result names under `resultKey` and renames it in place.
		void CreateDocument(EditorPanelContext& context, EditorAssetManager& assets, const char* command, std::string_view name, std::string_view extension,
			AssetType type, const char* resultKey);
		// A new world in the current folder (world.create), opened once unsaved changes are settled.
		void CreateWorld(EditorPanelContext& context, EditorAssetManager& assets);
		// The New menus' Particle Effect submenu: Empty, then the presets; the chosen one is made by CreateEffect. Its items are
		// recorded under "<probePrefix>.<Preset>".
		void DrawEffectMenu(EditorPanelContext& context, EditorAssetManager& assets, std::string_view probePrefix);
		// A new particle effect from `preset` in the open folder (vfx.create, which answers once its file is written in the
		// background): selected and renamed in place when it is (FollowCreatedEffect).
		void CreateEffect(EditorPanelContext& context, EditorAssetManager& assets, std::string_view preset);
		// Once the effect CreateEffect asked for is written: selects it and renames it in place, if its project is still open.
		void FollowCreatedEffect(EditorPanelContext& context);
		void RebuildLabels(const EditorAssetManager* assets);
		// Once the folder rename the runner ran ended: the selection and the open folder follow a moved folder.
		void FollowFolderRename();
		// The item's tile title for this width, in up to two lines (UI::WrapName) or one (cached until either changes).
		const std::string& GetTileTitle(size_t index, float width, bool twoLines);
		// Whether a title of the listing is wider than the width: the tiles then have room for two lines.
		bool HasLongTitle(float width);
	private:
		AssetBrowserView m_View;
		const EditorAssetManager* m_ViewAssets = nullptr; // The manager the view was built for
		uint64_t m_ViewProjectGeneration = 0;             // And its project (EditorContext::GetProjectGeneration)
		std::vector<ItemLabels> m_Labels;                // Per item of the view
		std::vector<std::string> m_FolderLabels;         // Per folder row of the view
		std::vector<std::string> m_TileTitles;           // Per item, for m_TileTitleWidth and m_TileTitlesWrap
		float m_TileTitleWidth = 0.0f;
		bool m_TileTitlesWrap = false;
		std::optional<bool> m_HasLongTitle; // For m_LongTitleWidth
		float m_LongTitleWidth = 0.0f;

		ViewMode m_Mode = ViewMode::Grid;
		float m_TileScale = c_DefaultTileScale;
		std::string m_Search;
		std::function<void(AssetHandle)> m_OpenScene;

		// The selection: an asset, or a folder of the current folder's items.
		AssetHandle m_Selected = UUID::Null();
		std::string m_SelectedFolder;
		AssetHandle m_Revealed = UUID::Null(); // Highlighted until another item is clicked
		// The effect vfx.create is making for CreateEffect: its completion fills it in (shared, so a completion after this
		// panel is gone writes nothing of it).
		struct CreatedEffect
		{
			uint64_t ProjectGeneration = 0;
			bool Done = false;
			AssetHandle Handle = UUID::Null(); // Null when it failed (the runner showed why)
		};
		Ref<CreatedEffect> m_CreatedEffect;
		bool m_ScrollToRevealed = false;
		bool m_ScrollTreeToFolder = false;
		uint64_t m_SeenInspectionVersion = 0;
		AssetHandle m_InspectedFromHere = UUID::Null(); // Inspected by a click in the browser: no reveal needed
		AssetHandle m_InspectOnRelease = UUID::Null();  // Pressed: inspected once the button is up, unless it was dragged
		bool m_LastPressDragged = false;                 // The last press of the left button dragged an item: the next is no double click

		std::vector<ItemRect> m_ItemRects;   // Drawn in the last frame
		std::vector<std::pair<std::string, ItemRect>> m_FolderRects;

		// Rename (a popup): an asset (asset.move) or a folder (asset.moveFolder).
		bool m_OpenRename = false;
		AssetHandle m_RenameAsset = UUID::Null();
		std::string m_RenameFolder;
		std::string m_RenameText;
		std::optional<ItemRect> m_RenameTileRect; // The renamed item's tile or list row, drawn in this frame
		std::optional<ItemRect> m_RenameTreeRect; // The renamed folder's tree row, drawn in this frame
		bool m_RenameInTree = false;              // The rename started from the folder tree's menu
		std::optional<ImVec2> m_ItemsAreaMin;     // The items' pane's top left in this frame, when it was drawn
		ImVec2 m_RenameSize { 0.0f, 0.0f };       // The popup's size when it was last drawn
		// A folder rename the runner runs (it may wait a few frames): the selection and the open folder follow once it moved.
		struct FolderRename
		{
			std::string From;
			std::string To;
			bool Ended = false; // Set by the command's completion
			bool Moved = false;
		};
		Ref<FolderRename> m_FolderRename;
		DeleteAssetDialog m_DeleteDialog;

		// The Scripts root: shown in the items pane instead of the folder's items while m_ShowingScripts, with its own search.
		ScriptBrowser m_Scripts;
		bool m_ShowingScripts = false;
		uint64_t m_ScriptsProjectGeneration = 0; // The project m_ShowingScripts was set for (EditorContext::GetProjectGeneration)
		std::string m_ScriptSearch;
	};

}
