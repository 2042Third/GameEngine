#include "UI/UseForMovement.h"

#include "Editor/AnimationGraphMovement.h"
#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Widgets.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Reflection/PropertyJson.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <cfloat>
#include <optional>

namespace Strata
{

	void UseForMovementButton::Use(EditorPanelContext& context, AssetHandle controller, std::span<const AssetHandle> clips)
	{
		nlohmann::json list = nlohmann::json::array();
		for (const AssetHandle clip : clips)
			list.push_back(UUIDToJson(clip));
		const nlohmann::json value = RunEditorCommand(context.Context, context.Commands, "animgraph.useClip",
			{ { "controller", UUIDToJson(controller) }, { "clips", std::move(list) }, { "as", "Moving" } });
		// A failure is in a toast.
		if (!value.is_object())
			return;
		m_Used = controller;
		const std::string state = value.value("state", std::string());
		for (const nlohmann::json& clip : value["clips"])
		{
			m_Lines.push_back(fmt::format("{} plays while the character moves {}, at {:.2f} times its own speed", clip.value("name", std::string()), clip.value("direction", std::string()),
				clip.value("playingSpeed", 1.0f)));
		}
		const char* subject = value["clips"].size() == 1 ? "It is" : "They are";
		if (!value.value("reached", true))
			m_Lines.push_back(fmt::format("{} in the state '{}', which plays once a transition leads there: draw one to it in the graph", subject, state));
		else if (!state.empty())
			m_Lines.push_back(fmt::format("{} part of the state '{}' now", subject, state));
		if (!value.value("compiles", true))
			m_Lines.push_back(fmt::format("The graph does not compile yet: {}", value.value("problem", std::string())));
		for (const nlohmann::json& note : value["notes"])
			m_Lines.push_back(note.get<std::string>());
		m_Lines.push_back("Undo takes it back");
		if (!value["clips"].empty())
			m_Node = value["clips"][0].value("node", std::string());
	}

	void UseForMovementButton::Draw(EditorPanelContext& context, std::string_view key, std::span<const AssetHandle> clips, bool primary, std::string_view disabled)
	{
		const std::string id(key);
		ImGui::PushID(id.c_str());
		UI::ButtonStyle style;
		style.Primary = primary;
		style.Enabled = !clips.empty() && context.Context.GetAssetManager() && disabled.empty();
		const std::string tooltip = !disabled.empty() ? fmt::format("It cannot move a character. {}", disabled)
			: std::string("Play it while the character moves the way its feet step: puts it into the animation graph of the character in the scene (animgraph.useClip)");
		if (UI::ToolbarButton(id.c_str(), Icons::Footprints, "Use for Movement", tooltip.c_str(), style))
		{
			m_Lines.clear();
			m_Used = UUID::Null();
			m_Node.clear();
			m_Choices = AnimationGraphMovement::FindControllers(context.Context, clips.front());
			if (m_Choices.empty())
				m_Lines.push_back("No character in the scene has an animation graph and a skeleton with this clip's joints. Place this model's character, or choose a graph "
					"(.stanimator) as the Controller of its Animator");
			else if (m_Choices.size() == 1)
				Use(context, m_Choices.front(), clips);
			if (m_Choices.size() > 1 || !m_Lines.empty())
				ImGui::OpenPopup("##UseForMovement");
		}
		ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(ImGui::GetFontSize() * 26.0f, FLT_MAX));
		if (ImGui::BeginPopup("##UseForMovement"))
		{
			if (m_Lines.empty())
			{
				ImGui::TextUnformatted("In which graph?");
				const EditorAssetManager* assets = context.Context.GetAssetManager();
				for (const AssetHandle controller : m_Choices)
				{
					const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(controller) : std::nullopt;
					const std::string name = metadata ? metadata->Name : controller.ToString();
					ImGui::PushID(static_cast<int>(static_cast<uint64_t>(controller)));
					const bool chosen = ImGui::Selectable(name.c_str(), false, ImGuiSelectableFlags_NoAutoClosePopups);
					UI::ItemProbe::Record(fmt::format("{}.Controller.{}", id, name));
					ImGui::PopID();
					if (chosen)
					{
						Use(context, controller, clips);
						if (m_Lines.empty())
							ImGui::CloseCurrentPopup();
						break;
					}
				}
			}
			else
			{
				std::string text;
				ImGui::PushTextWrapPos(ImGui::GetFontSize() * 25.0f);
				for (const std::string& line : m_Lines)
				{
					ImGui::TextUnformatted(line.c_str());
					text += (text.empty() ? "" : "\n") + line;
				}
				ImGui::PopTextWrapPos();
				UI::ItemProbe::Record(id + ".Result", true, 0, text);
				if (m_Used.IsValid() && context.Shell && UI::ActionButton((id + ".ShowGraph").c_str(), Icons::Workflow, "Show the Graph", "Opens it in the Animation Graph panel, where the clip is"))
				{
					context.Shell->ShowAnimationGraph(m_Used, m_Node);
					ImGui::CloseCurrentPopup();
				}
			}
			ImGui::EndPopup();
		}
		ImGui::PopID();
	}

}
