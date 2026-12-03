// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (the compilation log whose entries lead to their nodes)
#pragma once

#include "Editor/AnimationGraphNavigation.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Asset/AssetTypes.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;
	class AssetManagerBase;

	enum class AnimationGraphIssueSeverity : uint8_t
	{
		Error = 0, // The graph does not compile (or will not once the part is reached)
		Warning    // The graph compiles, but a part of it does nothing
	};

	// An entry of the graph editor's validation log: what is wrong, the document path of the part (as AnimationGraphProblem
	// paths are written) and, when the part is an item the editor shows, where it is.
	struct AnimationGraphIssue
	{
		AnimationGraphIssueSeverity Severity = AnimationGraphIssueSeverity::Error;
		std::string Message;
		std::string Path;
		std::optional<AnimationGraphNavigation::Target> Target;
	};

	// An asset a graph document names: where (the document path of the node, state or transition), through which property
	// ("Clip", or "List/2/Field" in a list, "Input0/Field" for a dynamic input's), its handle and the property's filter.
	struct AnimationGraphAssetReference
	{
		std::string Path;
		std::string Property;
		AssetHandle Handle;
		AssetType Filter = AssetType::None;

		bool operator==(const AnimationGraphAssetReference&) const = default;
	};

	namespace AnimationGraphValidation
	{

		// At most this many issues are reported (the last says how many more there are).
		constexpr uint32_t c_MaxIssues = 512;

		// Everything Esoterica's compilation log would list for a document, beyond the first problem compiling stops at:
		// errors for results and required inputs left unconnected in every graph (also those the root does not reach yet), for
		// the problem AnimationGraphDefinition::Compile reports when none of those explains it (a node type refusing its
		// values), and warnings for nodes whose output feeds nothing, states no transition enters (other than the entry
		// state) and parameters no node reads. With `assets`, also errors for asset properties naming an asset of a type the
		// registry does not accept for them (AnimationNodeRegistry::AcceptsAssetType: a clip setup where a clip is asked for
		// is fine) and warnings for those naming an asset the project does not have. Errors come first, each group in
		// document order.
		std::vector<AnimationGraphIssue> Check(const AnimationGraphData& data, const AnimationNodeRegistry& registry, const AssetManagerBase* assets = nullptr);

		// Every asset the document's nodes, states and transitions name (valid handles), in document order.
		std::vector<AnimationGraphAssetReference> FindAssetReferences(const AnimationGraphData& data, const AnimationNodeRegistry& registry);
		// What is wrong with a reference ("" when nothing): an asset the project does not have, or one of a type the
		// property does not take ("names Hero.stclip, which is a Skeleton, not an AnimationClip or AnimationClipSetup").
		std::string CheckAssetReference(const AnimationGraphAssetReference& reference, const AnimationNodeRegistry& registry, const AssetManagerBase& assets);

	}

}
