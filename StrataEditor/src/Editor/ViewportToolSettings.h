#pragma once

#include "Editor/PlacementPreview.h"
#include "Editor/StreamingView.h"
#include "Editor/TransformEdit.h"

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
		GizmoSpace Space = GizmoSpace::World;
		// What the gizmo and the modal transform turn and scale the selection around; the gizmo is drawn there.
		TransformPivot Pivot = TransformPivot::Median;
		// Gizmo drags snap to the steps below while this is on; holding Ctrl inverts it for a drag.
		bool Snap = false;
		// Snapping steps: world units, degrees and scale factor.
		float TranslateSnap = 0.5f;
		float RotateSnap = 15.0f;
		float ScaleSnap = 0.1f;
		// What skinned characters of the edited scene show while it does not play (AnimationPreview::SetEditPose): their
		// skeleton's rest pose, or the first frame of what they play on start. Every view of the edited scene follows it.
		AnimationEditPose EditPose = AnimationEditPose::Rest;
		// The Game view's image size.
		GameViewSettings GameView;

		// The selection outline's display color. Not saved: the editor's theme sets it (its accent).
		glm::vec4 SelectionColor = SceneRenderOptions().SelectionColor;
		// The colors of the ghost of an asset dragged over the Scene view (PlacementPreview). Not saved: the editor's theme sets
		// them.
		PlacementColors Placement = PlacementColors::Default();
		// The debug views' colors. Not saved: the editor's theme sets them.
		ViewportDebugColors DebugColors;

		// Adds its saved keys to a "Settings" object: Gizmo, Space, Pivot, Snap, TranslateSnap, RotateSnap, ScaleSnap, GameView
		// ({Mode, Width, Height}) and EditPose.
		void WriteJson(nlohmann::json& settings) const;
		// Reads its keys of a "Settings" object, whose other keys are not its own and are left alone; absent keys keep their
		// value. Fails (changing nothing) on an invalid value, naming its key.
		bool ReadJson(const nlohmann::json& settings, std::string* outError = nullptr);

		// The viewport.setSettings parameters of these settings (gizmo, space, pivot, snap, translateSnap, rotateSnap, scaleSnap,
		// gameView, editPose): their JSON Schemas, added to a schema's "properties".
		static void AddCommandSchema(nlohmann::json& properties);
		// Their values as viewport.getSettings returns them, added to `result`.
		void DescribeForCommand(nlohmann::json& result) const;
		// Applies those of `parameters` (the others are not its own and are left alone). Fails (changing nothing) on an invalid
		// value, naming its parameter.
		bool ApplyCommandParameters(const nlohmann::json& parameters, std::string* outError = nullptr);
	};

}
