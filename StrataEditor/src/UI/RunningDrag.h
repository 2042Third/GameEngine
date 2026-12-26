#pragma once

#include <Strata/Core/UUID.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Scene/Entity.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;
	struct ComponentInfo;

}

namespace Strata::UI
{

	// The drag of a field over entities of the running game. It has no undo step to drop, and the field itself knows one
	// starting value (FieldDrag), the one it showed: this remembers each entity's own from before the drag changed it, for a
	// cancel. What draws such fields holds one; one drag runs at a time. Main thread only.
	class RunningDrag
	{
	public:
		// Every frame after the field was drawn, before what it changed is set. `field` names it among those that share this
		// object, `properties` are what an edit of it writes. Returns true when it gave the entities' values back: the drag was
		// `cancelled`, and there is nothing more to set.
		bool Follow(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& component, std::string_view field,
			std::span<const PropertyInfo* const> properties, bool changed, bool cancelled);
		// The edit ended.
		void Reset() { m_Entities.clear(); }
	private:
		struct EntityValues
		{
			UUID ID = UUID::Null();
			std::vector<PropertyValue> Values; // One for each property
		};

		std::string m_Component;
		std::string m_Field;
		std::vector<EntityValues> m_Entities; // Those the drag changed, also ones that were selected while it ran; empty: no drag
		int m_LastFrame = 0; // When its field was drawn last: one that was not drawn for a frame ended unseen
	};

}
