#include "UI/CreatePrefabDialog.h"

#include "Editor/EditorContext.h"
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

	std::vector<PrefabLinks::ReplacedLink> CreatePrefabDialog::FindReplaced(EditorContext& context, const std::vector<UUID>& entities)
	{
		const Ref<Scene> scene = context.GetActiveScene();
		// While playing nothing is linked, so nothing loses its link (prefab.create says so too).
		if (!scene || context.IsPlaying())
			return {};
		std::vector<Entity> roots;
		roots.reserve(entities.size());
		for (const UUID id : entities)
		{
			if (const Entity entity = scene->GetEntityByUUID(id))
				roots.push_back(entity);
		}
		return PrefabLinks::FindReplaced(roots, context.GetAssetManager());
	}

	void CreatePrefabDialog::Request(EditorContext& context, const EditorCommandRegistry& commands, std::vector<UUID> entities, std::string path,
		std::function<void(AssetHandle)> created)
	{
		if (!context.GetActiveScene() || entities.empty())
			return;
		std::vector<PrefabLinks::ReplacedLink> replaced = FindReplaced(context, entities);
		if (replaced.empty())
		{
			Create(context, commands, entities, path, false, created);
			return;
		}
		m_Entities = std::move(entities);
		m_Path = std::move(path);
		m_Created = std::move(created);
		m_Changed = false;
		Ask(std::move(replaced));
		m_OpenRequested = true;
	}

	void CreatePrefabDialog::Ask(std::vector<PrefabLinks::ReplacedLink> links)
	{
		m_Asked = std::move(links);
		m_Question = PrefabLinks::Describe(m_Asked, m_Path);
		m_Prefabs = PrefabLinks::HasPrefabs(m_Asked);
		const bool one = m_Asked.size() == 1;
		if (m_Prefabs)
		{
			m_Consequence = fmt::format("Prefabs do not nest yet, so {} the values {} now. Edit > Undo removes the new prefab and links {} again.",
				one ? "the copy keeps" : "the copies keep", one ? "it has" : "they have", one ? "it" : "them");
		}
		else
		{
			m_Consequence = fmt::format("This is how a prefab of a model is made: it holds the model as it is now. Edit > Undo removes the new prefab "
				"and links {} again.", one ? "the placed model" : "the placed models");
		}
	}

	const char* CreatePrefabDialog::GetConfirmLabel() const
	{
		return m_Prefabs ? "Make It Anyway" : "Make Prefab";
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
		m_Asked.clear();
		m_Question.clear();
		m_Consequence.clear();
		m_Prefabs = false;
		m_Changed = false;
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
		if (m_Changed)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
			ImGui::TextUnformatted("What the entities hold changed while this was open: the question above is about them now.");
			ImGui::PopStyleColor();
		}
		ImGui::TextUnformatted(m_Prefabs ? "Make it anyway?" : "Make the prefab?");
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextUnformatted(m_Consequence.c_str());
		ImGui::PopStyleColor();
		ImGui::PopTextWrapPos();
		ImGui::Spacing();

		// Cancel, then the primary button at the right end, as the editor's other dialogs place them.
		const char* confirm = GetConfirmLabel();
		const float buttons = UI::DialogButtonWidth("Cancel") + ImGui::GetStyle().ItemSpacing.x + UI::DialogButtonWidth(confirm);
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(wrap - buttons, 0.0f));
		// Escape cancels too: ImGui leaves modals open on it.
		if (UI::DialogButton("CreatePrefab.Cancel", "Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
			Close();
		ImGui::SameLine();
		if (UI::DialogButton("CreatePrefab.Confirm", confirm, true) && m_Open)
		{
			// The links as they are now: force drops only those the person was told about.
			std::vector<PrefabLinks::ReplacedLink> replaced = FindReplaced(context, m_Entities);
			if (!replaced.empty() && !PrefabLinks::IsSameAs(replaced, m_Asked))
			{
				m_Changed = true;
				Ask(std::move(replaced));
				UI::EndModal();
				return;
			}
			const bool force = !replaced.empty();
			const std::vector<UUID> entities = std::move(m_Entities);
			const std::string path = std::move(m_Path);
			const std::function<void(AssetHandle)> created = std::move(m_Created);
			Close();
			Create(context, commands, entities, path, force, created);
		}
		UI::EndModal();
	}

}
