// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (the compilation log whose entries lead to their nodes)
#include "Editor/AnimationGraphValidation.h"

#include "Editor/AnimationGraphEdit.h"

#include <Strata/Animation/Graph/AnimationGraphDefinition.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Asset/AssetManager.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <span>
#include <unordered_set>

namespace Strata
{

	namespace
	{

		std::string Join(std::string_view prefix, std::string_view id)
		{
			if (prefix.empty())
				return std::string(id);
			return std::string(prefix) + "/" + std::string(id);
		}

		// The document path of every flow graph ("" for the root graph, "Locomotion/Walk" for a state's graph), as the compiler
		// writes them; graphs no machine reaches keep "".
		std::vector<std::string> GetGraphPaths(const AnimationGraphData& data)
		{
			std::vector<std::string> paths(data.Graphs.size());
			std::vector<uint32_t> pending = { 0 };
			std::vector<bool> visited(data.Graphs.size(), false);
			while (!pending.empty())
			{
				const uint32_t graph = pending.back();
				pending.pop_back();
				if (graph >= data.Graphs.size() || visited[graph])
					continue;
				visited[graph] = true;
				for (const AnimationGraphNode& node : data.Graphs[graph].Nodes)
				{
					if (node.StateMachine < 0 || static_cast<size_t>(node.StateMachine) >= data.StateMachines.size())
						continue;
					const std::string nodePath = Join(paths[graph], node.Id);
					const AnimationStateMachine& machine = data.StateMachines[static_cast<size_t>(node.StateMachine)];
					for (const AnimationGraphState& state : machine.States)
					{
						if (state.Graph < paths.size())
						{
							paths[state.Graph] = Join(nodePath, state.Id);
							pending.push_back(state.Graph);
						}
					}
					for (const AnimationGraphTransition& transition : machine.Transitions)
					{
						if (transition.Graph < paths.size())
						{
							paths[transition.Graph] = Join(nodePath, transition.Id);
							pending.push_back(transition.Graph);
						}
					}
				}
			}
			return paths;
		}

		void CollectParameters(std::span<const AnimationNodePropertyDescriptor> properties, std::span<const PropertyValue> values,
			std::unordered_set<std::string>& outUsed)
		{
			for (size_t index = 0; index < properties.size() && index < values.size(); index++)
			{
				if (properties[index].Role != AnimationPropertyRole::Parameter)
					continue;
				if (const std::string* name = std::get_if<std::string>(&values[index]); name && !name->empty())
					outUsed.insert(*name);
			}
		}

		void CollectListParameters(std::span<const AnimationNodeListDescriptor> lists, std::span<const AnimationGraphList> values,
			std::unordered_set<std::string>& outUsed)
		{
			for (size_t list = 0; list < lists.size() && list < values.size(); list++)
			{
				for (const std::vector<PropertyValue>& item : values[list].Items)
					CollectParameters(lists[list].Fields, item, outUsed);
			}
		}

		// The valid handles of asset properties among `values` (named `prefix` + the property's name).
		void CollectAssets(std::span<const AnimationNodePropertyDescriptor> properties, std::span<const PropertyValue> values, const std::string& path,
			const std::string& prefix, std::vector<AnimationGraphAssetReference>& outReferences)
		{
			for (size_t index = 0; index < properties.size() && index < values.size(); index++)
			{
				if (properties[index].Info.Type != PropertyType::Asset)
					continue;
				if (const UUID* handle = std::get_if<UUID>(&values[index]); handle && handle->IsValid())
					outReferences.push_back({ path, prefix + properties[index].Info.Name, *handle, properties[index].Info.AssetFilter });
			}
		}

		void CollectListAssets(std::span<const AnimationNodeListDescriptor> lists, std::span<const AnimationGraphList> values, const std::string& path,
			std::vector<AnimationGraphAssetReference>& outReferences)
		{
			for (size_t list = 0; list < lists.size() && list < values.size(); list++)
			{
				for (size_t item = 0; item < values[list].Items.size(); item++)
					CollectAssets(lists[list].Fields, values[list].Items[item], path, fmt::format("{}/{}/", lists[list].Name, item), outReferences);
			}
		}

		std::string DescribeNode(const AnimationGraphNode& node, const AnimationNodeDescriptor* descriptor)
		{
			if (!node.Name.empty())
				return node.Name;
			return descriptor && !descriptor->DisplayName.empty() ? descriptor->DisplayName : node.Id;
		}

	}

	namespace AnimationGraphValidation
	{

		std::vector<AnimationGraphAssetReference> FindAssetReferences(const AnimationGraphData& data, const AnimationNodeRegistry& registry)
		{
			std::vector<AnimationGraphAssetReference> references;
			const std::vector<std::string> paths = GetGraphPaths(data);
			for (uint32_t graph = 0; graph < data.Graphs.size(); graph++)
			{
				for (const AnimationGraphNode& node : data.Graphs[graph].Nodes)
				{
					const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
					if (!descriptor)
						continue;
					const std::string path = Join(paths[graph], node.Id);
					CollectAssets(descriptor->Properties, node.Properties, path, {}, references);
					CollectListAssets(descriptor->Lists, node.Lists, path, references);
					if (descriptor->DynamicInputs)
					{
						for (size_t input = 0; input < node.DynamicInputProperties.size(); input++)
							CollectAssets(descriptor->DynamicInputs->Properties, node.DynamicInputProperties[input], path,
								descriptor->DynamicInputs->GetPinName(static_cast<uint32_t>(input)) + "/", references);
					}
					if (node.StateMachine < 0 || static_cast<size_t>(node.StateMachine) >= data.StateMachines.size())
						continue;
					const AnimationStateMachine& machine = data.StateMachines[static_cast<size_t>(node.StateMachine)];
					for (const AnimationGraphState& state : machine.States)
					{
						CollectAssets(descriptor->StateProperties, state.Properties, Join(path, state.Id), {}, references);
						CollectListAssets(descriptor->StateLists, state.Lists, Join(path, state.Id), references);
					}
					for (const AnimationGraphTransition& transition : machine.Transitions)
					{
						CollectAssets(descriptor->TransitionProperties, transition.Properties, Join(path, transition.Id), {}, references);
						CollectListAssets(descriptor->TransitionLists, transition.Lists, Join(path, transition.Id), references);
					}
				}
			}
			return references;
		}

		std::string CheckAssetReference(const AnimationGraphAssetReference& reference, const AnimationNodeRegistry& registry, const AssetManagerBase& assets)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(reference.Handle);
			if (!metadata)
				return fmt::format("'{}' names the asset {}, which the project does not have", reference.Property, reference.Handle.ToString());
			if (registry.AcceptsAssetType(reference.Filter, metadata->Type))
				return {};
			std::string accepted;
			const std::vector<AssetType> types = registry.GetAcceptedAssetTypes(reference.Filter);
			for (size_t index = 0; index < types.size(); index++)
				accepted += fmt::format("{}{}", index == 0 ? "" : index + 1 == types.size() ? " or " : ", ", AssetTypeToString(types[index]));
			return fmt::format("'{}' names {}, which is a {}, not a {}", reference.Property, metadata->Path, AssetTypeToString(metadata->Type), accepted);
		}

		std::vector<AnimationGraphIssue> Check(const AnimationGraphData& data, const AnimationNodeRegistry& registry, const AssetManagerBase* assets)
		{
			std::vector<AnimationGraphIssue> errors;
			std::vector<AnimationGraphIssue> warnings;
			const std::vector<std::string> paths = GetGraphPaths(data);
			std::unordered_set<std::string> usedParameters;
			auto add = [&data](std::vector<AnimationGraphIssue>& list, AnimationGraphIssueSeverity severity, std::string message, std::string path)
			{
				std::optional<AnimationGraphNavigation::Target> target = AnimationGraphNavigation::ResolvePath(data, path);
				list.push_back({ severity, std::move(message), std::move(path), std::move(target) });
			};

			for (uint32_t graph = 0; graph < data.Graphs.size(); graph++)
			{
				const AnimationFlowGraph& flow = data.Graphs[graph];
				// The compiler's messages, so that its own problem is recognized below.
				for (const AnimationPinDescriptor& result : AnimationGraphEdit::GetGraphResults(data, registry, graph))
				{
					const bool linked = std::any_of(flow.Links.begin(), flow.Links.end(), [&result](const AnimationGraphLink& link)
					{
						return link.To == AnimationGraphData::c_ResultNode && link.Pin == result.Name;
					});
					if (result.Required && !linked)
						add(errors, AnimationGraphIssueSeverity::Error, fmt::format("the result '{}' is not connected", result.Name), Join(paths[graph], AnimationGraphData::c_ResultNode));
				}
				for (const AnimationGraphNode& node : flow.Nodes)
				{
					const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
					const std::string path = Join(paths[graph], node.Id);
					if (!descriptor)
						continue;
					for (uint32_t input = 0; input < descriptor->GetInputCount(node.DynamicInputs); input++)
					{
						const std::string name = descriptor->GetInputName(input);
						const std::optional<AnimationNodeDescriptor::ResolvedPin> pin = descriptor->FindInput(name, node.DynamicInputs);
						const bool linked = std::any_of(flow.Links.begin(), flow.Links.end(), [&](const AnimationGraphLink& link) { return link.To == node.Id && link.Pin == name; });
						if (pin && pin->Required && !linked)
							add(errors, AnimationGraphIssueSeverity::Error, fmt::format("the input '{}' is not connected", name), path);
					}
					const bool feeds = std::any_of(flow.Links.begin(), flow.Links.end(), [&node](const AnimationGraphLink& link) { return link.From == node.Id; });
					if (!feeds)
						add(warnings, AnimationGraphIssueSeverity::Warning, fmt::format("'{}' feeds nothing: its output is not linked", DescribeNode(node, descriptor)), path);

					CollectParameters(descriptor->Properties, node.Properties, usedParameters);
					CollectListParameters(descriptor->Lists, node.Lists, usedParameters);
					if (descriptor->DynamicInputs)
					{
						for (const std::vector<PropertyValue>& values : node.DynamicInputProperties)
							CollectParameters(descriptor->DynamicInputs->Properties, values, usedParameters);
					}
					if (node.StateMachine < 0 || static_cast<size_t>(node.StateMachine) >= data.StateMachines.size())
						continue;
					const AnimationStateMachine& machine = data.StateMachines[static_cast<size_t>(node.StateMachine)];
					for (const AnimationGraphState& state : machine.States)
					{
						CollectParameters(descriptor->StateProperties, state.Properties, usedParameters);
						CollectListParameters(descriptor->StateLists, state.Lists, usedParameters);
						const bool entered = state.Id == machine.EntryState
							|| std::any_of(machine.Transitions.begin(), machine.Transitions.end(), [&state](const AnimationGraphTransition& transition) { return transition.To == state.Id; });
						if (!entered)
							add(warnings, AnimationGraphIssueSeverity::Warning, fmt::format("no transition enters the state '{}'", state.Name), Join(path, state.Id));
					}
					for (const AnimationGraphTransition& transition : machine.Transitions)
					{
						CollectParameters(descriptor->TransitionProperties, transition.Properties, usedParameters);
						CollectListParameters(descriptor->TransitionLists, transition.Lists, usedParameters);
					}
				}
			}

			for (const AnimationGraphParameter& parameter : data.Parameters)
			{
				if (!usedParameters.contains(parameter.Name))
					add(warnings, AnimationGraphIssueSeverity::Warning, fmt::format("no node reads the parameter '{}'", parameter.Name), "Parameters/" + parameter.Name);
			}

			// Assets of a type their property does not take (the node plays nothing), and assets the project lacks.
			if (assets)
			{
				for (const AnimationGraphAssetReference& reference : FindAssetReferences(data, registry))
				{
					std::string problem = CheckAssetReference(reference, registry, *assets);
					if (problem.empty())
						continue;
					const bool missing = !assets->IsHandleValid(reference.Handle);
					add(missing ? warnings : errors, missing ? AnimationGraphIssueSeverity::Warning : AnimationGraphIssueSeverity::Error, std::move(problem), reference.Path);
				}
			}

			// What compiling finds beyond unconnected pins (a node type refusing its values, a cycle).
			AnimationGraphProblem problem;
			if (!AnimationGraphDefinition::Compile(data, registry, &problem))
			{
				const bool known = std::any_of(errors.begin(), errors.end(), [&problem](const AnimationGraphIssue& issue) { return issue.Path == problem.Path && issue.Message == problem.Message; });
				if (!known)
					add(errors, AnimationGraphIssueSeverity::Error, problem.Message, problem.Path);
			}

			std::vector<AnimationGraphIssue> issues = std::move(errors);
			issues.insert(issues.end(), std::make_move_iterator(warnings.begin()), std::make_move_iterator(warnings.end()));
			if (issues.size() > c_MaxIssues)
			{
				const size_t more = issues.size() - (c_MaxIssues - 1);
				issues.resize(c_MaxIssues - 1);
				issues.push_back({ AnimationGraphIssueSeverity::Warning, fmt::format("{} more issues are not listed", more), {}, std::nullopt });
			}
			return issues;
		}

	}

}
