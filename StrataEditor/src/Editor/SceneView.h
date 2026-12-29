#pragma once

#include "Editor/EditorCamera.h"
#include "Editor/StreamingView.h"
#include "Editor/ViewportRenderer.h"
#include "Editor/ViewportSelection.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/Base.h>
#include <Strata/Math/Ray.h>
#include <Strata/Renderer/TextureReadback.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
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

	// A view's options, saved with the project's editor state: slot 1's with ViewportToolSettings in one flat object, the
	// other slots' under "Views" (EditorViewport::ToJson).
	struct ViewportSettings
	{
		bool ShowGrid = true;
		bool ShowSelectionOutline = true;
		bool ShowSceneGizmos = true; // Light, camera and collider shapes
		// Collider shapes of every entity; off, only those of the selection (and its descendants), so scenes with thousands
		// of colliders stay readable and cheap.
		bool AllColliders = false;
		// Physics joints where the scene gizmos show: every joint's anchor, and the whole shape of the selection's joints and of
		// the joints of selected bodies (SceneGizmoSettings::Joints).
		bool ShowJoints = true;
		bool ShowStats = false;      // Frame time, draw calls and loading assets over the image
		// The edited scene's rulers (the Measure tool's, ViewportRuler); off, they show only while the Measure tool is on.
		bool ShowRulers = true;
		// Editor views (the editor camera while the game is not playing, see ViewportView::EditorView) light scenes that
		// have no light of their own with a preview sun and sky (SceneRenderOptions::PreviewEnvironment).
		bool PreviewLighting = true;
		// Editor views draw the game's screen-space UI (its HUD text and UI canvases), and a click selects a UI element; off, it
		// does not cover the scene being edited.
		bool ShowGameUI = false;
		// The 2D canvas mode (edit mode): the viewport shows a game UI canvas at its reference aspect ratio, through the
		// scene's camera with its UI, to place and size UI elements with handles (Panels/CanvasModeView). Slot 1's only: the
		// Scene view shows that view alone while it is on.
		bool CanvasMode = false;
		// Colors the image by streaming state or level of detail (StreamingView), in every view of the viewport, the game
		// view too.
		ViewportDebugView DebugView = ViewportDebugView::None;
		// While the edited scene is a world (or the game streams one): the squares of the cells loading, loaded and unloading
		// around the camera, colored by state (CellBoundsOverlay).
		bool CellBounds = false;
		// The walkable surface of the scene's navigation mesh (its NavMesh Surface's baked asset) around the camera, filled and
		// outlined (EditorNavMesh::DrawOverlay).
		bool Navigation = false;
		// The view looks through the scene's primary camera (with the editor's overlays) instead of its editor camera ("Game
		// camera", F8).
		bool PilotGameCamera = false;
		// Box selection in the view also takes what lies hidden behind other things (Blender's X-ray select; Alt+Z there):
		// through the scene's triangles (SceneQuery::QueryFrustum) instead of what the view's image shows.
		bool SelectThrough = false;
		// What the view draws its editor camera with (ResolveViewportQuality): the project's Graphics Quality, or a preset of
		// this editor's for the view, the person's machine apart from the project's choice (slots 2 to 4 start at Medium).
		// The Game view and the scene's camera always draw at the game's quality (EditorContext::GetGameQuality: the
		// project's, with the players' options while playing), also in the Scene view ("Game camera", the canvas mode:
		// GetSceneViewQuality).
		ViewportQuality Quality = ViewportQuality::Project;

		nlohmann::json ToJson() const;
		// Applies a ToJson document; absent values keep their current value. Fails (changing nothing) on invalid values.
		bool FromJson(const nlohmann::json& json, std::string* outError = nullptr);
	};

	// A pick's ray through the camera its image was rendered with, and how far the view sees along it.
	struct ViewportPickRay
	{
		Ray CastRay;
		float MaxDistance = std::numeric_limits<float>::max();
	};

	// How a click in the viewport changes the selection.
	enum class ViewportPickMode : uint8_t
	{
		Replace = 0, // Select the clicked entity only; clicking empty space clears the selection
		Toggle,      // Ctrl: add or remove the clicked entity
		Add          // Shift: add the clicked entity
	};

	// The arrangements of the Scene view's views, as Blender's (EditorViewport::GetLayout).
	enum class SceneLayout : uint8_t
	{
		Single = 0, // Slot 1 (or the maximized view) alone
		SideBySide, // 1 left, 2 right (2 starts as Top)
		Stacked,    // 1 above 2 (2 starts as Front)
		Quad        // 2 Top upper left, 1 upper right, 3 Front lower left, 4 Right lower right
	};

	// "single", "sideBySide", "stacked", "quad" (saved state and commands).
	const char* SceneLayoutToString(SceneLayout layout);
	// The names above, case ignored.
	std::optional<SceneLayout> SceneLayoutFromString(std::string_view text);
	// As menus show it: "Single", "Side by Side", "Stacked", "Quad".
	const char* GetSceneLayoutName(SceneLayout layout);

	// The GPU memory a view of `size` pixels holds for the rows of its quality (RendererQuality's RowTraits::MemoryBytes
	// summed: shadow maps, the environment, reflections, probes, motion blur, GI), which the quality chip names. The render
	// targets every quality has alike are not counted.
	uint64_t GetQualityMemoryBytes(const RendererQualitySettings& quality, glm::uvec2 size);

	// One view of the Scene view's layout (slot 1 to 4): its editor camera (and the one it had in every scene the project
	// showed), its settings, its renderer (made on first use), the pixel size its sub-view shows, its pending pick and when
	// it was last shown. A view hidden for c_HiddenViewReleaseSeconds (outside the layout, its panel behind another tab,
	// collapsed or closed; not while another view of its layout is maximized and shows) lets its renderer's GPU memory go:
	// targets, cascades, probes and GI (ViewportRenderer::ReleaseTargets). The delay keeps a quick tab switch from losing
	// the temporal history and the GI's warm-up. Main thread only.
	class SceneView
	{
	public:
		static constexpr double c_HiddenViewReleaseSeconds = 5.0;
		// A pick whose GPU readback has not finished after this long is dropped (a lost or hung device).
		static constexpr std::chrono::seconds c_PickTimeout { 5 };
		static constexpr uint32_t c_DefaultWidth = 1280;
		static constexpr uint32_t c_DefaultHeight = 720;
		using Clock = std::chrono::steady_clock;

		explicit SceneView(uint32_t slot);
		~SceneView();

		SceneView(const SceneView&) = delete;
		SceneView& operator=(const SceneView&) = delete;

		// 1 to 4.
		uint32_t GetSlot() const { return m_Slot; }
		EditorCamera& GetCamera() { return m_Camera; }
		const EditorCamera& GetCamera() const { return m_Camera; }
		ViewportSettings& GetSettings() { return m_Settings; }
		const ViewportSettings& GetSettings() const { return m_Settings; }

		// Pixel size of the image the view's sub-view shows (zero while it is not shown). Captures of the view default to it.
		void SetSize(const glm::uvec2& size) { m_Size = size; }
		const glm::uvec2& GetSize() const { return m_Size; }
		// The sub-view's aspect ratio, or the default capture size's while it has no size.
		float GetAspectRatio() const;

		// The view's renderer, made on first use; null without an initialized renderer (headless editors).
		ViewportRenderer* GetRenderer();
		// The renderer when it exists (never made here).
		ViewportRenderer* FindRenderer() { return m_Renderer.get(); }
		const ViewportRenderer* FindRenderer() const { return m_Renderer.get(); }

		// The path-traced view (ViewportDebugView::PathTraced) shows the normal picture for now, keeping its samples, to compare the
		// two. Not saved.
		bool ShowsNormalPicture() const { return m_ShowNormalPicture; }
		// Opens the path-traced view, or flips the open one between its picture and the normal one.
		void FlipPathTraced();
		// Shows `view`, the path-traced one with its own picture.
		void SetDebugView(ViewportDebugView view);
		// The settings the next session starts with: flipped to the normal picture, the view is not traced again then.
		ViewportSettings GetSavedSettings() const;

		// The view was drawn at `now` (its panel rendered it): the release waits again.
		void MarkShown(Clock::time_point now) { m_LastShown = now; }
		// When the view was last drawn; nothing before its first time.
		const std::optional<Clock::time_point>& GetLastShown() const { return m_LastShown; }
		// Releases the renderer's GPU memory when the view was last shown c_HiddenViewReleaseSeconds or more before `now` and it
		// still holds targets. A renderer that was never shown (one tests render through directly) is left alone. True when it
		// released them now.
		bool ReleaseIfHiddenSince(Clock::time_point now);

		// Frames the entities (with their descendants) in the view's camera, or the whole scene when the span is empty.
		// False (camera unchanged) when there is nothing to frame.
		bool Focus(EditorContext& context, std::span<const Entity> entities);
		// Frames an entity (with its descendants) unless it can be looked at already: its middle is in the view and it is no speck.
		void Reveal(EditorContext& context, Entity entity);
		// The view's first look at the active scene: a free view looks along the scene's primary camera (keeping its
		// orientation when there is none), an axis view keeps its axis; both fit the scene's renderable content
		// (EditorCamera::FitBounds) but for surroundings far larger than the rest (SceneBounds::GetContentBounds). outPendingMeshes receives meshes that were still loading (placeholder boxes stood in for
		// them). False (camera unchanged) for a scene without active entities.
		bool FrameScene(EditorContext& context, std::vector<AssetHandle>* outPendingMeshes = nullptr);

		// The camera of each scene asset the view has shown, so every scene opens with the view it was left with. Stores the
		// current camera for `scene` (nothing for an invalid handle).
		void StoreSceneCamera(AssetHandle scene);
		// Switches to the camera stored for `scene`. False (camera unchanged) when there is none.
		bool RestoreSceneCamera(AssetHandle scene);
		bool HasSceneCamera(AssetHandle scene) const { return m_SceneCameras.contains(scene); }
		// Forgets the cameras of scenes for which `keep` returns false (deleted scene assets).
		void PruneSceneCameras(const std::function<bool(AssetHandle)>& keep);

		// Starts picking the entity at a pixel of the renderer's last frame (a GPU readback, finished by UpdatePicking over
		// the next frames). imageSize is the pixel size of the image the click was on: when the renderer's last frame has
		// another size (the sub-view is being resized), the pixel would point elsewhere and the click is not picked. Replaces a
		// pending pick. False when no pick was started.
		// `pickRay` is the pixel's ray through the camera the image was rendered with: a click on what is locked picks through
		// it (what is behind, SceneRaycast with the view's query filter), and a Replace click within
		// ViewportSelection::c_CycleRadiusPixels of the last one, on the single selected entity, picks the next one along it
		// (click cycling). Without one, neither.
		bool RequestPick(const glm::uvec2& pixel, const glm::uvec2& imageSize, ViewportPickMode mode, const std::optional<ViewportPickRay>& pickRay = {});
		bool IsPickPending() const { return m_Pick != nullptr || m_Box != nullptr; }
		// Starts a box selection that reads the entity IDs of a rectangle of the renderer's last frame (pixels of an image of
		// `imageSize`; `camera`: the camera it was rendered with). Replaces a pending box. False when none was started (the
		// renderer has no frame of that size).
		bool RequestBoxSelect(const SceneScreenRect& rect, const glm::uvec2& imageSize, BoxSelectMode mode, const SceneCamera& camera);
		// Once per frame: applies a finished pick or box to the selection. Those of a scene that is no longer active (play
		// mode started or stopped meanwhile) are dropped.
		void UpdatePicking(EditorContext& context);

		// The layout whose role the view holds (slots 2 to 4): its axis and lock, given when that layout showed the view after
		// another layout or none had (EditorViewport::SetLayout). Nothing before any layout showed it.
		const std::optional<SceneLayout>& GetPreparedLayout() const { return m_PreparedLayout; }
		bool IsPrepared() const { return m_PreparedLayout.has_value(); }
		void SetPreparedLayout(std::optional<SceneLayout> layout) { m_PreparedLayout = layout; }

		// The saved state of slots 2 to 4: {"View", "Camera", "Cameras", "Settings" (the view's keys only), "PreparedFor" (a
		// layout's name, or null)}.
		nlohmann::json ToJson() const;
		// Applies a ToJson document (keys absent keep their defaults); fails, changing nothing, on invalid values.
		bool FromJson(const nlohmann::json& json, std::string* outError = nullptr);
		// Slot 1's parts of the state file, kept where files before the views had them.
		void SetState(const EditorCamera& camera, const ViewportSettings& settings, std::map<AssetHandle, EditorCamera> sceneCameras,
			std::optional<EditorCamera> unassignedCamera);
		const std::map<AssetHandle, EditorCamera>& GetSceneCameras() const { return m_SceneCameras; }
		// The view's defaults: camera, settings (Medium for slots 2 to 4), no scene cameras, nothing pending.
		void ResetState();
	private:
		struct PendingPick
		{
			Scope<TextureReadback> Readback;
			std::weak_ptr<Scene> PickedScene;
			ViewportPickMode Mode = ViewportPickMode::Replace;
			Clock::time_point Requested;
			glm::vec2 Pixel = glm::vec2(0.0f);
			std::optional<ViewportPickRay> PickRay;
		};
		struct PendingBox
		{
			Scope<ViewportSelection::BoxReadback> Readback;
			BoxSelectMode Mode = BoxSelectMode::Replace;
		};
		// The last click's pixel and what it picked, for click cycling.
		struct LastClick
		{
			glm::vec2 Pixel = glm::vec2(0.0f);
			UUID Picked = UUID::Null();
		};
		// Resolves a finished pick: the ID under the pixel, through what is locked, cycling along the ray.
		Entity ResolvePick(EditorContext& context, Scene& scene, const PendingPick& pick, uint32_t id);
	private:
		uint32_t m_Slot = 1;
		EditorCamera m_Camera;
		std::map<AssetHandle, EditorCamera> m_SceneCameras;
		// The camera of a state file without per-scene cameras, for the first scene that opens without one.
		std::optional<EditorCamera> m_UnassignedCamera;
		ViewportSettings m_Settings;
		bool m_ShowNormalPicture = false;
		glm::uvec2 m_Size = { 0, 0 };
		Scope<ViewportRenderer> m_Renderer;
		std::optional<Clock::time_point> m_LastShown;
		Scope<PendingPick> m_Pick;
		Scope<PendingBox> m_Box;
		std::optional<LastClick> m_LastClick;
		std::optional<SceneLayout> m_PreparedLayout;
	};

}
