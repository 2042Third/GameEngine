#pragma once

#include "Editor/CellBoundsOverlay.h"
#include "Editor/StreamingView.h"

#include <Strata/Core/Base.h>
#include <Strata/Core/UUID.h>
#include <Strata/Renderer/DebugDraw.h>
#include <Strata/Renderer/PlanarReflectionOrder.h>
#include <Strata/Renderer/RendererQuality.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorCamera;
	class EditorContext;
	class PlacementPreview;
	class Scene;
	struct SceneGizmoSettings;
	struct ViewportSettings;

	// The camera a viewport image is rendered from, chosen by ResolveViewportView.
	struct ViewportView
	{
		SceneCamera Camera;
		bool FromScene = false;      // The scene's primary camera (otherwise the editor camera)
		// The scene camera's lens when it has depth of field (CameraLens::FromEntity): views through it defocus as the game does,
		// captures included; the editor camera never has one.
		std::optional<CameraLens> Lens;
		bool EditorOverlays = false; // Whether editor overlays and tools belong on this view by default
		// The editor camera while the game is not playing (editing or simulating): views for working on the scene, where
		// the viewport settings' preview lighting and hidden game UI apply. Views through the scene's camera and of the
		// running game show the scene as the game does.
		bool EditorView = false;
		std::string Notice;          // Shown over the image, e.g. when the scene has no camera to play from
		// Where the game's screen lies in the image (SceneRenderOptions::ScreenView): the whole image, unless the 2D canvas
		// mode zooms and pans it.
		SceneScreenView ScreenView;
		// The scene has no camera but screen-space UI to show (ResolveGameView): an empty black frame with the scene's UI over
		// it, as GameRenderer shows a menu scene without a camera.
		bool OverlayOnly = false;
		// The editor grid's plane and fade distance for this view (SetEditorGrid): the ground, fading out far beyond the
		// orbit distance, unless an orthographic view of the editor camera faces another plane.
		SceneGridPlane GridPlane = SceneGridPlane::XZ;
		float GridFadeDistance = c_MinGridFadeDistance;
		bool GridBehindScene = false; // SceneRenderOptions::GridBehindScene
		// What the view leaves out by the entities' visibility bits (SceneRenderOptions::ExcludeProxyBits and RequireProxyBits):
		// a Scene view's (ResolveSceneView: what is hidden for editing, what its local view does not isolate); nothing for the
		// Game view and game captures.
		ProxyVisibilityFilter Visibility;
		// An entity a Scene view tints faintly (what a click would pick under the mouse; invalid: none), with the color.
		Entity HoverTint;
		glm::vec4 HoverTintColor = glm::vec4(0.0f);

		// The grid fades out no nearer than this (meters), and no nearer than c_GridFadePerDistance times the orbit distance.
		static constexpr float c_MinGridFadeDistance = 100.0f;
		static constexpr float c_GridFadePerDistance = 10.0f;
		// The grid of a view through the editor camera: the plane an axis view faces (the ground for Top, Bottom and free
		// views), fading out at max(c_MinGridFadeDistance, c_GridFadePerDistance * distance) in perspective and never in an
		// orthographic view. Orthographic front, back, right and left views draw it behind the scene: their upright plane
		// through the origin would otherwise hatch everything behind it.
		void SetEditorGrid(const EditorCamera& camera);
	};

	enum class ViewportCameraSource : uint8_t
	{
		Automatic = 0, // The scene's primary camera in play mode (the editor camera when there is none), else the editor camera
		Editor,        // The editor camera, as an editor view also while playing (the Scene view)
		Scene          // The scene's primary camera; fails without one (the Game view)
	};

	// Chooses the camera for the editor's active scene: Automatic (captures) looks through the scene's primary camera in
	// play mode and uses the editor camera while editing and simulating; the panels pass Editor (the Scene view) or Scene
	// (the Game view). Nullopt (with an error) only for ViewportCameraSource::Scene without a camera.
	// The editor camera is the one of the Scene view's view `slot` (1 to 4; 0: the active view, EditorViewport::GetActiveView).
	std::optional<ViewportView> ResolveViewportView(EditorContext& context, ViewportCameraSource source, float aspectRatio, std::string* outError = nullptr,
		uint32_t slot = 0);
	// The Scene view's 3D view at `aspectRatio`: through the scene's primary camera with Game camera on
	// (ViewportSettings::PilotGameCamera; EditorOverlays and EditorView set), else the editor camera (with a notice when Game
	// camera finds no primary camera). What the Scene view draws, and what scene.raycast and asset.place {viewport} cast
	// through.
	// `slot`: the view (1 to 4; 0: the active one), whose settings and camera it reads.
	std::optional<ViewportView> ResolveSceneView(EditorContext& context, float aspectRatio, uint32_t slot = 0);

	// The scene gizmos a view's settings ask for, before the view's camera and icon size are set: the colliders of every
	// entity with All Colliders, else of the outlined entities (the selection's subtrees, sorted by handle); the outlined
	// entities' light ranges; with Joints (ViewportSettings::ShowJoints) every joint's anchor, and the whole gizmo of the
	// outlined joints and of the joints of outlined bodies.
	SceneGizmoSettings MakeViewGizmoSettings(const ViewportSettings& settings, std::span<const Entity> outlined);

	class ViewportRenderer;

	// The Game view's view: the scene's primary camera (ViewportCameraSource::Scene); without one, when the scene has
	// screen-space UI (SceneRenderer::HasOverlayContent of `renderer`), a view of only that UI over black (OverlayOnly), as
	// GameRenderer shows a menu scene without a camera. Nullopt (with an error) for a scene with neither.
	std::optional<ViewportView> ResolveGameView(EditorContext& context, ViewportRenderer& renderer, float aspectRatio, std::string* outError = nullptr);
	// How a view shows the scene beyond the overlays: preview lighting and the game's screen-space UI, from the viewport
	// settings for editor views (ViewportView::EditorView), as the game shows them otherwise.
	SceneRenderOptions GetViewportRenderOptions(const ViewportView& view, const ViewportSettings& settings);

	// What quality an editor view draws with: the project's Renderer.Quality section, or a preset of the person's for the
	// view (ViewportSettings::Quality, viewport.capture's quality). The numbers are saved: never renumber them.
	enum class ViewportQuality : uint8_t
	{
		Project = 0,
		Low,
		Medium,
		High,
		Ultra
	};
	const char* ViewportQualityToString(ViewportQuality quality); // "project", "low", "medium", "high", "ultra"
	std::optional<ViewportQuality> ViewportQualityFromString(std::string_view name);
	// The settings a view's quality stands for: Project is RendererQuality::GetProjectQuality(), the others their preset's.
	RendererQualitySettings ResolveViewportQuality(ViewportQuality quality);
	// What the Scene view draws `view` with: `game`, the game's quality (EditorContext::GetGameQuality: the project's, with
	// the players' options while playing), for the scene's camera (ViewportView::FromScene, with "Game camera" or behind the
	// canvas mode: as the Game view and the game draw it), `setting` (ViewportSettings::Quality) for the editor camera.
	// viewport.capture draws its view with it unless the request names a quality.
	RendererQualitySettings GetSceneViewQuality(const ViewportView& view, ViewportQuality setting, const RendererQualitySettings& game);

	// Frames of temporal anti-aliasing a single picture of a view settles over (SceneRendererStats::TemporalFrames): the
	// jitter's eight phases, after which the image is their mean, as the viewport's converged view shows it. Captures and the
	// project's picture render their still view again until then.
	constexpr uint32_t c_TemporalSettleFrames = SceneRenderer::c_TemporalJitterPhases;

	// What a finished viewport.capture's picture may lack, as JSON pointers to the fields of its result that say so (the
	// result's "incomplete"; empty: "complete"): every wait of a capture is bounded in frames, and the command still succeeds
	// when a bound runs out, so a client that needs a settled picture checks this list. `result` holds the capture's fields
	// (pendingAssets, texturesBelowWanted, stalePoses, pendingTextGlyphs, ui.pendingGlyphs, localShadowViewsPending,
	// reflectionProbesPending, renderStats, previewLighting, prefabEdit, debugView, notice when there is one), `stats` the frame's.
	// Preview lighting does not count for a prefab in prefab edit mode (prefabEdit), which it lights by design. The
	// temporal history counts only under TAA, the shadows view's counts and a lighting view's statistics only with those views,
	// and a notice (the view fell back to another camera) always.
	nlohmann::json ListIncompleteCapture(const nlohmann::json& result, const SceneRendererStats& stats);

	// Switches of SceneRendererSpecification one capture sets (viewport.capture {renderer}), to show what a technique does. A
	// capture with any renders through a renderer of its own (EditorViewport::GetSwitchedCaptureRenderer), made with the
	// capture renderer's specification and these over it, so no frame the editor, its views or a game draws changes; unset ones
	// keep the capture renderer's values. Named as the specification's fields.
	struct CaptureRendererSwitches
	{
		std::optional<bool> FadeLevelsOfDetail;
		std::optional<bool> GPUDriven; // True: GPUDrivenMode::Auto, false: Off (the CPU path)
		std::optional<bool> BatchAcrossMaterials;
		std::optional<bool> TextureStreaming;
		std::optional<bool> SpecularAntiAliasing;
		std::optional<bool> VisibilityFeedback;
		std::optional<bool> OcclusionCulling;
		std::optional<bool> DitherOutput;
		std::optional<bool> SpecularEnergyCompensation;
		std::optional<bool> HorizonFade;
		std::optional<bool> HorizonCut;
		std::optional<bool> SpatialReflectionResolve;
		std::optional<bool> SpatialReflectionSkips;
		std::optional<bool> AmbientOcclusionDepthLevels;
		std::optional<float> GlobalIlluminationBounceGain; // GlobalIlluminationSettings::BounceGain: 0 is one bounce
		std::optional<float> FXAASubpixel;                 // 0.25 or 0.75

		bool IsSet() const;
		void Apply(SceneRendererSpecification& specification) const;
		// The set ones, by name.
		nlohmann::json ToJson() const;
		// viewport.capture's renderer object: nullopt, with the reason, for a name it does not know or a value of another type
		// or outside its range.
		static std::optional<CaptureRendererSwitches> FromJson(const nlohmann::json& value, std::string* outError);
		// The JSON Schema of the object, with a description of every switch for agents.
		static nlohmann::json GetSchema(std::string description);

		bool operator==(const CaptureRendererSwitches& other) const;
	};

	// What a view's last successful Render showed of the game: live captures (viewport.capture {live}) pair a view's frames
	// with the game's fixed steps, and the sun's Inspector line names the quality the Scene view's frame was drawn with.
	struct ViewportRenderStamp
	{
		uint64_t RenderCount = 0; // SceneRenderer::GetRenderCount after that Render (0: none yet)
		uint64_t PlaySession = 0; // EditorContext::GetPlaySession while the game ran, 0 while editing
		uint64_t FixedSteps = 0;  // EditorContext::GetFixedStepCount then: the steps the frame shows
		bool FromScene = false;   // The view looked through the scene's camera (ViewportView::FromScene): the game's quality
	};

	// What a view's latest frame made of one of the scene's planar reflections (SceneRenderer::GetPlanarReflections).
	struct PlanarReflectionReport
	{
		UUID Plane = UUID::Null();
		PlanarReflectionOrder::State State = PlanarReflectionOrder::State::OutsideView;
		float Coverage = 0.0f; // Share of the view it covers
		float Fade = 0.0f;
		double Distance = 0.0; // Meters from the camera to its nearest point
		glm::uvec2 Size = glm::uvec2(0); // Pixels of its picture, when it is drawn
		// What it took of the GPU's time a few frames ago: its view of the scene, and its part of the passes that lay the pictures on
		// the surfaces. Null until it was timed.
		std::optional<float> Milliseconds;
	};

	// Renders the editor's active scene for the viewport or a capture, with the overlays the viewport settings enable:
	// the ground grid, the selection outline (selected entities and their descendants) and the light, camera and collider
	// shapes; editor views also get the settings' preview lighting and game UI (GetViewportRenderOptions). The settings'
	// debug view (StreamingView) colors every view, with or without overlays. Owns a SceneRenderer, so it needs an
	// initialized renderer. Main thread only.
	class ViewportRenderer
	{
	public:
		// `fades`: SceneRendererSpecification::FadeTextureLevels, FadeLevelsOfDetail and SpreadLightingUpdates (off for the
		// capture renderer, whose images wait for the levels they need and show them and every light's shadow at once).
		// `switches`: a capture's own (CaptureRendererSwitches), applied over that specification.
		explicit ViewportRenderer(const std::string& debugName, bool fades = true, const CaptureRendererSwitches& switches = {});

		ViewportRenderer(const ViewportRenderer&) = delete;
		ViewportRenderer& operator=(const ViewportRenderer&) = delete;

		// Renders into the output texture at `size` (render targets are recreated only when the size changes) at `quality`
		// (SceneRenderer::SetQuality, applied after the size, so Auto resolves for the image's rows): the Scene view's
		// GetSceneViewQuality, the game's for the Game view (EditorContext::GetGameQuality), the project's for the project's
		// picture, the request's for captures. `placement`: the ghost of an asset dragged over the Scene view, drawn with the
		// overlays (the Scene view passes it; captures and every other view never do). Returns false when nothing was
		// rendered: a zero size, or a failure the scene renderer logged.
		bool Render(EditorContext& context, const glm::uvec2& size, const ViewportView& view, const ViewportSettings& settings, bool overlays,
			const RendererQualitySettings& quality, const PlacementPreview* placement = nullptr);

		// Has what the view will draw a loaded scene with compiled on other threads while the scene waits to be shown: true once it is
		// (SceneRenderer::PreparePipelines). As the latest Render drew (its quality, its camera's kind, its overlays), which a scene
		// takes over; `playing`: the running game switches to the scene; `prefab`: prefab edit mode will show it. True at once for
		// a renderer that never rendered.
		bool PrepareScene(Scene& scene, const ViewportSettings& settings, bool playing, bool prefab);

		// Whether the next Renders draw the scene's planar reflections (on by default). Each takes one more view of the scene and its
		// memory, so of the Scene view's views only the active one draws them.
		void SetPlanarReflections(bool drawn) { m_PlanarReflections = drawn; }

		// How the next Renders draw the path-traced view (ViewportDebugView::PathTraced; its Enabled is the view's own). A view of the
		// viewport takes its samples' time from EditorViewport::GetPathTracingMilliseconds, a capture from here.
		void SetPathTracing(const PathTracingOptions& options) { m_PathTracing = options; }

		// Display-ready RGBA8 image of the last Render (null before the first one or after a failed resize).
		nvrhi::ITexture* GetOutputTexture() const { return m_Renderer->GetOutputTexture(); }
		glm::uvec2 GetSize() const { return m_Renderer->GetViewportSize(); }
		const SceneRendererStats& GetStats() const { return m_Renderer->GetStats(); }
		// The GPU's side of the latest frame whose GPU work is known (SceneRenderer::GetGPUStats).
		const SceneRendererGPUStats& GetGPUStats() const { return m_Renderer->GetGPUStats(); }
		// The textures the last Render drew coarser than its view wants them: the level the texture streamer works out from
		// the view's report (TextureStreamingPolicy::ComputeWantedLevel), known from the first render on, while the streamer's
		// own wanted level follows a frame later. A texture counts as loaded with its mip tail, so a picture that must show
		// the view's detail (captures, the project's picture) renders again while this is not 0.
		uint32_t CountTexturesBelowWanted() const;
		// What the debug view of the last Render found (empty without one).
		const StreamingViewStats& GetDebugViewStats() const { return m_StreamingView.GetStats(); }
		// What the shadows debug view counted in the newest frame whose counts came back (SceneRenderer::GetShadowViewStats).
		const ShadowViewStats& GetShadowViewStats() const { return m_Renderer->GetShadowViewStats(); }
		// What the lighting view of the latest renders measured (SceneRenderer::GetLightingViewStats; empty without one).
		const std::optional<LightingViewStats>& GetLightingViewStats() const { return m_Renderer->GetLightingViewStats(); }
		SceneRenderer& GetSceneRenderer() { return *m_Renderer; }
		// Whether the renderer's overlay passes would draw screen-space content of the scene (its game UI).
		bool HasOverlayContent(Scene& scene) const { return m_Renderer->HasOverlayContent(scene); }
		// The scene's planar reflections as the latest Render saw them, and that of one entity (null: the view did not look at it).
		std::vector<PlanarReflectionReport> GetPlanarReflections() const;
		std::optional<PlanarReflectionReport> FindPlanarReflection(Entity entity) const;
		// Whether the latest Render looked at the scene's planar reflections: not in a debug view of values, nor when they are switched
		// off for the view.
		bool ShowsPlanarReflections() const { return m_ShowedPlanarReflections; }
		// The planes the last Render with overlays outlined faintly (sorted by entity handle), as the frame before did not draw them.
		std::span<const Entity> GetFaintPlanes() const { return m_FaintPlanes; }
		// Where the camera of the last successful Render stood.
		const glm::vec3& GetViewPosition() const { return m_ViewPosition; }
		// The GPU's time for a frame a few frames ago, its mirrored views included. Null until it was timed.
		std::optional<float> GetFrameMilliseconds() const;
		// The scene of the last successful Render.
		const std::weak_ptr<Scene>& GetRenderedScene() const { return m_RenderedScene; }
		// The game's state the last successful Render showed.
		const ViewportRenderStamp& GetRenderStamp() const { return m_RenderStamp; }
		// Frees the render targets until the next Render, once the GPU has finished the work submitted with them
		// (Renderer::ReleaseDeferred).
		void ReleaseTargets() { m_Renderer->SetViewportSize(0, 0); }
		// The cell bounds of the last Render (ViewportSettings::CellBounds).
		const CellBoundsOverlay& GetCellBounds() const { return m_CellBounds; }
	private:
		// The options of a view's frame that decide what it is drawn with, for Render and PrepareScene alike.
		SceneRenderOptions MakeRenderOptions(const ViewportView& view, const ViewportSettings& settings, bool overlays, bool playing, bool prefab) const;
		// The world's cell squares around the camera (ViewportSettings::CellBounds): the running game's streamer while it
		// plays, the editor's world otherwise. Called only while the setting is on.
		void DrawCellBounds(EditorContext& context, const ViewportView& view);
		// The selected entities and their descendants (outlined, and whose colliders are drawn), collected again only when
		// the selection, the scene or its hierarchy changed.
		void UpdateSelectionSubtrees(EditorContext& context, const Ref<Scene>& scene);
		// Records a successful Render of the active scene (m_RenderedScene and m_RenderStamp).
		void OnRendered(EditorContext& context, const ViewportView& view);
		PlanarReflectionReport Describe(const PlanarReflection& reflection, Scene& scene) const;
	private:
		Scope<SceneRenderer> m_Renderer;
		bool m_PlanarReflections = true;
		bool m_ShowedPlanarReflections = true;
		glm::vec3 m_ViewPosition = glm::vec3(0.0f);
		DebugDraw m_DebugDraw;
		StreamingView m_StreamingView;
		CellBoundsOverlay m_CellBounds;
		std::vector<Entity> m_Outlined;
		std::vector<Entity> m_FaintPlanes; // Planar reflections the Render before did not draw (its capacity reused)
		// The tints of a frame with a material's target: the target's first (the first color of an entity wins), then the
		// debug view's (its capacity reused).
		std::vector<SceneEntityTint> m_PlacementTints;
		std::vector<SceneEntityTint> m_HoverTints; // The frame's tints with ViewportView::HoverTint after them (its capacity reused)
		std::vector<UUID> m_OutlinedSelection;
		std::weak_ptr<Scene> m_OutlinedScene;
		uint64_t m_OutlinedHierarchyVersion = 0;
		bool m_OutlinedValid = false;
		PathTracingOptions m_PathTracing;
		bool m_SingleImages = false; // The capture renderer (made without fades): its pictures never blur
		std::weak_ptr<Scene> m_RenderedScene;
		ViewportRenderStamp m_RenderStamp;
		// The latest Render's view (its camera, screen and filters) and whether it had overlays; none before the first.
		std::optional<ViewportView> m_LastView;
		bool m_LastOverlays = false;
		// What an OverlayOnly view renders under the scene's UI: nothing, with neutral post-processing (made on first use).
		Scope<Scene> m_EmptyScene;
	};

}
