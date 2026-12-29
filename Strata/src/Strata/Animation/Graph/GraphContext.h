// Derived from Esoterica (MIT, c99a946): Code/Engine/Animation/Graph/Animation_RuntimeGraph_Context.h
#pragma once

#include "Strata/Animation/Graph/AnimationGraphTypes.h"
#include "Strata/Animation/Graph/BoneMaskTask.h"
#include "Strata/Animation/Graph/SampledEvents.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Strata
{

	class AnimationGraphBinding;
	class AnimationGraphDefinition;
	class CachedPoseStore;
	class GraphNode;
	class PoseTaskList;
	class Skeleton;
	struct RootMotionSetup;

	// Whether a node's output belongs to the state the graph is in, or to one it is leaving (a transition's source).
	enum class BranchState : uint8_t
	{
		Active = 0,
		Inactive
	};

	// The layer a node updates in: what the layer blend node above it set up for its layer's input, and what nodes inside
	// the layer change (a state machine layer's states set the weights). Without a layer the context's Layer is null.
	struct GraphLayerContext
	{
		BoneMaskTaskList LayerMaskTaskList; // Empty: every joint fully weighted
		float LayerWeight = 1.0f;
		float RootMotionLayerWeight = 1.0f;
		bool IsAdditive = false;

		void Reset()
		{
			LayerMaskTaskList.Reset();
			LayerWeight = 1.0f;
			RootMotionLayerWeight = 1.0f;
			IsAdditive = false;
		}
	};

	// The current value of a graph parameter (the fields of its type are used).
	struct GraphParameterValue
	{
		float Float = 0.0f;
		bool Bool = false;
		AnimationID ID = c_NoAnimationID;
		glm::vec3 Vector = glm::vec3(0.0f);
		AnimationTarget Target;

		bool operator==(const GraphParameterValue&) const = default;
	};

	// A pose an instance keeps across updates (CachedPoseStore, Graph/CachedPose.h).
	using CachedPoseID = int16_t;
	constexpr CachedPoseID c_NoCachedPose = -1;

	using GraphProbeIndex = int16_t;
	constexpr GraphProbeIndex c_NoGraphProbe = -1;

	// A ray a node needs cast into the world before its post-physics tasks run (foot IK's ground probes). Nodes request
	// probes during the update (in a job), in the world of the update's WorldTransform; the animation system casts them on
	// the main thread after physics, carried along with the animator to where the frame draws it (the post-physics stage's
	// world transform), and gives the instance the results; the node's post-physics task reads them by the index the
	// request returned.
	struct GraphProbeRequest
	{
		glm::vec3 Origin = glm::vec3(0.0f); // World space
		glm::vec3 Direction = glm::vec3(0.0f, -1.0f, 0.0f); // World space, unit length
		float MaxDistance = 1.0f;
		uint32_t LayerMask = 0xFFFFFFFFu; // The collision layers the ray hits
		GraphNodeIndex Node = c_NoGraphNode;
		// A ray that matters only by what an earlier one found: when probe `After` (requested before it by the same node) hit
		// something within AfterDistance, or was not cast for such a reason itself, it is not cast: a miss that cost nothing.
		GraphProbeIndex After = c_NoGraphProbe;
		float AfterDistance = 0.0f;
	};

	struct GraphProbeResult
	{
		bool Hit = false;
		glm::vec3 Position = glm::vec3(0.0f); // World space
		glm::vec3 Normal = glm::vec3(0.0f, 1.0f, 0.0f);
		float Distance = 0.0f;

		bool operator==(const GraphProbeResult&) const = default;
	};

	// The probes of one update of one instance. Its capacity is fixed when the instance is made (the definition's bound):
	// requests past it are refused (c_NoGraphProbe) and counted. Results start as misses each update.
	class GraphProbeBuffer
	{
	public:
		explicit GraphProbeBuffer(uint32_t capacity = 0)
		{
			m_Requests.reserve(capacity);
			m_Results.reserve(capacity);
			m_Capacity = capacity;
		}

		void Reset()
		{
			m_Requests.clear();
			m_Results.clear();
			m_Refused = 0;
		}

		GraphProbeIndex Request(const GraphProbeRequest& request)
		{
			if (m_Requests.size() >= m_Capacity)
			{
				m_Refused++;
				return c_NoGraphProbe;
			}
			m_Requests.push_back(request);
			m_Results.push_back(GraphProbeResult());
			return static_cast<GraphProbeIndex>(m_Requests.size() - 1);
		}

		uint32_t GetCapacity() const { return m_Capacity; }
		uint32_t GetRefusedCount() const { return m_Refused; }

		// Where the buffer stands, and dropping the requests (and refusals) after it: the probes of a layer whose tasks
		// were dropped (PoseTaskList::Rollback), so no ray is cast for a task that will not run. Only during the update.
		struct Marker
		{
			uint32_t Count = 0;
			uint32_t Refused = 0;
		};
		Marker GetMarker() const { return Marker { static_cast<uint32_t>(m_Requests.size()), m_Refused }; }
		void Rollback(const Marker& marker)
		{
			if (marker.Count < m_Requests.size())
			{
				m_Requests.resize(marker.Count);
				m_Results.resize(marker.Count);
			}
			if (marker.Refused < m_Refused)
				m_Refused = marker.Refused;
		}
		std::span<const GraphProbeRequest> GetRequests() const { return m_Requests; }
		std::span<const GraphProbeResult> GetResults() const { return m_Results; }
		// The results, one per request, for whoever casts the rays.
		std::span<GraphProbeResult> GetResults() { return m_Results; }
	private:
		std::vector<GraphProbeRequest> m_Requests;
		std::vector<GraphProbeResult> m_Results;
		uint32_t m_Capacity = 0;
		uint32_t m_Refused = 0;
	};

	// What nodes read and write while an instance updates: the update's id and time step, the skeleton and its binding,
	// how root motion is measured (or null), the world transform (and its inverse), the parameters, the task list they
	// register pose tasks into, the buffers they emit events and request probes into, the branch and layer they are in,
	// and every node of the instance by index (a transition's conditions read the state they leave). The instance owns it;
	// nodes change Branch and Layer only for their inputs' updates and restore them.
	struct GraphContext
	{
		const AnimationGraphDefinition* Definition = nullptr;
		const Skeleton* AnimatedSkeleton = nullptr;
		const AnimationGraphBinding* Binding = nullptr;
		// The skeleton's root motion setup while the animator applies root motion (AnimationGraphInstance::SetRootMotion):
		// clips then report their root's motion and hold it out of their poses. Null: poses keep the root's motion and
		// nodes report none.
		const RootMotionSetup* RootMotion = nullptr;
		uint32_t UpdateID = 0;
		float DeltaTime = 0.0f;
		BranchState Branch = BranchState::Active;
		AnimationTransform WorldTransform; // The animator's entity in the world (with its uniform scale), before physics
		AnimationTransform WorldTransformInverse;
		std::span<GraphParameterValue> Parameters;
		std::span<GraphNode* const> Nodes;
		PoseTaskList* Tasks = nullptr;
		SampledEventBuffer* Events = nullptr;
		GraphProbeBuffer* Probes = nullptr;
		GraphLayerContext* Layer = nullptr;
		// The instance's cached poses (nodes create and destroy theirs: Graph/CachedPose.h).
		CachedPoseStore* CachedPoses = nullptr;
		// The nodes updated in this update, in order (debug views); its capacity is the node count, so it never allocates.
		std::vector<GraphNodeIndex>* ActiveNodes = nullptr;

		bool IsInLayer() const { return Layer != nullptr; }
		// An empty range where the next event will go.
		SampledEventRange GetEmptySampledEventRange() const { return Events ? Events->GetEmptyRange() : SampledEventRange(); }
		GraphProbeIndex RequestProbe(const GraphProbeRequest& request) { return Probes ? Probes->Request(request) : c_NoGraphProbe; }
		// A node of the instance by index, or null.
		GraphNode* GetNode(GraphNodeIndex index) const
		{
			return index >= 0 && static_cast<size_t>(index) < Nodes.size() ? Nodes[static_cast<size_t>(index)] : nullptr;
		}
		void TrackActiveNode(GraphNodeIndex node)
		{
			if (ActiveNodes && ActiveNodes->size() < ActiveNodes->capacity())
				ActiveNodes->push_back(node);
		}
	};

}
