#pragma once

#include "Editor/LocomotionStart.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/UUID.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	struct EditorPanelContext;

	// Makes a character that came with clips walk (animgraph.startLocomotion): the clips it stands, walks, runs and steps with,
	// already chosen by their names, each with the way and speed its feet go, and the others, of which each ticked one gets a
	// trigger. Create makes the graph, gives it to the character of the scene (or adds one) and plays it there. Probe keys:
	// "StartLocomotion" with ".<use>" (NameCombo's; idle, walk, run, left, right, back), ".<use>.Motion" (what its feet do),
	// ".Others" (the header), ".Others.Search", ".Other.<name>", ".Play" (the character), ".Problem", ".Error", ".Cancel", ".Create",
	// ".StatePerClip" and, once made with something to say, ".Note.<n>" and ".Close".
	class StartLocomotionDialog
	{
	public:
		// `controller`: the empty graph to fill; null: a new one.
		void Open(AssetHandle model, AssetHandle controller);
		void Draw(EditorPanelContext& context);
		bool IsOpen() const { return m_Open || m_OpenRequested; }

		static constexpr const char* c_Popup = "Make It Walk##StartLocomotionDialog";
	private:
		// Who plays the graph.
		struct Character
		{
			UUID Id = UUID::Null(); // Null: the scene has none
			std::string Name;
			std::string Plays;  // The other graph it has already
			float Scale = 1.0f;
		};

		// The model's clips and the scene's characters, read again when either changed.
		void Refresh(EditorPanelContext& context);
		void FindCharacter(EditorPanelContext& context);
		void DrawForm(EditorPanelContext& context, float width);
		void DrawUses(EditorPanelContext& context, float width);
		void DrawOthers(float width);
		void DrawCharacter(EditorPanelContext& context, float width);
		void DrawNotes(float width);
		std::string FindProblem(EditorPanelContext& context) const;
		void Create(EditorPanelContext& context);
		AssetHandle FindClip(const std::string& name) const;
	private:
		bool m_Open = false;
		bool m_OpenRequested = false;
		AssetHandle m_Model = UUID::Null();
		AssetHandle m_Controller = UUID::Null();
		std::string m_ModelName;
		std::string m_GraphName; // Of m_Controller
		uint64_t m_AssetsVersion = ~0ull;
		uint64_t m_HierarchyVersion = ~0ull;
		std::vector<LocomotionStart::ModelClip> m_Clips;
		std::vector<std::string> m_Names;                  // Theirs
		LocomotionStart::PerUse<std::string> m_Uses;       // The clip chosen for each; "": none
		LocomotionStart::PerUse<std::string> m_Misfits;    // What is wrong with it
		std::vector<std::string> m_Others;                 // Those ticked
		std::string m_Search;
		Character m_Character;
		std::optional<bool> m_Play; // What the person chose of m_Character; none: as suggested
		std::string m_Error;
		std::vector<std::string> m_Notes; // Of the graph made: the dialog shows them instead of the form
	};

}
