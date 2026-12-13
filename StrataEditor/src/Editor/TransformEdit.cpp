#include "Editor/TransformEdit.h"

#include "Editor/EditorContext.h"
#include "Editor/SceneEdit.h"

#include <Strata/Core/Log.h>
#include <Strata/Math/Math.h>
#include <Strata/Renderer/SceneRenderer.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		bool IsFinite(const glm::mat4& matrix)
		{
			for (int column = 0; column < 4; column++)
			{
				for (int row = 0; row < 4; row++)
				{
					if (!std::isfinite(matrix[column][row]))
						return false;
				}
			}
			return true;
		}

		bool IsFinite(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool IsFinite(const glm::quat& value)
		{
			return std::isfinite(value.w) && std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		const char* GetActionName(GizmoOperation operation, size_t count)
		{
			const bool plural = count > 1;
			switch (operation)
			{
				case GizmoOperation::Translate: return plural ? "Move Entities" : "Move Entity";
				case GizmoOperation::Rotate:    return plural ? "Rotate Entities" : "Rotate Entity";
				case GizmoOperation::Scale:     return plural ? "Scale Entities" : "Scale Entity";
				case GizmoOperation::None:
				case GizmoOperation::Resize:
				case GizmoOperation::Measure:   break;
			}
			return "Transform Entity";
		}

	}

	const char* GizmoOperationToString(GizmoOperation operation)
	{
		switch (operation)
		{
			case GizmoOperation::None:      return "None";
			case GizmoOperation::Translate: return "Translate";
			case GizmoOperation::Rotate:    return "Rotate";
			case GizmoOperation::Scale:     return "Scale";
			case GizmoOperation::Resize:    return "Resize";
			case GizmoOperation::Measure:   return "Measure";
		}
		return "None";
	}

	std::optional<GizmoOperation> GizmoOperationFromString(std::string_view name)
	{
		for (GizmoOperation operation : { GizmoOperation::None, GizmoOperation::Translate, GizmoOperation::Rotate, GizmoOperation::Scale, GizmoOperation::Resize,
				 GizmoOperation::Measure })
		{
			if (name == GizmoOperationToString(operation))
				return operation;
		}
		return std::nullopt;
	}

	const char* GizmoSpaceToString(GizmoSpace space)
	{
		return space == GizmoSpace::World ? "World" : "Local";
	}

	std::optional<GizmoSpace> GizmoSpaceFromString(std::string_view name)
	{
		if (name == "Local")
			return GizmoSpace::Local;
		if (name == "World")
			return GizmoSpace::World;
		return std::nullopt;
	}

	const char* TransformPivotToString(TransformPivot pivot)
	{
		switch (pivot)
		{
			case TransformPivot::Median:            return "Median";
			case TransformPivot::BoundingBoxCenter: return "BoundingBoxCenter";
			case TransformPivot::ActiveElement:     return "ActiveElement";
			case TransformPivot::IndividualOrigins: return "IndividualOrigins";
			case TransformPivot::Cursor:            return "Cursor";
		}
		return "Median";
	}

	std::optional<TransformPivot> TransformPivotFromString(std::string_view name)
	{
		for (TransformPivot pivot : { TransformPivot::Median, TransformPivot::BoundingBoxCenter, TransformPivot::ActiveElement, TransformPivot::IndividualOrigins,
					TransformPivot::Cursor })
		{
			if (name == TransformPivotToString(pivot))
				return pivot;
		}
		return std::nullopt;
	}

	namespace TransformEdit
	{

		std::optional<TransformComponent> WorldToLocal(const glm::mat4& parentWorld, const glm::mat4& world)
		{
			if (!IsFinite(parentWorld) || !IsFinite(world))
				return std::nullopt;
			if (!(std::abs(glm::determinant(parentWorld)) > Scene::c_MinInvertibleDeterminant))
				return std::nullopt;
			TransformComponent local;
			if (!local.SetTransform(glm::inverse(parentWorld) * world))
				return std::nullopt;
			return local;
		}

		std::vector<Entity> GetMovedEntities(const EditorContext& context)
		{
			std::vector<Entity> moved;
			const Ref<Scene>& scene = context.GetActiveScene();
			if (!scene)
				return moved;
			std::vector<Entity> selected;
			std::unordered_set<entt::entity> selectedHandles;
			selected.reserve(context.GetSelection().size());
			selectedHandles.reserve(context.GetSelection().size());
			for (UUID id : context.GetSelection())
			{
				if (Entity entity = scene->GetEntityByUUID(id))
				{
					selected.push_back(entity);
					selectedHandles.insert(entity.GetHandle());
				}
			}
			// Descendants of moved entities move with them; writing them too would apply the change twice. One walk up each
			// entity's ancestors: linear in the selection (Select All selects whole scenes).
			for (Entity entity : selected)
			{
				bool hasSelectedAncestor = false;
				for (Entity parent = entity.GetParent(); parent && !hasSelectedAncestor; parent = parent.GetParent())
					hasSelectedAncestor = selectedHandles.contains(parent.GetHandle());
				if (!hasSelectedAncestor)
					moved.push_back(entity);
			}
			return moved;
		}

		float SnapOffsetToGrid(float start, float offset, float step)
		{
			// Rounding noise of a move along other axes (a ray meeting a plane) is no move along this one.
			if (!(step > 0.0f) || std::abs(offset) <= c_GridMoveEpsilon * std::max(1.0f, std::abs(start)))
				return offset;
			return std::round((start + offset) / step) * step - start;
		}

		glm::vec3 SnapOffsetToGrid(const glm::vec3& start, const glm::vec3& offset, float step)
		{
			return glm::vec3(SnapOffsetToGrid(start.x, offset.x, step), SnapOffsetToGrid(start.y, offset.y, step), SnapOffsetToGrid(start.z, offset.z, step));
		}

		std::optional<glm::vec3> ComputePivot(const EditorContext& context, TransformPivot pivot)
		{
			const Ref<Scene>& scene = context.GetActiveScene();
			if (!scene)
				return std::nullopt;
			if (pivot == TransformPivot::ActiveElement || pivot == TransformPivot::Cursor)
			{
				const Entity primary = context.GetPrimarySelection();
				if (!primary)
					return std::nullopt;
				if (pivot == TransformPivot::Cursor && context.GetSceneCursor().Visible)
					return context.GetSceneCursor().Position;
				if (pivot == TransformPivot::ActiveElement)
					return glm::vec3(scene->GetWorldTransform(primary)[3]);
				// A hidden cursor: the median, below.
			}
			const std::vector<Entity> moved = GetMovedEntities(context);
			if (moved.empty())
				return std::nullopt;
			glm::vec3 sum(0.0f);
			glm::vec3 low(std::numeric_limits<float>::max());
			glm::vec3 high(std::numeric_limits<float>::lowest());
			for (Entity entity : moved)
			{
				const glm::vec3 origin(scene->GetWorldTransform(entity)[3]);
				sum += origin;
				low = glm::min(low, origin);
				high = glm::max(high, origin);
			}
			if (pivot == TransformPivot::BoundingBoxCenter)
				return (low + high) * 0.5f;
			return sum / static_cast<float>(moved.size());
		}

	}

	////////////////////////////////////////////////////////////////////////////////
	// PivotCache
	////////////////////////////////////////////////////////////////////////////////

	std::optional<glm::vec3> PivotCache::Get(const EditorContext& context, TransformPivot pivot)
	{
		// The cursor moves without a transform change: read as it is (no walk of the selection).
		if (pivot == TransformPivot::Cursor)
			return TransformEdit::ComputePivot(context, pivot);
		const Scene* scene = context.GetActiveScene().get();
		const uint64_t transforms = scene ? scene->GetTransformsVersion() : 0;
		if (m_Valid && m_Scene == scene && m_SelectionVersion == context.GetSelectionVersion() && m_TransformsVersion == transforms && m_Pivot == pivot)
			return m_Point;
		m_Valid = true;
		m_Scene = scene;
		m_SelectionVersion = context.GetSelectionVersion();
		m_TransformsVersion = transforms;
		m_Pivot = pivot;
		m_Point = TransformEdit::ComputePivot(context, pivot);
		return m_Point;
	}

	////////////////////////////////////////////////////////////////////////////////
	// TransformDrag
	////////////////////////////////////////////////////////////////////////////////

	std::optional<TransformDrag> TransformDrag::Begin(EditorContext& context, GizmoOperation operation, TransformPivot pivot,
		const std::optional<glm::vec3>& point)
	{
		// Resize and Measure are tools of their own (BoxResizeDrag, rulers), no transform drag.
		if (operation == GizmoOperation::None || operation == GizmoOperation::Resize || operation == GizmoOperation::Measure)
			return std::nullopt;
		const Ref<Scene>& scene = context.GetActiveScene();
		Entity primary = context.GetPrimarySelection();
		if (!primary)
			return std::nullopt;

		TransformDrag drag;
		drag.m_Scene = scene;
		drag.m_Operation = operation;
		drag.m_Pivot = pivot;
		drag.m_Primary = primary.GetUUID();
		drag.m_PrimaryStart = scene->GetWorldTransform(primary);
		for (Entity entity : TransformEdit::GetMovedEntities(context))
			drag.m_Entities.push_back({ entity.GetUUID(), scene->GetWorldTransform(entity), entity.GetComponent<TransformComponent>() });
		// Read once: the pivot stays where it was while the entities move.
		const glm::vec3 center = point ? *point : TransformEdit::ComputePivot(context, pivot).value_or(glm::vec3(drag.m_PrimaryStart[3]));
		drag.m_GizmoStart = drag.m_PrimaryStart;
		drag.m_GizmoStart[3] = glm::vec4(center, 1.0f);
		// The cursor is where things turn and scale, never where a move starts from.
		drag.m_MoveBase = pivot == TransformPivot::Cursor
			? TransformEdit::ComputePivot(context, TransformPivot::Median).value_or(glm::vec3(drag.m_PrimaryStart[3])) : center;

		drag.m_Name = GetActionName(operation, drag.m_Entities.size());
		// Unique per drag: consecutive drags of the same entities never merge into one undo step.
		drag.m_MergeKey = fmt::format("TransformDrag/{}", UUID().ToString());
		context.GetUndoStack().BreakMerge();
		if (context.IsPlaying())
		{
			ST_WARN("The scene is running ({}): moving entities changes the running copy and is discarded by play.stop",
				SceneStateToString(context.GetSceneState()));
		}
		return drag;
	}

	std::vector<UUID> TransformDrag::GetEntities() const
	{
		std::vector<UUID> ids;
		ids.reserve(m_Entities.size());
		for (const DraggedEntity& entity : m_Entities)
			ids.push_back(entity.ID);
		return ids;
	}

	bool TransformDrag::IsForSelection(const EditorContext& context) const
	{
		const Entity primary = context.GetPrimarySelection();
		return primary && primary.GetUUID() == m_Primary;
	}

	bool TransformDrag::Update(EditorContext& context, const glm::mat4& primaryWorld, std::string* outError)
	{
		// Back at the start, everything returns exactly to where it was (so a drag back to its start records no step).
		if (primaryWorld == m_GizmoStart && !m_SnapTarget)
			return Apply(context, TransformDelta(), outError);

		glm::vec3 startTranslation;
		glm::quat startRotation;
		glm::vec3 startScale;
		glm::vec3 translation;
		glm::quat rotation;
		glm::vec3 scale;
		if (!Math::DecomposeTransform(m_GizmoStart, startTranslation, startRotation, startScale) || !Math::DecomposeTransform(primaryWorld, translation, rotation, scale))
		{
			if (outError)
				*outError = "The gizmo transform is degenerate";
			return false;
		}
		// The gizmo's operation is the only change it makes: the others' small differences of the decomposition are dropped.
		TransformDelta delta;
		switch (m_Operation)
		{
			case GizmoOperation::Translate:
			{
				const glm::vec3 offset = translation - startTranslation;
				if (m_SnapTarget)
				{
					// The axes of the handle being dragged (an arrow's one, a plane handle's two; the center's three are a free
					// move): the snapped move keeps to them, wherever the mouse took the gizmo.
					SnapConstraint constraint;
					const glm::mat3 axes = glm::mat3_cast(m_SnapFrame);
					uint32_t count = 0;
					for (int axis = 0; axis < 3; axis++)
					{
						if ((m_SnapAxes & (1u << axis)) == 0)
							continue;
						if (count < 2)
							constraint.Axes[count] = axes[axis];
						count++;
					}
					constraint.Count = count <= 2 ? count : 0;
					const Ref<Scene> scene = m_Scene.lock();
					if (scene)
					{
						const SnapMove move = ResolveSnap(*scene, *m_SnapTarget, offset, constraint, m_SnapBase, m_SnapAlign);
						delta.Translation = move.Translation;
						delta.Rotation = move.Rotation;
						m_SnapSource = move.Source;
						break;
					}
				}
				delta.Translation = TransformEdit::SnapOffsetToGrid(m_MoveBase, offset, m_GridStep);
				break;
			}
			case GizmoOperation::Rotate:    delta.Rotation = rotation * glm::inverse(startRotation); break;
			case GizmoOperation::Scale:
				// The gizmo scales along the primary entity's axes: positions move away from the pivot along them too.
				delta.Scale = scale / startScale;
				delta.ScaleFrame = startRotation;
				break;
			case GizmoOperation::None:
			case GizmoOperation::Resize:
			case GizmoOperation::Measure:   break;
		}
		// A frame that changes nothing writes nothing (a snapped gizmo held on its target, ImGuizmo reporting the mouse again).
		if (m_Applied && delta.IsSameChange(m_LastDelta))
			return CanApply(context, outError);
		return Apply(context, delta, outError);
	}

	void TransformDrag::SetSnapTarget(const std::optional<SnapHit>& hit, SnapBase base, bool align, const glm::quat& frame, uint32_t axes)
	{
		m_SnapTarget = hit;
		m_SnapBase = base;
		m_SnapAlign = align;
		m_SnapFrame = glm::normalize(frame);
		m_SnapAxes = axes & c_AllSnapAxes;
	}

	const SnapSources& TransformDrag::GetSnapSources(const Scene& scene)
	{
		if (!m_SnapSources)
		{
			std::vector<Entity> moved;
			std::vector<glm::mat4> starts;
			moved.reserve(m_Entities.size());
			starts.reserve(m_Entities.size());
			for (const DraggedEntity& dragged : m_Entities)
			{
				if (Entity entity = scene.GetEntityByUUID(dragged.ID))
				{
					moved.push_back(entity);
					starts.push_back(dragged.StartWorld);
				}
			}
			// The first snap may come after the drag moved them: their points are taken back to where it started.
			m_SnapSources = SnapSources::Measure(scene, moved, m_Primary, starts);
		}
		return *m_SnapSources;
	}

	std::optional<SnapHit> TransformDrag::FindSnapTarget(Scene& scene, const SnapRequest& request)
	{
		const SnapSources& sources = GetSnapSources(scene);
		const glm::mat4 view = request.View.Camera ? request.View.Camera->View : glm::mat4(1.0f);
		const glm::mat4 projection = request.View.Camera ? request.View.Camera->Projection : glm::mat4(1.0f);
		// The same question about the same scene: the same answer, without walking the meshes again (G looks every frame).
		const SceneQueryState state = SceneQuery::GetState(scene);
		if (m_LastSnapSearch)
		{
			const SnapSearch& last = *m_LastSnapSearch;
			const SnapRequest& asked = last.Request;
			if (asked.Point == request.Point && asked.RadiusPixels == request.RadiusPixels && asked.Targets == request.Targets
				&& asked.Visibility == request.Visibility && asked.Cursor == request.Cursor && asked.Occlusion == request.Occlusion
				&& asked.View.ViewportSize == request.View.ViewportSize && (asked.View.Camera != nullptr) == (request.View.Camera != nullptr)
				&& last.View == view && last.Projection == projection && last.State == state)
			{
				return last.Hit;
			}
		}
		m_SnapSearches++;
		std::optional<SnapHit> hit = TransformSnap::FindTarget(scene, request, [&sources](Entity entity) { return sources.IsMoved(entity); });
		m_LastSnapSearch = SnapSearch { request, view, projection, state, hit };
		return hit;
	}

	SnapMove TransformDrag::ResolveSnap(const Scene& scene, const SnapHit& hit, const glm::vec3& freeOffset, const SnapConstraint& constraint, SnapBase base,
		bool align)
	{
		return GetSnapSources(scene).Resolve(hit, freeOffset, constraint, base, align, GetCenter(), m_MoveBase, m_Pivot == TransformPivot::IndividualOrigins);
	}

	bool TransformDrag::CanApply(const EditorContext& context, std::string* outError) const
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};

		// While a scene is being opened the edited scene is read-only (CommitEdit would undo the move).
		if (std::string error; !context.CheckSceneEditable(&error))
			return fail(std::move(error));
		const Ref<Scene>& scene = context.GetActiveScene();
		if (m_Scene.lock() != scene)
			return fail("The scene changed during the drag");
		if (!scene->GetEntityByUUID(m_Primary))
			return fail("The dragged entity no longer exists");
		// The gizmo's matrix belongs to the primary selection; applying it to the drag's entities would make them jump.
		if (!IsForSelection(context))
			return fail("The selection changed during the drag");
		return true;
	}

	bool TransformDrag::CanApplyDelta(const EditorContext& context, const TransformDelta& delta, std::string* outError) const
	{
		if (!CanApply(context, outError))
			return false;
		std::vector<std::pair<Entity, TransformComponent>> results;
		return ComputeResults(*context.GetActiveScene(), delta, results, outError);
	}

	bool TransformDrag::ComputeResults(const Scene& scene, const TransformDelta& delta, std::vector<std::pair<Entity, TransformComponent>>& results,
		std::string* outError) const
	{
		auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};

		if (!IsFinite(delta.Translation) || !IsFinite(delta.Scale) || !IsFinite(delta.Rotation) || !IsFinite(delta.ScaleFrame))
		{
			return fail("The transform change is not finite");
		}

		const bool turns = delta.Rotation != glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		const bool scales = delta.Scale != glm::vec3(1.0f);
		const bool moves = delta.Translation != glm::vec3(0.0f);
		const bool individual = m_Pivot == TransformPivot::IndividualOrigins;
		const glm::mat3 rotation = glm::mat3_cast(glm::normalize(delta.Rotation));
		// Positions scale along the frame's axes: F * S * F^-1.
		const glm::mat3 frame = glm::mat3_cast(glm::normalize(delta.ScaleFrame));
		glm::mat3 scaleMatrix(1.0f);
		scaleMatrix[0][0] = delta.Scale.x;
		scaleMatrix[1][1] = delta.Scale.y;
		scaleMatrix[2][2] = delta.Scale.z;
		const glm::mat3 positionScale = frame * scaleMatrix * glm::transpose(frame);

		// Computed for every entity before anything is written, so a failure changes nothing.
		results.clear();
		for (const DraggedEntity& dragged : m_Entities)
		{
			Entity entity = scene.GetEntityByUUID(dragged.ID);
			if (!entity)
				continue; // Deleted during the drag (e.g. by a running script)
			Entity parent = entity.GetParent();
			const glm::mat4 parentWorld = parent ? scene.GetWorldTransform(parent) : glm::mat4(1.0f);

			// What does not change stays exactly as it was: an identity delta writes the start values.
			TransformComponent local = dragged.StartLocal;
			// Each entity turns around its own origin with IndividualOrigins, else around the pivot.
			const glm::vec3 startOrigin(dragged.StartWorld[3]);
			const glm::vec3 center = individual ? startOrigin : GetCenter();
			glm::vec3 origin = startOrigin;
			if (turns)
			{
				// Turned around the center; the local scale is kept exactly.
				glm::mat4 turned = glm::mat4(rotation) * dragged.StartWorld;
				origin = center + rotation * (startOrigin - center);
				turned[3] = glm::vec4(origin, 1.0f);
				std::optional<TransformComponent> turnedLocal = TransformEdit::WorldToLocal(parentWorld, turned);
				if (!turnedLocal)
					return fail(fmt::format("'{}' cannot rotate: its transform cannot be represented", entity.GetName()));
				local.Translation = turnedLocal->Translation;
				// The decomposition puts any reflection on X and makes the other scale axes positive. With the start
				// scale's signs kept, the rotation absorbs the difference: the axes whose signs differ (none or two, as
				// the reflection is the same) turn by 180 degrees, a diagonal matrix of the sign products.
				const glm::vec3 flip = glm::sign(turnedLocal->Scale) * glm::sign(dragged.StartLocal.Scale);
				glm::mat3 flipMatrix(1.0f);
				flipMatrix[0][0] = flip.x;
				flipMatrix[1][1] = flip.y;
				flipMatrix[2][2] = flip.z;
				local.Rotation = glm::normalize(turnedLocal->Rotation * glm::quat_cast(flipMatrix));
			}
			if (scales)
			{
				glm::vec3 factors = delta.Scale;
				if (delta.ScaleAlongFrame)
				{
					// Each own axis (in the world, where the frame's scaling applies) scales by the length the scaling gives it,
					// negative where it turns the axis around (a mirror along it).
					for (int axis = 0; axis < 3; axis++)
					{
						const glm::vec3 column(dragged.StartWorld[axis]);
						const float length = glm::length(column);
						if (!(length > 1e-8f) || !std::isfinite(length))
							continue; // A flattened axis stays as it is
						const glm::vec3 direction = column / length;
						const glm::vec3 scaled = positionScale * direction;
						const float factor = glm::length(scaled);
						factors[axis] = glm::dot(scaled, direction) < 0.0f ? -factor : factor;
					}
				}
				local.Scale = dragged.StartLocal.Scale * factors;
				// Away from the pivot (or toward it), as Blender scales a selection; around its own origin it stays.
				if (!individual && origin != center)
				{
					if (!(std::abs(glm::determinant(parentWorld)) > Scene::c_MinInvertibleDeterminant))
						return fail(fmt::format("'{}' cannot scale: its parent's transform is singular", entity.GetName()));
					origin = center + positionScale * (origin - center);
					local.Translation = glm::vec3(glm::inverse(parentWorld) * glm::vec4(origin, 1.0f));
				}
			}
			if (moves)
			{
				// The world offset is converted into the parent's space (a direction: the parent's translation does not apply).
				if (!(std::abs(glm::determinant(parentWorld)) > Scene::c_MinInvertibleDeterminant))
					return fail(fmt::format("'{}' cannot move: its parent's transform is singular", entity.GetName()));
				local.Translation += glm::vec3(glm::inverse(parentWorld) * glm::vec4(delta.Translation, 0.0f));
			}
			if (!IsFinite(local.Translation) || !IsFinite(local.Scale) || !std::isfinite(local.Rotation.w))
				return fail(fmt::format("'{}': the transform is not finite", entity.GetName()));
			results.emplace_back(entity, local);
		}
		return true;
	}

	bool TransformDrag::Apply(EditorContext& context, const TransformDelta& delta, std::string* outError)
	{
		if (!CanApply(context, outError))
			return false;
		const Ref<Scene>& scene = context.GetActiveScene();
		std::vector<std::pair<Entity, TransformComponent>> results;
		if (!ComputeResults(*scene, delta, results, outError))
			return false;

		std::vector<UUID> ids;
		for (const auto& [entity, local] : results)
			ids.push_back(entity.GetUUID());
		SceneEditTransaction transaction(*scene, m_Name, ids, m_MergeKey);
		for (auto& [entity, local] : results)
		{
			entity.GetComponent<TransformComponent>() = local;
			// The registry's update signal tells systems (physics) about the move.
			entity.MarkModified<TransformComponent>();
		}
		context.CommitEdit(transaction);
		m_LastDelta = delta;
		m_Applied = true;
		return true;
	}

	void TransformDrag::End(EditorContext& context)
	{
		context.GetUndoStack().BreakMerge();
	}

	bool TransformDrag::Cancel(EditorContext& context, std::string* outError)
	{
		// An identity change writes the start transforms exactly (no matrix round trip) into the drag's own step.
		const bool restored = Apply(context, TransformDelta(), outError);
		End(context);
		return restored;
	}

}
