#include <doctest/doctest.h>

#include "Animation/AnimationTestUtils.h"
#include "Animation/GraphTestHarness.h"
#include "Animation/RuntimeGraphTestNodes.h"
#include "Strata/Animation/Graph/AnimationNodeRegistry.h"
#include "Strata/Animation/Graph/VectorNodes.h"

#include <glm/glm.hpp>

#include <limits>
#include <string>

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
}
