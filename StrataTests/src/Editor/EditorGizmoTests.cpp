#include <doctest/doctest.h>

#include "Editor/EditorCamera.h"
#include "Editor/EditorNavigation.h"
#include "Editor/EditorViewport.h"
#include "Editor/TransformEdit.h"
#include "Editor/UndoStack.h"
#include "Editor/ViewportToolSettings.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/ViewportRenderer.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/ViewportGizmoTool.h"
#include "Panels/ViewportModalTool.h"
#include "Panels/ViewportPanel.h"
#include "Panels/ViewportTool.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Math/Math.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// The transform gizmo driven through real ImGui input, as a person drags its handles: perspective views through the editor's
// Scene view, orthographic ones through ImGuizmo alone (the editor has no orthographic view yet). The cases are the views
// where the unmodified ImGuizmo left rings and scale handles dead (the gizmo study, Strata/vendor/ImGuizmo/STRATA_CHANGES.md).
namespace
{

	constexpr float c_Pi = 3.14159265358979323846f;
	// ImGuizmo's default size of the gizmo in clip space (the orthographic rig's), and the ring's size relative to the axes
	// (rotationDisplayFactor).
	constexpr float c_DefaultGizmoSize = 0.1f;
	constexpr float c_RingFactor = 1.2f;
	// The view ring's radius relative to the largest axis ring's, and how far back a ring is clipped relative to its radius
	// (STRATA_CHANGES.md).
	constexpr float c_ViewRingFactor = 1.2f;
	constexpr float c_RingClipBias = 0.1f;
	// A dial gesture turns by this much around the gizmo's center on screen; the entity turns by about as much.
	constexpr float c_DialDegrees = 40.0f;

	// The gizmo's geometry for a frame, computed as ImGuizmo computes it from the same matrices (World mode).
	struct GizmoGeometry
	{
		glm::mat4 ViewProjection { 1.0f };
		glm::mat4 InverseView { 1.0f };
		glm::vec2 Min { 0.0f };
		glm::vec2 Size { 1.0f };
		glm::vec3 Center { 0.0f };
		float ScreenFactor = 1.0f;
		bool Orthographic = false;
		bool RightHandedProjection = true;

		glm::vec2 ToScreen(const glm::vec3& point) const
		{
			const glm::vec4 clip = ViewProjection * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return Min + glm::vec2((ndc.x * 0.5f + 0.5f) * Size.x, (0.5f - ndc.y * 0.5f) * Size.y);
		}

		glm::vec2 GetScreenCenter() const { return ToScreen(Center); }

		// The direction from the gizmo toward the person looking at it.
		glm::vec3 GetTowardViewer() const
		{
			if (Orthographic)
				return glm::normalize(glm::vec3(InverseView[2]));
			return glm::normalize(glm::vec3(InverseView[3]) - Center);
		}
	};

	GizmoGeometry ComputeGeometry(const glm::mat4& view, const glm::mat4& projection, bool orthographic, const glm::vec2& min, const glm::vec2& size,
		const glm::vec3& center, float gizmoSize)
	{
		GizmoGeometry geometry;
		geometry.ViewProjection = projection * view;
		geometry.InverseView = glm::inverse(view);
		geometry.Min = min;
		geometry.Size = size;
		geometry.Center = center;
		geometry.Orthographic = orthographic;
		geometry.RightHandedProjection = projection[2][3] < 0.0f;
		// ComputeContext: the clip-space length of the camera's right vector at the gizmo, corrected for the aspect ratio.
		const glm::vec3 right = glm::vec3(geometry.InverseView[0]);
		const glm::vec4 start = geometry.ViewProjection * glm::vec4(center, 1.0f);
		const glm::vec4 end = geometry.ViewProjection * glm::vec4(center + right, 1.0f);
		glm::vec2 axis = glm::vec2(end) / end.w - glm::vec2(start) / start.w;
		const float ratio = size.x / size.y;
		if (ratio < 1.0f)
			axis.x *= ratio;
		else
			axis.y /= ratio;
		geometry.ScreenFactor = gizmoSize / glm::length(axis);
		return geometry;
	}

	// The view direction and the angle (around a ring of DrawRotationGizmo's loop index: 0 the Z ring, 1 Y, 2 X) of the
	// middle of its half that faces the camera, as ImGuizmo computes them.
	glm::vec3 GetRingViewDirection(const GizmoGeometry& geometry)
	{
		return geometry.Orthographic ? -glm::normalize(glm::vec3(geometry.InverseView[2])) : glm::normalize(glm::vec3(geometry.InverseView[2]));
	}

	float GetRingFacingAngle(const GizmoGeometry& geometry, int loop)
	{
		const glm::vec3 viewDirection = GetRingViewDirection(geometry);
		const float angleStart = std::atan2(viewDirection[(4 - loop) % 3], viewDirection[(3 - loop) % 3])
			+ (geometry.Orthographic ? c_Pi : -c_Pi) * 0.5f + (geometry.RightHandedProjection ? 0.0f : c_Pi);
		return angleStart + c_Pi * 0.5f;
	}

	glm::vec3 GetRingPoint(const GizmoGeometry& geometry, int loop, float angle)
	{
		const glm::vec3 onAxes(std::cos(angle), std::sin(angle), 0.0f);
		const glm::vec3 position(onAxes[loop], onAxes[(loop + 1) % 3], onAxes[(loop + 2) % 3]);
		return geometry.Center + position * geometry.ScreenFactor * c_RingFactor;
	}

	// The half of a ring that faces the camera: 65 points in the world, its ends where the ring looks widest. ImGuizmo always
	// draws (at least) this half.
	std::vector<glm::vec3> GetFrontHalf(const GizmoGeometry& geometry, int loop)
	{
		const float start = GetRingFacingAngle(geometry, loop) - c_Pi * 0.5f;
		std::vector<glm::vec3> points;
		for (int i = 0; i <= 64; i++)
			points.push_back(GetRingPoint(geometry, loop, start + c_Pi * static_cast<float>(i) / 64.0f));
		return points;
	}

	// What ImGuizmo draws of a ring while the view ring shows, on screen: the arc in front of the plane through the center
	// facing the camera, moved back by c_RingClipBias times the radius (the whole ring when it nearly faces the camera).
	std::vector<glm::vec2> GetDrawnRing(const GizmoGeometry& geometry, int loop)
	{
		const glm::vec3 viewDirection = GetRingViewDirection(geometry);
		const float inPlane = std::sqrt(viewDirection[(4 - loop) % 3] * viewDirection[(4 - loop) % 3]
			+ viewDirection[(3 - loop) % 3] * viewDirection[(3 - loop) % 3]);
		const float halfArc = inPlane > c_RingClipBias ? std::acos(-c_RingClipBias / inPlane) : c_Pi;
		const float middle = GetRingFacingAngle(geometry, loop);
		std::vector<glm::vec2> points;
		for (int i = 0; i <= 128; i++)
			points.push_back(geometry.ToScreen(GetRingPoint(geometry, loop, middle - halfArc + 2.0f * halfArc * static_cast<float>(i) / 128.0f)));
		return points;
	}

	// The distance on screen from a point to a polyline.
	float GetDistanceToPolyline(const glm::vec2& point, const std::vector<glm::vec2>& polyline)
	{
		float best = std::numeric_limits<float>::max();
		for (size_t i = 0; i + 1 < polyline.size(); i++)
		{
			const glm::vec2 segment = polyline[i + 1] - polyline[i];
			const float lengthSquared = glm::dot(segment, segment);
			const float t = lengthSquared > 0.0f ? std::clamp(glm::dot(point - polyline[i], segment) / lengthSquared, 0.0f, 1.0f) : 0.0f;
			best = std::min(best, glm::length(point - (polyline[i] + segment * t)));
		}
		return best;
	}

	// The radius of the view ring ImGuizmo draws around the rings (mRadiusSquareCenter): c_ViewRingFactor times the
	// largest ring's where it looks widest.
	float GetViewRingRadius(const GizmoGeometry& geometry)
	{
		float ringRadius = 0.0f;
		for (int loop = 0; loop < 3; loop++)
			ringRadius = std::max(ringRadius, glm::length(geometry.ToScreen(GetFrontHalf(geometry, loop)[0]) - geometry.GetScreenCenter()));
		return c_ViewRingFactor * ringRadius;
	}

	// Counterclockwise as the viewer sees it (screen y points down).
	float AngleAround(const glm::vec2& point, const glm::vec2& center)
	{
		return std::atan2(-(point.y - center.y), point.x - center.x);
	}

	glm::vec3 GetLoopAxis(int loop)
	{
		glm::vec3 axis(0.0f);
		axis[2 - loop] = 1.0f;
		return axis;
	}

	const char* GetLoopName(int loop)
	{
		static const char* const s_Names[3] = { "Z ring", "Y ring", "X ring" };
		return s_Names[loop];
	}

	// The entity's rotation and scale, as the gizmo left them.
	struct Pose
	{
		glm::quat Rotation { 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 Scale { 1.0f };
	};

	// What draws the gizmo: the editor's Scene view, or ImGuizmo alone.
	class GizmoRig
	{
	public:
		virtual ~GizmoRig() = default;

		virtual ImGuiHarness& GetHarness() = 0;
		virtual void Frames(int count) = 0;
		virtual void SetOperation(GizmoOperation operation) = 0;
		// The entity back at the gizmo's center, unrotated and at scale 1; then a frame.
		virtual void ResetEntity() = 0;
		virtual Pose GetPose() = 0;
		virtual GizmoGeometry GetGeometry() = 0;

		// Hovers `from` for `hoverFrames` frames, presses, moves through `path` one frame per point and releases. False when the
		// gizmo did not take the press.
		bool Drag(const glm::vec2& from, const std::vector<glm::vec2>& path, int hoverFrames = 3)
		{
			ImGuiHarness& harness = GetHarness();
			harness.MoveMouse(ImVec2(from.x, from.y));
			Frames(hoverFrames);
			harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Frames(1);
			const bool grabbed = ImGuizmo::IsUsingAny();
			for (const glm::vec2& point : path)
			{
				harness.MoveMouse(ImVec2(point.x, point.y));
				Frames(1);
			}
			harness.SetMouseButton(ImGuiMouseButton_Left, false);
			Frames(1);
			// Away from the gizmo, so the next hover starts fresh.
			const GizmoGeometry geometry = GetGeometry();
			harness.MoveMouse(ImVec2(geometry.Min.x + 4.0f, geometry.Min.y + geometry.Size.y - 4.0f));
			Frames(1);
			return grabbed;
		}
	};

	// The editor at 1920 x 1080 with an entity selected at the editor camera's target.
	class EditorRig : public GizmoRig
	{
	public:
		explicit EditorRig(const ImGuiHarness::Specification& specification = { ImVec2(1920.0f, 1080.0f), 1.0f })
			: m_Editor(specification, WithFeatureProject("EditorGizmo"))
		{
			m_Editor.Frames(2);
			m_Center = m_Editor.Context().GetViewport().GetCamera().GetTarget();
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", "GizmoTarget" },
				{ "components", { { "Transform", { { "Translation", { m_Center.x, m_Center.y, m_Center.z } } } } } } });
			const std::optional<UUID> id = UUIDFromJson(created["id"]);
			REQUIRE(id);
			m_Entity = *id;
			m_EntityJson = created["id"];
			m_Editor.Run("selection.set", { { "entities", { m_EntityJson } } });
			m_Panel = m_Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(m_Panel);
			m_Editor.Context().GetViewport().GetToolSettings().Snap = false;
			m_Editor.Frames(2);
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		UUID GetEntityID() const { return m_Entity; }
		const glm::vec3& GetCenter() const { return m_Center; }
		Entity GetEntity() { return m_Editor.Context().GetActiveScene()->GetEntityByUUID(m_Entity); }
		const ViewportPanel& GetPanel() const { return *m_Panel; }
		ViewportPanel& GetPanel() { return *m_Panel; }

		void SetView(float yaw, float pitch)
		{
			EditorCamera& camera = m_Editor.Context().GetViewport().GetCamera();
			camera.SetTarget(m_Center);
			camera.SetOrientation(yaw, pitch);
			ResetEntity();
		}

		ImGuiHarness& GetHarness() override { return m_Editor.Harness; }
		void Frames(int count) override { m_Editor.Frames(count); }

		void SetOperation(GizmoOperation operation) override
		{
			m_Editor.Context().GetViewport().GetToolSettings().Gizmo = operation;
			m_Editor.Frames(1);
		}

		void ResetEntity() override
		{
			// A press the gizmo did not take is a click in the image, which may change the selection: select the entity again.
			const Entity primary = m_Editor.Context().GetPrimarySelection();
			if (!primary || primary.GetUUID() != m_Entity)
				m_Editor.Run("selection.set", { { "entities", nlohmann::json::array({ m_EntityJson }) } });
			Entity entity = GetEntity();
			TransformComponent& transform = entity.GetComponent<TransformComponent>();
			transform.Translation = m_Center;
			transform.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			transform.Scale = glm::vec3(1.0f);
			entity.MarkModified<TransformComponent>();
			m_Editor.Frames(2);
		}

		// The selection's primary entity (invalid UUID for none).
		UUID GetSelected()
		{
			const Entity primary = m_Editor.Context().GetPrimarySelection();
			return primary ? primary.GetUUID() : UUID::Null();
		}

		void Select(const nlohmann::json& entity)
		{
			m_Editor.Run("selection.set", { { "entities", nlohmann::json::array({ entity }) } });
			m_Editor.Frames(1);
		}

		Pose GetPose() override
		{
			const TransformComponent& transform = GetEntity().GetComponent<TransformComponent>();
			return { transform.Rotation, transform.Scale };
		}

		GizmoGeometry GetGeometry() override
		{
			const ViewportImageArea& image = m_Panel->GetImageArea();
			const glm::uvec2 pixels = image.GetPixelSize();
			const std::optional<ViewportView> view = ResolveSceneView(m_Editor.Context(), static_cast<float>(pixels.x) / static_cast<float>(pixels.y));
			REQUIRE(view);
			return ComputeGeometry(view->Camera.View, view->Camera.Projection, view->Camera.Orthographic, image.Min, image.Size, m_Center,
				ViewportGizmoTool::GetGizmoClipSize(image.Size, ImGui::GetStyle().FontScaleDpi));
		}

		// Turns the navigation gizmo off: it draws in the axes' colors at the image's top right, where FindGizmoVertices would count
		// it as the transform gizmo's.
		void HideNavigationGizmo()
		{
			m_Editor.Run("preferences.set", { { "section", EditorNavigation::c_SettingsSection },
				{ "value", { { EditorNavigation::c_NavigationGizmoField, false } } } });
			m_Editor.Frames(2);
			REQUIRE_FALSE(UI::ItemProbe::Find("Viewport.NavGizmo.1").has_value());
		}

		// The vertices the Scene view drew last in a color (its RGB, any alpha) within `reach` pixels of the gizmo's center.
		std::vector<ImDrawVert> FindGizmoVertices(const ImVec4& color, float reach)
		{
			const ImGuiWindow* window = m_Editor.FindPanelWindow(EditorPanels::c_Viewport);
			REQUIRE(window);
			const ImU32 rgb = ImGui::ColorConvertFloat4ToU32(color) & ~IM_COL32_A_MASK;
			const glm::vec2 center = GetGeometry().GetScreenCenter();
			std::vector<ImDrawVert> vertices;
			for (const ImDrawVert& vertex : window->DrawList->VtxBuffer)
			{
				if ((vertex.col & ~IM_COL32_A_MASK) == rgb && glm::length(glm::vec2(vertex.pos.x, vertex.pos.y) - center) < reach)
					vertices.push_back(vertex);
			}
			return vertices;
		}
	private:
		HarnessEditor m_Editor;
		ViewportPanel* m_Panel = nullptr;
		glm::vec3 m_Center { 0.0f };
		UUID m_Entity;
		nlohmann::json m_EntityJson;
	};

	// ImGuizmo alone in a window that fills the display, through an orthographic camera looking at the origin, as the
	// editor calls it (World mode, the editor's operations).
	class OrthographicRig : public GizmoRig
	{
	public:
		// `eye`: where the camera is, looking at the origin with `up` up on screen.
		OrthographicRig(const glm::vec3& eye, const glm::vec3& up)
		{
			const ImVec2 display = ImGui::GetIO().DisplaySize;
			m_View = glm::lookAt(eye, glm::vec3(0.0f), up);
			const float halfHeight = 4.0f;
			const float halfWidth = halfHeight * display.x / display.y;
			m_Projection = Math::OrthographicReverseZ(-halfWidth, halfWidth, -halfHeight, halfHeight, 0.1f, 100.0f);
			// ImGuizmo's state outlives harnesses: no drag of an earlier test carries over, and the style is ImGuizmo's own (the
			// editor's, set by the Scene view of an earlier case, would scale pick distances with its UI).
			ImGuizmo::Enable(false);
			ImGuizmo::Enable(true);
			ImGuizmo::GetStyle() = ImGuizmo::Style();
			Frames(2);
		}

		ImGuiHarness& GetHarness() override { return m_Harness; }

		void Frames(int count) override
		{
			for (int frame = 0; frame < count; frame++)
				m_Harness.Frame([this]() { Draw(); });
		}

		void SetOperation(GizmoOperation operation) override
		{
			m_Operation = operation == GizmoOperation::Rotate ? ImGuizmo::ROTATE : ImGuizmo::SCALE;
			Frames(1);
		}

		void ResetEntity() override
		{
			m_Model = glm::mat4(1.0f);
			Frames(2);
		}

		Pose GetPose() override
		{
			Pose pose;
			glm::mat3 rotation(m_Model);
			for (int axis = 0; axis < 3; axis++)
			{
				pose.Scale[axis] = glm::length(rotation[axis]);
				rotation[axis] /= pose.Scale[axis];
			}
			pose.Rotation = glm::quat_cast(rotation);
			return pose;
		}

		GizmoGeometry GetGeometry() override
		{
			const ImVec2 display = ImGui::GetIO().DisplaySize;
			return ComputeGeometry(m_View, m_Projection, true, glm::vec2(0.0f), glm::vec2(display.x, display.y), glm::vec3(0.0f), c_DefaultGizmoSize);
		}
	private:
		void Draw()
		{
			const ImVec2 display = ImGui::GetIO().DisplaySize;
			ImGuizmo::BeginFrame();
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
			ImGui::SetNextWindowSize(display);
			ImGui::Begin("GizmoRig", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
			ImGuizmo::Enable(true);
			ImGuizmo::SetGizmoSizeClipSpace(c_DefaultGizmoSize);
			ImGuizmo::SetOrthographic(true);
			ImGuizmo::SetDrawlist();
			ImGuizmo::SetRect(0.0f, 0.0f, display.x, display.y);
			ImGuizmo::Manipulate(&m_View[0][0], &m_Projection[0][0], m_Operation, ImGuizmo::WORLD, &m_Model[0][0]);
			ImGui::End();
		}
	private:
		ImGuiHarness m_Harness;
		glm::mat4 m_View { 1.0f };
		glm::mat4 m_Projection { 1.0f };
		glm::mat4 m_Model { 1.0f };
		ImGuizmo::OPERATION m_Operation = ImGuizmo::ROTATE;
	};

	// The turn a pose holds: degrees about an axis, the sign making it a turn of at most 180 degrees.
	struct Turn
	{
		float Degrees = 0.0f;
		glm::vec3 Axis { 0.0f, 0.0f, 1.0f };
	};

	Turn GetTurn(glm::quat rotation)
	{
		if (rotation.w < 0.0f)
			rotation = -rotation;
		Turn turn;
		turn.Degrees = glm::degrees(2.0f * std::acos(std::min(rotation.w, 1.0f)));
		const glm::vec3 axis(rotation.x, rotation.y, rotation.z);
		if (glm::length(axis) > 1e-6f)
			turn.Axis = glm::normalize(axis);
		return turn;
	}

	// Presses at `grab` and turns the mouse 40 degrees counterclockwise around the gizmo's center on screen, as a person
	// turns a dial; the entity must turn by about as much about `axis`, counterclockwise as the viewer sees it (unless the
	// axis lies in the view, so that no direction can be seen).
	void CheckDial(GizmoRig& rig, const glm::vec2& grab, const glm::vec3& axis, const std::string& what, int hoverFrames = 3)
	{
		INFO(what, " grabbed at (", grab.x, ", ", grab.y, ")");
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		const float radius = glm::length(grab - center);
		REQUIRE(radius > 12.0f);
		const float startAngle = AngleAround(grab, center);
		std::vector<glm::vec2> path;
		for (int step = 1; step <= 8; step++)
		{
			const float angle = startAngle + glm::radians(c_DialDegrees) * static_cast<float>(step) / 8.0f;
			path.push_back(center + radius * glm::vec2(std::cos(angle), -std::sin(angle)));
		}
		CHECK(rig.Drag(grab, path, hoverFrames));
		const Turn turn = GetTurn(rig.GetPose().Rotation);
		INFO("turned ", turn.Degrees, " degrees about (", turn.Axis.x, ", ", turn.Axis.y, ", ", turn.Axis.z, ")");
		CHECK(turn.Degrees > c_DialDegrees - 5.0f);
		CHECK(turn.Degrees < c_DialDegrees + 5.0f);
		CHECK(std::abs(glm::dot(turn.Axis, axis)) > 0.99f);
		const glm::vec3 towardViewer = geometry.GetTowardViewer();
		if (std::abs(glm::dot(axis, towardViewer)) > 0.05f)
			CHECK(glm::dot(turn.Axis, towardViewer) > 0.0f);
		rig.ResetEntity();
	}

	// Dials an axis ring from points along its front half (sample n of 8 eighths).
	void CheckRing(GizmoRig& rig, int loop, std::initializer_list<int> samples, int hoverFrames = 3)
	{
		rig.SetOperation(GizmoOperation::Rotate);
		const GizmoGeometry geometry = rig.GetGeometry();
		const std::vector<glm::vec3> ring = GetFrontHalf(geometry, loop);
		for (int sample : samples)
			CheckDial(rig, geometry.ToScreen(ring[sample * 8]), GetLoopAxis(loop), std::string(GetLoopName(loop)) + " eighth " + std::to_string(sample), hoverFrames);
	}

	// Dials the view ring at four points.
	void CheckViewRing(GizmoRig& rig)
	{
		rig.SetOperation(GizmoOperation::Rotate);
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		const float radius = GetViewRingRadius(geometry);
		for (int sample = 0; sample < 4; sample++)
		{
			const float angle = glm::radians(30.0f + 90.0f * static_cast<float>(sample));
			const glm::vec2 grab = center + radius * glm::vec2(std::cos(angle), -std::sin(angle));
			CheckDial(rig, grab, geometry.GetTowardViewer(), "view ring at " + std::to_string(30 + 90 * sample) + " degrees");
		}
	}

	// The orthographic views of a person working in axis views, through OrthographicRig.
	struct OrthographicView
	{
		const char* Name;
		glm::vec3 Eye;
		glm::vec3 Up;
		int FacingLoop;    // The ring that faces the camera (the others are edge-on)
		int HiddenAxis;    // The axis that points at the camera
	};
	const OrthographicView c_OrthographicViews[] = {
		{ "Front", glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f, 1.0f, 0.0f), 0, 2 },
		{ "Top", glm::vec3(0.0f, 10.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), 1, 1 },
		{ "Right", glm::vec3(10.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), 2, 0 },
	};

	// Dials a ring that faces the camera at four points around it, two on each half: all of it answers.
	void CheckRingAllAround(GizmoRig& rig, int loop)
	{
		rig.SetOperation(GizmoOperation::Rotate);
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		const float radius = glm::length(geometry.ToScreen(GetFrontHalf(geometry, loop)[0]) - center);
		// Between the lines of the rings seen edge-on, which run through the center along the screen's axes.
		for (int sample = 0; sample < 4; sample++)
		{
			const float degrees = 22.5f + 90.0f * static_cast<float>(sample);
			const glm::vec2 grab = center + radius * glm::vec2(std::cos(glm::radians(degrees)), -std::sin(glm::radians(degrees)));
			CheckDial(rig, grab, GetLoopAxis(loop), std::string(GetLoopName(loop)) + " at " + std::to_string(static_cast<int>(degrees)) + " degrees");
		}
	}

	// Presses a scale handle at 60% of its axis and drags it 60 pixels outward: the scale along that axis grows, the others
	// stay. `axisIndex`: 0 X, 1 Y, 2 Z.
	void CheckScaleAxis(GizmoRig& rig, int axisIndex, int hoverFrames = 3)
	{
		rig.SetOperation(GizmoOperation::Scale);
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		glm::vec3 axis(0.0f);
		axis[axisIndex] = 1.0f;
		// ImGuizmo draws an axis on the side where it looks longer on screen.
		const glm::vec2 plus = geometry.ToScreen(geometry.Center + axis * geometry.ScreenFactor) - center;
		const glm::vec2 minus = geometry.ToScreen(geometry.Center - axis * geometry.ScreenFactor) - center;
		if (glm::length(minus) > glm::length(plus))
			axis = -axis;
		const glm::vec2 tip = geometry.ToScreen(geometry.Center + axis * geometry.ScreenFactor);
		const glm::vec2 grab = geometry.ToScreen(geometry.Center + axis * geometry.ScreenFactor * 0.6f);
		const float length = glm::length(tip - center);
		INFO("scale axis ", "XYZ"[axisIndex], " grabbed at (", grab.x, ", ", grab.y, "), ", length, " pixels long");
		REQUIRE(length > 20.0f);
		const glm::vec2 direction = (tip - center) / length;
		std::vector<glm::vec2> path;
		for (int step = 1; step <= 6; step++)
			path.push_back(grab + direction * (10.0f * static_cast<float>(step)));
		CHECK(rig.Drag(grab, path, hoverFrames));
		const glm::vec3 scale = rig.GetPose().Scale;
		INFO("scale (", scale.x, ", ", scale.y, ", ", scale.z, ")");
		CHECK(scale[axisIndex] > 1.5f);
		for (int other = 0; other < 3; other++)
		{
			if (other != axisIndex)
				CHECK(scale[other] == doctest::Approx(1.0f).epsilon(1e-4));
		}
		rig.ResetEntity();
	}


	// Two views of the editor's selection side by side in one window, each with its own gizmo (ViewportGizmoTool, slots 2 and
	// 3, apart from the Scene view's slot 1), drawn in one frame as one Scene panel draws its views. The editor's own UI is
	// not drawn meanwhile. GizmoRig's gestures go to view B.
	class TwoViewRig : public GizmoRig
	{
	public:
		explicit TwoViewRig(EditorRig& editor)
			: m_Rig(editor)
		{
			const ImVec2 display = ImGui::GetIO().DisplaySize;
			SetAreas(display.x * 0.5f);
		}

		// View A from the left edge to `split`, view B from there to the right edge, both looking at the entity the same way.
		void SetAreas(float split)
		{
			const ImVec2 display = ImGui::GetIO().DisplaySize;
			m_AreaA.Min = glm::vec2(0.0f);
			m_AreaA.Size = glm::vec2(split, display.y);
			m_AreaB.Min = glm::vec2(split, 0.0f);
			m_AreaB.Size = glm::vec2(display.x - split, display.y);
			EditorCamera camera;
			camera.SetTarget(m_Rig.GetCenter());
			camera.SetOrientation(45.0f, -30.0f);
			m_ViewA.Camera = camera.GetSceneCamera(m_AreaA.Size.x / m_AreaA.Size.y);
			m_ViewB.Camera = camera.GetSceneCamera(m_AreaB.Size.x / m_AreaB.Size.y);
			Frames(2);
		}

		void SetEnabled(bool enabledA, bool enabledB)
		{
			m_EnabledA = enabledA;
			m_EnabledB = enabledB;
		}

		GizmoGeometry GetGeometryA() const { return GetGeometryOf(m_ViewA, m_AreaA); }
		const ViewportImageArea& GetAreaB() const { return m_AreaB; }
		// Whether each view's handle was under the mouse in the last frame.
		bool IsOverA() const { return m_OverA; }
		// The bounds of the clip rectangles of what each view's gizmo drew in the last frame (min x, min y, max x, max y).
		const ImVec4& GetDrawnClipA() const { return m_DrawnClipA; }
		const ImVec4& GetDrawnClipB() const { return m_DrawnClipB; }
		bool IsOverB() const { return m_OverB; }
		// Whether a drag of each view ran in any frame since the last call.
		std::pair<bool, bool> TakeDragged()
		{
			const std::pair<bool, bool> dragged(m_DraggedA, m_DraggedB);
			m_DraggedA = false;
			m_DraggedB = false;
			return dragged;
		}

		ImGuiHarness& GetHarness() override { return m_Rig.GetEditor().Harness; }

		void Frames(int count) override
		{
			for (int frame = 0; frame < count; frame++)
				m_Rig.GetEditor().Harness.Frame([this]() { Draw(); });
		}

		void SetOperation(GizmoOperation operation) override
		{
			m_Rig.GetEditor().Context().GetViewport().GetToolSettings().Gizmo = operation;
			Frames(1);
		}

		void ResetEntity() override
		{
			Entity entity = m_Rig.GetEntity();
			TransformComponent& transform = entity.GetComponent<TransformComponent>();
			transform.Translation = m_Rig.GetCenter();
			transform.Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			transform.Scale = glm::vec3(1.0f);
			entity.MarkModified<TransformComponent>();
			Frames(2);
		}

		Pose GetPose() override { return m_Rig.GetPose(); }
		GizmoGeometry GetGeometry() override { return GetGeometryOf(m_ViewB, m_AreaB); }
	private:
		GizmoGeometry GetGeometryOf(const ViewportView& view, const ViewportImageArea& area) const
		{
			return ComputeGeometry(view.Camera.View, view.Camera.Projection, false, area.Min, area.Size, m_Rig.GetCenter(),
				ViewportGizmoTool::GetGizmoClipSize(area.Size, ImGui::GetStyle().FontScaleDpi));
		}

		void Draw()
		{
			EditorContext& context = m_Rig.GetEditor().Context();
			const ImVec2 display = ImGui::GetIO().DisplaySize;
			ImGuizmo::BeginFrame();
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
			ImGui::SetNextWindowSize(display);
			ImGui::Begin("TwoViews", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
			EditorPanelContext panelContext { context, m_Rig.GetEditor().Layer->GetCommands(), m_Rig.GetEditor().Layer->GetCommandRunner() };
			m_OverA = RunView(panelContext, m_ToolA, 2, m_AreaA, m_ViewA, m_EnabledA, m_DrawnClipA);
			m_OverB = RunView(panelContext, m_ToolB, 3, m_AreaB, m_ViewB, m_EnabledB, m_DrawnClipB);
			m_DraggedA = m_DraggedA || m_ToolA.IsActive();
			m_DraggedB = m_DraggedB || m_ToolB.IsActive();
			ImGui::End();
		}

		static bool RunView(EditorPanelContext& panelContext, ViewportGizmoTool& tool, uint32_t slot, const ViewportImageArea& area,
			const ViewportView& view, bool enabled, ImVec4& drawnClip)
		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const ViewportToolContext toolContext { .Panel = panelContext, .Slot = slot, .ImageRect = area, .View = view,
				.Hovered = ImGui::IsMouseHoveringRect(ImVec2(area.Min.x, area.Min.y), ImVec2(area.Min.x + area.Size.x, area.Min.y + area.Size.y)),
				.GizmoEnabled = enabled, .DrawList = drawList };
			tool.HandleInput(toolContext);
			const unsigned int firstIndex = static_cast<unsigned int>(drawList->IdxBuffer.Size);
			const bool over = tool.Draw(toolContext);
			// The draw commands holding the triangles the gizmo added (ImDrawList keeps a command's count current as it grows).
			const float infinity = std::numeric_limits<float>::infinity();
			drawnClip = ImVec4(infinity, infinity, -infinity, -infinity);
			for (const ImDrawCmd& command : drawList->CmdBuffer)
			{
				if (command.ElemCount == 0 || command.IdxOffset + command.ElemCount <= firstIndex)
					continue;
				drawnClip = ImVec4(std::min(drawnClip.x, command.ClipRect.x), std::min(drawnClip.y, command.ClipRect.y),
					std::max(drawnClip.z, command.ClipRect.z), std::max(drawnClip.w, command.ClipRect.w));
			}
			return over;
		}
	private:
		EditorRig& m_Rig;
		ViewportGizmoTool m_ToolA;
		ViewportGizmoTool m_ToolB;
		ViewportImageArea m_AreaA;
		ViewportImageArea m_AreaB;
		ViewportView m_ViewA;
		ViewportView m_ViewB;
		bool m_EnabledA = true;
		bool m_EnabledB = true;
		bool m_OverA = false;
		bool m_OverB = false;
		ImVec4 m_DrawnClipA;
		ImVec4 m_DrawnClipB;
		bool m_DraggedA = false;
		bool m_DraggedB = false;
	};

	// A tool of the Scene view that records its calls into a shared log and, when asked to, claims left presses on the image
	// and their drags.
	class RecordingTool : public ViewportTool
	{
	public:
		RecordingTool(std::string name, std::vector<std::string>& log, bool claimPresses = false)
			: m_Name(std::move(name)), m_Log(log), m_ClaimPresses(claimPresses)
		{
		}

		ViewportToolInput HandleInput(const ViewportToolContext& context) override
		{
			m_Log.push_back(m_Name + ".HandleInput");
			m_SawMouseClaimed = m_SawMouseClaimed || context.MouseClaimed;
			m_SawKeysClaimed = m_SawKeysClaimed || context.KeysClaimed;
			if (!m_ClaimPresses)
				return { false, m_ClaimKeys };
			if (context.Hovered && !context.MouseClaimed && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
				m_Holding = true;
			if (m_Holding && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
				m_Holding = false;
			return { m_Holding, m_ClaimKeys };
		}

		bool Draw(const ViewportToolContext& context) override
		{
			m_Log.push_back(m_Name + ".Draw");
			m_GizmoDisabled = m_GizmoDisabled || !context.GizmoEnabled;
			return false;
		}

		bool IsActive() const override { return false; }
		void Reset(EditorContext&) override { m_Holding = false; }

		// Claims the keys in every frame from now on.
		void SetClaimKeys(bool claim) { m_ClaimKeys = claim; }

		// Whether the mouse or the keys were claimed for this tool (by a tool before it, or by another tool's running
		// operation), and whether the gizmo was disabled, in a frame since the last call.
		bool TakeSawMouseClaimed() { return std::exchange(m_SawMouseClaimed, false); }
		bool TakeSawKeysClaimed() { return std::exchange(m_SawKeysClaimed, false); }
		bool TakeGizmoDisabled() { return std::exchange(m_GizmoDisabled, false); }
	private:
		std::string m_Name;
		std::vector<std::string>& m_Log;
		bool m_ClaimPresses = false;
		bool m_ClaimKeys = false;
		bool m_Holding = false;
		bool m_SawMouseClaimed = false;
		bool m_SawKeysClaimed = false;
		bool m_GizmoDisabled = false;
	};
}

TEST_SUITE("Editor.UI.Gizmo")
{
	TEST_CASE("Rings seen edge-on turn by as much as the dial gesture around the gizmo's center, the right way")
	{
		EditorRig rig;
		// The X ring from the front: a vertical line through the center (its middle eighths lie on the center).
		rig.SetView(0.0f, -30.0f);
		CheckRing(rig, 2, { 1, 2, 7 });
		// The Y ring level with the camera and just above it: a line and a thin ellipse.
		for (const float pitch : { 0.0f, -5.0f })
		{
			INFO("pitch ", pitch);
			rig.SetView(30.0f, pitch);
			CheckRing(rig, 1, { 1, 2, 7 });
		}
	}

	TEST_CASE("The view ring and a ring seen face-on turn by as much as the dial gesture, the right way")
	{
		EditorRig rig;
		rig.SetView(45.0f, -30.0f);
		CheckViewRing(rig);
		// From the front at eye level the Z ring faces the camera.
		rig.SetView(0.0f, 0.0f);
		CheckRing(rig, 0, { 2, 3, 6 });
	}

	TEST_CASE("Presses on a ring's ends turn about that ring's axis, not the view ring's")
	{
		// The ends of each half ring lie where the ring looks widest: before the view ring lay outside the axis rings, it ran
		// through them there.
		EditorRig rig;
		rig.SetView(45.0f, -30.0f);
		for (int loop = 0; loop < 3; loop++)
			CheckRing(rig, loop, { 0, 8 });
		CheckViewRing(rig);
	}

	TEST_CASE("The X and Z scale handles scale from the front")
	{
		EditorRig rig;
		rig.SetView(0.0f, -20.0f);
		CheckScaleAxis(rig, 0);
		CheckScaleAxis(rig, 2);
	}

	TEST_CASE("The gizmo is as large on screen in a wide view as in a narrow or a tall one, and larger with the UI")
	{
		// The Z ring faces the camera from the front at eye level: a circle whose drawn vertices lie around its radius, as the
		// white view ring's do around its own.
		struct Measured
		{
			float Ring = 0.0f;
			float ViewRing = 0.0f;
		};
		enum class Shape { Wide, Portrait, Tall };
		const auto measure = [](const ImGuiHarness::Specification& specification, Shape shape)
		{
			EditorRig rig(specification);
			rig.HideNavigationGizmo();
			rig.SetView(0.0f, 0.0f);
			rig.SetOperation(GizmoOperation::Rotate);
			const glm::vec2 image = rig.GetPanel().GetImageArea().Size;
			INFO("image ", image.x, " x ", image.y);
			// The cases the gizmo's size must not depend on: an image taller than wide (ImGuizmo measures along the longer
			// side), and one so tall that ImGuizmo's old floor of the view ring (6% of the height) would win.
			if (shape == Shape::Portrait)
				REQUIRE(image.y > image.x);
			if (shape == Shape::Tall)
				REQUIRE(0.06f * image.y > c_ViewRingFactor * c_RingFactor * ViewportGizmoTool::c_GizmoPixels * specification.ContentScale * 1.1f);
			const glm::vec2 center = rig.GetGeometry().GetScreenCenter();
			const auto averageRadius = [&](const ImVec4& color)
			{
				const std::vector<ImDrawVert> vertices = rig.FindGizmoVertices(color, 600.0f);
				REQUIRE(vertices.size() > 64);
				float sum = 0.0f;
				for (const ImDrawVert& vertex : vertices)
					sum += glm::length(glm::vec2(vertex.pos.x, vertex.pos.y) - center);
				return sum / static_cast<float>(vertices.size());
			};
			return Measured { averageRadius(UI::GetThemeColors().AxisZ), averageRadius(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)) };
		};
		const Measured wide = measure({ ImVec2(1920.0f, 1080.0f), 1.0f }, Shape::Wide);
		const Measured narrow = measure({ ImVec2(800.0f, 700.0f), 1.0f }, Shape::Portrait);
		const Measured tall = measure({ ImVec2(1400.0f, 3000.0f), 1.0f }, Shape::Tall);
		const Measured large = measure({ ImVec2(1920.0f, 1080.0f), 2.0f }, Shape::Wide);
		INFO("ring radius: ", wide.Ring, " pixels in the wide view, ", narrow.Ring, " in the narrow one, ", tall.Ring, " in the tall one, ", large.Ring,
			" at UI scale 2; view ring: ", wide.ViewRing, ", ", narrow.ViewRing, ", ", tall.ViewRing, ", ", large.ViewRing);
		CHECK(wide.Ring == doctest::Approx(c_RingFactor * ViewportGizmoTool::c_GizmoPixels).epsilon(0.02));
		CHECK(narrow.Ring == doctest::Approx(wide.Ring).epsilon(0.02));
		CHECK(tall.Ring == doctest::Approx(wide.Ring).epsilon(0.02));
		CHECK(large.Ring == doctest::Approx(2.0f * wide.Ring).epsilon(0.02));
		CHECK(wide.ViewRing == doctest::Approx(c_ViewRingFactor * wide.Ring).epsilon(0.02));
		CHECK(narrow.ViewRing == doctest::Approx(wide.ViewRing).epsilon(0.02));
		CHECK(tall.ViewRing == doctest::Approx(wide.ViewRing).epsilon(0.02));
		CHECK(large.ViewRing == doctest::Approx(2.0f * wide.ViewRing).epsilon(0.02));
	}

	TEST_CASE("The ring under the mouse is drawn opaque in the accent and thicker than the others")
	{
		EditorRig rig;
		rig.HideNavigationGizmo();
		// From the side at eye level the X ring faces the camera (a circle) and the Y ring is seen edge-on (a level line).
		rig.SetView(90.0f, 0.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		const UI::ThemeColors& theme = UI::GetThemeColors();
		const ImU32 accent = ImGui::ColorConvertFloat4ToU32(UI::WithAlpha(theme.Accent, 1.0f));
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		const float reach = 2.0f * c_ViewRingFactor * c_RingFactor * ViewportGizmoTool::c_GizmoPixels;
		// How wide a ring's line is drawn, up to what ImGui adds for anti-aliasing (the same for every line): the spread of
		// its vertices across the line.
		const auto measureX = [&](const ImVec4& color)
		{
			const std::vector<ImDrawVert> vertices = rig.FindGizmoVertices(color, reach);
			REQUIRE(vertices.size() > 64);
			float inner = std::numeric_limits<float>::max();
			float outer = 0.0f;
			for (const ImDrawVert& vertex : vertices)
			{
				const float radius = glm::length(glm::vec2(vertex.pos.x, vertex.pos.y) - center);
				inner = std::min(inner, radius);
				outer = std::max(outer, radius);
			}
			return outer - inner;
		};
		const auto measureY = [&]()
		{
			const std::vector<ImDrawVert> vertices = rig.FindGizmoVertices(theme.AxisY, reach);
			REQUIRE(vertices.size() > 64);
			float top = std::numeric_limits<float>::max();
			float bottom = -std::numeric_limits<float>::max();
			for (const ImDrawVert& vertex : vertices)
			{
				top = std::min(top, vertex.pos.y);
				bottom = std::max(bottom, vertex.pos.y);
			}
			return bottom - top;
		};
		const auto hasOpaqueAccent = [&]()
		{
			for (const ImDrawVert& vertex : rig.FindGizmoVertices(theme.Accent, reach))
			{
				if (vertex.col == accent)
					return true;
			}
			return false;
		};
		const float lineThickness = ImGuizmo::GetStyle().RotationLineThickness;
		REQUIRE(lineThickness > 0.0f);

		// The mouse on the X ring (away from where the other rings cross it).
		const glm::vec2 onRing = geometry.ToScreen(GetFrontHalf(geometry, 2)[16]);
		rig.GetHarness().MoveMouse(ImVec2(onRing.x, onRing.y));
		rig.Frames(2);
		REQUIRE(ImGuizmo::IsOver());
		CHECK(hasOpaqueAccent());
		CHECK(rig.FindGizmoVertices(theme.AxisX, reach).empty());
		float difference = measureX(theme.Accent) - measureY();
		INFO("the hovered X ring is drawn ", difference, " pixels wider than the Y ring, its lines ", lineThickness, " thick");
		CHECK(difference == doctest::Approx((ViewportGizmoTool::c_GizmoHoveredLineScale - 1.0f) * lineThickness).epsilon(0.1));

		// Away from the gizmo: the X ring in its axis color, as thick as the others.
		rig.GetHarness().MoveMouse(ImVec2(geometry.Min.x + 4.0f, geometry.Min.y + geometry.Size.y - 4.0f));
		rig.Frames(2);
		CHECK_FALSE(ImGuizmo::IsOver());
		CHECK_FALSE(hasOpaqueAccent());
		difference = measureX(theme.AxisX) - measureY();
		INFO("the X ring is drawn ", difference, " pixels wider than the Y ring");
		CHECK(std::abs(difference) < 0.1f * lineThickness);

		// The view ring, a translation axis and a scale knob under the mouse take the accent too; away from them, nothing does.
		const auto hover = [&](const glm::vec2& at)
		{
			rig.GetHarness().MoveMouse(ImVec2(at.x, at.y));
			rig.Frames(2);
		};
		const glm::vec2 away(geometry.Min.x + 4.0f, geometry.Min.y + geometry.Size.y - 4.0f);
		const float viewRing = GetViewRingRadius(geometry);
		hover(center + viewRing * glm::vec2(std::cos(glm::radians(30.0f)), -std::sin(glm::radians(30.0f))));
		CHECK(hasOpaqueAccent());
		CHECK(rig.FindGizmoVertices(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), reach).empty());
		hover(away);
		CHECK_FALSE(hasOpaqueAccent());
		CHECK_FALSE(rig.FindGizmoVertices(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), reach).empty());
		for (const GizmoOperation operation : { GizmoOperation::Translate, GizmoOperation::Scale })
		{
			const char* handle = operation == GizmoOperation::Translate ? "the Z translation axis" : "the Z scale knob";
			INFO(handle);
			rig.SetOperation(operation);
			// From the side the Z axis runs across the screen; ImGuizmo draws it on the side where it looks longer.
			const glm::vec2 plus = geometry.ToScreen(geometry.Center + glm::vec3(0.0f, 0.0f, geometry.ScreenFactor)) - center;
			const glm::vec2 minus = geometry.ToScreen(geometry.Center - glm::vec3(0.0f, 0.0f, geometry.ScreenFactor)) - center;
			const glm::vec2 tip = center + (glm::length(plus) >= glm::length(minus) ? plus : minus);
			hover(operation == GizmoOperation::Translate ? center + (tip - center) * 0.6f : tip);
			REQUIRE(ImGuizmo::IsOver());
			CHECK(hasOpaqueAccent());
			hover(away);
			CHECK_FALSE(hasOpaqueAccent());
		}
	}

	TEST_CASE("A press on a handle drags in the first frame the mouse is on it")
	{
		EditorRig rig;
		rig.SetView(0.0f, -30.0f);
		CheckRing(rig, 2, { 1, 7 }, 1);
		rig.SetView(0.0f, -20.0f);
		CheckScaleAxis(rig, 0, 1);
	}

	TEST_CASE("Clicks pick on their release, also inside the gizmo's circle off its handles; handles, chips and drags pick nothing")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		editor.Context().GetViewport().GetSettings().ShowGameUI = true;
		// A panel of the game's UI under the gizmo: what a click there picks without a GPU (the scene's entities are picked
		// from the rendered image).
		const nlohmann::json canvas = editor.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json panel = editor.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "size", { 800, 600 } } });
		const UUID panelID = *UUIDFromJson(panel["entity"]);
		const nlohmann::json target = UUIDToJson(rig.GetEntityID());
		// From the front at eye level the X and Y rings are lines through the center and the Z ring a circle around it.
		rig.SetView(0.0f, 0.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		rig.Select(target);
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		const float ringRadius = glm::length(geometry.ToScreen(GetFrontHalf(geometry, 0)[0]) - center);
		const auto press = [&](const glm::vec2& at)
		{
			editor.Harness.MoveMouse(ImVec2(at.x, at.y));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			editor.Frames(1);
		};
		const auto release = [&]()
		{
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(2);
		};

		// A click on the Z ring without moving: the gizmo's, the selection stays.
		const glm::vec2 onRing = geometry.ToScreen(GetFrontHalf(geometry, 0)[16]);
		press(onRing);
		CHECK(ImGuizmo::IsUsingAny());
		release();
		CHECK(rig.GetSelected() == rig.GetEntityID());

		// Also when the press comes in the frame the mouse arrives on the handle, which no earlier frame saw hovered.
		const glm::vec2 inside = center + glm::vec2(0.35f, -0.35f) * ringRadius;
		editor.Harness.MoveMouse(ImVec2(inside.x, inside.y));
		editor.Frames(2);
		const glm::vec2 otherOnRing = geometry.ToScreen(GetFrontHalf(geometry, 0)[48]);
		editor.Harness.MoveMouse(ImVec2(otherOnRing.x, otherOnRing.y));
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		CHECK(ImGuizmo::IsUsingAny());
		release();
		CHECK(rig.GetSelected() == rig.GetEntityID());
		CHECK(GetTurn(rig.GetPose().Rotation).Degrees < 0.01f);

		// Inside the circle, between the rings: the panel behind the gizmo, picked when the button is released.
		press(inside);
		CHECK_FALSE(ImGuizmo::IsUsingAny());
		CHECK(rig.GetSelected() == rig.GetEntityID());
		release();
		CHECK(rig.GetSelected() == panelID);

		// A press there that moves past the drag threshold before the release picks nothing.
		rig.Select(target);
		press(inside);
		for (int step = 1; step <= 3; step++)
		{
			editor.Harness.MoveMouse(ImVec2(inside.x + 10.0f * static_cast<float>(step), inside.y));
			editor.Frames(1);
		}
		release();
		CHECK(rig.GetSelected() == rig.GetEntityID());

		// A click on a toolbar chip is the chip's: neither a pick nor a cleared selection.
		const bool grid = editor.Context().GetViewport().GetSettings().ShowGrid;
		REQUIRE(editor.Click("Viewport.Grid"));
		editor.Frames(1);
		CHECK(editor.Context().GetViewport().GetSettings().ShowGrid != grid);
		CHECK(rig.GetSelected() == rig.GetEntityID());
	}

	TEST_CASE("An asset dragged from the Content Browser and dropped on the Scene view is placed there")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		editor.Layer->GetPanels().Focus(EditorPanels::c_ContentBrowser);
		ContentBrowserPanel* browser = editor.Layer->GetPanels().Get<ContentBrowserPanel>(EditorPanels::c_ContentBrowser);
		REQUIRE(browser);
		EditorAssetManager* assets = editor.Context().GetAssetManager();
		REQUIRE(assets);
		const AssetHandle crate = assets->FindAssetByPath("Prefabs/Crate.stprefab");
		REQUIRE(crate.IsValid());
		browser->SetCurrentDirectory("Prefabs");
		editor.Frames(3);
		const std::optional<ContentBrowserPanel::ItemRect> tile = browser->FindItemRect(crate);
		REQUIRE(tile.has_value());
		const ImVec2 from((tile->Min.x + tile->Max.x) * 0.5f, (tile->Min.y + tile->Max.y) * 0.5f);
		// Into the image, away from the gizmo.
		const ViewportImageArea& image = rig.GetPanel().GetImageArea();
		const ImVec2 to(image.Min.x + image.Size.x * 0.25f, image.Min.y + image.Size.y * 0.3f);
		Scene& scene = *editor.Context().GetActiveScene();
		const size_t entities = scene.GetEntityCount();

		editor.Harness.MoveMouse(from);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		for (int step = 1; step <= 6; step++)
		{
			const float t = static_cast<float>(step) / 6.0f;
			editor.Harness.MoveMouse(ImVec2(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t));
			editor.Frames(1);
		}
		// While it hovers, the view shows where it would land.
		CHECK(editor.Context().GetViewport().GetPlacementPreview().IsActive());
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		CHECK(editor.FramesUntil([&]() { return scene.GetEntityCount() > entities; }));
		// The placed crate is selected.
		const Entity placed = editor.Context().GetPrimarySelection();
		REQUIRE(placed);
		CHECK(placed.GetUUID() != rig.GetEntityID());
		CHECK(placed.GetName().rfind("Crate", 0) == 0); // "Crate (1)" beside the scene's own crate
	}

	TEST_CASE("Esc or a right click during a gizmo drag puts the entity back with no undo step, and the right click flies nowhere")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		rig.SetView(0.0f, 0.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		const EditorCamera& camera = editor.Context().GetViewport().GetCamera();
		const float yaw = camera.GetYaw();
		const float pitch = camera.GetPitch();

		// Turns the Z ring 40 degrees, holding the button, then cancels with `cancel` (which presses and releases its input).
		const auto dragAndCancel = [&](const std::function<void()>& cancel)
		{
			const GizmoGeometry geometry = rig.GetGeometry();
			const glm::vec2 center = geometry.GetScreenCenter();
			const glm::vec2 grab = geometry.ToScreen(GetFrontHalf(geometry, 0)[16]);
			const float radius = glm::length(grab - center);
			const float start = AngleAround(grab, center);
			editor.Harness.MoveMouse(ImVec2(grab.x, grab.y));
			editor.Frames(1);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			editor.Frames(1);
			REQUIRE(ImGuizmo::IsUsingAny());
			for (int step = 1; step <= 4; step++)
			{
				const float angle = start + glm::radians(10.0f * static_cast<float>(step));
				editor.Harness.MoveMouse(ImVec2(center.x + radius * std::cos(angle), center.y - radius * std::sin(angle)));
				editor.Frames(1);
			}
			REQUIRE(GetTurn(rig.GetPose().Rotation).Degrees > 30.0f);
			cancel();
			// Back exactly, no step, the gizmo free; moving on with the left button held turns nothing.
			CHECK(rig.GetPose().Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
			CHECK_FALSE(ImGuizmo::IsUsingAny());
			editor.Harness.MoveMouse(ImVec2(grab.x, grab.y));
			editor.Frames(2);
			CHECK(rig.GetPose().Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(2);
			CHECK(rig.GetPose().Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
			CHECK(editor.Context().GetUndoStack().GetHistory() == history);
			CHECK(rig.GetSelected() == rig.GetEntityID());
		};

		dragAndCancel([&]()
		{
			editor.Harness.SetKey(ImGuiKey_Escape, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Escape, false);
			editor.Frames(1);
		});
		dragAndCancel([&]()
		{
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
			editor.Frames(1);
			// Held and moved, the right button does not fly the camera.
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			for (int step = 1; step <= 3; step++)
			{
				editor.Harness.MoveMouse(ImVec2(mouse.x + 15.0f * static_cast<float>(step), mouse.y + 5.0f * static_cast<float>(step)));
				editor.Frames(1);
			}
			CHECK(camera.GetYaw() == yaw);
			CHECK(camera.GetPitch() == pitch);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
			editor.Frames(1);
		});
		// A drag that is not cancelled is one undo step.
		CheckRing(rig, 0, { 2 });
		CHECK(editor.Context().GetUndoStack().GetHistory().size() == history.size() + 1);
	}

	TEST_CASE("At UI scale 2 handles are grabbed as far off as the UI is larger, and the front views' rings and scale handles work")
	{
		// A 1440p display: at UI scale 2 a 1080p window's view is so short that the rings' ends reach its toolbars.
		EditorRig rig({ ImVec2(2560.0f, 1440.0f), 2.0f });
		// 12 pixels outside the face-on Z ring (8 pixels at UI scale 1).
		rig.SetView(0.0f, 0.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		{
			const GizmoGeometry geometry = rig.GetGeometry();
			const glm::vec2 center = geometry.GetScreenCenter();
			const glm::vec2 onRing = geometry.ToScreen(GetFrontHalf(geometry, 0)[16]);
			const glm::vec2 outward = glm::normalize(onRing - center);
			CheckDial(rig, onRing + outward * 12.0f, GetLoopAxis(0), "12 pixels outside the Z ring");
		}
		rig.SetView(0.0f, -30.0f);
		CheckRing(rig, 2, { 1, 2, 7 });
		rig.SetView(0.0f, -20.0f);
		CheckScaleAxis(rig, 0);
		CheckScaleAxis(rig, 2);
	}

	TEST_CASE("In orthographic Front, Top and Right views every ring not edge-on turns and every axis not toward the camera scales")
	{
		for (const OrthographicView& view : c_OrthographicViews)
		{
			INFO(view.Name, " view");
			OrthographicRig rig(view.Eye, view.Up);
			CheckRing(rig, view.FacingLoop, { 2, 3, 6 });
			CheckViewRing(rig);
			for (int axis = 0; axis < 3; axis++)
			{
				if (axis != view.HiddenAxis)
					CheckScaleAxis(rig, axis);
			}
		}
	}

	TEST_CASE("Rings seen face-on answer all the way around, in perspective and orthographic views")
	{
		// Upstream drew and Strata first picked only the front half of each ring: seen face-on, the other half was dead.
		{
			EditorRig rig;
			struct PerspectiveView
			{
				const char* Name;
				float Yaw;
				float Pitch;
				int Loop;
			};
			const PerspectiveView views[] = { { "Front", 0.0f, 0.0f, 0 }, { "Side", 90.0f, 0.0f, 2 }, { "Top", 0.0f, -EditorCamera::c_MaxPitch, 1 } };
			for (const PerspectiveView& view : views)
			{
				INFO(view.Name, " view in perspective");
				rig.SetView(view.Yaw, view.Pitch);
				CheckRingAllAround(rig, view.Loop);
			}
		}
		for (const OrthographicView& view : c_OrthographicViews)
		{
			INFO(view.Name, " view in orthographic");
			OrthographicRig rig(view.Eye, view.Up);
			CheckRingAllAround(rig, view.FacingLoop);
		}
	}

	TEST_CASE("Where two rings pass close to each other a press takes the nearer one, and the view ring has a wider band")
	{
		EditorRig rig;
		rig.SetView(45.0f, -30.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		const float viewRing = GetViewRingRadius(geometry);
		std::vector<std::vector<glm::vec2>> rings;
		for (int loop = 0; loop < 3; loop++)
			rings.push_back(GetDrawnRing(geometry, loop));

		// A point on one ring within the pick distance (8 pixels) of another, which ImGuizmo looks at earlier (upstream took
		// the first ring in reach), and well away from the third and from the view ring: points along each drawn ring.
		std::optional<std::pair<glm::vec2, int>> found;
		for (int nearest = 0; nearest < 3 && !found; nearest++)
		{
			const std::vector<glm::vec2>& ring = rings[nearest];
			for (size_t i = 0; i + 1 < ring.size() && !found; i++)
			{
				for (const glm::vec2& point : { ring[i], (ring[i] + ring[i + 1]) * 0.5f })
				{
					const float fromCenter = glm::length(point - center);
					if (fromCenter < 20.0f || std::abs(fromCenter - viewRing) < 12.0f)
						continue;
					std::array<float, 3> distances {};
					for (int loop = 0; loop < 3; loop++)
						distances[loop] = GetDistanceToPolyline(point, rings[loop]);
					std::array<int, 3> order { 0, 1, 2 };
					std::sort(order.begin(), order.end(), [&](int a, int b) { return distances[a] < distances[b]; });
					if (order[0] == nearest && distances[order[1]] > 4.0f && distances[order[1]] < 7.0f && distances[order[2]] > 12.0f && order[1] < nearest)
					{
						found = std::make_pair(point, nearest);
						break;
					}
				}
			}
		}
		REQUIRE(found.has_value());
		CheckDial(rig, found->first, GetLoopAxis(found->second), std::string("nearer to the ") + GetLoopName(found->second));

		// 6 pixels outside the view ring (upstream grabbed it within 4).
		const glm::vec2 outward(std::cos(glm::radians(30.0f)), -std::sin(glm::radians(30.0f)));
		CheckDial(rig, center + (viewRing + 6.0f) * outward, geometry.GetTowardViewer(), "6 pixels outside the view ring");
	}

	TEST_CASE("Snapped turns are whole steps, also past half a turn, on rings seen edge-on and face-on")
	{
		EditorRig rig;
		ViewportToolSettings& toolSettings = rig.GetEditor().Context().GetViewport().GetToolSettings();
		toolSettings.Snap = true;
		const float step = toolSettings.RotateSnap;
		REQUIRE(step > 1.0f);
		struct Case
		{
			const char* Name;
			float Yaw;
			float Pitch;
			int Loop;
			int Eighth;  // Where the front half is grabbed
		};
		// The X ring from the front is a line through the center; the Z ring faces the camera.
		const Case cases[] = { { "X ring edge-on", 0.0f, -30.0f, 2, 1 }, { "Z ring face-on", 0.0f, 0.0f, 0, 2 } };
		for (const Case& ring : cases)
		{
			for (const float dial : { 40.0f, 200.0f })
			{
				INFO(ring.Name, ", dialled ", dial, " degrees");
				rig.SetView(ring.Yaw, ring.Pitch);
				rig.SetOperation(GizmoOperation::Rotate);
				const GizmoGeometry geometry = rig.GetGeometry();
				const glm::vec2 center = geometry.GetScreenCenter();
				const glm::vec2 grab = geometry.ToScreen(GetFrontHalf(geometry, ring.Loop)[ring.Eighth * 8]);
				const float radius = glm::length(grab - center);
				const float startAngle = AngleAround(grab, center);
				std::vector<glm::vec2> path;
				for (float swept = 5.0f; swept <= dial + 0.5f; swept += 5.0f)
				{
					const float angle = startAngle + glm::radians(swept);
					path.push_back(center + radius * glm::vec2(std::cos(angle), -std::sin(angle)));
				}
				REQUIRE(rig.Drag(grab, path));
				const Turn turn = GetTurn(rig.GetPose().Rotation);
				INFO("turned ", turn.Degrees, " degrees about (", turn.Axis.x, ", ", turn.Axis.y, ", ", turn.Axis.z, ")");
				CHECK(std::abs(glm::dot(turn.Axis, GetLoopAxis(ring.Loop))) > 0.99f);
				// A whole number of steps, the nearest to the dial (a turn past half is seen as the shorter turn the other way).
				const float steps = turn.Degrees / step;
				CHECK(std::abs(steps - std::round(steps)) < 0.01f);
				const float expected = dial <= 180.0f ? dial : 360.0f - dial;
				CHECK(std::abs(turn.Degrees - expected) <= step * 0.5f + 2.0f);
				rig.ResetEntity();
			}
		}
	}

	TEST_CASE("While a field of another panel is being edited, the Scene view takes the wheel, and its first click picks")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		editor.Context().GetViewport().GetSettings().ShowGameUI = true;
		// A panel of the game's UI under the gizmo, which a click there picks without a GPU.
		const nlohmann::json canvas = editor.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json panel = editor.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "size", { 800, 600 } } });
		const UUID panelID = *UUIDFromJson(panel["entity"]);
		rig.SetView(0.0f, 0.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		rig.Select(UUIDToJson(rig.GetEntityID()));
		EditorCamera& camera = editor.Context().GetViewport().GetCamera();
		const auto isEditingName = []() { return ImGui::GetActiveID() != 0; };

		// The Inspector's name field, typed into and not confirmed: the wheel over the view still dollies the camera.
		REQUIRE(editor.ReplaceText("Inspector.Name", "Renamed"));
		REQUIRE(isEditingName());
		const ViewportImageArea& image = rig.GetPanel().GetImageArea();
		const glm::vec2 corner = image.Min + image.Size * 0.15f;
		editor.Harness.MoveMouse(ImVec2(corner.x, corner.y));
		editor.Frames(1);
		const float distance = camera.GetDistance();
		editor.Harness.ScrollMouse(1.0f);
		editor.Frames(1);
		CHECK(camera.GetDistance() < distance);
		CHECK(isEditingName());

		// A press on a handle ends the edit (the name is taken) and picks nothing on its release; released in the next frame,
		// before the drag the press started could move, it turns nothing.
		GizmoGeometry geometry = rig.GetGeometry();
		glm::vec2 center = geometry.GetScreenCenter();
		const glm::vec2 onRing = geometry.ToScreen(GetFrontHalf(geometry, 0)[16]);
		editor.Harness.MoveMouse(ImVec2(onRing.x, onRing.y));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK_FALSE(isEditingName());
		CHECK(rig.GetSelected() == rig.GetEntityID());
		CHECK(rig.GetEntity().GetName() == "Renamed");

		// Typed into again: the first click in the view, inside the gizmo's circle off its handles, picks the panel behind it
		// and takes the name.
		REQUIRE(editor.ReplaceText("Inspector.Name", "Renamed again"));
		REQUIRE(isEditingName());
		geometry = rig.GetGeometry();
		center = geometry.GetScreenCenter();
		const float ringRadius = glm::length(geometry.ToScreen(GetFrontHalf(geometry, 0)[0]) - center);
		const glm::vec2 inside = center + glm::vec2(0.35f, -0.35f) * ringRadius;
		editor.Harness.MoveMouse(ImVec2(inside.x, inside.y));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(rig.GetSelected() == panelID);
		CHECK(rig.GetEntity().GetName() == "Renamed again");
	}

	TEST_CASE("A press on a handle while a Transform field is typed into applies the typed value, then drags from it: two undo steps")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		editor.Context().GetViewport().GetSettings().ShowGameUI = true;
		// A panel of the game's UI under the gizmo, which a press beside the handles picks without a GPU.
		const nlohmann::json canvas = editor.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json panel = editor.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "size", { 800, 600 } } });
		const UUID panelID = *UUIDFromJson(panel["entity"]);
		rig.SetView(0.0f, -20.0f);
		rig.SetOperation(GizmoOperation::Translate);
		rig.Select(UUIDToJson(rig.GetEntityID()));
		UndoStack& undo = editor.Context().GetUndoStack();
		const size_t position = undo.GetPosition();
		const glm::vec3 start = rig.GetCenter();
		const auto translation = [&]() { return rig.GetEntity().GetComponent<TransformComponent>().Translation; };
		const auto xFieldCenter = []()
		{
			const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find("Inspector.Transform.Translation.X.Value");
			REQUIRE(field.has_value());
			return field->GetCenter();
		};

		// The X axis where the gizmo is drawn while the field is typed into (the value is not applied yet), from 60% of its length.
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		glm::vec3 axis(1.0f, 0.0f, 0.0f);
		if (glm::length(geometry.ToScreen(start - axis * geometry.ScreenFactor) - center) > glm::length(geometry.ToScreen(start + axis * geometry.ScreenFactor) - center))
			axis = -axis;
		const glm::vec2 tip = geometry.ToScreen(start + axis * geometry.ScreenFactor);
		const glm::vec2 grab = center + (tip - center) * 0.6f;
		const glm::vec2 direction = glm::normalize(tip - center);
		const float pixelsPerMeter = glm::length(tip - center) / geometry.ScreenFactor;

		// X typed (one meter along the axis), not confirmed.
		const float typed = start.x + axis.x;
		editor.ClickAt(xFieldCenter());
		editor.Frames(2);
		editor.Harness.TypeText(fmt::format("{:.3f}", typed));
		editor.Frames(1);
		REQUIRE(ImGui::GetActiveID() != 0);
		REQUIRE(translation() == start);

		// The press on the X handle (where it was drawn) takes the typed value as its own step, then drags from it.
		editor.Harness.MoveMouse(ImVec2(grab.x, grab.y));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(2);
		REQUIRE(ImGuizmo::IsUsingAny());
		CHECK(translation().x == doctest::Approx(typed));
		CHECK(undo.GetPosition() == position + 1);
		constexpr float c_DragPixels = 40.0f;
		for (int step = 1; step <= 4; step++)
		{
			const glm::vec2 point = grab + direction * (c_DragPixels * 0.25f * static_cast<float>(step));
			editor.Harness.MoveMouse(ImVec2(point.x, point.y));
			editor.Frames(1);
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK_FALSE(ImGuizmo::IsUsingAny());
		const glm::vec3 dragged = translation();
		CHECK((dragged.x - typed) * axis.x == doctest::Approx(c_DragPixels / pixelsPerMeter).epsilon(0.1));
		CHECK(dragged.y == start.y);
		CHECK(dragged.z == start.z);
		CHECK(rig.GetSelected() == rig.GetEntityID());
		CHECK(undo.GetPosition() == position + 2);
		REQUIRE(undo.Undo());
		editor.Frames(1);
		CHECK(translation().x == doctest::Approx(typed));
		REQUIRE(undo.Undo());
		editor.Frames(1);
		CHECK(translation() == start);

		// Typed into again: a press beside the handles takes the value and picks what is behind them, as without the field.
		const float typedAgain = start.x + 2.0f * axis.x;
		editor.ClickAt(xFieldCenter());
		editor.Frames(2);
		editor.Harness.TypeText(fmt::format("{:.3f}", typedAgain));
		editor.Frames(1);
		REQUIRE(ImGui::GetActiveID() != 0);
		const glm::vec2 beside = center - (tip - center) * 0.6f + glm::vec2(direction.y, -direction.x) * glm::length(tip - center) * 0.6f;
		editor.Harness.MoveMouse(ImVec2(beside.x, beside.y));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		CHECK_FALSE(ImGuizmo::IsUsingAny());
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK_FALSE(ImGuizmo::IsUsingAny());
		CHECK(rig.GetSelected() == panelID);
		CHECK(translation().x == doctest::Approx(typedAgain));
		CHECK(undo.GetPosition() == position + 1);
	}

	TEST_CASE("A press on a rotation ring while a Rotation field is typed into applies the typed angle, then turns from it: two undo steps")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		rig.SetView(30.0f, -30.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		rig.Select(UUIDToJson(rig.GetEntityID()));
		UndoStack& undo = editor.Context().GetUndoStack();
		const size_t position = undo.GetPosition();
		const auto rotation = [&]() { return rig.GetEntity().GetComponent<TransformComponent>().Rotation; };
		REQUIRE(GetTurn(rotation()).Degrees < 0.01f);

		// The Y ring where it is drawn (the yaw typed below leaves it where it is), an eighth along its front half.
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		const glm::vec2 grab = geometry.ToScreen(GetFrontHalf(geometry, 1)[16]);
		const float radius = glm::length(grab - center);
		REQUIRE(radius > 12.0f);

		// Rotation Y typed (30 degrees), not confirmed.
		const std::optional<UI::ItemProbe::Item> field = UI::ItemProbe::Find("Inspector.Transform.Rotation.Y.Value");
		REQUIRE(field.has_value());
		editor.ClickAt(field->GetCenter());
		editor.Frames(2);
		editor.Harness.TypeText("30");
		editor.Frames(1);
		REQUIRE(ImGui::GetActiveID() != 0);
		REQUIRE(GetTurn(rotation()).Degrees < 0.01f);
		const glm::quat typed = glm::angleAxis(glm::radians(30.0f), glm::vec3(0.0f, 1.0f, 0.0f));

		// The press on the ring takes the typed angle as its own step, then turns from it as a dial does.
		editor.Harness.MoveMouse(ImVec2(grab.x, grab.y));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(2);
		REQUIRE(ImGuizmo::IsUsingAny());
		CHECK(GetTurn(glm::inverse(typed) * rotation()).Degrees < 0.1f);
		CHECK(undo.GetPosition() == position + 1);
		const float startAngle = AngleAround(grab, center);
		for (int step = 1; step <= 8; step++)
		{
			const float angle = startAngle + glm::radians(c_DialDegrees) * static_cast<float>(step) / 8.0f;
			const glm::vec2 point = center + radius * glm::vec2(std::cos(angle), -std::sin(angle));
			editor.Harness.MoveMouse(ImVec2(point.x, point.y));
			editor.Frames(1);
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK_FALSE(ImGuizmo::IsUsingAny());
		// The drag's turn is about Y and starts from the typed angle (from the old one, it would be 30 degrees off the dial's).
		const Turn turn = GetTurn(glm::inverse(typed) * rotation());
		INFO("turned ", turn.Degrees, " degrees from the typed angle about (", turn.Axis.x, ", ", turn.Axis.y, ", ", turn.Axis.z, ")");
		CHECK(turn.Degrees > c_DialDegrees - 5.0f);
		CHECK(turn.Degrees < c_DialDegrees + 5.0f);
		CHECK(std::abs(turn.Axis.y) > 0.99f);
		CHECK(undo.GetPosition() == position + 2);
		REQUIRE(undo.Undo());
		editor.Frames(1);
		CHECK(GetTurn(glm::inverse(typed) * rotation()).Degrees < 0.1f);
		REQUIRE(undo.Undo());
		editor.Frames(1);
		CHECK(GetTurn(rotation()).Degrees < 0.01f);
	}

	TEST_CASE("While one of the view's own chips is held, presses in the image are the chip's: a right press flies nowhere")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		const EditorCamera& camera = editor.Context().GetViewport().GetCamera();
		const bool grid = editor.Context().GetViewport().GetSettings().ShowGrid;
		const std::optional<UI::ItemProbe::Item> chip = UI::ItemProbe::Find("Viewport.Grid");
		REQUIRE(chip.has_value());
		editor.Harness.MoveMouse(chip->GetCenter());
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		REQUIRE(ImGui::GetActiveID() != 0);

		// Into the image with the chip held, then a right press and a drag there.
		const ViewportImageArea& image = rig.GetPanel().GetImageArea();
		const glm::vec2 corner = image.Min + image.Size * 0.15f;
		editor.Harness.MoveMouse(ImVec2(corner.x, corner.y));
		editor.Frames(1);
		const float yaw = camera.GetYaw();
		const float pitch = camera.GetPitch();
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, true);
		editor.Frames(1);
		for (int step = 1; step <= 3; step++)
		{
			editor.Harness.MoveMouse(ImVec2(corner.x + 20.0f * static_cast<float>(step), corner.y + 10.0f * static_cast<float>(step)));
			editor.Frames(1);
		}
		CHECK(camera.GetYaw() == yaw);
		CHECK(camera.GetPitch() == pitch);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Right, false);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		// Released away from the chip: no toggle, and nothing picked.
		CHECK(editor.Context().GetViewport().GetSettings().ShowGrid == grid);
		CHECK(rig.GetSelected() == rig.GetEntityID());
	}

	TEST_CASE("The Scene view's tools run in registration order, the modal transform then the gizmo, each seeing what the ones before it claimed")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		std::vector<Scope<ViewportTool>>& tools = rig.GetPanel().GetTools();
		// The registration list (CreateViewportTools) starts with the modal transform and the transform gizmo, and the panel's
		// tools are that list.
		const std::vector<Scope<ViewportTool>> registered = CreateViewportTools();
		REQUIRE(registered.size() >= 2);
		CHECK(dynamic_cast<const ViewportModalTool*>(registered[0].get()) != nullptr);
		CHECK(dynamic_cast<const ViewportGizmoTool*>(registered[1].get()) != nullptr);
		REQUIRE(tools.size() == registered.size());
		CHECK(dynamic_cast<const ViewportModalTool*>(tools[0].get()) != nullptr);
		CHECK(dynamic_cast<const ViewportGizmoTool*>(tools[1].get()) != nullptr);

		std::vector<std::string> log;
		tools.push_back(CreateScope<RecordingTool>("First", log, true));
		tools.push_back(CreateScope<RecordingTool>("Second", log));
		RecordingTool& second = static_cast<RecordingTool&>(*tools.back());
		const ViewportImageArea& image = rig.GetPanel().GetImageArea();
		const glm::vec2 corner = image.Min + image.Size * 0.15f;
		editor.Harness.MoveMouse(ImVec2(corner.x, corner.y));
		editor.Frames(1);
		log.clear();
		editor.Frames(1);
		CHECK(log == std::vector<std::string> { "First.HandleInput", "Second.HandleInput", "First.Draw", "Second.Draw" });
		CHECK_FALSE(second.TakeSawMouseClaimed());

		// The first claims a press: the second sees it claimed, and the gizmo is disabled while it lasts.
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		CHECK(second.TakeSawMouseClaimed());
		CHECK(second.TakeGizmoDisabled());
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		second.TakeSawMouseClaimed();
		second.TakeGizmoDisabled();
		editor.Frames(1);
		CHECK_FALSE(second.TakeSawMouseClaimed());
		CHECK_FALSE(second.TakeGizmoDisabled());
		tools.resize(registered.size());
	}

	TEST_CASE("A tool that claims the keys keeps the view's shortcuts from them, never the editor's")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		EditorContext& context = editor.Context();
		std::vector<Scope<ViewportTool>>& tools = rig.GetPanel().GetTools();
		const size_t registered = tools.size();
		std::vector<std::string> log;
		tools.push_back(CreateScope<RecordingTool>("Keys", log));
		RecordingTool& claimer = static_cast<RecordingTool&>(*tools.back());
		claimer.SetClaimKeys(true);
		const auto tap = [&editor](ImGuiKey key, ImGuiKey modifier = ImGuiKey_None)
		{
			if (modifier != ImGuiKey_None)
				editor.Harness.SetKey(modifier, true);
			editor.Harness.SetKey(key, true);
			editor.Frames(1);
			editor.Harness.SetKey(key, false);
			if (modifier != ImGuiKey_None)
				editor.Harness.SetKey(modifier, false);
			editor.Frames(2);
		};
		// The view hovered and focused (a middle click there pans by nothing and picks nothing), the entity selected.
		const ViewportImageArea& image = rig.GetPanel().GetImageArea();
		const glm::vec2 corner = image.Min + image.Size * 0.15f;
		editor.Harness.MoveMouse(ImVec2(corner.x, corner.y));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Middle, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Middle, false);
		editor.Frames(1);
		rig.Select(UUIDToJson(rig.GetEntityID()));
		rig.SetOperation(GizmoOperation::Translate);

		// The view's keys: neither the gizmo's E nor the selection's Delete.
		tap(ImGuiKey_E);
		CHECK(context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Translate);
		tap(ImGuiKey_Delete);
		CHECK(rig.GetEntity());
		// The editor's own shortcuts stay: Ctrl+Z undoes the entity's creation.
		REQUIRE(context.GetUndoStack().CanUndo());
		CHECK_FALSE(context.GetUndoStack().CanRedo());
		tap(ImGuiKey_Z, ImGuiMod_Ctrl);
		CHECK(context.GetUndoStack().CanRedo());
		CHECK_FALSE(rig.GetEntity());
		tap(ImGuiKey_Y, ImGuiMod_Ctrl);
		REQUIRE(rig.GetEntity());

		// Without the claim the same keys reach the view.
		claimer.SetClaimKeys(false);
		rig.Select(UUIDToJson(rig.GetEntityID()));
		tap(ImGuiKey_E);
		CHECK(context.GetViewport().GetToolSettings().Gizmo == GizmoOperation::Rotate);
		tap(ImGuiKey_Delete);
		CHECK_FALSE(rig.GetEntity());
		tools.resize(registered);
	}

	TEST_CASE("While the gizmo drags, the tools after it see the mouse and the keys claimed")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		rig.SetView(0.0f, 0.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		rig.Select(UUIDToJson(rig.GetEntityID()));
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 onRing = geometry.ToScreen(GetFrontHalf(geometry, 0)[16]);
		std::vector<Scope<ViewportTool>>& tools = rig.GetPanel().GetTools();
		const size_t registered = tools.size();
		std::vector<std::string> log;
		tools.push_back(CreateScope<RecordingTool>("After", log));
		RecordingTool& after = static_cast<RecordingTool&>(*tools.back());

		editor.Harness.MoveMouse(ImVec2(onRing.x, onRing.y));
		editor.Frames(2);
		after.TakeSawMouseClaimed();
		after.TakeSawKeysClaimed();
		after.TakeGizmoDisabled();
		// The press's frame starts the drag; from the next frame on the drag runs, and the claims last for all of it, not
		// only for frames in which the gizmo claims something.
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		REQUIRE(ImGuizmo::IsUsingAny());
		after.TakeSawMouseClaimed();
		after.TakeSawKeysClaimed();
		after.TakeGizmoDisabled();
		for (int step = 1; step <= 3; step++)
		{
			editor.Harness.MoveMouse(ImVec2(onRing.x + 10.0f * static_cast<float>(step), onRing.y + 6.0f * static_cast<float>(step)));
			editor.Frames(1);
			CHECK(after.TakeSawMouseClaimed());
			CHECK(after.TakeSawKeysClaimed());
			CHECK(after.TakeGizmoDisabled());
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK_FALSE(rig.GetPanel().GetTools()[1]->IsActive());
		after.TakeSawMouseClaimed();
		after.TakeSawKeysClaimed();
		after.TakeGizmoDisabled();
		editor.Frames(1);
		CHECK_FALSE(after.TakeSawMouseClaimed());
		CHECK_FALSE(after.TakeSawKeysClaimed());
		CHECK_FALSE(after.TakeGizmoDisabled());
		tools.resize(registered);
	}

	TEST_CASE("A tool that claims a press keeps it from the pick, the gizmo and the camera")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		editor.Context().GetViewport().GetSettings().ShowGameUI = true;
		// A panel of the game's UI under the gizmo, which a click there picks (without a GPU).
		const nlohmann::json canvas = editor.Run("ui.create", { { "type", "canvas" } });
		const nlohmann::json panel = editor.Run("ui.create", { { "type", "panel" }, { "parent", canvas["entity"] }, { "size", { 800, 600 } } });
		const UUID panelID = *UUIDFromJson(panel["entity"]);
		const nlohmann::json target = UUIDToJson(rig.GetEntityID());
		rig.SetView(0.0f, 0.0f);
		rig.SetOperation(GizmoOperation::Rotate);
		rig.Select(target);
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.GetScreenCenter();
		const float ringRadius = glm::length(geometry.ToScreen(GetFrontHalf(geometry, 0)[0]) - center);
		const glm::vec2 onRing = geometry.ToScreen(GetFrontHalf(geometry, 0)[16]);
		const glm::vec2 inside = center + glm::vec2(0.35f, -0.35f) * ringRadius;

		std::vector<std::string> log;
		std::vector<Scope<ViewportTool>>& tools = rig.GetPanel().GetTools();
		const size_t registered = tools.size();
		tools.insert(tools.begin(), CreateScope<RecordingTool>("Claimer", log, true));
		const std::vector<std::string> history = editor.Context().GetUndoStack().GetHistory();
		const EditorCamera& camera = editor.Context().GetViewport().GetCamera();
		const auto drag = [&](const glm::vec2& from, ImGuiMouseButton button)
		{
			editor.Harness.MoveMouse(ImVec2(from.x, from.y));
			editor.Frames(1);
			editor.Harness.SetMouseButton(button, true);
			editor.Frames(1);
			for (int step = 1; step <= 3; step++)
			{
				editor.Harness.MoveMouse(ImVec2(from.x + 12.0f * static_cast<float>(step), from.y + 8.0f * static_cast<float>(step)));
				editor.Frames(1);
			}
		};

		// A press and a drag on the gizmo's ring: the tool's, so the gizmo never drags.
		drag(onRing, ImGuiMouseButton_Left);
		CHECK_FALSE(ImGuizmo::IsUsingAny());
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(GetTurn(rig.GetPose().Rotation).Degrees < 0.01f);
		CHECK(editor.Context().GetUndoStack().GetHistory() == history);
		CHECK(rig.GetSelected() == rig.GetEntityID());

		// A click on the panel behind the gizmo: the tool's, so nothing is picked.
		editor.Harness.MoveMouse(ImVec2(inside.x, inside.y));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(rig.GetSelected() == rig.GetEntityID());

		// An Alt+left drag (orbit) moves no camera.
		rig.Select(target);
		const float yaw = camera.GetYaw();
		editor.Harness.SetKey(ImGuiMod_Alt, true);
		drag(inside, ImGuiMouseButton_Left);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Harness.SetKey(ImGuiMod_Alt, false);
		editor.Frames(2);
		CHECK(camera.GetYaw() == yaw);

		// Without the tool the same click picks the panel, and the same press on the ring turns the entity.
		tools.erase(tools.begin());
		REQUIRE(tools.size() == registered);
		editor.Harness.MoveMouse(ImVec2(inside.x, inside.y));
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(rig.GetSelected() == panelID);
		rig.Select(target);
		editor.Harness.SetKey(ImGuiMod_Alt, true);
		drag(inside, ImGuiMouseButton_Left);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Harness.SetKey(ImGuiMod_Alt, false);
		editor.Frames(2);
		CHECK(camera.GetYaw() != yaw);
		rig.SetView(0.0f, 0.0f);
		drag(onRing, ImGuiMouseButton_Left);
		CHECK(ImGuizmo::IsUsingAny());
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(GetTurn(rig.GetPose().Rotation).Degrees > 1.0f);
	}

	TEST_CASE("Two views in one window: a drag belongs to the view it started in, hover is per view, and a disabled view takes nothing")
	{
		EditorRig editorRig;
		TwoViewRig rig(editorRig);
		EditorContext& context = editorRig.GetEditor().Context();
		rig.SetOperation(GizmoOperation::Rotate);
		rig.ResetEntity();
		const size_t steps = context.GetUndoStack().GetHistory().size();
		rig.TakeDragged();

		// The mouse on B's Z ring: B's handle is under it, A's is not.
		const GizmoGeometry geometryB = rig.GetGeometry();
		const glm::vec2 onB = geometryB.ToScreen(GetFrontHalf(geometryB, 0)[24]);
		rig.GetHarness().MoveMouse(ImVec2(onB.x, onB.y));
		rig.Frames(2);
		CHECK(rig.IsOverB());
		CHECK_FALSE(rig.IsOverA());
		// And on A's: A's handle is under it, B's is not (ImGuizmo's own flag stays on for the rest of the frame).
		const GizmoGeometry geometryA = rig.GetGeometryA();
		const glm::vec2 onA = geometryA.ToScreen(GetFrontHalf(geometryA, 0)[24]);
		rig.GetHarness().MoveMouse(ImVec2(onA.x, onA.y));
		rig.Frames(2);
		CHECK(rig.IsOverA());
		CHECK_FALSE(rig.IsOverB());

		// A drag there turns the entity about Z in B alone: A's gizmo never drags, and the drag is one undo step.
		CheckDial(rig, onB, GetLoopAxis(0), "B's Z ring");
		const auto [draggedA, draggedB] = rig.TakeDragged();
		CHECK(draggedB);
		CHECK_FALSE(draggedA);
		CHECK(context.GetUndoStack().GetHistory().size() == steps + 1);
		// So it does with A disabled meanwhile, as the panel disables every view but the one under the mouse: A's disabling
		// under its own ID leaves B's drag alone.
		rig.SetEnabled(false, true);
		CheckDial(rig, onB, GetLoopAxis(0), "B's Z ring with A disabled");
		const auto [disabledDraggedA, enabledDraggedB] = rig.TakeDragged();
		CHECK(enabledDraggedB);
		CHECK_FALSE(disabledDraggedA);
		CHECK(context.GetUndoStack().GetHistory().size() == steps + 2);
		rig.SetEnabled(true, true);

		// A narrow view A whose rings reach into B: ImGuizmo hit-tests them there too (it clips only their drawing), so a press
		// on A's ring inside B's rectangle takes nothing while A is disabled, as the panel disables every view but the one under
		// the mouse.
		rig.SetAreas(120.0f);
		const GizmoGeometry narrowA = rig.GetGeometryA();
		// Each gizmo's drawing stays inside its own view: none of A's rings reaches into B on screen.
		CHECK(rig.GetDrawnClipA().x >= -0.5f);
		CHECK(rig.GetDrawnClipA().z <= rig.GetAreaB().Min.x + 0.5f);
		CHECK(rig.GetDrawnClipA().z > rig.GetDrawnClipA().x);
		CHECK(rig.GetDrawnClipB().x >= rig.GetAreaB().Min.x - 0.5f);
		CHECK(rig.GetDrawnClipB().z > rig.GetDrawnClipB().x);
		std::optional<glm::vec2> insideB;
		for (int loop = 0; loop < 3; loop++)
		{
			for (const glm::vec2& point : GetDrawnRing(narrowA, loop))
			{
				if (point.x > rig.GetAreaB().Min.x + 8.0f && (!insideB || point.x > insideB->x))
					insideB = point;
			}
		}
		REQUIRE(insideB);
		const std::vector<glm::vec2> path = { *insideB + glm::vec2(0.0f, 20.0f), *insideB + glm::vec2(0.0f, 40.0f) };
		rig.SetEnabled(false, true);
		rig.TakeDragged();
		rig.Drag(*insideB, path);
		CHECK_FALSE(rig.TakeDragged().first);
		CHECK(GetTurn(rig.GetPose().Rotation).Degrees < 0.01f);
		// Enabled, A takes the same press: the press does reach A's ring there.
		rig.SetEnabled(true, true);
		rig.Drag(*insideB, path);
		CHECK(rig.TakeDragged().first);
		CHECK(GetTurn(rig.GetPose().Rotation).Degrees > 1.0f);
		rig.ResetEntity();
	}

	TEST_CASE("A gizmo behind the camera draws nothing and leaves the clip rectangle as it found it, so what the window draws next is not clipped to the view")
	{
		ImGuiHarness harness;
		ImGuizmo::Enable(false);
		ImGuizmo::Enable(true);
		ImGuizmo::GetStyle() = ImGuizmo::Style();
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		EditorCamera camera;
		camera.SetTarget(glm::vec3(0.0f));
		camera.SetOrientation(45.0f, -30.0f);
		const auto sceneCamera = camera.GetSceneCamera(display.x * 0.5f / display.y);
		// In front of the camera (drawn), and as far behind it (not drawn: Manipulate returns early). The editor's projections
		// are reversed-Z, whose depth is positive behind the camera as well: only w tells the sides apart.
		for (const glm::vec3& position : { glm::vec3(0.0f), camera.GetPosition() - camera.GetForward() * camera.GetDistance() })
		{
			const bool behind = position != glm::vec3(0.0f);
			INFO("gizmo at (", position.x, ", ", position.y, ", ", position.z, ")");
			glm::mat4 model = glm::translate(glm::mat4(1.0f), position);
			int depthBefore = -1;
			int depthAfter = -2;
			ImVec4 clipBefore;
			ImVec4 clipAfter;
			int drawn = -1;
			harness.Frame([&]()
			{
				ImGuizmo::BeginFrame();
				ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
				ImGui::SetNextWindowSize(display);
				ImGui::Begin("BehindCamera", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
				ImDrawList* drawList = ImGui::GetWindowDrawList();
				depthBefore = drawList->_ClipRectStack.Size;
				clipBefore = drawList->_CmdHeader.ClipRect;
				ImGuizmo::SetOrthographic(false);
				ImGuizmo::SetDrawlist(drawList);
				// The left half of the window, as a view of a Scene panel split in two.
				ImGuizmo::SetRect(0.0f, 0.0f, display.x * 0.5f, display.y);
				const int indices = drawList->IdxBuffer.Size;
				ImGuizmo::Manipulate(&sceneCamera.View[0][0], &sceneCamera.Projection[0][0], ImGuizmo::ROTATE, ImGuizmo::WORLD, &model[0][0]);
				drawn = drawList->IdxBuffer.Size - indices;
				depthAfter = drawList->_ClipRectStack.Size;
				clipAfter = drawList->_CmdHeader.ClipRect;
				ImGui::End();
			});
			CHECK((drawn == 0) == behind);
			CHECK(depthAfter == depthBefore);
			CHECK(clipAfter.x == clipBefore.x);
			CHECK(clipAfter.y == clipBefore.y);
			CHECK(clipAfter.z == clipBefore.z);
			CHECK(clipAfter.w == clipBefore.w);
		}
	}

	TEST_CASE("The gizmo sits at the selection's pivot and turns the selection around it, or each entity around its own origin")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		rig.SetView(0.0f, 0.0f);
		const glm::vec3 center = rig.GetCenter();
		const auto create = [&editor](const char* name, const glm::vec3& position)
		{
			return editor.Run("entity.create", { { "name", name },
				{ "components", { { "Transform", { { "Translation", { position.x, position.y, position.z } } } } } } })["id"];
		};
		const nlohmann::json left = create("Left", center - glm::vec3(4.0f, 0.0f, 0.0f));
		const nlohmann::json right = create("Right", center + glm::vec3(4.0f, 0.0f, 0.0f));
		// Right is the primary entity: the gizmo was on it before pivots; the median of the three is the rig's center.
		editor.Run("selection.set", { { "entities", { UUIDToJson(rig.GetEntityID()), left, right } } });
		REQUIRE(editor.Context().GetPrimarySelection().GetUUID() == *UUIDFromJson(right));
		CHECK(editor.Context().GetViewport().GetToolSettings().Pivot == TransformPivot::Median);
		rig.SetOperation(GizmoOperation::Rotate);
		editor.Frames(2);
		const auto position = [&editor](const nlohmann::json& id)
		{
			const Entity entity = editor.Context().GetActiveScene()->GetEntityByUUID(*UUIDFromJson(id));
			return glm::vec3(editor.Context().GetActiveScene()->GetWorldTransform(entity)[3]);
		};

		// Dials the ring facing the viewer 40 degrees around the rig's center, where the gizmo must be.
		const auto dial = [&rig]()
		{
			const GizmoGeometry geometry = rig.GetGeometry();
			const glm::vec2 screenCenter = geometry.GetScreenCenter();
			const glm::vec2 grab = geometry.ToScreen(GetFrontHalf(geometry, 0)[16]);
			const float radius = glm::length(grab - screenCenter);
			const float start = AngleAround(grab, screenCenter);
			std::vector<glm::vec2> path;
			for (int step = 1; step <= 8; step++)
			{
				const float angle = start + glm::radians(40.0f) * static_cast<float>(step) / 8.0f;
				path.push_back(screenCenter + radius * glm::vec2(std::cos(angle), -std::sin(angle)));
			}
			return rig.Drag(grab, path);
		};
		const size_t steps = editor.Context().GetUndoStack().GetHistory().size();
		REQUIRE(dial());
		const glm::quat turn = rig.GetPose().Rotation;
		CHECK(GetTurn(turn).Degrees > 30.0f);
		CHECK(Math::IsNearlyEqual(position(UUIDToJson(rig.GetEntityID())), center, 1e-3f));
		CHECK(Math::IsNearlyEqual(position(left), center + turn * glm::vec3(-4.0f, 0.0f, 0.0f), 1e-3f));
		CHECK(Math::IsNearlyEqual(position(right), center + turn * glm::vec3(4.0f, 0.0f, 0.0f), 1e-3f));
		CHECK(editor.Context().GetUndoStack().GetHistory().size() == steps + 1);
		REQUIRE(editor.Context().Undo());
		editor.Frames(2);
		CHECK(Math::IsNearlyEqual(position(right), center + glm::vec3(4.0f, 0.0f, 0.0f), 1e-5f));

		// Individual origins: the gizmo stays at the median, and everything turns where it is.
		editor.Run("viewport.setSettings", { { "pivot", "IndividualOrigins" } });
		editor.Frames(2);
		REQUIRE(dial());
		CHECK(GetTurn(rig.GetPose().Rotation).Degrees > 30.0f);
		CHECK(Math::IsNearlyEqual(position(left), center - glm::vec3(4.0f, 0.0f, 0.0f), 1e-4f));
		CHECK(Math::IsNearlyEqual(position(right), center + glm::vec3(4.0f, 0.0f, 0.0f), 1e-4f));
		const Entity rightEntity = editor.Context().GetActiveScene()->GetEntityByUUID(*UUIDFromJson(right));
		CHECK(Math::IsNearlyEqual(rightEntity.GetComponent<TransformComponent>().Rotation, rig.GetPose().Rotation, 1e-4f));
	}

	TEST_CASE("A snapped gizmo move shows its step next to the gizmo, and on the grid ends on it along the dragged axis")
	{
		EditorRig rig;
		HarnessEditor& editor = rig.GetEditor();
		rig.SetView(0.0f, 0.0f);
		ViewportToolSettings& tools = editor.Context().GetViewport().GetToolSettings();
		tools.Snap = true;
		tools.SnapTo = { SnapTarget::Grid };
		tools.TranslateSnap = 0.5f;
		rig.SetOperation(GizmoOperation::Translate);
		// Off the grid along every axis, so that a snapped axis shows.
		Entity entity = rig.GetEntity();
		const glm::vec3 start = rig.GetCenter() + glm::vec3(0.0f, 0.13f, 0.0f);
		entity.GetComponent<TransformComponent>().Translation = start;
		entity.MarkModified<TransformComponent>();
		editor.Frames(2);

		// The X axis, from 60% of its length outward, 40 pixels.
		const GizmoGeometry geometry = rig.GetGeometry();
		const glm::vec2 center = geometry.ToScreen(start);
		glm::vec3 axis(1.0f, 0.0f, 0.0f);
		if (glm::length(geometry.ToScreen(start - axis * geometry.ScreenFactor) - center) > glm::length(geometry.ToScreen(start + axis * geometry.ScreenFactor) - center))
			axis = -axis;
		const glm::vec2 tip = geometry.ToScreen(start + axis * geometry.ScreenFactor);
		const glm::vec2 grab = center + (tip - center) * 0.6f;
		const glm::vec2 direction = glm::normalize(tip - center);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.GizmoSnap").has_value());
		editor.Harness.MoveMouse(ImVec2(grab.x, grab.y));
		editor.Frames(3);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		REQUIRE(ImGuizmo::IsUsingAny());
		for (int step = 1; step <= 4; step++)
		{
			const glm::vec2 point = grab + direction * (10.0f * static_cast<float>(step));
			editor.Harness.MoveMouse(ImVec2(point.x, point.y));
			editor.Frames(1);
		}
		const std::optional<UI::ItemProbe::Item> label = UI::ItemProbe::Find("Viewport.GizmoSnap");
		REQUIRE(label.has_value());
		CHECK(label->Text == "Snap: Grid 0.5 m");
		const glm::vec3 moved = entity.GetComponent<TransformComponent>().Translation;
		CHECK(std::abs(moved.x / 0.5f - std::round(moved.x / 0.5f)) < 1e-4f);
		CHECK(moved.x != start.x);
		CHECK(moved.y == start.y); // Not dragged along: off the grid as it was
		CHECK(moved.z == start.z);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.GizmoSnap").has_value());
		CHECK(entity.GetComponent<TransformComponent>().Translation == moved);
	}
}
