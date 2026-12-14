#pragma once

#include "Editor/PlacementPreview.h"
#include "Editor/StreamingView.h"
#include "Editor/TransformEdit.h"
#include "Editor/TransformSnap.h"

#include <Strata/Animation/AnimationEditPose.h>
#include <Strata/Renderer/SceneRenderer.h>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	// The image size of the Game view (GameViewPanel): the panel's, an aspect ratio, a fixed size, or what the game asked
	// for (IGameWindow::SetResolution).
	enum class GameViewMode : uint8_t
	{
		Free = 0,       // Fills the panel
		Aspect16x9,     // The largest image of that aspect inside the panel, letterboxed
		Aspect16x10,
		Aspect4x3,
		Aspect21x9,
		Fixed1920x1080, // Renders at exactly those pixels, scaled to fit the panel
		Fixed1280x720,  // The export's default window
		Custom,         // GameViewSettings::Width x Height, scaled to fit
		GameRequest     // The resolution the running game asked for (Free while it asked for none)
	};
	// "free", "16:9", "16:10", "4:3", "21:9", "1920x1080", "1280x720", "custom", "game".
	const char* GameViewModeToString(GameViewMode mode);
	std::optional<GameViewMode> GameViewModeFromString(std::string_view text);

	// The edit pose as viewport settings and commands name it: "rest" or "clipStart".
	const char* AnimationEditPoseToString(AnimationEditPose pose);
	// The choices as the UI offers them (the Inspector's Animator row and the Scene view's Camera menu), in this order.
	inline constexpr AnimationEditPose c_EditPoses[] = { AnimationEditPose::ClipStart, AnimationEditPose::Rest };
	const char* GetEditPoseLabel(AnimationEditPose pose); // "First frame of the animation", "Rest pose"
	std::optional<AnimationEditPose> AnimationEditPoseFromString(std::string_view text);

	struct GameViewSettings
	{
		static constexpr uint32_t c_MinSize = 16;
		static constexpr uint32_t c_MaxSize = 8192;

		GameViewMode Mode = GameViewMode::Free;
		uint32_t Width = 1280;  // GameViewMode::Custom
		uint32_t Height = 720;
	};

	// The settings of the editor's tools in the viewport, shared by all of its views: the transform gizmo (operation, space,
	// snapping), the edit pose, the Game view's image size, and the colors the editor's theme gives the views. They are saved
	// with the other viewport settings, in the flat "Settings" object of the project's EditorViewport.json (the theme's colors
	// are not saved), and viewport.getSettings and viewport.setSettings hand their parameters to this struct.
	struct ViewportToolSettings
	{
		static constexpr float c_MaxTranslateSnap = 10000.0f;
		static constexpr float c_MaxRotateSnap = 360.0f;
		static constexpr float c_MaxScaleSnap = 100.0f;

		GizmoOperation Gizmo = GizmoOperation::Translate;
		// The operation T goes back to from the Resize tool: the one in use before Resize was chosen. The saved state holds it
		// as the Gizmo while Resize is on (EditorViewport::ToJson), so older editors read the file.
		GizmoOperation ResizeReturn = GizmoOperation::Translate;
		GizmoSpace Space = GizmoSpace::World;
		// What the gizmo and the modal transform turn and scale the selection around; the gizmo is drawn there.
		TransformPivot Pivot = TransformPivot::Median;
		// Drags snap while this is on; holding Ctrl inverts it for a drag.
		bool Snap = false;
		// What moves snap to (Blender's Snap To): a step (Increment or Grid) and elements near the mouse (vertices, edges, edge
		// centers, surfaces, the 3D cursor), which win while one is near. Saved as "SnapTargets", with the step in the flat
		// "SnapTo" older editors read (Increment when the set holds neither step).
		SnapTargets SnapTo = { SnapTarget::Increment };
		// What of the selection lands on an element (Blender's Snap Base).
		SnapBase SnapWith = SnapBase::Closest;
		// A move snapped onto a surface turns the selection's up axis (+Y) along its normal (Blender's Align Rotation to Target).
		bool AlignToSurface = false;
		// Snapping steps: world units, degrees and scale factor.
		float TranslateSnap = 0.5f;
		float RotateSnap = 15.0f;
		float ScaleSnap = 0.1f;
		// What skinned characters of the edited scene show while it does not play (AnimationPreview::SetEditPose): the first
		// frame of what they play on start (a level looks as it will), or their skeleton's rest pose. Every view of the edited
		// scene follows it; the Scene view's Camera menu and the Animator's Inspector offer it.
		AnimationEditPose EditPose = AnimationEditPose::ClipStart;
		// The Game view's image size.
		GameViewSettings GameView;

		// The selection outline's display color. Not saved: the editor's theme sets it (its accent).
		glm::vec4 SelectionColor = SceneRenderOptions().SelectionColor;
		// The colors of the ghost of an asset dragged over the Scene view (PlacementPreview). Not saved: the editor's theme sets
		// them.
		PlacementColors Placement = PlacementColors::Default();
		// The debug views' colors. Not saved: the editor's theme sets them.
		ViewportDebugColors DebugColors;
		// How large the scene gizmos' icons and markers are drawn (SceneGizmoSettings::IconPixels times this): the editor's
		// interface scale, so that they read at 150% as at 100%. Not saved: the editor sets it every frame.
		float GizmoScale = 1.0f;

		// The snapping step of an operation as a drag shows it next to its amount: "0.5 m", "Grid 0.5 m", "15°", "0.1"; a move
		// without a step names its element targets ("Vertex, Surface").
		std::string GetSnapStepText(GizmoOperation operation) const;
		// The snapping step of an operation: TranslateSnap, RotateSnap or ScaleSnap (0 for None).
		float GetSnapStep(GizmoOperation operation) const;

		// Adds its saved keys to a "Settings" object: Gizmo, Space, Pivot, Snap, SnapTo, SnapTargets, SnapBase, AlignToSurface,
		// TranslateSnap, RotateSnap, ScaleSnap, GameView ({Mode, Width, Height}) and EditPose.
		void WriteJson(nlohmann::json& settings) const;
		// Reads its keys of a "Settings" object, whose other keys are not its own and are left alone; absent keys keep their
		// value. Fails (changing nothing) on an invalid value, naming its key.
		bool ReadJson(const nlohmann::json& settings, std::string* outError = nullptr);

		// The viewport.setSettings parameters of these settings (gizmo, space, pivot, snap, snapTo, snapBase, alignToSurface,
		// translateSnap, rotateSnap, scaleSnap, gameView, editPose): their JSON Schemas, added to a schema's "properties".
		static void AddCommandSchema(nlohmann::json& properties);
		// Their values as viewport.getSettings returns them, added to `result`.
		void DescribeForCommand(nlohmann::json& result) const;
		// Applies those of `parameters` (the others are not its own and are left alone). Fails (changing nothing) on an invalid
		// value, naming its parameter.
		bool ApplyCommandParameters(const nlohmann::json& parameters, std::string* outError = nullptr);
	};

}
