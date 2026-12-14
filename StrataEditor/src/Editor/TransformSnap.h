#pragma once

#include "Editor/SceneQuery.h"
#include "Editor/SceneRaycast.h"

#include <Strata/Core/UUID.h>
#include <Strata/Renderer/ProxyVisibility.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace Strata
{

	class Scene;

	// What moves snap to (Blender's Snap To). Increment and Grid are steps: Increment moves by multiples of the step, Grid puts
	// the moved position on multiples of it (absolute grid snapping). The others are elements near the mouse, which a move
	// snaps onto while one is near: a mesh's Vertex, the point of an Edge nearest the mouse, an EdgeCenter, the Surface under
	// the mouse, the 3D Cursor (while it shows). Rotation and scale always snap in increments.
	enum class SnapTarget : uint8_t
	{
		Increment = 0,
		Grid,
		Vertex,
		Edge,
		EdgeCenter,
		Surface,
		Cursor
	};

	// Every target, in the order the snap menu lists them.
	inline constexpr SnapTarget c_SnapTargetOrder[] = { SnapTarget::Increment, SnapTarget::Grid, SnapTarget::Vertex, SnapTarget::Edge,
		SnapTarget::EdgeCenter, SnapTarget::Surface, SnapTarget::Cursor };

	// "Increment", "Grid", "Vertex", "Edge", "EdgeCenter", "Surface", "Cursor".
	const char* SnapTargetToString(SnapTarget target);
	std::optional<SnapTarget> SnapTargetFromString(std::string_view text);
	// As the snap menu shows it: "Increment", "Grid (absolute)", "Vertex", "Edge", "Edge Center", "Surface", "3D Cursor".
	const char* GetSnapTargetLabel(SnapTarget target);
	// As a drag's read-out names what it snapped to: "increment", "grid", "vertex", "edge", "edge center", "surface", "cursor".
	const char* GetSnapTargetReadout(SnapTarget target);

	// A set of snap targets. Increment and Grid exclude each other: at most one of them is the step a move rounds to while no
	// element (the other targets) is near the mouse.
	class SnapTargets
	{
	public:
		constexpr SnapTargets() = default;
		constexpr SnapTargets(std::initializer_list<SnapTarget> targets)
			: m_Bits(0)
		{
			for (SnapTarget target : targets)
				m_Bits |= Bit(target);
		}

		static constexpr uint32_t Bit(SnapTarget target) { return 1u << static_cast<uint32_t>(target); }

		bool Has(SnapTarget target) const { return (m_Bits & Bit(target)) != 0; }
		// Turns a target on or off; turning Increment or Grid on turns the other one off.
		void Set(SnapTarget target, bool on);
		bool IsEmpty() const { return m_Bits == 0; }
		// The step moves round to when no element is snapped to: Increment or Grid, nullopt when the set holds neither (moves
		// then follow the mouse unless an element is near).
		std::optional<SnapTarget> GetStep() const;
		// Whether it holds an element target (Vertex, Edge, EdgeCenter, Surface or Cursor).
		bool HasElements() const { return (m_Bits & ~(Bit(SnapTarget::Increment) | Bit(SnapTarget::Grid))) != 0; }
		// The SceneFeatureMask bits of its Vertex, Edge and EdgeCenter targets.
		uint32_t GetFeatureKinds() const;
		uint32_t GetBits() const { return m_Bits; }

		bool operator==(const SnapTargets&) const = default;
	private:
		uint32_t m_Bits = Bit(SnapTarget::Increment);
	};

	// What of the moved selection lands on an element target (Blender's Snap Base): Closest, the point of the selection
	// nearest the target (its meshes' vertices and box corners; on a surface the selection rests on it: its box's center over
	// the target, its lowest point along the normal on the surface, as asset drops rest), Center, what a move is measured from
	// (the pivot; the median around the 3D cursor), Median, the mean of the moved entities' origins, or Active, the primary
	// entity's origin.
	enum class SnapBase : uint8_t
	{
		Closest = 0,
		Center,
		Median,
		Active
	};

	inline constexpr SnapBase c_SnapBaseOrder[] = { SnapBase::Closest, SnapBase::Center, SnapBase::Median, SnapBase::Active };

	// "Closest", "Center", "Median", "Active".
	const char* SnapBaseToString(SnapBase base);
	std::optional<SnapBase> SnapBaseFromString(std::string_view text);

	// An element a move snaps onto.
	struct SnapHit
	{
		SnapTarget Target = SnapTarget::Vertex;
		glm::vec3 Point = glm::vec3(0.0f);
		// The surface's world normal there (Surface only; facing the camera).
		glm::vec3 Normal = glm::vec3(0.0f, 1.0f, 0.0f);
		// Edge and EdgeCenter: the edge's ends in the world.
		glm::vec3 EdgeStart = glm::vec3(0.0f);
		glm::vec3 EdgeEnd = glm::vec3(0.0f);
		// The mesh renderer it lies on (none for the cursor).
		Entity HitEntity;
	};

	// Where to look for an element target: a point of a view (pixels from its image's top left, in the units of its size) and a
	// radius around it in the same units (callers scale it with the UI: TransformSnap::c_RadiusInFontSizes).
	struct SnapRequest
	{
		SceneQueryView View;
		glm::vec2 Point = glm::vec2(0.0f);
		float RadiusPixels = 0.0f;
		SnapTargets Targets;
		// What the view leaves out (hidden for editing, outside its local view): never a target. Locked entities still are.
		ProxyVisibilityFilter Visibility;
		// The 3D cursor while it shows (a Cursor target only then).
		std::optional<glm::vec3> Cursor;
		// Through a view that selects through (X-ray), vertices and edges behind surfaces are targets too.
		SceneFeatureOcclusion Occlusion = SceneFeatureOcclusion::AsSeen;
	};

	namespace TransformSnap
	{

		// The radius around the mouse an element is snapped to within, in text heights (Blender's is about one).
		constexpr float c_RadiusInFontSizes = 1.0f;
		// Closest reads at most this many mesh vertices of the moved selection (beyond them, its box corners only).
		constexpr size_t c_MaxSourceVertices = 65536;

		// The element target of the request's targets near its point: a point target (a vertex, an edge center, the shown 3D
		// cursor) before an edge, the one nearest the point on the screen among those (SceneQuery::FindNearestFeature ranks
		// meshes' features), else the surface under the point (SceneQuery::CastNearest). What `exclude` names (what is being
		// moved) is never a target and never hides one. nullopt when none is near or the request has no element target.
		std::optional<SnapHit> FindTarget(Scene& scene, const SnapRequest& request, const SceneQueryExclude& exclude = {});

	}

	// What a snapped move changes: a world offset, and a world rotation around the move's turn center (Align to Surface).
	struct SnapMove
	{
		glm::vec3 Translation = glm::vec3(0.0f);
		glm::quat Rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		// The point of the selection that lands on the target (before the move).
		glm::vec3 Source = glm::vec3(0.0f);
	};

	// The axes a move is constrained to (world directions of unit length, orthogonal): none (a free move, which snaps onto
	// the target), one (along a line) or two (in a plane); the snapped offset keeps only its parts along them.
	struct SnapConstraint
	{
		glm::vec3 Axes[2] = { glm::vec3(0.0f), glm::vec3(0.0f) };
		uint32_t Count = 0;
	};

	// The moved selection as snapping reads it, once when a move starts (bounds read once): the points Closest can land (the
	// world box corners of every mesh renderer and collider in the moved entities' subtrees, and their loaded meshes' vertices
	// up to TransformSnap::c_MaxSourceVertices; an entity without bounds by its origin), the moved entities' origins and which
	// entities (the moved ones and their descendants) are never targets.
	class SnapSources
	{
	public:
		// `moved`: the entities a move writes (top-level ones; their descendants come along), `primary` the active one.
		// `startWorlds`, when given (one per moved entity), are their world transforms where the move started: entities a move
		// already took elsewhere are measured where they are and their points taken back to the start. `maxVertices`: the mesh
		// vertices read at most (beyond them, box corners only).
		static SnapSources Measure(const Scene& scene, std::span<const Entity> moved, UUID primary, std::span<const glm::mat4> startWorlds = {},
			size_t maxVertices = TransformSnap::c_MaxSourceVertices);

		// Whether an entity is moved (it or an ancestor is one of the moved entities).
		bool IsMoved(Entity entity) const { return m_Moved.contains(entity.GetHandle()); }
		size_t GetPointCount() const { return m_Points.size(); }
		const glm::vec3& GetMedian() const { return m_Median; }
		const glm::vec3& GetActive() const { return m_Active; }

		// The move that puts the base's point on the target, from a free offset (where the mouse moved the selection, which
		// Closest chooses its point by), kept to the constraint's axes. `center` is what the move turns around for Align to
		// Surface (each entity around its own origin with `individualOrigins`) and `moveBase` what Center lands. With `align`,
		// a surface target turns the selection so that the primary entity's up axis (+Y) lies along the surface's normal.
		SnapMove Resolve(const SnapHit& hit, const glm::vec3& freeOffset, const SnapConstraint& constraint, SnapBase base, bool align,
			const glm::vec3& center, const glm::vec3& moveBase, bool individualOrigins) const;
	private:
		struct SourcePoint
		{
			glm::vec3 Point = glm::vec3(0.0f);
			uint32_t Owner = 0; // The moved entity it belongs to (its index in m_Origins)
		};

		std::vector<SourcePoint> m_Points;
		std::vector<glm::vec3> m_Origins; // Of the moved entities, at the start
		std::unordered_set<entt::entity> m_Moved;
		glm::vec3 m_Median = glm::vec3(0.0f);
		glm::vec3 m_Active = glm::vec3(0.0f);
		glm::vec3 m_Up = glm::vec3(0.0f, 1.0f, 0.0f); // The primary entity's up axis at the start
		glm::vec3 m_BoxCenter = glm::vec3(0.0f);      // Of the points
	};

}
