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

	class EditorAssetManager;
	struct EditorPanelContext;

	// Makes a character that came with clips walk (animgraph.startLocomotion): the clips it stands, walks, runs and steps with,
	// already chosen by their names, each with the speed the character goes at (its feet's own until the person sets the game's)
	// and the way its feet step, and the others, of which each ticked one gets a trigger. Create makes the graph, gives it to the character of the scene (or adds one) and plays it there. Probe keys:
	// "StartLocomotion" with ".<use>" (NameCombo's; idle, walk, run, left, right, back), ".<use>.Speed" (the field), ".<use>.Motion"
	// (what its feet do), ".Size" (the character's), ".Makes" (the graph), ".Others" (the header), ".Others.Search", ".Other.<name>", ".Play" (the character), ".Problem", ".Error", ".Cancel", ".Create",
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
		// What the feet of a use's clip do; read every frame, for what has loaded meanwhile.
		struct Steps
		{
			bool Known = false;    // The clip has loaded
			bool Measured = false; // Its feet step
			float Own = 0.0f;      // How fast the character goes with it by itself, in metres per second; the usual speed when not measured
		};

		// The model's clips and the scene's characters, read again when either changed.
		void Refresh(EditorPanelContext& context);
		void FindCharacter(EditorPanelContext& context);
		void DrawForm(EditorPanelContext& context, float width);
		void DrawUses(EditorPanelContext& context, float width);
		void DrawSpeed(LocomotionStart::Use use);
		bool HasStepsAheadBesides(const EditorAssetManager& assets, LocomotionStart::Use use) const;
		void MeasureSize(EditorPanelContext& context);
		void DrawOthers(float width);
		void DrawCharacter(EditorPanelContext& context, float width);
		void DrawNotes(float width);
		std::string FindProblem(EditorPanelContext& context) const;
		bool IsPlayed(const EditorPanelContext& context) const;
		float GetSpeed(LocomotionStart::Use use) const;
		void Create(EditorPanelContext& context);
		AssetHandle FindClip(const std::string& name) const;
	private:
		bool m_Open = false;
		bool m_OpenRequested = false;
		bool m_WasEditing = false; // A field or a list was in use when the last frame ended
		AssetHandle m_Model = UUID::Null();
		AssetHandle m_Controller = UUID::Null();
		std::string m_ModelName;
		std::string m_GraphName; // Of m_Controller, else the one the graph made will have
		uint64_t m_AssetsVersion = ~0ull;
		uint64_t m_HierarchyVersion = ~0ull;
		uint64_t m_UndoVersion = ~0ull; // A character's graph or size may have changed too
		std::vector<LocomotionStart::ModelClip> m_Clips;
		std::vector<std::string> m_Names;                  // Theirs
		LocomotionStart::PerUse<std::string> m_Uses;       // The clip chosen for each; "": none
		LocomotionStart::PerUse<std::string> m_Guess;      // The one its name suggests
		LocomotionStart::PerUse<Steps> m_Steps;            // Of the clip chosen
		LocomotionStart::PerUse<std::optional<float>> m_Speeds; // What the person set, in metres per second
		LocomotionStart::PerUse<std::string> m_Misfits;    // What is wrong with the clip
		std::vector<std::string> m_Others;                 // Those ticked
		std::string m_Search;
		Character m_Character;
		uint64_t m_ContentVersion = ~0ull; // Of m_Size's measure
		std::string m_Size;                // How tall the character is: "1.8 m"; "": not known
		std::optional<bool> m_Play; // What the person chose of m_Character; none: as suggested
		std::string m_Error;
		std::vector<std::string> m_Notes; // Of the graph made: the dialog shows them instead of the form
	};

}
