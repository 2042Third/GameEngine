#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/RuntimeGraphTestNodes.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/VectorNodes.h"

#include <glm/glm.hpp>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	using Json = nlohmann::json;

	// A Vector parameter read by four VectorInfo nodes (X, Y, Z, Length), each recorded by a Test.ValueRecorder in a chain
	// that ends at the result.
	Json VectorInfoContent()
	{
		Json nodes = Json::array({ NodeJson("Heading", "VectorParameter", { { "Parameter", "Heading" } }) });
		Json links = Json::array();
		const char* infos[] = { "X", "Y", "Z", "Length" };
		for (int index = 0; index < 4; index++)
		{
			const std::string info = "Info" + std::to_string(index);
			const std::string recorder = "Recorder" + std::to_string(index);
			nodes.push_back(NodeJson(info, "VectorInfo", { { "Info", infos[index] } }));
			nodes.push_back(NodeJson(recorder, "Test.ValueRecorder"));
			links.push_back(LinkJson("Heading", info, "Vector"));
			links.push_back(LinkJson(info, recorder, "Float"));
			if (index > 0)
				links.push_back(LinkJson("Recorder" + std::to_string(index - 1), recorder, "Input"));
		}
		links.push_back(LinkJson("Recorder3", "$Result", "Pose"));
		return GraphContentJson(nodes, links, Json::array({ { { "Name", "Heading" }, { "Type", "Vector" } } }));
	}

	float Recorded(GraphTestHarness& harness, int index)
	{
		GraphNode* node = harness.GetInstance().GetNode(harness.GetDefinition().FindNode("Recorder" + std::to_string(index)));
		REQUIRE(node);
		return static_cast<TestValueRecorderNode*>(node)->GetValues().Float;
	}

}

TEST_SUITE("Animation.Graph.Values")
{
	TEST_CASE("VectorInfo outputs a vector's components and length, and 0 for a length that overflows")
	{
		const AnimationNodeDescriptor* descriptor = AnimationNodeRegistry::GetProcessRegistry().Find(VectorInfoNode::c_TypeName);
		REQUIRE(descriptor);
		CHECK(descriptor->Output == GraphValueType::Float);
		REQUIRE(descriptor->Inputs.size() == 1);
		CHECK(descriptor->Inputs[0].Type == GraphValueType::Vector);

		GraphTestHarness harness(VectorInfoContent(), CreateArmSkeleton(), GetRuntimeTestNodeRegistry());
		harness.SetVector("Heading", glm::vec3(3.0f, -4.0f, 12.0f));
		harness.Update(0.1f);
		CHECK(Recorded(harness, 0) == 3.0f);
		CHECK(Recorded(harness, 1) == -4.0f);
		CHECK(Recorded(harness, 2) == 12.0f);
		CHECK(Recorded(harness, 3) == doctest::Approx(13.0f));

		// Read once per update: a new value shows in the next update.
		const float big = std::numeric_limits<float>::max();
		harness.SetVector("Heading", glm::vec3(big, big, 0.0f));
		harness.Update(0.1f);
		CHECK(Recorded(harness, 0) == big);
		CHECK(Recorded(harness, 3) == 0.0f);
	}

	TEST_CASE("VectorInfo's angles turn about +Y from the character's forward +Z and rise above the horizontal plane")
	{
		using Info = VectorInfoNode::Info;
		const AnimationNodeDescriptor* descriptor = AnimationNodeRegistry::GetProcessRegistry().Find(VectorInfoNode::c_TypeName);
		REQUIRE(descriptor);
		REQUIRE(descriptor->Properties.size() == 1);
		// The options keep their order: documents store X to Length by index.
		std::vector<std::string> options;
		for (const EnumValue& option : descriptor->Properties[0].Info.EnumValues)
		{
			CHECK(option.Value == static_cast<int32_t>(options.size()));
			options.push_back(option.Name);
		}
		CHECK(options == std::vector<std::string> { "X", "Y", "Z", "Length", "AngleHorizontal", "AngleVertical" });

		// Horizontal: toward +X is a positive turn about +Y (root motion's yaw), toward -X negative, behind 180.
		CHECK(VectorInfoNode::Compute(Info::AngleHorizontal, glm::vec3(0.0f, 0.0f, 2.0f)) == 0.0f);
		CHECK(VectorInfoNode::Compute(Info::AngleHorizontal, glm::vec3(3.0f, 0.0f, 0.0f)) == doctest::Approx(90.0f));
		CHECK(VectorInfoNode::Compute(Info::AngleHorizontal, glm::vec3(-1.0f, 0.0f, 1.0f)) == doctest::Approx(-45.0f));
		CHECK(VectorInfoNode::Compute(Info::AngleHorizontal, glm::vec3(1.0f, 5.0f, -1.0f)) == doctest::Approx(135.0f));
		CHECK(VectorInfoNode::Compute(Info::AngleHorizontal, glm::vec3(-0.0f, 0.0f, -1.0f)) == doctest::Approx(180.0f));
		// Vertical: the elevation, whatever the heading.
		CHECK(VectorInfoNode::Compute(Info::AngleVertical, glm::vec3(0.0f, 1.0f, 1.0f)) == doctest::Approx(45.0f));
		CHECK(VectorInfoNode::Compute(Info::AngleVertical, glm::vec3(-2.0f, -2.0f, 0.0f)) == doctest::Approx(-45.0f));
		CHECK(VectorInfoNode::Compute(Info::AngleVertical, glm::vec3(0.0f, 4.0f, 0.0f)) == doctest::Approx(90.0f));
		// No direction: a vector near zero has no angles, one pointing straight up no heading.
		for (const glm::vec3& vector : { glm::vec3(0.0f), glm::vec3(1.0e-7f, -1.0e-7f, 1.0e-7f) })
		{
			CHECK(VectorInfoNode::Compute(Info::AngleHorizontal, vector) == 0.0f);
			CHECK(VectorInfoNode::Compute(Info::AngleVertical, vector) == 0.0f);
		}
		CHECK(VectorInfoNode::Compute(Info::AngleHorizontal, glm::vec3(0.0f, 1.0f, 0.0f)) == 0.0f);
		// A length that overflows has no direction either.
		const float big = std::numeric_limits<float>::max();
		CHECK(VectorInfoNode::Compute(Info::AngleHorizontal, glm::vec3(big, big, big)) == 0.0f);
		CHECK(VectorInfoNode::Compute(Info::AngleVertical, glm::vec3(big, big, big)) == 0.0f);
	}

	TEST_CASE("VectorCreate replaces the components its inputs give and VectorNegate negates, once per update")
	{
		for (const char* name : { VectorCreateNode::c_TypeName, VectorNegateNode::c_TypeName })
		{
			const AnimationNodeDescriptor* descriptor = AnimationNodeRegistry::GetProcessRegistry().Find(name);
			REQUIRE(descriptor);
			CHECK(descriptor->Output == GraphValueType::Vector);
		}

		// Heading -> VectorNegate -> VectorCreate (Y from VectorInfo AngleVertical of Heading) -> recorded; a second
		// VectorCreate without inputs records zero, a third with only Z.
		Json nodes = Json::array({ NodeJson("Heading", "VectorParameter", { { "Parameter", "Heading" } }), NodeJson("Negate", "VectorNegate"),
			NodeJson("Pitch", "VectorInfo", { { "Info", "AngleVertical" } }), NodeJson("Create", "VectorCreate"), NodeJson("Empty", "VectorCreate"),
			NodeJson("Height", "FloatParameter", { { "Parameter", "Height" } }), NodeJson("OnlyZ", "VectorCreate"), NodeJson("Recorder0", "Test.ValueRecorder"),
			NodeJson("Recorder1", "Test.ValueRecorder"), NodeJson("Recorder2", "Test.ValueRecorder") });
		Json links = Json::array({ LinkJson("Heading", "Negate", "Vector"), LinkJson("Negate", "Create", "Vector"), LinkJson("Heading", "Pitch", "Vector"),
			LinkJson("Pitch", "Create", "Y"), LinkJson("Height", "OnlyZ", "Z"), LinkJson("Create", "Recorder0", "Vector"), LinkJson("Empty", "Recorder1", "Vector"),
			LinkJson("OnlyZ", "Recorder2", "Vector"), LinkJson("Recorder0", "Recorder1", "Input"), LinkJson("Recorder1", "Recorder2", "Input"),
			LinkJson("Recorder2", "$Result", "Pose") });
		Json parameters = Json::array({ { { "Name", "Heading" }, { "Type", "Vector" } }, { { "Name", "Height" }, { "Type", "Float" } } });
		GraphTestHarness harness(GraphContentJson(nodes, links, parameters), CreateArmSkeleton(), GetRuntimeTestNodeRegistry());
		const auto recorded = [&harness](int index)
		{
			GraphNode* node = harness.GetInstance().GetNode(harness.GetDefinition().FindNode("Recorder" + std::to_string(index)));
			REQUIRE(node);
			return static_cast<TestValueRecorderNode*>(node)->GetValues().Vector;
		};

		harness.SetVector("Heading", glm::vec3(1.0f, 1.0f, 0.0f));
		harness.SetFloat("Height", 2.5f);
		harness.Update(0.1f);
		const glm::vec3 created = recorded(0);
		CHECK(created.x == -1.0f);
		CHECK(created.y == doctest::Approx(45.0f));
		CHECK(created.z == 0.0f);
		CHECK(recorded(1) == glm::vec3(0.0f));
		CHECK(recorded(2) == glm::vec3(0.0f, 0.0f, 2.5f));

		harness.SetVector("Heading", glm::vec3(2.0f, -3.0f, 4.0f));
		harness.Update(0.1f);
		CHECK(recorded(0).x == -2.0f);
		CHECK(recorded(0).y == doctest::Approx(glm::degrees(std::asin(-3.0f / std::sqrt(29.0f)))));
		CHECK(recorded(0).z == -4.0f);
	}
}
