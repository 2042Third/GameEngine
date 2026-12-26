#include "UI/ComponentDrawers.h"

#include "Editor/EditorContext.h"
#include "Editor/GameUIPresets.h"
#include "Editor/PropertyEdit.h"
#include "Editor/UIRectEdit.h"
#include "UI/EditorFonts.h"
#include "UI/FieldDrag.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/RunningDrag.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Core/Log.h>
#include <Strata/GameUI/GameUIComponents.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>

#include <array>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace Strata::UI
{

	namespace
	{

		// The grid's toggles, kept while the editor runs: the person's choice applies to the next presets too.
		struct AnchorGridOptions
		{
			bool SetPivot = true;        // A preset sets the pivot to match (top-left: the pivot at the top-left corner)
			bool SnapToAnchors = false;  // A preset moves the rect onto its anchors instead of keeping it in place
		};
		AnchorGridOptions s_GridOptions;

		// The drag of a margin, a position or a size of rects of the running game.
		RunningDrag s_RunningDrag;

		// After a number field drawn with ImGui that writes `properties` of the rects: whether `value` is to be set. `shown` is the
		// value the field was given; a drag cancelled this frame puts back the one it started from, and in the running game each
		// rect's own.
		bool FinishNumberField(EditorContext& context, std::span<const Entity> entities, const ComponentInfo& info, std::string_view field,
			std::initializer_list<const PropertyInfo*> properties, float shown, bool changed, float& value)
		{
			const std::optional<PropertyValue> start = FieldDrag::TrackLastItem(shown);
			if (start)
			{
				value = std::get<float>(*start);
				changed = value != shown;
			}
			return !s_RunningDrag.Follow(context, entities, info, field, { properties.begin(), properties.size() }, changed, start.has_value()) && changed;
		}

		// After it was set: whatever ended the edit, the next one is another.
		void EndNumberField(EditorContext& context)
		{
			if (!ImGui::IsItemDeactivatedAfterEdit())
				return;
			context.GetUndoStack().BreakMerge();
			s_RunningDrag.Reset();
		}

		void Notice(const char* icon, std::string_view text, const ImVec4& color)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::TextUnformatted(icon);
			ImGui::PopStyleColor();
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_Text, GetThemeColors().TextSecondary);
			ImGui::TextWrapped("%.*s", static_cast<int>(text.size()), text.data());
			ImGui::PopStyleColor();
		}

		// The label of a row that places the rect in the drawer's own way: marked while the instance overrides one of the
		// `properties` the row edits, whose Apply to Prefab and Revert its right-click menu then offers.
		void OverridableLabel(std::string_view label, std::string_view tooltip, const std::string& probe, std::initializer_list<std::string_view> properties,
			const ComponentDrawOverrides* overrides)
		{
			std::array<std::string_view, 2> overridden = {};
			size_t count = 0;
			for (const std::string_view property : properties)
			{
				if (overrides && count < overridden.size() && overrides->IsOverridden(property))
					overridden[count++] = property;
			}
			PropertyLabelOptions options;
			options.Overridden = count > 0;
			PropertyLabel(label, tooltip, probe, options);
			if (options.Overridden)
				overrides->DrawMenu(std::span<const std::string_view>(overridden.data(), count), probe);
		}

		// A preset's picture: the parent's outline, the rect where the preset puts it and its anchors.
		void DrawPresetGlyph(ImDrawList* drawList, const ImVec2& min, const ImVec2& max, UIAnchorPreset preset, bool current, bool hovered)
		{
			const ThemeColors& colors = GetThemeColors();
			const ImVec2 size(max.x - min.x, max.y - min.y);
			const float inset = size.x * 0.18f;
			const ImVec2 parentMin(min.x + inset, min.y + inset);
			const ImVec2 parentMax(max.x - inset, max.y - inset);
			const ImVec2 parentSize(parentMax.x - parentMin.x, parentMax.y - parentMin.y);
			const float rounding = ImGui::GetStyle().FrameRounding;
			if (current || hovered)
				drawList->AddRectFilled(min, max, ImGui::GetColorU32(current ? colors.AccentMuted : colors.SelectionHovered), rounding);
			drawList->AddRect(parentMin, parentMax, ImGui::GetColorU32(colors.TextDisabled));

			const UIRectEdit::Anchors anchors = UIRectEdit::GetAnchors(preset);
			// Along a stretched axis the rect spans the parent (a little inside); at a point it is a small square there.
			ImVec2 rectMin;
			ImVec2 rectMax;
			const float mark = parentSize.x * 0.32f;
			for (int axis = 0; axis < 2; axis++)
			{
				const float start = axis == 0 ? parentMin.x : parentMin.y;
				const float span = axis == 0 ? parentSize.x : parentSize.y;
				float low = 0.0f;
				float high = 0.0f;
				if (anchors.Min[axis] != anchors.Max[axis])
				{
					low = start + span * 0.12f;
					high = start + span * 0.88f;
				}
				else
				{
					const float at = start + span * anchors.Min[axis];
					low = at - mark * anchors.Pivot[axis];
					high = low + mark;
				}
				(axis == 0 ? rectMin.x : rectMin.y) = low;
				(axis == 0 ? rectMax.x : rectMax.y) = high;
			}
			drawList->AddRectFilled(rectMin, rectMax, ImGui::GetColorU32(current ? colors.Accent : colors.TextSecondary), rounding * 0.5f);
		}

		// The preset grid: rows top, middle, bottom, stretch; columns left, center, right, stretch.
		void DrawAnchorGrid(EditorContext& context, std::span<const Entity> entities, const std::optional<UIAnchorPreset>& current)
		{
			ImGui::Checkbox("Pivot", &s_GridOptions.SetPivot);
			ItemProbe::Record("Inspector.UIRect.Anchor.Pivot");
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				UI::Tooltip("Set the pivot with the anchors (a top-left preset puts the pivot in the top-left corner)");
			ImGui::SameLine();
			ImGui::Checkbox("Position", &s_GridOptions.SnapToAnchors);
			ItemProbe::Record("Inspector.UIRect.Anchor.Position");
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				UI::Tooltip("Move the rect onto its new anchors (else it stays where it is)");

			const float cell = ImGui::GetFrameHeight() * 1.6f;
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			for (uint32_t index = 0; index < c_UIAnchorPresetCount; index++)
			{
				const UIAnchorPreset preset = static_cast<UIAnchorPreset>(index);
				if (index % 4 != 0)
					ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
				ImGui::PushID(static_cast<int>(index));
				const bool clicked = ImGui::InvisibleButton("##Preset", ImVec2(cell, cell));
				const bool hovered = ImGui::IsItemHovered();
				DrawPresetGlyph(drawList, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), preset, current && *current == preset, hovered);
				ItemProbe::Record(std::string("Inspector.UIRect.Anchor.") + UIRectEdit::GetPresetName(preset));
				if (hovered)
					UI::Tooltip(UIRectEdit::GetPresetDisplayName(preset));
				ImGui::PopID();
				if (!clicked)
					continue;
				std::string error;
				if (!UIRectEdit::ApplyPresetWithUndo(context, entities, preset, s_GridOptions.SetPivot, s_GridOptions.SnapToAnchors, &error))
					ST_WARN("UI Rect anchors: {}", error);
				ImGui::CloseCurrentPopup();
			}
		}

	}

	void DrawUIRect(EditorContext& context, const EditorCommandRegistry&, std::span<const Entity> entities, const ComponentInfo& info,
		const ComponentDrawOverrides* overrides, ComponentDrawResult& result)
	{
		const ThemeColors& colors = GetThemeColors();
		const Entity primary = entities.back();
		Scene& scene = *primary.GetScene();
		const Entity canvas = GameUIPresets::FindCanvas(primary);
		if (!canvas)
		{
			Notice(Icons::TriangleAlert, "Not on a UI canvas: the game does not draw it. Give it, or one of its parents, a UI Canvas.", colors.Warning);
			return;
		}
		if (canvas == primary)
		{
			if (GameUIPresets::FindCanvas(primary.GetParent()))
				Notice(Icons::Info, "A canvas inside another canvas is an element of the outer one: its scale settings do nothing.", colors.Info);
			else if (primary.GetComponent<UICanvasComponent>().RenderMode == UICanvasRenderMode::WorldSpace)
			{
				Notice(Icons::Info, "A canvas in the scene is its Reference Resolution in canvas units: of its rect only the Pivot counts, the point "
					"at the entity's origin.", colors.Info);
				return;
			}
			else
			{
				Notice(Icons::Info, "A root canvas fills the screen: its rect's values do nothing.", colors.Info);
				return;
			}
		}

		const UIRectComponent& rect = primary.GetComponent<UIRectComponent>();
		const UIScreen screen = UIRectEdit::GetGameScreen(context);
		const std::optional<UIRectEdit::Placement> placement = UIRectEdit::FindPlacement(scene, primary, screen);
		if (!BeginPropertyTable("UIRectDrawer"))
			return;

		PropertyLabel("Anchors", "Where the rect sits on its parent: a corner, an edge's middle, the center, or stretched along an edge or "
			"over the whole parent", "Inspector.UIRect.Anchors");
		const std::optional<UIAnchorPreset> current = UIRectEdit::FindPreset(rect);
		const std::string label = fmt::format("{}  {}", Icons::Anchor, current ? UIRectEdit::GetPresetDisplayName(*current) : "Custom");
		if (ImGui::Button(label.c_str(), ImVec2(-FLT_MIN, 0.0f)))
			ImGui::OpenPopup("UIRectAnchors");
		ItemProbe::Record("Inspector.UIRect.AnchorButton", placement.has_value(), 0, label);
		if (ImGui::BeginPopup("UIRectAnchors"))
		{
			DrawAnchorGrid(context, entities, current);
			ImGui::EndPopup();
		}

		// Along an axis every selected rect stretches, a rect is placed by its distances to the parent's edges. While one is,
		// and the selection agrees along the other axis, the rect is placed per axis here instead of by the generic Position
		// and Size rows: its position and width (height) along the axis it does not stretch.
		std::array<bool, 2> allStretched = { true, true };
		std::array<bool, 2> noneStretched = { true, true };
		for (const Entity entity : entities)
		{
			for (int axis = 0; axis < 2; axis++)
			{
				const bool stretched = UIRectEdit::IsStretched(entity.GetComponent<UIRectComponent>(), axis);
				allStretched[axis] = allStretched[axis] && stretched;
				noneStretched[axis] = noneStretched[axis] && !stretched;
			}
		}
		const PropertyInfo* positionProperty = info.FindProperty("Position");
		const PropertyInfo* sizeProperty = info.FindProperty("Size");
		const bool perAxis = placement && positionProperty && sizeProperty && (allStretched[0] || allStretched[1])
			&& (allStretched[0] || noneStretched[0]) && (allStretched[1] || noneStretched[1]);
		if (perAxis)
		{
			result.Replace("Position");
			result.Replace("Size");
		}
		if (placement)
		{
			for (int axis = 0; axis < 2; axis++)
			{
				if (allStretched[axis])
				{
					const glm::vec2 margins = UIRectEdit::GetMargins(rect, placement->Box, placement->Parent, axis);
					for (int side = 0; side < 2; side++)
					{
						const char* name = axis == 0 ? (side == 0 ? "Left" : "Right") : (side == 0 ? "Top" : "Bottom");
						const std::string probe = fmt::format("Inspector.UIRect.{}", name);
						// A margin is set through both the position and the size.
						OverridableLabel(name, "The distance from the parent's edge, in canvas units (positive: inside)", probe, { "Position", "Size" }, overrides);
						float value = margins[side];
						ImGui::SetNextItemWidth(-FLT_MIN);
						ImGui::PushID(probe.c_str());
						bool changed = ImGui::DragFloat("##Margin", &value, 0.5f, 0.0f, 0.0f, "%.1f");
						if (positionProperty && sizeProperty)
							changed = FinishNumberField(context, entities, info, name, { positionProperty, sizeProperty }, margins[side], changed, value);
						ItemProbe::Record(probe);
						if (changed)
						{
							std::string error;
							if (!UIRectEdit::SetMarginWithUndo(context, entities, axis, side == 1, value, &error))
								ST_WARN("UI Rect {}: {}", name, error);
						}
						EndNumberField(context);
						ImGui::PopID();
					}
					continue;
				}
				if (!perAxis)
					continue;
				// The pivot's offset from the anchor point, and the size, along this axis (the primary's values: an edit
				// sets every selected rect's).
				for (const PropertyInfo* property : { positionProperty, sizeProperty })
				{
					const bool position = property == positionProperty;
					const char* name = position ? (axis == 0 ? "Pos X" : "Pos Y") : (axis == 0 ? "Width" : "Height");
					const std::string probe = fmt::format("Inspector.UIRect.{}", position ? (axis == 0 ? "PosX" : "PosY") : name);
					OverridableLabel(name, position ? "The pivot's offset from the anchor point, in canvas units" : "The rect's size, in canvas units", probe,
						{ property->Name }, overrides);
					glm::vec2 value = position ? rect.Position : rect.Size;
					ImGui::SetNextItemWidth(-FLT_MIN);
					ImGui::PushID(probe.c_str());
					const float shown = value[axis];
					bool changed = ImGui::DragFloat("##Axis", &value[axis], 0.5f, 0.0f, 0.0f, "%.1f");
					changed = FinishNumberField(context, entities, info, name, { property }, shown, changed, value[axis]);
					ItemProbe::Record(probe);
					if (changed)
					{
						PropertyComponentMask components = { false, false, false, false };
						components[static_cast<size_t>(axis)] = true;
						std::string error;
						if (!SetPropertyComponentsWithUndo(context, entities, info, *property, PropertyValue(value), components, &error))
							ST_WARN("UI Rect {}: {}", name, error);
					}
					EndNumberField(context);
					ImGui::PopID();
				}
			}
		}

		// On a canvas in the scene the rect has no place on the screen (that depends on the camera): where it is on the canvas.
		const bool world = placement && placement->WorldSpace;
		PropertyLabel(world ? "On Canvas" : "On Screen", world ? "Where the rect is on its canvas in the scene: x, y, width and height in canvas units"
			: "Where the game shows the rect: x, y, width and height in pixels at the game's screen", "Inspector.UIRect.Pixels");
		const std::string pixels = placement
			? fmt::format("{:.0f}, {:.0f}   {:.0f} x {:.0f}{}", placement->Box.Min.x * placement->Scale, placement->Box.Min.y * placement->Scale,
				placement->Box.Size.x * placement->Scale, placement->Box.Size.y * placement->Scale, world ? " units" : "")
			: std::string("not laid out");
		PushFont(EditorFont::Mono);
		ImGui::TextUnformatted(pixels.c_str());
		ImGui::PopFont();
		ItemProbe::Record("Inspector.UIRect.Pixels", true, 0, pixels);
		EndPropertyTable();
	}

}
