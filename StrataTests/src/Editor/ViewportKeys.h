#pragma once

#include "Editor/CommandJournal.h"
#include "Editor/EditorCamera.h"
#include "Editor/EditorViewport.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Panels/ViewportPanel.h"
#include "TestHelpers.h"
#include "UI/EditorPanelRegistry.h"

#include <Strata/Core/FileSystem.h>
#include <Strata/Scene/Components.h>

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <string_view>

namespace Strata::Tests
{

	// The Scene view of an editor at 1920 x 1080 in a new project (whose example script no scene uses, so Play builds
	// nothing) with an entity at the camera's target, its image hovered away from the entity's gizmo, and keys and drags as a
	// person gives them.
	class ViewportKeys
	{
	public:
		// The display's size and UI scale: 1920 x 1080 at 100% unless given (the owner's display: 2400 x 1350 at 150%).
		explicit ViewportKeys(const ImGuiHarness::Specification& specification = ImGuiHarness::Specification { ImVec2(1920.0f, 1080.0f), 1.0f })
			: m_Editor(specification)
		{
			m_Editor.Frames(1);
			const std::filesystem::path directory = CreateTemporaryDirectory("EditorKeymap") / "Keys";
			m_Editor.Run("project.create", { { "directory", FileSystem::ToUTF8(directory) }, { "name", "Keys" }, { "template", "basic3d" } });
			m_Editor.Frames(2);
			const glm::vec3 target = GetCamera().GetTarget();
			const nlohmann::json created = m_Editor.Run("entity.create", { { "name", "KeymapTarget" },
				{ "components", { { "Transform", { { "Translation", { target.x, target.y, target.z } } } } } } });
			m_Entity = created["id"];
			m_Editor.Run("selection.set", { { "entities", nlohmann::json::array({ m_Entity }) } });
			m_Panel = m_Editor.Layer->GetPanels().Get<ViewportPanel>(EditorPanels::c_Viewport);
			REQUIRE(m_Panel);
			m_Editor.Frames(2);
			Hover();
		}

		HarnessEditor& GetEditor() { return m_Editor; }
		ViewportPanel& GetPanel() { return *m_Panel; }
		EditorContext& GetContext() { return m_Editor.Context(); }
		EditorCamera& GetCamera() { return m_Editor.Context().GetViewport().GetCamera(); }
		const nlohmann::json& GetEntity() const { return m_Entity; }

		// A point of the image a fifth in from its top left: on the image, off the gizmo at its center.
		ImVec2 GetPoint() const
		{
			const ViewportImageArea& image = m_Panel->GetImageArea();
			return ImVec2(image.Min.x + image.Size.x * 0.2f, image.Min.y + image.Size.y * 0.2f);
		}

		void Hover()
		{
			m_Editor.Harness.MoveMouse(GetPoint());
			m_Editor.Frames(2);
		}

		// Presses and releases a key, with modifiers held around it.
		void Tap(ImGuiKey key, std::initializer_list<ImGuiKey> modifiers = {})
		{
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, true);
			m_Editor.Harness.SetKey(key, true);
			m_Editor.Frames(1);
			m_Editor.Harness.SetKey(key, false);
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, false);
			m_Editor.Frames(2);
		}

		// Presses the button on the image, moves the mouse in three steps and releases it; `during` runs with the button held.
		void Drag(ImGuiMouseButton button, const std::function<void()>& during = {})
		{
			const ImVec2 from = GetPoint();
			m_Editor.Harness.MoveMouse(from);
			m_Editor.Frames(1);
			m_Editor.Harness.SetMouseButton(button, true);
			m_Editor.Frames(1);
			for (int step = 1; step <= 3; step++)
			{
				m_Editor.Harness.MoveMouse(ImVec2(from.x + 12.0f * static_cast<float>(step), from.y + 8.0f * static_cast<float>(step)));
				m_Editor.Frames(1);
			}
			if (during)
				during();
			m_Editor.Harness.SetMouseButton(button, false);
			m_Editor.Frames(2);
			Hover();
		}

		// Holds modifiers around a drag of the button.
		void DragWith(ImGuiMouseButton button, std::initializer_list<ImGuiKey> modifiers)
		{
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, true);
			Drag(button);
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, false);
			m_Editor.Frames(1);
		}

		// Presses and releases the button on the image without moving, with modifiers held around it.
		void Click(ImGuiMouseButton button, std::initializer_list<ImGuiKey> modifiers = {})
		{
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, true);
			m_Editor.Harness.MoveMouse(GetPoint());
			m_Editor.Frames(1);
			m_Editor.Harness.SetMouseButton(button, true);
			m_Editor.Frames(1);
			m_Editor.Harness.SetMouseButton(button, false);
			m_Editor.Frames(1);
			for (ImGuiKey modifier : modifiers)
				m_Editor.Harness.SetKey(modifier, false);
			m_Editor.Frames(2);
		}

		bool HasRun(std::string_view command)
		{
			const std::deque<CommandJournalEntry>& entries = m_Editor.Context().GetJournal().GetEntries();
			return std::any_of(entries.begin(), entries.end(), [command](const CommandJournalEntry& entry) { return entry.Command == command; });
		}

		size_t CountEntities()
		{
			return m_Editor.Context().GetActiveScene()->GetAllEntitiesWith<IDComponent>().size();
		}
	private:
		HarnessEditor m_Editor;
		nlohmann::json m_Entity;
		ViewportPanel* m_Panel = nullptr;
	};

}
