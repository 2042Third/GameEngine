// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (the compilation log whose entries lead to their nodes)
#pragma once

#include "Editor/AnimationGraphNavigation.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class AnimationNodeRegistry;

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

	namespace AnimationGraphValidation
	{

		// At most this many issues are reported (the last says how many more there are).
		constexpr uint32_t c_MaxIssues = 512;

		// Everything Esoterica's compilation log would list for a document, beyond the first problem compiling stops at:
		// errors for results and required inputs left unconnected in every graph (also those the root does not reach yet), for
		// the problem AnimationGraphDefinition::Compile reports when none of those explains it (a node type refusing its
		// values), and warnings for nodes whose output feeds nothing, states no transition enters (other than the entry
		// state) and parameters no node reads. Errors come first, each group in document order.
		std::vector<AnimationGraphIssue> Check(const AnimationGraphData& data, const AnimationNodeRegistry& registry);

	}

}
