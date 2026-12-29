#pragma once

#include "Editor/EditorNavigation.h"
#include "Editor/EditorViewport.h"
#include "Editor/SceneView.h"
#include "Editor/ViewportSelection.h"
#include "Panels/CanvasModeView.h"
#include "Panels/ViewportTool.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Widgets.h"

#include <Strata/Math/AABB.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/TextureReadback.h>
#include <Strata/Scene/SceneServices.h>

#include <glm/glm.hpp>
#include <imgui.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorContext;
	struct ViewportView;

	// The Scene view (panel id "Viewport", titled "Scene"): renders the active scene through the views of its layout (one,
	// two or four sub-views of EditorViewport's SceneViews, each with its own editor camera, renderer and tools, divided by
	// splitters; Ctrl+Alt+Q toggles the quad view and Ctrl+Space shows the view under the mouse alone and back), shows them,
	// and handles each view's input while it is hovered (keys go to the view under the mouse, else to the active one while
	// the panel has the focus; a drag stays with the view it started in): the editor camera (Alt + left drag orbits, middle drag pans, the wheel dollies, right drag flies with
	// WASD/QE, Shift faster and the wheel setting the speed), clicks that select entities on their release (Ctrl
	// toggles, Shift adds), the transform gizmo (W/E/R/Q; snapping per the toolbar's snap toggle, inverted while Ctrl
	// is held; Esc or a right click cancels a drag), F to frame the selection and Home to frame everything. It stays an
	// editor view while the game plays: the camera, picking, gizmos and outline work on the running scene (edits apply
	// to its running copy), and the Game view (GameViewPanel) shows the game as it is; with "Game camera" (F8,
	// ViewportSettings::PilotGameCamera) it looks through the scene's primary camera with the editor's overlays. A
	// toolbar strip above the image (ViewportToolbar) holds the chips: the camera settings, the overlay toggles (grid,
	// selection outline, scene gizmos, stats), the editor-view settings, the debug view and the game camera; its bottom
	// border takes the play state's color while the scene runs. An asset dragged over the image shows where it would
	// land (PlacementPreview: a box ghost, quieter where nothing is under the pointer, a label saying what a drop would
	// do or why it cannot) and the release runs asset.place with that request; Escape cancels the drag
	// (UI::CancelDragDropOnEscape). Agents show here too: a chip at the toolbar's right names the latest mutating
	// command of an automation client ("Agent: entity.create · 3 s ago"; a click shows it in the Activity panel), and
	// for c_AgentFlashSeconds the entities it changed are outlined in the accent, fading out.
	class ViewportPanel : public EditorPanel
	{
	public:
		EditorPanelWindowOptions GetWindowOptions(EditorPanelContext& context) override;
		void OnImGuiRender(EditorPanelContext& context) override;
		void OnHidden(EditorPanelContext& context) override;
		void OnDetach(EditorPanelContext& context) override;
		// A camera or gizmo drag runs, or the outline of what an agent changed fades.
		bool IsAnimating() const override;

		// How long the outline of what an automation command changed shows.
		static constexpr double c_AgentFlashSeconds = 0.6;
		// The chip shows the latest automation command while a client is connected, and this long after it ran.
		static constexpr double c_AgentChipSeconds = 60.0;

		// The clock the agent chip and the outline go by: std::chrono::steady_clock's unless one is given (tests give their
		// own, so that what they see does not depend on how long their frames take). AutomationActivity::Finished is a time
		// of steady_clock.
		using Clock = std::function<std::chrono::steady_clock::time_point()>;
		void SetClock(Clock clock) { m_Clock = std::move(clock); }
		// Whether the outline of what an agent changed shows at `now`: the entities' bounds were taken (the panel was drawn
		// after the command) and c_AgentFlashSeconds have not passed since it finished.
		bool IsFlashing(std::chrono::steady_clock::time_point now) const;

		// The least room a sub-view keeps across, in text heights (the splitters stop there).
		static constexpr float c_MinSubViewInFontSizes = 8.0f;

		// Whether a handle of a tool (the gizmo's) of the view in `slot` was under the mouse in the last frame drawn: a left press
		// there is the tool's.
		bool IsOverToolHandle(uint32_t slot = 1) const { return GetSubView(slot).OverToolHandle; }
		// The tools (ViewportTool) of the view in `slot` (1 to 4), in the order they run: CreateViewportTools' list. Tests add
		// tools of their own.
		std::vector<Scope<ViewportTool>>& GetTools(uint32_t slot = 1) { return GetSubView(slot).Tools; }
		// The Scene view's layouts and Maximize as menu items (the layout chip's menu and View > Scene Layout), each running
		// viewport.setLayout from the UI. ItemProbe records them as "<probePrefix>.<layout>" and "<probePrefix>.Maximize".
		static void DrawLayoutMenuItems(EditorContext& context, const EditorCommandRegistry& commands, std::string_view probePrefix);
		// The quality chip's tooltip as last drawn: the preset in effect and the GPU memory its quality holds in the view.
		const std::string& GetQualityTooltip() const { return m_QualityTooltip; }

		// Ends interactions that hold state (camera drags, the tools' operations, a locked cursor). Uses no ImGui functions, so it
		// also works after the ImGui context is gone.
		void Reset(EditorContext& context);
		// Where the image of the view in `slot` was drawn last (screen coordinates; empty while it does not show), e.g. for
		// layout tests.
		const ViewportImageArea& GetImageArea(uint32_t slot = 1) const { return GetSubView(slot).Image; }
		// What the view tints as a click's pick under the resting mouse (hover picking); null when nothing.
		UUID GetHoverTarget(uint32_t slot = 1) const { return GetSubView(slot).Hover.Target; }
		// How many hover readbacks the view asked for so far (each costs a small copy of its entity IDs).
		uint64_t GetHoverRequestCount(uint32_t slot = 1) const { return GetSubView(slot).HoverRequests; }
		// Whether a box selection is being dragged in a view, or Blender's B waits for its press (the status bar's hints).
		bool IsBoxSelecting() const;
		// Whether the last frame of the view in `slot` looked through the scene's primary camera ("Game camera").
		bool IsPiloting(uint32_t slot = 1) const { return GetSubView(slot).Piloting; }
		// The view whose image the mouse was over in the last frame drawn (1 to 4), or 0.
		uint32_t GetHoveredSlot() const;
		// The animation graph editor whose bone mask the view shows on the selected animator's joints, colored by weight
		// (AnimationBoneMaskView::GetWeightColor) while its Bone Masks panel shows a mask.
		void SetAnimationGraphState(Ref<AnimationGraphEditorState> state) { m_AnimationGraph = std::move(state); }
	private:
		enum class CameraDrag : uint8_t
		{
			None = 0,
			Orbit,
			Pan,
			Fly,
			Zoom
		};

		// A left press in a view's image that picks when it is released without moving (UpdateClickPick), as the click's
		// modifiers choose (the keymap's select actions).
		struct PendingClick
		{
			glm::vec2 Position { 0.0f };
		};

		// A left drag that becomes a box selection past the drag threshold (UpdateBoxSelect).
		struct BoxDrag
		{
			glm::vec2 Start { 0.0f };
			BoxSelectMode Mode = BoxSelectMode::Replace;
			bool Active = false; // Past the drag threshold: a box, drawn, that selects on release
		};

		// What a hover readback read under: when none of it changed, reading again would find the same.
		struct HoverKey
		{
			glm::uvec2 Pixel { 0 };
			glm::mat4 ViewProjection { 1.0f };
			glm::vec3 CameraPosition { 0.0f };
			const Scene* ReadScene = nullptr;
			uint64_t Instances = 0;  // RenderScene::GetInstanceVersion
			uint64_t Visibility = 0; // RenderScene::GetVisibilityVersion
			uint64_t Sets = 0;       // EditorVisibility::GetVersion (locks)

			bool operator==(const HoverKey& other) const = default;
		};

		// Hover picking (UpdateHover): the readback under the mouse and what it found.
		struct HoverState
		{
			Scope<TextureReadback> Readback;
			std::weak_ptr<Scene> PickedScene;
			ViewportPickRay PickRay;                       // The readback's pixel's ray, for picking through what is locked
			std::optional<HoverKey> Key;                   // What the last request read under
			std::chrono::steady_clock::time_point Requested {};
			UUID Target = UUID::Null();
		};

		// What the panel holds of one view of the layout across frames.
		struct SubView
		{
			uint32_t Slot = 1;
			ViewportImageArea Image;   // Where its image was drawn (empty while it does not show)
			bool Hovered = false;      // The mouse is over its image (and no other window or item)
			bool LookedAt = false;     // The mouse is over it beside a dialog that leaves only its camera to it (UI::IsBesideModal)
			bool TakesKeys = false;    // It takes this frame's keys (FindKeyTarget)
			bool ShowsHints = false;   // Its tools' hint lines show: it takes the keys, else it is the active view
			bool Piloting = false;     // It looks through the scene's primary camera ("Game camera")
			std::optional<PendingClick> Click;
			std::optional<PendingClick> MenuClick; // Alt+click (Blender): the list of what is under the mouse on release
			std::optional<BoxDrag> Box;
			bool BoxKeyArmed = false;              // Blender's B: the next left press starts a box
			HoverState Hover;
			uint64_t HoverRequests = 0;            // Hover readbacks asked since the panel was made (tests, measurements)
			CameraDrag Drag = CameraDrag::None;
			// Its tools, the transform gizmo first (CreateViewportTools).
			std::vector<Scope<ViewportTool>> Tools = CreateViewportTools();
			ViewportToolInput ToolClaims;  // What its tools claimed of this frame's input
			bool OverToolHandle = false;   // A handle of its tools was under the mouse in the last frame drawn
			// Its tools drew since they were last reset. Only those are reset: a tool that never drew knows no view yet, and its
			// reset would speak to view 1's gizmo (ViewportGizmoTool ends the drag of the last slot it drew in).
			bool ToolsDrawn = false;
			// Where its orbit drag turns around (Orbit Around Selection: the selection's center when the drag started).
			std::optional<glm::vec3> OrbitPivot;
			// Its name label's text, kept across frames (SceneViewMenu::DrawLabel), and the label's bottom right corner this frame
			// (ViewportToolContext::LabelMax).
			std::string LabelText;
			ImVec2 LabelMax = ImVec2(0.0f, 0.0f);
			// Since when it waits for global illumination's pipelines (EditorViewport::Now): it says so once that takes a while.
			std::optional<SceneView::Clock::time_point> LightWaitsSince;
		};

		// How long a view waits for global illumination's pipelines before it says so: with a graphics driver that has them stored it is
		// a frame or two.
		static constexpr std::chrono::milliseconds c_LightNoticeDelay { 500 };

		SubView& GetSubView(uint32_t slot);
		const SubView& GetSubView(uint32_t slot) const;
		// Lays the shown views out in the image area under the toolbar (canvas mode: view 1 alone), with the splitters between
		// them, and finds the view under the mouse; clicks there make it the active view. Views that do not show let go of
		// what they hold.
		SceneViewList<SubView*> LayOutSubViews(EditorPanelContext& panelContext, const ImVec2& areaMin, const ImVec2& areaSize, bool canvasMode);
		// The splitters between the sub-views (a hairline each, wider to the mouse): dragging one moves the split, each sub-view
		// keeping c_MinSubViewInFontSizes; the release stores the split through viewport.setLayout.
		void DrawSplitters(EditorPanelContext& panelContext, const ImVec2& areaMin, const ImVec2& areaSize);
		// One view: its tools' input, keys when it takes them, camera, pick, placement, render, image, tools and overlays.
		void DrawSubView(EditorPanelContext& panelContext, SubView& sub, bool canvasMode, bool takesKeys, bool outlined);
		// The view keys and the selection's go to: the view a drag runs in, else the one under the mouse, else the active one
		// while the panel has the focus; null when none.
		SubView* FindKeyTarget(EditorContext& context, const SceneViewList<SubView*>& shown);
		// A camera drag or a tool's operation runs in a view other than `sub`.
		bool IsOtherSubViewBusy(const SubView& sub) const;
		// Ends what a view holds (drags, tools, a pending click) and forgets where its image was.
		void ResetSubView(EditorContext& context, SubView& sub);

		// `sceneCamera`: this frame's view looks through the scene's camera (ViewportView::FromScene).
		void DrawChips(EditorPanelContext& panelContext, bool sceneCamera);
		// The layout of the Scene view's views (viewport.setLayout), first in the toolbar.
		void DrawLayoutChip(EditorPanelContext& panelContext);
		void DrawStatsChip(ViewportSettings& settings);
		// The debug view (StreamingView): the image as rendered, or colored by streaming state or level of detail.
		void DrawDebugViewChip(SceneView& view);
		// The active view's quality (ViewportSettings::Quality): the project's Graphics Quality, or a preset of the view's own;
		// through the scene's camera it names the game's preset, which the view draws with then (GetSceneViewQuality), the
		// view's own setting shown on but muted. Its popup also opens Project Settings at Graphics Quality.
		void DrawQualityChip(EditorPanelContext& panelContext, ViewportSettings& settings, bool sceneCamera);
		// What the colors of a view's debug view mean, with how many entities in view have each, at its image's bottom left.
		void DrawDebugViewLegend(EditorContext& context, const SubView& sub);
		// The view keys on `target` (none: only the selection's shortcuts).
		void HandleShortcuts(EditorPanelContext& context, SubView* target);
		// Frames the selected entities of the edited (or running) scene in `view`, when there are any.
		void FrameSelection(EditorContext& context, SceneView& view);
		// Opens the view's path-traced picture, then flips between it and the normal one; without ray tracing it says why not.
		void FlipPathTraced(EditorContext& context, SceneView& view);
		// Delete, Ctrl+D, Ctrl+C/X/V, Ctrl+A and F2 on the selection (also in the 2D canvas mode).
		void HandleSelectionShortcuts(EditorPanelContext& context);
		void UpdateCamera(EditorContext& context, SubView& sub, bool hovered);
		// A left click in a view's image picks on its release, at the press, unless the mouse moved past the drag threshold or
		// the gizmo took the press: `imagePress` says whether a press of this frame belongs to the image.
		void UpdateClickPick(EditorContext& context, SubView& sub, const std::optional<ViewportView>& view, bool imagePress);
		// A left drag past the drag threshold draws a rectangle that selects on release (Shift adds, Ctrl removes; Blender's B
		// arms one), through the view's image or, with Select Through, the scene's triangles.
		void UpdateBoxSelect(EditorContext& context, SubView& sub, const std::optional<ViewportView>& view, bool imagePress);
		void DrawBoxSelect(const SubView& sub) const;
		// The ray through a UI position of the view's image, for picks that look past what the image shows.
		static ViewportPickRay MakePickRay(const SubView& sub, const ViewportView& view, const glm::vec2& position);
		// Tints what a click would pick (ViewportView::HoverTint) while the view is hovered and idle.
		void UpdateHover(EditorContext& context, SubView& sub, ViewportView& view);
		// Blender's Alt+click list of what lies under the mouse (opened on the release), and Shift+G's Select Similar menu.
		void OpenSelectMenu(EditorContext& context, const SubView& sub, const ViewportView& view, const glm::vec2& position);
		void DrawSelectMenu(EditorContext& context);
		void DrawSimilarMenu(EditorPanelContext& panelContext);
		// `top`: where the overlays at the image's top left start (under the view's name label).
		void DrawOverlays(EditorContext& context, const SubView& sub, const ViewportView& view, const EditorFrameStats& frame, float top);
		// While a scene is being opened (EditorContext::IsSceneLoading): a card in the middle of the image area naming the
		// scene, with the load's progress. The edited scene stays visible (and read-only) behind it.
		void DrawSceneLoadOverlay(EditorContext& context);
		// The agent chip's width this frame (0 when it does not show), its text made again when it changed: the toolbar's chips
		// keep clear of it, so that a click on it never lands on a chip under it.
		float PrepareAgentChip(EditorPanelContext& context);
		// The latest automation command, as a chip right-aligned at `top` against `right`.
		void DrawAgentChip(EditorPanelContext& context, float right, float top, float width);
		// While animation.preview poses animators of the edited scene: a chip naming what it shows, so that the pose is never
		// taken for scene data; a click stops every preview (animation.preview {stop: true}).
		void DrawPreviewChip(EditorPanelContext& context);
		// The bounds of the entities the latest automation command changed, taken when it is new.
		void UpdateAgentFlash(EditorContext& context);
		// Those bounds projected into a view, outlined in the accent while they fade.
		void DrawAgentFlash(const SubView& sub, const ViewportView& view);
		void DrawBoneMask(EditorContext& context, const SubView& sub, const ViewportView& view);
		// The clip that plays on a character (ClipPlayback), with its Stop: the person sees it here wherever it was started.
		void DrawPlayingClip(EditorPanelContext& panelContext, SubView& sub, float top);
		// Escape ends it. Whether it did: the key is then nothing else's.
		bool StopClip(EditorPanelContext& panelContext);
		std::chrono::steady_clock::time_point Now() const { return m_Clock ? m_Clock() : std::chrono::steady_clock::now(); }
		// An asset dragged over a view's image this frame (m_Drag).
		void AcceptAssetDrops(const SubView& sub);
		// Feeds the placement preview the pointer through the view's final camera while an asset is dragged over its image, and
		// drops it on the release: asset.place for what it places, component.set for a material.
		void UpdatePlacement(EditorPanelContext& panelContext, const SubView& sub, const std::optional<ViewportView>& view, bool canvasMode);
		// The preview's label at the pointer, kept inside the image of the view it is over.
		void DrawPlacementLabel(EditorContext& context);
		void EndCameraDrag(SubView& sub);
		// A held mouse button moved past ImGui's drag threshold since it went down (a fly drag, not a click).
		static bool IsAnyMouseDragPastThreshold();
		// A tool's parameters for this frame through `view`, in `sub`.
		ViewportToolContext MakeToolContext(EditorPanelContext& panelContext, const SubView& sub, const ViewportView& view, const ViewportTool& tool) const;
		// Each tool's HandleInput, in order: what they claimed of the frame's input (SubView::ToolClaims).
		ViewportToolInput HandleToolInput(EditorPanelContext& panelContext, SubView& sub, const ViewportView& view);
		// Each tool's Draw, in order: whether a handle of a tool is under the mouse.
		bool DrawTools(EditorPanelContext& panelContext, SubView& sub, const ViewportView& view);
		// An operation of a tool runs (a gizmo drag): in `sub`, or in any view.
		static bool IsToolActive(const SubView& sub);
		bool IsToolActive() const;
		void ResetTools(EditorContext& context, SubView& sub);
	private:
		bool m_Focused = false;
		bool m_Hovered = false;    // The mouse is over a view's image (and no other window)
		// The view the mouse was over last: an action run from the action search (F3) runs there.
		uint32_t m_LastHoveredSlot = 1;
		ImVec2 m_AreaMin { 0.0f, 0.0f };  // The image area under the toolbar, which the sub-views share
		ImVec2 m_AreaSize { 0.0f, 0.0f };
		std::array<SubView, EditorViewport::c_MaxViews> m_SubViews { SubView { 1 }, SubView { 2 }, SubView { 3 }, SubView { 4 } };
		CanvasModeView m_CanvasMode; // The 2D canvas mode (ViewportSettings::CanvasMode of view 1)
		// An asset dragged over a view's image this frame, the view, and whether the release delivers it now.
		struct AssetDrag
		{
			AssetHandle Asset;
			uint32_t Slot = 1;
			bool Delivered = false;
		};
		std::optional<AssetDrag> m_Drag;
		// The placement label's lines as the text box takes them, made again when the label changes.
		std::vector<std::string> m_PlacementLabel;
		uint64_t m_PlacementLabelVersion = 0;
		bool m_CursorLocked = false; // By fly mode (one view flies at a time)
		// The Editor.Navigation preferences, read again when the preferences change.
		EditorNavigation::Options m_Navigation;
		// The Alt+click list's entities (nearest first) and whether it opens this frame; Shift+G's menu.
		std::vector<UUID> m_SelectMenu;
		bool m_OpenSelectMenu = false;
		bool m_OpenSimilarMenu = false;
		uint64_t m_NavigationVersion = 0;
		bool m_NavigationRead = false;
		// The toolbar's chips across frames: the last ones that do not fit with their labels are drawn as icons, those that
		// do not fit even so on more rows.
		UI::ChipStripState m_ChipStrip;
		// What the quality chip's texts name: the project's preset and, through the scene's camera, the game's preset and
		// where it comes from (GameGraphicsSource; -1 for the editor camera). The texts are made again when it changes.
		struct QualityChipKey
		{
			RendererQualityPreset Project = RendererQualityPreset::High;
			RendererQualityPreset Game = RendererQualityPreset::High;
			int32_t GameSource = -1;
			ViewportQuality Quality = ViewportQuality::Project; // The view's own choice
			glm::uvec2 Size = { 0, 0 };                          // The view's size, which sizes what its quality holds

			bool operator==(const QualityChipKey& other) const = default;
		};
		std::optional<QualityChipKey> m_QualityChipKey;
		std::string m_QualityTooltip;
		std::string m_QualityProjectItem;
		std::string m_AgentChipText;
		uint64_t m_AgentChipActivity = 0;
		int64_t m_AgentChipSeconds = -1;
		// The flash of the activity m_FlashActivity: world bounds taken when it began (dropped when the panel is hidden).
		uint64_t m_FlashActivity = 0;
		std::vector<AABB> m_FlashBounds;
		std::chrono::steady_clock::time_point m_FlashStart;
		Clock m_Clock;
		// The graph editor whose bone mask colors the selected animator's joints (none: no colors), and the mask's weights per
		// joint of the skeleton they were looked up for.
		Ref<AnimationGraphEditorState> m_AnimationGraph;
		uint64_t m_MaskWeightsVersion = ~0ull;
		AssetHandle m_MaskWeightsSkeleton;
		std::vector<float> m_MaskWeights;
		SkeletonPose m_MaskPose;            // The selected animator's pose this frame
		std::vector<ImVec2> m_MaskScreen;   // Where each joint is drawn this frame
		std::vector<uint8_t> m_MaskVisible; // Whether it is in front of the camera
	};

}
