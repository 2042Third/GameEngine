#include "UI/AnimationGraphPreview.h"

#include "Editor/EditorContext.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationTypes.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <string_view>
#include <utility>

namespace Strata
{

	namespace
	{

		const AnimationPreviewParameter* FindParameter(const std::vector<AnimationPreviewParameter>& parameters, std::string_view name)
		{
			for (const AnimationPreviewParameter& parameter : parameters)
			{
				if (parameter.Name == name)
					return &parameter;
			}
			return nullptr;
		}

	}

	std::vector<AnimationPreviewParameter> AnimationGraphPreviewLink::ToPreviewParameters(const std::vector<AnimationGraphPreviewValue>& values)
	{
		std::vector<AnimationPreviewParameter> parameters;
		parameters.reserve(values.size());
		for (const AnimationGraphPreviewValue& value : values)
		{
			AnimationPreviewParameter parameter;
			parameter.Name = value.Name;
			parameter.Type = value.Type;
			switch (value.Type)
			{
				case GraphParameterType::Float: parameter.Value.Float = value.Float; break;
				case GraphParameterType::Bool:
				case GraphParameterType::Trigger: parameter.Value.Bool = value.Bool; break;
				case GraphParameterType::ID: parameter.Value.ID = MakeAnimationID(value.ID); break;
				case GraphParameterType::Vector: parameter.Value.Vector = value.Vector; break;
				case GraphParameterType::Target:
					parameter.Value.Target.TargetKind = AnimationTarget::Kind::Transform;
					parameter.Value.Target.Transform.Translation = value.Vector;
					break;
			}
			parameters.push_back(std::move(parameter));
		}
		return parameters;
	}

	Entity AnimationGraphPreviewLink::FindOwnRequest(EditorContext& context) const
	{
		if (!m_Previewed)
			return {};
		const Ref<Scene> scene = m_Previewed->EditScene.lock();
		AnimationPreview* preview = context.FindAnimationPreview();
		if (!scene || scene != context.GetEditScene() || !preview)
			return {};
		const Entity entity = scene->GetEntityByUUID(m_Previewed->EntityId);
		if (!entity)
			return {};
		for (const auto& [handle, request] : preview->GetRequests())
		{
			if (handle == entity.GetHandle() && request.Live)
				return entity;
		}
		return {};
	}

	void AnimationGraphPreviewLink::Stop(EditorContext& context)
	{
		const Entity entity = FindOwnRequest(context);
		m_Previewed.reset();
		m_Sent.clear();
		m_SentPreviewVersion = ~0ull;
		m_SentDocumentVersion = ~0ull;
		// Only this link's own (live) request ends: a pose an agent or the Clip Timeline asked for since stays.
		if (entity)
			context.FindAnimationPreview()->Clear(entity);
	}

	void AnimationGraphPreviewLink::ReadConsumedTriggers(EditorContext& context, AnimationGraphEditorState& state, Entity animator)
	{
		const std::vector<AnimationPreviewParameter>* live = context.FindAnimationPreview()->GetLiveValues(animator);
		if (!live)
			return;
		// A fired trigger stays set in the panel until the running graph consumed it. Then the panel and what was sent read
		// false, as the graph does: firing it again is a change, which gives it true again.
		for (AnimationPreviewParameter& sent : m_Sent)
		{
			if (sent.Type != GraphParameterType::Trigger || !sent.Value.Bool)
				continue;
			const AnimationPreviewParameter* given = FindParameter(*live, sent.Name);
			if (!given || given->Type != GraphParameterType::Trigger || given->Value.Bool)
				continue;
			sent.Value.Bool = false;
			AnimationGraphPreviewValue* shown = state.FindPreviewValue(sent.Name);
			if (shown && shown->Type == GraphParameterType::Trigger)
				shown->Bool = false;
		}
	}

	void AnimationGraphPreviewLink::Update(EditorContext& context, AnimationGraphEditorState& state, AssetHandle controller)
	{
		m_Note.clear();
		if (!m_Enabled)
		{
			Stop(context);
			return;
		}
		AnimationPreview* preview = context.FindAnimationPreview();
		if (!preview || context.IsPlaying())
		{
			Stop(context);
			m_Note = "No preview while the game plays";
			return;
		}
		const Entity target = context.GetPrimarySelection();
		if (!target || !target.HasComponent<AnimatorComponent>() || target.GetComponent<AnimatorComponent>().Controller != controller)
		{
			Stop(context);
			m_Note = "No preview: select an entity whose Animator uses this controller to run the graph on it";
			return;
		}
		if (m_Previewed && (m_Previewed->EntityId != target.GetUUID() || m_Previewed->Controller != controller
			|| m_Previewed->EditScene.lock() != context.GetEditScene()))
			Stop(context);

		if (!m_Previewed)
		{
			AnimationPreview::Request request;
			request.Live = true;
			request.Parameters = ToPreviewParameters(state.GetPreviewValues());
			std::string error;
			if (!preview->Set(target, request, &error))
			{
				m_Note = fmt::format("No preview: {}", error);
				return;
			}
			m_Previewed = Previewed { target.GetUUID(), controller, context.GetEditScene() };
			m_Sent = std::move(request.Parameters);
			m_SentPreviewVersion = state.GetPreviewVersion();
			m_SentDocumentVersion = state.GetDocumentVersion();
		}
		else if (!FindOwnRequest(context))
		{
			// Something else poses the animator now (animation.preview, the Clip Timeline): it is left alone until Restart.
			m_Note = "Another preview poses this animator: Restart runs the graph on it again";
			return;
		}

		ReadConsumedTriggers(context, state, target);
		if (state.GetPreviewVersion() != m_SentPreviewVersion || state.GetDocumentVersion() != m_SentDocumentVersion)
		{
			m_SentPreviewVersion = state.GetPreviewVersion();
			m_SentDocumentVersion = state.GetDocumentVersion();
			std::vector<AnimationPreviewParameter> parameters = ToPreviewParameters(state.GetPreviewValues());
			if (parameters != m_Sent)
			{
				std::string error;
				if (!preview->SetParameters(target, parameters, &error))
				{
					m_Note = fmt::format("The preview values were refused: {}", error);
					return;
				}
				m_Sent = std::move(parameters);
			}
		}

		std::string error;
		if (preview->GetStatus(target, &error) == AnimationPreview::Status::Failed)
			m_Note = fmt::format("The preview failed: {}", error);
	}

	void AnimationGraphPreviewLink::DrawControls(EditorContext& context)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		bool enabled = m_Enabled;
		if (UI::ToggleChip("AnimationGraph.Preview", Icons::Bone, "Preview", &enabled,
			"Run the graph on the selected animator with the preview values while the scene is edited (the scene does not change)"))
		{
			m_Enabled = enabled;
			if (!m_Enabled)
				Stop(context);
		}
		const Entity animator = FindOwnRequest(context);
		AnimationPreview* preview = context.FindAnimationPreview();
		if (animator && preview)
		{
			const bool paused = preview->IsPaused(animator);
			ImGui::SameLine();
			if (UI::IconButton("AnimationGraph.Preview.Pause", paused ? Icons::Play : Icons::Pause, paused ? "Lets the graph run again" : "Holds the graph where it is"))
				preview->SetPaused(animator, !paused);
			ImGui::SameLine();
			if (UI::IconButton("AnimationGraph.Preview.Step", Icons::StepForward, "Advances the graph by one frame (1/60 s)"))
				preview->Step(animator, c_StepSeconds);
		}
		if (m_Previewed)
		{
			ImGui::SameLine();
			if (UI::IconButton("AnimationGraph.Preview.Restart", Icons::RotateCcw, "Plays the graph from its start again"))
				Stop(context); // The next update starts it again, with the values shown
		}
		if (!m_Note.empty())
		{
			// Beside the buttons where it fits, else below them, wrapped.
			ImGui::SameLine();
			if (ImGui::CalcTextSize(m_Note.c_str()).x > ImGui::GetContentRegionAvail().x)
				ImGui::NewLine();
			else
				ImGui::AlignTextToFramePadding();
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::TextWrapped("%s", m_Note.c_str());
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("AnimationGraph.Preview.Note", true, 0, m_Note);
		}
	}

}
