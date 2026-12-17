// Derived from Esoterica (MIT, c99a946): Code/EngineTools/NodeGraph/NodeGraph_View.cpp (state machine graphs); debug
// mode: Code/EngineTools/Animation/ToolsGraph/Nodes/Animation_ToolsGraphNode_State.cpp
#include "UI/AnimationStateMachineCanvas.h"

#include "Editor/AnimationDebugger.h"
#include "Editor/AnimationGraphEdit.h"
#include "Editor/EditorKeymapActions.h"
#include "UI/ItemProbe.h"
#include "UI/KeymapInput.h"
#include "UI/Theme.h"

#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Core/Profiling.h>

#include <imgui_internal.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <limits>
#include <span>

namespace Strata
{

	namespace
	{

		// Canvas units, as the flow canvas measures them (AnimationGraphCanvas::c_UnitsPerText to a line of text).
		constexpr float c_StateHeight = AnimationGraphEdit::c_StateHeight;
		constexpr float c_StatePadding = AnimationGraphEdit::c_StatePadding;
		constexpr float c_MinStateWidth = AnimationGraphEdit::c_MinStateWidth;
		constexpr float c_EntryStripWidth = AnimationGraphEdit::c_EntryStripWidth;
		constexpr float c_AnyStateGap = 80.0f;     // Between the "Any state" box and the states below it
		constexpr float c_AnyStateInset = 20.0f;   // How far left of its target a transition from any state comes down
		constexpr float c_RouteInset = 16.0f;      // How far beside its states a routed transition runs (right of them)
		constexpr float c_RouteLeftInset = 40.0f;  // Left of them: beyond the lines transitions from any state come down
		constexpr float c_RouteSpread = 6.0f;      // Between the lanes of routed transitions, so that they do not run as one
		constexpr float c_ArrowWidth = 3.0f;       // Esoterica's s_transitionArrowWidth
		constexpr float c_ArrowHeadLength = 10.0f;
		constexpr float c_TransitionOffset = 8.0f; // Esoterica's s_transitionArrowOffset
		constexpr float c_HitDistance = 5.0f;      // Esoterica's s_connectionSelectionExtraRadius (screen pixels at 100%)
		constexpr float c_Rounding = 4.0f;
		constexpr float c_DragThreshold = 3.0f;    // Screen pixels at 100%

		bool Overlaps(const ImVec2& minA, const ImVec2& maxA, const ImVec2& minB, const ImVec2& maxB)
		{
			return minA.x <= maxB.x && maxA.x >= minB.x && minA.y <= maxB.y && maxA.y >= minB.y;
		}

		// The point of a rectangle's border nearest to `point` (ImGuiX::GetClosestPointOnRectBorder).
		glm::vec2 GetClosestPointOnBorder(const glm::vec2& min, const glm::vec2& max, const glm::vec2& point)
		{
			const glm::vec2 clamped = glm::clamp(point, min, max);
			if (clamped != point)
				return clamped;
			// Inside: out to the nearest edge.
			const float left = point.x - min.x;
			const float right = max.x - point.x;
			const float top = point.y - min.y;
			const float bottom = max.y - point.y;
			const float nearest = std::min({ left, right, top, bottom });
			if (nearest == left)
				return glm::vec2(min.x, point.y);
			if (nearest == right)
				return glm::vec2(max.x, point.y);
			if (nearest == top)
				return glm::vec2(point.x, min.y);
			return glm::vec2(point.x, max.y);
		}

		float DistanceToSegment(const glm::vec2& point, const glm::vec2& start, const glm::vec2& end)
		{
			const glm::vec2 segment = end - start;
			const float lengthSquared = glm::dot(segment, segment);
			const float t = lengthSquared > 0.0f ? std::clamp(glm::dot(point - start, segment) / lengthSquared, 0.0f, 1.0f) : 0.0f;
			return glm::length(point - (start + segment * t));
		}

		float DistanceToPath(const glm::vec2& point, std::span<const glm::vec2> path)
		{
			float distance = std::numeric_limits<float>::max();
			for (size_t index = 1; index < path.size(); index++)
				distance = std::min(distance, DistanceToSegment(point, path[index - 1], path[index]));
			return distance;
		}

		// Whether the segment passes through the inside of the box (Liang-Barsky clipping); running along a border does not.
		bool SegmentCrossesBox(const glm::vec2& start, const glm::vec2& end, const glm::vec2& min, const glm::vec2& max)
		{
			const glm::vec2 delta = end - start;
			float enter = 0.0f;
			float leave = 1.0f;
			for (glm::length_t axis = 0; axis < 2; axis++)
			{
				if (std::abs(delta[axis]) < 1e-6f)
				{
					if (start[axis] <= min[axis] || start[axis] >= max[axis])
						return false;
					continue;
				}
				float atMin = (min[axis] - start[axis]) / delta[axis];
				float atMax = (max[axis] - start[axis]) / delta[axis];
				if (atMin > atMax)
					std::swap(atMin, atMax);
				enter = std::max(enter, atMin);
				leave = std::min(leave, atMax);
				if (enter >= leave)
					return false;
			}
			return true;
		}

		// The point halfway along a route.
		glm::vec2 GetPathMiddle(std::span<const glm::vec2> path)
		{
			float length = 0.0f;
			for (size_t index = 1; index < path.size(); index++)
				length += glm::length(path[index] - path[index - 1]);
			float left = length * 0.5f;
			for (size_t index = 1; index < path.size(); index++)
			{
				const float segment = glm::length(path[index] - path[index - 1]);
				if (segment > 0.0f && left <= segment)
					return path[index - 1] + (path[index] - path[index - 1]) * (left / segment);
				left -= segment;
			}
			return path.empty() ? glm::vec2(0.0f) : path.back();
		}

		// Esoterica's ImGuiX::DrawArrow: a line with a filled head at its end.
		void DrawArrow(ImDrawList& drawList, const ImVec2& from, const ImVec2& to, ImU32 color, float width, float headLength)
		{
			const glm::vec2 start(from.x, from.y);
			const glm::vec2 end(to.x, to.y);
			const float length = glm::length(end - start);
			if (length <= 0.0f)
				return;
			const glm::vec2 direction = (end - start) / length;
			const glm::vec2 side(-direction.y, direction.x);
			const float head = std::min(headLength, length);
			const glm::vec2 base = end - direction * head;
			drawList.AddLine(from, ImVec2(base.x, base.y), color, width);
			const glm::vec2 left = base + side * head * 0.5f;
			const glm::vec2 right = base - side * head * 0.5f;
			drawList.AddTriangleFilled(to, ImVec2(left.x, left.y), ImVec2(right.x, right.y), color);
		}

	}

	float AnimationStateMachineCanvas::GetZoom() const
	{
		const View* view = FindCurrentView();
		return view ? view->Zoom : 1.0f;
	}

	glm::vec2 AnimationStateMachineCanvas::GetViewOffset() const
	{
		const View* view = FindCurrentView();
		return view ? view->Offset : glm::vec2(0.0f);
	}

	AnimationStateMachineCanvas::View& AnimationStateMachineCanvas::CurrentView()
	{
		return m_Views[m_MachineNode];
	}

	const AnimationStateMachineCanvas::View* AnimationStateMachineCanvas::FindCurrentView() const
	{
		const auto view = m_Views.find(m_MachineNode);
		return view != m_Views.end() ? &view->second : nullptr;
	}

	float AnimationStateMachineCanvas::GetScale() const
	{
		return m_Unit * GetZoom();
	}

	ImVec2 AnimationStateMachineCanvas::CanvasToScreen(const glm::vec2& position) const
	{
		const glm::vec2 screen = (position - GetViewOffset()) * GetScale();
		return ImVec2(m_CanvasMin.x + screen.x, m_CanvasMin.y + screen.y);
	}

	glm::vec2 AnimationStateMachineCanvas::ScreenToCanvas(const ImVec2& position) const
	{
		return glm::vec2(position.x - m_CanvasMin.x, position.y - m_CanvasMin.y) / GetScale() + GetViewOffset();
	}

	glm::vec2 AnimationStateMachineCanvas::GetStatePosition(size_t state) const
	{
		const bool dragged = state < m_Dragged.size() && m_Dragged[state];
		return m_States[state].Position + (dragged ? m_DragOffset : glm::vec2(0.0f));
	}

	std::optional<ImVec2> AnimationStateMachineCanvas::FindState(std::string_view id) const
	{
		const auto state = m_StateIndex.find(std::string(id));
		if (state == m_StateIndex.end())
			return std::nullopt;
		return CanvasToScreen(GetStatePosition(state->second) + m_States[state->second].Size * 0.5f);
	}

	std::optional<ImVec2> AnimationStateMachineCanvas::FindTransition(std::string_view id) const
	{
		for (const TransitionLayout& transition : m_Transitions)
		{
			if (transition.Id != id)
				continue;
			std::array<glm::vec2, c_MaxPathPoints> path;
			const size_t count = GetPath(transition, path);
			return CanvasToScreen(GetPathMiddle(std::span<const glm::vec2>(path.data(), count)));
		}
		return std::nullopt;
	}

	bool AnimationStateMachineCanvas::IsSelected(std::string_view id) const
	{
		return std::find(m_Selection.begin(), m_Selection.end(), id) != m_Selection.end();
	}

	void AnimationStateMachineCanvas::RebuildLayout(const AnimationGraphData& data, uint32_t machine)
	{
		ST_PROFILE_FUNCTION();
		m_States.clear();
		m_StateIndex.clear();
		m_Transitions.clear();
		m_Dragged.clear();
		m_Routes.clear();
		const float textToUnits = AnimationGraphCanvas::c_UnitsPerText / std::max(1.0f, ImGui::GetFontSize());
		auto measure = [textToUnits](const std::string& text) { return ImGui::CalcTextSize(text.c_str()).x * textToUnits; };

		glm::vec2 minimum(std::numeric_limits<float>::max());
		if (machine < data.StateMachines.size())
		{
			const AnimationStateMachine& states = data.StateMachines[machine];
			for (const AnimationGraphState& state : states.States)
			{
				StateLayout layout;
				layout.Id = state.Id;
				layout.Name = state.Name;
				layout.Position = state.Position;
				layout.Entry = state.Id == states.EntryState;
				layout.DebugProbe = fmt::format("AnimationGraph.Debug.State.{}", state.Id);
				layout.Size = glm::vec2(std::max(c_MinStateWidth, measure(state.Name) + c_StatePadding * 2.0f + c_EntryStripWidth), c_StateHeight);
				minimum = glm::min(minimum, layout.Position);
				m_StateIndex.emplace(layout.Id, m_States.size());
				m_States.push_back(std::move(layout));
			}
		}
		// Esoterica gathers global transitions in a node of their own: here a box above the states, the source of the
		// transitions from any state.
		StateLayout any;
		any.Id = std::string(c_AnyState);
		any.Name = "Any state";
		any.IsAnyState = true;
		any.Size = glm::vec2(std::max(c_MinStateWidth, measure(any.Name) + c_StatePadding * 2.0f), c_StateHeight);
		any.Position = m_States.empty() ? glm::vec2(0.0f, -c_StateHeight - c_AnyStateGap) : glm::vec2(minimum.x, minimum.y - c_StateHeight - c_AnyStateGap);
		const uint32_t anyIndex = static_cast<uint32_t>(m_States.size());
		m_StateIndex.emplace(any.Id, m_States.size());
		m_States.push_back(std::move(any));

		if (machine < data.StateMachines.size())
		{
			for (const AnimationGraphTransition& transition : data.StateMachines[machine].Transitions)
			{
				const auto to = m_StateIndex.find(transition.To);
				const auto from = transition.From.empty() ? m_StateIndex.end() : m_StateIndex.find(transition.From);
				if (to == m_StateIndex.end() || (!transition.From.empty() && from == m_StateIndex.end()))
					continue;
				m_Transitions.push_back({ transition.Id, transition.From.empty() ? anyIndex : static_cast<uint32_t>(from->second), static_cast<uint32_t>(to->second),
					fmt::format("AnimationGraph.Debug.Transition.{}", transition.Id) });
			}
		}
		m_Dragged.assign(m_States.size(), false);

		// What is gone leaves the selection (ids are unique in a document).
		std::erase_if(m_Selection, [this](const std::string& id)
		{
			if (id == c_AnyState)
				return true;
			return !m_StateIndex.contains(id)
				&& std::none_of(m_Transitions.begin(), m_Transitions.end(), [&id](const TransitionLayout& transition) { return transition.Id == id; });
		});
	}

	void AnimationStateMachineCanvas::ResetView()
	{
		CurrentView().Placed = false;
	}

	void AnimationStateMachineCanvas::FitView(View& view, const glm::vec2& canvasSize) const
	{
		view.Placed = true;
		view.Fitted = true;
		glm::vec2 minimum(std::numeric_limits<float>::max());
		glm::vec2 maximum(std::numeric_limits<float>::lowest());
		for (const StateLayout& state : m_States)
		{
			minimum = glm::min(minimum, state.Position);
			maximum = glm::max(maximum, state.Position + state.Size);
		}
		// Routes around the states (lanes below and beside them) are part of what is shown.
		for (const TransitionLayout& transition : m_Transitions)
		{
			std::array<glm::vec2, c_MaxPathPoints> path;
			const size_t count = GetPath(transition, path);
			for (size_t corner = 0; corner < count; corner++)
			{
				minimum = glm::min(minimum, path[corner]);
				maximum = glm::max(maximum, path[corner]);
			}
		}
		if (m_States.empty())
			minimum = maximum = glm::vec2(0.0f);
		AnimationGraphCanvas::FitBox(minimum, maximum, canvasSize, m_Unit, view.Offset, view.Zoom);
	}

	void AnimationStateMachineCanvas::GetArrow(const TransitionLayout& transition, glm::vec2& outStart, glm::vec2& outEnd) const
	{
		// Esoterica's GetConnectionPointsBetweenStateMachineNodes: the borders' points nearest the middle between the boxes,
		// then the arrow moved to its left so that a transition back runs beside it, its ends kept on the borders (an arrow
		// between corners, of states in other rows and columns, would otherwise end beside its target).
		const glm::vec2 fromMin = GetStatePosition(transition.From);
		const glm::vec2 fromMax = fromMin + m_States[transition.From].Size;
		const glm::vec2 toMin = GetStatePosition(transition.To);
		const glm::vec2 toMax = toMin + m_States[transition.To].Size;
		const glm::vec2 middle = ((fromMin + fromMax) * 0.5f + (toMin + toMax) * 0.5f) * 0.5f;
		outStart = GetClosestPointOnBorder(fromMin, fromMax, middle);
		outEnd = GetClosestPointOnBorder(toMin, toMax, middle);
		const glm::vec2 direction = outEnd - outStart;
		const float length = glm::length(direction);
		if (length <= 0.0f)
			return;
		const glm::vec2 offset = glm::vec2(direction.y, -direction.x) / length * c_TransitionOffset;
		outStart = GetClosestPointOnBorder(fromMin, fromMax, outStart + offset);
		outEnd = GetClosestPointOnBorder(toMin, toMax, outEnd + offset);
	}

	std::vector<ImVec2> AnimationStateMachineCanvas::FindTransitionPath(std::string_view id) const
	{
		std::vector<ImVec2> points;
		for (const TransitionLayout& transition : m_Transitions)
		{
			if (transition.Id != id)
				continue;
			std::array<glm::vec2, c_MaxPathPoints> path;
			const size_t count = GetPath(transition, path);
			for (size_t corner = 0; corner < count; corner++)
				points.push_back(CanvasToScreen(path[corner]));
			break;
		}
		return points;
	}

	std::optional<std::pair<ImVec2, ImVec2>> AnimationStateMachineCanvas::FindStateBox(std::string_view id) const
	{
		const auto state = m_StateIndex.find(std::string(id));
		if (state == m_StateIndex.end())
			return std::nullopt;
		const glm::vec2 min = GetStatePosition(state->second);
		return std::make_pair(CanvasToScreen(min), CanvasToScreen(min + m_States[state->second].Size));
	}

	size_t AnimationStateMachineCanvas::GetPath(const TransitionLayout& transition, std::array<glm::vec2, c_MaxPathPoints>& outPoints) const
	{
		bool stale = m_Routes.size() != m_Transitions.size() || m_RoutedPositions.size() != m_States.size();
		for (size_t state = 0; state < m_States.size() && !stale; state++)
			stale = GetStatePosition(state) != m_RoutedPositions[state];
		if (stale)
		{
			ST_PROFILE_SCOPE("AnimationStateMachineCanvas::RouteTransitions");
			m_RoutedPositions.resize(m_States.size());
			for (size_t state = 0; state < m_States.size(); state++)
				m_RoutedPositions[state] = GetStatePosition(state);
			m_Routes.resize(m_Transitions.size());
			for (size_t index = 0; index < m_Transitions.size(); index++)
				m_Routes[index].Count = ComputePath(m_Transitions[index], m_Routes[index].Points);
		}
		const size_t index = static_cast<size_t>(&transition - m_Transitions.data());
		outPoints = m_Routes[index].Points;
		return m_Routes[index].Count;
	}

	bool AnimationStateMachineCanvas::CrossesOtherState(const std::array<glm::vec2, c_MaxPathPoints>& points, size_t count, uint32_t from, uint32_t to) const
	{
		for (size_t state = 0; state < m_States.size(); state++)
		{
			if (state == from || state == to)
				continue;
			// A unit inside the border: a route may run along it, not through.
			const glm::vec2 min = GetStatePosition(state) + glm::vec2(1.0f);
			const glm::vec2 max = GetStatePosition(state) + m_States[state].Size - glm::vec2(1.0f);
			for (size_t corner = 1; corner < count; corner++)
			{
				if (SegmentCrossesBox(points[corner - 1], points[corner], min, max))
					return true;
			}
		}
		return false;
	}

	size_t AnimationStateMachineCanvas::RouteAround(const TransitionLayout& transition, size_t ordinal, std::array<glm::vec2, c_MaxPathPoints>& outPoints) const
	{
		const glm::vec2 fromMin = GetStatePosition(transition.From);
		const glm::vec2 fromMax = fromMin + m_States[transition.From].Size;
		const glm::vec2 toMin = GetStatePosition(transition.To);
		const glm::vec2 toMax = toMin + m_States[transition.To].Size;
		const float fromMiddle = (fromMin.y + fromMax.y) * 0.5f;
		const float toMiddle = (toMin.y + toMax.y) * 0.5f;
		// Routed transitions take lanes a little apart, so that two never run along one line.
		const float spread = static_cast<float>(ordinal % 4) * c_RouteSpread;

		// Beside both states: out of one side of the source, along a lane right (else left) of both, into the same side of the
		// target (states of one column, such as a hit leading back to the state above it).
		for (const bool right : { true, false })
		{
			const float lane = right ? std::max(fromMax.x, toMax.x) + c_RouteInset + spread : std::min(fromMin.x, toMin.x) - c_RouteLeftInset - spread;
			outPoints[0] = glm::vec2(right ? fromMax.x : fromMin.x, fromMiddle);
			outPoints[1] = glm::vec2(lane, fromMiddle);
			outPoints[2] = glm::vec2(lane, toMiddle);
			outPoints[3] = glm::vec2(right ? toMax.x : toMin.x, toMiddle);
			if (!CrossesOtherState(outPoints, 4, transition.From, transition.To))
				return 4;
		}

		// Under every state: out of the source's side, along a lane below the lowest state, and up beside the target into its
		// side (a transition back to the first column across the states between).
		float bottom = std::numeric_limits<float>::lowest();
		for (size_t state = 0; state < m_States.size(); state++)
		{
			if (!m_States[state].IsAnyState)
				bottom = std::max(bottom, GetStatePosition(state).y + m_States[state].Size.y);
		}
		const float lane = bottom + c_AnyStateGap * 0.5f + spread;
		for (const bool exitRight : { true, false })
		{
			for (const bool enterRight : { false, true })
			{
				const float exitX = exitRight ? fromMax.x + c_RouteInset + spread : fromMin.x - c_RouteLeftInset - spread;
				const float enterX = enterRight ? toMax.x + c_RouteInset + spread : toMin.x - c_RouteLeftInset - spread;
				outPoints[0] = glm::vec2(exitRight ? fromMax.x : fromMin.x, fromMiddle);
				outPoints[1] = glm::vec2(exitX, fromMiddle);
				outPoints[2] = glm::vec2(exitX, lane);
				outPoints[3] = glm::vec2(enterX, lane);
				outPoints[4] = glm::vec2(enterX, toMiddle);
				outPoints[5] = glm::vec2(enterRight ? toMax.x : toMin.x, toMiddle);
				if (!CrossesOtherState(outPoints, 6, transition.From, transition.To))
					return 6;
			}
		}
		return 0;
	}

	size_t AnimationStateMachineCanvas::ComputePath(const TransitionLayout& transition, std::array<glm::vec2, c_MaxPathPoints>& outPoints) const
	{
		if (!m_States[transition.From].IsAnyState)
		{
			GetArrow(transition, outPoints[0], outPoints[1]);
			if (!CrossesOtherState(outPoints, 2, transition.From, transition.To))
				return 2;
			const size_t ordinal = static_cast<size_t>(&transition - m_Transitions.data());
			if (const size_t routed = RouteAround(transition, ordinal, outPoints))
				return routed;
			// Nothing is clear (states packed around both): the arrow, as before.
			GetArrow(transition, outPoints[0], outPoints[1]);
			return 2;
		}
		// The "Any state" box sits above every state (RebuildLayout): its transitions leave its bottom for a lane between it and
		// the states, as wires go around nodes, instead of cutting across the states between it and their targets.
		const glm::vec2 anyMin = GetStatePosition(transition.From);
		const glm::vec2 anyMax = anyMin + m_States[transition.From].Size;
		const glm::vec2 toMin = GetStatePosition(transition.To);
		const glm::vec2 toMax = toMin + m_States[transition.To].Size;
		const float lane = anyMax.y + c_AnyStateGap * 0.5f;
		const float start = (anyMin.x + anyMax.x) * 0.5f;
		outPoints[0] = glm::vec2(start, anyMax.y);
		outPoints[1] = glm::vec2(start, lane);
		const float middle = (toMin.x + toMax.x) * 0.5f;
		bool blocked = false;
		for (size_t index = 0; index < m_States.size() && !blocked; index++)
		{
			if (index == transition.To || m_States[index].IsAnyState)
				continue;
			const glm::vec2 min = GetStatePosition(index);
			const glm::vec2 max = min + m_States[index].Size;
			blocked = middle >= min.x && middle <= max.x && max.y > lane && min.y < toMin.y;
		}
		if (!blocked)
		{
			outPoints[2] = glm::vec2(middle, lane);
			outPoints[3] = glm::vec2(middle, toMin.y);
			return 4;
		}
		const float side = toMin.x - c_AnyStateInset;
		const float height = (toMin.y + toMax.y) * 0.5f;
		outPoints[2] = glm::vec2(side, lane);
		outPoints[3] = glm::vec2(side, height);
		outPoints[4] = glm::vec2(toMin.x, height);
		return 5;
	}

	void AnimationStateMachineCanvas::Tidy()
	{
		if (!m_MachineNode.empty())
			Request("layout", { { "machine", m_MachineNode } });
	}

	void AnimationStateMachineCanvas::UpdateHover(const ImVec2& mouse)
	{
		m_HoveredState = -1;
		m_HoveredTransition = -1;
		for (size_t index = m_States.size(); index-- > 0;)
		{
			const ImVec2 min = CanvasToScreen(GetStatePosition(index));
			const ImVec2 max = CanvasToScreen(GetStatePosition(index) + m_States[index].Size);
			if (mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y && mouse.y <= max.y)
			{
				m_HoveredState = static_cast<int32_t>(index);
				return;
			}
		}
		const glm::vec2 point(mouse.x, mouse.y);
		const float reach = c_HitDistance * std::max(1.0f, m_Unit);
		for (size_t index = 0; index < m_Transitions.size(); index++)
		{
			std::array<glm::vec2, c_MaxPathPoints> path;
			const size_t count = GetPath(m_Transitions[index], path);
			for (size_t corner = 0; corner < count; corner++)
			{
				const ImVec2 screen = CanvasToScreen(path[corner]);
				path[corner] = glm::vec2(screen.x, screen.y);
			}
			if (DistanceToPath(point, std::span<const glm::vec2>(path.data(), count)) <= reach)
			{
				m_HoveredTransition = static_cast<int32_t>(index);
				return;
			}
		}
	}

	void AnimationStateMachineCanvas::Request(std::string action, nlohmann::json parameters, bool selectResult)
	{
		if (!m_Pending)
			m_Pending = PendingEdit { std::move(action), std::move(parameters), selectResult };
	}

	void AnimationStateMachineCanvas::DeleteSelection()
	{
		nlohmann::json ids = nlohmann::json::array();
		for (const std::string& id : m_Selection)
		{
			if (id != c_AnyState)
				ids.push_back(id);
		}
		if (!ids.empty())
			Request("removeNodes", { { "nodes", std::move(ids) } });
	}

	void AnimationStateMachineCanvas::CancelInteraction()
	{
		m_Drag = DragMode::None;
		m_LeftPressed = false;
		m_OtherPressed = false;
		m_PressedWithAlt = false;
		m_PressedState = -1;
		m_PressedTransition = -1;
		m_Dragged.assign(m_States.size(), false);
		m_DragOffset = glm::vec2(0.0f);
	}

	void AnimationStateMachineCanvas::HandleInput(const AnimationGraphData& data, bool hovered, const ImVec2& mouse)
	{
		const ImGuiIO& io = ImGui::GetIO();
		View& view = CurrentView();

		if (hovered && io.MouseWheel != 0.0f && m_Drag == DragMode::None)
		{
			const glm::vec2 anchor = ScreenToCanvas(mouse);
			view.Zoom = std::clamp(view.Zoom + io.MouseWheel * AnimationGraphCanvas::c_ZoomStep, AnimationGraphCanvas::c_MinZoom, AnimationGraphCanvas::c_MaxZoom);
			view.Offset = anchor - glm::vec2(mouse.x - m_CanvasMin.x, mouse.y - m_CanvasMin.y) / GetScale();
			view.Fitted = false;
		}

		if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			m_LeftPressed = true;
			m_PressedWithAlt = io.KeyAlt;
			m_PressPosition = mouse;
			m_PressedState = m_HoveredState;
			m_PressedTransition = m_HoveredTransition;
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
					m_MenuState = m_HoveredState >= 0 && !m_States[static_cast<size_t>(m_HoveredState)].IsAnyState ? m_States[static_cast<size_t>(m_HoveredState)].Id
						: std::string();
					m_MenuTransition = m_MenuState.empty() && m_HoveredTransition >= 0 ? m_Transitions[static_cast<size_t>(m_HoveredTransition)].Id : std::string();
					m_MenuPosition = ScreenToCanvas(mouse);
					const std::string clicked = !m_MenuState.empty() ? m_MenuState : m_MenuTransition;
					if (!clicked.empty() && !IsSelected(clicked))
						m_Selection = { clicked };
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
				const bool fromAny = m_PressedState >= 0 && m_States[static_cast<size_t>(m_PressedState)].IsAnyState;
				if (m_PressedState >= 0 && (fromAny || m_PressedWithAlt))
				{
					// Esoterica draws a transition with Alt and a drag from a state.
					m_Drag = DragMode::Transition;
				}
				else if (m_PressedState >= 0)
				{
					m_Drag = DragMode::States;
					const std::string& pressed = m_States[static_cast<size_t>(m_PressedState)].Id;
					if (!IsSelected(pressed))
						m_Selection = { pressed };
					m_Dragged.assign(m_States.size(), false);
					for (const std::string& id : m_Selection)
					{
						if (const auto state = m_StateIndex.find(id); state != m_StateIndex.end() && !m_States[state->second].IsAnyState)
							m_Dragged[state->second] = true;
					}
				}
				else if (m_PressedTransition < 0)
				{
					m_Drag = DragMode::Box;
				}
			}
			if (m_Drag == DragMode::States)
				m_DragOffset = moved / GetScale();

			if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
			{
				const bool toggle = io.KeyCtrl || io.KeyShift;
				switch (m_Drag)
				{
					case DragMode::None:
					{
						std::string id;
						if (m_PressedState >= 0 && !m_States[static_cast<size_t>(m_PressedState)].IsAnyState)
							id = m_States[static_cast<size_t>(m_PressedState)].Id;
						else if (m_PressedState < 0 && m_PressedTransition >= 0)
							id = m_Transitions[static_cast<size_t>(m_PressedTransition)].Id;
						if (id.empty())
						{
							if (!toggle)
								m_Selection.clear();
							break;
						}
						const auto selected = std::find(m_Selection.begin(), m_Selection.end(), id);
						if (!toggle)
							m_Selection = { id };
						else if (selected != m_Selection.end())
							m_Selection.erase(selected);
						else
							m_Selection.push_back(id);
						break;
					}
					case DragMode::States:
					{
						if (m_DragOffset != glm::vec2(0.0f))
						{
							nlohmann::json positions = nlohmann::json::object();
							for (size_t index = 0; index < m_States.size(); index++)
							{
								if (!m_Dragged[index])
									continue;
								const glm::vec2 position = glm::round(m_States[index].Position + m_DragOffset);
								positions[m_States[index].Id] = { position.x, position.y };
								// The preview stays until the edited document is drawn.
								m_States[index].Position = position;
							}
							if (!positions.empty())
								Request("moveNodes", { { "positions", std::move(positions) } });
						}
						break;
					}
					case DragMode::Transition:
					{
						const StateLayout& from = m_States[static_cast<size_t>(m_PressedState)];
						if (m_HoveredState >= 0 && !m_States[static_cast<size_t>(m_HoveredState)].IsAnyState)
						{
							const std::string fromId = from.IsAnyState ? std::string() : from.Id;
							const std::string& to = m_States[static_cast<size_t>(m_HoveredState)].Id;
							if (!AnimationGraphEdit::CheckTransition(data, m_LayoutMachine, fromId, to))
							{
								nlohmann::json parameters = { { "machine", m_MachineNode }, { "to", to } };
								if (fromId.empty())
									parameters["anyState"] = true;
								else
									parameters["from"] = fromId;
								Request("addTransition", std::move(parameters), true);
							}
						}
						break;
					}
					case DragMode::Box:
					{
						const ImVec2 boxMin = ImMin(m_PressPosition, mouse);
						const ImVec2 boxMax = ImMax(m_PressPosition, mouse);
						if (!toggle)
							m_Selection.clear();
						for (size_t index = 0; index < m_States.size(); index++)
						{
							const ImVec2 min = CanvasToScreen(GetStatePosition(index));
							const ImVec2 max = CanvasToScreen(GetStatePosition(index) + m_States[index].Size);
							if (!m_States[index].IsAnyState && Overlaps(min, max, boxMin, boxMax) && !IsSelected(m_States[index].Id))
								m_Selection.push_back(m_States[index].Id);
						}
						break;
					}
					case DragMode::View:
						break;
				}
				m_LeftPressed = false;
				m_PressedState = -1;
				m_PressedTransition = -1;
				m_Dragged.assign(m_States.size(), false);
				m_DragOffset = glm::vec2(0.0f);
				if (m_Drag != DragMode::View)
					m_Drag = DragMode::None;
			}
		}

		// A double-click opens the graph of a state or transition (Esoterica's child graphs).
		if (hovered && m_Drag == DragMode::None && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
		{
			if (m_HoveredState >= 0 && !m_States[static_cast<size_t>(m_HoveredState)].IsAnyState)
				m_OpenRequest = m_States[static_cast<size_t>(m_HoveredState)].Id;
			else if (m_HoveredState < 0 && m_HoveredTransition >= 0)
				m_OpenRequest = m_Transitions[static_cast<size_t>(m_HoveredTransition)].Id;
		}

		if (m_Focused && m_Drag == DragMode::None && !io.WantTextInput && KeymapInput::IsPressed(KeymapActions::c_GraphDelete))
			DeleteSelection();
		// Frame all (Esoterica's and the Scene view's F).
		if (m_Focused && m_Drag == DragMode::None && !io.WantTextInput && KeymapInput::IsPressed(KeymapActions::c_GraphFrameAll))
			ResetView();
	}

	void AnimationStateMachineCanvas::DrawTransitions(ImDrawList& drawList)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const bool debugging = m_Debug && m_Debug->IsShown();
		const float scale = GetScale();
		const float width = std::max(1.0f, c_ArrowWidth * scale);
		const float head = std::max(4.0f, c_ArrowHeadLength * scale);
		for (size_t index = 0; index < m_Transitions.size(); index++)
		{
			const TransitionLayout& transition = m_Transitions[index];
			std::array<glm::vec2, c_MaxPathPoints> path;
			const size_t count = GetPath(transition, path);
			std::array<ImVec2, c_MaxPathPoints> points;
			ImVec2 boundsMin(FLT_MAX, FLT_MAX);
			ImVec2 boundsMax(-FLT_MAX, -FLT_MAX);
			for (size_t corner = 0; corner < count; corner++)
			{
				points[corner] = CanvasToScreen(path[corner]);
				boundsMin = ImMin(boundsMin, points[corner]);
				boundsMax = ImMax(boundsMax, points[corner]);
			}
			const ImVec2 from = points[count - 2];
			const ImVec2 to = points[count - 1];
			if (!Overlaps(boundsMin, boundsMax, m_CanvasMin, m_CanvasMax))
				continue;
			m_DrawnTransitions++;
			const bool selected = IsSelected(transition.Id);
			const bool hovered = static_cast<int32_t>(index) == m_HoveredTransition && m_HoveredState < 0;
			// Esoterica's connection colors: hovered, selected, else the plain one; global transitions in the secondary text color.
			ImVec4 color = hovered ? colors.AccentHover : selected ? colors.Accent : m_States[transition.From].IsAnyState ? colors.TextDisabled : colors.TextSecondary;
			const std::optional<AnimationGraphDebugView::TransitionInfo> debug = debugging ? m_Debug->FindTransition(m_MachineNode, transition.Id) : std::nullopt;
			if (debug && !hovered && !selected)
				color = colors.Success;
			const bool wide = selected || debug.has_value();
			for (size_t corner = 1; corner + 1 < count; corner++)
				drawList.AddLine(points[corner - 1], points[corner], UI::ToColorU32(color), wide ? width * 1.5f : width);
			DrawArrow(drawList, from, to, UI::ToColorU32(color), wide ? width * 1.5f : width, wide ? head * 1.5f : head);
			if (!debugging)
				continue;
			std::array<char, 32> text {};
			std::array<char, 16> labelText {};
			std::string_view probe = "idle";
			if (debug)
			{
				const auto result = fmt::format_to_n(text.data(), text.size() - 1, "progress {:.2f}", debug->Progress);
				probe = std::string_view(text.data(), std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1));
				// The progress at the arrow's middle, on a plate.
				const glm::vec2 halfway = GetPathMiddle(std::span<const glm::vec2>(path.data(), count));
				const ImVec2 middle = CanvasToScreen(halfway);
				const auto labelResult = fmt::format_to_n(labelText.data(), labelText.size() - 1, "{:.2f}", debug->Progress);
				const std::string_view label(labelText.data(), std::min<size_t>(static_cast<size_t>(labelResult.size), labelText.size() - 1));
				ImFont* font = ImGui::GetFont();
				const float fontSize = ImGui::GetFontSize() * GetZoom();
				if (fontSize >= 5.0f)
				{
					const ImVec2 size = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.data(), label.data() + label.size());
					const ImVec2 plateMin(middle.x - size.x * 0.5f - 3.0f * scale, middle.y - size.y * 0.5f - scale);
					const ImVec2 plateMax(middle.x + size.x * 0.5f + 3.0f * scale, middle.y + size.y * 0.5f + scale);
					drawList.AddRectFilled(plateMin, plateMax, UI::ToColorU32(colors.Chrome, 0.85f), 3.0f * scale);
					drawList.AddText(font, fontSize, ImVec2(plateMin.x + 3.0f * scale, plateMin.y + scale), UI::ToColorU32(colors.Success), label.data(),
						label.data() + label.size());
				}
			}
			UI::ItemProbe::RecordRect(transition.DebugProbe, boundsMin, boundsMax, true, debug ? UI::ToColorU32(colors.Success) : 0, probe);
		}
	}

	void AnimationStateMachineCanvas::DrawStates(ImDrawList& drawList)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float scale = GetScale();
		const float zoom = GetZoom();
		ImFont* font = ImGui::GetFont();
		const float fontSize = ImGui::GetFontSize() * zoom;
		const bool drawText = fontSize >= 5.0f;
		const float rounding = c_Rounding * scale;
		const bool debugging = m_Debug && m_Debug->IsShown();
		for (size_t index = 0; index < m_States.size(); index++)
		{
			const StateLayout& state = m_States[index];
			const glm::vec2 position = GetStatePosition(index);
			const ImVec2 min = CanvasToScreen(position);
			const ImVec2 max = CanvasToScreen(position + state.Size);
			if (!Overlaps(min, max, m_CanvasMin, m_CanvasMax))
				continue;
			if (!state.IsAnyState)
				m_DrawnStates++;
			const bool selected = IsSelected(state.Id);
			const bool hovered = static_cast<int32_t>(index) == m_HoveredState;
			drawList.AddRectFilled(min, max, UI::ToColorU32(state.IsAnyState ? colors.Panel : colors.Raised), rounding);
			float textLeft = min.x + c_StatePadding * scale;
			if (state.Entry)
			{
				// Esoterica marks the default entry state: a strip in the accent at the box's left edge.
				drawList.AddRectFilled(min, ImVec2(min.x + c_EntryStripWidth * scale, max.y), UI::ToColorU32(colors.Accent), rounding, ImDrawFlags_RoundCornersLeft);
				textLeft += c_EntryStripWidth * scale;
			}
			const ImVec4 border = selected ? colors.Accent : hovered ? colors.TextSecondary : colors.Border;
			drawList.AddRect(min, max, UI::ToColorU32(border), rounding, selected ? std::max(1.0f, 2.0f * zoom) : 1.0f);
			if (drawText)
			{
				const ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, state.Name.c_str());
				drawList.AddText(font, fontSize, ImVec2(textLeft, min.y + (max.y - min.y - textSize.y) * 0.5f),
					UI::ToColorU32(state.IsAnyState ? colors.TextSecondary : colors.Text), state.Name.c_str());
			}
			if (debugging && !state.IsAnyState)
				DrawStateDebug(drawList, state, min, max);
		}
	}

	void AnimationStateMachineCanvas::DrawStateDebug(ImDrawList& drawList, const StateLayout& state, const ImVec2& min, const ImVec2& max)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const float scale = GetScale();
		const float rounding = c_Rounding * scale;
		const std::optional<AnimationGraphDebugView::StateInfo> debug = m_Debug->FindState(m_MachineNode, state.Id);
		std::array<char, 32> text {};
		std::string_view probe = "inactive";
		if (!debug || (!debug->Active && !(debug->Weight > 0.0f)))
		{
			drawList.AddRectFilled(min, max, UI::ToColorU32(colors.Chrome, 0.6f), rounding);
			UI::ItemProbe::RecordRect(state.DebugProbe, min, max, true, 0, probe);
			return;
		}
		const auto result = debug->Active ? fmt::format_to_n(text.data(), text.size() - 1, "active {:.2f}", debug->Weight)
			: fmt::format_to_n(text.data(), text.size() - 1, "{:.2f}", debug->Weight);
		probe = std::string_view(text.data(), std::min<size_t>(static_cast<size_t>(result.size), text.size() - 1));
		const ImVec4 lit = debug->Active ? colors.Success : colors.Info;
		drawList.AddRect(ImVec2(min.x - 2.0f * scale, min.y - 2.0f * scale), ImVec2(max.x + 2.0f * scale, max.y + 2.0f * scale), UI::ToColorU32(lit), rounding,
			std::max(1.5f, 2.0f * scale));
		UI::ItemProbe::RecordRect(state.DebugProbe, min, max, true, UI::ToColorU32(lit), probe);
		// The share of the machine's pose above the box, and the active state's time through its loop as a bar below it.
		const float fontSize = ImGui::GetFontSize() * GetZoom() * 0.85f;
		if (fontSize >= 5.0f)
		{
			const auto weight = fmt::format_to_n(text.data(), text.size() - 1, "{:.2f}", debug->Weight);
			const size_t length = std::min<size_t>(static_cast<size_t>(weight.size), text.size() - 1);
			drawList.AddText(ImGui::GetFont(), fontSize, ImVec2(min.x, min.y - fontSize - 3.0f * scale), UI::ToColorU32(lit), text.data(), text.data() + length);
		}
		if (!debug->Active)
			return;
		const float barHeight = std::max(2.0f, 4.0f * scale);
		const ImVec2 barMin(min.x, max.y + 3.0f * scale);
		const ImVec2 barMax(max.x, barMin.y + barHeight);
		const double through = debug->NormalizedTime - std::floor(debug->NormalizedTime);
		const float fraction = std::clamp(static_cast<float>(through), 0.0f, 1.0f);
		drawList.AddRectFilled(barMin, barMax, UI::ToColorU32(colors.Control), barHeight * 0.5f);
		drawList.AddRectFilled(barMin, ImVec2(barMin.x + (barMax.x - barMin.x) * fraction, barMax.y), UI::ToColorU32(colors.Accent), barHeight * 0.5f);
	}

	void AnimationStateMachineCanvas::DrawDragPreview(ImDrawList& drawList, const AnimationGraphData& data, const ImVec2& mouse)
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
		if (m_Drag != DragMode::Transition || m_PressedState < 0)
			return;
		const StateLayout& from = m_States[static_cast<size_t>(m_PressedState)];
		ImVec4 color = colors.TextSecondary;
		if (m_HoveredState >= 0 && m_HoveredState != m_PressedState)
		{
			const StateLayout& to = m_States[static_cast<size_t>(m_HoveredState)];
			const bool valid = !to.IsAnyState && !AnimationGraphEdit::CheckTransition(data, m_LayoutMachine, from.IsAnyState ? std::string() : from.Id, to.Id);
			color = valid ? colors.Success : colors.Error;
		}
		const ImVec2 start = CanvasToScreen(GetStatePosition(static_cast<size_t>(m_PressedState)) + from.Size * 0.5f);
		DrawArrow(drawList, start, mouse, UI::ToColorU32(color), std::max(1.0f, c_ArrowWidth * GetScale()), std::max(4.0f, c_ArrowHeadLength * GetScale()));
	}

	void AnimationStateMachineCanvas::DrawContextMenu(const AnimationGraphData& data)
	{
		if (m_OpenMenu)
		{
			ImGui::OpenPopup("##AnimationStateMachineMenu");
			m_OpenMenu = false;
		}
		if (!ImGui::BeginPopup("##AnimationStateMachineMenu"))
			return;

		// The state or transition clicked, wherever a layout rebuilt since put it; gone, the menu closes.
		const auto menuState = m_MenuState.empty() ? m_StateIndex.end() : m_StateIndex.find(m_MenuState);
		const auto menuTransition = std::find_if(m_Transitions.begin(), m_Transitions.end(),
			[this](const TransitionLayout& transition) { return !m_MenuTransition.empty() && transition.Id == m_MenuTransition; });
		if ((!m_MenuState.empty() && menuState == m_StateIndex.end()) || (!m_MenuTransition.empty() && menuTransition == m_Transitions.end()))
		{
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}
		if (menuState != m_StateIndex.end())
		{
			const StateLayout& state = m_States[menuState->second];
			ImGui::TextDisabled("%s", state.Name.c_str());
			UI::ItemProbe::Record("AnimationGraph.StateMenu.Header", true, 0, state.Id);
			ImGui::Separator();
			if (ImGui::MenuItem("Open graph"))
				m_OpenRequest = state.Id;
			UI::ItemProbe::Record("AnimationGraph.StateMenu.Open");
			if (ImGui::MenuItem("Make entry state", nullptr, false, !state.Entry))
				Request("setEntryState", { { "state", state.Id } });
			UI::ItemProbe::Record("AnimationGraph.StateMenu.Entry", !state.Entry);
			const bool canAddGlobal = !AnimationGraphEdit::CheckTransition(data, m_LayoutMachine, {}, state.Id);
			if (ImGui::MenuItem("Add transition from any state", nullptr, false, canAddGlobal))
				Request("addTransition", { { "machine", m_MachineNode }, { "anyState", true }, { "to", state.Id } }, true);
			UI::ItemProbe::Record("AnimationGraph.StateMenu.AnyTransition", canAddGlobal);
			if (ImGui::MenuItem("Delete", KeymapInput::GetShortcutText(KeymapActions::c_GraphDelete)))
				DeleteSelection();
			UI::ItemProbe::Record("AnimationGraph.StateMenu.Delete");
		}
		else if (menuTransition != m_Transitions.end())
		{
			const TransitionLayout& transition = *menuTransition;
			ImGui::TextDisabled("%s -> %s", m_States[transition.From].Name.c_str(), m_States[transition.To].Name.c_str());
			ImGui::Separator();
			if (ImGui::MenuItem("Open graph"))
				m_OpenRequest = transition.Id;
			UI::ItemProbe::Record("AnimationGraph.StateMenu.Open");
			if (ImGui::MenuItem("Delete", KeymapInput::GetShortcutText(KeymapActions::c_GraphDelete)))
				DeleteSelection();
			UI::ItemProbe::Record("AnimationGraph.StateMenu.Delete");
		}
		else
		{
			if (ImGui::MenuItem("Add state"))
			{
				// State names are unique in their machine: "State", "State2"...
				std::string name = "State";
				for (uint32_t number = 2; std::any_of(m_States.begin(), m_States.end(), [&name](const StateLayout& state) { return !state.IsAnyState && state.Name == name; });
					 number++)
					name = fmt::format("State{}", number);
				Request("addState", { { "machine", m_MachineNode }, { "name", name },
					{ "position", { std::round(m_MenuPosition.x), std::round(m_MenuPosition.y) } } }, true);
			}
			UI::ItemProbe::Record("AnimationGraph.StateMenu.AddState");
		}
		ImGui::EndPopup();
	}

	void AnimationStateMachineCanvas::Draw(const AnimationGraphData& data, uint32_t machine, uint64_t version, const EditFunction& edit, const ImVec2& size)
	{
		ST_PROFILE_FUNCTION();
		const std::string node = machine < data.StateMachines.size() ? data.StateMachines[machine].Node : std::string();
		const bool otherMachine = node != m_MachineNode || machine != m_LayoutMachine;
		m_MachineNode = node;
		const float fontSize = ImGui::GetFontSize();
		m_Unit = fontSize / AnimationGraphCanvas::c_UnitsPerText;
		if (version != m_LayoutVersion || otherMachine || fontSize != m_LayoutFontSize || &data != m_LayoutData)
		{
			if (otherMachine)
				CancelInteraction();
			RebuildLayout(data, machine);
			m_LayoutVersion = version;
			m_LayoutMachine = machine;
			m_LayoutFontSize = fontSize;
			m_LayoutData = &data;
			m_PressedState = -1;
			m_PressedTransition = -1;
			if (m_Drag == DragMode::States || m_Drag == DragMode::Transition)
			{
				m_Drag = DragMode::None;
				m_LeftPressed = false;
			}
		}

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		const bool visible = ImGui::BeginChild("##AnimationStateMachineCanvas", size, ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar
			| ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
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
		if (!m_CenterOn.empty())
		{
			const std::optional<ImVec2> target = FindState(m_CenterOn).has_value() ? FindState(m_CenterOn) : FindTransition(m_CenterOn);
			if (target)
			{
				const glm::vec2 center = ScreenToCanvas(*target);
				view.Offset = center - glm::vec2(canvasSize.x, canvasSize.y) * 0.5f / GetScale();
				view.Placed = true;
				view.Fitted = false;
			}
			m_CenterOn.clear();
		}

		// A press waits for its release, which only a frame that draws the canvas sees. A canvas that missed a frame (a state's
		// or transition's graph was shown, as the double click that opens one does, or the panel was hidden) drops what it had:
		// kept, the next frame it draws would start dragging the state pressed then to wherever the mouse is now (to the
		// breadcrumb that led back).
		const int frame = ImGui::GetFrameCount();
		if (frame > m_InputFrame + 1)
			CancelInteraction();
		m_InputFrame = frame;
		ImGui::InvisibleButton("##Canvas", canvasSize, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
		const bool hovered = ImGui::IsItemHovered();
		m_Focused = ImGui::IsWindowFocused();
		UI::ItemProbe::RecordRect("AnimationGraph.StateMachine", m_CanvasMin, m_CanvasMax);
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		if (hovered || m_Drag != DragMode::None)
			UpdateHover(mouse);
		else
		{
			m_HoveredState = -1;
			m_HoveredTransition = -1;
		}
		HandleInput(data, hovered, mouse);

		ImDrawList& drawList = *ImGui::GetWindowDrawList();
		drawList.PushClipRect(m_CanvasMin, m_CanvasMax, true);
		m_DrawnStates = 0;
		m_DrawnTransitions = 0;
		AnimationGraphCanvas::DrawCanvasGrid(drawList, m_CanvasMin, m_CanvasMax, GetViewOffset(), GetScale());
		DrawTransitions(drawList);
		DrawStates(drawList);
		DrawDragPreview(drawList, data, mouse);
		drawList.PopClipRect();

		DrawContextMenu(data);
		ImGui::EndChild();

		if (m_Pending)
		{
			PendingEdit pending = std::move(*m_Pending);
			m_Pending.reset();
			const std::optional<nlohmann::json> result = edit ? edit(pending.Action, pending.Parameters) : std::nullopt;
			if (result && pending.SelectResult && result->contains("id") && (*result)["id"].is_string())
				m_Selection = { (*result)["id"].get<std::string>() };
			else if (result && pending.Action == "removeNodes")
				m_Selection.clear();
			else if (result && pending.Action == "layout")
				ResetView();
			m_LayoutVersion = ~version;
		}
	}

}
