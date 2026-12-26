#pragma once

#include <Strata/Core/UUID.h>
#include <Strata/Math/AABB.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;

	// Shaping a box from one side, as level designers block out (Hammer's brushes, Godot's and ProBuilder's face handles,
	// Blender's "select a face, move it along its normal"): a face of an entity's bounds moves along its axis while the
	// opposite face stays where it is. The Resize tool's handles, entity.resize and the Inspector's Dimensions use it.
	namespace BoxResize
	{

		// Which faces move along the axis: the one at its minimum or maximum (the other stays), or both (the center stays).
		enum class Side : uint8_t
		{
			Min = 0,
			Max,
			Both
		};

		// The axes of the box: each entity's own (one entity, or several that are turned alike), or the world's.
		enum class Space : uint8_t
		{
			Local = 0,
			World
		};

		// What the children of a resized entity do: keep their place and shape in the world (the default, Blender's
		// "Affect Only Parents"), or follow the parent as the scale gizmo makes them (stretched, and sheared when turned).
		enum class Children : uint8_t
		{
			Keep = 0,
			Follow
		};

		// No size along an axis becomes smaller than this (in meters): a face never passes the opposite one.
		constexpr float c_MinSize = 0.001f;
		// Nor larger than this (in meters): far past any level, short of where float positions stop being usable.
		constexpr float c_MaxSize = 1.0e6f;
		// An entity's axis lies along the box's axis when the cosine of the angle between them is above this (about 2.5
		// degrees); only then does the entity change size in a box of several entities. The others move without a change of
		// shape, so nothing shears.
		constexpr float c_AlignedCosine = 0.999f;

		const char* SideToString(Side side);
		std::optional<Side> SideFromString(std::string_view name);
		const char* SpaceToString(Space space);
		std::optional<Space> SpaceFromString(std::string_view name);
		const char* ChildrenToString(Children children);
		std::optional<Children> ChildrenFromString(std::string_view name);
		// "x", "y" or "z" (0, 1, 2).
		const char* AxisToString(int axis);
		std::optional<int> AxisFromString(std::string_view name);

		// The box a resize measures an entity by, in its own space: what its mesh draws (the loaded mesh's bounds, else what the
		// asset database recorded), else its box, sphere and capsule colliders, its decal's box and its planar
		// reflection's rectangle. Invalid when it has none, or while its mesh's
		// size is not known yet (`outPending` then says so). Meshes come through the scene's asset manager.
		AABB GetLocalBounds(const Scene& scene, Entity entity, bool* outPending = nullptr);

		struct Options
		{
			Space BoxSpace = Space::Local;
			Children ChildrenMode = Children::Keep;
			// Each entity resizes in a box of its own (each gets the size), instead of all in one box around them.
			bool Individually = false;
		};

		// Where a dragged face snaps to.
		struct Snap
		{
			// The grid's step in meters: a face whose axis lies along a world axis snaps to the grid's absolute positions;
			// other faces snap the size to whole steps.
			std::optional<float> GridStep;
			// A point on a surface: the face moves to where the point lies along the axis (wins over the grid).
			std::optional<glm::vec3> SurfacePoint;
		};

		// A size for every box: the size given, or the box's own changed by Delta (meters).
		struct Target
		{
			std::optional<float> Size;
			float Delta = 0.0f;
		};

		// A box as a resize would leave it: the side's faces moved along the axis so that it measures Size (meters). Lets a drag
		// draw the box it makes without measuring the entities again.
		struct BoxChange
		{
			int Axis = 0;
			Side MovedSide = Side::Max;
			float Size = 0.0f;
		};

		// A local transform a resize writes.
		struct Write
		{
			UUID ID;
			TransformComponent Local;
		};

		// The boxes a resize shapes, measured once when it starts (a drag reads bounds and transforms only then, so it never
		// drifts): one box around all the entities, or one per entity (Options::Individually). A box of one entity is that
		// entity's bounds in its own space (any scale and parents); a box of several lies along the axes they share (each is
		// turned alike), else along the world's.
		class Layout
		{
		public:
			// Measures the entities of the scene (unknown IDs are errors). Entities listed below another listed one follow it
			// with Children::Follow and are resized with it otherwise. Fails with the reason (changing nothing) when an entity
			// has nothing to measure (no mesh or collider, a mesh still loading) where it would need a box of its own, or when
			// no box is left; `outPending` then says whether a mesh still loading was the reason (measuring later may work).
			static std::optional<Layout> Measure(const Scene& scene, std::span<const UUID> entities, const Options& options, std::string* outError = nullptr,
				bool* outPending = nullptr);

			size_t GetBoxCount() const { return m_Boxes.size(); }
			// The space the boxes lie in: World when a local box of several entities turned differently fell back to it.
			Space GetSpace() const { return m_Space; }
			const Options& GetOptions() const { return m_Options; }
			// The box's size along an axis, in meters in the world.
			float GetSize(size_t box, int axis) const;
			// The box's axis in the world (unit length; its maximum face lies along it).
			glm::vec3 GetAxis(size_t box, int axis) const;
			// The center of a face in the world (Both: the box's center), of the box as measured or as `change` leaves it.
			glm::vec3 GetFaceCenter(size_t box, int axis, Side side, const std::optional<BoxChange>& change = std::nullopt) const;
			// The eight corners of the box in the world, as measured or as `change` leaves it.
			std::array<glm::vec3, 8> GetCorners(size_t box, const std::optional<BoxChange>& change = std::nullopt) const;

			// The entities the resize writes: those it resizes or moves, then the children that keep their place.
			std::vector<UUID> GetEntities() const;
			// Of the measured entities, those that change size along the axis (the others only move).
			std::vector<UUID> GetResizedEntities(int axis) const;
			std::vector<UUID> GetMovedEntities(int axis) const;
			std::vector<UUID> GetKeptChildren() const;
			// The entities of a box.
			std::vector<UUID> GetBoxEntities(size_t box) const;

			// The size a face drag gives the first box: the face (Min or Max) moved `distance` meters outward from where it
			// started, snapped; never below c_MinSize.
			float GetDraggedSize(int axis, Side side, float distance, const Snap& snap) const;

			// The local transforms that give each box its target size along the axis, with the side's faces moving: the
			// measured entities and the children that keep their place. Back at the start (every size as measured) the start
			// transforms, exactly. Fails with the reason when a box has no size along the axis, a target is below c_MinSize, above
			// c_MaxSize or not finite, or a transform cannot be represented (a parent of zero scale).
			bool Compute(int axis, Side side, const Target& target, std::vector<Write>& outWrites, std::string* outError = nullptr) const;
		private:
			struct Member
			{
				UUID ID;
				UUID Parent;                 // Null at the top level
				TransformComponent StartLocal;
				glm::mat4 StartWorld = glm::mat4(1.0f);
				glm::mat4 ParentWorld = glm::mat4(1.0f);
				AABB LocalBounds;            // Invalid: measured by its origin
				uint32_t Depth = 0;
				size_t Box = 0;
			};

			struct KeptChild
			{
				UUID ID;
				UUID Parent;
				TransformComponent StartLocal;
				glm::mat4 StartWorld = glm::mat4(1.0f);
			};

			struct Box
			{
				bool Local = false;          // The bounds of its one member, in that member's space
				glm::mat4 Frame = glm::mat4(1.0f); // Box coordinates to the world: the member's world transform, or a rotation
				AABB Bounds;
				std::vector<size_t> Members;
			};

			bool IsAligned(const Member& member, const Box& box, int axis, int* outOwnAxis) const;
			// The box's bounds in its frame, as measured or as `change` leaves them.
			AABB GetBounds(size_t box, const std::optional<BoxChange>& change) const;
			float GetBoxTargetSize(size_t box, int axis, const Target& target) const;
		private:
			Options m_Options;
			Space m_Space = Space::Local;
			std::vector<Member> m_Members; // Parents before their children
			std::vector<KeptChild> m_KeptChildren;
			std::vector<Box> m_Boxes;
		};

		// Writes the transforms into the scene, signaling each change (physics follows); entities deleted since are skipped.
		void Apply(Scene& scene, std::span<const Write> writes);

	}

	// One drag of a face of the Resize tool, as TransformDrag is one of the gizmo: the selection's box is measured at its start,
	// each update gives the box a size along the axis with the opposite face kept, and the whole drag is one undo step (while
	// playing it changes the running scene without one). Main thread only.
	class BoxResizeDrag
	{
	public:
		// Starts a drag of the entities' box (the selection's: Options::Individually is ignored); nullopt with the reason when
		// they cannot be measured.
		static std::optional<BoxResizeDrag> Begin(EditorContext& context, std::span<const UUID> entities, int axis, BoxResize::Side side,
			const BoxResize::Options& options, std::string* outError = nullptr);

		const BoxResize::Layout& GetLayout() const { return m_Layout; }
		int GetAxis() const { return m_Axis; }
		BoxResize::Side GetSide() const { return m_Side; }
		// The box's size along the axis when the drag started, and as the last update left it.
		float GetStartSize() const { return m_StartSize; }
		float GetSize() const { return m_Size; }

		// Gives the box this size (clamped to c_MinSize and c_MaxSize); a size the box has already writes nothing. Fails
		// (changing nothing) when the active scene was replaced since Begin, the scene is read-only (a scene is being opened) or
		// the transforms cannot be represented.
		bool Update(EditorContext& context, float size, std::string* outError = nullptr);
		// Ends the drag: the next edit starts a new undo step.
		void End(EditorContext& context);
		// Puts every entity back exactly as it was and ends the drag; the drag's undo step, back at its start, is dropped.
		bool Cancel(EditorContext& context, std::string* outError = nullptr);
	private:
		BoxResizeDrag() = default;
	private:
		std::weak_ptr<Scene> m_Scene;
		BoxResize::Layout m_Layout;
		int m_Axis = 0;
		BoxResize::Side m_Side = BoxResize::Side::Max;
		float m_StartSize = 0.0f;
		float m_Size = 0.0f;
		std::string m_MergeKey;
		std::string m_Name;
	};

}
