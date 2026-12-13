#pragma once

#include "Editor/SceneQuery.h"
#include "Editor/TransformSnap.h"

#include <Strata/Core/UUID.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Components.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;

	// What the Scene view's transform tool does: the gizmo's operation, the Resize tool's face handles
	// (Panels/ViewportResizeTool) or the Measure tool's rulers (Panels/ViewportMeasureTool), which show instead of a gizmo.
	// Drags (TransformDrag) only translate, rotate or scale.
	enum class GizmoOperation : uint8_t
	{
		None = 0,
		Translate,
		Rotate,
		Scale,
		Resize,
		Measure
	};

	// The axes the gizmo shows: the entity's own (local) or the world's. Scaling always uses the entity's axes.
	enum class GizmoSpace : uint8_t
	{
		Local = 0,
		World
	};

	// What the selection turns and scales around (Blender's Transform Pivot Point): the mean of the moved entities' origins,
	// the center of the box around them, the primary (active) entity's origin, each entity's own origin (which also keeps
	// their positions when scaling), or the Scene view's 3D cursor (EditorContext::GetSceneCursor) while it shows (the median
	// while it is hidden: nothing would show where the selection turns). Moves are measured and snapped from the selection
	// whatever the pivot (TransformDrag::GetMoveBase). The moved entities are the selected ones without a selected ancestor.
	enum class TransformPivot : uint8_t
	{
		Median = 0,
		BoundingBoxCenter,
		ActiveElement,
		IndividualOrigins,
		Cursor
	};

	const char* GizmoOperationToString(GizmoOperation operation);
	std::optional<GizmoOperation> GizmoOperationFromString(std::string_view name);
	const char* GizmoSpaceToString(GizmoSpace space);
	std::optional<GizmoSpace> GizmoSpaceFromString(std::string_view name);
	// "Median", "BoundingBoxCenter", "ActiveElement", "IndividualOrigins", "Cursor".
	const char* TransformPivotToString(TransformPivot pivot);
	std::optional<TransformPivot> TransformPivotFromString(std::string_view name);

	namespace TransformEdit
	{

		// The local transform that places an entity at `world` under a parent whose world transform is `parentWorld`
		// (identity for top-level entities). Exact when the combination has no shear (parents with uniform scale, or
		// scale along the child's axes); otherwise the nearest translation, rotation and scale. Nullopt when the parent
		// cannot be inverted (zero scale) or the result is degenerate or not finite.
		std::optional<TransformComponent> WorldToLocal(const glm::mat4& parentWorld, const glm::mat4& world);

		// The entities a transform of the context's selection moves: the selected entities of the active scene without a
		// selected ancestor (descendants follow their parents), in selection order.
		std::vector<Entity> GetMovedEntities(const EditorContext& context);
		// Where the selection turns and scales around for `pivot` (IndividualOrigins: the median, where the gizmo is drawn);
		// nullopt without a selection in the active scene.
		std::optional<glm::vec3> ComputePivot(const EditorContext& context, TransformPivot pivot);

		// Below this fraction of the coordinate (at least of 1), an offset is no move along the axis for grid snapping.
		constexpr float c_GridMoveEpsilon = 1e-5f;
		// Absolute grid snapping: the offset that puts `start + offset` on the nearest multiple of `step` along each axis the
		// offset moves along (an axis it does not move along, c_GridMoveEpsilon, keeps its start, off the grid or not). `step`
		// 0 or less: the offset unchanged.
		float SnapOffsetToGrid(float start, float offset, float step);
		glm::vec3 SnapOffsetToGrid(const glm::vec3& start, const glm::vec3& offset, float step);

	}

	// The pivot of the context's selection while nothing drags it (where the gizmo is drawn), computed again only when the
	// selection, the scene's transforms, the scene or the pivot setting changed: never per frame for a still selection (the
	// 3D cursor's point is read as it is, without walking the selection).
	class PivotCache
	{
	public:
		std::optional<glm::vec3> Get(const EditorContext& context, TransformPivot pivot);
	private:
		std::optional<glm::vec3> m_Point;
		const Scene* m_Scene = nullptr;
		uint64_t m_SelectionVersion = 0;
		uint64_t m_TransformsVersion = 0;
		TransformPivot m_Pivot = TransformPivot::Median;
		bool m_Valid = false;
	};

	// A change a TransformDrag applies to what it drags, relative to where the drag started: a world offset, a world rotation
	// around the drag's pivot, and a scale factor along each entity's own axes, which also moves the entities' positions away
	// from the pivot (not for TransformPivot::IndividualOrigins) along the axes of ScaleFrame (a world rotation: the world's
	// axes, or the primary entity's). With ScaleAlongFrame, the factors are along ScaleFrame's axes for the entities too: each
	// entity's own axis scales by how much that scaling stretches it (Blender's S X in the Global orientation stretches a
	// turned wall along world X, whichever of its own axes lies there; exact where the axes line up, without shear between).
	// Identity: no change.
	struct TransformDelta
	{
		glm::vec3 Translation = glm::vec3(0.0f);
		glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		glm::vec3 Scale = glm::vec3(1.0f);
		glm::quat ScaleFrame = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		bool ScaleAlongFrame = false;

		bool IsIdentity() const { return Translation == glm::vec3(0.0f) && Rotation == glm::quat(1.0f, 0.0f, 0.0f, 0.0f) && Scale == glm::vec3(1.0f); }
		// The same change: both identity, or the same values.
		bool IsSameChange(const TransformDelta& other) const
		{
			if (IsIdentity() && other.IsIdentity())
				return true;
			return Translation == other.Translation && Rotation == other.Rotation && Scale == other.Scale && ScaleFrame == other.ScaleFrame
				&& ScaleAlongFrame == other.ScaleAlongFrame;
		}
	};

	// One drag of the viewport's transform gizmo. The gizmo sits at the pivot with the primary selected entity's axes; the
	// drag moves the selected entities that have no selected ancestor (descendants follow their parents): translation moves
	// them by the gizmo's offset, rotation turns them around the pivot (each around its own origin for IndividualOrigins) and
	// scaling multiplies their scale by the gizmo's factor along their own axes and moves their positions from the pivot.
	// The pivot is computed once, at the start. Values are computed from the state at the start of the drag, so they never
	// drift.
	// Writes notify systems (physics follows); in edit mode the whole drag becomes one undo step, while playing it
	// changes the running scene without undo. Main thread only.
	class TransformDrag
	{
	public:
		// Starts dragging the selection of the active scene around `pivot`, or around `point` when given (a point of the
		// world, such as a 3D cursor; IndividualOrigins still turns each entity around its own origin); nullopt without a
		// primary selection or for GizmoOperation::None.
		static std::optional<TransformDrag> Begin(EditorContext& context, GizmoOperation operation, TransformPivot pivot = TransformPivot::ActiveElement,
			const std::optional<glm::vec3>& point = std::nullopt);

		// World transform of the primary entity when the drag started.
		const glm::mat4& GetStartTransform() const { return m_PrimaryStart; }
		// The gizmo's matrix when the drag started: the primary entity's, moved to the pivot. Update takes its changes.
		const glm::mat4& GetGizmoStart() const { return m_GizmoStart; }
		TransformPivot GetPivot() const { return m_Pivot; }
		GizmoOperation GetOperation() const { return m_Operation; }
		// The entities the drag writes (top-level selected entities).
		std::vector<UUID> GetEntities() const;
		// Whether the context's primary selection is still the entity the drag started on. Another selection (a click, or
		// automation) ends the drag: the gizmo now sits on another entity.
		bool IsForSelection(const EditorContext& context) const;

		// Applies the gizmo's world transform (GetGizmoStart, moved, turned or scaled), a move rounded to the grid while
		// SetGridStep set one (GetMoveBase on the grid). Fails (changing nothing) when the active scene was replaced since
		// Begin (play mode started or stopped), the primary selection changed, the primary entity is gone or the matrix is
		// degenerate. Entities deleted meanwhile are skipped.
		bool Update(EditorContext& context, const glm::mat4& primaryWorld, std::string* outError = nullptr);
		// Absolute grid snapping of moves (0: none): Update puts the move base (GetMoveBase) on multiples of `step` along the
		// axes it moved along (the others keep their start), instead of moving it by multiples of a step.
		void SetGridStep(float step) { m_GridStep = step; }
		// Element snapping of moves: while a target is set, Update puts the snap base on it (TransformDrag::ResolveSnap) instead
		// of following the gizmo, kept to the axes of `frame` (the world's or the primary entity's rotation) that the dragged
		// handle moves along: `axes` holds their bits (1 << 0 for X, 1 << 1 for Y, 1 << 2 for Z), one for an arrow, two for a
		// plane handle, all three (or none) for the center, a free move. The handle decides, never the offset: an arrow brought
		// back to its start (no offset) still keeps to its axis. nullopt: the gizmo's move again.
		void SetSnapTarget(const std::optional<SnapHit>& hit, SnapBase base = SnapBase::Closest, bool align = false,
			const glm::quat& frame = glm::quat(1.0f, 0.0f, 0.0f, 0.0f), uint32_t axes = c_AllSnapAxes);
		static constexpr uint32_t c_AllSnapAxes = 0b111;
		// The element target of the request near its point, never on what the drag moves (TransformSnap::FindTarget). The
		// first call reads the moved selection's snap points (SnapSources::Measure), once per drag. A request like the last
		// one (the same point, radius, targets, camera, filter and cursor) in the same state of the scene (SceneQueryState:
		// transforms, hierarchy, visibility, meshes and loads) answers from the last search: a move held still searches
		// nothing (GetSnapSearchCount counts the searches).
		std::optional<SnapHit> FindSnapTarget(Scene& scene, const SnapRequest& request);
		uint64_t GetSnapSearchCount() const { return m_SnapSearches; }
		// The move that lands the base on the target from a free offset, kept to the constraint (SnapSources::Resolve around
		// the drag's center and move base).
		SnapMove ResolveSnap(const Scene& scene, const SnapHit& hit, const glm::vec3& freeOffset, const SnapConstraint& constraint, SnapBase base,
			bool align);
		// The point of the selection the last snapped Update landed on its target, where it was when the drag started.
		const glm::vec3& GetSnapSource() const { return m_SnapSource; }
		// The change applied last (identity before the first).
		const TransformDelta& GetLastDelta() const { return m_LastDelta; }
		// Applies a change relative to the start (the modal transform's typed and mouse-driven values): the entities move by
		// the offset, turn around the drag's center and scale along their own axes. An identity delta puts them back exactly.
		// Fails where Update does, also on a delta that is not finite.
		bool Apply(EditorContext& context, const TransformDelta& delta, std::string* outError = nullptr);
		// Whether Apply could write now (the scene, the primary entity and the selection are the drag's): false with the reason
		// where Apply would fail whatever the delta.
		bool CanApply(const EditorContext& context, std::string* outError = nullptr) const;
		// Whether Apply of `delta` would succeed, writing nothing: false with the reason where it would fail (an entity under a
		// parent of zero scale cannot move).
		bool CanApplyDelta(const EditorContext& context, const TransformDelta& delta, std::string* outError = nullptr) const;
		// Where rotations turn and scaling scales around: the pivot at the start.
		glm::vec3 GetCenter() const { return glm::vec3(m_GizmoStart[3]); }
		// What a move is measured and snapped from (Blender's snap base): the center, except around the 3D cursor, which only
		// turns and scales, where it is the moved entities' median. Grid snapping then puts the entities on the
		// grid, and the mouse moves them as much as it moves over them.
		const glm::vec3& GetMoveBase() const { return m_MoveBase; }
		// Ends the drag: the next edit starts a new undo step.
		void End(EditorContext& context);
		// Puts every dragged entity back exactly as it was when the drag started and ends the drag. The drag's undo step,
		// back at its start, changes nothing and is dropped, so the undo stack is as before the drag; when its merging was
		// ended during the drag (another step was recorded, or the scene was saved), the restore is a step of its own
		// instead, which undo reverts like any other. While playing, nothing is recorded. Fails (changing nothing, the drag
		// still ended) where Update would.
		bool Cancel(EditorContext& context, std::string* outError = nullptr);
	private:
		struct DraggedEntity
		{
			UUID ID;
			glm::mat4 StartWorld = glm::mat4(1.0f);
			TransformComponent StartLocal;
		};

		TransformDrag() = default;
		const SnapSources& GetSnapSources(const Scene& scene);
		// Every dragged entity's local transform after `delta` (entities deleted meanwhile left out), or false with the reason.
		bool ComputeResults(const Scene& scene, const TransformDelta& delta, std::vector<std::pair<Entity, TransformComponent>>& outResults,
			std::string* outError) const;
	private:
		std::weak_ptr<Scene> m_Scene;
		GizmoOperation m_Operation = GizmoOperation::Translate;
		UUID m_Primary = UUID::Null();
		glm::mat4 m_PrimaryStart = glm::mat4(1.0f);
		glm::mat4 m_GizmoStart = glm::mat4(1.0f);
		glm::vec3 m_MoveBase = glm::vec3(0.0f);
		TransformPivot m_Pivot = TransformPivot::ActiveElement;
		float m_GridStep = 0.0f;
		TransformDelta m_LastDelta;
		bool m_Applied = false; // Apply wrote m_LastDelta
		std::vector<DraggedEntity> m_Entities;
		std::optional<SnapSources> m_SnapSources; // Read on the first snap
		std::optional<SnapHit> m_SnapTarget;
		SnapBase m_SnapBase = SnapBase::Closest;
		bool m_SnapAlign = false;
		glm::quat m_SnapFrame = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		uint32_t m_SnapAxes = c_AllSnapAxes;
		glm::vec3 m_SnapSource = glm::vec3(0.0f);
		// The last search (FindSnapTarget), what it was asked and in which state of the scene.
		struct SnapSearch
		{
			SnapRequest Request;
			glm::mat4 View = glm::mat4(1.0f);
			glm::mat4 Projection = glm::mat4(1.0f);
			SceneQueryState State;
			std::optional<SnapHit> Hit;
		};
		std::optional<SnapSearch> m_LastSnapSearch;
		uint64_t m_SnapSearches = 0;
		std::string m_MergeKey;
		std::string m_Name;
	};

}
