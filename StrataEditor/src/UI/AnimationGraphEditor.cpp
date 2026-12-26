// Derived from Esoterica (MIT, c99a946): Code/EngineTools/Animation/ResourceEditors/ResourceEditor_AnimationGraph.cpp
// (the graph editor's shared state, navigation and breadcrumbs)
#include "UI/AnimationGraphEditor.h"

#include "Editor/AnimationGraphEdit.h"
#include "Editor/EditorKeymapActions.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <utility>

namespace Strata
{

	void AnimationGraphEditorState::SetController(AssetHandle controller)
	{
		if (controller == m_Controller)
			return;
		m_Controller = controller;
		m_Location = {};
		SetSelection({});
		m_CenterOn.clear();
		m_PreviewValues.clear();
		m_PreviewVersion++;
		m_BoneMask.clear();
		m_Overlay = {};
		m_DocumentVersion++;
	}

	void AnimationGraphEditorState::TrackDocument(const Ref<const AnimationGraphData>& data)
	{
		if (m_Document.lock() == data)
			return;
		m_Document = data;
		m_DocumentVersion++;
	}

	void AnimationGraphEditorState::SetLocation(Location location)
	{
		if (location == m_Location)
			return;
		m_Location = std::move(location);
		SetSelection({});
	}

	void AnimationGraphEditorState::Navigate(const AnimationGraphNavigation::Target& target)
	{
		m_Location = target.Where;
		SetSelection({ target.Item });
		m_CenterOn = target.Item;
	}

	void AnimationGraphEditorState::SetSelection(std::vector<std::string> selection)
	{
		if (selection == m_Selection)
			return;
		m_Selection = std::move(selection);
		m_SelectionVersion++;
	}

	void AnimationGraphEditorState::SyncPreviewValues(const AnimationGraphData& data)
	{
		std::vector<AnimationGraphPreviewValue> values;
		values.reserve(data.Parameters.size());
		for (const AnimationGraphParameter& parameter : data.Parameters)
		{
			const auto kept = std::find_if(m_PreviewValues.begin(), m_PreviewValues.end(), [&parameter](const AnimationGraphPreviewValue& value)
			{
				return value.Name == parameter.Name && value.Type == parameter.Type;
			});
			if (kept != m_PreviewValues.end())
			{
				values.push_back(std::move(*kept));
				continue;
			}
			AnimationGraphPreviewValue value;
			value.Name = parameter.Name;
			value.Type = parameter.Type;
			value.Float = parameter.DefaultFloat;
			value.Bool = parameter.Type == GraphParameterType::Bool && parameter.DefaultBool;
			value.ID = parameter.DefaultID;
			value.Vector = parameter.DefaultVector;
			values.push_back(std::move(value));
		}
		const bool changed = values.size() != m_PreviewValues.size()
			|| !std::equal(values.begin(), values.end(), m_PreviewValues.begin(), [](const AnimationGraphPreviewValue& a, const AnimationGraphPreviewValue& b)
			{
				return a.Name == b.Name && a.Type == b.Type;
			});
		m_PreviewValues = std::move(values);
		if (changed)
			m_PreviewVersion++;
	}

	AnimationGraphPreviewValue* AnimationGraphEditorState::FindPreviewValue(std::string_view name)
	{
		const auto value = std::find_if(m_PreviewValues.begin(), m_PreviewValues.end(), [name](const AnimationGraphPreviewValue& item) { return item.Name == name; });
		return value != m_PreviewValues.end() ? &*value : nullptr;
	}

	void AnimationGraphView::DrawBreadcrumbs(AnimationGraphEditorState& state)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::AlignTextToFramePadding();
		for (size_t index = 0; index < m_Crumbs.size(); index++)
		{
			if (index > 0)
			{
				ImGui::SameLine();
				ImGui::TextColored(colors.TextDisabled, "%s", Icons::ChevronRight);
				ImGui::SameLine();
			}
			const std::string key = fmt::format("AnimationGraph.Crumb.{}", index);
			if (index + 1 == m_Crumbs.size())
			{
				// Where the editor looks: plain text, not a link.
				ImGui::TextUnformatted(m_Crumbs[index].Label.c_str());
				UI::ItemProbe::Record(key, true, 0, m_Crumbs[index].Label);
			}
			// The level right above is a key away.
			else if (UI::LinkButton(key.c_str(), m_Crumbs[index].Label, nullptr,
				index + 2 == m_Crumbs.size() ? KeymapInput::WithShortcut("Up to this level", KeymapActions::c_GraphUpLevel) : "Up to this level"))
			{
				LeadUpTo(state, index);
			}
		}
	}

	void AnimationGraphView::ShowLevel(AnimationGraphEditorState& state, AnimationGraphNavigation::Location location)
	{
		state.SetLocation(std::move(location));
		m_FocusCanvas = true;
	}

	void AnimationGraphView::LeadUpTo(AnimationGraphEditorState& state, size_t crumb)
	{
		// As Blender keeps a group node selected after Tab leads out of it: its properties stay shown, and the view stays as it was.
		const AnimationGraphNavigation::Location& below = m_Crumbs[crumb + 1].Where;
		std::string cameFrom = below.IsStateMachine() ? below.Machine : below.Graph;
		ShowLevel(state, m_Crumbs[crumb].Where);
		state.SetSelection({ std::move(cameFrom) });
	}

	void AnimationGraphView::HandleLevelKeys(AnimationGraphEditorState& state, const AnimationGraphData& data)
	{
		const bool machine = state.GetLocation().IsStateMachine();
		if (!(machine ? m_Machine.TakesKeys() : m_Canvas.TakesKeys()) || ImGui::GetIO().WantTextInput)
			return;
		KeymapInput::ClaimKeys(KeymapActions::c_GraphUpLevel);
		KeymapInput::ClaimKeys(KeymapActions::c_GraphEnterOrLeave);
		// Over another window the key is that window's, as in Blender: a Scene view under the mouse opens a prefab with the same Tab.
		const bool overOtherWindow = ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows);
		const bool toggle = KeymapInput::IsPressed(KeymapActions::c_GraphEnterOrLeave) && !overOtherWindow;
		if (toggle && state.GetSelection().size() == 1)
		{
			// The selected machine node's states, or the selected state's or transition's graph.
			const std::string& selected = state.GetSelection().front();
			const AnimationGraphNavigation::Location into = machine ? AnimationGraphNavigation::Location { selected, {} } : AnimationGraphNavigation::Location { {}, selected };
			if (AnimationGraphNavigation::Exists(data, into))
			{
				ShowLevel(state, into);
				return;
			}
		}
		if ((toggle || KeymapInput::IsPressed(KeymapActions::c_GraphUpLevel)) && m_Crumbs.size() > 1)
			LeadUpTo(state, m_Crumbs.size() - 2);
	}

	void AnimationGraphView::Draw(AnimationGraphEditorState& state, const AnimationGraphDocument& document, const ImVec2& size)
	{
		if (!document.Data || !document.Registry)
			return;
		const AnimationGraphData& data = *document.Data;
		if (!AnimationGraphNavigation::Exists(data, state.GetLocation()))
			state.SetLocation({});
		if (document.Version != m_CrumbsVersion || !(state.GetLocation() == m_CrumbsLocation))
		{
			m_Crumbs = AnimationGraphNavigation::GetBreadcrumbs(data, *document.Registry, state.GetLocation());
			m_CrumbsVersion = document.Version;
			m_CrumbsLocation = state.GetLocation();
		}
		DrawBreadcrumbs(state);
		// Tidy and Frame all, at the bar's right end.
		ImGui::SameLine();
		const float buttonsX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() * 2.0f - ImGui::GetStyle().ItemSpacing.x;
		if (ImGui::GetCursorPosX() < buttonsX)
			ImGui::SetCursorPosX(buttonsX);
		const bool tidy = UI::IconButton("AnimationGraph.Tidy", Icons::Workflow, state.GetLocation().IsStateMachine()
			? "Tidy: lays the states out in columns from the entry state, a column per transition (one undo step)"
			: "Tidy: lays the nodes out in columns left of the results, by how many links lead from them to the results (one undo step)",
			static_cast<bool>(document.Edit));
		ImGui::SameLine();
		const bool frameAll = UI::IconButton("AnimationGraph.FrameAll", Icons::Scan,
			KeymapInput::WithShortcut("Frame all: fits the graph into the view", KeymapActions::c_GraphFrameAll));

		const std::string center = state.TakeCenterRequest();
		std::string open;
		if (std::exchange(m_FocusCanvas, false))
			ImGui::SetNextWindowFocus();
		if (state.GetLocation().IsStateMachine())
		{
			const std::optional<uint32_t> machine = AnimationGraphEdit::FindStateMachine(data, state.GetLocation().Machine);
			if (m_Machine.GetSelection() != state.GetSelection())
				m_Machine.SetSelection(state.GetSelection());
			if (frameAll)
				m_Machine.ResetView();
			if (tidy)
				m_Machine.Tidy();
			if (!center.empty())
				m_Machine.CenterOn(center);
			m_Machine.SetDebugView(&state.GetDebugView());
			m_Machine.Draw(data, machine.value_or(0), document.Version, document.Edit, size);
			if (m_Machine.GetSelection() != state.GetSelection())
				state.SetSelection(m_Machine.GetSelection());
			open = m_Machine.TakeOpenRequest();
			if (!open.empty())
				ShowLevel(state, { open, {} });
		}
		else
		{
			const std::optional<uint32_t> graph = AnimationGraphNavigation::GetFlowGraph(data, state.GetLocation());
			if (m_Canvas.GetSelection() != state.GetSelection())
				m_Canvas.SetSelection(state.GetSelection());
			if (frameAll)
				m_Canvas.ResetView();
			if (tidy)
				m_Canvas.Tidy();
			if (!center.empty())
				m_Canvas.CenterOn(center);
			m_Canvas.SetDebugView(&state.GetDebugView());
			m_Canvas.Draw(data, *document.Registry, graph.value_or(0), document.Version, document.Edit, size);
			if (m_Canvas.GetSelection() != state.GetSelection())
				state.SetSelection(m_Canvas.GetSelection());
			open = m_Canvas.TakeOpenRequest();
			if (!open.empty())
				ShowLevel(state, { {}, open });
		}
		if (open.empty())
			HandleLevelKeys(state, data);
	}

	bool IsAwaitingRootPose(const AnimationGraphData& data)
	{
		if (data.Graphs.empty())
			return true;
		const std::vector<AnimationGraphLink>& links = data.Graphs.front().Links;
		return std::none_of(links.begin(), links.end(), [](const AnimationGraphLink& link) { return link.To == AnimationGraphData::c_ResultNode; });
	}

}
