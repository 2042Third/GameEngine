#include "EditorLayer.h"

#include "Editor/AnimationGraphNavigation.h"
#include "Editor/Blender/BlenderBridge.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/ClipPlayback.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorInterface.h"
#include "Editor/EditorKeymapActions.h"
#include "Editor/EditorKeymapSettings.h"
#include "Editor/EditorNavMesh.h"
#include "Editor/EditorPreferences.h"
#include "Editor/ExternalEditor.h"
#include "Editor/GameExport.h"
#include "Editor/ProjectSamples.h"
#include "Editor/ProjectTemplates.h"
#include "Editor/SceneRecovery.h"
#include "Editor/SettingsFileWriter.h"
#include "Editor/ThumbnailCache.h"
#include "Editor/VFXPreview.h"
#include "Panels/ActivityPanel.h"
#include "Panels/AnimationGraphPanel.h"
#include "Panels/AssetInspectorPanel.h"
#include "Panels/ClipTimelinePanel.h"
#include "Panels/ConsolePanel.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/GameViewPanel.h"
#include "Panels/InspectorPanel.h"
#include "Panels/JointConnectMenu.h"
#include "Panels/PerformancePanel.h"
#include "Panels/ProjectSettingsPanel.h"
#include "Panels/ProblemsPanel.h"
#include "Panels/SceneHierarchyPanel.h"
#include "Panels/StreamingPanel.h"
#include "Panels/ViewportGizmoTool.h"
#include "Panels/ViewportMeasureTool.h"
#include "Panels/ViewportModalTool.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportResizeTool.h"
#include "Panels/WelcomePanel.h"
#include "UI/BindingCapture.h"
#include "UI/BlenderPage.h"
#include "UI/CollisionLayersPage.h"
#include "UI/InputActionsPage.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EntityIcons.h"
#include "UI/FieldDrag.h"
#include "UI/FileDialogs.h"
#include "UI/GraphicsQualityPage.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Notifications.h"
#include "UI/TextFormat.h"
#include "UI/Theme.h"
#include "UI/TransformToolbar.h"
#include "UI/UIInput.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JobSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Core/SettingsRegistry.h>
#include <Strata/Events/ApplicationEvent.h>
#include <Strata/Events/KeyEvent.h>
#include <Strata/Events/MouseEvent.h>
#include <Strata/Input/InputActionSet.h>
#include <Strata/Navigation/NavigationComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/ImageWriter.h>
#include <Strata/Scene/ProjectCollisionLayers.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr const char* c_EditorStatusSection = "editor";
		constexpr const char* c_UnsavedChangesModal = "Unsaved Changes";
		constexpr const char* c_SavingModal = "Saving";
		constexpr const char* c_UnwrittenSettingsModal = "Project Settings Not Written";
		constexpr const char* c_UnwrittenPreferencesModal = "Preferences Not Written";
		// Between the parts of a pill's text.
		constexpr const char* c_Separator = " \xC2\xB7 ";
		// Frames the frame pill's tooltip summarizes for what bounds them: two seconds at 60 frames per second.
		constexpr uint32_t c_FramePillBoundFrames = 120;
		// The frame pill's numbers, each right-aligned in a slot as wide as the widest it shows (UI::CalcDigitsWidth): the
		// work time up to 999.9 ms, the frame rate up to 9999 frames per second, the jobs up to 999.
		constexpr std::string_view c_FramePillMilliseconds = "000.0";
		constexpr std::string_view c_FramePillFramesPerSecond = "0000";
		constexpr std::string_view c_FramePillJobs = "000";
		// The frame pill's compact form is its first slots: the time and the rate, without the jobs.
		constexpr size_t c_FramePillCompactSlots = 5;
		// The assets pill's loaded memory without budgets (no graphics device), up to 9999.9 MB.
		constexpr std::string_view c_AssetsPillMegabytes = "0000.0";
		// The assets pill's counts, up to 9999 (a larger project's in slots as wide as its registered assets' count).
		constexpr uint64_t c_AssetsPillCount = 9999;
		// The percent of the saving and loading pills, and the seconds a script build has run (up to 999), in slots of their own.
		constexpr std::string_view c_StatusPillPercent = "000";
		constexpr std::string_view c_BuildPillSeconds = "000";
		// The client name the automation pill has room for: the longest StrataCLI gives itself, as an MCP server.
		constexpr std::string_view c_AutomationPillName = "StrataCLI mcp";

		// The default layout, as fractions of the dock space: the viewport gets over 45% of a 3840 x 2054 window at 150%.
		constexpr float c_HierarchyWidth = 0.15f;
		constexpr float c_InspectorWidth = 0.20f;
		constexpr float c_BottomHeight = 0.22f;
		// The side panels keep room for their rows: at least this many text heights wide (a Hierarchy row's name about eighteen
		// characters; an Inspector row's label and three numbers of eight characters whole, "-123.375", which a fifth of a
		// 1920 x 1080 window at 100% cuts), each at most c_MaxSideWidth of the width.
		constexpr float c_MinHierarchyFontSizes = 16.0f;
		constexpr float c_MinInspectorFontSizes = 30.0f;
		constexpr float c_MaxSideWidth = 0.3f;
		// The bottom area keeps room for a row of the Content Browser's tiles, a few Streaming rows or Clip Timeline tracks: at
		// least this many text heights tall (at 150% in a 2400 x 1350 window, 22% of the height was 13), at most
		// c_MaxBottomHeight of the height.
		constexpr float c_MinBottomFontSizes = 18.0f;
		constexpr float c_MaxBottomHeight = 0.3f;
		// The status bar's pills grow back from their compact texts once the full ones fit with this margin, in font sizes, so
		// that a frame time's digits cannot make them flicker between the two.
		constexpr float c_StatusBarMarginFontSizes = 2.0f;

		// How strongly the viewport's debug views tint the scene: enough to read the color, little enough to see the shapes.
		constexpr float c_DebugTintAlpha = 0.6f;
		// The quieter box of a placement that is a guess (nothing under the pointer).
		constexpr float c_PlacementGuessAlpha = 0.7f;
		// The wireframe view's lines: dense meshes still show the surface under their edges.
		constexpr float c_WireframeAlpha = 0.8f;
		// The NavMesh overlay's walkable surface: the fill reads on sunlit ground with the ground still showing through it; the
		// edges between polygons (the triangulation, which means nothing to the person) are faint beside the borders, which
		// show where agents cannot go.
		constexpr float c_NavMeshFillAlpha = 0.5f;
		constexpr float c_NavMeshEdgeAlpha = 0.25f;
		// Its doorways: small, so a little stronger than the surface they interrupt.
		constexpr float c_NavDoorAlpha = 0.6f;

		// editor.screenshot reads the window back in the second frame after the command at the earliest: the commands before it
		// (a panel brought to the front, a dialog opened, a selection) take effect in the first one's UI.
		constexpr uint32_t c_ScreenshotSettleFrames = 2;
		// Then in the first frame whose layout is that of the frame before (HashWindowLayout): ImGui lays out what changed (a
		// window that appeared, a docked tab, the dock space of an editor that just started) over a frame or more. At most this
		// many frames: a layout that keeps changing is taken as it is, and the result says so (settled false).
		constexpr uint32_t c_ScreenshotMaxSettleFrames = 30;
		// Frames a panel's screenshot waits for the panel to show: one brought to the front comes up within the registry's
		// focus attempts (EditorPanelRegistry::c_MaxFocusAttempts).
		constexpr uint32_t c_ScreenshotShowFrames = 6;
		// A screenshot whose readback has not answered after this long fails.
		constexpr std::chrono::seconds c_ScreenshotTimeout { 40 };

		// Where ImGui put the windows and the tabs of the tab bars shown in the frame being drawn, as a hash: equal over two
		// frames when nothing appeared, moved, resized, scrolled or was laid out again (a dock node's tab bar lays out new tabs
		// in the frame after they appeared, so an editor's first frames show their titles cut).
		uint64_t HashWindowLayout()
		{
			// Not const: ImPool's lookup is not.
			ImGuiContext& imgui = *ImGui::GetCurrentContext();
			uint64_t hash = 14695981039346656037ull; // FNV-1a
			const auto mix = [&hash](uint64_t value)
			{
				hash = (hash ^ value) * 1099511628211ull;
			};
			const auto mixFloat = [&mix](float value)
			{
				uint32_t bits = 0;
				std::memcpy(&bits, &value, sizeof(bits));
				mix(bits);
			};
			const auto mixTabBar = [&](const ImGuiTabBar& tabBar)
			{
				if (tabBar.CurrFrameVisible != imgui.FrameCount)
					return;
				mix(tabBar.ID);
				mixFloat(tabBar.ScrollingAnim);
				for (const ImGuiTabItem& tab : tabBar.Tabs)
				{
					mix(tab.ID);
					mixFloat(tab.Offset);
					mixFloat(tab.Width);
				}
			};
			for (const ImGuiWindow* window : imgui.Windows)
			{
				if (!window->Active)
					continue;
				mix(window->ID);
				mix(window->Hidden ? 1u : 0u);
				mixFloat(window->Pos.x);
				mixFloat(window->Pos.y);
				mixFloat(window->Size.x);
				mixFloat(window->Size.y);
			}
			// The tab bars BeginTabBar made, and those of the dock nodes, which each node owns apart from them.
			for (int index = 0; index < imgui.TabBars.GetMapSize(); index++)
			{
				if (const ImGuiTabBar* tabBar = imgui.TabBars.TryGetMapData(index))
					mixTabBar(*tabBar);
			}
			for (const ImGuiStoragePair& entry : imgui.DockContext.Nodes.Data)
			{
				const ImGuiDockNode* node = static_cast<const ImGuiDockNode*>(entry.val_p);
				if (node && node->TabBar)
					mixTabBar(*node->TabBar);
			}
			return hash;
		}

		EditorContextSpecification MakeContextSpecification(const EditorOptions& options)
		{
			EditorContextSpecification specification;
			specification.RecentProjectsFile = options.RecentProjectsFile;
			specification.RecentProjectsReadOnly = options.RecentProjectsReadOnly;
			specification.PreferencesFile = options.PreferencesFile;
			specification.EditorSettingsFile = options.EditorSettingsFile;
			specification.PlayerDataDirectory = options.PlayerDataDirectory;
			specification.Settings = options.Settings;
			specification.WatchAssetFiles = options.WatchFiles;
			specification.HotReloadScripts = options.WatchFiles;
			// Play mode runs on the wall clock, except in scripted runs (--frames, --commands), which count frames; and projects
			// open at once with their imports in the background, except in scripted runs, which expect every asset imported.
			specification.TimeDilation = !options.MaxFrames && options.CommandScript.empty();
			specification.Interpolation = specification.TimeDilation;
			specification.ImportInBackground = options.ImportInBackground && !options.MaxFrames && options.CommandScript.empty();
			if (options.ScriptBuild)
				specification.ScriptBuild = *options.ScriptBuild;
			specification.ToolchainEnvironment = options.ToolchainEnvironment;
			specification.Blenders = options.Blenders;
			specification.ManualDirectory = options.ManualDirectory;
			return specification;
		}

		glm::vec4 ToVec4(const ImVec4& color)
		{
			return glm::vec4(color.x, color.y, color.z, color.w);
		}

		constexpr double c_BytesPerMB = 1024.0 * 1024.0;

		std::string FormatMegabytes(uint64_t bytes)
		{
			return fmt::format("{:.1f} MB", static_cast<double>(bytes) / c_BytesPerMB);
		}

		nlohmann::json DescribeGraphicsDevice(const std::optional<GraphicsDeviceInfo>& device)
		{
			if (!device)
				return nullptr;
			return { { "name", device->AdapterName }, { "driver", device->DriverVersion }, { "api", device->API }, { "apiVersion", device->APIVersion } };
		}

	}

	EditorLayer::EditorLayer(const EditorOptions& options, Scope<EditorHost> host)
		: Layer("EditorLayer"), m_Options(options), m_Host(std::move(host)), m_Context(MakeContextSpecification(options)),
		m_Automation(m_Context, m_Commands, m_CommandRunner), m_ShowImGuiDemo(options.ShowImGuiDemo)
	{
		ST_ASSERT(m_Host, "The editor layer needs a host");
		if (!options.DefaultProjectLocation.empty())
			m_ProjectDialogs.SetDefaultLocation(options.DefaultProjectLocation);
		// The settings windows' pages of complex sections; simple sections need none (a generic page draws them) unless they
		// have a page of their own.
		m_SettingsPages.Register(ExternalEditor::c_SettingsSection, [](EditorContext& context, const SettingsSection&, SettingsWindowKind)
		{
			return CreateScope<ExternalEditorPage>(context);
		});
		m_SettingsPages.Register(Blender::c_SettingsSection, [this](EditorContext& context, const SettingsSection&, SettingsWindowKind)
		{
			return CreateScope<BlenderPage>(context, m_FilePickerAvailable);
		});
		m_SettingsPages.Register(ProjectCollisionLayers::c_SectionId, [](EditorContext&, const SettingsSection&, SettingsWindowKind)
		{
			return CreateScope<CollisionLayersPage>();
		});
		m_SettingsPages.Register(InputActionSet::c_SectionId, [](EditorContext&, const SettingsSection&, SettingsWindowKind)
		{
			return CreateScope<InputActionsPage>();
		});
		// A simple section with a page of its own: the preset with the whole keymap it chooses.
		m_SettingsPages.Register(EditorKeymapSettings::c_SettingsSection, [](EditorContext&, const SettingsSection&, SettingsWindowKind)
		{
			return CreateScope<KeymapSettingsPage>();
		});
		// A simple section with a page of its own: the presets side by side with each row's costs.
		m_SettingsPages.Register(std::string(RendererQuality::c_SectionId), [](EditorContext&, const SettingsSection& section, SettingsWindowKind)
		{
			return CreateScope<GraphicsQualityPage>(section);
		});
		RegisterBuiltinPanels();
		RegisterPanelCommands();
	}

	// editor.screenshot: what its poll and the frame that reads the window back share. The poll owns it; the readback's
	// callback fills it on the main thread.
	struct EditorLayer::ScreenshotCapture
	{
		std::string Panel;          // Empty: the whole window
		std::filesystem::path Path; // Empty: the picture is only returned
		bool Overwrite = false;
		uint32_t Frames = 0;        // Polls before it was armed
		uint32_t ShowFrames = 0;    // Frames the armed screenshot waited for its panel to show
		std::optional<uint64_t> Layout; // HashWindowLayout of the last frame it waited in
		uint32_t SettleFrames = 0;  // Frames it waited for the layout to hold still
		bool Settled = false;       // The frame read back laid out as the one before
		bool Armed = false;         // In m_ScreenshotsToRead, or read back
		std::chrono::steady_clock::time_point ArmedAt;
		bool Arrived = false;       // The readback answered: Encoded->Image, or Error
		std::string Error;
		glm::uvec4 Region { 0 };    // What was read back, in the window's pixels (x, y, width, height)
		Ref<CommandUtils::EncodedImage> Encoded = CreateRef<CommandUtils::EncodedImage>();
		bool Encoding = false;
		JobHandle EncodeJob;
		bool SaveStarted = false;
		JobHandle SaveJob;
	};

	void EditorLayer::RegisterPanelCommands()
	{
		nlohmann::json panels = nlohmann::json::array();
		for (size_t index = 0; index < m_Panels.GetCount(); index++)
		{
			if (m_Panels.GetDescriptor(index).Placement == EditorPanelPlacement::Docked)
				panels.push_back(m_Panels.GetDescriptor(index).Id);
		}
		panels.push_back("Scene");
		m_Commands.Register({ "editor.showPanel",
			"Opens a panel of the editor's window and brings it to the front, e.g. to show the person at the editor what you are looking at: "
			"Streaming (asset memory per pool against its budget, loads, uploads, the assets), Performance (where the frames go, stage by "
			"stage), Problems (the last script build's errors and warnings, the scripts' crash with where it happened), Activity (every "
			"command the person, agents and scripts ran: editor.activity), ProjectSettings (the project's settings, page by page: what "
			"project.settings lists; needs a project), AnimationGraph (the node graph of the animation graph controller the Asset tab "
			"shows: animgraph.info describes it; its windows: AnimationGraphParameters (the parameters with "
			"the editor's preview values), AnimationGraphProperties (the selected node's, state's or transition's properties), AnimationGraphValidation "
			"(what keeps the graph from compiling, each linked to its node) and AnimationBoneMasks (the bone masks' weights on a skeleton, colored "
			"on the selected animator in the Scene view)), Console, ContentBrowser, Hierarchy, Inspector, AssetInspector (the "
			"Asset tab: the inspected asset, its settings and preview), Viewport (the Scene view; \"Scene\" works too) or Game (the Game view: the "
			"game through its camera); for the ContentBrowser, scripts: true shows its Scripts root "
			"(the project's script files with their classes, as script.list lists them) and false its asset folders; for the Hierarchy, search "
			"replaces the text of its search field as if the person typed it (a name, c:Light, t:Enemy, and in a world l:Props or cell:3,-1; "
			"\"\" clears it). Changes no scene data and records no undo; fails in an editor without a window (--no-gpu or headless) and while "
			"the launcher shows (no project is open).",
			CommandUtils::ObjectSchema({ { "panel", { { "type", "string" }, { "enum", panels }, { "description", "The panel to show" } } },
				{ "scripts", CommandUtils::BoolSchema("ContentBrowser only: show its Scripts root (true) or its asset folders (false); "
					"without it, the browser shows what it showed") },
				{ "search", CommandUtils::StringSchema("Hierarchy only: the search field's new text (\"\" clears it); without it, the search stays") } },
				{ "panel" }),
			[this](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				std::string panel = arguments.GetString("panel");
				const std::optional<bool> scripts = arguments.Has("scripts") ? std::optional<bool>(arguments.GetBool("scripts", false)) : std::nullopt;
				// The Scene view keeps the id it had as the viewport.
				if (panel == "Scene")
					panel = EditorPanels::c_Viewport;
				const std::optional<std::string> search = arguments.Has("search") ? std::optional<std::string>(arguments.GetString("search", "")) : std::nullopt;
				if (!arguments.IsValid())
					return arguments.Fail();
				const EditorPanelDescriptor* descriptor = m_Panels.FindDescriptor(panel);
				if (!descriptor || descriptor->Placement != EditorPanelPlacement::Docked)
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'panel': the editor has no panel '{}'", panel));
				if (scripts && panel != EditorPanels::c_ContentBrowser)
					return EditorCommandResult::InvalidParameters("Parameter 'scripts': only the ContentBrowser has a Scripts root");
				if (search && panel != EditorPanels::c_Hierarchy)
					return EditorCommandResult::InvalidParameters("Parameter 'search': only the Hierarchy has a search field this command fills");
				if (m_Options.Headless)
					return EditorCommandResult::Fail("This editor runs without a window: it has no panels to show");
				if (IsLauncherShown())
					return EditorCommandResult::Fail("No project is open: the editor shows its launcher instead of the panels. Open or create a project first.");
				m_Panels.Focus(panel);
				nlohmann::json result = { { "panel", panel } };
				if (scripts)
				{
					if (ContentBrowserPanel* browser = m_Panels.Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser))
						browser->ShowScripts(context, *scripts);
					result["scripts"] = *scripts;
				}
				if (search)
				{
					if (SceneHierarchyPanel* hierarchy = m_Panels.Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy))
						hierarchy->SetSearch(*search);
					result["search"] = *search;
				}
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Session });

		m_Commands.Register({ "animgraph.show",
			"Shows an animation graph controller in the Animation Graph panel, as the person opens it, and brings the panel to the "
			"front: the root graph, a state's or transition's graph (graph: its id), or a state machine's states and transitions "
			"(machine: the StateMachine node's id); select selects nodes, comments, states or transitions there (\"$Result\": a "
			"graph's results) and centers the view on the first, and the Graph Properties panel shows it, its tab in front (without graph or "
			"machine, the panel goes where the first of select is). The Asset tab inspects the controller too. Use it to show the "
			"person a part of a graph, or before editor.screenshot. Changes no data and records no undo; fails for ids the "
			"controller lacks, in an editor without a window (--no-gpu or headless) and while the launcher shows. Returns "
			"{controller, graph | machine, selected}.",
			CommandUtils::ObjectSchema({ { "controller", CommandUtils::AssetSchema("The animation graph controller (version 2): handle or path") },
				{ "graph", CommandUtils::StringSchema("The flow graph to show: \"\" for the root graph, or the id of the state or transition that owns it") },
				{ "machine", CommandUtils::StringSchema("Instead of graph: the id of a StateMachine node, to show its states and transitions") },
				{ "select", { { "type", "array" }, { "items", { { "type", "string" } } }, { "description", "Ids of the items to select there "
					"(default: none)" } } } },
				{ "controller" }),
			[this](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				if (!context.GetAssetManager())
					return EditorCommandResult::Fail("No project is open (project.open or project.create)");
				CommandArguments arguments(parameters);
				const AssetHandle handle = CommandUtils::ResolveAsset(context, arguments, "controller", AssetType::AnimationController);
				const std::optional<std::string> graph = arguments.Has("graph") ? std::optional<std::string>(arguments.GetString("graph", "")) : std::nullopt;
				const std::optional<std::string> machine = arguments.Has("machine") ? std::optional<std::string>(arguments.GetString("machine", "")) : std::nullopt;
				if (!arguments.IsValid())
					return arguments.Fail();
				std::vector<std::string> select;
				if (const auto list = parameters.find("select"); list != parameters.end())
				{
					if (!list->is_array())
						return EditorCommandResult::InvalidParameters("Parameter 'select' must be an array of ids");
					for (const nlohmann::json& id : *list)
					{
						if (!id.is_string())
							return EditorCommandResult::InvalidParameters("Parameter 'select' must hold ids (strings)");
						select.push_back(id.get<std::string>());
					}
				}
				Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(handle);
				if (!controller)
					return EditorCommandResult::Fail(fmt::format("Loading the controller failed: {}", context.GetAssetManager()->GetAssetError(handle)));
				if (!controller->IsGraph())
					return EditorCommandResult::InvalidParameters("The controller is a state machine of version 1, not an animation graph: the Asset tab shows it");
				std::string error;
				const std::optional<AnimationGraphNavigation::Location> location = AnimationGraphNavigation::ResolveView(*controller->GetGraphData(), graph, machine,
					select, error);
				if (!location)
					return EditorCommandResult::InvalidParameters(error);
				if (m_Options.Headless)
					return EditorCommandResult::Fail("This editor runs without a window: it has no panels to show");
				if (IsLauncherShown())
					return EditorCommandResult::Fail("No project is open: the editor shows its launcher instead of the panels. Open or create a project first.");
				if (!ShowGraphLocation(handle, *location, select))
					return EditorCommandResult::Fail("The controller cannot be inspected now");
				nlohmann::json result = { { "controller", UUIDToJson(handle) }, { "selected", select } };
				if (location->IsStateMachine())
					result["machine"] = location->Machine;
				else
					result["graph"] = location->Graph;
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Session });

		m_Commands.Register(MayDefer({ "editor.screenshot",
			"Takes a picture of the editor's window as the person sees it, UI and all, or of one of its panels (panel, named as "
			"editor.showPanel names them), and returns it as a PNG image with its width and height; path also saves it. The picture "
			"is of the first frame, from the second after the command, that lays out its windows and tabs as the frame before (at most "
			"30 frames later; settled false when the layout still changed), so the commands before it (editor.showPanel, "
			"editor.showDialog, selection.set...) show in it, and the window is read back without stalling a frame. What is still "
			"loading shows as the person sees it: wait first (editor.wait) after a start. Fails, changing nothing, for an unknown "
			"panel, a panel that is closed, hidden behind another tab (editor.showPanel brings it to the front) or asked for while the "
			"launcher shows, an existing file without overwrite, and an editor without a window (--headless, --no-gpu). Start the "
			"editor with --window-size <width>x<height> and --ui-scale 1 (StrataCLI launch takes both) for pictures that compare "
			"across machines. Returns {Image, width, height, panel, region: {x, y, width, height} (the window's pixels it shows), "
			"settled, path?}.",
			CommandUtils::ObjectSchema({
				{ "panel", { { "type", "string" }, { "enum", panels }, { "description", "Only this panel's window, its tab and contents (default: the whole window)" } } },
				{ "path", CommandUtils::StringSchema("Also save the PNG to this .png file: relative to the project directory (needs an open project) or "
					"absolute; folders are created, network and device paths are refused") },
				{ "overwrite", CommandUtils::BoolSchema("Replace an existing file at path (default false: an existing file is an error)") } }),
			[this](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				std::string panel = arguments.GetString("panel", "");
				const std::string path = arguments.GetString("path", "");
				const bool overwrite = arguments.GetBool("overwrite", false);
				if (!arguments.IsValid())
					return arguments.Fail();
				// The Scene view keeps the id it had as the viewport.
				if (panel == "Scene")
					panel = EditorPanels::c_Viewport;
				if (arguments.Has("panel"))
				{
					const EditorPanelDescriptor* descriptor = m_Panels.FindDescriptor(panel);
					if (!descriptor || descriptor->Placement != EditorPanelPlacement::Docked)
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'panel': the editor has no panel '{}'", panel));
				}
				auto capture = std::make_shared<ScreenshotCapture>();
				capture->Panel = panel;
				capture->Overwrite = overwrite;
				if (arguments.Has("path"))
				{
					std::string error;
					std::optional<std::filesystem::path> resolved = CommandUtils::ResolveOutputPath(context, path, ".png", overwrite, &error);
					if (!resolved)
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'path': {}", error));
					capture->Path = std::move(*resolved);
				}
				if (m_Options.Headless || !m_Host->HasWindow())
					return EditorCommandResult::Fail("This editor runs without a window (--headless or --no-gpu): there is nothing to take a picture of");
				if (!panel.empty())
				{
					if (IsLauncherShown())
						return EditorCommandResult::Fail("No project is open: the editor shows its launcher instead of its panels (take the whole window, or open a project first)");
					if (!m_Panels.IsOpen(panel))
						return EditorCommandResult::Fail(fmt::format("The panel '{}' is not open (editor.showPanel opens it)", panel));
				}
				return EditorCommandResult::Defer([this, capture](EditorContext&) { return PollScreenshot(capture); });
			}, EditorCommandKind::Query }));

		UIInput::RegisterCommand(m_Commands, [this]() -> std::optional<std::string>
		{
			if (m_Options.Headless || !m_Host->HasWindow())
				return std::string("This editor runs without a window (--headless or --no-gpu): it has no UI to give input to");
			return std::nullopt;
		});

		m_Commands.Register({ "editor.showDialog",
			"Opens a dialog of the editor's window for the person at it, e.g. to show what you are about to do or for a screenshot: export (the "
			"Export Game dialog; needs a project), newProject (New Project, with template preselected), openSample (Open Sample: where to copy "
			"the sample and what to call it, the first one by default; see project.samples), renameProject (Rename Project, as project.rename "
			"does; needs a project), recovery (Recover Unsaved Changes: the project's recovery data that "
			"scene.recoveryStatus lists, for the person to recover or discard; needs a project, and closes by itself when nothing applies), "
			"newScript (New Script: a script class for the project's script directory, as script.create writes; needs a project), "
			"preferences (Preferences: the person's preferences that preferences.get lists, at section's page; works without a project), "
			"externalEditor (Preferences at its External Editor page: the program that opens script files, as script.setExternalEditor sets), "
			"shortcuts (Help > Keyboard Shortcuts: the active keymap, as editor.shortcuts lists it) or about (About Strata). The project "
			"dialogs ask about unsaved scene changes first. Changes no scene data and records no undo; fails in an editor without a window "
			"(--no-gpu or headless). Returns {dialog} and, for openSample, the sample it offers (sample), for preferences and externalEditor "
			"the page it shows (section).",
			CommandUtils::ObjectSchema({
				{ "dialog", { { "type", "string" }, { "enum", { "export", "newProject", "openSample", "renameProject", "recovery", "newScript", "preferences",
					"externalEditor", "shortcuts", "about" } }, { "description", "The dialog to open" } } },
				{ "template", CommandUtils::StringSchema("newProject: the template to preselect (project.templates; default basic3d)") },
				{ "sample", CommandUtils::StringSchema("openSample: the sample to copy (project.samples; default: the first one)") },
				{ "section", CommandUtils::StringSchema("preferences: the preference section to show (preferences.get; default: the page shown last)") } },
				{ "dialog" }),
			[this](EditorContext& context, const nlohmann::json& parameters) -> EditorCommandResult
			{
				CommandArguments arguments(parameters);
				const std::string dialog = arguments.GetString("dialog");
				const std::string templateId = arguments.GetString("template", "");
				std::string sample = arguments.GetString("sample", "");
				std::string section = arguments.GetString("section", "");
				if (!arguments.IsValid())
					return arguments.Fail();
				if (dialog != "export" && dialog != "newProject" && dialog != "openSample" && dialog != "renameProject" && dialog != "recovery"
					&& dialog != "newScript" && dialog != "preferences" && dialog != "externalEditor" && dialog != "shortcuts" && dialog != "about")
				{
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'dialog': the editor has no dialog '{}' (export, newProject, "
						"openSample, renameProject, recovery, newScript, preferences, externalEditor, shortcuts, about)", dialog));
				}
				if (!section.empty() && dialog != "preferences")
					return EditorCommandResult::InvalidParameters("Parameter 'section': only the preferences dialog shows a section");
				if (dialog == "externalEditor")
					section = ExternalEditor::c_SettingsSection;
				if (!section.empty())
				{
					const SettingsSection* found = context.GetSettingsRegistry().Find(section);
					if (!found || found->Scope != SettingsScope::User)
					{
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'section': '{}' is no preference section (preferences.get "
							"lists them)", section));
					}
				}
				if (!templateId.empty() && !ProjectTemplates::Find(templateId))
					return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'template': unknown template '{}' (templates: {})", templateId, ProjectTemplates::ListIds()));
				if (m_Options.Headless)
					return EditorCommandResult::Fail("This editor runs without a window: it has no dialogs to show");

				if (dialog == "export")
				{
					if (!context.HasProject())
						return EditorCommandResult::Fail("No project is open: there is nothing to export (project.open or project.create first)");
					ShowExportDialog();
				}
				else if (dialog == "newProject")
				{
					ShowNewProjectDialog(templateId);
				}
				else if (dialog == "openSample")
				{
					std::string error;
					const std::optional<std::vector<ProjectSample>> samples = ProjectSamples::List(context.GetSamplesDirectory(), &error);
					if (!samples || samples->empty())
						return EditorCommandResult::Fail(samples ? std::string("No samples were installed next to the editor") : error);
					if (sample.empty())
						sample = samples->front().Id;
					else if (std::none_of(samples->begin(), samples->end(), [&sample](const ProjectSample& offered) { return offered.Id == sample; }))
						return EditorCommandResult::InvalidParameters(fmt::format("Parameter 'sample': no sample '{}' (see project.samples)", sample));
					ShowOpenSampleDialog(sample);
				}
				else if (dialog == "renameProject")
				{
					if (!context.HasProject())
						return EditorCommandResult::Fail("No project is open: there is nothing to rename (project.open or project.create first)");
					ShowRenameProjectDialog();
				}
				else if (dialog == "recovery")
				{
					if (!context.HasProject())
						return EditorCommandResult::Fail("No project is open: recovery data belongs to a project (project.open first)");
					// Read again, for what another editor left since: the dialog waits for the scan.
					context.GetRecovery().Scan();
					ShowRecoveryDialog();
				}
				else if (dialog == "newScript")
				{
					if (!context.HasProject())
						return EditorCommandResult::Fail("No project is open: scripts belong to a project (project.open or project.create first)");
					ShowNewScriptDialog();
				}
				else if (dialog == "preferences" || dialog == "externalEditor")
				{
					ShowPreferencesDialog(section);
				}
				else if (dialog == "shortcuts")
				{
					m_KeymapWindow.Open();
				}
				else
				{
					ShowAboutDialog();
				}
				nlohmann::json result = { { "dialog", dialog } };
				if (dialog == "openSample")
					result["sample"] = sample;
				if (dialog == "preferences" || dialog == "externalEditor")
					result["section"] = m_PreferencesDialog.GetSelected().empty() ? nlohmann::json(nullptr) : nlohmann::json(m_PreferencesDialog.GetSelected());
				return EditorCommandResult::Ok(std::move(result));
			}, EditorCommandKind::Session });
	}

	void EditorLayer::RegisterBuiltinPanels()
	{
		static_assert(std::string_view(EditorPanels::c_ClipTimeline) == ClipTimelinePanel::c_PanelId, "Panels open the Clip Timeline by this id");
		auto add = [this](const char* id, const char* title, const char* icon, std::function<Scope<EditorPanel>()> create,
			EditorPanelPlacement placement = EditorPanelPlacement::Docked, bool openByDefault = true)
		{
			EditorPanelDescriptor descriptor;
			descriptor.Id = id;
			descriptor.Title = title;
			descriptor.Icon = icon;
			descriptor.Placement = placement;
			descriptor.OpenByDefault = openByDefault;
			descriptor.Create = std::move(create);
			std::string error;
			if (!m_Panels.Register(std::move(descriptor), &error))
				ST_ERROR("Could not register the panel '{}': {}", id, error);
		};
		// Drawn in this order; the Content Browser comes after the Console, which shares its dock node.
		add(EditorPanels::c_Viewport, "Scene", Icons::Box, []() { return CreateScope<ViewportPanel>(); });
		add(EditorPanels::c_Game, "Game", Icons::Gamepad2, []() { return CreateScope<GameViewPanel>(); });
		add(EditorPanels::c_Hierarchy, "Hierarchy", Icons::ListTree, []() { return CreateScope<SceneHierarchyPanel>(); });
		add(EditorPanels::c_Inspector, "Inspector", Icons::SlidersHorizontal, []() { return CreateScope<InspectorPanel>(); });
		add(EditorPanels::c_AssetInspector, "Asset", Icons::FileBox, []() { return CreateScope<AssetInspectorPanel>(); });
		add(EditorPanels::c_Console, "Console", Icons::Terminal, []() { return CreateScope<ConsolePanel>(); });
		add(EditorPanels::c_Problems, "Problems", Icons::CircleAlert, []() { return CreateScope<ProblemsPanel>(); });
		add(EditorPanels::c_ContentBrowser, "Content Browser", Icons::FolderOpen, []() { return CreateScope<ContentBrowserPanel>(); });
		add(EditorPanels::c_Welcome, "Welcome", Icons::House, []() { return CreateScope<WelcomePanel>(); }, EditorPanelPlacement::Launcher);
		// Instruments, closed until the status bar's pills (or the View menu) open them.
		add(EditorPanels::c_Streaming, "Streaming", Icons::HardDrive, []() { return CreateScope<StreamingPanel>(); }, EditorPanelPlacement::Docked, false);
		add(EditorPanels::c_Performance, "Performance", Icons::ChartColumnStacked, []() { return CreateScope<PerformancePanel>(); }, EditorPanelPlacement::Docked,
			false);
		add(EditorPanels::c_Activity, "Activity", Icons::History, []() { return CreateScope<ActivityPanel>(); }, EditorPanelPlacement::Docked, false);
		// The clip setup editor, opened from the Content Browser and the Asset tab.
		add(EditorPanels::c_ClipTimeline, "Clip Timeline", Icons::Clapperboard, []() { return CreateScope<ClipTimelinePanel>(); }, EditorPanelPlacement::Docked,
			false);
		add(EditorPanels::c_ProjectSettings, "Project Settings", Icons::Settings2, [this]() { return CreateScope<ProjectSettingsPanel>(m_SettingsPages); },
			EditorPanelPlacement::Docked, false);
		// Panels name the graph by AnimationGraphPanels::c_Graph (the Asset tab's and the Content Browser's Edit Graph).
		static_assert(std::string_view(EditorPanels::c_AnimationGraph) == AnimationGraphPanels::c_Graph);
		add(EditorPanels::c_AnimationGraph, "Animation Graph", Icons::Workflow, [this]() { return CreateScope<AnimationGraphPanel>(m_AnimationGraph); },
			EditorPanelPlacement::Docked, false);
		// The graph editor's other windows, around the graph as in Esoterica's graph editor (its buttons open them).
		add(AnimationGraphPanels::c_Parameters, "Graph Parameters", Icons::SlidersHorizontal,
			[this]() { return CreateScope<AnimationGraphParametersPanel>(m_AnimationGraph); }, EditorPanelPlacement::Docked, false);
		add(AnimationGraphPanels::c_Properties, "Graph Properties", Icons::SquarePen,
			[this]() { return CreateScope<AnimationGraphPropertiesPanel>(m_AnimationGraph); }, EditorPanelPlacement::Docked, false);
		add(AnimationGraphPanels::c_Validation, "Graph Validation", Icons::CircleAlert,
			[this]() { return CreateScope<AnimationGraphValidationPanel>(m_AnimationGraph); }, EditorPanelPlacement::Docked, false);
		add(AnimationGraphPanels::c_BoneMasks, "Bone Masks", Icons::Bone, [this]() { return CreateScope<AnimationBoneMasksPanel>(m_AnimationGraph); },
			EditorPanelPlacement::Docked, false);
		add(AnimationGraphPanels::c_Debugger, "Graph Debugger", Icons::Bug, [this]() { return CreateScope<AnimationGraphDebuggerPanel>(m_AnimationGraph); },
			EditorPanelPlacement::Docked, false);
		if (ViewportPanel* viewport = m_Panels.Get<ViewportPanel>(EditorPanels::c_Viewport))
			viewport->SetAnimationGraphState(m_AnimationGraph);

		if (ContentBrowserPanel* contentBrowser = m_Panels.Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser))
		{
			contentBrowser->SetOpenSceneHandler([this](AssetHandle scene)
			{
				RequestDiscardChanges([this, scene]()
				{
					RunEditorCommandDeferred(m_CommandRunner, m_Context, m_Commands, "scene.open", { { "scene", UUIDToJson(scene) }, { "force", true } });
				});
			});
		}
		if (StreamingPanel* streaming = m_Panels.Get<StreamingPanel>(EditorPanels::c_Streaming))
		{
			streaming->SetRevealAssetHandler([this](AssetHandle asset)
			{
				ContentBrowserPanel* contentBrowser = m_Panels.Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
				if (contentBrowser && contentBrowser->RevealAsset(m_Context, asset))
					m_Panels.Focus(EditorPanels::c_ContentBrowser);
			});
		}
		if (SceneHierarchyPanel* hierarchy = m_Panels.Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy))
		{
			hierarchy->SetShowCellMapHandler([this]()
			{
				if (StreamingPanel* streaming = m_Panels.Get<StreamingPanel>(EditorPanels::c_Streaming))
				{
					streaming->RevealWorld();
					m_Panels.Focus(EditorPanels::c_Streaming);
				}
			});
		}
	}

	void EditorLayer::OnAttach()
	{
		if (!m_Options.Headless && m_Host->HasWindow())
		{
			const bool folderPicker = FileDialogs::Init();
			m_ProjectDialogs.SetFolderPickerAvailable(folderPicker);
			m_ExportDialog.SetFolderPickerAvailable(folderPicker);
			m_FilePickerAvailable = folderPicker;
		}
		if (ImGui::GetCurrentContext())
		{
			m_Panels.InstallSettingsHandler();
			m_ProjectDialogs.InstallSettingsHandler();
		}
		ThumbnailCache::SetEntityIconSource(&UI::GetEntityIcon);
		// The automation client agents connect through (the launcher shows how), when it was built next to the editor.
		if (const std::filesystem::path cli = Platform::GetExecutableDirectory() / GetExecutableFileName("StrataCLI"); FileSystem::IsRegularFile(cli))
			m_CLIExecutable = cli;
		// The selection outline carries the accent, like selected rows; the streaming view colors loading and failed assets as
		// the Streaming panel does (GetAssetStateColor), and the LOD and Mip views tell the levels of detail and the mip levels
		// textures lack apart from success to error.
		ViewportToolSettings& toolSettings = m_Context.GetViewport().GetToolSettings();
		const UI::ThemeColors& themeColors = UI::GetThemeColors();
		toolSettings.SelectionColor = ToVec4(themeColors.Accent);
		// The placement ghost: the accent where an asset lands on a surface, a quieter color where it is a guess.
		toolSettings.Placement.Hit = ToVec4(themeColors.Accent);
		toolSettings.Placement.Guess = ToVec4(UI::WithAlpha(themeColors.TextSecondary, c_PlacementGuessAlpha));
		toolSettings.Placement.Tint = ToVec4(UI::WithAlpha(themeColors.Accent, c_DebugTintAlpha));
		toolSettings.DebugColors.Pending = ToVec4(UI::WithAlpha(GetAssetStateColor(AssetState::Loading), c_DebugTintAlpha));
		toolSettings.DebugColors.Failed = ToVec4(UI::WithAlpha(GetAssetStateColor(AssetState::Failed), c_DebugTintAlpha));
		const ImVec4* lodColors[] = { &themeColors.Success, &themeColors.Info, &themeColors.Warning, &themeColors.Error };
		for (size_t level = 0; level < toolSettings.DebugColors.LOD.size(); level++)
			toolSettings.DebugColors.LOD[level] = ToVec4(UI::WithAlpha(*lodColors[level], c_DebugTintAlpha));
		for (size_t level = 0; level < toolSettings.DebugColors.Mip.size(); level++)
			toolSettings.DebugColors.Mip[level] = ToVec4(UI::WithAlpha(*lodColors[level], c_DebugTintAlpha));
		// The shadows view's ramp, from fine (success) to coarse (error) shadow texels.
		const ImVec4* shadowColors[] = { &themeColors.Success, &themeColors.Warning, &themeColors.Error };
		for (size_t step = 0; step < toolSettings.DebugColors.ShadowRatio.size(); step++)
			toolSettings.DebugColors.ShadowRatio[step] = ToVec4(*shadowColors[step]);
		// The cell bounds in the cell map's colors: loading Sulfur, loaded Ochre, unloading the secondary text.
		toolSettings.DebugColors.CellLoading = ToVec4(themeColors.Warning);
		toolSettings.DebugColors.CellLoaded = ToVec4(themeColors.Accent);
		toolSettings.DebugColors.CellUnloading = ToVec4(themeColors.TextSecondary);
		// The walkable surface in the information color: a translucent fill, fainter edges between polygons, solid borders.
		toolSettings.DebugColors.NavMeshFill = ToVec4(UI::WithAlpha(themeColors.Info, c_NavMeshFillAlpha));
		toolSettings.DebugColors.NavMeshEdge = ToVec4(UI::WithAlpha(themeColors.Info, c_NavMeshEdgeAlpha));
		toolSettings.DebugColors.NavMeshBorder = ToVec4(themeColors.Info);
		// Doorways that are shut in the error color, open in the success color.
		toolSettings.DebugColors.NavDoorShut = ToVec4(UI::WithAlpha(themeColors.Error, c_NavDoorAlpha));
		toolSettings.DebugColors.NavDoorOpen = ToVec4(UI::WithAlpha(themeColors.Success, c_NavDoorAlpha));
		// The agents' paths in Sulfur, which stands out of the Azurite surface they run on.
		toolSettings.DebugColors.NavAgentPath = ToVec4(themeColors.Warning);
		// The luminance bands ramp evenly from the chrome's dark through Azurite, Malachite and Sulfur to the text's light; the
		// albedo marks are Azurite (too dark) and Cinnabar (too bright), over the disabled text's gray where nothing is drawn.
		const ImVec4* rampColors[] = { &themeColors.Chrome, &themeColors.Info, &themeColors.Success, &themeColors.Warning, &themeColors.Text };
		LightingViewColors& lightingColors = toolSettings.DebugColors.Lighting;
		const size_t bands = lightingColors.Luminance.size();
		for (size_t band = 0; band < bands; band++)
		{
			const float position = static_cast<float>(band) / static_cast<float>(bands - 1) * static_cast<float>(std::size(rampColors) - 1);
			const size_t segment = std::min(static_cast<size_t>(position), std::size(rampColors) - 2);
			const float blend = position - static_cast<float>(segment);
			lightingColors.Luminance[band] = glm::vec4(glm::mix(glm::vec3(ToVec4(*rampColors[segment])), glm::vec3(ToVec4(*rampColors[segment + 1])), blend), 1.0f);
		}
		lightingColors.AlbedoLow = ToVec4(themeColors.Info);
		lightingColors.AlbedoHigh = ToVec4(themeColors.Error);
		// The wireframe in the text's light over the image; the culled boxes warn (too small) and err (hidden), as the LOD view's
		// highest levels do.
		toolSettings.DebugColors.Wireframe = ToVec4(UI::WithAlpha(themeColors.Text, c_WireframeAlpha));
		toolSettings.DebugColors.Culled = { ToVec4(themeColors.Warning), ToVec4(themeColors.Error) };
		lightingColors.Background = ToVec4(themeColors.TextDisabled);
		lightingColors.TwoSided = ToVec4(themeColors.Error);
		// Startup counts as activity: the layout settles at the full rate.
		m_LastInputTime = m_Host->GetTime();

		if (!m_Options.ProjectPath.empty())
		{
			// A window shows the start scene's load (the viewport's load card) while frames go on; otherwise the editor starts
			// with the scene open.
			std::string error;
			const bool opened = m_Options.OpenStartSceneInBackground ? m_Context.BeginOpenProject(m_Options.ProjectPath, &error)
				: m_Context.OpenProject(m_Options.ProjectPath, &error);
			if (!opened)
				ReportError(fmt::format("Could not open the project '{}': {}", FileSystem::ToUTF8(m_Options.ProjectPath), error));
		}

		m_Context.SetStatusProvider(c_EditorStatusSection, [this]()
		{
			nlohmann::json window = nullptr;
			if (m_Host->HasWindow())
			{
				const glm::uvec2 size = m_Host->GetWindowSize();
				window = { { "width", size.x }, { "height", size.y }, { "focused", m_Host->IsWindowFocused() } };
			}
			return nlohmann::json {
				{ "window", window },
				{ "headless", m_Options.Headless },
				{ "graphicsDevice", m_Host->HasGraphicsDevice() },
				{ "frame", m_Host->GetFrameCount() },
				{ "maxFrames", m_Options.MaxFrames ? nlohmann::json(*m_Options.MaxFrames) : nlohmann::json(nullptr) },
				{ "uiScale", m_Host->GetUIScale() },
				{ "launcher", IsLauncherShown() },
				{ "startupSeconds", m_StartupSeconds ? nlohmann::json(*m_StartupSeconds) : nlohmann::json(nullptr) },
				{ "gpu", DescribeGraphicsDevice(m_Host->GetGraphicsDeviceInfo()) },
				{ "frameRate", {
					{ "average", GetAverageFrameRate() },
					{ "frameMilliseconds", m_FrameStats.WorkMilliseconds },
					{ "cap", m_Host->GetMaxFrameRate() },
					{ "idle", m_Idle },
					{ "throttling", IsThrottlingEnabled() },
					// The preferences, also while throttling is off (throttling says whether they apply).
					{ "idleAfterSeconds", m_FrameRatePolicy.IdleAfterSeconds },
					{ "idleFrameRate", m_FrameRatePolicy.IdleFrameRate },
					{ "unfocusedIdleFrameRate", m_FrameRatePolicy.UnfocusedIdleFrameRate },
					{ "activeFrameRate", m_FrameRatePolicy.ActiveFrameRate } } } };
		}, [this]() { return nlohmann::json { { "launcher", IsLauncherShown() } }; });
		if (m_Options.EnableAutomation)
			StartAutomation();
		else if (m_Options.Headless && !m_Options.MaxFrames && !m_Options.QuitAfterCommands)
			ST_WARN("Running headless without automation or --frames: the editor runs until it is stopped with a signal (Ctrl+C)");

		if (!m_Options.CommandScript.empty())
		{
			std::string error;
			m_CommandScript = EditorCommandScript::Load(m_Options.CommandScript, &error);
			if (m_CommandScript)
			{
				// Commands that finish at once run before the first frame.
				UpdateCommandScript();
			}
			else
			{
				ST_ERROR("Command script: {}", error);
				m_Host->SetExitCode(1);
				if (m_Options.QuitAfterCommands)
					m_Host->Close();
			}
		}
	}

	void EditorLayer::StartAutomation()
	{
		EditorAutomationSpecification specification;
		specification.Port = m_Options.AutomationPort;
		specification.Headless = m_Options.Headless;
		specification.IdleTimeout = m_Options.IdleTimeout;
		std::string error;
		if (m_Automation.Start(specification, &error))
			return;

		ST_ERROR("Automation is unavailable: {}", error);
		m_AutomationError = std::move(error);
		// Nothing could reach a headless editor that runs until it is told to quit.
		if (m_Options.Headless && !m_Options.MaxFrames)
		{
			ST_ERROR("A headless editor without --frames needs automation; exiting");
			m_Host->SetExitCode(1);
			m_Host->Close();
		}
	}

	void EditorLayer::UpdateCommandScript()
	{
		if (!m_CommandScript || !m_CommandScript->Update(m_CommandRunner, m_Context, m_Commands))
			return;
		// A failed script fails the process, so scripted runs (CI, automation) notice.
		if (m_CommandScript->HasFailed())
		{
			ST_ERROR("Command script finished with errors");
			m_Host->SetExitCode(1);
		}
		else
		{
			ST_INFO("Command script finished ({} commands)", m_CommandScript->GetStepCount());
		}
		m_CommandScript.reset();
		if (!m_Options.QuitAfterCommands)
			return;
		// The screenshot shows the end of the script: this frame, drawn and on screen before the editor closes (also when
		// the script finished before the first frame).
		if (!m_Options.ScreenshotPath.empty())
			TakeScreenshot(true);
		else
			m_Host->Close();
	}

	void EditorLayer::TakeScreenshot(bool closeAfter)
	{
		if (m_ScreenshotRequested)
			return;
		m_ScreenshotRequested = true;
		m_Host->RequestScreenshot([this, path = m_Options.ScreenshotPath, closeAfter](const ReadbackImage& image)
		{
			std::string error;
			if (ImageWriter::SavePNG(image, path, true, &error))
			{
				ST_INFO("Saved screenshot to {}", FileSystem::ToUTF8(path));
			}
			else
			{
				ST_ERROR("Screenshot failed: {}", error);
				m_Host->SetExitCode(1);
			}
			if (closeAfter)
				m_Host->Close();
		});
	}

	std::optional<EditorCommandResult> EditorLayer::PollScreenshot(const std::shared_ptr<ScreenshotCapture>& capture)
	{
		ScreenshotCapture& state = *capture;
		if (!state.Arrived)
		{
			if (!state.Armed)
			{
				if (++state.Frames < c_ScreenshotSettleFrames)
					return std::nullopt;
				state.Armed = true;
				state.ArmedAt = std::chrono::steady_clock::now();
				m_ScreenshotsToRead.push_back(capture);
				return std::nullopt;
			}
			if (std::chrono::steady_clock::now() - state.ArmedAt <= c_ScreenshotTimeout)
				return std::nullopt;
			std::erase(m_ScreenshotsToRead, capture);
			return EditorCommandResult::Fail(fmt::format("The window was not read back within {} seconds", c_ScreenshotTimeout.count()));
		}
		if (!state.Error.empty())
			return EditorCommandResult::Fail(state.Error);
		if (!state.Encoding)
		{
			state.Encoding = true;
			state.EncodeJob = CommandUtils::SubmitEncodePNG(state.Encoded, true);
			return std::nullopt;
		}
		if (!state.EncodeJob.IsComplete())
			return std::nullopt;
		CommandUtils::EncodedImage& encoded = *state.Encoded;
		if (!encoded.Error.empty())
			return EditorCommandResult::Fail(encoded.Error);
		if (!state.Path.empty() && !state.SaveStarted)
		{
			state.SaveStarted = true;
			state.SaveJob = CommandUtils::SubmitSavePNG(state.Encoded, state.Path, state.Overwrite);
			return std::nullopt;
		}
		if (!state.SaveJob.IsComplete())
			return std::nullopt;
		if (!encoded.SaveError.empty())
			return EditorCommandResult::Fail(encoded.SaveError);
		nlohmann::json result = {
			{ "Image", { { "MimeType", "image/png" }, { "Data", std::move(encoded.Base64) } } },
			{ "width", encoded.Image.Width },
			{ "height", encoded.Image.Height },
			{ "panel", state.Panel.empty() ? nlohmann::json(nullptr) : nlohmann::json(state.Panel) },
			{ "region", { { "x", state.Region.x }, { "y", state.Region.y }, { "width", encoded.Image.Width }, { "height", encoded.Image.Height } } },
			{ "settled", state.Settled } };
		if (!state.Path.empty())
			result["path"] = FileSystem::ToUTF8(state.Path);
		return EditorCommandResult::Ok(std::move(result));
	}

	void EditorLayer::ReadBackScreenshots()
	{
		if (m_ScreenshotsToRead.empty())
			return;
		// Panel rectangles are in ImGui's coordinates (points from the main viewport's corner); the window's pixels are
		// DisplayFramebufferScale times as many.
		const ImGuiIO& io = ImGui::GetIO();
		const ImVec2 origin = ImGui::GetMainViewport()->Pos;
		const glm::vec2 scale(io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
		const glm::vec2 pixels = glm::vec2(io.DisplaySize.x, io.DisplaySize.y) * scale;
		const uint64_t layout = HashWindowLayout();
		for (size_t index = 0; index < m_ScreenshotsToRead.size();)
		{
			const std::shared_ptr<ScreenshotCapture> capture = m_ScreenshotsToRead[index];
			glm::uvec4 region(0);
			if (!capture->Panel.empty())
			{
				const bool launcher = IsLauncherShown();
				const std::optional<EditorPanelRegistry::WindowRect> rect = launcher ? std::nullopt : m_Panels.GetShownWindowRect(capture->Panel);
				// A panel brought to the front shows a frame or more later (the registry's focus attempts).
				if (!rect && !launcher && m_Panels.IsOpen(capture->Panel) && ++capture->ShowFrames < c_ScreenshotShowFrames)
				{
					index++;
					continue;
				}
				glm::vec2 min(0.0f);
				glm::vec2 max(0.0f);
				if (rect)
				{
					min = glm::clamp(glm::floor((glm::vec2(rect->Min.x, rect->Min.y) - glm::vec2(origin.x, origin.y)) * scale), glm::vec2(0.0f), pixels);
					max = glm::clamp(glm::ceil((glm::vec2(rect->Max.x, rect->Max.y) - glm::vec2(origin.x, origin.y)) * scale), glm::vec2(0.0f), pixels);
				}
				if (!rect || max.x <= min.x || max.y <= min.y)
				{
					capture->Error = launcher ? std::string("No project is open: the editor shows its launcher instead of its panels")
						: !m_Panels.IsOpen(capture->Panel) ? fmt::format("The panel '{}' was closed before its picture was taken", capture->Panel)
						: fmt::format("The panel '{}' is open but not shown: another tab covers it (editor.showPanel brings it to the front)", capture->Panel);
					capture->Arrived = true;
					m_ScreenshotsToRead.erase(m_ScreenshotsToRead.begin() + static_cast<std::ptrdiff_t>(index));
					continue;
				}
				region = glm::uvec4(glm::uvec2(min), glm::uvec2(max - min));
			}
			// The picture is of a frame that laid out as the one before it, or of the last frame it may wait for.
			const bool still = capture->Layout == layout;
			capture->Layout = layout;
			if (!still && ++capture->SettleFrames < c_ScreenshotMaxSettleFrames)
			{
				index++;
				continue;
			}
			capture->Settled = still;
			capture->Region = region;
			m_ScreenshotsToRead.erase(m_ScreenshotsToRead.begin() + static_cast<std::ptrdiff_t>(index));
			m_Host->RequestWindowReadback(region, [capture](const ReadbackImage& image, const std::string& error)
			{
				capture->Arrived = true;
				if (image.Width == 0 || image.Height == 0)
				{
					capture->Error = fmt::format("Reading the window back failed: {}", error.empty() ? std::string("no pixels arrived") : error);
					return;
				}
				capture->Encoded->Image = image;
			});
		}
	}

	void EditorLayer::OnDetach()
	{
		// Before the project closes: completions may still look at the editor state. Automation stops afterwards, so the
		// clients of cancelled commands still get their answers.
		m_CommandRunner.CancelAll("The editor is closing");
		m_ScreenshotsToRead.clear();
		if (&KeymapInput::GetKeymap() == &m_Context.GetKeymap())
			KeymapInput::SetKeymap(nullptr);
		if (m_UIDrawn)
		{
			EditorPanelContext panelContext = MakePanelContext();
			m_Panels.OnDetach(panelContext);
		}
		m_Panels.RemoveSettingsHandler();
		m_ProjectDialogs.RemoveSettingsHandler();
		m_Automation.Stop();
		m_Context.SetStatusProvider(c_EditorStatusSection, nullptr);
		m_Context.CloseProject();
		FileDialogs::Shutdown();
	}

	void EditorLayer::OnUpdate(Timestep timestep)
	{
		// The previous frame has ended: its time is known (editor.wait reports the frames it waited for).
		if (m_Host->GetFrameCount() > 0)
			m_Context.RecordFrameTime(m_Host->GetLastFrameWorkTime() * 1000.0);

		// The first frame is on screen once the second one starts: that is when the editor has started.
		if (!m_StartupMeasured && m_Host->GetFrameCount() >= 1)
		{
			m_StartupMeasured = true;
			m_StartupSeconds = m_Host->GetProcessUptime();
			if (m_StartupSeconds)
				ST_INFO("Started in {:.2f} s", *m_StartupSeconds);
		}
		// The interface scale the person chose, given to the host whenever the preferences change (--ui-scale wins there), and
		// the frame rate policy, so that no frame reads the preferences.
		if (const uint64_t version = m_Context.GetPreferences().GetVersion(); version != m_AppliedPreferencesVersion)
		{
			m_AppliedPreferencesVersion = version;
			m_Host->SetUIScaleFactor(EditorInterface::GetScaleFactor(m_Context.GetPreferences()));
			m_FrameRatePolicy = EditorFrameRate::GetPolicy(m_Context.GetPreferences());
			// The keymap preset the person's hands know (Editor.Keymap): every chord the UI reads from now on is the preset's.
			EditorKeymapSettings::ApplyPreset(m_Context.GetPreferences(), m_Context.GetKeymap());
		}
		// The game's content scale in play mode is the display's as the editor's UI takes it (UI scaled to a physical size
		// matches the editor's UI at Automatic), without the person's interface scale: that sizes the editor, not the game.
		m_Context.GetGameWindow().SetContentScale(m_Host->GetDisplayUIScale());
		// The scene views' gizmo icons and joint markers grow with the interface.
		m_Context.GetViewport().GetToolSettings().GizmoScale = m_Host->GetUIScale();
		m_Context.Update(timestep);
		// News for someone in another program waits until they come back.
		if (!m_Host->IsWindowFocused())
			m_Context.GetNotifications().Expire(std::chrono::steady_clock::now(), false);
		// Between frames: the system's fonts for Chinese, Japanese and Korean text join the editor's once read.
		if (!m_Options.Headless)
			UI::EditorFonts::UpdateFallback();
		// The launcher returns when the next project closes.
		if (m_Context.HasProject())
			m_LauncherDismissed = false;
		m_CommandRunner.Update(m_Context);
		m_Automation.Update();
		UpdateCommandScript();
		UpdateWindowTitle();
		UpdateSteppingFrameRate();

		const double now = m_Host->GetTime();
		// An automation request was answered or is pending: an agent drives the editor.
		const uint64_t answered = m_Automation.GetCompletedRequestCount();
		if (answered != m_LastAutomationRequests || m_Automation.GetPendingRequestCount() > 0)
		{
			m_LastAutomationRequests = answered;
			m_LastAutomationTime = now;
		}
		m_FrameTimes.push_back(now);
		while (!m_FrameTimes.empty() && now - m_FrameTimes.front() > c_FrameRateWindowSeconds)
			m_FrameTimes.pop_front();
		UpdateFrameStats();
		if (!m_Options.Headless)
		{
			EditorPanelContext panelContext = MakePanelContext();
			m_Panels.OnUpdate(panelContext);
		}

		// editor.quit answered already (it checked for unsaved changes); this frame is the last one.
		if (m_Context.IsQuitRequested() && m_Host->IsRunning())
		{
			ST_INFO("Closing the editor (editor.quit)");
			// The rest of the command script will not run: a scripted run (CI, automation) must not look successful.
			if (m_CommandScript)
			{
				ST_ERROR("The command script did not finish before editor.quit ({} of {} commands done)", m_CommandScript->GetCompletedCount(),
					m_CommandScript->GetStepCount());
				m_Host->SetExitCode(1);
			}
			m_Host->Close();
		}
		// Started for a tool that has gone away (--idle-timeout): nobody is left to quit it.
		if (m_Automation.HasIdledOut() && m_Host->IsRunning())
		{
			const char* discarding = !m_Context.HasUnsavedChanges() ? ""
				: m_Context.GetRecovery().IsActive() ? " and discarding unsaved scene changes (kept as recovery data of the project)"
				: " and discarding unsaved scene changes";
			ST_WARN("No automation client for {} s (--idle-timeout): closing the editor{}", m_Options.IdleTimeout.count(), discarding);
			m_Host->Close();
		}
		const bool lastFrame = m_Options.MaxFrames && m_Host->GetFrameCount() + 1 == *m_Options.MaxFrames;
		if (lastFrame && m_CommandScript)
		{
			ST_ERROR("The command script did not finish within {} frames ({} of {} commands done)", *m_Options.MaxFrames,
				m_CommandScript->GetCompletedCount(), m_CommandScript->GetStepCount());
			m_Host->SetExitCode(1);
		}
		if (lastFrame && !m_Options.ScreenshotPath.empty())
			TakeScreenshot(false);
	}

	void EditorLayer::UpdateWindowTitle()
	{
		if (!m_Host->HasWindow())
			return;
		// The launcher has no scene to name.
		std::string title = "Strata Editor";
		if (!IsLauncherShown())
		{
			if (m_Context.HasProject())
				title += " - " + m_Context.GetProject()->GetConfig().Name;
			// Prefab edit mode names the scene waiting behind the prefab too.
			if (m_Context.IsEditingPrefab())
				title += fmt::format(" - {} > {} (prefab)", m_Context.GetParkedScene()->GetName(), m_Context.GetEditScene()->GetName());
			else
				title += " - " + m_Context.GetEditScene()->GetName();
			if (m_Context.HasUnsavedChanges())
				title += " *";
			if (m_Context.IsPlaying())
				title += fmt::format(" [{}]", SceneStateToString(m_Context.GetSceneState()));
		}
		if (title != m_WindowTitle)
		{
			m_Host->SetWindowTitle(title);
			m_WindowTitle = std::move(title);
		}
	}

	void EditorLayer::OnImGuiRender()
	{
		m_UIDrawn = true;
		// Every chord the UI reads this frame comes from this editor's keymap.
		KeymapInput::SetKeymap(&m_Context.GetKeymap());
		// An action the search ran last frame is this frame's, for the panel that reads it; one no panel took did nothing.
		if (const std::string dropped = KeymapInput::BeginFrame(); !dropped.empty())
			ReportUntakenAction(dropped);
		TrackInput();
		// Before any shortcut reads the keyboard: a binding capture the Project Settings window runs keeps it.
		BindingCapture::BeginFrame();
		// Before the panels: a drag cancelled now is gone for every drop target this frame.
		UI::CancelDragDropOnEscape();
		UI::FieldDrag::BeginFrame();
		// Once a frame, before the panels: ImGuizmo gathers whether a handle is under the mouse across every gizmo the frame
		// draws (each Scene view's, under its own ID).
		ImGuizmo::BeginFrame();
		EditorPanelContext panelContext = MakePanelContext();
		if (IsLauncherShown())
		{
			// The one shortcut that needs no project: the Manual starts with making one.
			if (!ImGui::GetTopMostPopupModal() && KeymapInput::IsPressed(KeymapActions::c_OpenManual, KeymapInput::Route::Global))
				OpenManual();
			DrawLauncher(panelContext);
		}
		else
		{
			HandleShortcuts();
			ShowSceneAfterPlay();
			const uint64_t records = m_Context.GetUndoStack().GetRecordCount();
			DrawDockspace();
			DockNewToolPanels();
			// A new inspection target brings its tab forward (the Asset tab for an asset, the Inspector for the entities),
			// leaving the keyboard focus where it is (e.g. in the Content Browser that was clicked).
			if (m_Context.GetInspectionVersion() != m_ShownInspectionVersion)
			{
				m_ShownInspectionVersion = m_Context.GetInspectionVersion();
				m_Panels.ShowTab(m_Context.GetInspectionTarget() == InspectionTarget::Asset ? EditorPanels::c_AssetInspector : EditorPanels::c_Inspector);
			}
			// A new selection brings the Inspector back from an Asset tab that shows no asset (its tab was clicked, or its asset
			// went away), so that the selection's components show, without taking the keyboard focus. An Asset tab that shows an
			// asset stays: the person is reading it.
			if (m_Context.GetSelectionVersion() != m_ShownSelectionVersion)
			{
				m_ShownSelectionVersion = m_Context.GetSelectionVersion();
				if (!m_Context.GetInspectedAsset().IsValid() && m_Panels.GetShownWindowRect(EditorPanels::c_AssetInspector))
					m_Panels.ShowTab(EditorPanels::c_Inspector);
			}
			// A play whose script build failed shows its errors.
			if (m_Context.GetProblemsPanelRequests() != m_ShownProblemsRequests)
			{
				m_ShownProblemsRequests = m_Context.GetProblemsPanelRequests();
				m_Panels.Focus(EditorPanels::c_Problems);
			}
			m_Panels.OnImGuiRender(panelContext);
			TrackFieldDragStep(records);
		}
		m_ProjectDialogs.Draw(panelContext);
		m_AboutDialog.Draw(GetEnvironment());
		m_ExportDialog.Draw(panelContext);
		m_NewScriptDialog.Draw(panelContext);
		m_NewAnimationDialog.Draw(panelContext);
		m_ClipNameDialog.Draw(panelContext);
		m_ClipDraftDialog.Draw(panelContext);
		m_UseForMovementDialog.Draw(panelContext);
		m_StartLocomotionDialog.Draw(panelContext);
		m_PreferencesDialog.Draw(panelContext, m_SettingsPages);
		m_KeymapWindow.Draw(panelContext);
		m_ActionSearch.Draw(panelContext);
		m_RecoveryDialog.Draw(panelContext);
		m_CreatePrefabDialog.Draw(m_Context, m_Commands);
		m_ArrayDialog.Draw(m_Context, m_Commands);
		// Closed with changes still on offer ("Later"): a toast says where they are.
		const bool recoveryOpen = m_RecoveryDialog.IsOpen();
		if (m_RecoveryDialogWasOpen && !recoveryOpen && RecoveryDialog::HasOffer(m_Context))
		{
			EditorNotification notification;
			notification.Title = "Unsaved changes can still be recovered";
			notification.Message = "File > Recover Unsaved Changes, until they are recovered or discarded";
			notification.ShowRecovery = true;
			m_Context.GetNotifications().Post(std::move(notification));
		}
		m_RecoveryDialogWasOpen = recoveryOpen;
		DrawUnsavedChangesModal();
		// Toasts last, over everything: at the bottom right of the Scene or Game view (their dock node), where they cover
		// neither the Inspector nor the Hierarchy; above the status bar in the window's corner without either view.
		const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
		const float statusBar = IsLauncherShown() ? 0.0f : m_StatusBarHeight;
		ImVec2 toastsMin = mainViewport->WorkPos;
		ImVec2 toastsMax(mainViewport->WorkPos.x + mainViewport->WorkSize.x, mainViewport->WorkPos.y + mainViewport->WorkSize.y - statusBar);
		std::optional<EditorPanelRegistry::WindowRect> view = m_Panels.GetShownWindowRect(EditorPanels::c_Viewport);
		if (!view)
			view = m_Panels.GetShownWindowRect(EditorPanels::c_Game);
		if (view)
		{
			toastsMin = view->Min;
			toastsMax = view->Max;
		}
		UI::DrawNotifications(m_Context.GetNotifications(), *this, EditorPanels::c_Console, EditorPanels::c_Problems, toastsMin, toastsMax);
		if (m_ShowImGuiDemo)
			ImGui::ShowDemoWindow(&m_ShowImGuiDemo);
		UpdateFrameRate();
		// Last: the picture holds everything this frame's UI drew.
		ReadBackScreenshots();
	}

	void EditorLayer::OnEvent(Event& event)
	{
		// Whatever reaches the editor (window changes, input ImGui did not take) is activity.
		m_LastInputTime = m_Host->GetTime();

		if (event.GetEventType() == EventType::WindowLostFocus)
			m_Context.GetGameWindow().OnFocusLost();

		EventDispatcher dispatcher(event);
		dispatcher.Dispatch<WindowCloseEvent>([this](WindowCloseEvent&)
		{
			// In prefab edit mode the scene parked behind the prefab counts too: RequestQuit goes back to it first, asking.
			if (!m_Context.HasUnsavedChanges() && !m_Context.HasSavesInFlight() && !m_Context.HasUnwrittenProjectSettings()
				&& !m_Context.HasUnwrittenPreferences())
			{
				return false;
			}
			// Keep running and ask first (after the saving dialog while saves write); closing happens from the dialog.
			RequestQuit([this]() { m_Host->Close(); });
			return true;
		});
		dispatcher.Dispatch<WindowFileDropEvent>([this](WindowFileDropEvent& drop)
		{
			// A project file dropped on the editor opens that project (on the launcher too).
			const std::vector<std::filesystem::path>& paths = drop.GetPaths();
			const auto project = std::find_if(paths.begin(), paths.end(), [](const std::filesystem::path& path)
			{
				return FileSystem::ToUTF8(path.extension()) == Project::c_FileExtension && FileSystem::IsRegularFile(path);
			});
			if (project != paths.end())
			{
				RequestReleaseProject([this, file = *project]() { OpenProjectFileNow(file); });
				return true;
			}
			if (!m_Context.HasProject())
			{
				ReportError("Open or create a project before importing files (a dropped .stproj file opens its project)");
				return true;
			}
			if (ContentBrowserPanel* contentBrowser = m_Panels.Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser))
				contentBrowser->ImportFiles(m_Context, m_Commands, m_CommandRunner, drop.GetPaths());
			return true;
		});
	}

	////////////////////////////////////////////////////////////////////////////////
	// Idle throttling
	////////////////////////////////////////////////////////////////////////////////

	bool EditorLayer::IsThrottlingEnabled() const
	{
		// Scripted and headless runs measure in frames: slowing them down would only make them take longer.
		return !m_Options.Headless && !m_Options.MaxFrames && m_Options.CommandScript.empty();
	}

	void EditorLayer::TrackInput()
	{
		// ImGui keeps the input events it processed this frame (mouse moves, buttons, wheel, keys, text, focus changes);
		// held buttons and keys count too, e.g. a camera fly with the mouse at rest.
		const ImGuiContext& imgui = *ImGui::GetCurrentContext();
		bool active = imgui.InputEventsTrail.Size > 0 || ImGui::IsAnyMouseDown();
		for (int key = ImGuiKey_NamedKey_BEGIN; !active && key < ImGuiKey_NamedKey_END; key++)
			active = ImGui::IsKeyDown(static_cast<ImGuiKey>(key));
		if (active)
			m_LastInputTime = m_Host->GetTime();
	}

	bool EditorLayer::IsBusy(double now, double restSeconds) const
	{
		if (now - m_LastInputTime < restSeconds || now - m_LastAutomationTime < std::max(c_AutomationActivitySeconds, restSeconds))
		{
			return true;
		}
		if (m_Panels.IsAnyAnimating())
			return true;
		// A live graph preview advances by the frame's time: at the idle rate it would play in a few frames a second.
		if (const AnimationPreview* preview = m_Context.FindAnimationPreview(); preview && preview->IsAnimating())
			return true;
		// So would a clip that plays on the scene's character.
		if (m_Context.GetClipPlayback().IsPlaying())
			return true;
		// A save in Blender passes through several steps, each a frame: at the unfocused rate it would take long to reach the game.
		if (m_Context.GetBlenderBridge().IsBusy())
			return true;
		// A playing effect preview steps at the scene's rate: at the idle rate it would stutter.
		if (const VFXPreview* preview = m_Context.FindVFXPreview(); preview && preview->IsAnimating() && !m_Context.IsPlaying())
			return true;
		if (m_Context.IsPlaying())
		{
			if (!m_Context.IsPaused() || m_Context.GetActiveScene()->GetStepFrames() > 0)
				return true;
		}
		if (const EditorAssetManager* assets = m_Context.GetAssetManager(); assets && assets->GetStats().LoadingAssets > 0)
			return true;
		return m_CommandRunner.GetPendingCount() > 0 || m_Automation.GetPendingRequestCount() > 0 || m_Context.GetScriptBuilder().IsRunning()
			|| m_Context.GetViewport().IsPickPending();
	}

	bool EditorLayer::RunsUncapped() const
	{
		return m_Context.HasPendingSteps() || m_CommandRunner.GetPendingCount() > 0 || m_Automation.GetPendingRequestCount() > 0;
	}

	void EditorLayer::UpdateSteppingFrameRate()
	{
		const bool stepping = m_Context.HasPendingSteps();
		if (stepping && !m_CapBeforeSteps)
		{
			m_CapBeforeSteps = m_Host->GetMaxFrameRate();
			m_Host->SetMaxFrameRate(0);
		}
		else if (!stepping && m_CapBeforeSteps)
		{
			m_Host->SetMaxFrameRate(*m_CapBeforeSteps);
			m_CapBeforeSteps.reset();
		}
	}

	void EditorLayer::UpdateFrameRate()
	{
		if (!IsThrottlingEnabled())
		{
			m_Idle = false;
			m_Context.GetViewport().SetPathTracingMilliseconds(0.0f);
			return;
		}
		// Idle after 0 never idles. This is a branch of its own, not a reason to turn throttling off: the early return above
		// keeps whatever cap the last idle frame set, which would leave an idle editor stuck at its idle rate.
		// Pending steps, commands and automation requests run uncapped, idle or not: UpdateSteppingFrameRate's lift (cap 0
		// while steps are pending) must not be overwritten by an active or idle cap.
		const bool uncapped = RunsUncapped();
		m_Idle = m_FrameRatePolicy.IdleAfterSeconds > 0.0 && !uncapped && !IsBusy(m_Host->GetTime(), m_FrameRatePolicy.IdleAfterSeconds);
		uint32_t cap = 0;
		if (m_Idle)
			cap = m_Host->IsWindowFocused() ? m_FrameRatePolicy.IdleFrameRate : m_FrameRatePolicy.UnfocusedIdleFrameRate;
		else if (!uncapped)
			cap = m_FrameRatePolicy.ActiveFrameRate;
		m_Host->SetMaxFrameRate(cap);
		// The path-traced view takes the time nobody uses: a sample a frame while somebody works.
		float pathTracing = 0.0f;
		if (!uncapped && !IsBusy(m_Host->GetTime(), EditorViewport::c_PathTracingRestSeconds))
			pathTracing = m_Host->IsWindowFocused() ? EditorViewport::c_RestingPathTracingMilliseconds : EditorViewport::c_UnfocusedPathTracingMilliseconds;
		m_Context.GetViewport().SetPathTracingMilliseconds(pathTracing);
	}

	double EditorLayer::GetAverageFrameRate() const
	{
		if (m_FrameTimes.size() < 2)
			return 0.0;
		const double span = m_FrameTimes.back() - m_FrameTimes.front();
		return span > 0.0 ? static_cast<double>(m_FrameTimes.size() - 1) / span : 0.0;
	}

	void EditorLayer::UpdateFrameStats()
	{
		// The host measures a frame once it ran: this is the previous frame's work time (none before the first frame).
		if (const double work = m_Host->GetLastFrameWorkTime(); work > 0.0)
		{
			m_FrameWorkTimes[m_NextFrameWork] = work;
			m_NextFrameWork = (m_NextFrameWork + 1) % c_FrameWorkSamples;
			m_FrameWorkCount = std::min(m_FrameWorkCount + 1, c_FrameWorkSamples);
		}
		double total = 0.0;
		for (size_t index = 0; index < m_FrameWorkCount; index++)
			total += m_FrameWorkTimes[index];
		// The frame rate shows the throttling; the work time what a frame costs (a capped frame rate says nothing about it).
		m_FrameStats.WorkMilliseconds = m_FrameWorkCount > 0 ? static_cast<float>(total / static_cast<double>(m_FrameWorkCount) * 1000.0) : 0.0f;
		m_FrameStats.FramesPerSecond = ImGui::GetCurrentContext() ? ImGui::GetIO().Framerate : static_cast<float>(GetAverageFrameRate());
		m_FrameStats.Idle = m_Idle;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Actions
	////////////////////////////////////////////////////////////////////////////////

	void EditorLayer::NotifyWaitForPlay(bool redo)
	{
		std::string waiting = m_Context.DescribeWaitForPlay(redo);
		if (waiting.empty())
			return;
		EditorNotification notification;
		notification.Level = NotificationLevel::Info;
		notification.Title = redo ? "Redo waits until you stop the game" : "Undo waits until you stop the game";
		notification.Message = std::move(waiting);
		// Pressed again, the one toast counts up instead of stacking.
		notification.Group = "Editor.UndoWaitsForPlay";
		m_Context.GetNotifications().Post(std::move(notification));
	}

	void EditorLayer::TrackFieldDragStep(uint64_t recordsBefore)
	{
		const UndoStack& undo = m_Context.GetUndoStack();
		if (!UI::FieldDrag::IsActive())
			m_FieldDragStep = 0;
		else if (undo.GetRecordCount() != recordsBefore)
			// The step the drag's edit of this frame made or merged into (0: the value is back where the drag began).
			m_FieldDragStep = undo.GetLastRecordedSerial();
	}

	void EditorLayer::CancelFieldDrag()
	{
		// The step the drag recorded so far holds every edited entity's own value from before it. Fields that only preview their
		// value while dragged have none, and get their starting value back from the field itself. A step recorded since by
		// someone else (an agent) stays, and the field's value then goes back as an edit; so it does while the scene's steps
		// cannot be undone (an agent started the game or opens a scene).
		if (std::string error; m_FieldDragStep != 0 && m_Context.GetUndoStack().GetLatestSerial() == m_FieldDragStep && !m_Context.DropLatestStep(&error))
			ST_WARN("The cancelled drag stays an undo step: {}", error);
		m_FieldDragStep = 0;
		UI::FieldDrag::Cancel();
	}

	void EditorLayer::HandleShortcuts()
	{
		// Nothing changes behind a modal dialog (global routes ignore modality). The shortcuts that act on the selection
		// (Delete, Ctrl+D, F2, Ctrl+C/X/V, Ctrl+A) belong to the Hierarchy and the Viewport, which handle them while they have
		// the keyboard focus (EditorActions::HandleSelectionShortcuts): a key pressed in another panel never edits the scene.
		using namespace KeymapActions;
		constexpr KeymapInput::Route c_Global = KeymapInput::Route::Global;
		// While the mouse holds a field's drag, undo, Escape and a right click take back the drag and nothing else, as Escape does
		// a view's operation; an earlier step undone under a drag (of a field, a node, a key of a curve) would go unnoticed, and
		// the drag would write over it.
		const auto cancelFieldDrag = [this](bool undoPressed)
		{
			if (UI::FieldDrag::IsActive() && (undoPressed || UI::FieldDrag::IsEscapePressed() || UI::FieldDrag::TakeRightClick()))
				CancelFieldDrag();
		};
		if (ImGui::GetTopMostPopupModal())
		{
			// A dialog's own fields (Array's offset).
			cancelFieldDrag(KeymapInput::IsPressed(c_Undo, c_Global));
			return;
		}
		// Play mode toggles always: it is also the way out of a game that has the input.
		if (KeymapInput::IsPressed(c_Play, c_Global))
		{
			if (m_Context.IsPlaying())
				StopPlay();
			else
				StartPlay();
		}
		// Keys the running game receives (e.g. Delete, or Ctrl+D with Ctrl to crouch) must not edit the scene. Nor do the keys
		// of a Scene view's running operation (Ctrl+Z constrains a modal transform to Z while Ctrl snaps): an undo, a save or
		// another scene under it would act on its half-done change.
		if (!m_Context.AcceptsEditShortcuts() || IsViewOperationRunning())
			return;
		const bool undo = KeymapInput::IsPressed(c_Undo, c_Global);
		const bool redo = KeymapInput::IsPressed(c_Redo, c_Global);
		const bool dragging = ImGui::IsAnyItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
		cancelFieldDrag(undo);
		// Undo and redo go through their commands, so the activity journal shows them and replays repeat them. While playing they
		// take back and redo only the steps of assets (a material's values), which the running game shows (EditorContext::CanUndo);
		// a key pressed for a step that waits for play to stop says so instead of doing nothing.
		if (undo && !dragging)
		{
			if (m_Context.CanUndo())
				RunEditorCommand(m_Context, m_Commands, "edit.undo");
			else
				NotifyWaitForPlay(false);
		}
		if (redo && !dragging)
		{
			if (m_Context.CanRedo())
				RunEditorCommand(m_Context, m_Commands, "edit.redo");
			else
				NotifyWaitForPlay(true);
		}
		if (KeymapInput::IsPressed(c_SaveScene, c_Global))
			SaveScene();
		if (KeymapInput::IsPressed(c_SaveSceneAs, c_Global))
		{
			// As the menu item, off in prefab edit mode: a prefab is saved in place.
			if (m_Context.IsEditingPrefab())
			{
				EditorNotification notification;
				notification.Level = NotificationLevel::Info;
				notification.Title = "Save As is off while a prefab is edited";
				notification.Message = "A prefab is saved in place (Save). Go back to the scene first (Back in the Hierarchy) to save the scene as a new file.";
				m_Context.GetNotifications().Post(std::move(notification));
			}
			else
			{
				SaveSceneAs();
			}
		}
		if (KeymapInput::IsPressed(c_OpenScene, c_Global))
			ShowOpenSceneDialog();
		if (KeymapInput::IsPressed(c_BakeNavigation, c_Global) && !m_Context.IsPlaying() && !m_Context.GetNavMesh().IsBaking())
			RunEditorCommandDeferred(m_CommandRunner, m_Context, m_Commands, "navigation.bake", { { "scope", "stale" } });
		// Like the menu item and the toolbar button, the shortcut does nothing while a build runs.
		if (KeymapInput::IsPressed(c_BuildScripts, c_Global) && !m_Context.GetScriptBuilder().IsRunning())
			BuildScripts();
		if (KeymapInput::IsPressed(c_SearchActions, c_Global))
			OpenActionSearch();
		if (KeymapInput::IsPressed(c_OpenManual, c_Global))
			OpenManual();
	}

	void EditorLayer::OpenActionSearch()
	{
		ActionSearch::Places places;
		places.SceneView = m_Panels.GetShownWindowRect(EditorPanels::c_Viewport).has_value();
		places.Hierarchy = m_Panels.GetShownWindowRect(EditorPanels::c_Hierarchy).has_value();
		m_ActionSearch.Open(m_Context.GetKeymap(), m_Panels, m_Context.GetSettingsRegistry(), places);
	}

	void EditorLayer::ReportUntakenAction(std::string_view action)
	{
		const KeymapAction* found = m_Context.GetKeymap().FindAction(action);
		EditorNotification notification;
		notification.Title = fmt::format("{} did nothing here", found ? found->DisplayName : std::string(action));
		notification.Message = "It had nothing to work on: select something first, or use it where it works (the search lists where).";
		notification.Group = "ActionSearch";
		m_Context.GetNotifications().Post(std::move(notification));
	}

	void EditorLayer::RequestDiscardChanges(std::function<void()> action)
	{
		// In prefab edit mode the prefab is asked about first, as Back asks; back in the scene, the scene's changes are.
		if (m_Context.IsEditingPrefab())
		{
			LeavePrefabEdit([this, action = std::move(action)]() { RequestDiscardChanges(action); });
			return;
		}
		AskDiscardEditedChanges(std::move(action));
	}

	void EditorLayer::AskDiscardEditedChanges(std::function<void()> action)
	{
		// A save in flight is never lost: the action waits for it in the saving dialog, then asks about what is still unsaved.
		if (m_Context.HasSavesInFlight())
		{
			m_ActionAfterSaves = std::move(action);
			m_OpenSavingModal = true;
			return;
		}
		if (m_Context.IsSceneModified())
		{
			m_PendingDiscardAction = std::move(action);
			m_DiscardQuestionVersion = m_Context.GetUndoStack().GetVersion();
			m_DiscardQuestionScene = m_Context.GetEditScene();
			m_SceneChangedSinceQuestion = false;
			m_OpenUnsavedChangesModal = true;
			return;
		}
		action();
	}

	void EditorLayer::RequestReleaseProject(std::function<void()> action)
	{
		RequestDiscardChanges([this, action = std::move(action)]()
		{
			if (!m_Context.HasUnwrittenProjectSettings())
			{
				action();
				return;
			}
			m_PendingReleaseAction = action;
			m_ReleaseQuestionVersion = m_Context.GetUndoStack().GetVersion();
			m_OpenUnwrittenSettingsModal = true;
		});
	}

	void EditorLayer::RequestQuit(std::function<void()> action)
	{
		RequestReleaseProject([this, action = std::move(action)]()
		{
			if (!m_Context.HasUnwrittenPreferences())
			{
				action();
				return;
			}
			m_PendingQuitAction = action;
			m_QuitQuestionVersion = m_Context.GetUndoStack().GetVersion();
			m_OpenUnwrittenPreferencesModal = true;
		});
	}

	void EditorLayer::RunPendingReleaseAction()
	{
		std::function<void()> action = std::exchange(m_PendingReleaseAction, nullptr);
		if (!action)
			return;
		// The answer is for the settings and for the scene as it was when asked: changes of the scene made while the question
		// waited (an agent's, a script's) are asked about first rather than discarded unseen.
		// A prefab opened in prefab edit mode meanwhile (an agent's) is left first, asking about it, then the scene.
		if (m_Context.IsEditingPrefab() || (m_Context.HasUnsavedChanges() && m_Context.GetUndoStack().GetVersion() != m_ReleaseQuestionVersion))
			RequestDiscardChanges(std::move(action));
		else
			action();
	}

	void EditorLayer::ReportError(const std::string& message)
	{
		ST_ERROR("{}", message);
		if (IsLauncherShown())
		{
			if (WelcomePanel* welcome = m_Panels.Get<WelcomePanel>(EditorPanels::c_Welcome))
				welcome->ShowError(message);
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// Shell (what panels ask of the editor window)
	////////////////////////////////////////////////////////////////////////////////

	EditorPanelContext EditorLayer::MakePanelContext()
	{
		return EditorPanelContext { m_Context, m_Commands, m_CommandRunner, m_FrameStats, this };
	}

	bool EditorLayer::IsLauncherShown() const
	{
		return !m_Options.Headless && !m_Context.HasProject() && !m_LauncherDismissed && m_Panels.HasLauncher();
	}

	void EditorLayer::ShowNewProjectDialog(const std::string& templateId)
	{
		// Asked first: creating the project replaces the scene, and the dialog should not stand between the question and it.
		RequestReleaseProject([this, templateId]()
		{
			EditorPanelContext panelContext = MakePanelContext();
			m_ProjectDialogs.OpenNewProject(panelContext, templateId);
		});
	}

	void EditorLayer::ShowOpenSampleDialog(const std::string& sampleId)
	{
		RequestReleaseProject([this, sampleId]()
		{
			EditorPanelContext panelContext = MakePanelContext();
			std::string error;
			if (!m_ProjectDialogs.OpenSample(panelContext, sampleId, &error))
				ReportError(fmt::format("The sample '{}' cannot be opened: {}", sampleId, error));
		});
	}

	void EditorLayer::ShowRenameProjectDialog()
	{
		if (m_Context.HasProject())
			m_ProjectDialogs.OpenRenameProject(m_Context);
	}

	void EditorLayer::ShowOpenProjectDialog()
	{
		std::optional<std::filesystem::path> file = FileDialogs::OpenFile({ { "Strata Project", "stproj" } }, m_ProjectDialogs.GetLocation());
		if (!file)
			return;
		OpenProjectFile(*file);
	}

	void EditorLayer::OpenProjectFile(const std::filesystem::path& projectFile)
	{
		RequestReleaseProject([this, projectFile]() { OpenProjectFileNow(projectFile); });
	}

	void EditorLayer::OpenProjectFileNow(const std::filesystem::path& projectFile)
	{
		// Through the runner: the project opens at once, its start scene over the next frames (the viewport shows the load).
		const std::string error = StartEditorCommand(m_CommandRunner, m_Context, m_Commands, "project.open",
			{ { "path", FileSystem::ToUTF8(projectFile) }, { "force", true } });
		if (!error.empty())
			ReportError(fmt::format("Could not open {}: {}", UI::DisplayPath(projectFile), error));
	}

	void EditorLayer::OpenManual()
	{
		const std::filesystem::path page = m_Context.GetManualDirectory() / "index.html";
		if (!FileSystem::IsRegularFile(page))
			ReportError(fmt::format("The Manual is not where it belongs, beside the editor ({}): unpack Strata again", UI::DisplayPath(page)));
		else if (!m_Host->OpenWithDefaultApplication(page))
			ReportError(fmt::format("No browser opened the Manual: open {} in one", UI::DisplayPath(page)));
	}

	void EditorLayer::ShowAboutDialog()
	{
		m_AboutDialog.Open();
	}

	void EditorLayer::ShowNewAnimationDialog(AssetHandle model, AssetHandle from, float seconds)
	{
		// Whether there is a Blender is known by the time it matters.
		if (BlenderPrograms& programs = m_Context.GetBlenderPrograms(); !programs.HasSearched() && !programs.IsSearching())
			programs.Search();
		m_NewAnimationDialog.Open(model, from, seconds);
	}

	void EditorLayer::ShowClipNameDialog(AssetHandle clip, bool mirror)
	{
		m_ClipNameDialog.Open(clip, mirror);
	}

	void EditorLayer::ShowClipDraftDialog(AssetHandle clip)
	{
		m_ClipDraftDialog.Open(clip);
	}

	void EditorLayer::ShowUseForMovement(std::vector<AssetHandle> clips)
	{
		m_UseForMovementDialog.Open(std::move(clips));
	}

	void EditorLayer::ShowUseClip(AssetHandle clip)
	{
		m_UseForMovementDialog.OpenUse(clip);
	}

	void EditorLayer::ShowStartLocomotion(AssetHandle model, AssetHandle controller)
	{
		m_StartLocomotionDialog.Open(model, controller);
	}

	void EditorLayer::PreviewAnimationGraph(AssetHandle controller, UUID character, const std::vector<std::pair<std::string, float>>& values)
	{
		const Ref<Scene>& scene = m_Context.GetEditScene();
		const Entity entity = scene && character.IsValid() ? scene->GetEntityByUUID(character) : Entity();
		if (!entity)
		{
			ShowAnimationGraph(controller, {});
			return;
		}
		SetGraphLocation(controller, {}, {});
		// The preview runs the graph on the selection.
		m_Context.Select(character);
		const Ref<AnimationController> loaded = AssetManager::GetAsset<AnimationController>(controller);
		if (loaded && loaded->GetGraphData())
			m_AnimationGraph->SyncPreviewValues(*loaded->GetGraphData());
		for (const auto& [name, value] : values)
		{
			if (AnimationGraphPreviewValue* shown = m_AnimationGraph->FindPreviewValue(name))
				shown->Float = value;
		}
		m_AnimationGraph->MarkPreviewChanged();
		if (AnimationGraphParametersPanel* parameters = m_Panels.Get<AnimationGraphParametersPanel>(AnimationGraphPanels::c_Parameters))
			parameters->GetPreview().SetEnabled(true);
		// The graph shares its place with the Scene view, where the character walks: its tab is there for the next look.
		m_Panels.SetOpen(EditorPanels::c_AnimationGraph, true);
		m_Panels.ShowTab(AnimationGraphPanels::c_Parameters);
		m_Panels.Focus(EditorPanels::c_Viewport);
		m_Context.GetViewport().GetActiveView().Reveal(m_Context, entity);
	}

	void EditorLayer::RunCommand(std::string_view name, const nlohmann::json& parameters)
	{
		RunEditorCommandDeferred(m_CommandRunner, m_Context, m_Commands, name, parameters);
	}

	void EditorLayer::PlayClip(AssetHandle clip)
	{
		ShowPanel(EditorPanels::c_Viewport);
		RunCommand("clip.play", { { "clip", UUIDToJson(clip) }, { "show", true } });
	}

	void EditorLayer::ShowNewScriptDialog()
	{
		if (m_Context.HasProject())
			m_NewScriptDialog.Open();
	}

	void EditorLayer::DismissLauncher()
	{
		m_LauncherDismissed = true;
	}

	EditorEnvironment EditorLayer::GetEnvironment() const
	{
		EditorEnvironment environment;
		environment.GraphicsDevice = m_Host->GetGraphicsDeviceInfo();
		environment.StartupSeconds = m_StartupSeconds;
		environment.UIScale = m_Host->GetUIScale();
		environment.CLIExecutable = m_CLIExecutable;
		return environment;
	}

	EditorAutomationState EditorLayer::GetAutomationState() const
	{
		EditorAutomationState state;
		state.Enabled = m_Options.EnableAutomation;
		state.Running = m_Automation.IsRunning();
		state.Port = state.Running ? m_Automation.GetPort() : 0;
		state.Clients = state.Running ? m_Automation.GetClientCount() : 0;
		if (state.Enabled && !state.Running)
			state.Error = m_AutomationError.empty() ? std::string("see the Console") : m_AutomationError;
		return state;
	}

	void EditorLayer::SaveScene(std::function<void(bool saved)> then)
	{
		if (m_Context.IsPlaying())
		{
			NotifyStopToSave();
			return;
		}
		if (!m_Context.GetSceneHandle().IsValid())
		{
			SaveSceneAs(std::move(then));
			return;
		}
		// The save writes in the background: its outcome comes in a later frame (failures as a notification of their own).
		m_CommandRunner.Run(m_Context, m_Commands, "scene.save", nlohmann::json::object(), [then = std::move(then)](const EditorCommandResult& result)
		{
			if (then)
				then(result.Success);
		}, CommandOrigin { CommandSource::UI });
	}

	void EditorLayer::SaveSceneAs(std::function<void(bool saved)> then)
	{
		if (!m_Context.HasProject())
		{
			ST_WARN("Open or create a project to save scenes");
			return;
		}
		if (m_Context.IsPlaying())
		{
			NotifyStopToSave();
			return;
		}
		m_SaveSceneDialog.Request(m_Context, std::move(then));
	}

	void EditorLayer::NotifyStopToSave()
	{
		EditorNotification notification;
		notification.Level = NotificationLevel::Info;
		notification.Title = "Stop the game to save the scene";
		notification.Message = "What changes while the game plays is not kept.";
		m_Context.GetNotifications().Post(std::move(notification));
	}

	bool EditorLayer::ShowOpenSceneDialog()
	{
		if (!m_Context.HasProject() || m_Context.IsPlaying())
			return false;
		const std::optional<std::filesystem::path> file = FileDialogs::OpenFile({ { "Strata Scene", "stscene" } }, m_Context.GetProject()->GetAssetDirectory());
		return file && OpenSceneFile(*file);
	}

	bool EditorLayer::OpenSceneFile(const std::filesystem::path& file)
	{
		if (!m_Context.HasProject())
		{
			ST_WARN("Open or create a project to open its scenes");
			return false;
		}
		if (m_Context.IsPlaying())
		{
			ST_WARN("Stop playing before opening another scene");
			return false;
		}
		const std::filesystem::path assetDirectory = m_Context.GetProject()->GetAssetDirectory();
		const std::filesystem::path relative = FileSystem::GetRelativePath(file, assetDirectory);
		if (relative.empty())
		{
			ST_ERROR("Scenes open from the project's asset directory ({}), not from '{}'", FileSystem::ToUTF8(assetDirectory), FileSystem::ToUTF8(file));
			return false;
		}
		// The person answers the question about unsaved changes first; the scene then loads over the next frames.
		const std::string scene = FileSystem::ToUTF8(relative);
		RequestDiscardChanges([this, scene]()
		{
			RunEditorCommandDeferred(m_CommandRunner, m_Context, m_Commands, "scene.open", { { "scene", scene }, { "force", true } });
		});
		return true;
	}

	void EditorLayer::RenameEntity(UUID entity)
	{
		SceneHierarchyPanel* hierarchy = m_Panels.Get<SceneHierarchyPanel>(EditorPanels::c_Hierarchy);
		if (!hierarchy || !m_Context.GetActiveScene()->GetEntityByUUID(entity))
			return;
		m_Panels.Focus(EditorPanels::c_Hierarchy);
		hierarchy->BeginRename(entity);
	}

	void EditorLayer::StartPlay()
	{
		// One play at a time: while the scripts build to play, Play waits with them.
		if (m_Context.GetPlayBuildID() != 0 || m_Context.IsPlaying())
			return;
		m_CommandRunner.Run(m_Context, m_Commands, "play.start", nlohmann::json::object(), [this](const EditorCommandResult& result)
		{
			// A build the person cancelled (the "Building to play" pill) is no error.
			if (result.ErrorKind == EditorCommandError::Cancelled)
				ST_INFO("Play: {}", result.Error);
			else if (!result.Success && result.Announced)
				ST_WARN("Play: {}", result.Error); // The failed build's error, which its pill and toast report already
			else if (!result.Success)
				ST_ERROR("Play: {}", result.Error);
			// The game shows in the Game view: an open one docked behind another tab comes forward (and takes the keyboard, so
			// the game gets its input).
			const GameViewPanel* game = m_Panels.Get<GameViewPanel>(EditorPanels::c_Game);
			if (result.Success && game && m_Panels.IsOpen(EditorPanels::c_Game) && !game->IsShown())
			{
				m_Panels.Focus(EditorPanels::c_Game);
				m_PlayShowedGame = true;
			}
		}, CommandOrigin { CommandSource::UI });
	}

	void EditorLayer::StopPlay()
	{
		RunEditorCommand(m_Context, m_Commands, "play.stop");
	}

	void EditorLayer::ShowSceneAfterPlay()
	{
		if (!m_PlayShowedGame || m_Context.IsPlaying())
			return;
		m_PlayShowedGame = false;
		if (m_Panels.IsOpen(EditorPanels::c_Viewport))
			m_Panels.Focus(EditorPanels::c_Viewport);
	}

	void EditorLayer::ShowPanel(std::string_view panel)
	{
		m_Panels.Focus(panel);
	}

	void EditorLayer::ShowRecoveryDialog()
	{
		m_RecoveryDialog.Open();
	}

	void EditorLayer::BakeProbes(const std::vector<UUID>& probes)
	{
		nlohmann::json entities = nlohmann::json::array();
		for (const UUID probe : probes)
			entities.push_back(UUIDToJson(probe));
		RunEditorCommandDeferred(m_CommandRunner, m_Context, m_Commands, "lighting.bakeProbes", { { "entities", std::move(entities) }, { "untilSettled", true } });
	}

	void EditorLayer::ShowActivity(uint64_t entry)
	{
		if (ActivityPanel* activity = m_Panels.Get<ActivityPanel>(EditorPanels::c_Activity))
			activity->Select(entry);
		m_Panels.Focus(EditorPanels::c_Activity);
	}

	void EditorLayer::ShowAsset(AssetHandle asset)
	{
		// Inspecting it brings the Asset tab forward (OnImGuiRender follows the inspection); the Content Browser shows where it
		// lies without taking the front from it.
		if (!m_Context.SetInspectedAsset(asset))
			return;
		if (ContentBrowserPanel* contentBrowser = m_Panels.Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser))
			contentBrowser->RevealAsset(m_Context, asset);
	}

	bool EditorLayer::SetGraphLocation(AssetHandle controller, const AnimationGraphNavigation::Location& location, const std::vector<std::string>& select)
	{
		if (!m_Context.SetInspectedAsset(controller))
			return false;
		// The panels follow the inspector: they follow it to this controller now, not again later.
		m_AnimationGraph->SetFollowedInspection(controller);
		m_AnimationGraph->SetController(controller);
		if (select.empty())
			m_AnimationGraph->SetLocation(location);
		else
		{
			m_AnimationGraph->Navigate({ location, select[0] });
			m_AnimationGraph->SetSelection(select);
		}
		return true;
	}

	bool EditorLayer::ShowGraphLocation(AssetHandle controller, const AnimationGraphNavigation::Location& location, const std::vector<std::string>& select)
	{
		if (!SetGraphLocation(controller, location, select))
			return false;
		m_Panels.Focus(EditorPanels::c_AnimationGraph);
		// The Graph Properties panel shows what is selected: its tab comes to the front (the Asset tab, which inspects the
		// controller now, often shares its dock).
		if (!select.empty())
			m_Panels.ShowTab(AnimationGraphPanels::c_Properties);
		return true;
	}

	void EditorLayer::ShowAnimationGraph(AssetHandle controller, const std::string& item)
	{
		// Loaded when a view offers it; one that is not yet shows from its root graph.
		const Ref<AnimationController> loaded = AssetManager::GetAsset<AnimationController>(controller);
		const std::optional<AnimationGraphNavigation::Target> target = loaded && loaded->IsGraph() && !item.empty()
			? AnimationGraphNavigation::FindItem(*loaded->GetGraphData(), item) : std::nullopt;
		if (target)
			ShowGraphLocation(controller, target->Where, { target->Item });
		else
			ShowGraphLocation(controller, {}, {});
	}

	void EditorLayer::EditPrefab(AssetHandle prefab)
	{
		// While a scene or a prefab is being opened the person waits for it (the entries are drawn disabled; Tab in a view gets here).
		if (m_Context.IsPlaying() || m_Context.GetEditedPrefab() == prefab || m_Context.IsSceneLoading())
			return;
		auto edit = [this, prefab](bool force)
		{
			RunEditorCommandDeferred(m_CommandRunner, m_Context, m_Commands, "prefab.edit", { { "prefab", UUIDToJson(prefab) }, { "force", force } });
		};
		// Another prefab edited gives way once its changes are saved or discarded; the parked scene stays as it is.
		if (m_Context.IsEditingPrefab())
			AskDiscardEditedChanges([edit]() { edit(true); });
		else
			edit(false);
	}

	void EditorLayer::LeavePrefabEdit(std::function<void()> then)
	{
		if (!m_Context.IsEditingPrefab())
			return;
		const AssetHandle prefab = m_Context.GetEditedPrefab();
		AskDiscardEditedChanges([this, prefab, then = std::move(then)]()
		{
			// The person answered for the prefab they were asked about: another one opened meanwhile is not left unasked.
			if (m_Context.GetEditedPrefab() != prefab)
				return;
			m_CommandRunner.Run(m_Context, m_Commands, "prefab.endEdit", { { "force", true } }, [then](const EditorCommandResult& result)
			{
				if (!result.Success)
				{
					if (result.ErrorKind != EditorCommandError::Cancelled)
						ST_ERROR("Back from prefab edit mode failed: {}", result.Error);
					return;
				}
				if (then)
					then();
			}, CommandOrigin { CommandSource::UI });
		});
	}

	void EditorLayer::RequestCreatePrefab(std::vector<UUID> entities, std::string path, std::function<void(AssetHandle)> created)
	{
		m_CreatePrefabDialog.Request(m_Context, m_Commands, std::move(entities), std::move(path), std::move(created));
	}

	void EditorLayer::BuildScripts()
	{
		// The builder logs the outcome of builds that ran; requests refused at once (no project, a build already running)
		// are only reported here.
		const uint64_t previousBuild = m_Context.GetScriptBuilder().GetLastResult().ID;
		m_CommandRunner.Run(m_Context, m_Commands, "script.build", { { "wait", true } }, [this, previousBuild](const EditorCommandResult& result)
		{
			if (!result.Success && m_Context.GetScriptBuilder().GetLastResult().ID == previousBuild)
				ST_ERROR("Build Scripts: {}", result.Error);
		}, CommandOrigin { CommandSource::UI });
	}

	////////////////////////////////////////////////////////////////////////////////
	// Interface
	////////////////////////////////////////////////////////////////////////////////

	void EditorLayer::BuildDefaultLayout(unsigned int dockspaceId)
	{
		ImGui::DockBuilderRemoveNode(dockspaceId);
		ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
		// A window shrunk to almost nothing leaves the dock space no room, and ImGui takes no empty node: it grows as the window does.
		ImGui::DockBuilderSetNodeSize(dockspaceId, ImMax(ImGui::GetContentRegionAvail(), ImVec2(1.0f, 1.0f)));

		// The viewport first: the side panels take a fixed share of the width (more at large UI scales, for their text), the
		// bottom area a share of the height under the viewport only (more at large UI scales too).
		const float width = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
		const float height = std::max(ImGui::GetContentRegionAvail().y, 1.0f);
		const auto sideShare = [width](float share, float minimumFontSizes)
		{
			return std::min(std::max(share, minimumFontSizes * ImGui::GetFontSize() / width), c_MaxSideWidth);
		};
		const float hierarchyWidth = sideShare(c_HierarchyWidth, c_MinHierarchyFontSizes);
		const float inspectorWidth = sideShare(c_InspectorWidth, c_MinInspectorFontSizes);
		ImGuiID center = dockspaceId;
		const ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, hierarchyWidth, nullptr, &center);
		const ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, inspectorWidth / (1.0f - hierarchyWidth), nullptr, &center);
		const float bottomHeight = std::min(std::max(c_BottomHeight, c_MinBottomFontSizes * ImGui::GetFontSize() / height), c_MaxBottomHeight);
		const ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, bottomHeight, nullptr, &center);

		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Hierarchy).c_str(), left);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Inspector).c_str(), right);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_AssetInspector).c_str(), right);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Console).c_str(), bottom);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Problems).c_str(), bottom);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_ContentBrowser).c_str(), bottom);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Streaming).c_str(), bottom);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Performance).c_str(), bottom);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Activity).c_str(), bottom);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_ClipTimeline).c_str(), bottom);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Viewport).c_str(), center);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_Game).c_str(), center);
		// Pages of fields need room: the Project Settings join the views when they open.
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_ProjectSettings).c_str(), center);
		// So does the animation graph's canvas.
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(EditorPanels::c_AnimationGraph).c_str(), center);
		// Its other windows around it as in Esoterica's graph editor: the parameters (and the bone masks) left with the Hierarchy,
		// the properties right with the Inspector, the validation log and the debugger below with the Console. Spread so, no
		// node holds more tabs than it shows.
		for (const char* id : { AnimationGraphPanels::c_Parameters, AnimationGraphPanels::c_BoneMasks })
			ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(id).c_str(), left);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(AnimationGraphPanels::c_Properties).c_str(), right);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(AnimationGraphPanels::c_Validation).c_str(), bottom);
		ImGui::DockBuilderDockWindow(m_Panels.GetWindowName(AnimationGraphPanels::c_Debugger).c_str(), bottom);
		ImGui::DockBuilderFinish(dockspaceId);
		// On first run the Content Browser is the bottom area's visible tab, and the Inspector the right one's (the Asset tab
		// comes forward when an asset is inspected).
		m_Panels.SelectTab(EditorPanels::c_ContentBrowser, bottom);
		m_Panels.SelectTab(EditorPanels::c_Inspector, right);
		// The Scene view in front of the Game view (Play brings the Game view forward).
		m_Panels.SelectTab(EditorPanels::c_Viewport, center);
	}

	void EditorLayer::DrawLauncher(EditorPanelContext& panelContext)
	{
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(viewport->WorkPos);
		ImGui::SetNextWindowSize(viewport->WorkSize);
		ImGui::SetNextWindowViewport(viewport->ID);
		const ImGuiWindowFlags windowFlags = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar
			| ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar
			| ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoSavedSettings;
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, UI::GetThemeColors().Chrome);
		ImGui::Begin("EditorLauncher", nullptr, windowFlags);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(3);
		DrawMenuBar();
		m_Panels.DrawLauncher(panelContext);
		ImGui::End();
	}

	void EditorLayer::DrawDockspace()
	{
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		const ImGuiStyle& style = ImGui::GetStyle();
		// The status bar uses the caption size.
		const float statusBarHeight = UI::GetTextSize(UI::TextSize::Caption) * style.FontScaleMain * style.FontScaleDpi + style.FramePadding.y * 2.0f;
		m_StatusBarHeight = statusBarHeight;
		ImGui::SetNextWindowPos(viewport->WorkPos);
		ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, viewport->WorkSize.y - statusBarHeight));
		ImGui::SetNextWindowViewport(viewport->ID);

		const ImGuiWindowFlags windowFlags = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar
			| ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar
			| ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;

		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, UI::GetThemeColors().Chrome);
		ImGui::Begin("EditorDockspace", nullptr, windowFlags);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(3);

		DrawMenuBar();
		DrawToolbar();
		const ImGuiID dockspaceId = ImGui::GetID("EditorDockspaceID");
		// Without a saved arrangement of the current layout version (first run, or an older editor's) the panels get the
		// default one; checked once, so a user who undocks every panel keeps that choice.
		if (!m_LayoutChecked)
		{
			const ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspaceId);
			const bool empty = !node || (node->IsLeafNode() && node->Windows.Size == 0);
			m_ResetLayout |= empty || m_Panels.GetSavedLayoutVersion() != c_LayoutVersion;
			m_LayoutChecked = true;
		}
		if (m_ResetLayout)
		{
			m_Panels.ResetOpenStates();
			BuildDefaultLayout(dockspaceId);
			m_Panels.SetLayoutVersion(c_LayoutVersion);
			m_ResetLayout = false;
		}
		ImGui::DockSpace(dockspaceId, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_None);
		ImGui::End();

		// The status bar is a separate strip below the dock space.
		ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x, viewport->WorkPos.y + viewport->WorkSize.y - statusBarHeight));
		ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, statusBarHeight));
		ImGui::SetNextWindowViewport(viewport->ID);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.FramePadding.x, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, UI::GetThemeColors().Chrome);
		ImGui::Begin("StatusBar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
			| ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoFocusOnAppearing);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(3);
		// Pills sit closer together than other items.
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x * 0.5f, style.ItemSpacing.y));
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		DrawStatusBar();
		ImGui::PopFont();
		ImGui::PopStyleVar();
		ImGui::End();
	}

	void EditorLayer::DrawMenuBar()
	{
		if (!ImGui::BeginMenuBar())
			return;

		// The launcher offers only what makes sense before a project is open.
		const bool launcher = IsLauncherShown();
		const bool fileMenu = ImGui::BeginMenu("File");
		UI::ItemProbe::Record("Menu.File");
		if (fileMenu)
		{
			if (ImGui::MenuItem("New Project..."))
				ShowNewProjectDialog({});
			if (ImGui::MenuItem("Open Project..."))
				ShowOpenProjectDialog();
			const bool recentMenu = ImGui::BeginMenu("Open Recent");
			UI::ItemProbe::Record("Menu.File.OpenRecent");
			if (recentMenu)
			{
				DrawRecentMenu();
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Open Sample"))
			{
				DrawSampleMenu();
				ImGui::EndMenu();
			}
			if (!launcher)
			{
				if (ImGui::MenuItem("Close Project", nullptr, false, m_Context.HasProject()))
					RequestReleaseProject([this]() { RunEditorCommand(m_Context, m_Commands, "project.close", { { "force", true } }); });
				UI::ItemProbe::Record("Menu.File.CloseProject", m_Context.HasProject());
				// Back from Continue without a project (with a project open, Close Project leads there).
				if (ImGui::MenuItem("Show Launcher", nullptr, false, !m_Context.HasProject()))
					m_LauncherDismissed = false;
				UI::ItemProbe::Record("Menu.File.ShowLauncher", !m_Context.HasProject());
				ImGui::Separator();
				if (ImGui::MenuItem("New Scene", nullptr, false, !m_Context.IsPlaying()))
				{
					RequestDiscardChanges([this]()
					{
						RunEditorCommand(m_Context, m_Commands, "scene.new", { { "force", true }, { "template", ProjectTemplates::c_Basic3D } });
					});
				}
				UI::ItemTooltip("Starts as a new project does: a ground under a sun and a sky, and a camera. Adds the material Materials/Ground to a project without one");
				UI::ItemProbe::Record("Menu.File.NewScene", !m_Context.IsPlaying());
				if (ImGui::MenuItem("New Empty Scene", nullptr, false, !m_Context.IsPlaying()))
					RequestDiscardChanges([this]() { RunEditorCommand(m_Context, m_Commands, "scene.new", { { "force", true } }); });
				UI::ItemTooltip("Starts with nothing: no light, no camera");
				UI::ItemProbe::Record("Menu.File.NewEmptyScene", !m_Context.IsPlaying());
				const bool canOpenScene = m_Context.HasProject() && !m_Context.IsPlaying();
				if (ImGui::MenuItem("Open Scene...", KeymapInput::GetShortcutText(KeymapActions::c_OpenScene), false, canOpenScene))
					ShowOpenSceneDialog();
				UI::ItemProbe::Record("Menu.File.OpenScene", canOpenScene);
				// In prefab edit mode it saves the prefab.
				if (ImGui::MenuItem(m_Context.IsEditingPrefab() ? "Save Prefab" : "Save Scene", KeymapInput::GetShortcutText(KeymapActions::c_SaveScene),
					false, !m_Context.IsPlaying()))
					SaveScene();
				UI::ItemProbe::Record("Menu.File.SaveScene", !m_Context.IsPlaying());
				if (ImGui::MenuItem("Save Scene As...", KeymapInput::GetShortcutText(KeymapActions::c_SaveSceneAs), false,
					m_Context.HasProject() && !m_Context.IsPlaying() && !m_Context.IsEditingPrefab()))
					SaveSceneAs();
				const bool recoverable = RecoveryDialog::HasOffer(m_Context);
				if (ImGui::MenuItem("Recover Unsaved Changes...", nullptr, false, recoverable))
					m_RecoveryDialog.Open();
				UI::ItemProbe::Record("Menu.File.Recover", recoverable);
				if (ImGui::MenuItem("Set as Start Scene", nullptr, false, m_Context.HasProject() && m_Context.GetSceneHandle().IsValid() && !m_Context.IsEditingPrefab()))
					RunEditorCommand(m_Context, m_Commands, "project.setStartScene", { { "scene", UUIDToJson(m_Context.GetSceneHandle()) } });
				ImGui::Separator();
				const bool canExport = m_Context.HasProject();
				if (ImGui::MenuItem("Export Game...", nullptr, false, canExport))
					ShowExportDialog();
				UI::ItemProbe::Record("Menu.File.ExportGame", canExport);
				ImGui::Separator();
				if (ImGui::MenuItem("Project Settings...", nullptr, false, m_Context.HasProject()))
					m_Panels.Focus(EditorPanels::c_ProjectSettings);
				UI::ItemProbe::Record("Menu.File.ProjectSettings", m_Context.HasProject());
			}
			// The person's preferences, also from the launcher: they hold for every project.
			if (ImGui::MenuItem("Preferences..."))
				ShowPreferencesDialog({});
			UI::ItemProbe::Record("Menu.File.Preferences");
			ImGui::Separator();
			if (ImGui::MenuItem("Exit"))
				RequestQuit([this]() { m_Host->Close(); });
			UI::ItemProbe::Record("Menu.File.Exit");
			ImGui::EndMenu();
		}

		if (launcher)
		{
			DrawHelpMenu();
			ImGui::EndMenuBar();
			return;
		}

		const bool editMenu = ImGui::BeginMenu("Edit");
		UI::ItemProbe::Record("Menu.Edit");
		if (editMenu)
		{
			// A step that waits for play to stop shows greyed, and hovering it says why.
			const std::string undo = m_Context.GetUndoStack().GetUndoName();
			const std::string redo = m_Context.GetUndoStack().GetRedoName();
			const std::string undoLabel = undo.empty() ? std::string("Undo") : "Undo " + undo;
			const std::string redoLabel = redo.empty() ? std::string("Redo") : "Redo " + redo;
			const bool canUndo = m_Context.CanUndo();
			const bool canRedo = m_Context.CanRedo();
			if (ImGui::MenuItem(undoLabel.c_str(), KeymapInput::GetShortcutText(KeymapActions::c_Undo), false, canUndo))
				RunEditorCommand(m_Context, m_Commands, "edit.undo");
			UI::ItemProbe::Record("Menu.Edit.Undo", canUndo, 0, undoLabel);
			if (!canUndo && UI::IsTooltipDue())
				UI::Tooltip(m_Context.DescribeWaitForPlay(false));
			if (ImGui::MenuItem(redoLabel.c_str(), KeymapInput::GetShortcutText(KeymapActions::c_Redo), false, canRedo))
				RunEditorCommand(m_Context, m_Commands, "edit.redo");
			UI::ItemProbe::Record("Menu.Edit.Redo", canRedo, 0, redoLabel);
			if (!canRedo && UI::IsTooltipDue())
				UI::Tooltip(m_Context.DescribeWaitForPlay(true));
			// The selection's actions: also shortcuts of the Hierarchy and the Viewport while they have the keyboard focus.
			ImGui::Separator();
			const bool selected = m_Context.GetPrimarySelection().IsValid();
			const bool editable = m_Context.AcceptsEditShortcuts();
			if (ImGui::MenuItem("Cut", KeymapInput::GetShortcutText(KeymapActions::c_Cut), false, selected && editable))
				EditorActions::CutSelection(m_Context, m_Commands);
			if (ImGui::MenuItem("Copy", KeymapInput::GetShortcutText(KeymapActions::c_Copy), false, selected))
				EditorActions::CopySelection(m_Context, m_Commands);
			if (ImGui::MenuItem("Paste", KeymapInput::GetShortcutText(KeymapActions::c_Paste), false, editable && EditorActions::CanPaste()))
				EditorActions::Paste(m_Context, m_Commands);
			if (ImGui::MenuItem("Duplicate", KeymapInput::GetShortcutText(KeymapActions::c_Duplicate), false, selected && editable))
				EditorActions::DuplicateSelection(m_Context, m_Commands);
			// Blender's Shift+R, also for a keymap without that chord.
			const bool repeatable = selected && editable && m_Context.GetViewport().CanRepeat(m_Context.GetUndoStack());
			if (ImGui::MenuItem("Repeat Last (Duplicate and Move)", KeymapInput::GetShortcutText(KeymapActions::c_RepeatLast), false, repeatable))
				EditorActions::RepeatLast(m_Context, m_Commands);
			UI::ItemTooltip(repeatable ? "Duplicate the selection again and move the copies as far as the last Shift+D moved them"
				: "Repeats a Shift+D duplicate and move right after it: duplicate and move something first");
			UI::ItemProbe::Record("Menu.Edit.RepeatLast", repeatable);
			if (ImGui::MenuItem("Rename", KeymapInput::GetShortcutText(KeymapActions::c_Rename), false, selected && editable))
				RenameEntity(m_Context.GetPrimarySelection().GetUUID());
			if (ImGui::MenuItem("Delete", KeymapInput::GetShortcutText(KeymapActions::c_Delete), false, selected && editable))
				EditorActions::DeleteSelection(m_Context, m_Commands);
			if (ImGui::MenuItem("Drop to Ground", KeymapInput::GetShortcutText(KeymapActions::c_DropToGround), false, selected && editable))
				EditorActions::DropSelectionToGround(m_Context, m_Commands);
			ImGui::Separator();
			if (ImGui::MenuItem("Select All", KeymapInput::GetShortcutText(KeymapActions::c_SelectAll)))
				EditorActions::SelectAll(m_Context);
			EditorActions::DrawSelectionMenuItems(m_Context, m_Commands, editable);
			// Blender's Menu Search (F3), where Blender lists it: every key action, panel and Preferences page by name.
			ImGui::Separator();
			if (ImGui::MenuItem("Search Actions...", KeymapInput::GetShortcutText(KeymapActions::c_SearchActions)))
				OpenActionSearch();
			UI::ItemProbe::Record("Menu.Edit.SearchActions");
			ImGui::EndMenu();
		}

		const bool viewMenu = ImGui::BeginMenu("View");
		UI::ItemProbe::Record("Menu.View");
		if (viewMenu)
		{
			m_Panels.DrawMenuItems();
			ImGui::Separator();
			const bool sceneLayout = ImGui::BeginMenu("Scene Layout");
			UI::ItemProbe::Record("Menu.View.SceneLayout");
			if (sceneLayout)
			{
				ViewportPanel::DrawLayoutMenuItems(m_Context, m_Commands, "Menu.View.Layout");
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Reset Layout"))
				m_ResetLayout = true;
			ImGui::Separator();
			// The picture to judge light by, which the Scene view's toolbar keeps at the end of its debug views. The tick turns the
			// view on and off; F9 flips to the normal picture and keeps the samples.
			SceneView& activeView = m_Context.GetViewport().GetActiveView();
			const std::string unavailable = GetPathTracedViewUnavailable();
			const bool pathTraced = activeView.GetSettings().DebugView == ViewportDebugView::PathTraced && !activeView.ShowsNormalPicture();
			if (ImGui::MenuItem("Path Traced Picture", KeymapInput::GetShortcutText(KeymapActions::c_FlipPathTraced), pathTraced, unavailable.empty()))
			{
				if (pathTraced)
					activeView.SetDebugView(ViewportDebugView::None);
				else
					activeView.FlipPathTraced();
				m_Panels.Focus(EditorPanels::c_Viewport);
			}
			UI::ItemTooltip(unavailable.empty() ? std::string("The Scene view with light followed as it truly travels: grainy at first, then clearing while nothing "
				"moves. The normal picture is what the game shows; this is what to compare it with. The key flips between the two and keeps the samples") : unavailable);
			UI::ItemProbe::Record("Menu.View.PathTraced", unavailable.empty(), 0, pathTraced ? "Checked" : "");
			// The Measure tool's rulers stay until cleared: here in every keymap (the Scene view's tool menu has it too).
			const bool rulers = !m_Context.GetViewport().GetRulers().empty();
			if (ImGui::MenuItem("Clear Rulers", nullptr, false, rulers))
				RunEditorCommand(m_Context, m_Commands, "viewport.clearRulers", nlohmann::json::object());
			UI::ItemTooltip("Remove the edited scene's rulers (the Measure tool's); a view's menu hides them instead (Rulers)");
			UI::ItemProbe::Record("Menu.View.ClearRulers", rulers);
			ImGui::EndMenu();
		}

		const bool entityMenu = ImGui::BeginMenu("Entity");
		UI::ItemProbe::Record("Menu.Entity");
		if (entityMenu)
		{
			SceneHierarchyPanel::DrawCreateMenu(m_Context, m_Commands, m_CommandRunner, UUID::Null());
			ImGui::Separator();
			// Copies of the selection in a row or a ring (entity.array), as Blender's Array modifier lays them out.
			const bool canArray = m_Context.GetPrimarySelection().IsValid() && m_Context.AcceptsEditShortcuts();
			static const std::string arrayLabel = fmt::format("{}  Array...", Icons::Grid3X3); // Built once: the menu is drawn every frame it is open
			if (ImGui::MenuItem(arrayLabel.c_str(), nullptr, false, canArray))
				m_ArrayDialog.Open(m_Context.GetSelection());
			UI::ItemProbe::Record("Menu.Entity.Array", canArray);
			JointConnectMenu::DrawMenus(m_Context, m_Commands, "Menu.Entity.Connect");
			ImGui::Separator();
			// The scene's navigation surface, baked as its Inspector's Bake button does (the menu is open: one look for a surface).
			const bool hasSurface = m_Context.HasProject() && FindNavMeshSurface(*m_Context.GetEditScene());
			const bool canBake = hasSurface && !m_Context.IsPlaying() && !m_Context.GetNavMesh().IsBaking();
			if (ImGui::MenuItem("Bake Navigation", KeymapInput::GetShortcutText(KeymapActions::c_BakeNavigation), false, canBake))
				RunEditorCommandDeferred(m_CommandRunner, m_Context, m_Commands, "navigation.bake", { { "scope", "stale" } });
			if (!hasSurface && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
				UI::Tooltip("Add a surface first: Create > Navigation > Surface");
			UI::ItemProbe::Record("Menu.Entity.BakeNavigation", canBake);
			ImGui::EndMenu();
		}

		const bool scriptsMenu = ImGui::BeginMenu("Scripts");
		UI::ItemProbe::Record("Menu.Scripts");
		if (scriptsMenu)
		{
			const bool building = m_Context.GetScriptBuilder().IsRunning();
			if (ImGui::MenuItem("Build Scripts", KeymapInput::GetShortcutText(KeymapActions::c_BuildScripts), false, m_Context.HasProject() && !building))
				BuildScripts();
			const Ref<ScriptEngine>& engine = m_Context.GetScriptEngine();
			if (ImGui::MenuItem("Reload Scripts", nullptr, false, m_Context.HasProject() && !building))
				RunEditorCommand(m_Context, m_Commands, "script.reload");
			if (ImGui::MenuItem("Create Script Build", nullptr, false, m_Context.HasProject()))
				RunEditorCommand(m_Context, m_Commands, "script.init", { { "example", true } });
			ImGui::Separator();
			if (ImGui::MenuItem("New Script...", nullptr, false, m_Context.HasProject()))
				ShowNewScriptDialog();
			if (ImGui::MenuItem("Open Scripts Folder", nullptr, false, m_Context.HasProject()))
				RunEditorCommand(m_Context, m_Commands, "script.open");
			if (ImGui::MenuItem("External Editor..."))
				ShowPreferencesDialog(ExternalEditor::c_SettingsSection);
			UI::ItemProbe::Record("Menu.Scripts.ExternalEditor");
			if (ImGui::MenuItem("Show Problems", nullptr, false, m_Context.HasProject()))
				m_Panels.Focus(EditorPanels::c_Problems);
			ImGui::Separator();
			if (engine && engine->IsModuleLoaded())
				ImGui::TextDisabled("%s: %zu classes, loaded %llu times", engine->GetModuleName().c_str(), engine->GetClasses().size(),
					static_cast<unsigned long long>(engine->GetLoadCount()));
			else
				ImGui::TextDisabled("No script module loaded");
			ImGui::EndMenu();
		}

		DrawHelpMenu();
		ImGui::EndMenuBar();
	}

	void EditorLayer::DrawHelpMenu()
	{
		const bool helpMenu = ImGui::BeginMenu("Help");
		UI::ItemProbe::Record("Menu.Help");
		if (helpMenu)
		{
			if (ImGui::MenuItem("Manual", KeymapInput::GetShortcutText(KeymapActions::c_OpenManual)))
				OpenManual();
			UI::ItemTooltip("The guides to every part of the editor, in your browser: a first hour, the words the editor uses, and a search");
			UI::ItemProbe::Record("Menu.Help.Manual");
			if (ImGui::MenuItem("Keyboard Shortcuts"))
				m_KeymapWindow.Open();
			UI::ItemProbe::Record("Menu.Help.KeyboardShortcuts");
			if (ImGui::MenuItem("About Strata"))
				ShowAboutDialog();
			// ImGui's demo is a reference for UI work, not part of the product: only with --imgui-demo.
			if (m_Options.ShowImGuiDemo)
				ImGui::MenuItem("ImGui Demo", nullptr, &m_ShowImGuiDemo);
			ImGui::EndMenu();
		}
	}

	void EditorLayer::DrawRecentMenu()
	{
		// The projects the launcher shows: without the open one, and without those its last look found missing (looking at
		// the files here would hold up the frame for a drive that is out of reach).
		const WelcomePanel* welcome = m_Panels.Get<WelcomePanel>(EditorPanels::c_Welcome);
		const Ref<Project>& open = m_Context.GetProject();
		std::filesystem::path chosen;
		size_t shown = 0;
		for (const RecentProject& project : m_Context.GetRecentProjects().GetAllProjects())
		{
			if (open && project.Path.lexically_normal() == open->GetProjectFile().lexically_normal())
				continue;
			if (welcome && welcome->IsKnownMissing(project.Path))
				continue;
			const std::string label = fmt::format("{}###Recent{}", project.Name, shown);
			if (ImGui::MenuItem(label.c_str()))
				chosen = project.Path;
			UI::ItemProbe::Record(fmt::format("Menu.File.Recent.{}", shown));
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				UI::Tooltip(UI::DisplayPath(project.Path));
			shown++;
		}
		if (shown == 0)
			ImGui::MenuItem("No recent projects", nullptr, false, false);
		if (!chosen.empty())
			OpenProjectFile(chosen);
	}

	void EditorLayer::DrawSampleMenu()
	{
		if (!m_SampleMenuRead)
		{
			m_SampleMenuRead = true;
			const EditorCommandResult result = m_Commands.Execute(m_Context, "project.samples", nlohmann::json::object(), CommandOrigin { CommandSource::UI });
			if (result.Success && result.Value.contains("samples"))
			{
				for (const nlohmann::json& sample : result.Value["samples"])
					m_SampleMenu.emplace_back(sample.value("id", ""), sample.value("name", ""));
			}
		}
		if (m_SampleMenu.empty())
			ImGui::MenuItem("No samples were installed", nullptr, false, false);
		for (const auto& [id, name] : m_SampleMenu)
		{
			if (ImGui::MenuItem((name + "...").c_str()))
				ShowOpenSampleDialog(id);
		}
	}

	void EditorLayer::DrawToolbar()
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float bandPadding = style.FramePadding.y;
		const float height = ImGui::GetFrameHeight() + bandPadding * 2.0f;

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.WindowPadding.x, bandPadding));
		ImGui::PushStyleColor(ImGuiCol_ChildBg, colors.Chrome);
		ImGui::BeginChild("MainToolbar", ImVec2(0.0f, height), ImGuiChildFlags_AlwaysUseWindowPadding,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar();

		// Transform tools at the left, play controls in the center, the script build at the right.
		// Its choices go through viewport.setSettings, as the person's (the activity journal shows them, replays repeat them).
		const nlohmann::json toolChange = UI::DrawTransformToolbar(m_Context.GetViewport().GetToolSettings());
		if (!toolChange.empty())
			RunEditorCommand(m_Context, m_Commands, "viewport.setSettings", toolChange);
		const float buttonSize = ImGui::GetFrameHeight();
		const float playWidth = buttonSize * 5.0f + style.ItemSpacing.x * 4.0f;
		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max((ImGui::GetWindowWidth() - playWidth) * 0.5f, ImGui::GetCursorPosX() + style.ItemSpacing.x * 2.0f));
		DrawPlayControls();
		DrawBuildControls();
		ImGui::EndChild();

		// A hairline closes the chrome band above the panels.
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, max.y - 1.0f), ImVec2(max.x, max.y - 1.0f), ImGui::GetColorU32(colors.Border));
	}

	void EditorLayer::DrawPlayControls()
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const SceneState state = m_Context.GetSceneState();
		const bool playing = m_Context.IsPlaying();
		const bool paused = m_Context.IsPaused();
		// A scene being opened replaces the edited one: play mode waits for it.
		const bool sceneLoading = m_Context.IsSceneLoading();

		// Play is the primary action while editing; while a mode runs, its button shows it in the mode's color.
		UI::ButtonStyle play;
		// Prefab edit mode shows a prefab alone, not a scene to play.
		const bool editingPrefab = m_Context.IsEditingPrefab();
		play.Enabled = !playing && !sceneLoading && !editingPrefab && m_Context.GetPlayBuildID() == 0;
		play.Primary = !playing;
		play.Active = state == SceneState::Play;
		play.ActiveColor = colors.PlayState.Play;
		const char* playTooltip = KeymapInput::WithShortcut("Play: run the scene with scripts, physics and audio; scripts that changed are built first",
			KeymapActions::c_Play);
		if (playing)
			playTooltip = "Playing";
		else if (sceneLoading)
			playTooltip = "A scene is being opened: play once it is open";
		else if (editingPrefab)
			playTooltip = "A prefab is being edited: go back to the scene to play (Back in the Hierarchy)";
		else if (m_Context.GetPlayBuildID() != 0)
			playTooltip = "Building the scripts to play (the status bar's pill cancels)";
		if (UI::ToolbarButton("Toolbar.Play", Icons::Play, nullptr, playTooltip, play))
			StartPlay();
		ImGui::SameLine();

		UI::ButtonStyle simulate;
		simulate.Enabled = !playing && !sceneLoading && !editingPrefab;
		simulate.Active = state == SceneState::Simulate;
		simulate.ActiveColor = colors.PlayState.Simulate;
		if (UI::ToolbarButton("Toolbar.Simulate", Icons::Atom, nullptr, "Simulate: run the scene's physics only", simulate))
			RunEditorCommand(m_Context, m_Commands, "play.simulate");
		ImGui::SameLine();

		UI::ButtonStyle pause;
		pause.Enabled = playing;
		pause.Active = paused;
		pause.ActiveColor = colors.PlayState.Paused;
		if (UI::ToolbarButton("Toolbar.Pause", Icons::Pause, nullptr, paused ? "Resume" : "Pause", pause))
			RunEditorCommand(m_Context, m_Commands, "play.pause", { { "paused", !paused } });
		ImGui::SameLine();

		UI::ButtonStyle step;
		step.Enabled = paused;
		if (UI::ToolbarButton("Toolbar.Step", Icons::StepForward, nullptr, "Step one fixed update while paused", step))
			// One step over the next frame: the button need not wait for it.
			RunEditorCommand(m_Context, m_Commands, "play.step", { { "wait", false } });
		ImGui::SameLine();

		UI::ButtonStyle stop;
		stop.Enabled = playing;
		if (UI::ToolbarButton("Toolbar.Stop", Icons::Square, nullptr, KeymapInput::WithShortcut("Stop and return to the edited scene", KeymapActions::c_Play), stop))
			StopPlay();
		DrawPlayClock();
	}

	void EditorLayer::DrawPlayClock()
	{
		// The game's own time base while it runs or is paused, the one play.step and simulated input count in: game time,
		// fixed steps run and the fixed rate ("12.35 s · step 741 · 60 Hz"). Formatted in place: it changes every frame.
		const Ref<Scene>& scene = m_Context.GetActiveScene();
		if (!m_Context.IsPlaying() || !scene)
			return;
		std::array<char, 96> text {};
		const size_t length = FormatPlayClock(text.data(), text.size() - 1, m_Context.GetFixedStepCount(), scene->GetFixedTimestep());
		text[length] = '\0';
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
		ImGui::TextUnformatted(text.data());
		ImGui::PopStyleColor();
		UI::ItemProbe::Record("Toolbar.PlayClock", true, 0, text.data());
		if (ImGui::IsItemHovered() && UI::IsTooltipDue())
			UI::Tooltip("Game time since Play, the fixed updates the game has run, and how many it runs per second");
	}

	size_t EditorLayer::FormatPlayClock(char* buffer, size_t capacity, uint64_t steps, float timestep)
	{
		// The steps' own time (the editor's count goes on across the scenes a game switches to, as play.step's does; a scene's
		// clock starts again with each), as minutes and seconds from a minute on. The rate is per second, rounded.
		// In whole hundredths first, so that 59.999 s reads 1:00.00 and never 0:60.00.
		const uint64_t hundredths = static_cast<uint64_t>(std::llround(static_cast<double>(steps) * static_cast<double>(timestep) * 100.0));
		const long rate = timestep > 0.0f ? std::lround(1.0 / static_cast<double>(timestep)) : 0;
		const uint64_t minutes = hundredths / 6000;
		const double seconds = static_cast<double>(hundredths % 6000) / 100.0;
		const fmt::format_to_n_result<char*> written = minutes == 0
			? fmt::format_to_n(buffer, capacity, "{:.2f} s \xC2\xB7 step {} \xC2\xB7 {} Hz", seconds, steps, rate)
			: fmt::format_to_n(buffer, capacity, "{}:{:05.2f} \xC2\xB7 step {} \xC2\xB7 {} Hz", minutes, seconds, steps, rate);
		return static_cast<size_t>(written.out - buffer);
	}

	void EditorLayer::DrawBuildControls()
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		const ScriptBuilder& builder = m_Context.GetScriptBuilder();
		const bool building = builder.IsRunning();
		const bool failed = !building && builder.GetLastResult().ID != 0 && !builder.GetLastResult().Success && !builder.GetLastResult().Cancelled;

		const std::string label = building ? fmt::format("Building {:.0f} s", builder.GetElapsedSeconds()) : std::string("Build Scripts");
		const char* icon = building ? Icons::LoaderCircle : (failed ? Icons::CircleAlert : Icons::Hammer);
		UI::ButtonStyle buildStyle;
		buildStyle.Enabled = m_Context.HasProject() && !building;
		buildStyle.Active = building || failed;
		buildStyle.ActiveColor = building ? colors.Info : colors.Error;
		const char* tooltip = KeymapInput::WithShortcut(failed ? "The last build failed (see the Console): build the scripts again"
			: "Build the project's scripts and hot-reload them", KeymapActions::c_BuildScripts);

		// Export: the game's progress while it is written.
		const Ref<GameExport>& exporter = m_Context.GetGameExport();
		const bool exporting = exporter && !exporter->IsFinished();
		const std::string exportLabel = exporting ? fmt::format("Exporting {:.0f}%", std::floor(exporter->GetProgress() * 100.0f)) : std::string("Export");
		const char* exportIcon = exporting ? Icons::LoaderCircle : Icons::PackageOpen;
		UI::ButtonStyle exportStyle;
		exportStyle.Enabled = m_Context.HasProject();
		exportStyle.Active = exporting;
		exportStyle.ActiveColor = colors.Info;

		// Right-aligned: Export, then Build Scripts.
		auto buttonWidth = [&style](const char* buttonIcon, const std::string& buttonLabel)
		{
			return style.FramePadding.x * 2.0f + ImGui::CalcTextSize(buttonIcon).x + style.ItemInnerSpacing.x + ImGui::CalcTextSize(buttonLabel.c_str()).x;
		};
		const float width = buttonWidth(exportIcon, exportLabel) + style.ItemSpacing.x + buttonWidth(icon, label);
		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max(ImGui::GetWindowWidth() - style.WindowPadding.x - width, ImGui::GetCursorPosX()));
		if (UI::ToolbarButton("Toolbar.Export", exportIcon, exportLabel.c_str(), exporting ? "Show the running export" : "Export the project as a playable game",
			exportStyle))
		{
			ShowExportDialog();
		}
		ImGui::SameLine();
		if (UI::ToolbarButton("Toolbar.BuildScripts", icon, label.c_str(), tooltip, buildStyle))
			BuildScripts();
	}

	void EditorLayer::ShowExportDialog()
	{
		EditorPanelContext panelContext = MakePanelContext();
		m_ExportDialog.Open(panelContext);
	}

	void EditorLayer::ShowPreferencesDialog(const std::string& section)
	{
		m_PreferencesDialog.Open(section);
	}

	void EditorLayer::ShowProjectSettings(const std::string& page, const std::string& field)
	{
		if (ProjectSettingsPanel* panel = m_Panels.Get<ProjectSettingsPanel>(EditorPanels::c_ProjectSettings))
			panel->Select(page, field);
		m_Panels.Focus(EditorPanels::c_ProjectSettings);
	}

	void EditorLayer::DrawStatusBar()
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();

		// Play state.
		const SceneState state = m_Context.GetSceneState();
		const bool paused = m_Context.IsPaused();
		const char* stateIcon = paused ? Icons::Pause : (state == SceneState::Play ? Icons::Play : (state == SceneState::Simulate ? Icons::Atom : Icons::PencilRuler));
		const std::string_view stateText = paused ? "Paused" : (state == SceneState::Play ? "Playing" : (state == SceneState::Simulate ? "Simulating" : "Editing"));
		const ImVec4& stateColor = paused ? colors.PlayState.Paused
			: (state == SceneState::Play ? colors.PlayState.Play : (state == SceneState::Simulate ? colors.PlayState.Simulate : colors.PlayState.Edit));

		// Every stream of work has a pill, and in a narrow window (about 1,000 points: 1600 pixels at 150%) their full texts do
		// not all fit side by side: then the pills show compact texts (the details go to their tooltips). Decided from the width
		// the full texts took in the previous frame; they grow back once the full texts fit with a margin.
		const float available = ImGui::GetContentRegionAvail().x;
		if (m_StatusBarFullWidth > available)
			m_StatusBarCompact = true;
		else if (m_StatusBarFullWidth <= available - ImGui::GetFontSize() * c_StatusBarMarginFontSizes)
			m_StatusBarCompact = false;
		m_StatusBarFullWidth = 0.0f;

		// Prefab edit mode: what is edited is a prefab, alone.
		if (state == SceneState::Edit && m_Context.IsEditingPrefab())
		{
			UI::Pill("Status.PlayState", Icons::Package, StatusPillText(Icons::Package, "Editing prefab"), stateColor,
				fmt::format("Prefab edit mode: the prefab '{}' alone, the scene '{}' waiting behind it. Back in the Hierarchy returns to the scene.",
					m_Context.GetEditScene()->GetName(), m_Context.GetParkedScene()->GetName()).c_str());
		}
		else
		{
			// In slots as wide as the widest state, so that Play moves no pill after it.
			float iconWidth = 0.0f;
			for (const char* icon : { Icons::Pause, Icons::Play, Icons::Atom, Icons::PencilRuler })
				iconWidth = std::max(iconWidth, ImGui::CalcTextSize(icon).x);
			float textWidth = 0.0f;
			for (const char* text : { "Paused", "Playing", "Simulating", "Editing" })
				textWidth = std::max(textWidth, ImGui::CalcTextSize(text).x);
			const std::array<UI::TextSlot, 1> slots = { UI::TextSlot { stateText, textWidth } };
			CountStatusPill(UI::CalcPillWidth(stateIcon, slots, iconWidth)); // It has no shorter text
			UI::Pill("Status.PlayState", stateIcon, slots, stateColor, "The scene's state: changes made while it runs are discarded when it stops", iconWidth);
		}

		ImGui::SameLine();
		// The pills that always show come first and those that come and go after them, so that nothing a person looks at moves
		// when one does; last what happens for a moment (a scan, a scene that opens, imports, saves), which comes most often.
		DrawFramePill();
		DrawAssetsPill();
		ImGui::SameLine();
		bool showConsole = DrawAutomationPill();
		ImGui::SameLine();
		showConsole |= DrawScriptsPill();
		DrawPhysicsPill();

		// Keys a tool holds stay down after it disconnects: show them, with a way out that does not need the tool.
		if (const SimulatedInput& simulated = m_Context.GetSimulatedInput(); simulated.HasHolds())
		{
			ImGui::SameLine();
			const std::string held = simulated.DescribeHolds();
			const std::string text = "Holds " + held;
			const std::string compact = fmt::format("{} held", simulated.GetHeldCount());
			const bool clicked = UI::Pill("Status.InputHolds", Icons::Keyboard, StatusPillText(Icons::Keyboard, text, compact), colors.Warning);
			if (UI::IsTooltipDue())
			{
				UI::Tooltip(fmt::format("Held: {}.\nKeys, buttons and input actions a tool holds down in the running game (input.* commands). They stay down until "
					"the tool releases them, also after it disconnected, or until play stops. Click to release them all.", held));
			}
			if (clicked)
				RunEditorCommand(m_Context, m_Commands, "input.releaseAll", { { "wait", false } });
		}

		// Unread errors.
		const ConsolePanel* console = m_Panels.Get<ConsolePanel>(EditorPanels::c_Console);
		if (const uint32_t errors = console ? console->GetUnreadErrors() : 0; errors > 0)
		{
			ImGui::SameLine();
			const std::string text = fmt::format("{} {}", errors, errors == 1 ? "error" : "errors");
			showConsole |= UI::Pill("Status.Errors", Icons::CircleAlert, StatusPillText(Icons::CircleAlert, text), colors.Error,
				"Errors logged since the Console was last viewed: click to open it");
		}
		if (showConsole)
			m_Panels.Focus(EditorPanels::c_Console);

		const float pillsEnd = ImGui::GetItemRectMax().x;
		DrawLoadingPill();
		DrawSavingPill();
		DrawKeyHints(pillsEnd);
	}

	bool EditorLayer::IsViewOperationRunning()
	{
		for (size_t index = 0; index < m_Panels.GetCount(); index++)
		{
			ViewportPanel* view = dynamic_cast<ViewportPanel*>(m_Panels.Find(m_Panels.GetDescriptor(index).Id));
			if (!view)
				continue;
			for (const Scope<ViewportTool>& tool : view->GetTools())
			{
				if (tool->IsActive())
					return true;
			}
		}
		return false;
	}

	KeymapHintArea EditorLayer::FindKeymapHintArea()
	{
		// A tool's operation takes the view's keys until it ends: its keys, wherever the mouse went.
		for (size_t index = 0; index < m_Panels.GetCount(); index++)
		{
			ViewportPanel* view = dynamic_cast<ViewportPanel*>(m_Panels.Find(m_Panels.GetDescriptor(index).Id));
			if (!view)
				continue;
			// Every view of the layout has its own tools: the one whose operation runs.
			for (uint32_t slot = 1; slot <= EditorViewport::c_MaxViews; slot++)
			{
				for (const Scope<ViewportTool>& tool : view->GetTools(slot))
				{
					if (!tool->IsActive())
						continue;
					if (dynamic_cast<const ViewportModalTool*>(tool.get()))
						return KeymapHintArea::ModalTransform;
					if (dynamic_cast<const ViewportGizmoTool*>(tool.get()))
						return KeymapHintArea::GizmoDrag;
					if (dynamic_cast<const ViewportResizeTool*>(tool.get()))
						return KeymapHintArea::ResizeDrag;
					if (dynamic_cast<const ViewportMeasureTool*>(tool.get()))
						return KeymapHintArea::Measure;
				}
			}
			// A box being dragged (or Blender's B waiting): its modifiers and the way out.
			if (view->IsBoxSelecting())
				return KeymapHintArea::BoxSelect;
		}

		// The panel whose window is under the mouse (its children included): the id after "###" in its window's name.
		const ImGuiContext& imgui = *ImGui::GetCurrentContext();
		const ImGuiWindow* hovered = imgui.HoveredWindow ? imgui.HoveredWindow->RootWindow : nullptr;
		if (!hovered || !hovered->Name)
			return KeymapHintArea::None;
		const std::string_view name = hovered->Name;
		const size_t marker = name.rfind("###");
		if (marker == std::string_view::npos)
			return KeymapHintArea::None;
		const std::string_view id = name.substr(marker + 3);
		if (id == EditorPanels::c_Viewport)
		{
			// The view under the mouse: a locked one pans where the others orbit and fly.
			const ViewportPanel* view = m_Panels.Get<ViewportPanel>(EditorPanels::c_Viewport);
			const uint32_t slot = view ? view->GetHoveredSlot() : 0;
			// The Measure tool takes the left drag: its keys, not selection's.
			if (m_Context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Measure && !KeymapInput::IsDragging(KeymapActions::c_Fly))
				return KeymapHintArea::Measure;
			if (slot != 0 && m_Context.GetViewport().GetView(slot).GetCamera().IsRotationLocked())
				return KeymapHintArea::SceneViewLocked;
			return KeymapInput::IsDragging(KeymapActions::c_Fly) ? KeymapHintArea::SceneViewFlying : KeymapHintArea::SceneView;
		}
		if (id == EditorPanels::c_Game)
			return KeymapHintArea::GameView;
		if (id == EditorPanels::c_Hierarchy)
			return KeymapHintArea::Hierarchy;
		if (id == EditorPanels::c_ContentBrowser)
			return KeymapHintArea::ContentBrowser;
		if (id == EditorPanels::c_ClipTimeline)
			return KeymapHintArea::Timeline;
		if (id == EditorPanels::c_AnimationGraph)
			return KeymapHintArea::Graph;
		if (id == EditorPanels::c_Performance)
			return KeymapHintArea::Performance;
		return KeymapHintArea::None;
	}

	void EditorLayer::DrawKeyHints(float pillsEnd)
	{
		const KeymapHintArea area = FindKeymapHintArea();
		const EditorKeymap& keymap = m_Context.GetKeymap();
		const std::string& text = m_KeyHints.GetText(keymap, area);
		if (text.empty())
			return;
		const float gap = ImGui::GetStyle().ItemSpacing.x * 4.0f;
		const float momentPillsEnd = ImGui::GetItemRectMax().x;
		ImGui::SameLine(0.0f, gap);
		const std::vector<size_t>& ends = m_KeyHints.GetEntryEnds(keymap, area);
		if (area != m_KeyHintWidthsArea || keymap.GetVersion() != m_KeyHintWidthsVersion || ImGui::GetFontSize() != m_KeyHintWidthsFontSize
			|| m_KeyHintWidths.size() != ends.size())
		{
			m_KeyHintWidths.clear();
			for (size_t end : ends)
				m_KeyHintWidths.push_back(ImGui::CalcTextSize(text.data(), text.data() + end).x);
			m_KeyHintWidthsArea = area;
			m_KeyHintWidthsVersion = keymap.GetVersion();
			m_KeyHintWidthsFontSize = ImGui::GetFontSize();
		}
		// As many entries as fit at the right of the pills that stay and of a slot for those that come for a moment: which ones,
		// and where, never follows a scan or a save. Where the slot leaves room for none (a narrow window), without it.
		const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
		const std::array<UI::TextSlot, 3> loading = { UI::TextSlot { "Opening scene " }, UI::TextSlot { "", UI::CalcDigitsWidth(c_StatusPillPercent) },
			UI::TextSlot { "%" } };
		const float slot = ImGui::GetStyle().ItemSpacing.x + UI::CalcPillWidth(Icons::LoaderCircle, loading);
		size_t count = 0;
		for (const float room : { right - pillsEnd - gap - slot, right - pillsEnd - gap })
		{
			while (count < ends.size() && m_KeyHintWidths[count] <= room)
				count++;
			if (count > 0)
				break;
		}
		if (count == 0)
			return;
		// A longer pill, or a second one, covers the entries it reaches: they are left out until it goes, and the others stay.
		const float left = right - m_KeyHintWidths[count - 1];
		size_t first = 0;
		size_t begin = 0;
		float visibleLeft = left;
		while (first < count && visibleLeft < momentPillsEnd + gap)
		{
			begin = ends[first++] + std::string_view(KeymapHints::c_Separator).size();
			if (first < count)
				visibleLeft = left + ImGui::CalcTextSize(text.data(), text.data() + begin).x;
		}
		if (first == count)
			return;
		ImGui::SetCursorScreenPos(ImVec2(left, ImGui::GetCursorScreenPos().y));
		ImGui::AlignTextToFramePadding();
		ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
		const ImVec2 clipMin(visibleLeft, ImGui::GetWindowPos().y);
		ImGui::PushClipRect(clipMin, ImVec2(right, clipMin.y + ImGui::GetWindowSize().y), true);
		ImGui::TextUnformatted(text.data(), text.data() + ends[count - 1]);
		ImGui::PopClipRect();
		ImGui::PopStyleColor();
		UI::ItemProbe::RecordRect("Status.KeyHints", ImVec2(visibleLeft, ImGui::GetItemRectMin().y), ImGui::GetItemRectMax(), true, 0,
			std::string_view(text.data() + begin, ends[count - 1] - begin));
	}

	std::string_view EditorLayer::StatusPillText(const char* icon, std::string_view text, std::string_view compact)
	{
		const bool showCompact = CountStatusPill(UI::CalcPillWidth(icon, text));
		return showCompact && !compact.empty() ? compact : text;
	}

	bool EditorLayer::CountStatusPill(float fullWidth)
	{
		if (m_StatusBarFullWidth > 0.0f)
			m_StatusBarFullWidth += ImGui::GetStyle().ItemSpacing.x;
		m_StatusBarFullWidth += fullWidth;
		return m_StatusBarCompact;
	}

	void EditorLayer::DrawFramePill()
	{
		// Frame time: what a frame takes to run, not the interval the idle frame rate cap stretches it to; then the jobs the
		// worker, I/O and background threads have in hand (averaged over the last second, so the count does not flicker).
		// The pill keeps one width whatever its numbers show, so that the pills after it stay in place while the frame rate goes
		// between the idle and the full rate: each number is right-aligned in a slot as wide as the widest it shows, the word
		// after the jobs in one as wide as "jobs", and idle is told by the icon (in a slot as wide as the wider of the two),
		// not by a word that comes and goes.
		const PerformancePanel* performance = m_Panels.Get<PerformancePanel>(EditorPanels::c_Performance);
		const std::string milliseconds = fmt::format("{:.1f}", m_FrameStats.WorkMilliseconds);
		const std::string framesPerSecond = fmt::format("{:.0f}", m_FrameStats.FramesPerSecond);
		const long jobs = performance ? std::lround(performance->GetAverageJobsInFlight()) : 0;
		const std::string jobCount = fmt::format("{}", jobs);
		// The numbers record where they are drawn (Status.Frame.*), so tests see them end in place as they change.
		const std::array<UI::TextSlot, 8> slots = {
			UI::TextSlot { milliseconds, UI::CalcDigitsWidth(c_FramePillMilliseconds), true, "Status.Frame.Milliseconds" },
			UI::TextSlot { " ms" },
			UI::TextSlot { c_Separator },
			UI::TextSlot { framesPerSecond, UI::CalcDigitsWidth(c_FramePillFramesPerSecond), true, "Status.Frame.FPS" },
			UI::TextSlot { " FPS" },
			UI::TextSlot { c_Separator },
			UI::TextSlot { jobCount, UI::CalcDigitsWidth(c_FramePillJobs), true, "Status.Frame.Jobs" },
			UI::TextSlot { jobs == 1 ? " job" : " jobs", ImGui::CalcTextSize(" jobs").x }
		};
		// Without the Performance panel, which counts the jobs, the compact form is all there is.
		const std::span<const UI::TextSlot> compact(slots.data(), c_FramePillCompactSlots);
		const std::span<const UI::TextSlot> full = performance ? std::span<const UI::TextSlot>(slots) : compact;
		const char* icon = m_FrameStats.Idle ? Icons::Moon : Icons::Gauge;
		const float iconWidth = std::max(ImGui::CalcTextSize(Icons::Gauge).x, ImGui::CalcTextSize(Icons::Moon).x);
		const bool showCompact = CountStatusPill(UI::CalcPillWidth(icon, full, iconWidth));
		const bool clicked = UI::Pill("Status.Frame", icon, showCompact ? compact : full, UI::GetThemeColors().TextSecondary, nullptr, iconWidth);
		// The icon that tells idle from the full rate, for tests (the pill's probe records its text).
		UI::ItemProbe::Record("Status.FrameIcon", true, 0, icon);
		// Written only while it shows: the status bar is drawn every frame.
		if (UI::IsTooltipDue())
		{
			std::string tooltip = "Frame time (what a frame takes to run, without waiting for the next one) and frame rate. While nothing happens the "
				"editor idles: it redraws less often (the gauge turns into a moon) and returns to the full rate on input.";
			if (performance)
			{
				const JobSystemStats& stats = performance->GetJobStats();
				tooltip += fmt::format("\nJobs running or queued on the {} worker, {} I/O and {} background threads, averaged over the last {} frames (now {} "
					"running, {} queued). Click to see where the frames go (Performance).", stats.Workers.Threads, stats.IO.Threads, stats.Background.Threads,
					PerformancePanel::c_JobSamples, stats.Workers.RunningJobs + stats.IO.RunningJobs + stats.Background.RunningJobs,
					stats.Workers.QueuedJobs + stats.IO.QueuedJobs + stats.Background.QueuedJobs);
			}
			// What paces the frames, of the last two seconds' frames: summarized only while the tooltip shows.
			tooltip += "\n" + PerformancePanel::DescribeBound(FrameProfiler::Get().Summarize(c_FramePillBoundFrames));
			// The state now, on the last line: the editor goes idle while the pointer rests on the pill, and a line that changed at
			// the top would move the lines being read.
			tooltip += m_FrameStats.Idle ? "\nNow: idle (the moon), redrawing less often until input." : "\nNow: at the full rate (the gauge).";
			UI::Tooltip(tooltip);
			UI::ItemProbe::Record("Status.FrameTooltip", true, 0, tooltip);
		}
		if (clicked)
			m_Panels.Focus(EditorPanels::c_Performance);
	}

	void EditorLayer::DrawPhysicsPill()
	{
		// Only a world at its growth limit leaves bodies without collision (others grow before their next step): rare, and
		// something to fix. The Streaming panel reads the running game's capacity once per frame.
		StreamingPanel* streaming = m_Panels.Get<StreamingPanel>(EditorPanels::c_Streaming);
		if (!streaming || !streaming->GetPhysics() || streaming->GetPhysics()->WaitingForSlot == 0)
			return;
		const PhysicsCapacityInfo& physics = *streaming->GetPhysics();
		const std::string text = fmt::format("{} {} without collision", physics.WaitingForSlot, physics.WaitingForSlot == 1 ? "body" : "bodies");
		const std::string compact = fmt::format("{} no collision", physics.WaitingForSlot);
		ImGui::SameLine();
		const bool clicked = UI::Pill("Status.Physics", Icons::CircleAlert, StatusPillText(Icons::CircleAlert, text, compact), UI::GetThemeColors().Error);
		if (UI::IsTooltipDue())
		{
			UI::Tooltip(fmt::format("{} bodies of the running game have no collision: its physics world is at its growth limit of {} bodies "
				"(PhysicsSettings::GrowthLimit), so they wait until bodies are removed. Click to see the world's capacity (Streaming, Physics).",
				physics.WaitingForSlot, physics.MaxBodies));
		}
		if (clicked)
		{
			streaming->RevealPhysics();
			m_Panels.Focus(EditorPanels::c_Streaming);
		}
	}

	void EditorLayer::DrawAssetsPill()
	{
		// The streaming panel takes the statistics once per frame, also while it is closed; without it, nothing to show.
		const StreamingPanel* streaming = m_Panels.Get<StreamingPanel>(EditorPanels::c_Streaming);
		if (!m_Context.GetAssetManager() || !streaming || !streaming->GetStats())
			return;
		const AssetManagerStats& stats = *streaming->GetStats();
		// The memory of the pool closest to (or furthest over) its budget, which also gives the pill its color; all loaded
		// memory when no pool has a budget (no device).
		const std::optional<AssetMemoryPool> shownPool = GetMostPressuredPool(stats);
		const BudgetPressure pressure = GetWorstPoolPressure(stats);
		// The numbers change as assets stream (a camera that moves, a world's cells), so the pill keeps one width and the pills
		// after it stay in place: the counts are right-aligned in slots as wide as the registered assets' count (at least
		// c_AssetsPillCount: a scan and imports register assets as they go), the memory in
		// use in one as wide as the largest budget, the pool's name and the budget in slots as wide as the widest of theirs.
		const std::string ready = fmt::format("{}", stats.LoadedAssets);
		const std::string loading = fmt::format("{}", stats.LoadingAssets);
		const float countWidth = UI::CalcCountWidth(std::max<uint64_t>(stats.RegisteredAssets, c_AssetsPillCount));
		uint64_t largestBudgetMB = 0;
		for (AssetMemoryPool pool : c_AssetMemoryPools)
		{
			const uint64_t budget = stats.Budgets.GetPoolBudget(pool);
			if (budget != AssetResidencyBudgets::c_Unlimited)
				largestBudgetMB = std::max(largestBudgetMB, static_cast<uint64_t>(std::llround(static_cast<double>(budget) / c_BytesPerMB)));
		}
		float poolNameWidth = 0.0f;
		for (AssetMemoryPool pool : c_AssetMemoryPools)
			poolNameWidth = std::max(poolNameWidth, ImGui::CalcTextSize(GetMemoryPoolShortName(pool)).x);
		std::string usedMB;
		std::string budgetMB;
		if (shownPool)
		{
			usedMB = fmt::format("{:.0f}", static_cast<double>(GetPoolBytes(stats.Resident, *shownPool)) / c_BytesPerMB);
			budgetMB = fmt::format("{:.0f} MB", static_cast<double>(stats.Budgets.GetPoolBudget(*shownPool)) / c_BytesPerMB);
		}
		else
		{
			usedMB = fmt::format("{:.1f}", static_cast<double>(stats.LoadedMemory) / c_BytesPerMB);
		}
		std::array<UI::TextSlot, 11> slots = {
			UI::TextSlot { ready, countWidth, true },
			UI::TextSlot { " ready" },
			UI::TextSlot { c_Separator },
			UI::TextSlot { loading, countWidth, true },
			UI::TextSlot { " streaming" },
			UI::TextSlot { c_Separator }
		};
		// Compact, without the memory (the tooltip lists every pool; the color still says how full the budgets are).
		constexpr size_t compactSlots = 5;
		size_t slotCount = compactSlots + 1;
		if (shownPool)
		{
			slots[slotCount++] = UI::TextSlot { GetMemoryPoolShortName(*shownPool), poolNameWidth, true };
			slots[slotCount++] = UI::TextSlot { " " };
			slots[slotCount++] = UI::TextSlot { usedMB, UI::CalcCountWidth(largestBudgetMB), true };
			slots[slotCount++] = UI::TextSlot { "/" };
			slots[slotCount++] = UI::TextSlot { budgetMB, UI::CalcCountWidth(largestBudgetMB) + ImGui::CalcTextSize(" MB").x };
		}
		else
		{
			slots[slotCount++] = UI::TextSlot { usedMB, UI::CalcDigitsWidth(c_AssetsPillMegabytes), true };
			slots[slotCount++] = UI::TextSlot { " MB" };
		}
		const std::span<const UI::TextSlot> full(slots.data(), slotCount);
		const std::span<const UI::TextSlot> compact(slots.data(), compactSlots);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		// Failures matter most; then how full the budgets are (a comfortable budget is no news).
		const ImVec4& color = stats.FailedAssets > 0 ? colors.Error
			: (pressure == BudgetPressure::High || pressure == BudgetPressure::Over ? GetBudgetPressureColor(pressure) : colors.TextSecondary);
		ImGui::SameLine();
		const bool showCompact = CountStatusPill(UI::CalcPillWidth(Icons::Package, full));
		const bool clicked = UI::Pill("Status.Assets", Icons::Package, showCompact ? compact : full, color);
		// Written only while it shows: the status bar is drawn every frame.
		if (UI::IsTooltipDue())
		{
			std::string tooltip = stats.FailedAssets > 0 ? fmt::format("{} assets failed to load (see the Console or the Streaming panel).", stats.FailedAssets)
				: fmt::format("Assets ready and streaming in; {} are registered.", stats.RegisteredAssets);
			if (!shownPool)
			{
				tooltip += fmt::format(" Loaded assets use {}; the pools have no budgets (no graphics device).", FormatMegabytes(stats.LoadedMemory));
			}
			else
			{
				tooltip += fmt::format(" Shown: {}, the pool closest to its budget{}.", GetMemoryPoolName(*shownPool),
					pressure == BudgetPressure::Over ? " (over it: what is in use stays resident)" : (pressure == BudgetPressure::High ? " (close to it)" : ""));
				for (AssetMemoryPool pool : c_AssetMemoryPools)
				{
					const uint64_t used = GetPoolBytes(stats.Resident, pool);
					const uint64_t budget = stats.Budgets.GetPoolBudget(pool);
					tooltip += budget == AssetResidencyBudgets::c_Unlimited ? fmt::format("\n{}: {} (no budget)", GetMemoryPoolName(pool), FormatMegabytes(used))
						: fmt::format("\n{}: {} of {}", GetMemoryPoolName(pool), FormatMegabytes(used), FormatMegabytes(budget));
				}
			}
			tooltip += "\nClick to open the Streaming panel.";
			UI::Tooltip(tooltip);
		}
		if (clicked)
			m_Panels.Focus(EditorPanels::c_Streaming);
	}

	bool EditorLayer::FitsStatusBar(float width)
	{
		return width <= ImGui::GetContentRegionAvail().x;
	}

	void EditorLayer::DrawLoadingPill()
	{
		const EditorAssetManager* assets = m_Context.GetAssetManager();
		if (!assets)
			return;
		// The project's assets being scanned in the background come first: what needs them waits for it, also the start scene.
		const std::optional<AssetScanProgress> scan = m_Context.GetAssetScanProgress();
		// A scene being opened (scene.open, a project's start scene) loads with everything it uses: the largest load while it
		// lasts. Its progress counts its document as it is read, then what it uses in bytes.
		const bool opening = m_Context.IsSceneLoading() && !m_Context.IsScanningAssets();
		// Imports in the background (a project opened with assets to import): their assets stream in once they finish.
		const uint32_t importing = assets->GetPendingImportCount();
		m_LoadingPillImports = importing > 0 ? std::max(m_LoadingPillImports, importing) : 0;
		if (!scan && !opening && importing == 0)
			return;

		// The numbers in slots of their own, as wide as they get, so that the pill keeps its width while they count.
		const std::string scanText = scan ? FormatAssetScan(*scan) : std::string();
		std::string scanPattern = scan ? FormatAssetScan({ scan->Phase, std::max<uint64_t>(scan->Total, c_AssetsPillCount), scan->Total }) : std::string();
		std::replace_if(scanPattern.begin(), scanPattern.end(), [](char character) { return character >= '0' && character <= '9'; }, '0');
		const std::string percent = fmt::format("{:.0f}", std::floor(m_Context.GetSceneLoadStatus().Progress * 100.0f));
		const float percentWidth = UI::CalcDigitsWidth(c_StatusPillPercent);
		const std::string imports = fmt::format("{}", importing);
		const float importsWidth = UI::CalcCountWidth(m_LoadingPillImports);
		std::vector<UI::TextSlot> full;
		std::vector<UI::TextSlot> compact; // The first of them alone
		if (scan)
		{
			full.push_back({ scanText, UI::CalcDigitsWidth(scanPattern) });
			compact.push_back({ "Scanning" });
		}
		else if (opening)
		{
			full = { { "Opening scene " }, { percent, percentWidth, true }, { "%" } };
			compact = { { "Opening " }, { percent, percentWidth, true }, { "%" } };
		}
		if (importing > 0)
		{
			if (!full.empty())
				full.push_back({ c_Separator });
			for (std::vector<UI::TextSlot>* slots : { &full, &compact })
			{
				if (slots == &compact && !compact.empty())
					continue;
				slots->push_back({ imports, importsWidth, true });
				slots->push_back({ " importing" });
			}
		}
		ImGui::SameLine();
		// Not counted among the pills that decide on compact texts (CountStatusPill): those would change as this one comes and
		// goes. It takes what room they leave.
		const bool showFull = FitsStatusBar(UI::CalcPillWidth(Icons::LoaderCircle, full));
		const bool clicked = UI::Pill("Status.Loading", Icons::LoaderCircle, showFull ? full : compact, UI::GetThemeColors().Info);
		if (UI::IsTooltipDue())
		{
			std::string tooltip;
			if (scan)
			{
				tooltip += "The project's assets are being scanned: edits, asset commands and the start scene wait until every asset is "
					"registered.\n";
			}
			if (importing > 0)
			{
				tooltip += fmt::format("{} {} importing in the background: {} once imported.\n", importing, importing == 1 ? "asset is" : "assets are",
					importing == 1 ? "it loads" : "they load");
			}
			if (m_Context.IsSceneLoading())
			{
				const EditorSceneLoadStatus& load = m_Context.GetSceneLoadStatus();
				tooltip += fmt::format("A scene is being opened ({:.0f}% of it and what it uses is in; {}); it replaces the edited scene once all of it is.\n",
					std::floor(load.Progress * 100.0f), load.State == SceneLoadState::LoadingScene ? "its document is being read"
					: load.State == SceneLoadState::Preparing ? "its view is being prepared" : "what it uses is loading");
			}
			UI::Tooltip(tooltip + "Click to open the Streaming panel.");
		}
		if (clicked)
			m_Panels.Focus(EditorPanels::c_Streaming);
	}

	void EditorLayer::DrawSavingPill()
	{
		// The documents' saves: the project file's writes take a moment, and one that fails posts a notification.
		const std::vector<DocumentSaveStatus> saves = m_Context.GetSaveStatuses();
		if (saves.empty())
			return;
		const DocumentSaveStatus& first = saves.front();
		// The percent right-aligned in a slot of its own, so the pills after it stay in place while the save goes on.
		const std::string percent = fmt::format("{:.0f}", std::floor(first.Progress * 100.0f));
		const float percentWidth = UI::CalcDigitsWidth(c_StatusPillPercent);
		const std::string saving = fmt::format("Saving '{}' ", first.Label);
		const std::string queued = saves.size() > 1 ? fmt::format("{}{} more queued", c_Separator, saves.size() - 1) : std::string();
		const std::array<UI::TextSlot, 4> text = {
			UI::TextSlot { saving }, UI::TextSlot { percent, percentWidth, true }, UI::TextSlot { "%" }, UI::TextSlot { queued }
		};
		const std::array<UI::TextSlot, 3> compact = { UI::TextSlot { "Saving " }, UI::TextSlot { percent, percentWidth, true }, UI::TextSlot { "%" } };
		ImGui::SameLine();
		const bool showCompact = !FitsStatusBar(UI::CalcPillWidth(Icons::Save, text)); // As the loading pill
		const bool clicked = UI::Pill("Status.Saving", Icons::Save, showCompact ? std::span<const UI::TextSlot>(compact) : std::span<const UI::TextSlot>(text),
			UI::GetThemeColors().Info);
		if (UI::IsTooltipDue())
		{
			UI::Tooltip("Saving in the background: the editor goes on while the files are written; edits of the scene made meanwhile "
				"stay unsaved, edits of assets are saved after it. Closing the project or the editor waits for the save. Click to see it in the "
				"Activity panel.");
		}
		if (clicked)
			m_Panels.Focus(EditorPanels::c_Activity);
	}

	void EditorLayer::DockNewToolPanels()
	{
		// Only windows the layout knows nothing about: a panel the user moved elsewhere stays there.
		const auto dockNew = [this](const char* id, const ImGuiWindow* beside)
		{
			const std::string name = m_Panels.GetWindowName(id);
			if (beside && beside->DockId != 0 && m_Panels.IsOpen(id) && !ImGui::FindWindowByName(name.c_str())
				&& !ImGui::FindWindowSettingsByID(ImHashStr(name.c_str())))
			{
				ImGui::DockBuilderDockWindow(name.c_str(), beside->DockId);
			}
		};
		const ImGuiWindow* console = ImGui::FindWindowByName(m_Panels.GetWindowName(EditorPanels::c_Console).c_str());
		for (const char* id : { EditorPanels::c_Problems, EditorPanels::c_Streaming, EditorPanels::c_Performance, EditorPanels::c_Activity,
			EditorPanels::c_ClipTimeline, AnimationGraphPanels::c_Validation, AnimationGraphPanels::c_Debugger })
			dockNew(id, console);
		// The Project Settings' pages need room: beside the Scene view.
		dockNew(EditorPanels::c_ProjectSettings, ImGui::FindWindowByName(m_Panels.GetWindowName(EditorPanels::c_Viewport).c_str()));
		dockNew(EditorPanels::c_AnimationGraph, ImGui::FindWindowByName(m_Panels.GetWindowName(EditorPanels::c_Viewport).c_str()));
		// The graph editor's side windows as the default layout docks them.
		const ImGuiWindow* hierarchy = ImGui::FindWindowByName(m_Panels.GetWindowName(EditorPanels::c_Hierarchy).c_str());
		for (const char* id : { AnimationGraphPanels::c_Parameters, AnimationGraphPanels::c_BoneMasks })
			dockNew(id, hierarchy);
		dockNew(AnimationGraphPanels::c_Properties, ImGui::FindWindowByName(m_Panels.GetWindowName(EditorPanels::c_Inspector).c_str()));
	}

	bool EditorLayer::DrawAutomationPill()
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		if (m_Automation.IsRunning())
		{
			// Who is connected, by the names clients gave (informational: never trusted).
			if (m_AutomationPillVersion != m_Automation.GetClientsVersion() || m_AutomationPillPort != m_Automation.GetPort()
				|| m_AutomationPillFontSize != ImGui::GetFontSize())
			{
				m_AutomationPillVersion = m_Automation.GetClientsVersion();
				m_AutomationPillPort = m_Automation.GetPort();
				m_AutomationPillFontSize = ImGui::GetFontSize();
				m_AutomationClients = m_Automation.GetClients();
				const auto named = std::find_if(m_AutomationClients.begin(), m_AutomationClients.end(), [](const RpcClientInfo& client) { return !client.Name.empty(); });
				const std::string name = named != m_AutomationClients.end() ? fmt::format("{}{}", c_Separator, named->Name) : std::string();
				// Compact: who, without the port and the words around it (the tooltip has them).
				if (m_AutomationClients.empty())
				{
					m_AutomationPillText = fmt::format("port {}{}no agent", m_AutomationPillPort, c_Separator);
					m_AutomationPillCompactText = "No agent";
				}
				else if (m_AutomationClients.size() == 1)
				{
					m_AutomationPillText = "Agent connected" + name;
					m_AutomationPillCompactText = named != m_AutomationClients.end() ? named->Name : m_AutomationPillText;
				}
				else
				{
					m_AutomationPillText = fmt::format("{} agents{}", m_AutomationClients.size(), name);
					m_AutomationPillCompactText = fmt::format("{} agents", m_AutomationClients.size());
				}
				// One width whoever is connected: a client that connects for each command (StrataCLI call) would move the pills
				// after it twice a command. A longer name than the usual ones is shortened (the tooltip has it whole).
				const std::string usual(c_AutomationPillName);
				const auto measure = [](const std::string& pattern) { return UI::CalcDigitsWidth(pattern); };
				m_AutomationPillWidth = std::max({ measure(fmt::format("port 00000{}no agent", c_Separator)),
					measure(fmt::format("Agent connected{}{}", c_Separator, usual)), measure(fmt::format("0 agents{}{}", c_Separator, usual)) });
				m_AutomationPillCompactWidth = std::max({ measure("No agent"), measure("0 agents"), measure(usual) });
				m_AutomationPillText = UI::ElideEnd(m_AutomationPillText, m_AutomationPillWidth);
				m_AutomationPillCompactText = UI::ElideEnd(m_AutomationPillCompactText, m_AutomationPillCompactWidth);
			}
			const std::array<UI::TextSlot, 1> text = { UI::TextSlot { m_AutomationPillText, m_AutomationPillWidth } };
			const std::array<UI::TextSlot, 1> compact = { UI::TextSlot { m_AutomationPillCompactText, m_AutomationPillCompactWidth } };
			const bool showCompact = CountStatusPill(UI::CalcPillWidth(Icons::Bot, text));
			UI::Pill("Status.Automation", Icons::Bot, showCompact ? compact : text, m_AutomationClients.empty() ? colors.TextSecondary : colors.Info);
			if (UI::IsTooltipDue())
			{
				std::string tooltip = fmt::format("Tools and AI agents control this editor through StrataCLI (or its MCP server, StrataCLI mcp), which "
					"finds it through its session file (port {}).", m_AutomationPillPort);
				const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
				for (const RpcClientInfo& client : m_AutomationClients)
				{
					tooltip += fmt::format("\n{} (connected {})", client.Name.empty() ? std::string("A client without a name") : client.Name,
						UI::DescribeTimeAgo(client.ConnectedAt / 1000, now));
				}
				tooltip += fmt::format("\n{} pending requests, {} answered", m_Automation.GetPendingRequestCount(), m_Automation.GetCompletedRequestCount());
				UI::Tooltip(tooltip);
			}
			return false;
		}
		if (!m_Options.EnableAutomation)
		{
			UI::Pill("Status.Automation", Icons::Bot, StatusPillText(Icons::Bot, "Automation off"), colors.TextSecondary,
				"Started with --no-automation: tools cannot control this editor");
			return false;
		}
		// Asked for, but it could not start (a taken --automation-port, a session file that cannot be written).
		const std::string tooltip = fmt::format("Automation could not start, so tools cannot control this editor: {}\nClick to open the Console.",
			m_AutomationError.empty() ? std::string("see the Console") : m_AutomationError);
		return UI::Pill("Status.Automation", Icons::Bot, StatusPillText(Icons::Bot, "Automation failed"), colors.Error, tooltip.c_str());
	}

	bool EditorLayer::DrawScriptsPill()
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ScriptBuilder& builder = m_Context.GetScriptBuilder();
		const Ref<ScriptEngine>& engine = m_Context.GetScriptEngine();
		if (builder.IsRunning())
		{
			// Clicking cancels: a build Play waits for, too (Play then does not start).
			const bool forPlay = m_Context.GetPlayBuildID() == builder.GetCurrentID();
			// The seconds right-aligned in a slot of their own, so the pills after it stay in place while the build runs.
			const std::string seconds = fmt::format("{:.0f}", builder.GetElapsedSeconds());
			const float secondsWidth = UI::CalcDigitsWidth(c_BuildPillSeconds);
			const std::array<UI::TextSlot, 3> text = {
				UI::TextSlot { forPlay ? "Building to play " : "Building " }, UI::TextSlot { seconds, secondsWidth, true }, UI::TextSlot { " s" }
			};
			const std::array<UI::TextSlot, 3> compact = { UI::TextSlot { "Building " }, UI::TextSlot { seconds, secondsWidth, true }, UI::TextSlot { " s" } };
			const bool showCompact = CountStatusPill(UI::CalcPillWidth(Icons::LoaderCircle, text));
			if (UI::Pill("Status.Scripts", Icons::LoaderCircle, showCompact ? std::span<const UI::TextSlot>(compact) : std::span<const UI::TextSlot>(text), colors.Info,
				forPlay ? "The scripts changed: they build before the game plays (the output goes to the Console). Click to cancel."
				: "The project's scripts are being built (the output goes to the Console). Click to cancel."))
			{
				m_Context.CancelScriptBuild();
			}
			return false;
		}
		if (engine && engine->IsFaulted())
		{
			if (UI::Pill("Status.Scripts", Icons::CircleAlert, StatusPillText(Icons::CircleAlert, "Scripts crashed"), colors.Error,
				"The scripts crashed: rebuild or reload them. Click to see where (the Problems panel)."))
			{
				m_Panels.Focus(EditorPanels::c_Problems);
			}
			return false;
		}
		// A build someone cancelled failed at nothing: the pill goes back to what the module is.
		if (builder.GetLastResult().ID != 0 && !builder.GetLastResult().Success && !builder.GetLastResult().Cancelled)
		{
			// Its errors as the Problems panel counts them.
			const size_t errors = CountScriptBuildErrors(builder.GetLastResult());
			const std::string text = errors == 0 ? std::string("Build failed")
				: fmt::format("Build failed{}{} {}", c_Separator, errors, errors == 1 ? "error" : "errors");
			if (UI::Pill("Status.Scripts", Icons::CircleAlert, StatusPillText(Icons::CircleAlert, text, "Build failed"), colors.Error,
				"The last script build failed. Click to see its errors (the Problems panel)."))
				m_Panels.Focus(EditorPanels::c_Problems);
			return false;
		}
		if (engine && engine->IsModuleLoaded())
		{
			const size_t classes = engine->GetClasses().size();
			const std::string compact = fmt::format("{} {}", classes, classes == 1 ? "class" : "classes");
			const std::string text = engine->GetModuleName() + c_Separator + compact;
			UI::Pill("Status.Scripts", Icons::FileCode, StatusPillText(Icons::FileCode, text, compact), colors.TextSecondary);
			if (UI::IsTooltipDue())
				UI::Tooltip(fmt::format("The loaded script module, {}: {}", engine->GetModuleName(), compact));
			return false;
		}
		// The project has scripts that its scenes use but no module runs them: never built here (e.g. a fresh copy of a sample),
		// or built by another engine version and refused. Scripts no scene uses yet (a new project's example) are no reason to
		// ask for a build.
		if (HasScriptBuild() && m_Context.DoScenesUseScripts())
		{
			const char* tooltip = KeymapInput::WithShortcut("The project has scripts, but no script module is loaded (they are not built "
				"yet, or their module could not be loaded: see the Console). Click to build them", KeymapActions::c_BuildScripts);
			if (UI::Pill("Status.Scripts", Icons::Hammer, StatusPillText(Icons::Hammer, "Scripts not built"), colors.Warning, tooltip))
			{
				BuildScripts();
			}
			return false;
		}
		if (HasScriptBuild())
		{
			UI::Pill("Status.Scripts", Icons::FileCode, StatusPillText(Icons::FileCode, "Scripts unused"), colors.TextSecondary,
				"The project has scripts, but no scene uses one yet: add a Script component to an entity (Play builds them first)");
			return false;
		}
		UI::Pill("Status.Scripts", Icons::FileCode, StatusPillText(Icons::FileCode, "No scripts"), colors.TextSecondary,
			m_Context.HasProject() ? "The project has no scripts (Scripts > New Script... adds one)" : "No project is open");
		return false;
	}

	bool EditorLayer::HasScriptBuild()
	{
		const double now = m_Host->GetTime();
		if (!m_ScriptBuildCheckTime || now - *m_ScriptBuildCheckTime >= c_ScriptBuildCheckSeconds || now < *m_ScriptBuildCheckTime)
		{
			m_HasScriptBuild = m_Context.HasScriptBuild();
			m_ScriptBuildCheckTime = now;
		}
		return m_HasScriptBuild;
	}

	void EditorLayer::DrawDiscardQuestion()
	{
		DrawUnsavedChangesModal();
	}

	void EditorLayer::DrawUnwrittenSettingsQuestion()
	{
		// Written meanwhile (the retry, or a later change): nothing is lost any more, and the action goes on.
		if (!m_RetryingProjectWrite && !m_Context.HasUnwrittenProjectSettings() && m_Context.GetProjectFileState() != SettingsFileState::Writing)
		{
			ImGui::CloseCurrentPopup();
			RunPendingReleaseAction();
			return;
		}
		const std::string file = m_Context.HasProject() ? FileSystem::ToUTF8(m_Context.GetProject()->GetProjectFile().filename()) : std::string();
		ImGui::Text("The project file '%s' could not be written:", file.c_str());
		ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
		ImGui::TextColored(UI::GetThemeColors().Warning, "%s", m_Context.GetProjectFileError().c_str());
		ImGui::TextUnformatted("The project's settings changed since are only in the editor: going on discards them.");
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("UnwrittenSettings.Dialog");
		ImGui::Spacing();
		const bool writing = m_RetryingProjectWrite || m_Context.GetProjectFileState() == SettingsFileState::Writing;
		ImGui::BeginDisabled(writing);
		if (UI::DialogButton("UnwrittenSettings.Retry", writing ? "Writing..." : "Retry", true))
		{
			// Through the runner, like every save the UI starts; the question closes once the file is written.
			m_RetryingProjectWrite = true;
			m_CommandRunner.Run(m_Context, m_Commands, "project.save", nlohmann::json::object(), [this](const EditorCommandResult&)
			{
				m_RetryingProjectWrite = false;
			}, CommandOrigin { CommandSource::UI });
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (UI::DialogButton("UnwrittenSettings.Discard", "Don't Save"))
		{
			ImGui::CloseCurrentPopup();
			RunPendingReleaseAction();
		}
		ImGui::SameLine();
		if (UI::DialogButton("UnwrittenSettings.Cancel", "Cancel"))
		{
			ImGui::CloseCurrentPopup();
			m_PendingReleaseAction = nullptr;
		}
	}

	void EditorLayer::DrawUnwrittenPreferencesQuestion()
	{
		// The answer is for the preferences and for the scene as it was when asked: changes of the scene made while the question
		// waited are asked about first (RequestQuit asks again), like RunPendingReleaseAction does.
		auto quit = [this]()
		{
			std::function<void()> action = std::exchange(m_PendingQuitAction, nullptr);
			if (!action)
				return;
			if (m_Context.IsEditingPrefab() || (m_Context.HasUnsavedChanges() && m_Context.GetUndoStack().GetVersion() != m_QuitQuestionVersion))
				RequestQuit(std::move(action));
			else
				action();
		};
		const EditorPreferences& preferences = m_Context.GetPreferences();
		// Written meanwhile (the retry, or a later change): nothing is lost any more, and the editor closes.
		if (!m_RetryingPreferencesWrite && !preferences.HasUnwrittenPreferences() && !preferences.IsWriting())
		{
			ImGui::CloseCurrentPopup();
			quit();
			return;
		}
		const std::string file = FileSystem::ToUTF8(preferences.GetFile());
		ImGui::Text("The preferences file '%s' could not be written:", file.c_str());
		ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
		ImGui::TextColored(UI::GetThemeColors().Warning, "%s", preferences.GetFileError().c_str());
		ImGui::TextUnformatted("The preferences changed since are only in the editor: quitting discards them.");
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("UnwrittenPreferences.Dialog");
		ImGui::Spacing();
		const bool writing = m_RetryingPreferencesWrite || preferences.IsWriting();
		ImGui::BeginDisabled(writing);
		if (UI::DialogButton("UnwrittenPreferences.Retry", writing ? "Writing..." : "Retry", true))
		{
			// Through the runner, like every save the UI starts; the question closes once the file is written.
			m_RetryingPreferencesWrite = true;
			m_CommandRunner.Run(m_Context, m_Commands, "preferences.save", nlohmann::json::object(), [this](const EditorCommandResult&)
			{
				m_RetryingPreferencesWrite = false;
			}, CommandOrigin { CommandSource::UI });
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (UI::DialogButton("UnwrittenPreferences.Discard", "Don't Save"))
		{
			ImGui::CloseCurrentPopup();
			quit();
		}
		ImGui::SameLine();
		if (UI::DialogButton("UnwrittenPreferences.Cancel", "Cancel"))
		{
			ImGui::CloseCurrentPopup();
			m_PendingQuitAction = nullptr;
		}
	}

	void EditorLayer::DrawUnsavedChangesModal()
	{
		// A dialog that asked draws the question over itself before the window's own call comes (popups belong to the level
		// they are opened at: opened over the whole window, the question would close that dialog).
		if (m_UnsavedChangesModalFrame == ImGui::GetFrameCount())
			return;
		m_UnsavedChangesModalFrame = ImGui::GetFrameCount();
		// The question's Save asks for a name for a scene that has no file yet, at the level the question was asked at.
		m_SaveSceneDialog.Draw(m_Context, m_Commands, m_CommandRunner);
		if (m_OpenUnsavedChangesModal)
		{
			UI::OpenModal(c_UnsavedChangesModal);
			m_OpenUnsavedChangesModal = false;
		}
		if (m_OpenUnwrittenSettingsModal)
		{
			UI::OpenModal(c_UnwrittenSettingsModal);
			m_OpenUnwrittenSettingsModal = false;
		}
		if (UI::BeginModal(c_UnwrittenSettingsModal, "Project Settings Not Written"))
		{
			DrawUnwrittenSettingsQuestion();
			UI::EndModal();
			return;
		}
		if (m_OpenUnwrittenPreferencesModal)
		{
			UI::OpenModal(c_UnwrittenPreferencesModal);
			m_OpenUnwrittenPreferencesModal = false;
		}
		if (UI::BeginModal(c_UnwrittenPreferencesModal, "Preferences Not Written"))
		{
			DrawUnwrittenPreferencesQuestion();
			UI::EndModal();
			return;
		}
		// While saves are in flight, the action that waits for them (RequestDiscardChanges) shows their progress.
		if (m_OpenSavingModal)
		{
			UI::OpenModal(c_SavingModal);
			m_OpenSavingModal = false;
		}
		if (UI::BeginModal(c_SavingModal, "Saving"))
		{
			if (!m_Context.HasSavesInFlight())
			{
				ImGui::CloseCurrentPopup();
				UI::EndModal();
				// Written: what replaces the scene now asks about the changes made since, if there are any.
				if (std::function<void()> action = std::exchange(m_ActionAfterSaves, nullptr))
					AskDiscardEditedChanges(std::move(action));
				return;
			}
			ImGui::TextUnformatted("Waiting for the saves to finish before going on:");
			for (const DocumentSaveStatus& save : m_Context.GetSaveStatuses())
			{
				const std::string label = fmt::format("Saving '{}'... {:.0f}%", save.Label, std::floor(save.Progress * 100.0f));
				UI::StrataProgressBar(fmt::format("Saving.Progress.{}", save.ID).c_str(), save.Progress, label);
			}
			if (m_Context.GetProjectFileState() == SettingsFileState::Writing)
				ImGui::Text("Writing '%s'...", FileSystem::ToUTF8(m_Context.GetProject()->GetProjectFile().filename()).c_str());
			// Quitting also waits for the preferences (HasSavesInFlight).
			if (m_Context.GetPreferences().IsWriting())
			{
				const std::string preferences = fmt::format("Writing '{}'...", FileSystem::ToUTF8(m_Context.GetPreferences().GetFile().filename()));
				ImGui::TextUnformatted(preferences.c_str());
				UI::ItemProbe::Record("Saving.Preferences", true, 0, preferences);
			}
			UI::ItemProbe::Record("Saving.Dialog");
			ImGui::Spacing();
			// Cancel gives up what was to happen next, never a save.
			if (UI::DialogButton("Saving.Cancel", "Cancel"))
			{
				ImGui::CloseCurrentPopup();
				m_ActionAfterSaves = nullptr;
			}
			UI::EndModal();
			return;
		}
		if (!UI::BeginModal(c_UnsavedChangesModal, "Unsaved Changes"))
			return;
		if (m_DiscardQuestionScene.lock() != m_Context.GetEditScene())
		{
			// What it asked about is no longer edited (an agent went back from prefab edit mode, or opened another scene): what
			// was to happen next is given up, as Cancel does, and a notice says why the question went away.
			ImGui::CloseCurrentPopup();
			m_PendingDiscardAction = nullptr;
			m_DiscardQuestionScene.reset();
			EditorNotification notification;
			notification.Title = "The question about unsaved changes was closed";
			notification.Message = fmt::format("'{}' is edited now (an agent or a script replaced what it asked about): nothing was saved or "
				"discarded; do it again if it is still wanted", m_Context.GetEditScene()->GetName());
			notification.Group = "editor.unsavedChangesQuestion";
			m_Context.GetNotifications().Post(std::move(notification));
			UI::EndModal();
			return;
		}
		if (m_Context.IsEditingPrefab())
			ImGui::Text("Save changes to the prefab '%s'?", m_Context.GetEditScene()->GetName().c_str());
		else
			ImGui::Text("Save changes to '%s'?", m_Context.GetEditScene()->GetName().c_str());
		if (m_SceneChangedSinceQuestion)
		{
			ImGui::TextColored(UI::GetThemeColors().Warning, "%s", m_Context.IsEditingPrefab() ? "The prefab changed while you were asked (an agent or a script edited it)."
				: "The scene changed while you were asked (an agent or a script edited it).");
			UI::ItemProbe::Record("UnsavedChanges.Changed");
			ImGui::TextUnformatted("Don't Save discards those changes too.");
		}
		ImGui::Spacing();
		if (UI::DialogButton("UnsavedChanges.Save", "Save", true))
		{
			ImGui::CloseCurrentPopup();
			// The pending action runs once the save is written; it asks again about changes made meanwhile.
			SaveScene([this, action = std::exchange(m_PendingDiscardAction, nullptr)](bool saved)
			{
				if (saved && action)
					AskDiscardEditedChanges(action);
			});
		}
		ImGui::SameLine();
		if (UI::DialogButton("UnsavedChanges.DontSave", "Don't Save"))
		{
			// The answer is for the changes the person was asked about: changes made since (an agent's, a script's) are asked
			// about again rather than discarded unseen. Without unsaved changes left, nothing is discarded either way.
			const uint64_t version = m_Context.GetUndoStack().GetVersion();
			if (m_Context.IsSceneModified() && version != m_DiscardQuestionVersion)
			{
				m_DiscardQuestionVersion = version;
				m_SceneChangedSinceQuestion = true;
			}
			else
			{
				ImGui::CloseCurrentPopup();
				// Taken out before it runs: an action may ask again at once (leaving prefab edit mode asks about the scene behind
				// the prefab when Back answers within the call), which sets the pending action anew.
				if (std::function<void()> action = std::exchange(m_PendingDiscardAction, nullptr))
					action();
			}
		}
		ImGui::SameLine();
		if (UI::DialogButton("UnsavedChanges.Cancel", "Cancel"))
		{
			ImGui::CloseCurrentPopup();
			m_PendingDiscardAction = nullptr;
		}
		UI::EndModal();
	}

}
