#include "UI/StartLocomotionDialog.h"

#include "Editor/ClipMotion.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/AnimationTypes.h>
#include <Strata/Animation/ClipFacts.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <initializer_list>
#include <utility>

namespace Strata
{

	namespace
	{

		using LocomotionStart::Use;

		constexpr float c_WidthInFontSizes = 36.0f;
		constexpr float c_LabelInFontSizes = 6.5f;
		constexpr float c_ComboInFontSizes = 16.0f;
		constexpr size_t c_MostOtherRows = 7;

		const char* GetLabel(Use use)
		{
			switch (use)
			{
				case Use::Idle: return "Idle";
				case Use::Walk: return "Walk";
				case Use::Run: return "Run";
				case Use::Left: return "Step left";
				case Use::Right: return "Step right";
				case Use::Back: return "Step back";
			}
			return "";
		}

		std::string GetKey(Use use)
		{
			return fmt::format("StartLocomotion.{}", LocomotionStart::UseToString(use));
		}

		void Text(const std::string& text, const ImVec4& color, float width, const std::string& probe = {})
		{
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
			ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			if (!probe.empty())
				UI::ItemProbe::Record(probe, true, 0, text);
		}

		void PlaceButtons(float width, std::initializer_list<const char*> labels)
		{
			float buttons = 0.0f;
			for (const char* label : labels)
				buttons += UI::DialogButtonWidth(label) + (buttons > 0.0f ? ImGui::GetStyle().ItemSpacing.x : 0.0f);
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(width - buttons, 0.0f));
		}

		// The animator of an entity or of one below it: a model's stands on its root or on its armature.
		Entity FindAnimator(Entity root)
		{
			std::vector<Entity> open { root };
			for (size_t index = 0; index < open.size(); index++)
			{
				const Entity entity = open[index];
				if (entity.HasComponent<AnimatorComponent>())
					return entity;
				for (const Entity child : entity.GetChildren())
					open.push_back(child);
			}
			return Entity();
		}

		std::string GetAssetName(const EditorAssetManager& assets, AssetHandle asset)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(asset);
			return metadata ? metadata->Name : std::string();
		}

	}

	void StartLocomotionDialog::Open(AssetHandle model, AssetHandle controller)
	{
		*this = StartLocomotionDialog();
		m_Model = model;
		m_Controller = controller;
		m_OpenRequested = true;
	}

	AssetHandle StartLocomotionDialog::FindClip(const std::string& name) const
	{
		const auto clip = std::find_if(m_Clips.begin(), m_Clips.end(), [&name](const LocomotionStart::ModelClip& item) { return item.Name == name; });
		return clip != m_Clips.end() && !name.empty() ? clip->Clip : UUID::Null();
	}

	void StartLocomotionDialog::Refresh(EditorPanelContext& context)
	{
		const EditorAssetManager& assets = *context.Context.GetAssetManager();
		const bool first = m_AssetsVersion == ~0ull;
		const uint64_t version = assets.GetChangeVersion();
		const Ref<Scene>& scene = context.Context.GetEditScene();
		const uint64_t hierarchy = scene ? scene->GetHierarchyVersion() : 0;
		if (version == m_AssetsVersion && hierarchy == m_HierarchyVersion)
			return;
		if (version != m_AssetsVersion)
		{
			m_Clips = LocomotionStart::FindClips(assets, m_Model);
			m_Names.clear();
			for (const LocomotionStart::ModelClip& clip : m_Clips)
				m_Names.push_back(clip.Name);
			m_ModelName = GetAssetName(assets, m_Model);
			m_GraphName = GetAssetName(assets, m_Controller);
			std::erase_if(m_Others, [this](const std::string& name) { return !FindClip(name).IsValid(); });
		}
		if (first)
		{
			const LocomotionStart::PerUse<std::optional<size_t>> guess = LocomotionStart::Guess(m_Names);
			for (size_t use = 0; use < guess.size(); use++)
				m_Uses[use] = guess[use] ? m_Names[*guess[use]] : std::string();
		}
		m_AssetsVersion = version;
		m_HierarchyVersion = hierarchy;
		FindCharacter(context);
	}

	void StartLocomotionDialog::FindCharacter(EditorPanelContext& context)
	{
		m_Character = {};
		const EditorAssetManager& assets = *context.Context.GetAssetManager();
		const Ref<Scene>& scene = context.Context.GetEditScene();
		if (!scene)
			return;
		const std::vector<Entity> characters = LocomotionStart::FindCharacters(*scene, LocomotionStart::FindSkeleton(assets, m_Model));
		if (characters.empty())
			return;
		// Who plays the graph already, else the selected one, else one without a graph.
		auto chosen = std::find_if(characters.begin(), characters.end(), [this](Entity entity)
		{
			return m_Controller.IsValid() && entity.GetComponent<AnimatorComponent>().Controller == m_Controller;
		});
		if (chosen == characters.end())
			chosen = std::find(characters.begin(), characters.end(), context.Context.GetPrimarySelection());
		if (chosen == characters.end())
			chosen = characters.begin();
		const AssetHandle plays = chosen->GetComponent<AnimatorComponent>().Controller;
		m_Character.Id = chosen->GetUUID();
		m_Character.Name = chosen->GetName();
		m_Character.Scale = AnimationMath::GetUniformScale(scene->GetWorldTransform(*chosen));
		if (plays.IsValid() && plays != m_Controller)
			m_Character.Plays = GetAssetName(assets, plays);
	}

	void StartLocomotionDialog::Draw(EditorPanelContext& context)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(c_Popup);
			m_OpenRequested = false;
		}
		bool open = true;
		m_Open = UI::BeginModal(c_Popup, "Make It Walk", &open);
		if (!m_Open)
			return;
		const EditorAssetManager* assets = context.Context.GetAssetManager();
		if (!open || !assets || !assets->IsHandleValid(m_Model) || !context.Shell)
		{
			ImGui::CloseCurrentPopup();
			UI::EndModal();
			return;
		}
		Refresh(context);
		const float width = ImGui::GetFontSize() * c_WidthInFontSizes;
		if (m_Notes.empty())
			DrawForm(context, width);
		else
			DrawNotes(width);
		UI::EndModal();
	}

	void StartLocomotionDialog::DrawForm(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		// Escape leaves a field or a list first, then closes the dialog.
		const bool editing = ImGui::IsAnyItemActive() || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
		Text(fmt::format("Choose the clips {} moves with. The graph blends them by the way and speed it goes, in step with the ground.", m_ModelName), colors.TextSecondary, width);
		ImGui::Spacing();
		DrawUses(context, width);
		ImGui::Spacing();
		DrawOthers(width);
		DrawCharacter(context, width);
		ImGui::Spacing();
		Text(m_Controller.IsValid() ? fmt::format("Fills the graph {} and marks the steps of the clips in clip setups beside it. One Undo takes it all back.", m_GraphName)
			: fmt::format("Makes the graph {} beside the model and marks the steps of the clips in clip setups. One Undo takes it all back.", m_ModelName), colors.TextSecondary, width);

		const std::string problem = FindProblem(context);
		if (!problem.empty())
		{
			ImGui::Spacing();
			Text(problem, colors.Warning, width, "StartLocomotion.Problem");
		}
		if (!m_Error.empty())
		{
			ImGui::Spacing();
			Text(m_Error, colors.Error, width, "StartLocomotion.Error");
		}
		if (m_Controller.IsValid())
		{
			ImGui::Spacing();
			// For what does not walk: a door, a lift.
			const bool states = UI::LinkButton("StartLocomotion.StatePerClip", "Make a state per clip instead", Icons::ArrowRight,
				"For what does not walk: a state machine with a state playing each clip, to link with transitions");
			const Ref<AnimationController> controller = states ? AssetManager::LoadAssetSync<AnimationController>(m_Controller) : nullptr;
			if (controller && controller->GetGraphData())
			{
				// One paste of the whole machine with its link to Result: one undo step.
				const nlohmann::json data = LocomotionStart::MakeStatePerClip(m_Clips, controller->GetGraphData()->Graphs.front().ResultPosition);
				if (!RunEditorCommand(context.Context, context.Commands, "animgraph.paste", { { "controller", UUIDToJson(m_Controller) }, { "data", data } }).is_null())
					ImGui::CloseCurrentPopup();
			}
		}
		ImGui::Spacing();
		PlaceButtons(width, { "Cancel", "Create" });
		if (UI::DialogButton("StartLocomotion.Cancel", "Cancel")
			|| (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		const bool enter = !editing && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
		if (UI::DialogButton("StartLocomotion.Create", "Create", true, problem.empty()) || (enter && problem.empty()))
			Create(context);
	}

	void StartLocomotionDialog::DrawUses(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const EditorAssetManager& assets = *context.Context.GetAssetManager();
		m_Misfits = {};
		if (!ImGui::BeginTable("##Uses", 3, ImGuiTableFlags_SizingFixedFit, ImVec2(width, 0.0f)))
			return;
		ImGui::TableSetupColumn("Use", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * c_LabelInFontSizes);
		ImGui::TableSetupColumn("Clip", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * c_ComboInFontSizes);
		ImGui::TableSetupColumn("Steps", ImGuiTableColumnFlags_WidthStretch);
		for (const Use use : LocomotionStart::c_Uses)
		{
			const size_t slot = static_cast<size_t>(use);
			const std::string key = GetKey(use);
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(GetLabel(use));
			ImGui::TableNextColumn();
			std::string picked;
			if (UI::NameCombo(key.c_str(), m_Uses[slot], m_Names, picked, true, "The model has no such clip"))
			{
				m_Uses[slot] = picked;
				m_Error.clear();
				// A clip is for one thing: the later choice wins.
				std::erase(m_Others, picked);
				for (const Use other : LocomotionStart::c_Uses)
				{
					if (other != use && !picked.empty() && m_Uses[static_cast<size_t>(other)] == picked)
						m_Uses[static_cast<size_t>(other)].clear();
				}
			}
			ImGui::TableNextColumn();
			const AssetHandle clip = FindClip(m_Uses[slot]);
			if (!clip.IsValid())
				continue;
			ImGui::AlignTextToFramePadding();
			const std::string probe = key + ".Motion";
			const std::optional<ClipMotion> motion = ClipMotion::Find(assets, clip);
			if (!motion)
			{
				ImGui::TextColored(colors.TextSecondary, "...");
				UI::ItemProbe::Record(probe, true, 0, "...");
				continue;
			}
			if (use == Use::Idle)
			{
				// What it does in place is not told: only that it is no walk.
				if (motion->Facts)
				{
					ImGui::TextColored(colors.Warning, "%s  steps", Icons::TriangleAlert);
					UI::ItemProbe::Record(probe, true, 0, "steps");
					UI::ItemTooltip("Its feet step, so the character walks on the spot while it stands");
				}
				continue;
			}
			if (!motion->Facts)
			{
				ImGui::TextColored(colors.Warning, "%s  steps not found", Icons::TriangleAlert);
				UI::ItemProbe::Record(probe, true, 0, motion->Reason);
				UI::ItemTooltip(fmt::format("{}. It plays at a usual speed, so its feet may slide", motion->Reason));
				continue;
			}
			m_Misfits[slot] = LocomotionStart::FindMisfit(use, motion->Name, motion->Facts->GroundVelocity);
			const char* direction = ClipMotion::DescribeDirection(motion->Facts->GroundVelocity);
			const std::string text = fmt::format("{}, {:.2f} m/s", direction, motion->Facts->GetGroundSpeed() * m_Character.Scale);
			ImGui::TextColored(m_Misfits[slot].empty() ? colors.TextSecondary : colors.Warning, "%s", text.c_str());
			UI::ItemProbe::Record(probe, true, 0, text);
			UI::ItemTooltip("Which way its feet step, and how fast the character goes when they do not slide");
		}
		ImGui::EndTable();
	}

	void StartLocomotionDialog::DrawOthers(float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		std::vector<const std::string*> rows;
		const std::string search = StringUtils::ToLower(m_Search);
		size_t count = 0;
		for (const std::string& name : m_Names)
		{
			if (std::find(m_Uses.begin(), m_Uses.end(), name) != m_Uses.end())
				continue;
			count++;
			if (search.empty() || StringUtils::ToLower(name).find(search) != std::string::npos)
				rows.push_back(&name);
		}
		if (count == 0)
			return;
		const std::string header = m_Others.empty() ? fmt::format("Other clips: {} left out", count) : fmt::format("Other clips: {} of {} done by a trigger", m_Others.size(), count);
		const bool open = ImGui::TreeNodeEx("##Others", ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_NoTreePushOnOpen, "%s", header.c_str());
		UI::ItemProbe::Record("StartLocomotion.Others", true, 0, header);
		if (!open)
			return;
		Text("A ticked one plays once when its trigger is set (a wave, a hit), over the whole body.", colors.TextSecondary, width);
		UI::SearchField("StartLocomotion.Others.Search", m_Search, "Search clips", width);
		const float rowHeight = ImGui::GetFrameHeightWithSpacing();
		const size_t shown = std::clamp<size_t>(count, 1, c_MostOtherRows);
		if (ImGui::BeginChild("StartLocomotion.Others.List", ImVec2(width, rowHeight * static_cast<float>(shown)), ImGuiChildFlags_None))
		{
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(rows.size()), rowHeight);
			while (clipper.Step())
			{
				for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; index++)
				{
					const std::string& name = *rows[static_cast<size_t>(index)];
					const auto ticked = std::find(m_Others.begin(), m_Others.end(), name);
					bool on = ticked != m_Others.end();
					ImGui::PushID(name.c_str());
					if (ImGui::Checkbox(name.c_str(), &on))
					{
						m_Error.clear();
						if (on)
							m_Others.push_back(name);
						else
							m_Others.erase(ticked);
					}
					UI::ItemProbe::Record("StartLocomotion.Other." + name, true, 0, on ? "Checked" : "Unchecked");
					ImGui::PopID();
				}
			}
		}
		ImGui::EndChild();
	}

	void StartLocomotionDialog::DrawCharacter(EditorPanelContext& context, float width)
	{
		// A character that plays another graph keeps it unless the person says so.
		const bool none = !m_Character.Id.IsValid();
		const bool possible = !none || !context.Context.IsEditingPrefab();
		bool play = possible && m_Play.value_or(m_Character.Plays.empty());
		const std::string label = none ? fmt::format("Add {} to the scene and play it there", m_ModelName)
			: m_Character.Plays.empty() ? fmt::format("Play it on {} in the scene", m_Character.Name)
			: fmt::format("Play it on {} in the scene, in place of the graph {}", m_Character.Name, m_Character.Plays);
		ImGui::Spacing();
		ImGui::BeginDisabled(!possible);
		if (ImGui::Checkbox(label.c_str(), &play))
			m_Play = play;
		ImGui::EndDisabled();
		UI::ItemProbe::Record("StartLocomotion.Play", possible, 0, fmt::format("{}: {}", label, play ? "Checked" : "Unchecked"));
		if (!play && !m_Character.Plays.empty())
			Text(fmt::format("{} goes on playing {}; the new graph is only made.", m_Character.Name, m_Character.Plays), UI::GetThemeColors().TextSecondary, width);
	}

	std::string StartLocomotionDialog::FindProblem(EditorPanelContext& context) const
	{
		if (context.Context.IsPlaying())
			return "Stop the game first";
		if (m_Clips.empty())
			return fmt::format("{} came without animation clips", m_ModelName);
		if (m_Uses[static_cast<size_t>(Use::Walk)].empty() && m_Uses[static_cast<size_t>(Use::Run)].empty())
			return "Choose the clip it walks with";
		for (const std::string& misfit : m_Misfits)
		{
			if (!misfit.empty())
				return misfit;
		}
		return {};
	}

	void StartLocomotionDialog::Create(EditorPanelContext& context)
	{
		EditorContext& editor = context.Context;
		m_Error.clear();
		const bool play = m_Play.value_or(m_Character.Plays.empty()) && (m_Character.Id.IsValid() || !editor.IsEditingPrefab());
		UUID character = play ? m_Character.Id : UUID::Null();
		const std::vector<UUID> selection = editor.GetSelection();
		uint64_t added = 0; // The step that added it
		if (play && !character.IsValid())
		{
			const std::optional<UUID> root = EditorActions::InstantiatePrefab(editor, context.Commands, m_Model, UUID::Null());
			if (!root)
			{
				m_Error = fmt::format("{} could not be added to the scene", m_ModelName);
				return;
			}
			added = editor.GetUndoStack().GetLastRecordedSerial();
			if (const Entity animator = FindAnimator(editor.GetEditScene()->GetEntityByUUID(*root)))
				character = animator.GetUUID();
		}

		nlohmann::json parameters = { { "model", UUIDToJson(m_Model) }, { "entity", character.IsValid() ? UUIDToJson(character) : nlohmann::json() } };
		if (m_Controller.IsValid())
			parameters["controller"] = UUIDToJson(m_Controller);
		for (const Use use : LocomotionStart::c_Uses)
		{
			const AssetHandle clip = FindClip(m_Uses[static_cast<size_t>(use)]);
			parameters[LocomotionStart::UseToString(use)] = clip.IsValid() ? UUIDToJson(clip) : nlohmann::json();
		}
		parameters["others"] = nlohmann::json::array();
		for (const std::string& other : m_Others)
			parameters["others"].push_back(UUIDToJson(FindClip(other)));
		const EditorCommandResult result = context.Commands.Execute(editor, "animgraph.startLocomotion", parameters, CommandOrigin { CommandSource::UI });
		if (!result.Success)
		{
			m_Error = result.Error;
			if (added != 0)
			{
				editor.DropLatestStep();
				editor.SetSelection(selection);
			}
			return;
		}
		if (added != 0)
			editor.GetUndoStack().CombineLatest(added, editor.GetUndoStack().GetUndoName());

		const std::optional<UUID> controller = UUIDFromJson(result.Value.value("controller", nlohmann::json()));
		// It goes at the pace of its walk.
		std::vector<std::pair<std::string, float>> values;
		for (const nlohmann::json& clip : result.Value["clips"])
		{
			const float ahead = clip.value("forward", 0.0f);
			if (ahead > 0.0f && clip.value("side", 0.0f) == 0.0f && (values.empty() || ahead < values.front().second))
				values = { { result.Value["parameters"].value("forward", std::string()), ahead } };
		}
		if (controller)
			context.Shell->PreviewAnimationGraph(*controller, character, values);
		for (const nlohmann::json& note : result.Value["notes"])
			m_Notes.push_back(note.get<std::string>());

		EditorNotification notification;
		notification.Title = fmt::format("{} walks", m_ModelName);
		notification.Message = character.IsValid() ? "Drag Forward and Side in Graph Parameters: it steps the way it goes. In the game it follows its own motion"
			: "Its graph is made. Choose it as the Controller of a character's Animator to see it";
		if (controller)
			notification.Graph = *controller;
		editor.GetNotifications().Post(std::move(notification));
		if (m_Notes.empty())
			ImGui::CloseCurrentPopup();
	}

	void StartLocomotionDialog::DrawNotes(float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		Text(fmt::format("{} has its graph. What to look at:", m_ModelName), colors.Text, width);
		for (size_t index = 0; index < m_Notes.size(); index++)
		{
			ImGui::Spacing();
			Text(fmt::format("{}  {}", Icons::TriangleAlert, m_Notes[index]), colors.Warning, width, fmt::format("StartLocomotion.Note.{}", index));
		}
		ImGui::Spacing();
		PlaceButtons(width, { "Close" });
		if (UI::DialogButton("StartLocomotion.Close", "Close", true)
			|| (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)))
		{
			ImGui::CloseCurrentPopup();
		}
	}

}
