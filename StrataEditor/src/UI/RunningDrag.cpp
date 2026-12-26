#include "UI/RunningDrag.h"

#include "Editor/EditorContext.h"
#include "Editor/PropertyEdit.h"

#include <Strata/Core/Log.h>
#include <Strata/Reflection/ComponentRegistry.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>

#include <algorithm>

namespace Strata::UI
{

	bool RunningDrag::Follow(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& component, std::string_view field,
		std::span<const PropertyInfo* const> properties, bool changed, bool cancelled)
	{
		const int frame = ImGui::GetFrameCount();
		// The game stopped, or the field was not drawn to say that its drag ended.
		if (!m_Entities.empty() && (!context.IsPlaying() || m_LastFrame < frame - 1))
			Reset();
		if (!context.IsPlaying() || entities.empty())
			return false;
		if (m_Entities.empty() || m_Component != component.Name || m_Field != field)
		{
			// Another field's, or none: what changes now begins its own.
			if (!changed || cancelled)
				return false;
			Reset();
			m_Component = component.Name;
			m_Field = field;
		}
		m_LastFrame = frame;

		if (cancelled)
		{
			for (const EntityValues& values : m_Entities)
			{
				const Entity entity = entities.front().GetScene()->GetEntityByUUID(values.ID);
				if (!entity || !component.Has(entity.GetScene()->GetRegistry(), entity.GetHandle()))
					continue; // The game took it away meanwhile
				for (size_t index = 0; index < properties.size(); index++)
				{
					std::string error;
					if (!SetPropertyWithUndo(context, entity, component, *properties[index], values.Values[index], &error))
						ST_WARN("{}.{}: {}", component.Name, properties[index]->Name, error);
				}
			}
			Reset();
			return true;
		}
		if (!changed)
			return false;
		for (const Entity entity : entities) // Each has the component: the field shows what they share
		{
			const UUID id = entity.GetUUID();
			if (std::any_of(m_Entities.begin(), m_Entities.end(), [id](const EntityValues& values) { return values.ID == id; }))
				continue;
			const void* data = component.Get(entity.GetScene()->GetRegistry(), entity.GetHandle());
			EntityValues& values = m_Entities.emplace_back();
			values.ID = id;
			for (const PropertyInfo* property : properties)
				values.Values.push_back(property->GetValue(data));
		}
		return false;
	}

}
