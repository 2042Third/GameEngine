#pragma once

#include "Editor/EditorViewport.h"
#include "Panels/CanvasModeView.h"
#include "Panels/ViewportTool.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Widgets.h"

#include <Strata/Math/AABB.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Scene/SceneServices.h>

#include <glm/glm.hpp>
#include <imgui.h>

#include <chrono>
#include <cstdint>
#include <functional>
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

	// The Scene view (panel id "Viewport", titled "Scene"): renders the active scene through the editor camera
	// (EditorViewport) into a texture the size of the panel, shows it, and handles the view's input while it is hovered
	// or focused: the editor camera (Alt + left drag orbits, middle drag pans, the wheel dollies, right drag flies with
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

		// The view's tools (ViewportTool), in the order they run: CreateViewportTools' list. Tests add tools of their own.
		std::vector<Scope<ViewportTool>>& GetTools() { return m_Tools; }

		// Ends interactions that hold state (camera drags, the tools' operations, a locked cursor). Uses no ImGui functions, so it
		// also works after the ImGui context is gone.
		void Reset(EditorContext& context);
		// Where the image was drawn last (screen coordinates), e.g. for layout tests.
		const ViewportImageArea& GetImageArea() const { return m_Image; }
		// Whether the last frame looked through the scene's primary camera ("Game camera").
		bool IsPiloting() const { return m_Piloting; }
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

		// `sceneCamera`: this frame's view looks through the scene's camera (ViewportView::FromScene).
		void DrawChips(EditorPanelContext& panelContext, bool sceneCamera);
		void DrawStatsChip(ViewportSettings& settings);
		// The debug view (StreamingView): the image as rendered, or colored by streaming state or level of detail.
		void DrawDebugViewChip(ViewportSettings& settings);
		// The Scene view's quality (ViewportSettings::Quality): the project's Graphics Quality, or a preset of the view's own;
		// through the scene's camera it names the game's preset, which the view draws with then (GetSceneViewQuality), the
		// view's own setting shown on but muted. Its popup also opens Project Settings at Graphics Quality.
		void DrawQualityChip(EditorPanelContext& panelContext, ViewportSettings& settings, bool sceneCamera);
		// What the colors of the debug view mean, with how many entities in view have each, at the image's bottom left.
		void DrawDebugViewLegend(EditorContext& context);
		void HandleShortcuts(EditorPanelContext& context);
		// Frames the selected entities of the edited (or running) scene, when there are any.
		void FrameSelection(EditorContext& context);
		// Delete, Ctrl+D, Ctrl+C/X/V, Ctrl+A and F2 on the selection (also in the 2D canvas mode).
		void HandleSelectionShortcuts(EditorPanelContext& context);
		void UpdateCamera(EditorContext& context, bool hovered);
		// A left click in the image picks on its release, at the press, unless the mouse moved past the drag threshold or the
		// gizmo took the press: `imagePress` says whether a press of this frame belongs to the image.
		void UpdateClickPick(EditorContext& context, const std::optional<ViewportView>& view, bool imagePress);
		// `top`: where the overlays at the image's top left start (under the view's name label).
		void DrawOverlays(EditorContext& context, const ViewportView& view, const EditorFrameStats& frame, float top);
		// While a scene is being opened (EditorContext::IsSceneLoading): a card in the middle of the image naming the scene, with
		// the load's progress. The edited scene stays visible (and read-only) behind it.
		void DrawSceneLoadOverlay(EditorContext& context);
		// The latest automation command, as a chip right-aligned at `top` against `right`.
		// The agent chip's width this frame (0 when it does not show), its text made again when it changed: the toolbar's chips
		// keep clear of it, so that a click on it never lands on a chip under it.
		float PrepareAgentChip(EditorPanelContext& context);
		void DrawAgentChip(EditorPanelContext& context, float right, float top, float width);
		// While animation.preview poses animators of the edited scene: a chip naming what it shows, so that the pose is never
		// taken for scene data; a click stops every preview (animation.preview {stop: true}).
		void DrawPreviewChip(EditorPanelContext& context);
		// The projected bounds of the entities the latest automation command changed, outlined in the accent while they fade.
		void DrawAgentFlash(EditorContext& context, const ViewportView& view);
		void DrawBoneMask(EditorContext& context, const ViewportView& view);
		std::chrono::steady_clock::time_point Now() const { return m_Clock ? m_Clock() : std::chrono::steady_clock::now(); }
		// The asset dragged over the image this frame (m_Drag).
		void AcceptAssetDrops();
		// Feeds the placement preview the pointer through the view's final camera while an asset is dragged over the image (it
		// clears it otherwise), and drops it on the release: asset.place for what it places, component.set for a material.
		void UpdatePlacement(EditorPanelContext& panelContext, const std::optional<ViewportView>& view, bool canvasMode);
		// The preview's label at the pointer.
		void DrawPlacementLabel(EditorContext& context, const ImVec2& imageMin, const ImVec2& imageMax);
		void EndCameraDrag();
		// `tool`'s parameters for this frame through `view` (the slot: 1, the Scene panel's one view).
		ViewportToolContext MakeToolContext(EditorPanelContext& panelContext, const ViewportView& view, const ViewportTool& tool) const;
		// Each tool's HandleInput, in order: what they claimed of the frame's input (m_ToolClaims).
		ViewportToolInput HandleToolInput(EditorPanelContext& panelContext, const ViewportView& view);
		// Each tool's Draw, in order: whether a handle of a tool is under the mouse.
		bool DrawTools(EditorPanelContext& panelContext, const ViewportView& view);
		// An operation of a tool runs (a gizmo drag).
		bool IsToolActive() const;
		void ResetTools(EditorContext& context);
	private:
		bool m_Focused = false;
		bool m_Hovered = false;    // The mouse is over the image (and no other window)
		bool m_Piloting = false;   // Looking through the scene's primary camera ("Game camera")
		ViewportImageArea m_Image;
		// A left press in the image that picks when it is released without moving (UpdateClickPick), as the click's
		// modifiers choose (the keymap's select actions).
		struct PendingClick
		{
			glm::vec2 Position { 0.0f };
		};
		std::optional<PendingClick> m_Click;
		CanvasModeView m_CanvasMode; // The 2D canvas mode (ViewportSettings::CanvasMode)
		CameraDrag m_CameraDrag = CameraDrag::None;
		// An asset dragged over the image this frame, and whether the release delivers it now.
		struct AssetDrag
		{
			AssetHandle Asset;
			bool Delivered = false;
		};
		std::optional<AssetDrag> m_Drag;
		// The placement label's lines as the text box takes them, made again when the label changes.
		std::vector<std::string> m_PlacementLabel;
		uint64_t m_PlacementLabelVersion = 0;
		bool m_CursorLocked = false; // By fly mode
		// The view's tools, the transform gizmo first (CreateViewportTools).
		std::vector<Scope<ViewportTool>> m_Tools = CreateViewportTools();
		ViewportToolInput m_ToolClaims;   // What the tools claimed of this frame's input
		bool m_OverToolHandle = false;    // A handle of a tool was under the mouse in the last frame drawn
		// The agent chip's text for the activity and age (in whole seconds) it was made for.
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
