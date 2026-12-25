#include "UI/FieldDrag.h"

#include <imgui_internal.h>

#include <cfloat>
#include <utility>

namespace Strata::UI
{

	namespace
	{

		struct DragState
		{
			ImGuiID Item = 0;  // The item that holds the mouse (one of its widget's)
			ImGuiID Owner = 0; // Its widget
			PropertyValue Start;
			bool Cancelled = false; // This frame, until its widget is drawn
		};

		DragState s_Drag;

	}

	void FieldDrag::BeginFrame()
	{
		if (IsActive())
			ImGui::SetKeyOwner(ImGuiKey_Escape, s_Drag.Item);
		else
			s_Drag = {};
	}

	bool FieldDrag::IsEscapePressed()
	{
		return IsActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, s_Drag.Item);
	}

	bool FieldDrag::TakeRightClick()
	{
		if (!IsActive() || !ImGui::IsMouseClicked(ImGuiMouseButton_Right))
			return false;
		// ImGui itself closes popups on a right press, and its key owners end with the button's release, which would still open a
		// menu: so the button counts as up from here on, until it is pressed anew.
		ImGuiIO& io = ImGui::GetIO();
		io.MouseDown[ImGuiMouseButton_Right] = false;
		io.MouseClicked[ImGuiMouseButton_Right] = false;
		io.MouseClickedCount[ImGuiMouseButton_Right] = 0;
		io.MouseClickedTime[ImGuiMouseButton_Right] = -FLT_MAX; // Nor is it the first half of a double click
		io.MouseDownDuration[ImGuiMouseButton_Right] = -1.0f;
		return true;
	}

	bool FieldDrag::IsActive()
	{
		return s_Drag.Item != 0 && ImGui::GetCurrentContext()->ActiveId == s_Drag.Item && ImGui::IsMouseDown(ImGuiMouseButton_Left)
			&& !ImGui::GetIO().WantTextInput;
	}

	void FieldDrag::Cancel()
	{
		if (!IsActive())
			return;
		s_Drag.Cancelled = true;
		// The key that cancelled does nothing else, such as closing the popup the field is in.
		ImGui::SetKeyOwner(ImGuiKey_Escape, s_Drag.Item, ImGuiInputFlags_LockUntilRelease);
		ImGui::ClearActiveID();
		// The field's owner hears of the cancel from Track; ImGui would report the end of an ordinary edit, now and next frame.
		ImGui::GetCurrentContext()->DeactivatedItemData.ID = 0;
	}

	ImGuiID FieldDrag::GetDrawnActiveItem()
	{
		return ImGui::GetCurrentContext()->ActiveIdIsAlive;
	}

	std::optional<PropertyValue> FieldDrag::Track(ImGuiID owner, const PropertyValue& before, ImGuiID activeBefore)
	{
		if (s_Drag.Cancelled)
		{
			if (s_Drag.Owner != owner)
				return std::nullopt;
			return std::exchange(s_Drag, {}).Start;
		}
		const ImGuiContext& context = *ImGui::GetCurrentContext();
		const ImGuiID active = context.ActiveId;
		if (active != 0 && context.ActiveIdIsAlive == active && active != activeBefore && active != s_Drag.Item && ImGui::IsMouseDown(ImGuiMouseButton_Left))
			s_Drag = { active, owner, before, false };
		return std::nullopt;
	}

	std::optional<PropertyValue> FieldDrag::TrackLastItem(const PropertyValue& before)
	{
		return Track(ImGui::GetItemID(), before, ImGui::IsItemActive() ? 0 : ImGui::GetCurrentContext()->ActiveId);
	}

	bool FieldDrag::IsHeldBy(ImGuiID owner)
	{
		return s_Drag.Item != 0 && s_Drag.Owner == owner;
	}

}
