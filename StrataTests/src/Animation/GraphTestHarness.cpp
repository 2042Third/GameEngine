#include "Animation/GraphTestHarness.h"

#include "Strata/Animation/AnimationController.h"

#include <doctest/doctest.h>

#include <optional>
#include <utility>

namespace Strata::Tests
{

	GraphTestHarness::GraphTestHarness(const nlohmann::json& content, Ref<const Skeleton> skeleton, const AnimationNodeRegistry& registry)
		: GraphTestHarness(Compile(content, registry), std::move(skeleton))
	{
	}

	GraphTestHarness::GraphTestHarness(Ref<const AnimationGraphDefinition> definition, Ref<const Skeleton> skeleton, std::span<const Ref<Asset>> resources)
		: m_Definition(std::move(definition)), m_Skeleton(std::move(skeleton))
	{
		REQUIRE(m_Definition);
		REQUIRE(m_Skeleton);
		m_Instance = CreateScope<AnimationGraphInstance>(m_Definition, m_Skeleton, resources);
		REQUIRE(m_Instance->IsValid());
		m_Pose = m_Skeleton->GetRestPose();
	}

	PoseNodeResult GraphTestHarness::Update(float deltaTime)
	{
		const PoseNodeResult result = UpdateGraph(deltaTime);
		PoseTaskStatus status = ExecuteStage(PoseTaskStage::PrePhysics);
		if (status == PoseTaskStatus::PostPhysicsPending)
			status = ExecuteStage(PoseTaskStage::PostPhysics);
		REQUIRE(status == PoseTaskStatus::Complete);
		return result;
	}

	PoseNodeResult GraphTestHarness::UpdateGraph(float deltaTime)
	{
		return m_Instance->Update(deltaTime, m_WorldTransform);
	}

	PoseTaskStatus GraphTestHarness::ExecuteStage(PoseTaskStage stage)
	{
		if (stage != PoseTaskStage::PostPhysics)
			return m_Instance->ExecutePrePhysicsTasks(m_Pool, m_Pose);
		const std::span<GraphProbeResult> results = m_Instance->GetProbeResults();
		for (size_t probe = 0; probe < results.size() && probe < m_ProbeResults.size(); probe++)
		{
			if (m_ProbeResults[probe])
				results[probe] = *m_ProbeResults[probe];
		}
		return m_Instance->ExecutePostPhysicsTasks(m_PostPhysicsWorldTransform.value_or(m_WorldTransform), m_Pose);
	}

	void GraphTestHarness::SetProbeResult(uint32_t probe, const GraphProbeResult& result)
	{
		if (m_ProbeResults.size() <= probe)
			m_ProbeResults.resize(probe + 1);
		m_ProbeResults[probe] = result;
	}

	int32_t GraphTestHarness::FindParameter(std::string_view name) const
	{
		const int32_t parameter = m_Instance->FindParameter(name);
		INFO("Parameter ", std::string(name));
		REQUIRE(parameter >= 0);
		return parameter;
	}

	void GraphTestHarness::SetFloat(std::string_view name, float value)
	{
		REQUIRE(m_Instance->SetFloat(static_cast<uint32_t>(FindParameter(name)), value));
	}

	void GraphTestHarness::SetBool(std::string_view name, bool value)
	{
		REQUIRE(m_Instance->SetBool(static_cast<uint32_t>(FindParameter(name)), value));
	}

	void GraphTestHarness::SetID(std::string_view name, std::string_view value)
	{
		REQUIRE(m_Instance->SetID(static_cast<uint32_t>(FindParameter(name)), MakeAnimationID(value)));
	}

	void GraphTestHarness::SetVector(std::string_view name, const glm::vec3& value)
	{
		REQUIRE(m_Instance->SetVector(static_cast<uint32_t>(FindParameter(name)), value));
	}

	Ref<const AnimationGraphDefinition> GraphTestHarness::Compile(const nlohmann::json& content, const AnimationNodeRegistry& registry)
	{
		AnimationGraphProblem problem;
		const std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, registry, &problem);
		REQUIRE_MESSAGE(data.has_value(), problem.ToString());
		Ref<const AnimationGraphDefinition> definition = AnimationGraphDefinition::Compile(*data, registry, &problem);
		REQUIRE_MESSAGE(definition, problem.ToString());
		return definition;
	}

	std::string GraphTestHarness::GetProblem(const nlohmann::json& content, const AnimationNodeRegistry& registry)
	{
		AnimationGraphProblem problem;
		const std::optional<AnimationGraphData> data = AnimationGraphData::FromJson(content, registry, &problem);
		if (!data)
			return problem.ToString();
		if (!AnimationGraphDefinition::Compile(*data, registry, &problem))
			return problem.ToString();
		return {};
	}

	nlohmann::json NodeJson(std::string id, std::string type, nlohmann::json properties)
	{
		return { { "Id", std::move(id) }, { "Type", std::move(type) }, { "Properties", std::move(properties) } };
	}

	nlohmann::json LinkJson(std::string from, std::string to, std::string pin)
	{
		return { { "From", std::move(from) }, { "To", std::move(to) }, { "Pin", std::move(pin) } };
	}

	nlohmann::json FlowGraphJson(nlohmann::json nodes, nlohmann::json links)
	{
		return { { "Nodes", std::move(nodes) }, { "Links", std::move(links) } };
	}

	nlohmann::json GraphContentJson(nlohmann::json nodes, nlohmann::json links, nlohmann::json parameters, nlohmann::json boneMasks)
	{
		return { { "Parameters", std::move(parameters) }, { "BoneMasks", std::move(boneMasks) }, { "Graph", FlowGraphJson(std::move(nodes), std::move(links)) } };
	}

	nlohmann::json GraphControllerJson(nlohmann::json content)
	{
		return { { "Strata", { { "Format", "AnimationController" }, { "Version", AnimationController::c_GraphFormatVersion } } }, { "AnimationController", std::move(content) } };
	}

}
