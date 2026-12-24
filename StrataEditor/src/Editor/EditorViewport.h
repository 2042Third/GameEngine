#pragma once

#include "Editor/EditorCamera.h"
#include "Editor/EditorVisibility.h"
#include "Editor/PlacementPreview.h"
#include "Editor/SceneCursor.h"
#include "Editor/SceneView.h"
#include "Editor/StreamingView.h"
#include "Editor/TransformEdit.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/ViewportRuler.h"
#include "Editor/ViewportToolSettings.h"

#include <Strata/Animation/AnimationEditPose.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Assert.h>
#include <Strata/Core/Base.h>
#include <Strata/Math/AABB.h>
#include <Strata/Renderer/TextureReadback.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;
	class UndoStack;

	// Where the Game view shows its image inside its area (UI units, relative to the area) and the pixels it renders.
	// An empty RenderSize: nothing to render (an empty area).
	struct GameViewFrame
	{
		glm::vec2 Offset = { 0.0f, 0.0f };
		glm::vec2 Size = { 0.0f, 0.0f };
		glm::uvec2 RenderSize = { 0, 0 };
	};

	// The Game view's image in an area of `areaSize` UI units with `pixelScale` framebuffer pixels per unit: the whole area
	// (Free, or GameRequest without a request), the largest rectangle of the mode's aspect ratio centered in it (rendered at
	// its pixels), or a fixed size rendered at exactly its pixels and scaled to fit (centered).
	GameViewFrame ComputeGameViewFrame(const GameViewSettings& settings, const glm::vec2& areaSize, const glm::vec2& pixelScale,
		const std::optional<glm::uvec2>& gameRequest);
	// The aspect ratio the mode keeps (width / height), or nothing for Free and GameRequest without a request.
	std::optional<float> GetGameViewAspectRatio(const GameViewSettings& settings, const std::optional<glm::uvec2>& gameRequest);
	// The fixed pixel size of the mode (fixed sizes, Custom, GameRequest with a request), or nothing.
	std::optional<glm::uvec2> GetGameViewFixedSize(const GameViewSettings& settings, const std::optional<glm::uvec2>& gameRequest);

	// Where the viewport panel shows the rendered image: its rectangle in UI units (ImGui coordinates, screen points) and
	// the framebuffer pixels per unit (above 1 on Retina and other high-density displays). The image is rendered at its
	// pixel size; mouse positions convert to pixels of it.
	struct ViewportImageArea
	{
		glm::vec2 Min = { 0.0f, 0.0f };
		glm::vec2 Size = { 0.0f, 0.0f };
		glm::vec2 PixelScale = { 1.0f, 1.0f };

		glm::uvec2 GetPixelSize() const;
		// The image pixel under a UI position; nullopt outside the image or for an empty one.
		std::optional<glm::uvec2> ToPixel(const glm::vec2& position) const;

		// Pixels per unit of a window: its viewport's own scale where the UI has one (multi-viewport support), otherwise
		// the display's, and 1 where neither is known (zero or invalid).
		static glm::vec2 ChoosePixelScale(const glm::vec2& viewportScale, const glm::vec2& displayScale);
	};

	// Where a view of the layout shows in the Scene view's image area (EditorViewport::ComputeViewRects).
	struct SceneViewRect
	{
		uint32_t Slot = 1;
		glm::vec2 Min = { 0.0f, 0.0f };
		glm::vec2 Size = { 0.0f, 0.0f };

		bool operator==(const SceneViewRect&) const = default;
	};

	// Up to four values, one per view, held in place: the panel asks for the shown views and their rectangles every frame,
	// which allocates nothing this way. Iterates like a standard container.
	template<typename T>
	class SceneViewList
	{
	public:
		static constexpr uint32_t c_Capacity = 4;

		SceneViewList() = default;
		SceneViewList(std::initializer_list<T> values)
		{
			for (const T& value : values)
				Add(value);
		}

		// Values past the capacity are a programming error: they assert and are dropped.
		void Add(const T& value)
		{
			ST_ASSERT(m_Count < c_Capacity, "A layout shows at most {} views", c_Capacity);
			if (m_Count < c_Capacity)
				m_Values[m_Count++] = value;
		}

		uint32_t size() const { return m_Count; }
		bool empty() const { return m_Count == 0; }
		const T& front() const { return m_Values[0]; }
		const T& operator[](uint32_t index) const { return m_Values[index]; }
		T* begin() { return m_Values.data(); }
		T* end() { return m_Values.data() + m_Count; }
		const T* begin() const { return m_Values.data(); }
		const T* end() const { return m_Values.data() + m_Count; }

		bool operator==(const SceneViewList& other) const { return std::equal(begin(), end(), other.begin(), other.end()); }
	private:
		std::array<T, c_Capacity> m_Values {};
		uint32_t m_Count = 0;
	};

	using SceneViewSlots = SceneViewList<uint32_t>;
	using SceneViewRects = SceneViewList<SceneViewRect>;

	// The editor's view of its scene, independent of any UI: four views (SceneView: a camera, settings and renderer each) of
	// which the layout shows one, two or four, the tools' settings they share, the renderers of the Game view and of
	// captures (created on first use; they need a GPU), and click picking. Owned by EditorContext; the ImGui viewport panel
	// draws it and feeds it input. Main thread only.
	class EditorViewport
	{
	public:
		static constexpr uint32_t c_MaxViews = 4;
		// Every view can have its own local view (a visibility bit each).
		static_assert(c_MaxViews == EditorVisibility::c_Views, "Each Scene view needs a local-view bit");
		static constexpr uint32_t c_DefaultWidth = SceneView::c_DefaultWidth;
		static constexpr uint32_t c_DefaultHeight = SceneView::c_DefaultHeight;
		// The split between sub-views (a fraction of the image area) stays within these.
		static constexpr float c_MinSplit = 0.05f;
		static constexpr float c_MaxSplit = 0.95f;

		EditorViewport();
		~EditorViewport();

		EditorViewport(const EditorViewport&) = delete;
		EditorViewport& operator=(const EditorViewport&) = delete;

		// A view by its slot (1 to c_MaxViews; others assert and give slot 1).
		SceneView& GetView(uint32_t slot);
		const SceneView& GetView(uint32_t slot) const;
		// The view the toolbar's chips, the keys of no hovered view and commands without `view` act on: one the layout shows.
		SceneView& GetActiveView() { return GetView(m_ActiveView); }
		const SceneView& GetActiveView() const { return GetView(m_ActiveView); }
		uint32_t GetActiveViewSlot() const { return m_ActiveView; }
		// False (nothing changes) for a slot outside 1 to c_MaxViews or one the layout does not show.
		bool SetActiveView(uint32_t slot);

		// The active view's camera and settings: what code that knows one view means (the Inspector, the world's streaming
		// around the camera, the canvas mode, thumbnails).
		EditorCamera& GetCamera() { return GetActiveView().GetCamera(); }
		const EditorCamera& GetCamera() const { return GetActiveView().GetCamera(); }
		ViewportSettings& GetSettings() { return GetActiveView().GetSettings(); }
		const ViewportSettings& GetSettings() const { return GetActiveView().GetSettings(); }
		// The tools' settings (the gizmo, the edit pose, the Game view's size, the theme's colors), shared by every view.
		ViewportToolSettings& GetToolSettings() { return m_ToolSettings; }
		const ViewportToolSettings& GetToolSettings() const { return m_ToolSettings; }

		// The layout and the views it shows. Quad returns, when left, to the layout it was entered from. A view a layout shows
		// after another layout or none showed it (GetPreparedLayout) takes that layout's role, as Blender's: Side by Side 2 Top;
		// Stacked 2 Front; Quad 2 Top, 3 Front, 4 Right, their rotation locked; orthographic, at view 1's target and distance,
		// so it shows what view 1 is working on. Any other view keeps its camera (Quad, Single, Quad again: the quad's views as
		// they were). Ends a maximized view.
		SceneLayout GetLayout() const { return m_Layout; }
		void SetLayout(SceneLayout layout);
		// The layout Quad was entered from (Single when it was not entered).
		SceneLayout GetLayoutBeforeQuad() const { return m_LayoutBeforeQuad; }
		// Shows one view alone and back (Blender's Ctrl+Space): a maximized view shows alone until the next call, which returns
		// to the layout it was maximized from. False (nothing changes) for a view the layout does not show.
		bool ToggleMaximized(uint32_t slot);
		// The layout a maximized view returns to; nothing while no view is maximized.
		std::optional<SceneLayout> GetMaximizedFrom() const { return m_MaximizedFrom; }
		// The views shown, in slot order: by the layout, or the maximized view alone.
		SceneViewSlots GetShownViews() const;
		// The views a layout shows, in slot order.
		static SceneViewSlots GetLayoutViews(SceneLayout layout);
		bool IsViewShown(uint32_t slot) const;
		// The split between the sub-views as fractions of the image area (x: the column, y: the row), each within c_MinSplit
		// and c_MaxSplit.
		const glm::vec2& GetSplit() const { return m_Split; }
		void SetSplit(const glm::vec2& split);
		// Where each shown view goes in an image area at `min` of `size` (UI units), a `gap` between sub-views: by the layout
		// and the split, whole units.
		// Each sub-view keeps at least `minViewSize` across while the area has room for two (the split is then moved, not
		// stored).
		SceneViewRects ComputeViewRects(const glm::vec2& min, const glm::vec2& size, float gap, float minViewSize = 0.0f) const;
		// Changes when the layout, the split, the active or the maximized view change (the panel's and tests' cue).
		uint64_t GetLayoutVersion() const { return m_LayoutVersion; }

		// Renderers of the Game view and a separate one for captures (any size, any camera): each keeps render targets of its
		// own size. Created on first use; null without an initialized renderer (headless editors). HasGameRenderer says
		// whether the Game view's exists, without creating it.
		ViewportRenderer* GetGameRenderer();
		bool HasGameRenderer() const { return m_GameRenderer != nullptr; }
		ViewportRenderer* GetCaptureRenderer();
		// The renderer of captures with switches of their own (viewport.capture {renderer}): the capture renderer without any,
		// else one made with them (kept for the next capture with the same switches, its targets released after each picture
		// as the capture renderer's), so that frames the editor draws never change. Shared: a capture holds the one it renders
		// with until it finished, also when a capture with other switches replaced it here.
		Ref<ViewportRenderer> GetSwitchedCaptureRenderer(const CaptureRendererSwitches& switches);
		// The renderer of a capture of the path-traced view, whose samples add up over the frames: no other capture renders with it
		// in between (a capture that comes while another holds it gets one of its own). Kept as the switched one is.
		Ref<ViewportRenderer> GetPathTracedCaptureRenderer(const CaptureRendererSwitches& switches);
		// The active view's renderer when it exists (never created here).
		const ViewportRenderer* FindRenderer() const { return GetActiveView().FindRenderer(); }
		// The Game view's renderer when it exists (never created here).
		const ViewportRenderer* FindGameRenderer() const { return m_GameRenderer.get(); }
		// Pixel size of the image the Game view renders (zero while it is hidden or closed). Captures of the scene's camera
		// default to it when the Game view keeps an aspect ratio.
		void SetGameViewSize(const glm::uvec2& size) { m_GameViewSize = size; }
		const glm::uvec2& GetGameViewSize() const { return m_GameViewSize; }

		// The GPU time a frame of a path-traced view may spend on its samples (PathTracingOptions::FrameMilliseconds; 0: one
		// sample), which the editor's frame loop sets by whether anybody works in it: more once nobody did for
		// c_PathTracingRestSeconds, whether or not the editor itself idles by then.
		static constexpr double c_PathTracingRestSeconds = 0.5;
		static constexpr float c_RestingPathTracingMilliseconds = 25.0f;
		// While another program has the focus, which may want the GPU.
		static constexpr float c_UnfocusedPathTracingMilliseconds = 5.0f;
		void SetPathTracingMilliseconds(float milliseconds) { m_PathTracingMilliseconds = milliseconds; }
		float GetPathTracingMilliseconds() const { return m_PathTracingMilliseconds; }

		// Moves view `slot`'s camera to view 1's target, distance and clip planes, keeping its axis, projection and lock: how a
		// view the layout shows starts on a scene it has no camera of.
		void CenterOnFirstView(uint32_t slot);
		// Every view's camera of `scene` (SceneView::StoreSceneCamera), and the 3D cursor while it shows.
		void StoreSceneCamera(AssetHandle scene);
		// Every view takes its camera of `scene`: the slots without one are listed in outFrame (to be framed). True when slot 1
		// had one.
		bool RestoreSceneCamera(AssetHandle scene, std::vector<uint32_t>* outFrame = nullptr);
		bool HasSceneCamera(AssetHandle scene) const { return GetView(1).HasSceneCamera(scene); }
		// Cameras, 3D cursors and rulers of scenes `keep` rejects go.
		void PruneSceneCameras(const std::function<bool(AssetHandle)>& keep);

		// The Scene view's 3D cursor (Editor/SceneCursor) of the edited scene. Each scene keeps its own: StoreSceneCamera keeps
		// it, RestoreSceneCursor takes the one of the scene that opens (hidden at the origin for a scene without one).
		SceneCursor& GetCursor() { return m_Cursor; }
		const SceneCursor& GetCursor() const { return m_Cursor; }
		void RestoreSceneCursor(AssetHandle scene);
		const std::map<AssetHandle, SceneCursor>& GetSceneCursors() const { return m_SceneCursors; }

		// The edited scene's rulers (Editor/ViewportRuler), oldest first. Each scene keeps its own as it keeps its cursor:
		// StoreSceneCamera keeps them, RestoreSceneCursor takes those of the scene that opens (none for a scene without).
		// AddRuler drops the oldest beyond ViewportRuler::c_MaxPerScene. GetRulersVersion changes with every change.
		const std::vector<ViewportRuler>& GetRulers() const { return m_Rulers; }
		void AddRuler(const ViewportRuler& ruler);
		// Removes the ruler at `index` (false when there is none), or all of them.
		bool RemoveRuler(size_t index);
		void ClearRulers();
		uint64_t GetRulersVersion() const { return m_RulersVersion; }
		const std::map<AssetHandle, std::vector<ViewportRuler>>& GetSceneRulers() const { return m_SceneRulers; }

		// The last confirmed duplicate and move (Shift+D), which Repeat Last (Blender's Shift+R, Edit > Repeat Last) repeats from
		// any view: its move, its pivot, and the undo step and record count it left. It repeats only while the history still
		// ends there (any other edit, an undo or a redo ends it): CanRepeat.
		struct RepeatRecord
		{
			TransformDelta Delta;
			TransformPivot Pivot = TransformPivot::Median;
			uint64_t Serial = 0;
			uint64_t RecordCount = 0;
		};
		const std::optional<RepeatRecord>& GetRepeat() const { return m_Repeat; }
		void SetRepeat(const RepeatRecord& record) { m_Repeat = record; }
		void ClearRepeat() { m_Repeat.reset(); }
		bool CanRepeat(const UndoStack& undo) const;

		// A pick of any view is pending.
		bool IsPickPending() const;
		// Once per frame: every view's finished pick.
		void UpdatePicking(EditorContext& context);
		// Changes the selection as a click on `entity` (invalid: empty space) does in the given mode.
		static void ApplyPick(EditorContext& context, Entity entity, ViewportPickMode mode);

		// Once per frame: views hidden for SceneView::c_HiddenViewReleaseSeconds let their GPU memory go (by the clock, which
		// tests set: SetClock); the views a maximized view hides count as shown while it shows. The number of views released
		// now.
		uint32_t ReleaseHiddenViews();
		// The clock ReleaseHiddenViews reads (steady_clock::now when empty), and the panel's views are shown by.
		void SetClock(std::function<SceneView::Clock::time_point()> clock) { m_Clock = std::move(clock); }
		SceneView::Clock::time_point Now() const { return m_Clock ? m_Clock() : SceneView::Clock::now(); }

		// Editor state saved per project: {"Strata": {"Format": "EditorViewport", ...}, "Camera": {...},
		// "Cameras": {"<scene handle>": {...}}, "Settings": {...}} for slot 1 (its ViewportSettings and the ViewportToolSettings,
		// flat, as before the views), "Views": [{"View": 2, ...}] for the other slots (SceneView::ToJson), "Layout",
		// "ActiveView", "Split", "Maximized" (the layout a maximized view returns to, or null), "Cursors" ({"<scene handle>":
		// SceneCursor::ToJson}, the scenes' 3D cursors that show), "Rulers" ({"<scene handle>": [ViewportRuler::ToJson]}, the
		// scenes that have any) and "Visibility" (EditorVisibility::ToJson: the scenes' hidden
		// and locked entities). Older editors still read it: they skip the keys they do not
		// know, the Resize tool is saved as "ResizeTool": true beside the "Gizmo" T returns to, and the Top and Bottom views'
		// pitch within +-89 (their "Axis" restores it). "Camera" is slot 1's current camera (all that files written before
		// per-scene cameras hold); loading a file without "Cameras" keeps it for the first scene that opens without a camera of
		// its own. Missing keys keep their defaults; a "View" outside 2 to 4 or any invalid value fails the load, changing
		// nothing.
		nlohmann::json ToJson() const;
		bool FromJson(const nlohmann::json& json, std::string* outError = nullptr);
		// The "Settings" object: slot 1's view settings and the tools' settings, in one flat object.
		nlohmann::json GetSettingsJson() const;
		bool Save(const std::filesystem::path& path, std::string* outError = nullptr) const;
		bool Load(const std::filesystem::path& path, std::string* outError = nullptr);
		// Default views, layout and settings, no scene cameras (another project is opened).
		void ResetState();

		// What the Scene views leave out for editing: hidden and locked entities, each view's local view (EditorVisibility).
		EditorVisibility& GetVisibility() { return m_Visibility; }
		const EditorVisibility& GetVisibility() const { return m_Visibility; }
		// Marks the active scene's entities for the views (EditorVisibility::Sync): once per frame before they render, and by
		// commands that read the marks right after changing the sets.
		void SyncVisibility(EditorContext& context);
		// The camera view `slot` had when it entered its local view, to return to when it leaves (viewport.localView).
		void SetLocalViewCamera(uint32_t slot, const EditorCamera& camera);
		std::optional<EditorCamera> TakeLocalViewCamera(uint32_t slot);

		// What an asset dragged over the Scene view would do if dropped now: fed by the Scene view's panel, drawn by the
		// renderer of the view under the pointer (only there: captures never show it).
		PlacementPreview& GetPlacementPreview() { return m_PlacementPreview; }
		const PlacementPreview& GetPlacementPreview() const { return m_PlacementPreview; }
	private:
		// Gives a view `layout` shows its role there (axis and lock) at view 1's target.
		void PrepareView(SceneView& view, SceneLayout layout);
		// The active view stays a shown one.
		void KeepActiveViewShown();
	private:
		std::array<SceneView, c_MaxViews> m_Views;
		uint32_t m_ActiveView = 1;
		SceneLayout m_Layout = SceneLayout::Single;
		SceneLayout m_LayoutBeforeQuad = SceneLayout::Single;
		std::optional<SceneLayout> m_MaximizedFrom;
		glm::vec2 m_Split = { 0.5f, 0.5f };
		uint64_t m_LayoutVersion = 0;
		ViewportToolSettings m_ToolSettings;
		glm::uvec2 m_GameViewSize = { 0, 0 };
		std::function<SceneView::Clock::time_point()> m_Clock;
		Scope<ViewportRenderer> m_GameRenderer;
		Scope<ViewportRenderer> m_CaptureRenderer;
		Ref<ViewportRenderer> m_SwitchedCaptureRenderer;
		CaptureRendererSwitches m_CaptureSwitches; // m_SwitchedCaptureRenderer's
		Ref<ViewportRenderer> m_PathTracedCaptureRenderer;
		CaptureRendererSwitches m_PathTracedCaptureSwitches; // m_PathTracedCaptureRenderer's
		float m_PathTracingMilliseconds = 0.0f;
		PlacementPreview m_PlacementPreview;
		EditorVisibility m_Visibility;
		std::array<std::optional<EditorCamera>, c_MaxViews> m_LocalViewCameras;
		SceneCursor m_Cursor;
		std::map<AssetHandle, SceneCursor> m_SceneCursors;
		std::vector<ViewportRuler> m_Rulers;
		std::map<AssetHandle, std::vector<ViewportRuler>> m_SceneRulers;
		uint64_t m_RulersVersion = 0;
		std::optional<RepeatRecord> m_Repeat;
	};

}
