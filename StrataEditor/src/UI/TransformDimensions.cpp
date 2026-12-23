#include "UI/TransformDimensions.h"

#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/PropertyWidgets.h"
#include "UI/Widgets.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Math/AABB.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr const char* c_AxisNames[3] = { "x", "y", "z" };
		constexpr const char* c_AnchorProbeKeys[3] = { "Inspector.Dimensions.Anchor.X", "Inspector.Dimensions.Anchor.Y", "Inspector.Dimensions.Anchor.Z" };
		// Sizes that differ by less than this, relative to the larger, are one size (float noise of the measure).
		constexpr float c_SameSize = 1e-5f;
		// What the Dimensions say of a group (an entity that draws nothing itself, its descendants do): its size is shown, read only.
		constexpr const char* c_GroupProblem = "A group: resize its parts, or scale it";

		// The size along the entity's own axes, in metres in the world, of what its descendants draw (their bounds' corners
		// seen along those axes); nullopt when none draws anything. `outPending` says whether a mesh still loading was left out.
		std::optional<glm::vec3> MeasureGroup(const Scene& scene, Entity root, bool* outPending)
		{
			const glm::mat4 rootWorld = scene.GetWorldTransform(root);
			std::array<glm::vec3, 3> axes;
			for (int axis = 0; axis < 3; axis++)
			{
				const glm::vec3 column(rootWorld[axis]);
				const float length = glm::length(column);
				if (!(length > 1e-12f) || !std::isfinite(length))
					return std::nullopt;
				axes[static_cast<size_t>(axis)] = column / length;
			}
			const glm::vec3 origin(rootWorld[3]);
			glm::vec3 minimum(std::numeric_limits<float>::max());
			glm::vec3 maximum(std::numeric_limits<float>::lowest());
			bool found = false;
			std::vector<Entity> pending = root.GetChildren();
			while (!pending.empty())
			{
				const Entity entity = pending.back();
				pending.pop_back();
				for (const Entity child : entity.GetChildren())
					pending.push_back(child);
				bool entityPending = false;
				const AABB bounds = BoxResize::GetLocalBounds(scene, entity, &entityPending);
				if (entityPending && outPending)
					*outPending = true;
				if (!bounds.IsValid())
					continue;
				const glm::mat4 world = scene.GetWorldTransform(entity);
				for (uint32_t corner = 0; corner < 8; corner++)
				{
					const glm::vec3 local(corner & 1 ? bounds.Max.x : bounds.Min.x, corner & 2 ? bounds.Max.y : bounds.Min.y,
						corner & 4 ? bounds.Max.z : bounds.Min.z);
					const glm::vec3 point = glm::vec3(world * glm::vec4(local, 1.0f)) - origin;
					for (int axis = 0; axis < 3; axis++)
					{
						const float along = glm::dot(point, axes[static_cast<size_t>(axis)]);
						minimum[axis] = std::min(minimum[axis], along);
						maximum[axis] = std::max(maximum[axis], along);
					}
					found = true;
				}
			}
			if (!found)
				return std::nullopt;
			const glm::vec3 size = maximum - minimum;
			if (!std::isfinite(size.x) || !std::isfinite(size.y) || !std::isfinite(size.z))
				return std::nullopt;
			return size;
		}

		const PropertyInfo& GetDimensionsProperty()
		{
			static const PropertyInfo s_Property = []
			{
				PropertyInfo property;
				property.Name = "Dimensions";
				property.DisplayName = "Dimensions";
				property.Type = PropertyType::Vec3;
				property.Min = BoxResize::c_MinSize;
				property.Max = BoxResize::c_MaxSize;
				property.Speed = 0.01f;
				return property;
			}();
			return s_Property;
		}

		// The center first, then the face a person reaches for most (the minimum: a beam grows from its start), then the other.
		TransformDimensions::Anchor Next(TransformDimensions::Anchor anchor)
		{
			switch (anchor)
			{
				case TransformDimensions::Anchor::Center: return TransformDimensions::Anchor::Min;
				case TransformDimensions::Anchor::Min:    return TransformDimensions::Anchor::Max;
				case TransformDimensions::Anchor::Max:    break;
			}
			return TransformDimensions::Anchor::Center;
		}

		// The face that stays, drawn as Lucide's alignment to a line: X and Z (seen left to right) to a vertical line at the
		// left, middle or right, Y to a horizontal line at the bottom, middle or top. The chip's text names the face.
		const char* GetAnchorIcon(int axis, TransformDimensions::Anchor anchor)
		{
			const bool vertical = axis == 1;
			switch (anchor)
			{
				case TransformDimensions::Anchor::Min:    return vertical ? Icons::AlignEndHorizontal : Icons::AlignStartVertical;
				case TransformDimensions::Anchor::Center: return vertical ? Icons::AlignCenterHorizontal : Icons::AlignCenterVertical;
				case TransformDimensions::Anchor::Max:    break;
			}
			return vertical ? Icons::AlignStartHorizontal : Icons::AlignEndVertical;
		}

		// The chip's text: which face stays ("-X", "Mid X" for the center, "+X").
		const char* GetAnchorLabel(int axis, TransformDimensions::Anchor anchor)
		{
			static const char* const s_Labels[3][3] = { { "-X", "Mid X", "+X" }, { "-Y", "Mid Y", "+Y" }, { "-Z", "Mid Z", "+Z" } };
			return s_Labels[axis][static_cast<size_t>(anchor)];
		}

		const char* GetAnchorTooltip(int axis, TransformDimensions::Anchor anchor)
		{
			static const char* const s_Tooltips[3][3] = {
				{ "X: the -X face stays when the size changes (click: the +X face stays)", "X: the center stays when the size changes (click: the -X face stays)",
					"X: the +X face stays when the size changes (click: the center stays)" },
				{ "Y: the -Y face stays when the size changes (click: the +Y face stays)", "Y: the center stays when the size changes (click: the -Y face stays)",
					"Y: the +Y face stays when the size changes (click: the center stays)" },
				{ "Z: the -Z face stays when the size changes (click: the +Z face stays)", "Z: the center stays when the size changes (click: the -Z face stays)",
					"Z: the +Z face stays when the size changes (click: the center stays)" } };
			return s_Tooltips[axis][static_cast<size_t>(anchor)];
		}

	}

	BoxResize::Side TransformDimensions::GetMovedSide(Anchor anchor)
	{
		switch (anchor)
		{
			case Anchor::Min:    return BoxResize::Side::Max;
			case Anchor::Center: return BoxResize::Side::Both;
			case Anchor::Max:    break;
		}
		return BoxResize::Side::Min;
	}

	const char* TransformDimensions::AnchorToString(Anchor anchor)
	{
		switch (anchor)
		{
			case Anchor::Min:    return "min";
			case Anchor::Center: return "center";
			case Anchor::Max:    break;
		}
		return "max";
	}

	void TransformDimensions::Refresh(EditorContext& context)
	{
		const Scene& scene = *context.GetActiveScene();
		const double now = ImGui::GetTime();
		// A re-imported mesh changes the bounds the sizes are measured by.
		const AssetManagerBase* assets = scene.GetAssetManager();
		const uint64_t contentVersion = assets ? assets->GetContentVersion() : 0;
		const bool changed = !m_Valid || m_Scene != &scene || m_SelectionVersion != context.GetSelectionVersion()
			|| m_UndoVersion != context.GetUndoStack().GetVersion() || m_ContentVersion != contentVersion;
		const bool moved = m_TransformsVersion != scene.GetTransformsVersion() && (!context.IsPlaying() || now - m_Time >= c_PlayRemeasureSeconds);
		const bool retry = m_Pending && now - m_Time >= c_RemeasureSeconds;
		if (!changed && !moved && !retry)
			return;
		m_Valid = true;
		m_Scene = &scene;
		m_SelectionVersion = context.GetSelectionVersion();
		m_TransformsVersion = scene.GetTransformsVersion();
		m_UndoVersion = context.GetUndoStack().GetVersion();
		m_ContentVersion = contentVersion;
		m_Time = now;
		m_Pending = false;
		m_MeasureCount++;
		m_Sizes = glm::vec3(0.0f);
		m_Mixed = {};
		m_Problem.clear();
		m_Group = false;
		m_Entities = context.GetSelection();
		if (m_Entities.empty())
		{
			m_Problem = "Nothing is selected";
			return;
		}
		BoxResize::Options options;
		options.Individually = true;
		const std::optional<BoxResize::Layout> layout = BoxResize::Layout::Measure(scene, m_Entities, options, &m_Problem, &m_Pending);
		if (!layout)
		{
			// One entity that draws nothing itself, whose parts do (a group, a model's root): their size, read only, since a
			// resize would stretch parts of every kind.
			// An entity whose own mesh is still loading is no group: it waits for its mesh (m_Pending), measured again then.
			const Entity entity = m_Entities.size() == 1 ? scene.GetEntityByUUID(m_Entities.front()) : Entity();
			bool rootPending = false;
			if (entity && !BoxResize::GetLocalBounds(scene, entity, &rootPending).IsValid() && !rootPending)
			{
				bool pending = false;
				if (const std::optional<glm::vec3> size = MeasureGroup(scene, entity, &pending))
				{
					m_Sizes = *size;
					m_Problem = c_GroupProblem;
					m_Group = true;
					// A part still loading: measured again once it loads, with the retry the measure set kept.
					m_Pending = m_Pending || pending;
				}
			}
			return;
		}
		for (int axis = 0; axis < 3; axis++)
		{
			m_Sizes[axis] = layout->GetSize(0, axis);
			for (size_t box = 1; box < layout->GetBoxCount(); box++)
			{
				const float size = layout->GetSize(box, axis);
				if (std::abs(size - m_Sizes[axis]) > c_SameSize * std::max(size, m_Sizes[axis]))
					m_Mixed[static_cast<size_t>(axis)] = true;
			}
		}
	}

	void TransformDimensions::Apply(EditorPanelContext& panelContext, int axis, float size)
	{
		nlohmann::json entities = nlohmann::json::array();
		for (const UUID id : m_Entities)
			entities.push_back(UUIDToJson(id));
		RunEditorCommand(panelContext.Context, panelContext.Commands, "entity.resize", { { "entities", std::move(entities) },
			{ "axis", c_AxisNames[axis] }, { "side", BoxResize::SideToString(GetMovedSide(m_Anchors[static_cast<size_t>(axis)])) },
			{ "size", size }, { "individually", true } });
		// Measured again next frame (the undo step changed the version); until then the field shows what was typed.
		m_Valid = false;
	}

	void TransformDimensions::Draw(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		Refresh(context);
		const bool known = m_Problem.empty();

		UI::PropertyLabel("Dimensions", known ? "The size in the world in metres along the entity's own axes: what it draws (its mesh, else its colliders)"
			: std::string_view(m_Problem), "Inspector.Dimensions");
		PropertyValue value = m_Sizes;
		PropertyWidgetOptions options;
		options.Mixed = m_Mixed[0] || m_Mixed[1] || m_Mixed[2];
		options.MixedComponents = { m_Mixed[0], m_Mixed[1], m_Mixed[2], false };
		options.ProbeKey = "Inspector.Dimensions";
		ImGui::BeginDisabled(!known);
		ImGui::BeginGroup();
		const PropertyEditResult result = DrawPropertyWidget(GetDimensionsProperty(), value, *context.GetActiveScene(), options);
		ImGui::EndGroup();
		ImGui::EndDisabled();
		// Greyed, the fields say why where the person looks: on the number they wanted to change.
		if (!known && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			UI::Tooltip(m_Problem);
		if (result.Cancelled)
		{
			// Nothing was applied: measured again, and mixed sizes show as mixed again.
			m_Changed = {};
			m_Valid = false;
		}
		else if (known && result.Changed)
		{
			// The field shows the size it is given while it is dragged; the entities change when the edit ends.
			const glm::vec3 edited = std::get<glm::vec3>(value);
			for (int axis = 0; axis < 3; axis++)
			{
				if (result.ChangedComponents[static_cast<size_t>(axis)])
				{
					m_Sizes[axis] = edited[axis];
					m_Mixed[static_cast<size_t>(axis)] = false;
					m_Changed[static_cast<size_t>(axis)] = true;
				}
			}
		}
		if (result.Finished && !result.Cancelled)
		{
			for (int axis = 0; axis < 3; axis++)
			{
				if (known && m_Changed[static_cast<size_t>(axis)] && std::isfinite(m_Sizes[axis]) && m_Sizes[axis] >= BoxResize::c_MinSize
					&& m_Sizes[axis] <= BoxResize::c_MaxSize)
					Apply(panelContext, axis, m_Sizes[axis]);
				m_Changed[static_cast<size_t>(axis)] = false;
			}
		}

		UI::PropertyLabel("Anchor", "Which face stays where it is when a size changes, per axis: the -X face, the middle (both faces move) or "
			"the +X face; a click goes to the next", "Inspector.Dimensions.Anchor");
		for (int axis = 0; axis < 3; axis++)
		{
			if (axis > 0)
				ImGui::SameLine();
			const Anchor anchor = m_Anchors[static_cast<size_t>(axis)];
			UI::ButtonStyle style;
			style.Enabled = known;
			if (UI::ToolbarButton(c_AnchorProbeKeys[axis], GetAnchorIcon(axis, anchor), GetAnchorLabel(axis, anchor), GetAnchorTooltip(axis, anchor), style))
				m_Anchors[static_cast<size_t>(axis)] = Next(anchor);
		}
	}

}
