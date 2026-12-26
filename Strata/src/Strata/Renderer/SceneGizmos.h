#pragma once

#include "Strata/Renderer/DebugDraw.h"
#include "Strata/Renderer/ProxyVisibility.h"
#include "Strata/Scene/Entity.h"

#include <glm/glm.hpp>

#include <optional>
#include <span>

namespace Strata
{

	class RenderScene;
	class Scene;

	// The view scene gizmos are drawn for (SceneGizmoSettings::View).
	struct SceneGizmoView
	{
		glm::mat4 ViewProjection = glm::mat4(1.0f); // Strata clip space (reversed-Z)
		glm::vec3 Position = glm::vec3(0.0f);
		glm::vec3 Right = glm::vec3(1.0f, 0.0f, 0.0f); // World directions of the image's +X and +Y
		glm::vec3 Up = glm::vec3(0.0f, 1.0f, 0.0f);
		// Vertical field of view in radians, or the vertical extent in world units of an orthographic view.
		float VerticalFOV = glm::radians(60.0f);
		bool Orthographic = false;
		float ViewportHeight = 720.0f; // Pixels
	};

	struct SceneGizmoSettings
	{
		bool Lights = true;
		bool Cameras = true;
		bool Colliders = true;
		// Colliders of every entity, or (false) only of ColliderEntities, e.g. the selection, sorted by entity handle.
		bool AllColliders = true;
		std::span<const Entity> ColliderEntities;
		// The range spheres of point lights, the cones of spot lights and the reach of rect lights for every light, or (false)
		// only for LightRangeEntities, e.g. the selection, sorted by entity handle: with a view the other lights are drawn as
		// their icons (a light's range would cover what is near it; a rect light keeps its face's outline), without one they
		// are left out (rect lights keep their outline).
		bool AllLightRanges = true;
		std::span<const Entity> LightRangeEntities;
		// Joints (components whose registration gives a joint gizmo: ComponentGizmoGroup::Joint): the whole gizmo of every
		// joint, or (false) only of the joints JointEntities lists and of those connected to a listed body (sorted by entity
		// handle, e.g. the selection's subtrees); the others show a muted marker at their anchor, and only within the view.
		bool Joints = true;
		bool AllJoints = false;
		std::span<const Entity> JointEntities;
		// Decals: the box (as the renderer projects it: the entity's transform times the decal's Size) with an arrow along the
		// way it projects (its -Y) of every decal, or (false) only of the decals DecalEntities lists (sorted by entity handle,
		// e.g. the selection's subtrees); with a view the others are icons, without one they are left out.
		bool Decals = true;
		bool AllDecals = true;
		std::span<const Entity> DecalEntities;
		// Planar reflections: the outline of every plane, and an arrow from its middle along the way it mirrors (its +Y) for every
		// plane or (false) only for those PlaneEntities lists (sorted by entity handle, e.g. the selection's subtrees).
		bool Planes = true;
		bool AllPlaneArrows = true;
		std::span<const Entity> PlaneEntities;
		// Planes whose reflection the view does not draw (sorted by entity handle): their outlines are faint.
		std::span<const Entity> FaintPlanes;
		bool AllPlanesFaint = false; // The view draws no reflections at all (its graphics quality)
		static constexpr float c_FaintPlaneAlpha = 0.35f;
		float CameraAspectRatio = 16.0f / 9.0f; // Shape of the camera frustums
		float MaxCameraFrustumLength = 10.0f;  // Camera frustums end at their far plane or this far, whichever is nearer
		// Long frustums (MaxCameraFrustumLength) for every camera, or (false) only for CameraFrustumEntities, e.g. the
		// selection, sorted by entity handle: the other cameras' frustums end CameraDisplaySize from them, as Blender draws a
		// camera at its display size, so that cameras far from the work never cross the view.
		bool AllCameraFrustums = true;
		std::span<const Entity> CameraFrustumEntities;
		float CameraDisplaySize = 1.0f;
		glm::vec4 CameraColor = { 0.85f, 0.85f, 0.85f, 1.0f };
		glm::vec4 ColliderColor = { 0.3f, 1.0f, 0.45f, 1.0f };
		// Joints: a hue apart from the selection's orange and the axes' red, green and blue. Joints sit on or inside their
		// bodies, so with Depth Tested what geometry hides is drawn again on top at JointHiddenAlpha (points and markers of every
		// group whole).
		glm::vec4 JointColor = { 0.9f, 0.82f, 0.24f, 1.0f };         // A whole joint gizmo: anchor, axes, limits, the line to body A
		glm::vec4 JointSecondaryColor = { 0.3f, 0.75f, 1.0f, 1.0f }; // The line to body B and the joint's live pose
		glm::vec4 JointWarningColor = { 1.0f, 0.2f, 0.2f, 1.0f };    // Broken joints and joints that cannot be simulated
		glm::vec4 JointMutedColor = { 0.55f, 0.55f, 0.55f, 0.9f };   // Anchors of the other joints, disabled and waiting joints
		float JointHiddenAlpha = 0.35f;
		// Passages (navigation doors): apart from the colliders' green, whose boxes often stand at the same place. Their boxes are
		// inside the door and its frame: what geometry hides is drawn again on top at PassageHiddenAlpha.
		glm::vec4 ShutColor = { 1.0f, 0.35f, 0.25f, 1.0f };
		glm::vec4 OpenColor = { 0.15f, 0.85f, 0.95f, 1.0f };
		float PassageHiddenAlpha = 0.6f;
		// Decals: a hue apart from the colliders' green, the joints' yellow and blue, the selection's orange and the axes.
		glm::vec4 DecalColor = { 0.85f, 0.45f, 1.0f, 1.0f };
		glm::vec4 PlaneColor = { 0.4f, 0.85f, 0.85f, 1.0f };
		DebugDrawDepth Depth = DebugDrawDepth::Tested;

		// With a view, shapes outside its frustum or further than MaxDistance from it are left out, and lights and cameras
		// whose shape would be smaller on screen than MinShapePixels (too small to read) are drawn as icons of IconPixels
		// instead (a few lines that face the view), so a scene with thousands of lights costs what is near and in view.
		std::optional<SceneGizmoView> View;
		float MaxDistance = 500.0f;
		float MinShapePixels = 128.0f;
		float IconPixels = 24.0f; // The editor scales it with its interface (ViewportToolSettings::GizmoScale)
		// Entities a view leaves out by their visibility bits (RenderScene::GetVisibilityBits of VisibilityScene, the drawn
		// scene's render scene; SceneRenderOptions::ExcludeProxyBits): their shapes and icons are not drawn either. Null: none.
		const RenderScene* VisibilityScene = nullptr;
		ProxyVisibilityFilter Visibility;
	};

	// Adds the editor gizmo shapes of a scene's active components to a debug draw list: directional lights (an arrow along
	// the light), point lights (their range), spot lights (their outer cone), rect lights (their face's outline with a stroke
	// along the way it shines, and the sphere they reach where ranges show), cameras (their view frustum), decals (their box
	// and the way they project), planar reflections (their rectangle and the way they mirror), and the
	// components whose registration gives a collider gizmo (ComponentInfoBuilder::Gizmo with ComponentGizmoGroup::Collider:
	// physics' colliders and character controller, a dynamic body's moved center of mass, a game's own), in the shapes their
	// modules compute, type by type in registration order, and those with a joint gizmo (ComponentGizmoGroup::Joint: physics'
	// joints) in the joint colors, what the scene hides of them drawn again on top, faint. Physics' collider shapes follow
	// the entity's scale like rigid bodies do: box extents per axis,
	// sphere radius by the largest axis, capsule radius by the larger of X and Z and its height by Y; mesh colliders show the
	// bounds of their mesh once it is loaded (gizmos never request assets); a character controller's capsule stands
	// upright on the entity's origin, unscaled. Light shapes use the light's color. Reads the cached world transforms: call
	// Scene::UpdateWorldTransforms first after editing the scene.
	void DrawSceneGizmos(DebugDraw& debugDraw, const Scene& scene, const SceneGizmoSettings& settings = {});

	// Whether an entity of the scene is in a list sorted by entity handle, as the settings' lists are.
	bool IsListed(std::span<const Entity> listed, const Scene& scene, entt::entity entity);
	// Whether a list is sorted as IsListed needs it. For checks of Debug builds: it walks the list, which holds all of a large
	// selection, and costs a frame more than drawing its gizmos.
	bool IsSortedByHandle(std::span<const Entity> listed);

}
