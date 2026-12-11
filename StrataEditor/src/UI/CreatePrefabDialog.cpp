#include "UI/CreatePrefabDialog.h"

#include "Editor/EditorContext.h"
#include "Editor/PrefabLinks.h"
#include "UI/EditorActions.h"
#include "UI/Icons.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <utility>

namespace Strata
{

	void CreatePrefabDialog::Request(EditorContext& context, const EditorCommandRegistry& commands, std::vector<UUID> entities, std::string path,
		std::function<void(AssetHandle)> created)
	{
		const Ref<Scene> scene = context.GetActiveScene();
		if (!scene || entities.empty())
			return;
		std::vector<Entity> roots;
		roots.reserve(entities.size());
		for (const UUID id : entities)
		{
			if (const Entity entity = scene->GetEntityByUUID(id))
				roots.push_back(entity);
		}
		// While playing nothing is linked, so nothing loses its link (prefab.create says so too).
		const std::vector<PrefabLinks::ReplacedLink> replaced = context.IsPlaying() ? std::vector<PrefabLinks::ReplacedLink>()
			: PrefabLinks::FindReplaced(roots, context.GetAssetManager());
		if (replaced.empty())
		{
			Create(context, commands, entities, path, false, created);
			return;
		}
		m_Entities = std::move(entities);
		m_Path = std::move(path);
		m_Created = std::move(created);
		m_Question = PrefabLinks::Describe(replaced, PrefabLinks::GetAssetName(m_Path));
		m_OpenRequested = true;
	}

	void CreatePrefabDialog::Create(EditorContext& context, const EditorCommandRegistry& commands, const std::vector<UUID>& entities,
		const std::string& path, bool force, const std::function<void(AssetHandle)>& created)
	{
		nlohmann::json ids = nlohmann::json::array();
		for (const UUID id : entities)
			ids.push_back(UUIDToJson(id));
		nlohmann::json parameters = { { "entities", std::move(ids) }, { "path", path } };
		if (force)
			parameters["force"] = true;
		const nlohmann::json result = RunEditorCommand(context, commands, "prefab.create", parameters);
		if (!result.is_object() || !created)
			return;
		if (const std::optional<UUID> prefab = UUIDFromJson(result.value("asset", nlohmann::json())))
			created(*prefab);
	}

	void CreatePrefabDialog::Close()
	{
		ImGui::CloseCurrentPopup();
		m_Open = false;
		m_Entities.clear();
		m_Path.clear();
		m_Created = nullptr;
		m_Question.clear();
	}

	void CreatePrefabDialog::Draw(EditorContext& context, const EditorCommandRegistry& commands)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(c_PopupName);
			m_OpenRequested = false;
		}
		bool open = true;
		m_Open = UI::BeginModal(c_PopupName, "Create Prefab", &open);
		if (!m_Open)
			return;
		if (!open)
		{
			Close();
			UI::EndModal();
			return;
		}

		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float wrap = ImGui::GetFontSize() * 30.0f;
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
		ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
		ImGui::TextUnformatted(Icons::TriangleAlert);
		ImGui::PopStyleColor();
		ImGui::SameLine();
		ImGui::TextUnformatted(m_Question.c_str());
		ImGui::TextUnformatted("Make it anyway?");
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextUnformatted("Prefabs do not nest yet: the copy keeps today's values. Edit > Undo takes the prefab back with the links.");
		ImGui::PopStyleColor();
		ImGui::PopTextWrapPos();
		ImGui::Spacing();

		// Cancel, then the primary button at the right end, as the editor's other dialogs place them.
		const char* confirm = "Make It Anyway";
		const float buttons = UI::DialogButtonWidth("Cancel") + ImGui::GetStyle().ItemSpacing.x + UI::DialogButtonWidth(confirm);
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(wrap - buttons, 0.0f));
		// Escape cancels too: ImGui leaves modals open on it.
		if (UI::DialogButton("CreatePrefab.Cancel", "Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
			Close();
		ImGui::SameLine();
		if (UI::DialogButton("CreatePrefab.Confirm", confirm, true) && m_Open)
		{
			const std::vector<UUID> entities = std::move(m_Entities);
			const std::string path = std::move(m_Path);
			const std::function<void(AssetHandle)> created = std::move(m_Created);
			Close();
			Create(context, commands, entities, path, true, created);
		}
		UI::EndModal();
	}

}
