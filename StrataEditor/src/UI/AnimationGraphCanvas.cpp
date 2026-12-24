// Derived from Esoterica (MIT, c99a946): Code/EngineTools/NodeGraph/NodeGraph_View.cpp; debug mode:
// Code/EngineTools/Animation/ToolsGraph/Nodes/Animation_ToolsGraphNode.cpp (DrawPoseNodeDebugInfo)
#include "UI/AnimationGraphCanvas.h"

#include "Editor/AnimationDebugger.h"
#include "Editor/AnimationGraphEdit.h"
#include "Editor/EditorKeymapActions.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Profiling.h>

#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace Strata
{

	namespace
	{

		// Canvas units (c_UnitsPerText to a line of text at zoom 1).
		constexpr float c_TitleHeight = AnimationGraphEdit::c_NodeTitleHeight;
		constexpr float c_RowHeight = AnimationGraphEdit::c_NodeRowHeight;
		constexpr float c_Padding = AnimationGraphEdit::c_NodePadding;
		constexpr float c_MinNodeWidth = AnimationGraphEdit::c_MinNodeWidth;
		// A node that names its asset ("Clip · Walking_A") grows to this width at most, then shortens the name: placement and
		// Tidy estimate a Clip node's width from its input labels and keep a link's gap (80) beside it.
		constexpr float c_MaxAssetTitleNodeWidth = c_MinNodeWidth * 2.0f;
		constexpr float c_PinRadius = 5.0f;      // Esoterica's 6 pixels at its 14 pixel font
		constexpr float c_PinHoverExtra = 4.0f;  // Pins are hit a little outside their circle
		constexpr float c_GridSpacing = 30.0f;   // Esoterica's grid
		constexpr float c_LinkTangent = 50.0f;   // Esoterica's bezier control offsets
		constexpr float c_LinkHitDistance = 6.0f;
		constexpr float c_Rounding = 4.0f;
		constexpr float c_CommentWidth = 240.0f; // A new comment's size (animgraph.addComment's default)
		constexpr float c_CommentHeight = 120.0f;
		// Screen pixels the mouse moves before a press becomes a drag (Esoterica's 3).
		constexpr float c_DragThreshold = 3.0f;
		constexpr std::string_view c_Result = AnimationGraphData::c_ResultNode;
		// The member the canvas wraps copied fragments in on the clipboard, so that a paste knows them from other text.
		constexpr const char* c_ClipboardKey = "StrataAnimationGraphFragment";

		ImVec4 GetTypeColor(GraphValueType type)
		{
			const UI::ThemePalette& palette = UI::GetThemePalette();
			switch (type)
			{
				case GraphValueType::Pose: return palette.Malachite;
				case GraphValueType::Float: return palette.Azurite;
				case GraphValueType::Bool: return palette.Cinnabar;
				case GraphValueType::ID: return palette.Sulfur;
				case GraphValueType::Vector: return palette.Sandstone;
				case GraphValueType::Target: return palette.Ochre;
				case GraphValueType::BoneMask: return palette.Ash;
				case GraphValueType::Layer: return palette.Rust;
				case GraphValueType::Unknown: return palette.Dust;
			}
			return palette.Dust;
		}

		float Distance(const ImVec2& a, const ImVec2& b)
		{
			const float x = a.x - b.x;
			const float y = a.y - b.y;
			return std::sqrt(x * x + y * y);
		}

		bool Overlaps(const ImVec2& minA, const ImVec2& maxA, const ImVec2& minB, const ImVec2& maxB)
		{
			return minA.x <= maxB.x && maxA.x >= minB.x && minA.y <= maxB.y && maxA.y >= minB.y;
		}

		// The control points of a link from an output at `from` to an input at `to` (screen), as Esoterica bends them.
		void GetLinkCurve(const ImVec2& from, const ImVec2& to, float scale, ImVec2 (&outPoints)[4])
		{
			const float tangent = c_LinkTangent * scale;
			outPoints[0] = from;
			outPoints[1] = ImVec2(from.x + tangent, from.y);
			outPoints[2] = ImVec2(to.x - tangent, to.y);
			outPoints[3] = to;
		}

		ImVec4 GetTitleColor(GraphValueType type)
		{
			// The control color with a touch of the output's, so that pose and value nodes read apart.
			const ImVec4 base = UI::GetThemeColors().Control;
			const ImVec4 tint = GetTypeColor(type);
			constexpr float c_Tint = 0.25f;
			return ImVec4(base.x + (tint.x - base.x) * c_Tint, base.y + (tint.y - base.y) * c_Tint, base.z + (tint.z - base.z) * c_Tint, 1.0f);
		}

		// The node types of the context menu by category: a level of the category paths.
		struct MenuCategory
		{
			std::map<std::string, MenuCategory> Children;
			std::vector<const AnimationNodeDescriptor*> Types;
		};

		void DrawMenuCategory(const MenuCategory& category, const std::string& path, const std::function<void(const AnimationNodeDescriptor&)>& item)
		{
			for (const auto& [name, child] : category.Children)
			{
				const std::string childPath = path.empty() ? name : path + "/" + name;
				const bool open = ImGui::BeginMenu(name.c_str());
				UI::ItemProbe::Record(fmt::format("AnimationGraph.Menu.Category.{}", childPath));
				if (!open)
					continue;
				DrawMenuCategory(child, childPath, item);
				ImGui::EndMenu();
			}
			for (const AnimationNodeDescriptor* descriptor : category.Types)
				item(*descriptor);
		}

		void GetCurveBounds(const ImVec2 (&points)[4], ImVec2& outMin, ImVec2& outMax)
		{
			outMin = points[0];
			outMax = points[0];
			for (const ImVec2& point : points)
			{
				outMin = ImMin(outMin, point);
				outMax = ImMax(outMax, point);
			}
		}

	}

	void AnimationGraphCanvas::SetSelection(std::vector<std::string> ids)
	{
		m_Selection = std::move(ids);
		m_SelectionGiven = true;
	}

	float AnimationGraphCanvas::GetZoom() const
	{
		const View* view = FindCurrentView();
		return view ? view->Zoom : 1.0f;
	}

	glm::vec2 AnimationGraphCanvas::GetViewOffset() const
	{
		const View* view = FindCurrentView();
		return view ? view->Offset : glm::vec2(0.0f);
	}

	void AnimationGraphCanvas::ResetView()
	{
		CurrentView().Placed = false;
	}

	void AnimationGraphCanvas::SetView(const glm::vec2& center, float zoom)
	{
		m_RequestedView = std::make_pair(center, std::clamp(zoom, c_MinZoom, c_MaxZoom));
	}

	void AnimationGraphCanvas::FitBox(const glm::vec2& min, const glm::vec2& max, const glm::vec2& canvasSize, float unit, glm::vec2& outOffset, float& outZoom)
	{
		// A margin around the box, so that nothing touches the canvas' edges.
		constexpr float c_Margin = 24.0f;
		const glm::vec2 extent = glm::max(max - min, glm::vec2(0.0f)) + glm::vec2(c_Margin * 2.0f);
		const float pixels = std::max(unit, 0.001f);
		const glm::vec2 fit = canvasSize / (extent * pixels);
		outZoom = std::clamp(std::min(fit.x, fit.y), c_FitMinZoom, 1.0f);
		outOffset = (min + max) * 0.5f - canvasSize / (pixels * outZoom) * 0.5f;
	}

	std::optional<std::pair<ImVec2, ImVec2>> AnimationGraphCanvas::FindNodeRect(std::string_view id) const
	{
		const auto node = m_NodeIndex.find(std::string(id));
		if (node == m_NodeIndex.end())
			return std::nullopt;
		const glm::vec2 position = GetNodePosition(node->second);
		return std::make_pair(CanvasToScreen(position), CanvasToScreen(position + m_Nodes[node->second].Size));
	}

	const std::string* AnimationGraphCanvas::FindNodeDetail(std::string_view id) const
	{
		const auto node = m_NodeIndex.find(std::string(id));
		return node != m_NodeIndex.end() ? &m_Nodes[node->second].Detail : nullptr;
	}

	const std::string* AnimationGraphCanvas::FindNodeTitleText(std::string_view id) const
	{
		const auto node = m_NodeIndex.find(std::string(id));
		return node != m_NodeIndex.end() ? &m_Nodes[node->second].Title : nullptr;
	}

	AnimationGraphCanvas::View& AnimationGraphCanvas::CurrentView()
	{
		return m_Views[m_Owner];
	}

	const AnimationGraphCanvas::View* AnimationGraphCanvas::FindCurrentView() const
	{
		const auto view = m_Views.find(m_Owner);
		return view != m_Views.end() ? &view->second : nullptr;
	}

	float AnimationGraphCanvas::GetScale() const
	{
		return m_Unit * GetZoom();
	}

	ImVec2 AnimationGraphCanvas::CanvasToScreen(const glm::vec2& position) const
	{
		const glm::vec2 screen = (position - GetViewOffset()) * GetScale();
		return ImVec2(m_CanvasMin.x + screen.x, m_CanvasMin.y + screen.y);
	}

	glm::vec2 AnimationGraphCanvas::ScreenToCanvas(const ImVec2& position) const
	{
		return glm::vec2(position.x - m_CanvasMin.x, position.y - m_CanvasMin.y) / GetScale() + GetViewOffset();
	}

	glm::vec2 AnimationGraphCanvas::GetNodePosition(size_t node) const
	{
		return m_Nodes[node].Position + (m_DraggedNodes.contains(node) ? m_DragOffset : glm::vec2(0.0f));
	}

	glm::vec2 AnimationGraphCanvas::GetInputPosition(size_t node, uint32_t input) const
	{
		return GetNodePosition(node) + glm::vec2(0.0f, c_TitleHeight + c_RowHeight * (static_cast<float>(input) + 0.5f));
	}

	glm::vec2 AnimationGraphCanvas::GetOutputPosition(size_t node) const
	{
		return GetNodePosition(node) + glm::vec2(m_Nodes[node].Size.x, c_TitleHeight * 0.5f);
	}

	std::optional<ImVec2> AnimationGraphCanvas::FindNodeTitle(std::string_view id) const
	{
		const auto node = m_NodeIndex.find(std::string(id));
		if (node == m_NodeIndex.end())
			return std::nullopt;
		return CanvasToScreen(GetNodePosition(node->second) + glm::vec2(m_Nodes[node->second].Size.x * 0.5f, c_TitleHeight * 0.5f));
	}

	std::optional<ImVec2> AnimationGraphCanvas::FindInputPin(std::string_view id, std::string_view pin) const
	{
		const auto node = m_NodeIndex.find(std::string(id));
		if (node == m_NodeIndex.end())
			return std::nullopt;
		const std::vector<PinLayout>& inputs = m_Nodes[node->second].Inputs;
		for (uint32_t index = 0; index < inputs.size(); index++)
		{
			if (inputs[index].Name == pin)
				return CanvasToScreen(GetInputPosition(node->second, index));
		}
		return std::nullopt;
	}

	std::optional<ImVec2> AnimationGraphCanvas::FindOutputPin(std::string_view id) const
	{
		const auto node = m_NodeIndex.find(std::string(id));
		if (node == m_NodeIndex.end() || !m_Nodes[node->second].HasOutput)
			return std::nullopt;
		return CanvasToScreen(GetOutputPosition(node->second));
	}

	void AnimationGraphCanvas::RebuildLayout(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph)
	{
		ST_PROFILE_FUNCTION();
		m_Nodes.clear();
		m_NodeIndex.clear();
		m_Links.clear();
		m_DraggedNodes.clear();
		m_LayoutBuilds++;
		if (graph >= data.Graphs.size())
			return;
		const AnimationFlowGraph& flow = data.Graphs[graph];
		const float textToUnits = c_UnitsPerText / std::max(1.0f, ImGui::GetFontSize());
		auto measure = [textToUnits](std::string_view text) { return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x * textToUnits; };

		auto finish = [&](NodeLayout& node)
		{
			float labels = 0.0f;
			for (PinLayout& pin : node.Inputs)
			{
				pin.LabelWidth = measure(pin.Name);
				labels = std::max(labels, pin.LabelWidth);
			}
			const float width = AnimationGraphEdit::GetNodeWidth(measure(node.Title), labels);
			const float rows = static_cast<float>(std::max<size_t>(1, node.Inputs.size()));
			node.Size = glm::vec2(width, c_TitleHeight + rows * c_RowHeight + c_Padding * 0.5f);
		};

		// Comments first: drawn behind the nodes, and hit after them.
		for (const AnimationGraphComment& comment : flow.Comments)
		{
			NodeLayout box;
			box.Id = comment.Id;
			box.IsComment = true;
			box.HasOutput = false;
			box.Position = comment.Position;
			box.Size = glm::max(comment.Size, glm::vec2(c_MinNodeWidth, c_TitleHeight));
			const size_t lineEnd = comment.Text.find('\n');
			box.Title = comment.Text.substr(0, lineEnd);
			if (lineEnd != std::string::npos)
				box.Text = comment.Text.substr(lineEnd + 1);
			m_NodeIndex.emplace(box.Id, m_Nodes.size());
			m_Nodes.push_back(std::move(box));
		}

		for (const AnimationGraphNode& graphNode : flow.Nodes)
		{
			NodeLayout node;
			node.Id = graphNode.Id;
			node.Type = graphNode.Type;
			node.Position = graphNode.Position;
			node.DynamicInputs = graphNode.DynamicInputs;
			const AnimationNodeDescriptor* descriptor = registry.Find(graphNode.Type);
			node.Title = !graphNode.Name.empty() ? graphNode.Name : descriptor ? descriptor->DisplayName : graphNode.Type;
			node.BaseTitle = node.Title;
			for (size_t property = 0; descriptor && property < descriptor->Properties.size() && property < graphNode.Properties.size();
				 property++)
			{
				const UUID* asset = std::get_if<UUID>(&graphNode.Properties[property]);
				if (descriptor->Properties[property].Info.Type != PropertyType::Asset || !asset || !asset->IsValid())
					continue;
				node.Asset = *asset;
				if (graphNode.Name.empty())
					node.TitleAsset = *asset;
				break;
			}
			if (descriptor)
			{
				node.Output = descriptor->Output;
				node.HasDynamicInputs = descriptor->DynamicInputs.has_value();
				node.IsStateMachine = descriptor->IsStateMachine;
				for (uint32_t index = 0; index < descriptor->GetInputCount(graphNode.DynamicInputs); index++)
				{
					PinLayout pin;
					pin.Name = descriptor->GetInputName(index);
					if (const std::optional<AnimationNodeDescriptor::ResolvedPin> resolved = descriptor->FindInput(pin.Name, graphNode.DynamicInputs))
					{
						pin.Type = resolved->Type;
						pin.Required = resolved->Required;
					}
					node.Inputs.push_back(std::move(pin));
				}
			}
			finish(node);
			// A node without inputs (a parameter's value) shows the parameter it reads in its otherwise empty row, so a graph
			// tells its parameters apart; the node keeps its size (placement estimates it from the title and inputs alone).
			if (descriptor && node.Inputs.empty())
			{
				for (size_t property = 0; property < descriptor->Properties.size() && property < graphNode.Properties.size(); property++)
				{
					const std::string* value = std::get_if<std::string>(&graphNode.Properties[property]);
					if (descriptor->Properties[property].Role != AnimationPropertyRole::Parameter || !value || value->empty())
						continue;
					node.Detail = UI::ElideEnd(*value, (node.Size.x - c_Padding * 2.0f) / textToUnits);
					break;
				}
			}
			node.DebugProbe = fmt::format("AnimationGraph.Debug.Node.{}", node.Id);
			m_NodeIndex.emplace(node.Id, m_Nodes.size());
			m_Nodes.push_back(std::move(node));
		}

		RefreshAssetTitles();

		NodeLayout result;
		result.Id = std::string(c_Result);
		result.Title = "Result";
		result.Position = flow.ResultPosition;
		result.HasOutput = false;
		result.IsResult = true;
		for (const AnimationPinDescriptor& descriptor : AnimationGraphEdit::GetGraphResults(data, registry, graph))
			result.Inputs.push_back({ descriptor.Name, descriptor.Type, descriptor.Required, false, 0.0f });
		finish(result);
		m_NodeIndex.emplace(result.Id, m_Nodes.size());
		m_Nodes.push_back(std::move(result));

		for (const AnimationGraphLink& link : flow.Links)
		{
			const auto from = m_NodeIndex.find(link.From);
			const auto to = m_NodeIndex.find(link.To);
			if (from == m_NodeIndex.end() || to == m_NodeIndex.end())
				continue;
			std::vector<PinLayout>& inputs = m_Nodes[to->second].Inputs;
			for (uint32_t index = 0; index < inputs.size(); index++)
			{
				if (inputs[index].Name != link.Pin)
					continue;
				inputs[index].Linked = true;
				m_Links.push_back({ static_cast<uint32_t>(from->second), static_cast<uint32_t>(to->second), index, m_Nodes[from->second].Output });
				break;
			}
		}

		// Nodes that are gone leave the selection.
		std::erase_if(m_Selection, [this](const std::string& id) { return !m_NodeIndex.contains(id); });
	}

	void AnimationGraphCanvas::FitView(View& view, const glm::vec2& canvasSize) const
	{
		view.Placed = true;
		view.Fitted = true;
		glm::vec2 minimum(std::numeric_limits<float>::max());
		glm::vec2 maximum(std::numeric_limits<float>::lowest());
		for (const NodeLayout& node : m_Nodes)
		{
			minimum = glm::min(minimum, node.Position);
			maximum = glm::max(maximum, node.Position + node.Size);
		}
		if (m_Nodes.empty())
			minimum = maximum = glm::vec2(0.0f);
		FitBox(minimum, maximum, canvasSize, m_Unit, view.Offset, view.Zoom);
	}

	void AnimationGraphCanvas::UpdateHover(const ImVec2& mouse)
	{
		m_HoveredNode = -1;
		m_HoveredPin = {};
		m_HoveredLink = -1;
		const float scale = GetScale();
		const float pinReach = (c_PinRadius + c_PinHoverExtra) * scale;
		// Later nodes are drawn over earlier ones: the last one under the mouse is hit.
		for (size_t index = m_Nodes.size(); index-- > 0;)
		{
			const NodeLayout& node = m_Nodes[index];
			for (uint32_t input = 0; input < node.Inputs.size(); input++)
			{
				if (Distance(CanvasToScreen(GetInputPosition(index, input)), mouse) <= pinReach)
				{
					m_HoveredPin = { static_cast<int32_t>(index), input };
					m_HoveredNode = static_cast<int32_t>(index);
					return;
				}
			}
			if (node.HasOutput && Distance(CanvasToScreen(GetOutputPosition(index)), mouse) <= pinReach)
			{
				m_HoveredPin = { static_cast<int32_t>(index), ~0u };
				m_HoveredNode = static_cast<int32_t>(index);
				return;
			}
		}
		for (size_t index = m_Nodes.size(); index-- > 0;)
		{
			const NodeLayout& node = m_Nodes[index];
			const ImVec2 min = CanvasToScreen(GetNodePosition(index));
			// A comment is hit by its title bar only: a click or a box inside it is the canvas'.
			const ImVec2 max = CanvasToScreen(GetNodePosition(index) + (node.IsComment ? glm::vec2(node.Size.x, c_TitleHeight) : node.Size));
			if (mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y && mouse.y <= max.y)
			{
				m_HoveredNode = static_cast<int32_t>(index);
				return;
			}
		}
		const float tolerance = ImGui::GetStyle().CurveTessellationTol;
		const float reach = c_LinkHitDistance * std::max(1.0f, m_Unit);
		for (size_t index = 0; index < m_Links.size(); index++)
		{
			const LinkLayout& link = m_Links[index];
			ImVec2 points[4];
			GetLinkCurve(CanvasToScreen(GetOutputPosition(link.From)), CanvasToScreen(GetInputPosition(link.To, link.Pin)), scale, points);
			// A bezier stays within its control points: links whose box, grown by the reach, misses the mouse are not searched.
			ImVec2 min;
			ImVec2 max;
			GetCurveBounds(points, min, max);
			if (mouse.x < min.x - reach || mouse.x > max.x + reach || mouse.y < min.y - reach || mouse.y > max.y + reach)
				continue;
			const ImVec2 closest = ImBezierCubicClosestPointCasteljau(points[0], points[1], points[2], points[3], mouse, tolerance);
			if (Distance(closest, mouse) <= reach)
			{
				m_HoveredLink = static_cast<int32_t>(index);
				return;
			}
		}
	}

	bool AnimationGraphCanvas::ResolveLink(const PinHit& start, const PinHit& end, std::string& outFrom, std::string& outTo, std::string& outPin) const
	{
		if (start.Node < 0 || end.Node < 0 || start.IsOutput() == end.IsOutput())
			return false;
		const PinHit& output = start.IsOutput() ? start : end;
		const PinHit& input = start.IsOutput() ? end : start;
		outFrom = m_Nodes[static_cast<size_t>(output.Node)].Id;
		outTo = m_Nodes[static_cast<size_t>(input.Node)].Id;
		outPin = m_Nodes[static_cast<size_t>(input.Node)].Inputs[input.Input].Name;
		return true;
	}

	void AnimationGraphCanvas::Request(std::string action, nlohmann::json parameters, bool selectResult)
	{
		// One edit per frame: the document it changes is drawn again before the next.
		if (!m_Pending)
			m_Pending = PendingEdit { std::move(action), std::move(parameters), selectResult };
	}

	void AnimationGraphCanvas::AddComment()
	{
		// Around the selected items with a margin (Esoterica's comment around the selection), else where the menu opened.
		glm::vec2 minimum(std::numeric_limits<float>::max());
		glm::vec2 maximum(std::numeric_limits<float>::lowest());
		for (const std::string& id : m_Selection)
		{
			const auto node = m_NodeIndex.find(id);
			if (node == m_NodeIndex.end())
				continue;
			minimum = glm::min(minimum, m_Nodes[node->second].Position);
			maximum = glm::max(maximum, m_Nodes[node->second].Position + m_Nodes[node->second].Size);
		}
		glm::vec2 position = m_MenuPosition;
		glm::vec2 size(c_CommentWidth, c_CommentHeight);
		if (minimum.x <= maximum.x)
		{
			position = minimum - glm::vec2(c_Padding * 2.0f, c_TitleHeight + c_Padding * 2.0f);
			size = maximum - position + glm::vec2(c_Padding * 2.0f);
		}
		position = glm::round(position);
		size = glm::round(size);
		Request("addComment", { { "graph", m_Owner }, { "text", "Comment" }, { "position", { position.x, position.y } }, { "size", { size.x, size.y } } }, true);
	}

	void AnimationGraphCanvas::DeleteSelection()
	{
		nlohmann::json ids = nlohmann::json::array();
		for (const std::string& id : m_Selection)
		{
			if (id != c_Result)
				ids.push_back(id);
		}
		if (!ids.empty())
			Request("removeNodes", { { "nodes", std::move(ids) } });
	}

	void AnimationGraphCanvas::CancelInteraction()
	{
		m_Drag = DragMode::None;
		m_LeftPressed = false;
		m_OtherPressed = false;
		m_PressedNode = -1;
		m_PressedPin = {};
		m_DraggedNodes.clear();
		m_DragOffset = glm::vec2(0.0f);
	}

	void AnimationGraphCanvas::HandleInput(const AnimationGraphData& data, const AnimationNodeRegistry& registry, bool hovered, const ImVec2& mouse)
	{
		const ImGuiIO& io = ImGui::GetIO();
		View& view = CurrentView();

		// Esoterica zooms around the mouse: the canvas point under it stays there.
		if (hovered && io.MouseWheel != 0.0f && m_Drag == DragMode::None)
		{
			const glm::vec2 anchor = ScreenToCanvas(mouse);
			view.Zoom = std::clamp(view.Zoom + io.MouseWheel * c_ZoomStep, c_MinZoom, c_MaxZoom);
			view.Offset = anchor - glm::vec2(mouse.x - m_CanvasMin.x, mouse.y - m_CanvasMin.y) / GetScale();
			view.Fitted = false;
		}

		if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			if (io.KeyAlt)
			{
				// Alt and a click breaks the link into the pin, or the link under the mouse (Esoterica).
				std::string to;
				std::string pin;
				if (m_HoveredPin.Node >= 0 && !m_HoveredPin.IsOutput() && m_Nodes[static_cast<size_t>(m_HoveredPin.Node)].Inputs[m_HoveredPin.Input].Linked)
				{
					to = m_Nodes[static_cast<size_t>(m_HoveredPin.Node)].Id;
					pin = m_Nodes[static_cast<size_t>(m_HoveredPin.Node)].Inputs[m_HoveredPin.Input].Name;
				}
				else if (m_HoveredLink >= 0)
				{
					const LinkLayout& link = m_Links[static_cast<size_t>(m_HoveredLink)];
					to = m_Nodes[link.To].Id;
					pin = m_Nodes[link.To].Inputs[link.Pin].Name;
				}
				if (!to.empty())
				{
					nlohmann::json parameters = { { "to", to }, { "pin", pin } };
					if (to == c_Result)
						parameters["graph"] = m_Owner;
					Request("disconnect", std::move(parameters));
				}
			}
			else
			{
				m_LeftPressed = true;
				m_PressPosition = mouse;
				m_PressedNode = m_HoveredNode;
				m_PressedPin = m_HoveredPin;
			}
		}
		if (hovered && !m_LeftPressed && (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle)))
		{
			m_OtherPressed = true;
			m_PressPosition = mouse;
			m_DragStartOffset = view.Offset;
		}

		const glm::vec2 moved(mouse.x - m_PressPosition.x, mouse.y - m_PressPosition.y);
		const bool beyondThreshold = glm::length(moved) > c_DragThreshold * std::max(1.0f, m_Unit);

		if (m_OtherPressed)
		{
			if (m_Drag == DragMode::None && beyondThreshold)
				m_Drag = DragMode::View;
			if (m_Drag == DragMode::View)
			{
				view.Offset = m_DragStartOffset - moved / GetScale();
				view.Fitted = false;
			}
			const bool rightReleased = ImGui::IsMouseReleased(ImGuiMouseButton_Right);
			if (rightReleased || ImGui::IsMouseReleased(ImGuiMouseButton_Middle))
			{
				if (m_Drag == DragMode::None && rightReleased)
				{
					m_OpenMenu = true;
					m_MenuForLink = false;
					m_MenuNode = m_HoveredNode >= 0 ? m_Nodes[static_cast<size_t>(m_HoveredNode)].Id : std::string();
					m_MenuPosition = ScreenToCanvas(mouse);
					m_MenuFilter.clear();
					// The node clicked joins the selection, as in Esoterica.
					if (m_HoveredNode >= 0 && std::find(m_Selection.begin(), m_Selection.end(), m_Nodes[static_cast<size_t>(m_HoveredNode)].Id) == m_Selection.end())
						m_Selection = { m_Nodes[static_cast<size_t>(m_HoveredNode)].Id };
				}
				m_OtherPressed = false;
				if (m_Drag == DragMode::View)
					m_Drag = DragMode::None;
			}
		}

		if (m_LeftPressed)
		{
			if (m_Drag == DragMode::None && beyondThreshold)
			{
				if (m_PressedPin.Node >= 0)
				{
					m_Drag = DragMode::Link;
				}
				else if (m_PressedNode >= 0)
				{
					m_Drag = DragMode::Nodes;
					const std::string& pressed = m_Nodes[static_cast<size_t>(m_PressedNode)].Id;
					if (std::find(m_Selection.begin(), m_Selection.end(), pressed) == m_Selection.end())
						m_Selection = { pressed };
					m_DraggedNodes.clear();
					for (const std::string& id : m_Selection)
					{
						const auto node = m_NodeIndex.find(id);
						if (node == m_NodeIndex.end())
							continue;
						m_DraggedNodes.insert(node->second);
						// A comment takes the nodes inside its box along (Esoterica's comment drag).
						const NodeLayout& comment = m_Nodes[node->second];
						if (!comment.IsComment)
							continue;
						for (size_t index = 0; index < m_Nodes.size(); index++)
						{
							const NodeLayout& inside = m_Nodes[index];
							if (glm::all(glm::greaterThanEqual(inside.Position, comment.Position))
								&& glm::all(glm::lessThanEqual(inside.Position + inside.Size, comment.Position + comment.Size)))
								m_DraggedNodes.insert(index);
						}
					}
				}
				else
				{
					m_Drag = DragMode::Box;
				}
			}
			if (m_Drag == DragMode::Nodes)
				m_DragOffset = moved / GetScale();

			if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
			{
				const bool toggle = io.KeyCtrl || io.KeyShift;
				switch (m_Drag)
				{
					case DragMode::None:
					{
						if (m_PressedNode < 0)
						{
							if (!toggle)
								m_Selection.clear();
							break;
						}
						const std::string& id = m_Nodes[static_cast<size_t>(m_PressedNode)].Id;
						const auto selected = std::find(m_Selection.begin(), m_Selection.end(), id);
						if (!toggle)
							m_Selection = { id };
						else if (selected != m_Selection.end())
							m_Selection.erase(selected);
						else
							m_Selection.push_back(id);
						break;
					}
					case DragMode::Nodes:
					{
						if (m_DragOffset != glm::vec2(0.0f))
						{
							nlohmann::json positions = nlohmann::json::object();
							for (const size_t node : m_DraggedNodes)
							{
								const glm::vec2 position = glm::round(m_Nodes[node].Position + m_DragOffset);
								positions[m_Nodes[node].Id] = { position.x, position.y };
								// The preview stays until the edited document is drawn.
								m_Nodes[node].Position = position;
							}
							Request("moveNodes", { { "positions", std::move(positions) }, { "graph", m_Owner } });
						}
						break;
					}
					case DragMode::Link:
					{
						std::string from;
						std::string to;
						std::string pin;
						if (m_HoveredPin.Node >= 0)
						{
							if (ResolveLink(m_PressedPin, m_HoveredPin, from, to, pin) && !AnimationGraphEdit::CheckLink(data, registry, m_LayoutGraph, from, to, pin))
								Request("connect", { { "from", from }, { "to", to }, { "pin", pin } });
						}
						else if (hovered && m_HoveredNode < 0 && m_PressedPin.Node >= 0)
						{
							// Let go on empty canvas: the node types that may join the pin (Esoterica's auto-connect menu).
							OpenLinkMenu(m_PressedPin, mouse);
						}
						break;
					}
					case DragMode::Box:
					{
						const ImVec2 boxMin = ImMin(m_PressPosition, mouse);
						const ImVec2 boxMax = ImMax(m_PressPosition, mouse);
						if (!toggle)
							m_Selection.clear();
						for (size_t index = 0; index < m_Nodes.size(); index++)
						{
							const ImVec2 min = CanvasToScreen(GetNodePosition(index));
							const ImVec2 max = CanvasToScreen(GetNodePosition(index) + m_Nodes[index].Size);
							// Nodes the box touches; comments only when it holds them whole (a box drawn inside one leaves it).
							const bool hit = m_Nodes[index].IsComment ? min.x >= boxMin.x && min.y >= boxMin.y && max.x <= boxMax.x && max.y <= boxMax.y
																	  : Overlaps(min, max, boxMin, boxMax);
							if (hit && std::find(m_Selection.begin(), m_Selection.end(), m_Nodes[index].Id) == m_Selection.end())
								m_Selection.push_back(m_Nodes[index].Id);
						}
						break;
					}
					case DragMode::View:
						break;
				}
				m_LeftPressed = false;
				m_PressedNode = -1;
				m_PressedPin = {};
				m_DraggedNodes.clear();
				m_DragOffset = glm::vec2(0.0f);
				if (m_Drag != DragMode::View)
					m_Drag = DragMode::None;
			}
		}

		// A double-click on a state machine node shows its states (Esoterica opens child graphs so).
		if (hovered && m_Drag == DragMode::None && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && m_HoveredNode >= 0 && m_HoveredPin.Node < 0
			&& m_Nodes[static_cast<size_t>(m_HoveredNode)].IsStateMachine)
			m_OpenRequest = m_Nodes[static_cast<size_t>(m_HoveredNode)].Id;

		if (!m_Focused || m_Drag != DragMode::None || io.WantTextInput)
			return;
		if (KeymapInput::IsPressed(KeymapActions::c_GraphDelete))
			DeleteSelection();
		// Frame all (Esoterica's and the Scene view's F).
		if (KeymapInput::IsPressed(KeymapActions::c_GraphFrameAll))
			ResetView();
		if (KeymapInput::IsPressed(KeymapActions::c_GraphCopy))
			CopySelection(data, registry);
		// Blender's Shift+A: the node menu, at the mouse when it is over the canvas.
		if (KeymapInput::IsPressed(KeymapActions::c_GraphAddNode))
		{
			const ImVec2 at = hovered ? mouse : ImVec2((m_CanvasMin.x + m_CanvasMax.x) * 0.5f, (m_CanvasMin.y + m_CanvasMax.y) * 0.5f);
			m_OpenMenu = true;
			m_MenuForLink = false;
			m_MenuNode.clear();
			m_MenuPosition = ScreenToCanvas(at);
			m_MenuFilter.clear();
		}
		if (KeymapInput::IsPressed(KeymapActions::c_GraphPaste))
		{
			// At the mouse when it is over the canvas, else in the middle of the view.
			const ImVec2 at = hovered ? mouse : ImVec2((m_CanvasMin.x + m_CanvasMax.x) * 0.5f, (m_CanvasMin.y + m_CanvasMax.y) * 0.5f);
			PasteClipboard(ScreenToCanvas(at));
		}
	}

	void AnimationGraphCanvas::CopySelection(const AnimationGraphData& data, const AnimationNodeRegistry& registry)
	{
		std::vector<std::string> ids;
		for (const std::string& id : m_Selection)
		{
			if (id != c_Result)
				ids.push_back(id);
		}
		if (ids.empty())
			return;
		const nlohmann::json clipboard = { { c_ClipboardKey, AnimationGraphEdit::Copy(data, registry, m_LayoutGraph, ids) } };
		// JsonUtils::Dump replaces invalid UTF-8 (a hand-edited name) instead of throwing as nlohmann's dump does.
		ImGui::SetClipboardText(JsonUtils::Dump(clipboard).c_str());
	}

	void AnimationGraphCanvas::PasteClipboard(const glm::vec2& position)
	{
		const char* text = ImGui::GetClipboardText();
		if (!text)
			return;
		// The clipboard is anyone's: what is no graph fragment of ours is left alone.
		const nlohmann::json clipboard = nlohmann::json::parse(text, nullptr, false);
		if (clipboard.is_discarded() || !clipboard.is_object() || !clipboard.contains(c_ClipboardKey) || !clipboard[c_ClipboardKey].is_object())
			return;
		Request("paste", { { "graph", m_Owner }, { "data", clipboard[c_ClipboardKey] }, { "position", { std::round(position.x), std::round(position.y) } } }, true);
	}

	void AnimationGraphCanvas::DrawCanvasGrid(ImDrawList& drawList, const ImVec2& min, const ImVec2& max, const glm::vec2& offset, float scale)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		drawList.AddRectFilled(min, max, UI::ToColorU32(colors.Chrome));
		const float spacing = c_GridSpacing * scale;
		// Lines closer than a few pixels would fill the canvas: the grid fades out first.
		if (spacing < 4.0f)
			return;
		const ImU32 color = UI::ToColorU32(colors.Border, 0.5f);
		const float startX = -std::fmod(offset.x * scale, spacing);
		const float startY = -std::fmod(offset.y * scale, spacing);
		for (float x = min.x + (startX < 0.0f ? startX + spacing : startX); x < max.x; x += spacing)
			drawList.AddLine(ImVec2(x, min.y), ImVec2(x, max.y), color);
		for (float y = min.y + (startY < 0.0f ? startY + spacing : startY); y < max.y; y += spacing)
			drawList.AddLine(ImVec2(min.x, y), ImVec2(max.x, y), color);
	}

	void AnimationGraphCanvas::DrawEmptyHint(ImDrawList& drawList) const
	{
		// A graph with nothing but its Result (and comments): how to start, in the middle of the canvas, below the nodes there
		// (a new graph frames its Result in the middle, where the hint would cover it).
		const bool empty = std::all_of(m_Nodes.begin(), m_Nodes.end(), [](const NodeLayout& node) { return node.IsResult || node.IsComment; });
		if (!empty)
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const char* hint = c_EmptyGraphHint;
		const ImVec2 size = ImGui::CalcTextSize(hint);
		ImVec2 position(std::round((m_CanvasMin.x + m_CanvasMax.x - size.x) * 0.5f), std::round((m_CanvasMin.y + m_CanvasMax.y - size.y) * 0.5f));
		const float gap = ImGui::GetFontSize() * 0.75f;
		for (size_t index = 0; index < m_Nodes.size(); index++)
		{
			const glm::vec2 node = GetNodePosition(index);
			const ImVec2 min = CanvasToScreen(node);
			const ImVec2 max = CanvasToScreen(node + m_Nodes[index].Size);
			if (Overlaps(min, max, ImVec2(position.x - gap, position.y - gap), ImVec2(position.x + size.x + gap, position.y + size.y + gap)))
				position.y = std::round(max.y + gap);
		}
		drawList.AddText(position, UI::ToColorU32(colors.TextSecondary), hint);
		UI::ItemProbe::RecordRect("AnimationGraph.EmptyHint", position, ImVec2(position.x + size.x, position.y + size.y), true, 0, hint);
	}

	void AnimationGraphCanvas::DrawGrid(ImDrawList& drawList) const
	{
		DrawCanvasGrid(drawList, m_CanvasMin, m_CanvasMax, GetViewOffset(), GetScale());
	}

	void AnimationGraphCanvas::DrawLinks(ImDrawList& drawList)
	{
		const float scale = GetScale();
		const float thickness = std::max(1.0f, 2.0f * scale);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		for (size_t index = 0; index < m_Links.size(); index++)
		{
			const LinkLayout& link = m_Links[index];
			ImVec2 points[4];
			GetLinkCurve(CanvasToScreen(GetOutputPosition(link.From)), CanvasToScreen(GetInputPosition(link.To, link.Pin)), scale, points);
			ImVec2 min;
			ImVec2 max;
			GetCurveBounds(points, min, max);
			if (!Overlaps(min, max, m_CanvasMin, m_CanvasMax))
				continue;
			m_DrawnLinks++;
			const bool hovered = static_cast<int32_t>(index) == m_HoveredLink;
			const AnimationGraphNodeDebug* debug = m_NodeDebug.empty() ? nullptr : m_NodeDebug[link.From];
			if (m_NodeDebug.empty() || hovered)
			{
				const ImU32 color = UI::ToColorU32(hovered ? colors.AccentHover : GetTypeColor(link.Type));
				drawList.AddBezierCubic(points[0], points[1], points[2], points[3], color, hovered ? thickness * 1.5f : thickness);
				continue;
			}
			// Debug mode: what the update did not use fades; what it used is drawn wider, with what went through it.
			const bool active = debug && debug->Active;
			drawList.AddBezierCubic(points[0], points[1], points[2], points[3], UI::ToColorU32(GetTypeColor(link.Type), active ? 1.0f : 0.25f),
				active ? thickness * 1.5f : thickness);
			if (!active || ImGui::GetFontSize() * GetZoom() < 5.0f)
				continue;
			std::array<char, 48> text {};
			std::string_view label;
			if (link.Type == GraphValueType::Pose || link.Type == GraphValueType::Layer)
			{
				const auto result = fmt::format_to_n(text.data(), text.size() - 1, "{:.2f}", debug->Weight);
				label = std::string_view(text.data(), std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1));
			}
			else if (debug->HasValue)
			{
				label = FormatGraphValue(link.Type, debug->Value, text);
			}
			if (label.empty())
				continue;
			// At the curve's middle (the cubic at t = 0.5), on a plate so it reads over the grid.
			const ImVec2 middle((points[0].x + 3.0f * (points[1].x + points[2].x) + points[3].x) * 0.125f,
				(points[0].y + 3.0f * (points[1].y + points[2].y) + points[3].y) * 0.125f);
			ImFont* font = ImGui::GetFont();
			const float fontSize = ImGui::GetFontSize() * GetZoom();
			const ImVec2 size = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.data(), label.data() + label.size());
			const ImVec2 padding(3.0f * scale, 1.0f * scale);
			const ImVec2 plateMin(middle.x - size.x * 0.5f - padding.x, middle.y - size.y * 0.5f - padding.y);
			const ImVec2 plateMax(middle.x + size.x * 0.5f + padding.x, middle.y + size.y * 0.5f + padding.y);
			drawList.AddRectFilled(plateMin, plateMax, UI::ToColorU32(colors.Chrome, 0.85f), 3.0f * scale);
			drawList.AddText(font, fontSize, ImVec2(plateMin.x + padding.x, plateMin.y + padding.y), UI::ToColorU32(colors.Text), label.data(), label.data() + label.size());
		}
	}

	void AnimationGraphCanvas::ResolveDebug()
	{
		if (!m_Debug || !m_Debug->IsShown())
		{
			m_NodeDebug.clear();
			return;
		}
		m_NodeDebug.resize(m_Nodes.size());
		for (size_t index = 0; index < m_Nodes.size(); index++)
		{
			const NodeLayout& node = m_Nodes[index];
			m_NodeDebug[index] = node.IsComment || node.IsResult ? nullptr : m_Debug->FindNode(node.Id);
		}
	}

	void AnimationGraphCanvas::DrawNodeDebug(ImDrawList& drawList, size_t index, const ImVec2& min, const ImVec2& max)
	{
		const NodeLayout& node = m_Nodes[index];
		if (node.IsResult)
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float scale = GetScale();
		const float rounding = c_Rounding * scale;
		const AnimationGraphNodeDebug* debug = m_NodeDebug[index];
		std::array<char, 64> text {};
		std::string_view probe = "inactive";
		if (!debug || !debug->Active)
		{
			// Not run by the update (or not in the graph that runs: the document changed since): dimmed.
			drawList.AddRectFilled(min, max, UI::ToColorU32(colors.Chrome, 0.6f), rounding);
			UI::ItemProbe::RecordRect(node.DebugProbe, min, max, true, 0, probe);
			return;
		}
		// Lit: Esoterica's active node border.
		drawList.AddRect(ImVec2(min.x - 2.0f * scale, min.y - 2.0f * scale), ImVec2(max.x + 2.0f * scale, max.y + 2.0f * scale),
			UI::ToColorU32(colors.Success), rounding, std::max(1.5f, 2.0f * scale));
		if (node.Output == GraphValueType::Pose || node.Output == GraphValueType::Layer)
		{
			const auto result = fmt::format_to_n(text.data(), text.size() - 1, "active {:.2f}", debug->Weight);
			probe = std::string_view(text.data(), std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1));
		}
		else
		{
			std::array<char, 48> value {};
			const std::string_view formatted = debug->HasValue ? FormatGraphValue(node.Output, debug->Value, value) : std::string_view();
			const auto result = fmt::format_to_n(text.data(), text.size() - 1, "active {}", formatted);
			probe = std::string_view(text.data(), std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1));
		}
		UI::ItemProbe::RecordRect(node.DebugProbe, min, max, true, UI::ToColorU32(colors.Success), probe);
		if (node.Output != GraphValueType::Pose || !(debug->Duration > 0.0f))
			return;
		// The time bar under the node (Esoterica's pose node debug info): how far through its duration it is, and the seconds.
		const float barHeight = std::max(2.0f, 4.0f * scale);
		const ImVec2 barMin(min.x, max.y + 3.0f * scale);
		const ImVec2 barMax(max.x, barMin.y + barHeight);
		const float fraction = std::clamp(debug->CurrentTime, 0.0f, 1.0f);
		drawList.AddRectFilled(barMin, barMax, UI::ToColorU32(colors.Control), barHeight * 0.5f);
		drawList.AddRectFilled(barMin, ImVec2(barMin.x + (barMax.x - barMin.x) * fraction, barMax.y), UI::ToColorU32(colors.Accent), barHeight * 0.5f);
		const float fontSize = ImGui::GetFontSize() * GetZoom() * 0.85f;
		if (fontSize < 5.0f)
			return;
		const auto result = fmt::format_to_n(text.data(), text.size() - 1, "{:.2f}/{:.2f}s", debug->CurrentTime * debug->Duration, debug->Duration);
		const size_t length = std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1);
		drawList.AddText(ImGui::GetFont(), fontSize, ImVec2(barMin.x, barMax.y + 1.0f * scale), UI::ToColorU32(colors.TextSecondary), text.data(), text.data() + length);
	}

	void AnimationGraphCanvas::DrawNodes(ImDrawList& drawList)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float scale = GetScale();
		const float zoom = GetZoom();
		ImFont* font = ImGui::GetFont();
		const float fontSize = ImGui::GetFontSize() * zoom;
		// Text too small to read is left out (Esoterica draws none below its minimum zoom either).
		const bool drawText = fontSize >= 5.0f;
		const float rounding = c_Rounding * scale;
		const float pinRadius = std::max(2.0f, c_PinRadius * scale);
		const float padding = c_Padding * scale;

		for (size_t index = 0; index < m_Nodes.size(); index++)
		{
			const NodeLayout& node = m_Nodes[index];
			const glm::vec2 position = GetNodePosition(index);
			const ImVec2 min = CanvasToScreen(position);
			const ImVec2 max = CanvasToScreen(position + node.Size);
			if (!Overlaps(min, max, m_CanvasMin, m_CanvasMax))
				continue;
			m_DrawnNodes++;
			const bool selected = std::find(m_Selection.begin(), m_Selection.end(), node.Id) != m_Selection.end();
			const bool hovered = static_cast<int32_t>(index) == m_HoveredNode;
			const ImVec2 titleMax(max.x, min.y + c_TitleHeight * scale);

			if (node.IsComment)
			{
				// A translucent box with its text: the first line in the title bar, the rest wrapped below.
				drawList.AddRectFilled(min, max, UI::ToColorU32(colors.Accent, 0.06f), rounding);
				drawList.AddRectFilled(min, titleMax, UI::ToColorU32(colors.Accent, 0.22f), rounding, ImDrawFlags_RoundCornersTop);
				drawList.AddRect(min, max, UI::ToColorU32(selected ? colors.Accent : hovered ? colors.TextSecondary : colors.Border), rounding,
					selected ? std::max(1.0f, 2.0f * zoom) : 1.0f);
				if (drawText)
				{
					const ImVec4 clip(min.x, min.y, max.x, max.y);
					const ImVec2 titleSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, node.Title.c_str());
					drawList.AddText(font, fontSize, ImVec2(min.x + padding, min.y + (c_TitleHeight * scale - titleSize.y) * 0.5f), UI::ToColorU32(colors.Text),
						node.Title.c_str(), nullptr, 0.0f, &clip);
					if (!node.Text.empty())
					{
						drawList.AddText(font, fontSize, ImVec2(min.x + padding, titleMax.y + padding * 0.5f), UI::ToColorU32(colors.TextSecondary),
							node.Text.c_str(), nullptr, std::max(1.0f, max.x - min.x - padding * 2.0f), &clip);
					}
				}
				continue;
			}

			drawList.AddRectFilled(min, max, UI::ToColorU32(colors.Raised), rounding);
			const ImVec4 titleColor = node.IsResult ? colors.AccentMuted : GetTitleColor(node.Output);
			drawList.AddRectFilled(min, titleMax, UI::ToColorU32(titleColor), rounding, ImDrawFlags_RoundCornersTop);
			const ImVec4 border = selected ? colors.Accent : hovered ? colors.TextSecondary : colors.Border;
			drawList.AddRect(min, max, UI::ToColorU32(border), rounding, selected ? std::max(1.0f, 2.0f * zoom) : 1.0f);
			if (drawText)
			{
				const ImVec2 titleSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, node.Title.c_str());
				const ImVec2 titlePosition(min.x + padding, min.y + (c_TitleHeight * scale - titleSize.y) * 0.5f);
				drawList.AddText(font, fontSize, titlePosition, UI::ToColorU32(colors.Text), node.Title.c_str());
				if (!node.Detail.empty())
				{
					const float rowMiddle = titleMax.y + c_RowHeight * scale * 0.5f;
					drawList.AddText(font, fontSize, ImVec2(min.x + padding, rowMiddle - fontSize * 0.5f), UI::ToColorU32(colors.TextSecondary), node.Detail.c_str());
				}
			}

			for (uint32_t input = 0; input < node.Inputs.size(); input++)
			{
				const PinLayout& pin = node.Inputs[input];
				const ImVec2 center = CanvasToScreen(GetInputPosition(index, input));
				const bool pinHovered = m_HoveredPin.Node == static_cast<int32_t>(index) && m_HoveredPin.Input == input;
				const ImU32 color = UI::ToColorU32(GetTypeColor(pin.Type));
				if (pin.Linked)
					drawList.AddCircleFilled(center, pinRadius, color);
				else
					drawList.AddCircle(center, pinRadius, color, 0, std::max(1.0f, 1.5f * zoom));
				if (pinHovered)
					drawList.AddCircle(center, pinRadius + 2.0f, UI::ToColorU32(colors.AccentHover));
				if (drawText)
				{
					const ImVec2 labelPosition(center.x + pinRadius + padding * 0.5f, center.y - fontSize * 0.5f);
					drawList.AddText(font, fontSize, labelPosition, UI::ToColorU32(pin.Required ? colors.Text : colors.TextSecondary), pin.Name.c_str());
				}
			}
			if (node.HasOutput)
			{
				const ImVec2 center = CanvasToScreen(GetOutputPosition(index));
				drawList.AddCircleFilled(center, pinRadius, UI::ToColorU32(GetTypeColor(node.Output)));
				if (m_HoveredPin.Node == static_cast<int32_t>(index) && m_HoveredPin.IsOutput())
					drawList.AddCircle(center, pinRadius + 2.0f, UI::ToColorU32(colors.AccentHover));
			}
			if (!m_NodeDebug.empty())
				DrawNodeDebug(drawList, index, min, max);
		}
	}

	void AnimationGraphCanvas::DrawDragPreview(ImDrawList& drawList, const AnimationGraphData& data, const AnimationNodeRegistry& registry, const ImVec2& mouse)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		if (m_Drag == DragMode::Box)
		{
			const ImVec2 min = ImMin(m_PressPosition, mouse);
			const ImVec2 max = ImMax(m_PressPosition, mouse);
			drawList.AddRectFilled(min, max, UI::ToColorU32(colors.Accent, 0.15f));
			drawList.AddRect(min, max, UI::ToColorU32(colors.Accent));
			return;
		}
		if (m_MenuForLink && m_LinkMenuShown)
		{
			// The dropped link waits for the menu's choice: drawn from its pin to where the menu opened.
			const auto found = m_NodeIndex.find(m_MenuLinkNode);
			if (found == m_NodeIndex.end())
				return;
			const NodeLayout& node = m_Nodes[found->second];
			std::optional<ImVec2> pinPosition;
			if (m_MenuLinkPin.empty() && node.HasOutput)
				pinPosition = CanvasToScreen(GetOutputPosition(found->second));
			for (uint32_t input = 0; input < node.Inputs.size() && !m_MenuLinkPin.empty(); input++)
			{
				if (node.Inputs[input].Name == m_MenuLinkPin)
					pinPosition = CanvasToScreen(GetInputPosition(found->second, input));
			}
			if (!pinPosition)
				return;
			ImVec2 points[4];
			const ImVec2 end = CanvasToScreen(m_MenuPosition);
			if (m_MenuLinkPin.empty())
				GetLinkCurve(*pinPosition, end, GetScale(), points);
			else
				GetLinkCurve(end, *pinPosition, GetScale(), points);
			drawList.AddBezierCubic(points[0], points[1], points[2], points[3], UI::ToColorU32(GetTypeColor(m_MenuLinkType)), std::max(1.0f, 2.0f * GetScale()));
			return;
		}
		if (m_Drag != DragMode::Link || m_PressedPin.Node < 0)
			return;
		const size_t node = static_cast<size_t>(m_PressedPin.Node);
		const bool fromOutput = m_PressedPin.IsOutput();
		const ImVec2 pinPosition = CanvasToScreen(fromOutput ? GetOutputPosition(node) : GetInputPosition(node, m_PressedPin.Input));
		const GraphValueType type = fromOutput ? m_Nodes[node].Output : m_Nodes[node].Inputs[m_PressedPin.Input].Type;
		// Over a pin the link turns green where it may go and red where it may not (Esoterica's valid and invalid colors).
		ImVec4 color = GetTypeColor(type);
		std::string from;
		std::string to;
		std::string pin;
		if (m_HoveredPin.Node >= 0)
		{
			const bool valid = ResolveLink(m_PressedPin, m_HoveredPin, from, to, pin) && !AnimationGraphEdit::CheckLink(data, registry, m_LayoutGraph, from, to, pin);
			color = valid ? colors.Success : colors.Error;
		}
		ImVec2 points[4];
		if (fromOutput)
			GetLinkCurve(pinPosition, mouse, GetScale(), points);
		else
			GetLinkCurve(mouse, pinPosition, GetScale(), points);
		drawList.AddBezierCubic(points[0], points[1], points[2], points[3], UI::ToColorU32(color), std::max(1.0f, 2.0f * GetScale()));
	}

	void AnimationGraphCanvas::DrawContextMenu(const AnimationNodeRegistry& registry)
	{
		if (m_OpenMenu)
		{
			ImGui::OpenPopup("##AnimationGraphMenu");
			m_OpenMenu = false;
		}
		m_LinkMenuShown = false;
		if (!ImGui::BeginPopup("##AnimationGraphMenu"))
		{
			// Closed without a choice (Escape, a click elsewhere): the dropped link goes.
			m_MenuForLink = false;
			return;
		}
		if (m_MenuForLink)
		{
			DrawLinkMenu(registry);
			ImGui::EndPopup();
			return;
		}

		if (!m_MenuNode.empty())
		{
			// The node clicked, wherever a layout rebuilt since (an undo, an agent's edit) put it; gone, the menu closes.
			const auto found = m_NodeIndex.find(m_MenuNode);
			if (found == m_NodeIndex.end())
			{
				ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
				return;
			}
			const NodeLayout& node = m_Nodes[found->second];
			ImGui::TextDisabled("%s", node.IsComment ? "Comment" : node.Title.c_str());
			UI::ItemProbe::Record("AnimationGraph.Menu.Header", true, 0, node.Id);
			ImGui::Separator();
			if (m_AssetMenu && node.Asset.IsValid())
				m_AssetMenu(node.Asset);
			if (node.HasDynamicInputs)
			{
				const AnimationNodeDescriptor* descriptor = registry.Find(node.Type);
				const bool canAdd = descriptor && descriptor->DynamicInputs && node.DynamicInputs < descriptor->DynamicInputs->Max;
				const bool canRemove = descriptor && descriptor->DynamicInputs && node.DynamicInputs > descriptor->DynamicInputs->Min;
				if (ImGui::MenuItem("Add input", nullptr, false, canAdd))
					Request("setNodeProperties", { { "node", node.Id }, { "dynamicInputs", node.DynamicInputs + 1 } });
				UI::ItemProbe::Record("AnimationGraph.Menu.AddInput", canAdd);
				if (ImGui::MenuItem("Remove input", nullptr, false, canRemove))
					Request("setNodeProperties", { { "node", node.Id }, { "dynamicInputs", node.DynamicInputs - 1 } });
				UI::ItemProbe::Record("AnimationGraph.Menu.RemoveInput", canRemove);
			}
			if (node.IsStateMachine)
			{
				if (ImGui::MenuItem("Open states"))
					m_OpenRequest = node.Id;
				UI::ItemProbe::Record("AnimationGraph.Menu.Open");
			}
			const bool canCopy = std::any_of(m_Selection.begin(), m_Selection.end(), [](const std::string& id) { return id != c_Result; });
			if (ImGui::MenuItem("Copy", KeymapInput::GetShortcutText(KeymapActions::c_GraphCopy), false, canCopy) && m_LayoutData && m_LayoutRegistry)
				CopySelection(*m_LayoutData, *m_LayoutRegistry);
			UI::ItemProbe::Record("AnimationGraph.Menu.Copy", canCopy);
			const bool canDelete = canCopy;
			if (ImGui::MenuItem("Delete", KeymapInput::GetShortcutText(KeymapActions::c_GraphDelete), false, canDelete))
				DeleteSelection();
			UI::ItemProbe::Record("AnimationGraph.Menu.Delete", canDelete);
			ImGui::EndPopup();
			return;
		}

		if (ImGui::MenuItem("Paste", KeymapInput::GetShortcutText(KeymapActions::c_GraphPaste)))
			PasteClipboard(m_MenuPosition);
		UI::ItemProbe::Record("AnimationGraph.Menu.Paste");
		const bool aroundSelection = std::any_of(m_Selection.begin(), m_Selection.end(), [this](const std::string& id) { return m_NodeIndex.contains(id); });
		if (ImGui::MenuItem(aroundSelection ? "Add comment around the selection" : "Add comment"))
			AddComment();
		UI::ItemProbe::Record("AnimationGraph.Menu.AddComment");
		ImGui::Separator();
		const std::function<void(const AnimationNodeDescriptor&)> item = [&](const AnimationNodeDescriptor& descriptor)
		{
			if (ImGui::MenuItem(descriptor.DisplayName.c_str()))
			{
				Request("addNode", { { "type", descriptor.Name }, { "graph", m_Owner },
					{ "position", { std::round(m_MenuPosition.x), std::round(m_MenuPosition.y) } } }, true);
			}
			UI::ItemProbe::Record(fmt::format("AnimationGraph.Menu.Type.{}", descriptor.Name));
			if (!descriptor.Description.empty() && UI::IsTooltipDue())
				UI::Tooltip(descriptor.Description);
		};
		DrawNodeTypes(registry, [](const AnimationNodeDescriptor&) { return true; }, item);
		ImGui::EndPopup();
	}

	void AnimationGraphCanvas::DrawNodeTypes(const AnimationNodeRegistry& registry, const std::function<bool(const AnimationNodeDescriptor&)>& fits,
		const std::function<void(const AnimationNodeDescriptor&)>& item)
	{
		// Node types by category, or those whose names hold the search text.
		if (ImGui::IsWindowAppearing())
			ImGui::SetKeyboardFocusHere();
		UI::SearchField("AnimationGraph.Menu.Search", m_MenuFilter, "Search node types", ImGui::GetFontSize() * 14.0f);
		ImGui::Separator();
		auto lower = [](std::string text)
		{
			std::transform(text.begin(), text.end(), text.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return text;
		};
		const std::string filter = lower(m_MenuFilter);
		auto matches = [&](const AnimationNodeDescriptor& descriptor)
		{
			return filter.empty() || lower(descriptor.DisplayName).find(filter) != std::string::npos || lower(descriptor.Name).find(filter) != std::string::npos;
		};
		bool any = false;
		if (!m_MenuFilter.empty())
		{
			for (const AnimationNodeDescriptor* descriptor : registry.GetAll())
			{
				if (!fits(*descriptor) || !matches(*descriptor))
					continue;
				any = true;
				item(*descriptor);
			}
		}
		else
		{
			// Categories are paths ("Blends/Directional"): a menu per level, as Esoterica's category tree.
			MenuCategory categories;
			for (const AnimationNodeDescriptor* descriptor : registry.GetAll())
			{
				if (!fits(*descriptor))
					continue;
				any = true;
				MenuCategory* level = &categories;
				std::string_view path = descriptor->Category;
				while (!path.empty())
				{
					const size_t separator = path.find('/');
					level = &level->Children[std::string(path.substr(0, separator))];
					path = separator == std::string_view::npos ? std::string_view() : path.substr(separator + 1);
				}
				level->Types.push_back(descriptor);
			}
			DrawMenuCategory(categories, {}, item);
		}
		if (!any)
			ImGui::TextDisabled("%s", m_MenuFilter.empty() ? "No node type fits" : "No node type matches");
	}

	void AnimationGraphCanvas::OpenLinkMenu(const PinHit& pin, const ImVec2& mouse)
	{
		const NodeLayout& node = m_Nodes[static_cast<size_t>(pin.Node)];
		const GraphValueType type = pin.IsOutput() ? node.Output : node.Inputs[pin.Input].Type;
		if (type == GraphValueType::Unknown)
			return;
		m_OpenMenu = true;
		m_MenuForLink = true;
		m_MenuNode.clear();
		m_MenuLinkNode = node.Id;
		m_MenuLinkPin = pin.IsOutput() ? std::string() : node.Inputs[pin.Input].Name;
		m_MenuLinkType = type;
		m_MenuPosition = ScreenToCanvas(mouse);
		m_MenuFilter.clear();
	}

	void AnimationGraphCanvas::DrawLinkMenu(const AnimationNodeRegistry& registry)
	{
		// The pin's node, wherever a layout rebuilt since (an undo, an agent's edit) put it; gone, the menu closes.
		if (!m_NodeIndex.contains(m_MenuLinkNode))
		{
			ImGui::CloseCurrentPopup();
			return;
		}
		m_LinkMenuShown = true;
		const bool fromOutput = m_MenuLinkPin.empty();
		const std::string header = fmt::format("Node types with {} {} {}", m_MenuLinkType == GraphValueType::ID ? "an" : "a", GraphValueTypeToString(m_MenuLinkType),
			fromOutput ? "input" : "output");
		ImGui::TextDisabled("%s", header.c_str());
		UI::ItemProbe::Record("AnimationGraph.Menu.Link", true, 0, header);
		// From an output: types with an input of its type, which it feeds. From an input: types whose output it takes.
		auto fits = [this, fromOutput](const AnimationNodeDescriptor& descriptor)
		{
			return fromOutput ? AnimationGraphEdit::FindCompatibleInput(descriptor, m_MenuLinkType).has_value() : descriptor.Output == m_MenuLinkType;
		};
		const float textToUnits = c_UnitsPerText / std::max(1.0f, ImGui::GetFontSize());
		const std::function<void(const AnimationNodeDescriptor&)> item = [&](const AnimationNodeDescriptor& descriptor)
		{
			if (ImGui::MenuItem(descriptor.DisplayName.c_str()))
			{
				// Placed so that the pin it links by sits where the link was let go: its output there (it feeds the input dragged
				// from), else the input it takes the dragged output by.
				glm::vec2 position = m_MenuPosition;
				nlohmann::json connect;
				if (fromOutput)
				{
					connect = { { "from", m_MenuLinkNode } };
					const std::optional<std::string> pin = AnimationGraphEdit::FindCompatibleInput(descriptor, m_MenuLinkType);
					const uint32_t inputs = descriptor.DynamicInputs ? std::max(descriptor.DynamicInputs->GetInitialCount(), 1u) : 0;
					const std::optional<AnimationNodeDescriptor::ResolvedPin> resolved = pin ? descriptor.FindInput(*pin, inputs) : std::nullopt;
					position.y -= c_TitleHeight + c_RowHeight * (static_cast<float>(resolved ? resolved->Index : 0) + 0.5f);
				}
				else
				{
					connect = { { "to", m_MenuLinkNode }, { "pin", m_MenuLinkPin } };
					float labels = 0.0f;
					const uint32_t inputs = descriptor.DynamicInputs ? descriptor.DynamicInputs->GetInitialCount() : 0;
					for (uint32_t input = 0; input < descriptor.GetInputCount(inputs); input++)
					{
						const std::string name = descriptor.GetInputName(input);
						labels = std::max(labels, ImGui::CalcTextSize(name.c_str()).x * textToUnits);
					}
					position -= glm::vec2(AnimationGraphEdit::GetNodeWidth(ImGui::CalcTextSize(descriptor.DisplayName.c_str()).x * textToUnits, labels), c_TitleHeight * 0.5f);
				}
				Request("addNode", { { "type", descriptor.Name }, { "graph", m_Owner }, { "position", { std::round(position.x), std::round(position.y) } },
					{ "connect", std::move(connect) } }, true);
				m_MenuForLink = false;
			}
			UI::ItemProbe::Record(fmt::format("AnimationGraph.Menu.Type.{}", descriptor.Name));
			if (!descriptor.Description.empty() && UI::IsTooltipDue())
				UI::Tooltip(descriptor.Description);
		};
		DrawNodeTypes(registry, fits, item);
	}

	void AnimationGraphCanvas::RefreshAssetTitles()
	{
		const Ref<AssetManagerBase>& assets = AssetManager::GetActive();
		m_TitleAssetsVersion = assets ? assets->GetMetadataVersion() : 0;
		const float textToUnits = c_UnitsPerText / std::max(1.0f, ImGui::GetFontSize());
		auto measure = [textToUnits](std::string_view text) { return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x * textToUnits; };
		for (NodeLayout& node : m_Nodes)
		{
			if (!node.TitleAsset.IsValid())
				continue;
			float labels = 0.0f;
			for (const PinLayout& pin : node.Inputs)
				labels = std::max(labels, pin.LabelWidth);
			const float plain = AnimationGraphEdit::GetNodeWidth(measure(node.BaseTitle), labels);
			node.Size.x = plain;
			node.Title = node.BaseTitle;
			const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(node.TitleAsset) : std::nullopt;
			if (!metadata)
				continue;
			const std::string& name = metadata->Name.empty() ? metadata->Path : metadata->Name;
			const std::string title = fmt::format("{} \xC2\xB7 {}", node.BaseTitle, name);
			// The node grows to show the name, up to a width placement and Tidy leave room for; the title bar's room is what
			// AnimationGraphEdit::GetNodeWidth gives the title, in the font's pixels.
			node.Size.x = std::max(plain, std::min(AnimationGraphEdit::GetNodeWidth(measure(title), labels), c_MaxAssetTitleNodeWidth));
			node.Title = UI::ElideEnd(title, (node.Size.x - c_Padding * 3.0f) / textToUnits);
		}
	}

	void AnimationGraphCanvas::Tidy()
	{
		Request("layout", { { "graph", m_Owner } });
	}

	void AnimationGraphCanvas::Draw(const AnimationGraphData& data, const AnimationNodeRegistry& registry, uint32_t graph, uint64_t version, const EditFunction& edit,
		const ImVec2& size)
	{
		ST_PROFILE_FUNCTION();
		const std::string owner = AnimationGraphEdit::GetGraphOwner(data, graph);
		const bool otherGraph = owner != m_Owner || graph != m_LayoutGraph;
		m_Owner = owner;
		const float fontSize = ImGui::GetFontSize();
		m_Unit = fontSize / c_UnitsPerText;
		if (version != m_LayoutVersion || otherGraph || fontSize != m_LayoutFontSize || &registry != m_LayoutRegistry || &data != m_LayoutData)
		{
			// Another graph starts without an interaction; the selection keeps only its nodes (ids are unique in a document, so a
			// selection made for the graph shown next, as navigation makes it, stays, with the results it names).
			if (otherGraph)
			{
				CancelInteraction();
				// Every graph has results of that id: those of the graph shown before go.
				if (!m_SelectionGiven)
					std::erase(m_Selection, std::string(c_Result));
			}
			RebuildLayout(data, registry, graph);
			m_LayoutVersion = version;
			m_LayoutGraph = graph;
			m_LayoutFontSize = fontSize;
			m_LayoutRegistry = &registry;
			m_LayoutData = &data;
			m_PressedNode = -1;
			m_PressedPin = {};
			if (m_Drag == DragMode::Nodes || m_Drag == DragMode::Link)
			{
				m_Drag = DragMode::None;
				m_LeftPressed = false;
			}
		}
		else if (const Ref<AssetManagerBase>& assets = AssetManager::GetActive(); assets && assets->GetMetadataVersion() != m_TitleAssetsVersion)
		{
			RefreshAssetTitles();
		}
		m_SelectionGiven = false;

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		const bool visible = ImGui::BeginChild("##AnimationGraphCanvas", size, ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
			| ImGuiWindowFlags_NoMove);
		ImGui::PopStyleVar();
		if (!visible)
		{
			ImGui::EndChild();
			return;
		}
		m_CanvasMin = ImGui::GetCursorScreenPos();
		const ImVec2 canvasSize = ImMax(ImGui::GetContentRegionAvail(), ImVec2(1.0f, 1.0f));
		m_CanvasMax = ImVec2(m_CanvasMin.x + canvasSize.x, m_CanvasMin.y + canvasSize.y);
		View& view = CurrentView();
		// A canvas that changes size (a panel docking in grows over its first frames, the person resizes it) fits a fitted view
		// again and keeps the middle of another where it was.
		const glm::vec2 viewSize(canvasSize.x, canvasSize.y);
		if (view.Placed && view.Size != viewSize)
		{
			if (view.Fitted)
				FitView(view, viewSize);
			else if (view.Size.x > 0.0f && view.Size.y > 0.0f)
				view.Offset -= (viewSize - view.Size) * 0.5f / GetScale();
		}
		view.Size = viewSize;
		if (!view.Placed)
			FitView(view, glm::vec2(canvasSize.x, canvasSize.y));
		if (m_RequestedView)
		{
			view.Zoom = m_RequestedView->second;
			view.Offset = m_RequestedView->first - glm::vec2(canvasSize.x, canvasSize.y) * 0.5f / GetScale();
			view.Placed = true;
			view.Fitted = false;
			m_RequestedView.reset();
		}
		if (!m_CenterOn.empty())
		{
			if (const auto node = m_NodeIndex.find(m_CenterOn); node != m_NodeIndex.end())
			{
				const glm::vec2 center = m_Nodes[node->second].Position + m_Nodes[node->second].Size * 0.5f;
				view.Offset = center - glm::vec2(canvasSize.x, canvasSize.y) * 0.5f / GetScale();
				view.Placed = true;
				view.Fitted = false;
			}
			m_CenterOn.clear();
		}

		// A press waits for its release, which only a frame that draws the canvas sees. A canvas that missed a frame (another
		// level was shown, as the double click that opens a state machine does, or the panel was hidden) drops what it had:
		// kept, the next frame it draws would start dragging what was pressed then to wherever the mouse is now (the node
		// that opened the level, to the breadcrumb that led back).
		const int frame = ImGui::GetFrameCount();
		if (frame > m_InputFrame + 1)
			CancelInteraction();
		m_InputFrame = frame;
		ImGui::InvisibleButton("##Canvas", canvasSize, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
		const bool hovered = ImGui::IsItemHovered();
		m_Focused = ImGui::IsWindowFocused();
		UI::ItemProbe::RecordRect("AnimationGraph.Canvas", m_CanvasMin, m_CanvasMax);
		const ImVec2 mouse = ImGui::GetIO().MousePos;

		if (hovered || m_Drag != DragMode::None)
			UpdateHover(mouse);
		else
		{
			m_HoveredNode = -1;
			m_HoveredPin = {};
			m_HoveredLink = -1;
		}
		HandleInput(data, registry, hovered, mouse);

		ImDrawList& drawList = *ImGui::GetWindowDrawList();
		drawList.PushClipRect(m_CanvasMin, m_CanvasMax, true);
		m_DrawnNodes = 0;
		m_DrawnLinks = 0;
		DrawGrid(drawList);
		ResolveDebug();
		DrawLinks(drawList);
		DrawNodes(drawList);
		DrawDragPreview(drawList, data, registry, mouse);
		DrawEmptyHint(drawList);
		drawList.PopClipRect();

		DrawContextMenu(registry);
		ImGui::EndChild();

		if (m_Pending)
		{
			PendingEdit pending = std::move(*m_Pending);
			m_Pending.reset();
			const std::optional<nlohmann::json> result = edit ? edit(pending.Action, pending.Parameters) : std::nullopt;
			if (result && pending.SelectResult && result->contains("id") && (*result)["id"].is_string())
				m_Selection = { (*result)["id"].get<std::string>() };
			else if (result && pending.SelectResult && result->contains("ids") && (*result)["ids"].is_object())
			{
				// A paste selects what it made.
				m_Selection.clear();
				for (const auto& entry : (*result)["ids"].items())
				{
					if (entry.value().is_string())
						m_Selection.push_back(entry.value().get<std::string>());
				}
			}
			else if (result && pending.Action == "removeNodes")
				m_Selection.clear();
			else if (result && pending.Action == "layout")
				ResetView();
			// The next frame draws the edited document (or, refused, the one the edit was asked of).
			m_LayoutVersion = ~version;
		}
	}

}
