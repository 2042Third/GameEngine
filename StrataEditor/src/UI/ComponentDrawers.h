#pragma once

#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Scene/Entity.h>

#include <entt/entt.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorContext;

	namespace UI
	{

		// What a drawer drew: the properties it shows in its own way, which the generic rows then leave out.
		struct ComponentDrawResult
		{
			static constexpr uint32_t c_MaxReplaced = 8;
			std::array<std::string_view, c_MaxReplaced> Replaced = {}; // Property names (static strings)
			uint32_t ReplacedCount = 0;

			void Replace(std::string_view property);
			bool Replaces(std::string_view property) const;
		};

		// The prefab overrides of the drawn component (one selected entity of a prefab instance), for the rows a drawer shows
		// in place of generic ones: their labels are marked and offer Apply to Prefab and Revert as the generic rows' do.
		struct ComponentDrawOverrides
		{
			// Whether the instance overrides the component's property.
			std::function<bool(std::string_view property)> IsOverridden;
			// The right-click menu of the row labeled last, which edits `properties` (each overridden): Apply to Prefab and
			// Revert, recorded under "<probeKey>.Apply" and "<probeKey>.Revert" (with several, ".<property>" after them).
			std::function<void(std::span<const std::string_view> properties, std::string_view probeKey)> DrawMenu;
		};

		// Draws what a component's generic property rows cannot show (the UIRect's anchor presets and margins, a joint's live
		// state): called by the Inspector once per drawn component, above its properties, for the selected entities that all
		// have it, with the commands its edits run. `overrides` is null outside a prefab instance.
		using ComponentDrawer = std::function<void(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities,
			const ComponentInfo& info, const ComponentDrawOverrides* overrides, ComponentDrawResult& result)>;

		// The drawers by component type (ComponentInfo::TypeId): the editor's own (the UIRect's) and those registered later.
		class ComponentDrawers
		{
		public:
			static void Register(entt::id_type type, ComponentDrawer drawer);
			// Draws the component's drawer, if it has one. Returns whether it had.
			static bool Draw(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
				const ComponentDrawOverrides* overrides, ComponentDrawResult& result);
		};

		// One property's row that a property drawer draws the value of: the Inspector draws its label (with the prefab override
		// mark and menu, and the inactive reason) as for any row.
		struct PropertyDrawContext
		{
			const EditorCommandRegistry& Commands;
			std::span<const Entity> Entities; // The selected entities, all with the component
			const ComponentInfo& Info;
			const PropertyInfo& Property;
			const PropertyValue& Value; // The first entity's value
			bool Mixed = false;         // The entities hold different values
			bool Disabled = false;      // Read-only or inactive: drawn disabled
			std::string_view ProbeKey;  // The row's ItemProbe key ("Inspector.<Component>.<Property>")
		};

		// Draws a property's value in place of its generic widget, where an edit means more than setting the property or a
		// value is better chosen than typed (a generic slot: a component drawer draws above all the rows instead). Returns
		// whether it drew the value: false leaves the row to the generic widget (nothing better to offer for it now).
		using PropertyDrawer = std::function<bool(EditorContext& context, const PropertyDrawContext& row)>;

		// The drawers by component type (ComponentInfo::TypeId) and property name: the editor's own (PostProcess's TAAPreset,
		// AttachToJoint's Joint) and those registered later.
		class PropertyDrawers
		{
		public:
			static void Register(entt::id_type type, std::string_view property, PropertyDrawer drawer);
			// The property's drawer, or null.
			static const PropertyDrawer* Find(entt::id_type type, std::string_view property);
		};

		// PostProcess's TAAPreset: one component.set per choice (one undo step). Sharp and Original set the preset alone, so
		// tuned values survive a look at a preset; Custom also writes where Custom starts from
		// (GetTemporalAntiAliasingCustomStart), unless the selected entities would start from different values.
		bool DrawTemporalAntiAliasingPreset(EditorContext& context, const PropertyDrawContext& row);

		// AttachToJoint's Joint: a NameCombo of the joints of the skeleton of the animator the entities attach to (one
		// component.set per choice). Left to the text field while there is no such skeleton (no animator, its skeleton not
		// loaded), the entities attach to different animators or name different joints, or the row is disabled.
		bool DrawAttachedJoint(EditorContext& context, const PropertyDrawContext& row);

		// The UIRect's drawer: notices (outside a canvas, a nested canvas), the anchor preset grid with its Pivot and Position
		// toggles, and the rect in pixels at the game's screen. While the selection stretches along an axis it places the
		// rect per axis instead of the generic Position and Size rows: Left and Right (Top and Bottom) margins along a
		// stretched axis, the position and width (height) along the other; those rows show the overrides of Position and Size.
		void DrawUIRect(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
			const ComponentDrawOverrides* overrides, ComponentDrawResult& result);

		// The physics joints' drawer (Physics > Joints, UI/JointDrawers.cpp), for one selected joint: while the scene runs, its
		// live state (Active, Waiting, Broken or Disabled), its coordinate along its main axis and speed, the force and torque it
		// holds (a dash while it holds nothing), and Break or Repair (physics.breakJoint, physics.repairJoint: the running game
		// only); a warning when physics would not simulate it as it is set up (DescribeJointSetup), with the fix: while editing,
		// and while running when it waits; while editing under a scaled body, where the joint sits in the world.
		void DrawPhysicsJoint(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
			const ComponentDrawOverrides* overrides, ComponentDrawResult& result);

		// The RigidBody's drawer, for one selected body while the scene runs: what keeps it from where a joint on it or right below
		// it takes it ("Held at 48 of 95 degrees by 'Wall'"; a click selects that).
		void DrawRigidBody(EditorContext& context, const EditorCommandRegistry& commands, std::span<const Entity> entities, const ComponentInfo& info,
			const ComponentDrawOverrides* overrides, ComponentDrawResult& result);

		// A joint's Body A or Body B for one joint: the entity picker saying what an empty reference stands for ("World"; Body B:
		// "Door (parent)", the body physics takes), a button that selects the entity named (or the body an empty Body B stands
		// for), and on Body A's row a Swap button (one component.set). Left to the generic row for several joints or mixed values.
		bool DrawJointBody(EditorContext& context, const PropertyDrawContext& row);

		// A Particle System's Effect: the asset picker and an Edit button that opens the effect in the Asset tab (its effect
		// editor), as the Scene view's preview bar does. The button is off while the selection names no effect or several.
		bool DrawParticleEffect(EditorContext& context, const PropertyDrawContext& row);

	}

}
