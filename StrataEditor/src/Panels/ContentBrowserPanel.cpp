#include "Panels/ContentBrowserPanel.h"

#include "Editor/CommandUtils.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorNotifications.h"
#include "Editor/ModelClipEdit.h"
#include "Editor/ParticleSystemEdit.h"
#include "Editor/ThumbnailCache.h"
#include "Panels/AnimationGraphPanel.h"
#include "Panels/ClipTimelinePanel.h"
#include "UI/BlenderActions.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorShell.h"
#include "UI/FieldDrag.h"
#include "UI/FileDialogs.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Asset/AssetImporter.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	namespace
	{

		// The type filter's chips: a label, the asset types it shows and its tooltip (which names it when the chip shows its
		// icon only).
		struct TypeChip
		{
			const char* Id;
			const char* Label;
			AssetType Type;
			const char* Tooltip;
		};
		constexpr TypeChip c_TypeChips[] = {
			{ "ContentBrowser.Filter.Scene", "Scenes", AssetType::Scene, "Scenes: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.Prefab", "Prefabs", AssetType::Prefab, "Prefabs: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.Model", "Models", AssetType::Model, "Models: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.Material", "Materials", AssetType::Material, "Materials: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.Texture", "Textures", AssetType::Texture, "Textures: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.AudioClip", "Audio", AssetType::AudioClip, "Audio clips: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.Font", "Fonts", AssetType::Font, "Fonts: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.AnimationController", "Controllers", AssetType::AnimationController,
				"Animation controllers: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.World", "Worlds", AssetType::World, "Worlds: show only these types (several can be on)" },
			{ "ContentBrowser.Filter.ColorLookup", "Lookups", AssetType::ColorLookup, "Color lookups: show only these types (several can be on)" },
		};

		// The tree pane's width when the panel opens, in font sizes.
		constexpr float c_TreeWidthInFontSizes = 13.0f;
		// A tile without a thumbnail shows its type's icon this large, as a share of the picture's side.
		constexpr float c_TileIconScale = 0.45f;
		// The rename field's width.
		constexpr float c_RenameFieldWidthInFontSizes = 16.0f;
		// Dropped files no importer reads: the toast names this many of them.
		constexpr size_t c_SkippedFilesNamed = 3;
		// Tiles and list rows select when pressed (once per click, so that a drag starts from the selected item; a double click
		// opens through ImGui::IsMouseDoubleClicked) and when the keyboard's arrows move onto them, so that Enter, F2 and Delete
		// act on the item the keyboard is at.
		constexpr ImGuiSelectableFlags c_ItemSelectableFlags = ImGuiSelectableFlags_SelectOnNav | static_cast<ImGuiSelectableFlags>(ImGuiSelectableFlags_SelectOnClick);

		std::string JoinPath(const std::string& folder, const std::string& name)
		{
			return folder.empty() ? name : folder + "/" + name;
		}

		std::string GetStem(const std::string& fileName)
		{
			const size_t dot = fileName.rfind('.');
			return dot == std::string::npos || dot == 0 ? fileName : fileName.substr(0, dot);
		}

		void SetAssetPayload(AssetHandle handle, const std::string& label)
		{
			ImGui::SetDragDropPayload(DragDrop::c_Asset, &handle, sizeof(AssetHandle));
			ImGui::TextUnformatted(label.c_str());
		}

		// The part of an item the current window shows (a tree row half under the pane's edge shows its top), nullopt when it
		// shows none.
		std::optional<ImRect> GetShownPart(const ImVec2& min, const ImVec2& max)
		{
			ImRect shown(min, max);
			shown.ClipWithFull(ImGui::GetCurrentWindow()->ClipRect);
			if (shown.GetWidth() <= 0.0f || shown.GetHeight() <= 0.0f)
				return std::nullopt;
			return shown;
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// State
	////////////////////////////////////////////////////////////////////////////////

	void ContentBrowserPanel::OnUpdate(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		// An asset inspected elsewhere (selection.set {asset}, the Streaming panel, the Asset tab) is revealed here; one this
		// panel inspected is in view already.
		if (context.GetInspectionVersion() != m_SeenInspectionVersion)
		{
			m_SeenInspectionVersion = context.GetInspectionVersion();
			const AssetHandle inspected = context.GetInspectedAsset();
			if (inspected.IsValid() && inspected != m_InspectedFromHere)
				RevealAsset(context, inspected);
			m_InspectedFromHere = UUID::Null();
		}
	}

	bool ContentBrowserPanel::RevealAsset(EditorContext& context, AssetHandle asset)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(asset) : std::nullopt;
		if (!metadata || metadata->IsBuiltin() || metadata->Path.empty())
			return false;
		// A sub-asset shows inside its model.
		if (metadata->IsSubAsset())
			m_View.SetAssetExpanded(metadata->Parent, true);
		const std::string folder = AssetBrowserView::GetParentFolder(metadata->Path);
		m_View.SetFolder(folder);
		m_View.ExpandTo(folder);
		m_View.SetSearch({});
		m_Search.clear();
		// A type filter that hides its file is turned off (the chips show the view's filter).
		const AssetType fileType = metadata->IsSubAsset() ? assets->GetAssetType(metadata->Parent) : metadata->Type;
		if (!m_View.GetTypeFilter().empty() && !m_View.GetTypeFilter().contains(fileType))
			m_View.SetTypeFilter({});
		m_Selected = asset;
		m_SelectedFolder.clear();
		m_Revealed = asset;
		m_ScrollToRevealed = true;
		m_ScrollTreeToFolder = true;
		m_ShowingScripts = false;
		return true;
	}

	void ContentBrowserPanel::SetCurrentDirectory(std::string directory)
	{
		m_View.SetFolder(std::move(directory));
		m_ShowingScripts = false;
	}

	void ContentBrowserPanel::ShowScripts(const EditorContext& context, bool show)
	{
		// Listed afresh when the root is opened: files may have changed in the code editor while the assets showed.
		if (show && !m_ShowingScripts)
			m_Scripts.RequestRefresh();
		m_ShowingScripts = show;
		m_ScriptsProjectGeneration = context.GetProjectGeneration();
	}

	std::optional<ContentBrowserPanel::ItemRect> ContentBrowserPanel::FindItemRect(AssetHandle asset) const
	{
		for (const ItemRect& item : m_ItemRects)
		{
			if (item.Asset == asset)
				return item;
		}
		return std::nullopt;
	}

	std::string ContentBrowserPanel::GetShownTileTitle(AssetHandle asset) const
	{
		const std::optional<size_t> index = m_View.FindItem(asset);
		return index && *index < m_TileTitles.size() ? m_TileTitles[*index] : std::string();
	}

	std::optional<ContentBrowserPanel::ItemRect> ContentBrowserPanel::FindFolderRect(const std::string& folder) const
	{
		// A folder can show in the tree and as a tile: the place that shows most of it.
		std::optional<ItemRect> found;
		float foundArea = 0.0f;
		for (const auto& [path, rect] : m_FolderRects)
		{
			const float area = (rect.Max.x - rect.Min.x) * (rect.Max.y - rect.Min.y);
			if (path == folder && area > foundArea)
			{
				found = rect;
				foundArea = area;
			}
		}
		return found;
	}

	void ContentBrowserPanel::RebuildLabels(const EditorAssetManager* assets)
	{
		m_Labels.clear();
		m_Labels.reserve(m_View.GetItems().size());
		for (const AssetBrowserItem& item : m_View.GetItems())
		{
			ItemLabels labels;
			if (item.Kind == AssetBrowserItemKind::Folder)
			{
				labels.Icon = Icons::Folder;
				labels.Title = item.Name;
				labels.TypeName = "Folder";
			}
			else
			{
				labels.Icon = UI::GetAssetTypeIcon(item.Type);
				labels.Title = item.Kind == AssetBrowserItemKind::SubAsset ? item.Name : GetStem(item.Name);
				labels.TypeName = UI::GetAssetTypeDisplayName(item.Type);
				labels.TypeTooltip = labels.TypeName;
				const size_t clips = assets && item.Type == AssetType::Model && item.Kind == AssetBrowserItemKind::Asset ? ModelClipEdit::CountClipsAlone(*assets, item.Handle) : 0;
				if (clips > 0)
				{
					labels.Icon = Icons::Film;
					labels.TypeName = "Animations";
					labels.TypeTooltip = fmt::format("Model, animations only: {} clip{}", clips, clips == 1 ? "" : "s");
					labels.Unplaceable = ModelClipEdit::DescribeUnplaceable(*assets, item.Handle).value_or(std::string());
				}
			}
			labels.ListName = fmt::format("{}  {}", labels.Icon, item.Name);
			m_Labels.push_back(std::move(labels));
		}
		m_FolderLabels.clear();
		for (const AssetBrowserFolderRow& row : m_View.GetFolderRows())
		{
			const bool current = row.Path == m_View.GetFolder();
			m_FolderLabels.push_back(fmt::format("{}  {}", row.Path.empty() ? Icons::House : (current ? Icons::FolderOpen : Icons::Folder), row.Name));
		}
		m_TileTitles.clear();
		m_TileTitleWidth = 0.0f;
		m_HasLongTitle.reset();
	}

	bool ContentBrowserPanel::HasLongTitle(float width)
	{
		if (!m_HasLongTitle || width != m_LongTitleWidth)
		{
			m_LongTitleWidth = width;
			m_HasLongTitle = std::any_of(m_Labels.begin(), m_Labels.end(), [width](const ItemLabels& labels) { return ImGui::CalcTextSize(labels.Title.c_str()).x > width; });
		}
		return *m_HasLongTitle;
	}

	const std::string& ContentBrowserPanel::GetTileTitle(size_t index, float width, bool twoLines)
	{
		if (width != m_TileTitleWidth || twoLines != m_TileTitlesWrap || m_TileTitles.size() != m_Labels.size())
		{
			m_TileTitleWidth = width;
			m_TileTitlesWrap = twoLines;
			m_TileTitles.assign(m_Labels.size(), std::string());
		}
		if (m_TileTitles[index].empty())
			m_TileTitles[index] = twoLines ? UI::WrapName(m_Labels[index].Title, width) : UI::ElideMiddle(m_Labels[index].Title, width);
		return m_TileTitles[index];
	}

	////////////////////////////////////////////////////////////////////////////////
	// Actions
	////////////////////////////////////////////////////////////////////////////////

	void ContentBrowserPanel::ImportFiles(EditorContext& context, const EditorCommandRegistry& commands, EditorCommandRunner& runner,
		const std::vector<std::filesystem::path>& paths)
	{
		// One asset.import for files and folders alike: it copies on an I/O job and imports in the background, and the assets
		// show as importing meanwhile. Files no importer reads are left out (asset.import would refuse the whole request), and
		// said so.
		nlohmann::json files = nlohmann::json::array();
		nlohmann::json directories = nlohmann::json::array();
		std::vector<std::string> skipped;
		for (const std::filesystem::path& path : paths)
		{
			if (FileSystem::IsDirectory(path))
				directories.push_back(FileSystem::ToUTF8(path));
			else if (FileSystem::IsRegularFile(path) && AssetImporterRegistry::FindByExtension(StringUtils::ToLower(FileSystem::ToUTF8(path.extension()))))
				files.push_back(FileSystem::ToUTF8(path));
			else
				skipped.push_back(FileSystem::ToUTF8(path.filename()));
		}
		if (!skipped.empty())
		{
			std::string names;
			for (const std::string& name : skipped)
				names += (names.empty() ? "" : ", ") + name;
			ST_WARN("Not imported (no asset type Strata imports): {}", names);
			// The person dropped them and would otherwise see nothing happen to them: a toast says why, naming a few (the log
			// lists all of them).
			std::string shown;
			for (size_t index = 0; index < std::min(skipped.size(), c_SkippedFilesNamed); index++)
				shown += (shown.empty() ? "" : ", ") + skipped[index];
			if (skipped.size() > c_SkippedFilesNamed)
				shown += fmt::format(" and {} more", skipped.size() - c_SkippedFilesNamed);
			EditorNotification notification;
			notification.Level = NotificationLevel::Warning;
			notification.Title = skipped.size() == 1 ? "A file was not imported" : fmt::format("{} files were not imported", skipped.size());
			notification.Message = fmt::format("{}: no asset type Strata imports", shown);
			context.GetNotifications().Post(std::move(notification));
		}
		if (files.empty() && directories.empty())
			return;
		runner.Run(context, commands, "asset.import", { { "files", std::move(files) }, { "directories", std::move(directories) }, { "directory", m_View.GetFolder() } },
			[&context](const EditorCommandResult& result)
			{
				// Failures of the items are logged by the import, once each (their list is in the error's data); the others
				// (the project closed, the target folder is gone) here.
				if (!result.Success && !(result.ErrorData.is_object() && result.ErrorData.contains("items")))
					ST_ERROR("Import failed: {}", result.Error);
				if (result.Success)
					ReportImportWarnings(context, result.Value);
			}, CommandOrigin { CommandSource::UI });
	}

	void ContentBrowserPanel::ReportImportWarnings(EditorContext& context, const nlohmann::json& imported)
	{
		// A model dropped in a hundred times too large (authored in centimetres) shows nothing wrong but its size in the scene:
		// the warnings go to the log (the Console and Problems panels), a toast names the first, and its Asset tab, with the
		// Scale button that fixes it, comes to the front.
		const nlohmann::json* warnings = JsonUtils::Find(imported, "warnings");
		if (!warnings || !warnings->is_array() || warnings->empty())
			return;
		for (const nlohmann::json& warning : *warnings)
		{
			if (warning.is_string())
				ST_WARN("Import: {}", warning.get<std::string>());
		}
		EditorNotification notification;
		notification.Level = NotificationLevel::Warning;
		notification.Title = warnings->size() == 1 ? "A model's size looks wrong" : fmt::format("{} models' sizes look wrong", warnings->size());
		notification.Message = warnings->front().is_string() ? warnings->front().get<std::string>() : std::string();
		context.GetNotifications().Post(std::move(notification));
		const nlohmann::json* models = JsonUtils::Find(imported, "warnedModels");
		if (models && models->is_array() && !models->empty())
		{
			if (const std::optional<UUID> model = UUIDFromJson(models->front()))
				context.SetInspectedAsset(*model);
		}
	}

	void ContentBrowserPanel::Select(EditorContext& context, const AssetBrowserItem& item, bool onRelease)
	{
		m_Revealed = UUID::Null();
		m_ScrollToRevealed = false;
		m_InspectOnRelease = UUID::Null();
		if (item.Kind == AssetBrowserItemKind::Folder)
		{
			m_Selected = UUID::Null();
			m_SelectedFolder = item.Path;
			return;
		}
		m_Selected = item.Handle;
		m_SelectedFolder.clear();
		if (onRelease)
		{
			m_InspectOnRelease = item.Handle;
			return;
		}
		// The Asset tab shows it; this browser keeps the keyboard focus.
		m_InspectedFromHere = item.Handle;
		context.SetInspectedAsset(item.Handle);
	}

	void ContentBrowserPanel::Open(EditorPanelContext& panelContext, const AssetBrowserItem& item)
	{
		EditorContext& context = panelContext.Context;
		// The double click's second press: what it opens is all it does.
		m_InspectOnRelease = UUID::Null();
		if (item.Kind == AssetBrowserItemKind::Folder)
		{
			m_View.SetFolder(item.Path);
			m_View.ExpandTo(item.Path);
			m_SelectedFolder.clear();
			return;
		}
		if (item.Type == AssetType::Scene)
		{
			// scene.open answers once the scene, loaded in the background, replaced the edited one: through the runner.
			if (m_OpenScene)
				m_OpenScene(item.Handle);
			else
				RunEditorCommandDeferred(panelContext.Runner, context, panelContext.Commands, "scene.open", { { "scene", UUIDToJson(item.Handle) } });
			return;
		}
		// A prefab opens alone in prefab edit mode (the edited scene waits behind it), as Unity's double click opens one.
		if (item.Type == AssetType::Prefab && item.Kind == AssetBrowserItemKind::Asset && panelContext.Shell && !context.IsPlaying()
			&& context.GetEditedPrefab() != item.Handle)
		{
			panelContext.Shell->EditPrefab(item.Handle);
			return;
		}
		// Anything else in the Asset tab (inspecting it again brings the tab forward); a clip setup's events also in the Clip
		// Timeline, which shows the clip setup inspected last.
		m_InspectedFromHere = item.Handle;
		context.SetInspectedAsset(item.Handle);
		if (item.Type == AssetType::AnimationClipSetup && panelContext.Shell)
			panelContext.Shell->ShowPanel(ClipTimelinePanel::c_PanelId);
		// A graph controller (version 2) opens in the Animation Graph panel too, which shows what the Asset tab inspects; one
		// still loading opens there as well (the panel waits for it), a version 1 controller only in the Asset tab.
		if (item.Type == AssetType::AnimationController && panelContext.Shell)
		{
			EditorAssetManager* assets = context.GetAssetManager();
			const Ref<AnimationController> controller = assets ? assets->GetAsset<AnimationController>(item.Handle) : nullptr;
			if (!controller || controller->IsGraph())
				panelContext.Shell->ShowPanel(AnimationGraphPanels::c_Graph);
		}
	}

	void ContentBrowserPanel::BeginRename(const AssetBrowserItem& item, bool inTree)
	{
		if (item.Kind == AssetBrowserItemKind::SubAsset)
			return;
		m_RenameAsset = item.Kind == AssetBrowserItemKind::Folder ? UUID::Null() : item.Handle;
		m_RenameFolder = item.Kind == AssetBrowserItemKind::Folder ? item.Path : std::string();
		m_RenameText = item.Name;
		m_OpenRename = true;
		m_RenameInTree = inTree;
		m_RenameSize = ImVec2(0.0f, 0.0f);
	}

	bool ContentBrowserPanel::IsRenaming(const AssetBrowserItem& item) const
	{
		if (item.Kind == AssetBrowserItemKind::Folder)
			return !m_RenameFolder.empty() && item.Path == m_RenameFolder;
		return m_RenameAsset.IsValid() && item.Kind != AssetBrowserItemKind::SubAsset && item.Handle == m_RenameAsset;
	}

	void ContentBrowserPanel::CreateFolder(EditorPanelContext& panelContext)
	{
		EditorAssetManager* assets = panelContext.Context.GetAssetManager();
		if (!assets)
			return;
		// "New Folder", "New Folder 2", ...: the first name that is free, then renamed in place.
		std::string name = "New Folder";
		for (uint32_t number = 2; assets->HasFolder(JoinPath(m_View.GetFolder(), name)) || FileSystem::Exists(assets->GetAssetDirectory() /
			FileSystem::FromUTF8(JoinPath(m_View.GetFolder(), name))); number++)
			name = fmt::format("New Folder {}", number);
		const std::string path = JoinPath(m_View.GetFolder(), name);
		if (RunEditorCommand(panelContext.Context, panelContext.Commands, "asset.createFolder", { { "path", path } }).is_null())
			return;
		AssetBrowserItem folder;
		folder.Kind = AssetBrowserItemKind::Folder;
		folder.Name = name;
		folder.Path = path;
		m_SelectedFolder = path;
		m_Selected = UUID::Null();
		BeginRename(folder);
	}

	void ContentBrowserPanel::CreateWorld(EditorPanelContext& panelContext, EditorAssetManager& assets)
	{
		// "World", "World 2", ... in this folder, with a persistent scene of the same name; it replaces the edited scene, so
		// the person is asked about unsaved changes first.
		std::string path = CommandUtils::MakeUniqueAssetPath(assets, m_View.GetFolder(), "World", ".stworld", "World");
		path.resize(path.size() - std::string_view(".stworld").size());
		auto create = [&runner = panelContext.Runner, &context = panelContext.Context, &commands = panelContext.Commands, path](bool force)
		{
			RunEditorCommandDeferred(runner, context, commands, "world.create", { { "path", path }, { "force", force } });
		};
		if (panelContext.Shell)
			panelContext.Shell->RequestDiscardChanges([create]() { create(true); });
		else
			create(false);
	}

	void ContentBrowserPanel::DrawEffectMenu(EditorPanelContext& panelContext, EditorAssetManager& assets, std::string_view probePrefix)
	{
		// Empty first, set apart from the presets.
		const bool empty = ImGui::MenuItem("Empty");
		UI::ItemProbe::Record(fmt::format("{}.Empty", probePrefix));
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
			UI::Tooltip("One emitter with a spawn rate, a shape and its initial values, to build on (vfx.create)");
		if (empty)
			CreateEffect(panelContext, assets, "Empty");
		ImGui::Separator();
		for (const std::string_view preset : ParticleSystemEdit::GetPresetNames())
		{
			if (preset == "Empty")
				continue;
			const std::string label(preset);
			const bool chosen = ImGui::MenuItem(label.c_str());
			UI::ItemProbe::Record(fmt::format("{}.{}", probePrefix, preset));
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				UI::Tooltip("A fresh copy of the preset, to change without changing other effects (vfx.create)");
			if (chosen)
				CreateEffect(panelContext, assets, preset);
		}
	}

	void ContentBrowserPanel::CreateEffect(EditorPanelContext& panelContext, EditorAssetManager& assets, std::string_view preset)
	{
		// "Particle Effect", "Particle Effect 2", ... for Empty, "Fire", "Fire 2", ... for a preset.
		const std::string name = preset == "Empty" ? std::string("Particle Effect") : std::string(preset);
		const std::string path = CommandUtils::MakeUniqueAssetPath(assets, m_View.GetFolder(), name, ".stparticles", name);
		const Ref<CreatedEffect> created = CreateRef<CreatedEffect>();
		created->ProjectGeneration = panelContext.Context.GetProjectGeneration();
		m_CreatedEffect = created;
		panelContext.Runner.Run(panelContext.Context, panelContext.Commands, "vfx.create", { { "path", path }, { "preset", preset } },
			[created](const EditorCommandResult& result)
			{
				created->Done = true;
				if (result.Success && result.Value.is_object())
					created->Handle = UUIDFromJson(result.Value.value("asset", nlohmann::json())).value_or(UUID::Null());
			}, CommandOrigin { CommandSource::UI });
	}

	void ContentBrowserPanel::FollowCreatedEffect(EditorPanelContext& panelContext)
	{
		if (!m_CreatedEffect || !m_CreatedEffect->Done)
			return;
		const CreatedEffect created = *m_CreatedEffect;
		m_CreatedEffect.reset();
		EditorAssetManager* assets = panelContext.Context.GetAssetManager();
		if (!assets || !created.Handle.IsValid() || created.ProjectGeneration != panelContext.Context.GetProjectGeneration())
			return;
		const std::optional<AssetMetadata> metadata = assets->GetMetadata(created.Handle);
		if (!metadata)
			return;
		AssetBrowserItem effect;
		effect.Kind = AssetBrowserItemKind::Asset;
		effect.Handle = created.Handle;
		effect.Type = AssetType::ParticleSystem;
		effect.Name = AssetBrowserView::GetFileName(metadata->Path);
		effect.Path = metadata->Path;
		Select(panelContext.Context, effect);
		m_Revealed = created.Handle;
		m_ScrollToRevealed = true;
		BeginRename(effect);
	}

	void ContentBrowserPanel::CreateMaterial(EditorPanelContext& panelContext, EditorAssetManager& assets)
	{
		// "Material", "Material 2", ...: made, selected (the Asset tab shows it) and renamed in place, like a new folder.
		CreateDocument(panelContext, assets, "material.create", "Material", ".stmat", AssetType::Material, "asset");
	}

	void ContentBrowserPanel::CreateAnimationGraph(EditorPanelContext& panelContext, EditorAssetManager& assets)
	{
		// An empty graph to build in the Animation Graph panel (the Asset tab's Edit Graph opens it).
		CreateDocument(panelContext, assets, "animgraph.create", "Animation Graph", ".stanimator", AssetType::AnimationController, "controller");
	}

	void ContentBrowserPanel::CreateDocument(EditorPanelContext& panelContext, EditorAssetManager& assets, const char* command, std::string_view name,
		std::string_view extension, AssetType type, const char* resultKey)
	{
		const std::string path = CommandUtils::MakeUniqueAssetPath(assets, m_View.GetFolder(), name, extension, name);
		const nlohmann::json created = RunEditorCommand(panelContext.Context, panelContext.Commands, command, { { "path", path } });
		const std::optional<UUID> handle = created.is_object() ? UUIDFromJson(created.value(resultKey, nlohmann::json())) : std::nullopt;
		const std::optional<AssetMetadata> metadata = handle ? assets.GetMetadata(*handle) : std::nullopt;
		if (!metadata)
			return;
		AssetBrowserItem document;
		document.Kind = AssetBrowserItemKind::Asset;
		document.Handle = *handle;
		document.Type = type;
		document.Name = AssetBrowserView::GetFileName(metadata->Path);
		document.Path = metadata->Path;
		Select(panelContext.Context, document);
		m_Revealed = *handle;
		m_ScrollToRevealed = true;
		BeginRename(document);
	}

	void ContentBrowserPanel::AcceptDrops(EditorPanelContext& panelContext, const std::string& folder)
	{
		if (!ImGui::BeginDragDropTarget())
			return;
		AcceptPayloads(panelContext, folder);
		ImGui::EndDragDropTarget();
	}

	void ContentBrowserPanel::AcceptPayloads(EditorPanelContext& panelContext, const std::string& folder)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		EditorAssetManager* assets = context.GetAssetManager();
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragDrop::c_Asset); payload && assets)
		{
			AssetHandle dropped;
			std::memcpy(&dropped, payload->Data, sizeof(AssetHandle));
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(dropped);
			// Sub-assets go with their file; one already there stays.
			if (metadata && !metadata->IsSubAsset() && !metadata->IsBuiltin() && AssetBrowserView::GetParentFolder(metadata->Path) != folder)
			{
				RunEditorCommandDeferred(panelContext.Runner, context, commands, "asset.move", { { "asset", UUIDToJson(dropped) },
					{ "path", JoinPath(folder, AssetBrowserView::GetFileName(metadata->Path)) } });
			}
		}
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(c_FolderPayload))
		{
			const std::string moved(static_cast<const char*>(payload->Data), static_cast<size_t>(payload->DataSize));
			const std::string destination = JoinPath(folder, AssetBrowserView::GetFileName(moved));
			if (moved != folder && AssetBrowserView::GetParentFolder(moved) != folder)
				RunEditorCommandDeferred(panelContext.Runner, context, commands, "asset.moveFolder", { { "path", moved }, { "to", destination } });
		}
		// Entities dragged from the Hierarchy become a prefab in the folder, named after the first, which they are an instance of
		// (the window asks first when that drops another prefab's links).
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(DragDrop::c_Entities); payload && assets && !context.IsPlaying())
		{
			std::vector<UUID> dropped(static_cast<size_t>(payload->DataSize) / sizeof(UUID));
			if (!dropped.empty())
				std::memcpy(dropped.data(), payload->Data, dropped.size() * sizeof(UUID));
			const Ref<Scene> scene = context.GetActiveScene();
			const Entity first = dropped.empty() || !scene ? Entity() : scene->GetEntityByUUID(dropped.front());
			if (first)
			{
				const std::string path = CommandUtils::MakeUniqueAssetPath(*assets, folder, first.GetName(), ".stprefab", "Prefab");
				auto select = [this](AssetHandle prefab) { m_Selected = prefab; };
				if (panelContext.Shell)
				{
					panelContext.Shell->RequestCreatePrefab(std::move(dropped), path, select);
				}
				else
				{
					nlohmann::json entities = nlohmann::json::array();
					for (UUID id : dropped)
						entities.push_back(UUIDToJson(id));
					const nlohmann::json created = RunEditorCommand(context, commands, "prefab.create", { { "entities", std::move(entities) }, { "path", path } });
					if (created.is_object())
					{
						if (const std::optional<UUID> prefab = UUIDFromJson(created.value("asset", nlohmann::json())))
							select(*prefab);
					}
				}
			}
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Drawing
	////////////////////////////////////////////////////////////////////////////////

	void ContentBrowserPanel::FollowFolderRename()
	{
		if (!m_FolderRename || !m_FolderRename->Ended)
			return;
		const Ref<FolderRename> rename = std::move(m_FolderRename);
		m_FolderRename = nullptr;
		if (!rename->Moved)
			return;
		if (m_SelectedFolder == rename->From)
			m_SelectedFolder = rename->To;
		// The open folder follows when it was the renamed one or inside it.
		const std::string& open = m_View.GetFolder();
		if (open == rename->From || open.starts_with(rename->From + "/"))
			m_View.SetFolder(rename->To + open.substr(rename->From.size()));
	}

	void ContentBrowserPanel::OnImGuiRender(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		m_ItemRects.clear();
		m_FolderRects.clear();
		m_RenameTileRect.reset();
		m_RenameTreeRect.reset();
		m_ItemsAreaMin.reset();
		// A press that is not the second of a double click starts afresh: whether the last press dragged an item no longer matters.
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
			m_LastPressDragged = false;
		EditorAssetManager* assets = context.GetAssetManager();
		FollowCreatedEffect(panelContext);
		if (!assets)
		{
			m_View.Update(nullptr);
			m_ViewAssets = nullptr;
			UI::CenteredText("ContentBrowser.NoProject", "Open or create a project to manage its assets (File menu)", UI::GetThemeColors().TextSecondary);
			return;
		}
		// Another project: its rows (a folder it lacks falls back to the asset directory). Its manager may sit where the last
		// one was.
		if (assets != m_ViewAssets || context.GetProjectGeneration() != m_ViewProjectGeneration)
		{
			m_View.Invalidate();
			m_ViewAssets = assets;
			m_ViewProjectGeneration = context.GetProjectGeneration();
			m_Selected = UUID::Null();
			m_SelectedFolder.clear();
			m_InspectOnRelease = UUID::Null();
			// A project opens on its assets, unless its Scripts root was asked for before the browser drew it (editor.showPanel
			// as a command script's first step, while the browser's tab was hidden).
			m_ShowingScripts = m_ShowingScripts && m_ScriptsProjectGeneration == m_ViewProjectGeneration;
		}
		if (m_View.Update(assets))
			RebuildLabels(assets);
		FollowFolderRename();

		// An item pressed in an earlier frame shows in the Asset tab once the button is up, unless the press began a drag.
		if (m_InspectOnRelease.IsValid())
		{
			if (ImGui::IsDragDropActive())
			{
				m_InspectOnRelease = UUID::Null();
			}
			else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
			{
				m_InspectedFromHere = m_InspectOnRelease;
				context.SetInspectedAsset(m_InspectOnRelease);
				m_InspectOnRelease = UUID::Null();
			}
		}

		DrawToolbar(panelContext, *assets);
		// While the project's assets are scanned in the background, the listing fills as they are registered: said above it.
		if (const std::optional<AssetScanProgress> scan = context.GetAssetScanProgress())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().Info);
			ImGui::TextUnformatted((std::string(Icons::Loader) + "  " + FormatAssetScan(*scan) + "  (asset commands wait until every asset is registered)").c_str());
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("ContentBrowser.Scanning");
		}

		const ImGuiTableFlags flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoSavedSettings;
		if (ImGui::BeginTable("ContentBrowser.Panes", 2, flags, ImGui::GetContentRegionAvail()))
		{
			ImGui::TableSetupColumn("Folders", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * c_TreeWidthInFontSizes);
			ImGui::TableSetupColumn("Items", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			// The folders scroll; the Scripts root stays in view below them, however long the tree is.
			const float scriptsRootHeight = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
			if (ImGui::BeginChild("ContentBrowser.Tree", ImVec2(0.0f, -scriptsRootHeight), ImGuiChildFlags_None))
				DrawFolderTree(panelContext);
			ImGui::EndChild();
			DrawScriptsRoot(context);
			ImGui::TableSetColumnIndex(1);
			if (ImGui::BeginChild("ContentBrowser.Items", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None))
			{
				if (m_ShowingScripts)
					m_Scripts.Draw(panelContext, m_ScriptSearch);
				else
					DrawItems(panelContext);
			}
			ImGui::EndChild();
			ImGui::EndTable();
		}

		HandleShortcuts(panelContext);
		DrawRenamePopup(panelContext);
		m_DeleteDialog.Draw(context, panelContext.Commands, panelContext.Runner);
	}

	void ContentBrowserPanel::DrawToolbar(EditorPanelContext& panelContext, EditorAssetManager& assets)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		EditorContext& context = panelContext.Context;
		if (m_ShowingScripts)
		{
			DrawScriptsToolbar(panelContext);
			return;
		}

		if (UI::IconButton("ContentBrowser.Up", Icons::CornerLeftUp, "Up one folder (Backspace)", !m_View.GetFolder().empty()))
			m_View.SetFolder(AssetBrowserView::GetParentFolder(m_View.GetFolder()));
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		DrawBreadcrumbs(panelContext);

		// New and Import at the right end, flush with the view buttons below them.
		const float right = UI::GetToolbarButtonWidth(Icons::Plus, "New") + UI::GetToolbarButtonWidth(Icons::Import, "Import") + style.ItemSpacing.x;
		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - right));
		if (UI::ToolbarButton("ContentBrowser.New", Icons::Plus, "New", "Make a folder, a material, a particle effect, an animation graph, a world or a script"))
			ImGui::OpenPopup("ContentBrowser.NewMenu");
		if (ImGui::BeginPopup("ContentBrowser.NewMenu"))
		{
			const bool folder = ImGui::MenuItem((std::string(Icons::FolderPlus) + "  Folder").c_str());
			UI::ItemProbe::Record("ContentBrowser.New.Folder");
			const bool material = ImGui::MenuItem((std::string(Icons::Palette) + "  Material").c_str());
			UI::ItemProbe::Record("ContentBrowser.New.Material");
			const bool effectMenu = ImGui::BeginMenu((std::string(Icons::Flame) + "  Particle Effect").c_str());
			UI::ItemProbe::Record("ContentBrowser.New.Effect");
			if (effectMenu)
			{
				DrawEffectMenu(panelContext, assets, "ContentBrowser.New.Effect");
				ImGui::EndMenu();
			}
			const bool graph = ImGui::MenuItem((std::string(Icons::Workflow) + "  Animation Graph").c_str());
			UI::ItemProbe::Record("ContentBrowser.New.AnimationGraph");
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				UI::Tooltip("An animation graph controller an Animator plays: nodes, state machines, parameters and bone masks, edited in the "
					"Animation Graph panel (animgraph.create)");
			const bool world = ImGui::MenuItem((std::string(Icons::Earth) + "  World").c_str());
			UI::ItemProbe::Record("ContentBrowser.New.World");
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				UI::Tooltip("A world of streamed cells and its persistent scene, opened for editing (world.create)");
			// Scripts live in the project's script directory, not among the assets: the editor's New Script dialog writes them.
			const bool canWriteScript = panelContext.Shell != nullptr;
			const bool script = ImGui::MenuItem((std::string(Icons::FileCode) + "  Script...").c_str(), nullptr, false, canWriteScript);
			UI::ItemProbe::Record("ContentBrowser.New.Script", canWriteScript);
			if (folder)
				CreateFolder(panelContext);
			if (material)
				CreateMaterial(panelContext, assets);
			if (graph)
				CreateAnimationGraph(panelContext, assets);
			if (world)
				CreateWorld(panelContext, assets);
			if (script)
				panelContext.Shell->ShowNewScriptDialog();
			ImGui::EndPopup();
		}
		ImGui::SameLine();
		if (UI::ToolbarButton("ContentBrowser.Import", Icons::Import, "Import", "Copy files or a folder into this folder and import them (or drop them onto the editor)"))
			ImGui::OpenPopup("ContentBrowser.ImportMenu");
		if (ImGui::BeginPopup("ContentBrowser.ImportMenu"))
		{
			if (ImGui::MenuItem((std::string(Icons::FileUp) + "  Files...").c_str()))
			{
				const std::vector<std::filesystem::path> files = FileDialogs::OpenFiles({});
				if (!files.empty())
					ImportFiles(context, panelContext.Commands, panelContext.Runner, files);
			}
			if (ImGui::MenuItem((std::string(Icons::FolderInput) + "  Folder...").c_str()))
			{
				if (const std::optional<std::filesystem::path> folder = FileDialogs::PickFolder())
					ImportFiles(context, panelContext.Commands, panelContext.Runner, { *folder });
			}
			ImGui::EndPopup();
		}

		// The second row: the search, the type chips, and the view's mode and size at the right end.
		if (UI::SearchField("ContentBrowser.Search", m_Search, "Search", ImGui::GetFontSize() * 12.0f, "Names below this folder that contain every word"))
			m_View.SetSearch(m_Search);
		const float sliderWidth = ImGui::GetFontSize() * 5.0f;
		const float viewWidth = ImGui::GetFrameHeight() * 2.0f + style.ItemInnerSpacing.x + (m_Mode == ViewMode::Grid ? sliderWidth + style.ItemSpacing.x : 0.0f);
		ImGui::SameLine();
		DrawFilters(viewWidth + style.ItemSpacing.x);
		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - viewWidth));
		if (m_Mode == ViewMode::Grid)
		{
			ImGui::SetNextItemWidth(sliderWidth);
			const float before = m_TileScale;
			ImGui::SliderFloat("##TileSize", &m_TileScale, c_MinTileScale, c_MaxTileScale, "");
			if (const std::optional<PropertyValue> start = UI::FieldDrag::TrackLastItem(before))
				m_TileScale = std::get<float>(*start); // The drag was cancelled
			UI::ItemProbe::Record("ContentBrowser.TileSize", true, 0, fmt::format("{:.3f}", m_TileScale));
			if (ImGui::IsItemHovered())
				UI::Tooltip("Tile size");
			ImGui::SameLine();
		}
		UI::ButtonStyle grid;
		grid.Active = m_Mode == ViewMode::Grid;
		if (UI::ToolbarButton("ContentBrowser.Grid", Icons::LayoutGrid, nullptr, "Show tiles", grid))
			m_Mode = ViewMode::Grid;
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		UI::ButtonStyle list;
		list.Active = m_Mode == ViewMode::List;
		if (UI::ToolbarButton("ContentBrowser.List", Icons::List, nullptr, "Show a list", list))
			m_Mode = ViewMode::List;
	}

	void ContentBrowserPanel::DrawScriptsToolbar(EditorPanelContext& panelContext)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		if (UI::IconButton("ContentBrowser.Up", Icons::CornerLeftUp, "Back to the assets (Backspace)"))
			ShowScripts(panelContext.Context, false);
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		ImGui::AlignTextToFramePadding();
		UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
		ImGui::TextUnformatted("Scripts");
		ImGui::PopFont();
		UI::ItemProbe::Record("ContentBrowser.Crumb0", true, 0, "Scripts");

		// New Script... and Open in IDE at the right end, where New and Import are for the assets.
		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ScriptBrowser::CalcActionsWidth()));
		m_Scripts.DrawActions(panelContext);

		// The second row: the search (the type chips and the view's mode are the assets').
		UI::SearchField("ContentBrowser.ScriptSearch", m_ScriptSearch, "Search scripts", ImGui::GetFontSize() * 12.0f,
			"Script files whose path or script classes contain every word");
	}

	void ContentBrowserPanel::DrawBreadcrumbs(EditorPanelContext& panelContext)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const std::string& folder = m_View.GetFolder();
		std::vector<std::pair<std::string, std::string>> crumbs = { { std::string(), std::string("Assets") } }; // Path, name
		for (size_t start = 0; start < folder.size();)
		{
			const size_t slash = folder.find('/', start);
			const size_t end = slash == std::string::npos ? folder.size() : slash;
			crumbs.emplace_back(folder.substr(0, end), folder.substr(start, end - start));
			start = end + 1;
		}
		for (size_t index = 0; index < crumbs.size(); index++)
		{
			if (index > 0)
			{
				ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
				ImGui::AlignTextToFramePadding();
				ImGui::TextColored(UI::GetThemeColors().TextDisabled, "%s", Icons::ChevronRight);
				ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
			}
			else
			{
				ImGui::AlignTextToFramePadding();
			}
			const std::string id = fmt::format("ContentBrowser.Crumb{}", index);
			if (index + 1 == crumbs.size())
			{
				UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
				ImGui::TextUnformatted(crumbs[index].second.c_str());
				ImGui::PopFont();
				UI::ItemProbe::Record(id);
			}
			else if (UI::LinkButton(id.c_str(), crumbs[index].second))
			{
				SetCurrentDirectory(crumbs[index].first);
			}
			AcceptDrops(panelContext, crumbs[index].first);
		}
	}

	void ContentBrowserPanel::DrawFilters(float reservedWidth)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		float labeledWidth = 0.0f;
		for (const TypeChip& chip : c_TypeChips)
			labeledWidth += UI::ChipWidth(UI::GetAssetTypeIcon(chip.Type), chip.Label) + style.ItemInnerSpacing.x;
		const bool labels = labeledWidth + reservedWidth <= ImGui::GetContentRegionAvail().x;

		std::set<AssetType> types = m_View.GetTypeFilter();
		bool changed = false;
		for (size_t index = 0; index < std::size(c_TypeChips); index++)
		{
			const TypeChip& chip = c_TypeChips[index];
			bool on = types.contains(chip.Type);
			if (index > 0)
				ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
			if (UI::ToggleChip(chip.Id, UI::GetAssetTypeIcon(chip.Type), labels ? chip.Label : nullptr, &on, chip.Tooltip))
			{
				if (on)
					types.insert(chip.Type);
				else
					types.erase(chip.Type);
				changed = true;
			}
		}
		if (changed)
			m_View.SetTypeFilter(std::move(types));
	}

	void ContentBrowserPanel::DrawFolderTree(EditorPanelContext& panelContext)
	{
		const std::vector<AssetBrowserFolderRow>& rows = m_View.GetFolderRows();
		const float indent = ImGui::GetStyle().IndentSpacing;
		if (m_ScrollTreeToFolder)
		{
			// A revealed asset's folder row comes into view.
			const auto current = std::find_if(rows.begin(), rows.end(), [this](const AssetBrowserFolderRow& row) { return row.Path == m_View.GetFolder(); });
			if (current != rows.end())
			{
				const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
				const float top = static_cast<float>(current - rows.begin()) * rowHeight;
				if (top < ImGui::GetScrollY() || top + rowHeight > ImGui::GetScrollY() + ImGui::GetWindowHeight())
					ImGui::SetScrollY(std::max(top - (ImGui::GetWindowHeight() - rowHeight) * 0.5f, 0.0f));
			}
			m_ScrollTreeToFolder = false;
		}
		std::optional<std::pair<std::string, bool>> toggle;
		std::optional<std::string> open;
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(rows.size()));
		while (clipper.Step())
		{
			for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; index++)
			{
				const AssetBrowserFolderRow& row = rows[static_cast<size_t>(index)];
				ImGui::PushID(index);
				ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_NoTreePushOnOpen;
				if (!row.HasChildren)
					flags |= ImGuiTreeNodeFlags_Leaf;
				// While the Scripts root shows, no asset folder is the one shown.
				const bool current = !m_ShowingScripts && row.Path == m_View.GetFolder();
				if (current)
					flags |= ImGuiTreeNodeFlags_Selected;
				ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent * static_cast<float>(row.Depth));
				ImGui::SetNextItemOpen(row.Expanded);
				UI::PushSelectionColors(current);
				const std::string& label = static_cast<size_t>(index) < m_FolderLabels.size() ? m_FolderLabels[static_cast<size_t>(index)] : row.Name;
				ImGui::TreeNodeEx("##Folder", flags, "%s", label.c_str());
				UI::PopSelectionColors();
				if (const std::optional<ImRect> shown = GetShownPart(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()))
					m_FolderRects.emplace_back(row.Path, ItemRect { UUID::Null(), shown->Min, shown->Max });
				if (!m_RenameFolder.empty() && row.Path == m_RenameFolder)
					m_RenameTreeRect = ItemRect { UUID::Null(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax() };
				if (ImGui::IsItemToggledOpen())
					toggle = std::make_pair(row.Path, !row.Expanded);
				else if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right))
					open = row.Path;
				// Folders below the root drag like the grid's.
				if (!row.Path.empty() && ImGui::BeginDragDropSource())
				{
					ImGui::SetDragDropPayload(c_FolderPayload, row.Path.data(), row.Path.size());
					ImGui::TextUnformatted(label.c_str());
					ImGui::EndDragDropSource();
				}
				AcceptDrops(panelContext, row.Path);
				if (ImGui::BeginPopupContextItem("FolderMenu"))
				{
					DrawFolderMenu(panelContext, row.Path, true);
					ImGui::EndPopup();
				}
				ImGui::PopID();
			}
		}
		// Applied after the rows were drawn: they rebuild the rows. A clicked folder opens and is the selection, which F2 and
		// Delete act on (the asset directory itself is neither renamed nor deleted).
		if (toggle)
			m_View.SetFolderExpanded(toggle->first, toggle->second);
		if (open)
		{
			m_View.SetFolder(*open);
			m_Selected = UUID::Null();
			m_SelectedFolder = *open;
			m_Revealed = UUID::Null();
			ShowScripts(panelContext.Context, false);
		}
	}

	void ContentBrowserPanel::DrawScriptsRoot(const EditorContext& context)
	{
		// A root of its own below the asset directory's tree: the script sources are no assets (they build into the module).
		const ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_NoTreePushOnOpen
			| (m_ShowingScripts ? ImGuiTreeNodeFlags_Selected : ImGuiTreeNodeFlags_None);
		UI::PushSelectionColors(m_ShowingScripts);
		ImGui::TreeNodeEx("##Scripts", flags, "%s  Scripts", Icons::FolderCode);
		UI::PopSelectionColors();
		UI::ItemProbe::Record("ContentBrowser.ScriptsRoot", true, 0, "Scripts");
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
			ShowScripts(context, true);
		if (UI::IsTooltipDue())
			UI::Tooltip("The project's script sources and the script classes they register");
	}

	void ContentBrowserPanel::DrawItems(EditorPanelContext& panelContext)
	{
		m_ItemsAreaMin = ImGui::GetCurrentWindow()->InnerRect.Min;
		if (m_View.GetItems().empty())
			DrawEmptyState();
		else if (m_Mode == ViewMode::Grid)
			DrawGrid(panelContext);
		else
			DrawList(panelContext);

		// The empty space of the folder: its menu, and drops into it.
		if (ImGui::BeginPopupContextWindow("ContentBrowser.Background", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
		{
			DrawBackgroundMenu(panelContext);
			ImGui::EndPopup();
		}
		// Drops between the items go into the folder shown (ImGui prefers the smallest target, so a folder's tile under the
		// mouse takes them first).
		ImGuiWindow* window = ImGui::GetCurrentWindow();
		if (ImGui::BeginDragDropTargetCustom(window->InnerRect, window->ID))
		{
			AcceptPayloads(panelContext, m_View.GetFolder());
			ImGui::EndDragDropTarget();
		}
		if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered())
		{
			m_Selected = UUID::Null();
			m_SelectedFolder.clear();
		}
	}

	void ContentBrowserPanel::DrawEmptyState()
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize()));
		const char* text = !m_View.GetSearch().empty() || !m_View.GetTypeFilter().empty() ? "Nothing matches the search or the filter"
			: "This folder is empty: drop files or folders onto the editor to import them here";
		UI::CenteredText("ContentBrowser.Empty", text, colors.TextSecondary);
	}

	void ContentBrowserPanel::DrawGrid(EditorPanelContext& panelContext)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		const std::vector<AssetBrowserItem>& items = m_View.GetItems();
		ThumbnailCache* thumbnails = panelContext.Context.GetThumbnails();
		// Tiles are as wide as the slider picked, so their names keep their room. A browser too short to show a whole tile
		// with its name (a laptop's docked panel) lowers the picture above the name to the height in view instead, down to
		// c_MinFitTileScale. A tile's item takes the spacing too. Names too long for a line get two in every tile of the folder,
		// where the browser is tall enough for that.
		const float picked = std::round(ImGui::GetFontSize() * std::clamp(m_TileScale, c_MinTileScale, c_MaxTileScale));
		const float smallest = std::round(ImGui::GetFontSize() * c_MinFitTileScale);
		const ImGuiWindow* pane = ImGui::GetCurrentWindow();
		const float paneHeight = pane->InnerRect.Max.y - (ImGui::GetCursorScreenPos().y + pane->Scroll.y);
		const float titleWidth = picked - style.ItemInnerSpacing.x * 2.0f;
		const float lineHeight = ImGui::GetTextLineHeight();
		const bool twoLines = HasLongTitle(titleWidth) && paneHeight >= smallest + lineHeight * 2.0f + style.ItemInnerSpacing.y * 2.0f + style.ItemSpacing.y;
		const float titleHeight = twoLines ? lineHeight * 2.0f : lineHeight;
		const float titleSpace = titleHeight + style.ItemInnerSpacing.y * 2.0f;
		const float inView = std::floor(paneHeight - titleSpace - style.ItemSpacing.y);
		const float pictureHeight = std::max(smallest, std::min(picked, inView));
		const ImVec2 tileSize(picked, pictureHeight + titleSpace);
		const float spacing = style.ItemSpacing.x;
		const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + spacing) / (tileSize.x + spacing)));
		const int rowCount = static_cast<int>((items.size() + static_cast<size_t>(columns) - 1) / static_cast<size_t>(columns));
		const float rowHeight = tileSize.y + style.ItemSpacing.y;

		// Once the revealed item is among the rows (it may arrive with the next rebuild, as a new material does).
		if (m_ScrollToRevealed)
		{
			if (const std::optional<size_t> index = m_View.FindItem(m_Revealed))
			{
				const float row = static_cast<float>(*index / static_cast<size_t>(columns));
				ImGui::SetScrollY(std::max(row * rowHeight - (ImGui::GetWindowHeight() - rowHeight) * 0.5f, 0.0f));
				m_ScrollToRevealed = false;
			}
		}

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ImGuiListClipper clipper;
		clipper.Begin(rowCount, rowHeight);
		while (clipper.Step())
		{
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
			{
				for (int column = 0; column < columns; column++)
				{
					const size_t index = static_cast<size_t>(row) * static_cast<size_t>(columns) + static_cast<size_t>(column);
					if (index >= items.size())
						break;
					if (column > 0)
						ImGui::SameLine(0.0f, spacing);
					const AssetBrowserItem& item = items[index];
					const bool selected = item.Kind == AssetBrowserItemKind::Folder ? item.Path == m_SelectedFolder
						: item.Handle == m_Selected || item.Handle == m_Revealed;
					const bool subAsset = item.Kind == AssetBrowserItemKind::SubAsset;
					ImGui::PushID(static_cast<int>(index));
					// An expanded model and its sub-assets lie on one band (the sub-assets' reaching back over the spacing to the tile
					// before them on the row), so the sub-assets read as part of the model whatever their thumbnails show.
					if (subAsset || (item.HasSubAssets && item.Expanded))
					{
						const ImVec2 bandMin = ImGui::GetCursorScreenPos();
						const float bandLeft = subAsset && column > 0 ? bandMin.x - spacing : bandMin.x;
						drawList->AddRectFilled(ImVec2(bandLeft, bandMin.y), ImVec2(bandMin.x + tileSize.x, bandMin.y + tileSize.y),
							UI::ToColorU32(colors.AccentMuted, 0.35f), style.FrameRounding);
					}
					UI::PushSelectionColors(selected);
					const bool activated = ImGui::Selectable("##Tile", selected, c_ItemSelectableFlags, tileSize);
					UI::PopSelectionColors();
					const ImVec2 min = ImGui::GetItemRectMin();
					const ImVec2 max = ImGui::GetItemRectMax();
					const bool hovered = ImGui::IsItemHovered();
					HandleItem(panelContext, index, activated);

					// The picture's area above the name.
					const ImVec2 squareMin(min.x + style.ItemInnerSpacing.x, min.y + style.ItemInnerSpacing.y);
					const ImVec2 squareMax(max.x - style.ItemInnerSpacing.x, max.y - titleHeight - style.ItemInnerSpacing.y * 2.0f);
					drawList->AddRectFilled(squareMin, squareMax, UI::ToColorU32(subAsset ? colors.AccentMuted : colors.Raised, subAsset ? 0.55f : 1.0f), style.FrameRounding);
					// The asset's thumbnail once it is ready (asked for while the tile is on screen), else its type's icon.
					nvrhi::ITexture* thumbnail = item.Kind != AssetBrowserItemKind::Folder && thumbnails ? thumbnails->Request(item.Handle) : nullptr;
					if (thumbnail)
					{
						const nvrhi::TextureDesc& desc = thumbnail->getDesc();
						const float side = std::min(squareMax.x - squareMin.x, squareMax.y - squareMin.y);
						const float scale = side / static_cast<float>(std::max(desc.width, desc.height));
						const ImVec2 size(std::round(static_cast<float>(desc.width) * scale), std::round(static_cast<float>(desc.height) * scale));
						const ImVec2 imageMin(std::round((squareMin.x + squareMax.x - size.x) * 0.5f), std::round((squareMin.y + squareMax.y - size.y) * 0.5f));
						// Display colors, drawn as they are (ImGuiTextureDisplay::Direct).
						drawList->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(thumbnail)), imageMin, ImVec2(imageMin.x + size.x, imageMin.y + size.y));
					}
					else
					{
						// The type's icon, as large as the area allows (fonts render at any size).
						const ImVec4 iconColor = !item.ImportError.empty() ? colors.Error : item.Kind == AssetBrowserItemKind::Folder ? colors.Accent : colors.TextSecondary;
						const float side = std::min(squareMax.x - squareMin.x, squareMax.y - squareMin.y);
						UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Display);
						ImFont* font = ImGui::GetFont();
						const float iconFontSize = std::max(ImGui::GetFontSize(), std::round(side * c_TileIconScale));
						// A prefab without a picture shows what it is, as the Hierarchy does: a player, a menu, music.
						const char* prefabIcon = item.Kind != AssetBrowserItemKind::Folder && thumbnails ? thumbnails->GetIcon(item.Handle) : nullptr;
						const char* icon = prefabIcon ? prefabIcon : m_Labels[index].Icon.c_str();
						const ImVec2 iconSize = font->CalcTextSizeA(iconFontSize, FLT_MAX, 0.0f, icon);
						drawList->AddText(font, iconFontSize, ImVec2(std::round((squareMin.x + squareMax.x - iconSize.x) * 0.5f), std::round((squareMin.y + squareMax.y - iconSize.y) * 0.5f)),
							UI::ToColorU32(iconColor, item.Importing ? 0.45f : 1.0f), icon);
						ImGui::PopFont();
					}
					// A sub-asset's type in the picture's corner: a mesh, a material or a texture of the model.
					if (subAsset)
					{
						const char* icon = m_Labels[index].Icon.c_str();
						const ImVec2 iconSize = ImGui::CalcTextSize(icon);
						const ImVec2 badgeMin(squareMin.x + style.ItemInnerSpacing.x * 0.5f, squareMin.y + style.ItemInnerSpacing.y * 0.5f);
						const ImVec2 badgeMax(badgeMin.x + iconSize.x + style.FramePadding.y * 2.0f, badgeMin.y + iconSize.y + style.FramePadding.y * 2.0f);
						drawList->AddRectFilled(badgeMin, badgeMax, UI::ToColorU32(colors.Overlay), style.FrameRounding);
						drawList->AddText(ImVec2(badgeMin.x + style.FramePadding.y, badgeMin.y + style.FramePadding.y), UI::ToColorU32(colors.Accent), icon);
					}

					// Badges: importing, a failed import, warnings; the model's expander.
					const float badge = ImGui::GetFontSize();
					const ImVec2 badgePosition(squareMax.x - badge - style.ItemInnerSpacing.x * 0.5f, squareMin.y + style.ItemInnerSpacing.y * 0.5f);
					if (item.Importing)
						drawList->AddText(badgePosition, UI::ToColorU32(colors.Info), Icons::Hourglass);
					else if (!item.ImportError.empty())
						drawList->AddText(badgePosition, UI::ToColorU32(colors.Error), Icons::CircleAlert);
					else if (item.WarningCount > 0)
						drawList->AddText(badgePosition, UI::ToColorU32(colors.Warning), Icons::TriangleAlert);
					if (item.HasSubAssets)
					{
						// An expander drawn in the tile (no item of its own, which would break the row's layout): a click on it
						// shows or hides the model's sub-assets.
						const ImVec2 expanderMin(squareMax.x - ImGui::GetFrameHeight(), squareMax.y - ImGui::GetFrameHeight());
						const bool overExpander = hovered && ImGui::IsMouseHoveringRect(expanderMin, squareMax);
						drawList->AddRectFilled(expanderMin, squareMax, UI::ToColorU32(overExpander ? colors.AccentMuted : colors.Control), style.FrameRounding);
						const char* arrow = item.Expanded ? Icons::ChevronLeft : Icons::ChevronRight;
						const ImVec2 arrowSize = ImGui::CalcTextSize(arrow);
						drawList->AddText(ImVec2((expanderMin.x + squareMax.x - arrowSize.x) * 0.5f, (expanderMin.y + squareMax.y - arrowSize.y) * 0.5f),
							UI::ToColorU32(colors.Text), arrow);
						if (overExpander && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
							m_View.SetAssetExpanded(item.Handle, !item.Expanded);
					}

					// The title under the picture, both its ends in the tile's width: the clips of a character differ at the end
					// ("Walking_A_Left", "Walking_A_Right").
					const std::string_view title = GetTileTitle(index, titleWidth, twoLines);
					const size_t lineEnd = std::min(title.find('\n'), title.size());
					float lineY = max.y - titleHeight - style.ItemInnerSpacing.y;
					for (const std::string_view line : { title.substr(0, lineEnd), title.substr(std::min(lineEnd + 1, title.size())) })
					{
						if (line.empty())
							continue;
						const char* end = line.data() + line.size();
						const float lineWidth = ImGui::CalcTextSize(line.data(), end).x;
						drawList->AddText(ImVec2(min.x + (tileSize.x - lineWidth) * 0.5f, lineY), UI::ToColorU32(!item.ImportError.empty() ? colors.Error : colors.Text),
							line.data(), end);
						lineY += lineHeight;
					}

					const std::optional<ImRect> shown = GetShownPart(min, max);
					if (item.Kind == AssetBrowserItemKind::Folder && shown)
						m_FolderRects.emplace_back(item.Path, ItemRect { UUID::Null(), shown->Min, shown->Max });
					else
						m_ItemRects.push_back({ item.Handle, min, max });
					if (IsRenaming(item))
						m_RenameTileRect = ItemRect { item.Handle, min, max };
					ImGui::PopID();
				}
			}
		}
		clipper.End();
	}

	void ContentBrowserPanel::DrawList(EditorPanelContext& panelContext)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const std::vector<AssetBrowserItem>& items = m_View.GetItems();
		const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
		if (m_ScrollToRevealed)
		{
			if (const std::optional<size_t> index = m_View.FindItem(m_Revealed))
			{
				ImGui::SetScrollY(std::max(static_cast<float>(*index) * rowHeight - (ImGui::GetWindowHeight() - rowHeight) * 0.5f, 0.0f));
				m_ScrollToRevealed = false;
			}
		}
		const float typeColumn = ImGui::GetFontSize() * 8.0f;
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(items.size()), rowHeight);
		while (clipper.Step())
		{
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
			{
				const size_t index = static_cast<size_t>(row);
				const AssetBrowserItem& item = items[index];
				const bool selected = item.Kind == AssetBrowserItemKind::Folder ? item.Path == m_SelectedFolder
					: item.Handle == m_Selected || item.Handle == m_Revealed;
				ImGui::PushID(row);
				const float rowRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
				ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetStyle().IndentSpacing * static_cast<float>(item.Depth));
				if (!item.ImportError.empty())
					ImGui::PushStyleColor(ImGuiCol_Text, colors.Error);
				UI::PushSelectionColors(selected);
				const bool activated = ImGui::Selectable(m_Labels[index].ListName.c_str(), selected, c_ItemSelectableFlags | ImGuiSelectableFlags_AllowOverlap);
				UI::PopSelectionColors();
				if (!item.ImportError.empty())
					ImGui::PopStyleColor();
				const ImVec2 min = ImGui::GetItemRectMin();
				const ImVec2 max = ImGui::GetItemRectMax();
				HandleItem(panelContext, index, activated);
				// The type at the right, and what the import is doing.
				ImGui::SameLine(std::max(rowRight - typeColumn, ImGui::GetCursorPosX()));
				const char* state = item.Importing ? "Importing..." : m_Labels[index].TypeName.c_str();
				ImGui::TextColored(item.Importing ? colors.Info : colors.TextSecondary, "%s", state);
				if (item.HasSubAssets)
				{
					ImGui::SameLine();
					if (UI::IconButton("Expand", item.Expanded ? Icons::ChevronDown : Icons::ChevronRight,
						item.Expanded ? "Hide what it brings" : "Show what it brings (meshes, materials, textures, animations)"))
						m_View.SetAssetExpanded(item.Handle, !item.Expanded);
				}
				const std::optional<ImRect> shown = GetShownPart(min, max);
				if (item.Kind == AssetBrowserItemKind::Folder && shown)
					m_FolderRects.emplace_back(item.Path, ItemRect { UUID::Null(), shown->Min, shown->Max });
				else
					m_ItemRects.push_back({ item.Handle, min, max });
				if (IsRenaming(item))
					m_RenameTileRect = ItemRect { item.Handle, min, max };
				ImGui::PopID();
			}
		}
		clipper.End();
	}

	void ContentBrowserPanel::HandleItem(EditorPanelContext& panelContext, size_t index, bool activated)
	{
		EditorContext& context = panelContext.Context;
		const AssetBrowserItem& item = m_View.GetItems()[index];
		const ItemLabels& labels = m_Labels[index];
		// The item's selectable was pressed, moved onto with the keyboard's arrows, or activated with Space (it selects on
		// all three, c_ItemSelectableFlags), or right-clicked for its menu. A press of the left button may start a drag: the
		// asset shows in the Asset tab once it is released without one (Select).
		if (activated || ImGui::IsItemClicked(ImGuiMouseButton_Right))
			Select(context, item, activated && ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left));
		// ImGui counts two presses on one spot within the double-click time as a double click, also when the first dragged the
		// item away: placing a prefab twice in quick succession is two drags, never an open (which would enter prefab edit mode).
		if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !m_LastPressDragged)
			Open(panelContext, item);

		if (ImGui::BeginDragDropSource())
		{
			m_LastPressDragged = true;
			if (item.Kind == AssetBrowserItemKind::Folder)
			{
				ImGui::SetDragDropPayload(c_FolderPayload, item.Path.data(), item.Path.size());
				ImGui::TextUnformatted(labels.ListName.c_str());
			}
			else
			{
				SetAssetPayload(item.Handle, labels.ListName);
			}
			ImGui::EndDragDropSource();
		}
		if (item.Kind == AssetBrowserItemKind::Folder)
			AcceptDrops(panelContext, item.Path);

		if (UI::IsTooltipDue())
		{
			std::string tooltip = item.Kind == AssetBrowserItemKind::Folder ? item.Path : fmt::format("{}\n{}", item.Path, labels.TypeTooltip);
			if (item.Kind == AssetBrowserItemKind::SubAsset)
				tooltip = fmt::format("{} ({})\nimported with {}", item.Name, labels.TypeName, item.Path);
			if (item.Importing)
				tooltip += "\nImporting...";
			if (!item.ImportError.empty())
				tooltip += fmt::format("\nImport failed: {}", item.ImportError);
			else if (item.WarningCount > 0)
				tooltip += fmt::format("\n{} import {} (the Asset tab lists them)", item.WarningCount, item.WarningCount == 1 ? "warning" : "warnings");
			UI::Tooltip(tooltip);
		}

		if (ImGui::BeginPopupContextItem("ItemMenu"))
		{
			if (item.Kind == AssetBrowserItemKind::Folder)
				DrawFolderMenu(panelContext, item.Path);
			else
				DrawItemMenu(panelContext, item, labels);
			ImGui::EndPopup();
		}
	}

	void ContentBrowserPanel::DrawItemMenu(EditorPanelContext& panelContext, const AssetBrowserItem& item, const ItemLabels& labels)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		const nlohmann::json asset = UUIDToJson(item.Handle);
		if (item.Type == AssetType::Scene && ImGui::MenuItem("Open"))
			Open(panelContext, item);
		// Resting on what lies under the view's pivot, like the Create menu's entities.
		if (item.Type == AssetType::Prefab && item.Kind == AssetBrowserItemKind::Asset && panelContext.Shell)
		{
			const bool editable = !context.IsPlaying() && !context.IsSceneLoading() && context.GetEditedPrefab() != item.Handle;
			const bool edit = ImGui::MenuItem("Edit Prefab", nullptr, false, editable);
			UI::ItemProbe::Record("ContentBrowser.Menu.EditPrefab", editable);
			if (edit)
				panelContext.Shell->EditPrefab(item.Handle);
		}
		// The prefab edited cannot hold instances (prefabs do not nest yet).
		if (item.Type == AssetType::Prefab || item.Type == AssetType::Model)
		{
			const bool placeable = labels.Unplaceable.empty() && !context.IsEditingPrefab();
			const bool added = ImGui::MenuItem("Add to Scene", nullptr, false, placeable);
			UI::ItemProbe::Record("ContentBrowser.Menu.AddToScene", placeable, 0, labels.Unplaceable);
			if (!placeable && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
				UI::Tooltip(!labels.Unplaceable.empty() ? labels.Unplaceable.c_str() : "Prefabs do not nest yet: the prefab edited cannot hold an instance. Go back to the scene (Back in the Hierarchy) to add it there");
			if (added)
				EditorActions::InstantiatePrefab(context, commands, item.Handle);
		}
		if (ImGui::MenuItem("Show in Asset Tab"))
		{
			m_InspectedFromHere = item.Handle;
			context.SetInspectedAsset(item.Handle);
		}
		if (ImGui::MenuItem("Copy Path"))
			ImGui::SetClipboardText(item.Path.c_str());
		if (panelContext.Shell && context.GetAssetManager() && (item.Type == AssetType::Model || item.Type == AssetType::AnimationClip))
		{
			if (const AssetHandle model = BlenderActions::FindModel(*context.GetAssetManager(), item.Handle); model.IsValid())
			{
				ImGui::Separator();
				if (item.Type == AssetType::Model)
					BlenderActions::DrawModelItems(context, *panelContext.Shell, model, "ContentBrowser.Menu");
				else
				{
					BlenderActions::DrawClipItems(context, *panelContext.Shell, item.Handle, "ContentBrowser.Menu");
					ImGui::Separator();
					BlenderActions::DrawClipFileItems(context, *panelContext.Shell, item.Handle, "ContentBrowser.Menu");
				}
			}
		}
		if (item.Kind == AssetBrowserItemKind::SubAsset)
			return;
		ImGui::Separator();
		if (ImGui::MenuItem("Rename", KeymapInput::GetShortcutText(KeymapActions::c_BrowserRename)))
			BeginRename(item);
		// Imports run in the background: the command answers frames later.
		if (EditorAssetManager* assets = context.GetAssetManager(); assets && assets->GetImporter(item.Handle) && !assets->GetImporter(item.Handle)->StoresSourceDirectly()
			&& ImGui::MenuItem("Reimport"))
		{
			panelContext.Runner.Run(context, commands, "asset.reimport", { { "asset", asset } }, [](const EditorCommandResult& result)
			{
				if (!result.Success)
					ST_ERROR("Reimport: {}", result.Error);
			}, CommandOrigin { CommandSource::UI });
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Delete...", KeymapInput::GetShortcutText(KeymapActions::c_BrowserDelete)))
			m_DeleteDialog.OpenForAsset(context, item.Handle);
	}

	void ContentBrowserPanel::DrawFolderMenu(EditorPanelContext& panelContext, const std::string& folder, bool inTree)
	{
		if (ImGui::MenuItem("Open"))
		{
			m_View.SetFolder(folder);
			m_View.ExpandTo(folder);
		}
		if (folder.empty())
			return;
		ImGui::Separator();
		const bool rename = ImGui::MenuItem("Rename", KeymapInput::GetShortcutText(KeymapActions::c_BrowserRename));
		UI::ItemProbe::Record("ContentBrowser.FolderMenu.Rename");
		if (rename)
		{
			AssetBrowserItem item;
			item.Kind = AssetBrowserItemKind::Folder;
			item.Name = AssetBrowserView::GetFileName(folder);
			item.Path = folder;
			BeginRename(item, inTree);
		}
		if (ImGui::MenuItem("Copy Path"))
			ImGui::SetClipboardText(folder.c_str());
		ImGui::Separator();
		if (ImGui::MenuItem("Delete Folder...", KeymapInput::GetShortcutText(KeymapActions::c_BrowserDelete)))
			m_DeleteDialog.OpenForFolder(panelContext.Context, folder);
	}

	void ContentBrowserPanel::DrawBackgroundMenu(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const bool newFolder = ImGui::MenuItem((std::string(Icons::FolderPlus) + "  New Folder").c_str());
		UI::ItemProbe::Record("ContentBrowser.Background.Folder");
		if (newFolder)
			CreateFolder(panelContext);
		const bool newMaterial = ImGui::MenuItem((std::string(Icons::Palette) + "  New Material").c_str());
		UI::ItemProbe::Record("ContentBrowser.Background.Material");
		if (newMaterial)
		{
			if (EditorAssetManager* assets = context.GetAssetManager())
				CreateMaterial(panelContext, *assets);
		}
		if (EditorAssetManager* assets = context.GetAssetManager(); assets && ImGui::BeginMenu((std::string(Icons::Flame) + "  New Particle Effect").c_str()))
		{
			DrawEffectMenu(panelContext, *assets, "ContentBrowser.Background.Effect");
			ImGui::EndMenu();
		}
		if (ImGui::MenuItem((std::string(Icons::Workflow) + "  New Animation Graph").c_str()))
		{
			if (EditorAssetManager* assets = context.GetAssetManager())
				CreateAnimationGraph(panelContext, *assets);
		}
		if (ImGui::MenuItem((std::string(Icons::Earth) + "  New World").c_str()))
		{
			if (EditorAssetManager* assets = context.GetAssetManager())
				CreateWorld(panelContext, *assets);
		}
		if (ImGui::MenuItem((std::string(Icons::FileCode) + "  New Script...").c_str(), nullptr, false, panelContext.Shell != nullptr))
			panelContext.Shell->ShowNewScriptDialog();
		ImGui::Separator();
		if (ImGui::MenuItem((std::string(Icons::FileUp) + "  Import Files...").c_str()))
		{
			const std::vector<std::filesystem::path> files = FileDialogs::OpenFiles({});
			if (!files.empty())
				ImportFiles(context, panelContext.Commands, panelContext.Runner, files);
		}
		if (ImGui::MenuItem((std::string(Icons::FolderInput) + "  Import Folder...").c_str()))
		{
			if (const std::optional<std::filesystem::path> folder = FileDialogs::PickFolder())
				ImportFiles(context, panelContext.Commands, panelContext.Runner, { *folder });
		}
	}

	void ContentBrowserPanel::HandleShortcuts(EditorPanelContext& panelContext)
	{
		// Only while the browser has the keyboard focus and no text field takes the keys.
		if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
			return;
		// The script sources are no assets: Delete, F2 and Enter act on the asset selection, which does not show.
		if (m_ShowingScripts)
		{
			if (KeymapInput::IsPressed(KeymapActions::c_BrowserParentFolder, KeymapInput::Route::Direct, true))
				ShowScripts(panelContext.Context, false);
			return;
		}
		const AssetBrowserItem* selected = nullptr;
		for (const AssetBrowserItem& item : m_View.GetItems())
		{
			if ((item.Kind == AssetBrowserItemKind::Folder && !m_SelectedFolder.empty() && item.Path == m_SelectedFolder)
				|| (item.Kind != AssetBrowserItemKind::Folder && m_Selected.IsValid() && item.Handle == m_Selected))
			{
				selected = &item;
				break;
			}
		}
		// A folder selected in the tree is the open one, not among its own items.
		AssetBrowserItem treeFolder;
		const EditorAssetManager* assets = panelContext.Context.GetAssetManager();
		if (!selected && !m_SelectedFolder.empty() && assets && assets->HasFolder(m_SelectedFolder))
		{
			treeFolder.Kind = AssetBrowserItemKind::Folder;
			treeFolder.Name = AssetBrowserView::GetFileName(m_SelectedFolder);
			treeFolder.Path = m_SelectedFolder;
			selected = &treeFolder;
		}
		if (KeymapInput::IsPressed(KeymapActions::c_BrowserParentFolder, KeymapInput::Route::Direct, true) && !m_View.GetFolder().empty())
			m_View.SetFolder(AssetBrowserView::GetParentFolder(m_View.GetFolder()));
		if (!selected)
			return;
		if (KeymapInput::IsPressed(KeymapActions::c_BrowserDelete))
		{
			if (selected->Kind == AssetBrowserItemKind::Folder)
				m_DeleteDialog.OpenForFolder(panelContext.Context, selected->Path);
			else if (selected->Kind == AssetBrowserItemKind::Asset)
				m_DeleteDialog.OpenForAsset(panelContext.Context, selected->Handle);
		}
		else if (KeymapInput::IsPressed(KeymapActions::c_BrowserRename))
		{
			BeginRename(*selected);
		}
		else if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))
		{
			const AssetBrowserItem item = *selected;
			Open(panelContext, item);
		}
	}

	std::optional<ContentBrowserPanel::ItemRect> ContentBrowserPanel::GetRenameTileRect() const
	{
		// A rename from the tree's menu stays by the tree's row, even when the folder is a tile of the listing too.
		if (m_RenameInTree && m_RenameTreeRect)
			return m_RenameTreeRect;
		return m_RenameTileRect ? m_RenameTileRect : m_RenameTreeRect;
	}

	void ContentBrowserPanel::PlaceRenamePopup() const
	{
		// ImGui opens a popup at the mouse, which is where the menu that made the item was clicked (over the Asset tab when it
		// was opened at the panel's right edge): the field goes over the item's name instead (the bottom of its tile, or its
		// row), and while the item is not in view (the folder's listing rebuilds a frame later, or it scrolled away) at the
		// top left of the items. It follows the tile while it is open, and stays inside the panel.
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 size = m_RenameSize.x > 0.0f ? m_RenameSize : ImVec2(ImGui::GetFontSize() * c_RenameFieldWidthInFontSizes
			+ style.ItemSpacing.x + UI::DialogButtonWidth("Rename") + style.WindowPadding.x * 2.0f, ImGui::GetFrameHeight() + style.WindowPadding.y * 2.0f);
		const ImRect area = ImGui::GetCurrentWindow()->InnerRect;
		ImVec2 position = m_ItemsAreaMin.value_or(area.Min);
		if (const std::optional<ItemRect> over = GetRenameTileRect())
			position = ImVec2(over->Min.x, std::max(over->Min.y, over->Max.y - size.y));
		position.x = std::max(area.Min.x, std::min(position.x, area.Max.x - size.x));
		position.y = std::max(area.Min.y, std::min(position.y, area.Max.y - size.y));
		ImGui::SetNextWindowPos(position);
	}

	void ContentBrowserPanel::DrawRenamePopup(EditorPanelContext& panelContext)
	{
		if (m_OpenRename)
		{
			ImGui::OpenPopup("ContentBrowser.Rename");
			m_OpenRename = false;
		}
		if (!ImGui::IsPopupOpen("ContentBrowser.Rename"))
			return;
		PlaceRenamePopup();
		if (!ImGui::BeginPopup("ContentBrowser.Rename"))
			return;
		m_RenameSize = ImGui::GetWindowSize();
		UI::ItemProbe::RecordRect("ContentBrowser.Rename", ImGui::GetWindowPos(), ImVec2(ImGui::GetWindowPos().x + m_RenameSize.x,
			ImGui::GetWindowPos().y + m_RenameSize.y));
		if (ImGui::IsWindowAppearing())
			ImGui::SetKeyboardFocusHere();
		ImGui::SetNextItemWidth(ImGui::GetFontSize() * c_RenameFieldWidthInFontSizes);
		const bool submitted = ImGui::InputText("##Name", &m_RenameText, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
		// Escape cancels, as in the Hierarchy's rename.
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
		{
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}
		ImGui::SameLine();
		if ((UI::DialogButton("ContentBrowser.RenameConfirm", "Rename", true, !m_RenameText.empty()) || submitted) && !m_RenameText.empty())
		{
			EditorContext& context = panelContext.Context;
			if (m_RenameAsset.IsValid())
			{
				if (const std::optional<AssetMetadata> metadata = context.GetAssetManager() ? context.GetAssetManager()->GetMetadata(m_RenameAsset) : std::nullopt)
				{
					RunEditorCommandDeferred(panelContext.Runner, context, panelContext.Commands, "asset.move", { { "asset", UUIDToJson(m_RenameAsset) },
						{ "path", JoinPath(AssetBrowserView::GetParentFolder(metadata->Path), m_RenameText) } });
				}
			}
			else if (!m_RenameFolder.empty())
			{
				const std::string destination = JoinPath(AssetBrowserView::GetParentFolder(m_RenameFolder), m_RenameText);
				if (destination != m_RenameFolder)
				{
					// The selection and the open folder follow once it moved (it waits for asset edits being saved).
					const Ref<FolderRename> rename = m_FolderRename = CreateRef<FolderRename>(FolderRename { m_RenameFolder, destination });
					panelContext.Runner.Run(context, panelContext.Commands, "asset.moveFolder", { { "path", m_RenameFolder }, { "to", destination } },
						[rename](const EditorCommandResult& result)
						{
							rename->Ended = true;
							rename->Moved = result.Success;
							if (!result.Success && result.ErrorKind != EditorCommandError::Cancelled)
								ST_ERROR("asset.moveFolder: {}", result.Error);
						}, CommandOrigin { CommandSource::UI });
					FollowFolderRename();
				}
			}
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}

}
