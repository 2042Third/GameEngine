#pragma once

#include "Strata/Animation/Graph/AnimationGraphData.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/PoseTask.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Core/Base.h"

#include <nlohmann/json.hpp>

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata::Tests
{

	// Runs an animation graph on a skeleton without a scene, as the animation system will: each Update is one graph update
	// (nodes register tasks and emit events) followed by both task stages into a pool of the harness's own; the pose is
	// GetPose(). Streams test their node families with it:
	//   GraphTestHarness harness(GraphContentJson({ NodeJson("clip", "Clip", {...}) }, { LinkJson("clip", "$Result", "Pose") }),
	//       CreateArmSkeleton(), GetTestNodeRegistry());
	//   harness.SetFloat("Speed", 2.0f);
	//   harness.Update(1.0f / 60.0f);
	class GraphTestHarness
	{
	public:
		// Compiles `content` (the "AnimationController" object of a version 2 document) against `registry` (REQUIREs that it
		// compiles) and makes an instance for the skeleton.
		GraphTestHarness(const nlohmann::json& content, Ref<const Skeleton> skeleton, const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry());
		GraphTestHarness(Ref<const AnimationGraphDefinition> definition, Ref<const Skeleton> skeleton);

		// One update of `deltaTime` seconds; REQUIREs that the tasks complete (use UpdateGraph and ExecuteStage to look at
		// the stages one by one).
		PoseNodeResult Update(float deltaTime);
		PoseNodeResult UpdateGraph(float deltaTime);
		PoseTaskStatus ExecuteStage(PoseTaskStage stage);

		std::span<const JointPose> GetPose() const { return m_Pose; }
		AnimationGraphInstance& GetInstance() { return *m_Instance; }
		const AnimationGraphDefinition& GetDefinition() const { return *m_Definition; }
		const Skeleton& GetSkeleton() const { return *m_Skeleton; }
		PoseBufferPool& GetPool() { return m_Pool; }

		// Parameters by name; REQUIRE that the parameter exists and takes the value.
		void SetFloat(std::string_view name, float value);
		void SetBool(std::string_view name, bool value);
		void SetID(std::string_view name, std::string_view value);
		void SetVector(std::string_view name, const glm::vec3& value);

		// The compiled definition of `content`, REQUIRing success.
		static Ref<const AnimationGraphDefinition> Compile(const nlohmann::json& content, const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry());
		// Why `content` does not compile (parse, validation or compile), or "" when it does.
		static std::string GetProblem(const nlohmann::json& content, const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry());
	private:
		int32_t FindParameter(std::string_view name) const;
	private:
		Ref<const AnimationGraphDefinition> m_Definition;
		Ref<const Skeleton> m_Skeleton;
		Scope<AnimationGraphInstance> m_Instance;
		PoseBufferPool m_Pool;
		std::vector<JointPose> m_Pose;
	};

	// JSON builders for graph documents in tests (the version 2 "AnimationController" object and its parts).
	nlohmann::json NodeJson(std::string id, std::string type, nlohmann::json properties = nlohmann::json::object());
	nlohmann::json LinkJson(std::string from, std::string to, std::string pin);
	nlohmann::json FlowGraphJson(nlohmann::json nodes, nlohmann::json links);
	nlohmann::json GraphContentJson(nlohmann::json nodes, nlohmann::json links, nlohmann::json parameters = nlohmann::json::array(),
		nlohmann::json boneMasks = nlohmann::json::array());
	// A whole version 2 document (header and content).
	nlohmann::json GraphControllerJson(nlohmann::json content);

}
