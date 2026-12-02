#include "Panels/AnimationGraphPanel.h"

#include "Editor/AnimationGraphEdit.h"
#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/Icons.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Reflection/PropertyJson.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

namespace Strata
{

	void AnimationGraphPanel::SetController(AssetHandle controller)
	{
		if (controller == m_Controller)
			return;
		m_Controller = controller;
		m_GraphOwner.clear();
		m_Canvas.SetSelection({});
		m_Source.reset();
		m_Version++;
	}

	void AnimationGraphPanel::OnImGuiRender(EditorPanelContext& context)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		EditorAssetManager* assets = context.Context.GetAssetManager();
		if (!assets)
		{
			UI::CenteredText("AnimationGraph.Empty", "Open a project to edit animation graphs", colors.TextSecondary);
			return;
		}

		// Follow the inspector to the graph controller it shows.
		const AssetHandle inspected = context.Context.GetInspectedAsset();
		if (inspected != m_FollowedInspection)
		{
			m_FollowedInspection = inspected;
			const std::optional<AssetMetadata> metadata = inspected.IsValid() ? assets->GetMetadata(inspected) : std::nullopt;
			if (metadata && metadata->Type == AssetType::AnimationController)
				SetController(inspected);
		}

		const std::optional<AssetMetadata> metadata = m_Controller.IsValid() ? assets->GetMetadata(m_Controller) : std::nullopt;
		if (!metadata || metadata->Type != AssetType::AnimationController)
		{
			UI::CenteredText("AnimationGraph.Empty", "Select an animation graph controller (.stanimator) to edit its graph", colors.TextSecondary);
			return;
		}
		const Ref<AnimationController> controller = AssetManager::GetAsset<AnimationController>(m_Controller);
		if (!controller)
		{
			const std::string error = assets->GetAssetError(m_Controller);
			ImGui::TextColored(error.empty() ? colors.TextSecondary : colors.Error, "%s",
				error.empty() ? "Loading the controller..." : fmt::format("The controller does not load: {}", error).c_str());
			return;
		}
		if (!controller->IsGraph())
		{
			UI::CenteredText("AnimationGraph.Version1", "This controller is a state machine of version 1: the Asset Inspector edits it", colors.TextSecondary);
			return;
		}
		// The controller is replaced whenever its document changes (edits, undo, reloads).
		if (m_Source.lock() != controller)
		{
			m_Source = controller;
			m_Version++;
		}

		UI::PushFont(UI::EditorFont::SemiBold);
		ImGui::TextUnformatted(metadata->Name.c_str());
		ImGui::PopFont();
		if (!controller->GetGraphProblem().empty())
		{
			UI::Banner("AnimationGraph.Problem", Icons::TriangleAlert, fmt::format("The graph does not compile: {}", controller->GetGraphProblem()),
				colors.Warning);
		}

		const AnimationGraphData& data = *controller->GetGraphData();
		const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
		const std::optional<uint32_t> graph = AnimationGraphEdit::FindGraph(data, m_GraphOwner);
		if (!graph)
			m_GraphOwner.clear();
		const AssetHandle handle = m_Controller;
		EditorContext& editor = context.Context;
		const EditorCommandRegistry& commands = context.Commands;
		m_Canvas.Draw(data, registry, graph.value_or(0), m_Version,
			[&editor, &commands, handle](std::string_view action, const nlohmann::json& parameters) -> std::optional<nlohmann::json>
			{
				nlohmann::json withController = parameters;
				withController["controller"] = UUIDToJson(handle);
				nlohmann::json result = RunEditorCommand(editor, commands, fmt::format("animgraph.{}", action), withController);
				if (result.is_null())
					return std::nullopt;
				return result;
			});
	}

}
