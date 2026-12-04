#pragma once

#include <Strata/Math/AABB.h>
#include <Strata/Renderer/SceneRenderer.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	// How the editor camera projects: in perspective, or orthographically (parallel rays: sizes do not shrink with distance).
	enum class CameraProjection : uint8_t
	{
		Perspective = 0,
		Orthographic
	};

	// The axis a Scene view looks along, as Blender's numpad keys choose them (Y up, glTF's front +Z), or none (Free).
	// Each names the side the view looks from: Top looks down from +Y (screen up is -Z), Front looks along -Z from +Z,
	// Right along -X from +X.
	enum class SceneViewAxis : uint8_t
	{
		Free = 0,
		Top,
		Bottom,
		Front,
		Back,
		Right,
		Left
	};

	// "perspective" and "orthographic", as JSON and commands spell them.
	const char* CameraProjectionToString(CameraProjection projection);
	std::optional<CameraProjection> CameraProjectionFromString(std::string_view text);
	// "free", "top", "bottom", "front", "back", "right" and "left", as JSON and commands spell them.
	const char* SceneViewAxisToString(SceneViewAxis axis);
	std::optional<SceneViewAxis> SceneViewAxisFromString(std::string_view text);
	// The axis's name for people ("Top", "Front"...; "Free" for none).
	const char* GetSceneViewAxisName(SceneViewAxis axis);
	// The view from the other side (Top and Bottom, Front and Back, Right and Left); Free stays Free.
	SceneViewAxis GetOppositeAxis(SceneViewAxis axis);

	// One frame of viewport input for the editor camera. Mouse movement and the viewport size share one unit: the
	// viewport uses UI units (screen points), so the camera turns equally fast on high-density displays. The viewport fills
	// it only while it is hovered or focused, or while a drag that started in it continues.
	struct EditorCameraInput
	{
		glm::vec2 MouseDelta = { 0.0f, 0.0f }; // How far the mouse moved since the last frame (+Y down)
		float Scroll = 0.0f;                    // Mouse wheel steps (positive: away from the user)
		bool Orbit = false;                     // Rotate around the target (viewport.orbit: Alt + left drag)
		bool Pan = false;                       // Move the target with the mouse (viewport.pan: middle drag)
		bool Zoom = false;                      // Dolly with the mouse's vertical movement (viewport.zoomDrag: Alt + right drag)
		// Fly mode (right button): the mouse turns the camera in place, the movement keys move it (WASD, Q down, E up) and
		// the wheel changes the fly speed instead of dollying.
		bool Fly = false;
		bool MoveForward = false;
		bool MoveBackward = false;
		bool MoveLeft = false;
		bool MoveRight = false;
		bool MoveUp = false;
		bool MoveDown = false;
		bool Fast = false; // Shift: flies c_FastFlyMultiplier times faster
		// Zoom to Mouse Position (Editor.Navigation): the wheel dollies toward the cursor, here in normalized device
		// coordinates of the view (-1 to 1, +Y up), instead of toward the target.
		std::optional<glm::vec2> ZoomPoint;
		// Orbit Around Selection (Editor.Navigation): an orbit drag turns around this point instead of the target.
		std::optional<glm::vec3> OrbitPivot;
	};

	// The editor's viewport camera: a camera looking at a target point (the orbit pivot) from a distance, oriented by yaw
	// (around world +Y, 0 looks along -Z) and pitch (positive looks up, limited to +-c_MaxPitch so the view never flips;
	// only the Top and Bottom axis views look straight down or up, at +-90). Its position is the target minus the forward
	// direction times the distance. Angles are in degrees at the interface.
	//
	// It projects in perspective or orthographically. An orthographic view is as high as the perspective one is at the
	// target (2 * distance * tan(fov / 2)), so switching keeps the size of what is at the target, and dollying zooms it.
	// Its eye does not come closer than c_MinOrthographicEyeDepth nor than GetOrthographicDepth() (set by Focus and FitBounds
	// from the framed bounds) however far the view zooms in, so what stands above the target stays in front of the near
	// plane, and it stays within the middle of the clip range however far the view zooms out, so the target never falls
	// beyond the far plane (GetEyeDistance). An axis view (SetAxisView) looks along a world axis; with Auto Perspective it
	// also turned the view orthographic, and orbiting or flying away returns it to perspective, as in Blender.
	class EditorCamera
	{
	public:
		static constexpr float c_MaxPitch = 89.0f;
		static constexpr float c_AxisPitch = 90.0f; // The Top and Bottom views' pitch (straight down, straight up)
		static constexpr float c_MinFOV = 1.0f;
		static constexpr float c_MaxFOV = 170.0f;
		static constexpr float c_MinNear = 1.0e-4f;
		static constexpr float c_MaxFar = 1.0e7f;
		static constexpr float c_MinDistance = 0.01f;
		static constexpr float c_MaxDistance = 1.0e6f;
		static constexpr float c_MinFlySpeed = 0.01f;
		static constexpr float c_MaxFlySpeed = 10000.0f;
		static constexpr float c_MaxCoordinate = 1.0e9f;
		static constexpr float c_RotationPerPixel = 0.3f;  // Degrees per pixel (orbit and fly look)
		static constexpr float c_DollyPerStep = 0.85f;     // Distance factor per wheel step toward the target
		static constexpr float c_ZoomStepsPerPixel = 0.02f; // Wheel steps a zoom drag dollies per pixel (up: closer)
		static constexpr float c_FlySpeedPerStep = 1.25f;  // Fly speed factor per wheel step
		static constexpr float c_FastFlyMultiplier = 4.0f;
		static constexpr float c_FocusMargin = 1.1f;       // Framed bounds keep this much room around them
		static constexpr float c_MinFocusRadius = 0.1f;
		// The orthographic eye's least depth behind the target: above trees and buildings next to what is framed, and near
		// enough that the sun's shadow, which reaches its shadow distance (80 m by default) from the eye, still falls at the
		// target's depth.
		static constexpr float c_MinOrthographicEyeDepth = 50.0f;

		EditorCamera() = default;

		// Back to the default view: the origin from above at an angle, 10 units away.
		void Reset();

		// Applies one frame of input: fly mode while Fly is held, otherwise orbit, pan or a zoom drag, and dolly with the wheel.
		void Update(const EditorCameraInput& input, float timestep, const glm::vec2& viewportSize);

		// Rotates around the target, as if dragging the scene with the mouse.
		void Orbit(const glm::vec2& deltaPixels);
		// Rotates as Orbit does, around `pivot` instead of the target: the pivot stays where the view shows it.
		void OrbitAround(const glm::vec2& deltaPixels, const glm::vec3& pivot);
		// Turns the camera in place (fly mode): the target moves, the position stays.
		void Look(const glm::vec2& deltaPixels);
		// Moves the camera and target parallel to the view so the point at the target's depth follows the mouse.
		void Pan(const glm::vec2& deltaPixels, float viewportHeight);
		// Moves toward the target (positive steps) or away from it, by c_DollyPerStep per step.
		void Dolly(float steps);
		// Dollies as Dolly does, toward the point under `ndc` (normalized device coordinates, +Y up) in a view of that aspect
		// ratio: the view scales about that point at the target's depth, so it stays under the cursor.
		void DollyToward(float steps, const glm::vec2& ndc, float aspectRatio);
		// Moves camera and target: x along the view's right, y along world up, z along the view direction.
		void Move(const glm::vec3& localDirection, float distance);
		void AdjustFlySpeed(float steps);

		// Keeps the orientation and frames the bounds: the target moves to their center and the distance makes their
		// bounding sphere fit the view; the far plane moves out if the bounds would reach past it. Returns false
		// (changing nothing) for invalid bounds.
		bool Focus(const AABB& bounds, float aspectRatio);
		// Keeps the orientation and frames the bounds tightly for a first view of them: the target moves to their center
		// and the distance makes every corner of the box fit the view (with c_FocusMargin around), so the content fills
		// as much of the view as its shape allows; orbiting may then cut parts off (Focus never does). The far plane
		// moves out like Focus's. Returns false (changing nothing) for invalid bounds.
		bool FitBounds(const AABB& bounds, float aspectRatio);
		// Looks from `position` at `target`. Returns false (changing nothing) unless they are finite and between
		// c_MinDistance and c_MaxDistance apart.
		bool LookAt(const glm::vec3& position, const glm::vec3& target);
		// Moves the camera so it looks at `target`, keeping orientation and distance.
		void SetTarget(const glm::vec3& target);
		// Moves the camera to `position`, keeping orientation and distance (the target moves along).
		void SetPosition(const glm::vec3& position);
		// Orbits to the given angles around the target. The pitch is limited to +-c_MaxPitch. Leaves an axis view (Free),
		// keeping the projection.
		void SetOrientation(float yawDegrees, float pitchDegrees);
		void SetDistance(float distance);
		void SetFOV(float degrees);
		// Sets both clip planes; returns false (changing nothing) unless c_MinNear <= near < far <= c_MaxFar.
		bool SetClipPlanes(float nearClip, float farClip);
		void SetFlySpeed(float speed);

		// Projection. Setting it (Numpad 5) makes it the person's choice: leaving an axis view keeps it.
		void SetProjection(CameraProjection projection);
		void ToggleProjection();
		CameraProjection GetProjection() const { return m_Projection; }
		bool IsOrthographic() const { return m_Projection == CameraProjection::Orthographic; }
		// Looks along an axis around the target (keeping the target and distance; Free changes nothing but the axis). With
		// autoPerspective a perspective view turns orthographic, and turns back once the view leaves the axis.
		void SetAxisView(SceneViewAxis axis, bool autoPerspective = true);
		SceneViewAxis GetAxis() const { return m_Axis; }
		// The axis view turned the view orthographic (Auto Perspective): orbiting or flying away returns it to perspective.
		bool IsAxisMadeOrthographic() const { return m_AxisMadeOrthographic; }
		// Orbits by whole steps (Numpad 2, 4, 6, 8): yaw to the right, pitch up, as Orbit does.
		void OrbitStep(float yawDegrees, float pitchDegrees);
		// Looks from the other side of the target (Numpad 9): an axis view shows its opposite axis, a free one turns half a
		// turn around the world's vertical, keeping its pitch (Blender's view_orbit by 180 degrees).
		void ShowOppositeSide();
		// A view whose rotation is locked (the quad view's axis views) is panned by the drags that would orbit or fly it; the
		// camera only keeps the flag.
		void SetRotationLocked(bool locked) { m_RotationLocked = locked; }
		bool IsRotationLocked() const { return m_RotationLocked; }
		// The orthographic view's height in world units: what the perspective view shows at the target.
		float GetOrthographicHeight() const;
		// How far behind the target the orthographic eye sits at least, besides c_MinOrthographicEyeDepth (0: no more). Focus
		// and FitBounds set it to keep the framed bounds in front of the eye.
		float GetOrthographicDepth() const { return m_OrthographicDepth; }
		void SetOrthographicDepth(float depth);
		// How far the eye is from the target: the distance in perspective. Orthographic: the distance, but at least
		// c_MinOrthographicEyeDepth and the orthographic depth, and at most the middle of the clip range (unless the
		// orthographic depth asks for more), so that zooming never moves the target out of [near, far].
		float GetEyeDistance() const;

		// The eye: the target minus the forward direction times the eye distance.
		glm::vec3 GetPosition() const;
		const glm::vec3& GetTarget() const { return m_Target; }
		float GetDistance() const { return m_Distance; }
		float GetYaw() const { return m_Yaw; }
		float GetPitch() const { return m_Pitch; }
		float GetFOV() const { return m_FOV; }
		float GetNear() const { return m_Near; }
		float GetFar() const { return m_Far; }
		float GetFlySpeed() const { return m_FlySpeed; }
		glm::quat GetOrientation() const;
		glm::vec3 GetForward() const;
		glm::vec3 GetRight() const;
		glm::vec3 GetUp() const;

		glm::mat4 GetViewMatrix() const;
		// Reversed-Z projection (Strata clip space), perspective or orthographic.
		glm::mat4 GetProjectionMatrix(float aspectRatio) const;
		SceneCamera GetSceneCamera(float aspectRatio) const;

		// {"Target": [x, y, z], "Distance", "Yaw", "Pitch", "FOV", "Near", "Far", "FlySpeed", "Projection", "Axis",
		// "AxisMadeOrthographic", "OrthographicDepth", "Locked"} (angles in degrees). Documents without the projection keys
		// (from before them) load as perspective free views.
		nlohmann::json ToJson() const;
		// Applies a ToJson document; absent values keep their current value. Fails (changing nothing) on values that
		// are not numbers, not finite or out of range, and on a pitch beyond +-c_MaxPitch outside the Top and Bottom views. An
		// axis view takes its axis's orientation.
		bool FromJson(const nlohmann::json& json, std::string* outError = nullptr);

		bool operator==(const EditorCamera&) const = default;
	private:
		// Orbiting or flying leaves an axis view; with Auto Perspective the view returns to perspective.
		void LeaveAxis();
		// The pivot's eye: the target minus the forward direction times the distance (what flying turns around).
		glm::vec3 GetPivotPosition() const;
	private:
		glm::vec3 m_Target = { 0.0f, 0.0f, 0.0f };
		float m_Distance = 10.0f;
		float m_Yaw = 45.0f;
		float m_Pitch = -30.0f;
		float m_FOV = 60.0f;
		float m_Near = 0.1f;
		float m_Far = 2000.0f;
		float m_FlySpeed = 5.0f;
		CameraProjection m_Projection = CameraProjection::Perspective;
		SceneViewAxis m_Axis = SceneViewAxis::Free;
		bool m_AxisMadeOrthographic = false;
		bool m_RotationLocked = false;
		float m_OrthographicDepth = 0.0f;
	};

}
