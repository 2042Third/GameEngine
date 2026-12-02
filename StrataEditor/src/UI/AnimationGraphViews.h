// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (control parameter editor with preview values, property grid, compilation log)
#pragma once

#include "Editor/AnimationGraphValidation.h"
#include "UI/AnimationGraphEditor.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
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

	// A text field whose edit is committed once, when it ends (Enter or the field left), so that typing a name is one undo
	// step: the text being typed is kept here meanwhile.
	class AnimationGraphTextEdit
	{
	public:
		// Draws the field for `value` under `key` (unique among the fields drawn with this object); true once an edit that
		// changed the text ends, with the text in outText.
		bool Draw(const char* id, const std::string& key, const std::string& value, std::string& outText);
	private:
		std::string m_Key;
		std::string m_Buffer;
		std::string m_Scratch;
	};

	// The Parameters panel's contents (Esoterica's control parameter editor): the document's parameters in a table (name,
	// type, default, group; one setParameters edit per finished change) with a preview value per parameter, kept in the
	// editor state (AnimationGraphEditorState::GetPreviewValues), never in the document.
	class AnimationGraphParametersView
	{
	public:
		void Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene);
	private:
		void Request(std::vector<AnimationGraphParameter> parameters);
	private:
		AnimationGraphTextEdit m_Text;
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
		void Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, Scene& scene);
	private:
		struct PendingEdit
		{
			std::string Action;
			nlohmann::json Parameters;
		};

		void DrawNode(const AnimationGraphDocument& document, const AnimationGraphNode& node, Scene& scene);
		void DrawState(const AnimationGraphDocument& document, const AnimationStateMachine& machine, const AnimationGraphState& state, Scene& scene);
		void DrawTransition(const AnimationGraphDocument& document, const AnimationStateMachine& machine, const AnimationGraphTransition& transition, Scene& scene);
		// Rows of properties; a finished change calls `commit` with {name: value}.
		void DrawPropertyRows(std::string_view key, std::span<const AnimationNodePropertyDescriptor> properties, std::span<const PropertyValue> values,
			const AnimationGraphData& data, Scene& scene, const std::function<void(nlohmann::json)>& commit);
		// The list properties; a change calls `commit` with {listName: [items]}.
		void DrawLists(std::string_view key, std::span<const AnimationNodeListDescriptor> lists, std::span<const AnimationGraphList> values,
			const AnimationGraphData& data, Scene& scene, const std::function<void(nlohmann::json)>& commit);
		void Request(std::string action, nlohmann::json parameters);
	private:
		AnimationGraphTextEdit m_Text;
		std::string m_ValueKey;
		PropertyValue m_Value;
		std::optional<PendingEdit> m_Pending;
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
