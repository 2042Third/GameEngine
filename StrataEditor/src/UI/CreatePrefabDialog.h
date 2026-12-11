#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/UUID.h>

#include <functional>
#include <string>
#include <vector>

namespace Strata
{

	class EditorCommandRegistry;
	class EditorContext;

	// Making a prefab from the UI (the Hierarchy's and the Scene view's Create Prefab, entities dropped on the Content
	// Browser): prefab.create at once, or, when the entities hold instances of other prefabs or models whose links the new
	// prefab replaces (PrefabLinks::FindReplaced), a question first ("Crate (1) is an instance of Crate. Corner will hold a
	// copy that no longer follows Crate. Make it anyway?"), then prefab.create with force on "Make It Anyway". Cancel or
	// Escape makes nothing. Draw it every frame.
	class CreatePrefabDialog
	{
	public:
		// `created` is called with the new prefab once it is made (at once or after the answer).
		void Request(EditorContext& context, const EditorCommandRegistry& commands, std::vector<UUID> entities, std::string path,
			std::function<void(AssetHandle)> created);
		void Draw(EditorContext& context, const EditorCommandRegistry& commands);
		bool IsOpen() const { return m_Open || m_OpenRequested; }
		// The question asked (empty while closed): for tests.
		const std::string& GetQuestion() const { return m_Question; }

		// The modal's ImGui name (UI tests find its buttons as "CreatePrefab.Confirm" and "CreatePrefab.Cancel").
		static constexpr const char* c_PopupName = "Create Prefab##CreatePrefabDialog";
	private:
		static void Create(EditorContext& context, const EditorCommandRegistry& commands, const std::vector<UUID>& entities, const std::string& path,
			bool force, const std::function<void(AssetHandle)>& created);
		void Close();
	private:
		bool m_Open = false;
		bool m_OpenRequested = false;
		std::vector<UUID> m_Entities;
		std::string m_Path;
		std::function<void(AssetHandle)> m_Created;
		std::string m_Question;
	};

}
