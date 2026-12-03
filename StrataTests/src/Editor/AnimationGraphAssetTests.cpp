#include <doctest/doctest.h>

#include "Asset/AssetTestUtils.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/ImGuiHarness.h"
#include "FeatureTest/FeatureTestUtils.h"
#include "TestHelpers.h"

#include "Editor/AnimationGraphValidation.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Animation/Graph/ClipNode.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;
using namespace Strata::Tests;

// Asset properties of graph nodes in the editor: what the commands and the validation accept where a node names an asset
// (a clip setup where a clip is asked for, through AnimationNodeRegistry::AcceptsAssetType).
namespace
{

	// The feature project's graph controller, whose node "Clip" plays the Wave clip, the Swing clip's setup and the arm's
	// skeleton.
	constexpr AssetHandle c_ArmGraph = UUID(0xF7A0000000000013ull);
	constexpr const char* c_ArmGraphText = "F7A0000000000013";
	constexpr const char* c_SwingSetup = "F7A0000000000014";
	constexpr const char* c_Skeleton = "03B1B955BE45291A";
	constexpr const char* c_Unknown = "00000000DEADBEEF";

	struct AssetGraphHarness
	{
		EditorContext Context { EditorContextSpecification { false } };
		EditorCommandRegistry Commands;

		AssetGraphHarness()
		{
			const std::filesystem::path projectFile = CopyFeatureProject(CreateTemporaryDirectory("EditorAnimationGraphAssets") / "Project");
			Run("project.open", { { "path", FileSystem::ToUTF8(projectFile) } });
		}

		nlohmann::json Run(std::string_view name, const nlohmann::json& parameters = nlohmann::json::object())
		{
			return RunCommandToCompletion(Context, Commands, name, parameters);
		}

		EditorCommandResult Fail(std::string_view name, const nlohmann::json& parameters)
		{
			EditorCommandResult result = CompleteCommand(Context, Commands.Execute(Context, name, parameters));
			CHECK_FALSE_MESSAGE(result.Success, name, " succeeded with ", parameters.dump());
			return result;
		}

		std::string ReadGraphFile()
		{
			std::ifstream file(Context.GetAssetManager()->GetAbsolutePath(c_ArmGraph), std::ios::binary);
			REQUIRE(file);
			return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		}

		// The graph controller's document as loaded, with its Clip node naming `clip`.
		AnimationGraphData GraphNaming(AssetHandle clip)
		{
			const Ref<AnimationController> controller = std::dynamic_pointer_cast<AnimationController>(Context.GetAssetManager()->LoadAssetSync(c_ArmGraph));
			REQUIRE(controller);
			REQUIRE(controller->GetGraphData());
			AnimationGraphData data = *controller->GetGraphData();
			for (AnimationFlowGraph& graph : data.Graphs)
			{
				for (AnimationGraphNode& node : graph.Nodes)
				{
					if (node.Id == "Clip")
						node.Properties[ClipNode::c_ClipProperty] = PropertyValue(clip);
				}
			}
			return data;
		}
	};

	std::vector<AnimationGraphIssue> IssuesAbout(const std::vector<AnimationGraphIssue>& issues, std::string_view text)
	{
		std::vector<AnimationGraphIssue> found;
		std::copy_if(issues.begin(), issues.end(), std::back_inserter(found),
			[text](const AnimationGraphIssue& issue) { return issue.Message.find(text) != std::string::npos; });
		return found;
	}

}

TEST_SUITE("Editor.AnimationGraph")
{
	TEST_CASE("animgraph.setNodeProperties takes a clip setup for a Clip node's clip and refuses assets the property does not take")
	{
		AssetGraphHarness harness;
		const size_t history = harness.Context.GetUndoStack().GetHistory().size();
		harness.Run("animgraph.setNodeProperties", { { "controller", c_ArmGraphText }, { "node", "Clip" }, { "properties", { { "Clip", c_SwingSetup } } } });
		CHECK(harness.ReadGraphFile().find(c_SwingSetup) != std::string::npos);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == history + 1);

		// A skeleton is no clip, and an asset the project does not have is nothing: refused, nothing written or recorded.
		const std::string written = harness.ReadGraphFile();
		const EditorCommandResult skeleton = harness.Fail("animgraph.setNodeProperties",
			{ { "controller", c_ArmGraphText }, { "node", "Clip" }, { "properties", { { "Clip", c_Skeleton } } } });
		CHECK(skeleton.Error.find("Skeleton") != std::string::npos);
		CHECK(skeleton.Error.find("AnimationClipSetup") != std::string::npos);
		const EditorCommandResult unknown = harness.Fail("animgraph.setNodeProperties",
			{ { "controller", c_ArmGraphText }, { "node", "Clip" }, { "properties", { { "Clip", c_Unknown } } } });
		CHECK(unknown.Error.find(c_Unknown) != std::string::npos);
		CHECK(harness.ReadGraphFile() == written);
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == history + 1);

		// Other properties of the node change as before (its clip, unchanged, is not checked again).
		harness.Run("animgraph.setNodeProperties", { { "controller", c_ArmGraphText }, { "node", "Clip" }, { "properties", { { "Speed", 0.5 } } } });
		CHECK(harness.Context.GetUndoStack().GetHistory().size() == history + 2);
	}

	TEST_CASE("Validation reports an asset of a type the property does not take as an error, one the project lacks as a warning")
	{
		AssetGraphHarness harness;
		const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
		const AssetManagerBase* assets = &*harness.Context.GetAssetManager();

		// A clip and a clip setup are what the Clip node takes.
		for (const char* clip : { "149C5DE55254DA1F", c_SwingSetup })
		{
			CAPTURE(clip);
			const AnimationGraphData data = harness.GraphNaming(*UUIDFromJson(nlohmann::json(clip)));
			CHECK(IssuesAbout(AnimationGraphValidation::Check(data, registry, assets), "names").empty());
		}

		const AnimationGraphData skeleton = harness.GraphNaming(*UUIDFromJson(nlohmann::json(c_Skeleton)));
		const std::vector<AnimationGraphIssue> wrong = IssuesAbout(AnimationGraphValidation::Check(skeleton, registry, assets), "Skeleton");
		REQUIRE(wrong.size() == 1);
		CHECK(wrong[0].Severity == AnimationGraphIssueSeverity::Error);
		CHECK(wrong[0].Target.has_value());
		// Without the asset manager the document alone is checked.
		CHECK(IssuesAbout(AnimationGraphValidation::Check(skeleton, registry), "Skeleton").empty());

		const AnimationGraphData missing = harness.GraphNaming(*UUIDFromJson(nlohmann::json(c_Unknown)));
		const std::vector<AnimationGraphIssue> absent = IssuesAbout(AnimationGraphValidation::Check(missing, registry, assets), c_Unknown);
		REQUIRE(absent.size() == 1);
		CHECK(absent[0].Severity == AnimationGraphIssueSeverity::Warning);

		// The references, where they are.
		const std::vector<AnimationGraphAssetReference> references = AnimationGraphValidation::FindAssetReferences(skeleton, registry);
		const auto clipReference = std::find_if(references.begin(), references.end(),
			[](const AnimationGraphAssetReference& reference) { return reference.Property == "Clip"; });
		REQUIRE(clipReference != references.end());
		CHECK(clipReference->Filter == AssetType::AnimationClip);
		CHECK(clipReference->Handle == *UUIDFromJson(nlohmann::json(c_Skeleton)));
	}
}

TEST_SUITE("Editor.UI.AnimationGraphAssets")
{
	TEST_CASE("An asset picker lists and takes the further types its property accepts, and only with them")
	{
		Ref<FakeAssetManager> manager = CreateRef<FakeAssetManager>();
		AssetManager::SetActive(manager);
		manager->AddStored(0xC1A1, AssetType::AnimationClip, {}, "Arm/Walk");
		const AssetHandle steps = manager->AddStored(0xC1A2, AssetType::AnimationClipSetup, {}, "Arm/Steps.stclip");
		manager->AddStored(0xC1A3, AssetType::Skeleton, {}, "Arm/Steps Skeleton");
		const AssetType accepted[] = { AssetType::AnimationClip, AssetType::AnimationClipSetup };
		Scene scene("Picker");
		PropertyInfo property;
		property.Name = "Clip";
		property.DisplayName = "Clip";
		property.Type = PropertyType::Asset;
		property.AssetFilter = AssetType::AnimationClip;

		// Types "steps" into the picker and presses Enter (the first match is picked); returns the property's value.
		auto pick = [&](std::span<const AssetType> types, const char* key)
		{
			ImGuiHarness harness;
			PropertyValue value = UUID::Null();
			PropertyWidgetOptions options;
			options.ProbeKey = key;
			options.AcceptedAssetTypes = types;
			const auto draw = [&]()
			{
				ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
				ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 30.0f, ImGui::GetFontSize() * 30.0f));
				ImGui::Begin(key);
				DrawPropertyWidget(property, value, scene, options);
				ImGui::End();
			};
			harness.Frame(draw);
			harness.Frame(draw);
			const std::optional<UI::ItemProbe::Item> button = UI::ItemProbe::Find(key);
			REQUIRE(button);
			harness.MoveMouse(button->GetCenter());
			harness.Frame(draw);
			harness.SetMouseButton(ImGuiMouseButton_Left, true);
			harness.Frame(draw);
			harness.SetMouseButton(ImGuiMouseButton_Left, false);
			harness.Frame(draw);
			harness.Frame(draw);
			harness.TypeText("steps");
			harness.Frame(draw);
			harness.Frame(draw);
			harness.SetKey(ImGuiKey_Enter, true);
			harness.Frame(draw);
			harness.SetKey(ImGuiKey_Enter, false);
			harness.Frame(draw);
			return std::get<UUID>(value);
		};
		// The clip property's own type only: the setup is not listed (nor the skeleton), so nothing matches.
		CHECK(pick({}, "Test.ClipPicker") == UUID::Null());
		// With the setup type accepted, it is listed and picked.
		CHECK(pick(accepted, "Test.SetupPicker") == steps);
		AssetManager::SetActive(nullptr);
	}
}
