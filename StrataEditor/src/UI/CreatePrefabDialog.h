#pragma once

#include "Editor/PrefabLinks.h"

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
	// prefab replaces (PrefabLinks::FindReplaced), a question first (PrefabLinks::Describe: "'Corner / Crate (1)' is a placed
	// copy of the prefab Crate. ... Make it anyway?"; for models only, "Make the prefab?"), then prefab.create with force on
	// its confirm button. Should the links in question change while it is open (an agent places another instance there),
	// the confirm asks again about what they are then, never forcing more than the person was told. Cancel or Escape makes
	// nothing. Draw it every frame.
	class CreatePrefabDialog
	{
	public:
		// `created` is called with the new prefab once it is made (at once or after the answer).
		void Request(EditorContext& context, const EditorCommandRegistry& commands, std::vector<UUID> entities, std::string path,
			std::function<void(AssetHandle)> created);
		void Draw(EditorContext& context, const EditorCommandRegistry& commands);
		bool IsOpen() const { return m_Open || m_OpenRequested; }
		// The question asked (empty while closed), and its confirm button's label: for tests.
		const std::string& GetQuestion() const { return m_Question; }
		const char* GetConfirmLabel() const;

		// The modal's ImGui name (UI tests find its buttons as "CreatePrefab.Confirm" and "CreatePrefab.Cancel").
		static constexpr const char* c_PopupName = "Create Prefab##CreatePrefabDialog";
	private:
		static void Create(EditorContext& context, const EditorCommandRegistry& commands, const std::vector<UUID>& entities, const std::string& path,
			bool force, const std::function<void(AssetHandle)>& created);
		// The links making the prefab of `entities` replaces now (none while playing: nothing is linked).
		static std::vector<PrefabLinks::ReplacedLink> FindReplaced(EditorContext& context, const std::vector<UUID>& entities);
		// Asks about `links`.
		void Ask(std::vector<PrefabLinks::ReplacedLink> links);
		void Close();
	private:
		bool m_Open = false;
		bool m_OpenRequested = false;
		std::vector<UUID> m_Entities;
		std::string m_Path;
		std::function<void(AssetHandle)> m_Created;
		std::vector<PrefabLinks::ReplacedLink> m_Asked;
		std::string m_Question;
		std::string m_Consequence; // The secondary line: what the copies keep, and the undo
		bool m_Prefabs = false;    // Prefabs among them (not only models): a warning, "Make It Anyway"
		bool m_Changed = false;    // The links changed while the question was open: asked again
	};

}
