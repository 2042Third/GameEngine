// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (control parameter editor with preview values, property grid, compilation log)
#pragma once

#include "Editor/AnimationGraphEdit.h"
#include "Editor/AnimationGraphMovement.h"
#include "Editor/AnimationGraphValidation.h"
#include "UI/AnimationGraphEditor.h"
#include "UI/Widgets.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Asset/AssetTypes.h>
#include <Strata/Reflection/Property.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class Scene;
	class Skeleton;

	// The Parameters panel's contents (Esoterica's control parameter editor): the document's parameters in a table (name,
	// type, default, group; one setParameters edit per finished change) with a preview value per parameter, kept in the
	// editor state (AnimationGraphEditorState::GetPreviewValues), never in the document. A rename renames the properties
	// that name the parameter in the same edit; deleting a parameter that properties name asks first, and clears them.
	class AnimationGraphParametersView
	{
	public:
		void Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene);
	private:
		// Asks for setParameters with these parameters and the options given ("renamed", "clearUses").
		void Request(std::vector<AnimationGraphParameter> parameters, nlohmann::json options = nlohmann::json::object());
		void DrawDeleteQuestion(const AnimationGraphData& data);
		// What a Float follows while the game sets no value (AnimationGraphParameter::Fill).
		void DrawFill(const AnimationGraphData& data, size_t row, const std::string& key);
	private:
		UI::CommitTextField m_Text;
		// The parameter whose deletion is asked about, and the properties that name it.
		std::string m_DeleteName;
		std::vector<AnimationGraphEdit::Reference> m_DeleteUses;
		bool m_OpenDeleteQuestion = false;
		std::string m_ValueKey; // A default being dragged: its row and the value shown meanwhile
		PropertyValue m_Value;
		std::optional<nlohmann::json> m_Pending;
		uint64_t m_SyncedVersion = ~0ull;
	};

	// The Properties panel's contents (Esoterica's property grid): the selected node's name, properties (from its type's
	// descriptors: parameters, bone masks and enums as lists of their choices, the rest through the inspector's widgets;
	// properties another property turns off show why, AnimationNodePropertyDescriptor::InactiveReason), dynamic inputs with
	// their properties and list properties; a state's name, properties and lists and whether it is the entry state; a
	// transition's ends, properties and lists. Every finished change is one edit (setNodeProperties, setTransition,
	// setEntryState); a drag shows its value and commits when it ends.
	class AnimationGraphPropertiesView
	{
	public:
		// `skeleton` is the one properties that name a joint pick from (UI::NameCombo of its joints); without one they are
		// text fields.
		void Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene, const Ref<const Skeleton>& skeleton = nullptr);
	private:
		struct PendingEdit
		{
			std::string Action;
			nlohmann::json Parameters;
		};

		void DrawSelection(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene);
		void DrawNode(const AnimationGraphDocument& document, const AnimationGraphNode& node, Scene& scene);
		// How fast a Clip node that matches the ground plays, for the character of the scene that plays the graph.
		void DrawMatchedSpeed(const std::string& key, const AnimationGraphNode& node, Scene& scene);
		void DrawState(const AnimationGraphDocument& document, const AnimationStateMachine& machine, const AnimationGraphState& state, Scene& scene);
		void DrawTransition(const AnimationGraphDocument& document, const AnimationStateMachine& machine, const AnimationGraphTransition& transition, Scene& scene);
		// Rows of properties; a finished change calls `commit` with {name: value}. Asset pickers take what the registry accepts
		// for their filter (AnimationNodeRegistry::GetAcceptedAssetTypes: clip setups where a clip is asked for).
		void DrawPropertyRows(std::string_view key, std::span<const AnimationNodePropertyDescriptor> properties, std::span<const PropertyValue> values,
			const AnimationGraphData& data, const AnimationNodeRegistry& registry, Scene& scene, const std::function<void(nlohmann::json)>& commit);
		// The list properties; a change calls `commit` with {listName: [items]}.
		void DrawLists(std::string_view key, std::span<const AnimationNodeListDescriptor> lists, std::span<const AnimationGraphList> values,
			const AnimationGraphData& data, const AnimationNodeRegistry& registry, Scene& scene, const std::function<void(nlohmann::json)>& commit);
		void Request(std::string action, nlohmann::json parameters);
		// What a registry accepts for an asset filter, worked out once (the rows draw every frame; types are accepted when
		// modules register, before anything draws).
		std::span<const AssetType> FindAcceptedAssetTypes(const AnimationNodeRegistry& registry, AssetType filter);
	private:
		struct AcceptedAssetTypes
		{
			const AnimationNodeRegistry* Registry = nullptr;
			AssetType Filter = AssetType::None;
			std::vector<AssetType> Types;
		};

		UI::CommitTextField m_Text;
		std::string m_ValueKey;
		PropertyValue m_Value;
		std::optional<PendingEdit> m_Pending;
		std::vector<AcceptedAssetTypes> m_AcceptedAssetTypes;
		const Skeleton* m_Skeleton = nullptr; // The joints offered, during Draw only
		AssetHandle m_Controller = UUID::Null();
		AnimationGraphMovement::CharacterFinder m_Characters; // Who plays it
	};

	// The Validation panel's contents (Esoterica's compilation log): what AnimationGraphValidation::Check finds, errors
	// first, each entry a link to its node, state or transition (the Graph view goes there and selects it). Built once per
	// document version; long logs draw through ImGuiListClipper.
	class AnimationGraphValidationView
	{
	public:
		void Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document);
		const std::vector<AnimationGraphIssue>& GetIssues() const { return m_Issues; }
	private:
		std::vector<AnimationGraphIssue> m_Issues;
		uint32_t m_Errors = 0;
		uint64_t m_Version = ~0ull;
		const AnimationGraphData* m_Data = nullptr;
	};

}
