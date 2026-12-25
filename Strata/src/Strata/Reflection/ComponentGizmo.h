#pragma once

#include "Strata/Asset/AssetTypes.h"
#include "Strata/Core/UUID.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>

namespace Strata
{

	// The editor gizmos a component asks for: which shapes it is drawn as (DrawSceneGizmos, Renderer/SceneGizmos.h) and
	// when. The module that owns the component fills its shapes (ComponentInfoBuilder::Gizmo), so the renderer draws every
	// module's components without knowing their types.
	enum class ComponentGizmoGroup : uint8_t
	{
		None = 0,
		Collider, // Drawn with the colliders (SceneGizmoSettings::Colliders), in the collider color
		Joint     // Drawn with the joints (SceneGizmoSettings::Joints): whole for the listed entities, an anchor marker otherwise
	};

	// A gizmo shape in world space.
	struct ComponentGizmoShape
	{
		enum class Kind : uint8_t
		{
			Box,        // A box of HalfExtents around Transform's origin, along its axes
			Sphere,     // A sphere of Radius around Transform's origin
			Capsule,    // A capsule of Radius along Transform's Y axis, its cylinder 2 * HalfHeight long
			MeshBounds, // The bounds of Mesh (when it is loaded: gizmos never load assets), placed by Transform
			Segment,    // A line from Start to End
			Arc,        // An arc of Radius around Transform's origin in its XZ plane, from StartAngle to EndAngle (radians,
			            // turning about its Y axis from its X axis: right-handed)
			Arrow,      // A line from Start to End with a head at End
			Cone,       // A cone from its apex at Transform's origin around its Y axis, HalfAngle wide (radians, up to pi), its
			            // sides Radius long
			Point,      // A mark at Transform's origin: half an icon across in a view, Radius across without one
			Marker      // Where something is (a joint's anchor): an icon across in a view, Radius across without one
		};

		// Which of its group's colors a shape takes (SceneGizmoSettings).
		enum class Shade : uint8_t
		{
			Primary,   // The group's color (colliders: ColliderColor; joints: JointColor)
			Secondary, // A second color, to tell two related shapes apart (joints: the line to body B)
			Warning,   // Something is wrong (joints: broken, or one that cannot be simulated as it is set up)
			Muted,     // Present but not in focus (joints: the anchors of joints not selected, disabled joints, joints waiting)
			Shut,      // A passage that is closed (navigation doors)
			Open       // A passage that is open
		};

		Kind Type = Kind::Box;
		Shade Color = Shade::Primary;
		glm::mat4 Transform = glm::mat4(1.0f);
		glm::vec3 HalfExtents = glm::vec3(0.0f);
		float Radius = 0.0f;
		float HalfHeight = 0.0f;
		AssetHandle Mesh = AssetHandle::Null();
		glm::vec3 Start = glm::vec3(0.0f);
		glm::vec3 End = glm::vec3(0.0f);
		float StartAngle = 0.0f;
		float EndAngle = 0.0f;
		float HalfAngle = 0.0f;
	};

	// The shapes one component is drawn as: at most c_MaxShapes.
	struct ComponentGizmoShapes
	{
		static constexpr uint32_t c_MaxShapes = 8;

		std::array<ComponentGizmoShape, c_MaxShapes> Shapes;
		uint32_t Count = 0;

		// A new shape of the kind (the others' fields at their defaults), or null when the list is full.
		ComponentGizmoShape* Add(ComponentGizmoShape::Kind type)
		{
			if (Count == c_MaxShapes)
				return nullptr;
			ComponentGizmoShape& shape = Shapes[Count++];
			shape = ComponentGizmoShape();
			shape.Type = type;
			return &shape;
		}
	};

	// What a gizmo function may ask of the scene it draws (DrawSceneGizmos implements it).
	class ComponentGizmoScene
	{
	public:
		virtual ~ComponentGizmoScene() = default;
		// The entity of an id, or entt::null.
		virtual entt::entity FindEntity(UUID id) const = 0;
		// Whether the settings ask for the entity's whole gizmo (joint gizmos: the listed entities, or every entity), rather
		// than its marker.
		virtual bool IsDetailed(entt::entity entity) const = 0;
		// Whether shapes within the sphere can show in the view (always true without one): a gizmo whose every shape lies in
		// it can skip the work of filling them.
		virtual bool IsInView(const glm::vec3& center, float radius) const = 0;
	};

	// The component a gizmo function draws: `Component` (of the type it was registered for) on `Entity`, whose world
	// transform is `World`.
	struct ComponentGizmoContext
	{
		const entt::registry& Registry;
		entt::entity Entity;
		const void* Component;
		const glm::mat4& World;
		const ComponentGizmoScene& Scene;
	};

	// Adds the shapes of a component to `outShapes`; false when there is nothing to draw (a degenerate transform, a component
	// without a shape).
	using ComponentGizmoFunction = bool (*)(const ComponentGizmoContext& context, ComponentGizmoShapes& outShapes);

}
