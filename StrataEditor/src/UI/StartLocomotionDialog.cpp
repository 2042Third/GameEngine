#include "UI/StartLocomotionDialog.h"

#include "Editor/AssetBounds.h"
#include "Editor/ClipMotion.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/EditorNotifications.h"
#include "Editor/ModelSize.h"
#include "Editor/PlayerStrafe.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/EditorShell.h"
#include "UI/FieldDrag.h"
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
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <utility>
#include <variant>

namespace Strata
{

	namespace
	{

		using LocomotionStart::Use;

		constexpr float c_WidthInFontSizes = 40.0f;
		constexpr float c_LabelInFontSizes = 6.0f;
		constexpr float c_ComboInFontSizes = 15.0f;
		constexpr float c_SpeedInFontSizes = 6.0f;
		constexpr std::chrono::seconds c_ReadingTime { 15 }; // Of the notification that says how to go on
		constexpr size_t c_MostOtherRows = 7;
		constexpr size_t c_FewestOtherRows = 3;
		constexpr float c_HeightWithoutOthersInFontSizes = 55.0f; // Of the window, where the centered form grows without its list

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
		const uint64_t undo = context.Context.GetUndoStack().GetVersion();
		if (version == m_AssetsVersion && hierarchy == m_HierarchyVersion && undo == m_UndoVersion)
			return;
		if (version != m_AssetsVersion)
		{
			m_Clips = LocomotionStart::FindClips(assets, m_Model);
			m_Names.clear();
			for (const LocomotionStart::ModelClip& clip : m_Clips)
				m_Names.push_back(clip.Name);
			m_ModelName = GetAssetName(assets, m_Model);
			m_GraphName = m_Controller.IsValid() ? GetAssetName(assets, m_Controller)
				: FileSystem::ToUTF8(FileSystem::FromUTF8(LocomotionStart::MakeControllerPath(assets, m_Model)).stem());
			std::erase_if(m_Others, [this](const std::string& name) { return !FindClip(name).IsValid(); });
		}
		if (first)
		{
			const LocomotionStart::PerUse<std::optional<size_t>> guess = LocomotionStart::Guess(m_Names);
			for (size_t use = 0; use < guess.size(); use++)
				m_Guess[use] = guess[use] ? m_Names[*guess[use]] : std::string();
			m_Uses = m_Guess;
		}
		m_AssetsVersion = version;
		m_HierarchyVersion = hierarchy;
		m_UndoVersion = undo;
		m_ContentVersion = ~0ull;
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

	void StartLocomotionDialog::MeasureSize(EditorPanelContext& context)
	{
		EditorAssetManager& assets = *context.Context.GetAssetManager();
		const uint64_t content = assets.GetContentVersion();
		if (m_ContentVersion == content)
			return;
		const AssetBounds::Result measured = context.Context.GetAssetBounds().Measure(assets, m_Model);
		if (measured.Pending)
			return;
		m_ContentVersion = content;
		m_Size = measured.Bounds.IsValid() ? ModelSize::FormatLength((measured.Bounds.Max.y - measured.Bounds.Min.y) * m_Character.Scale) : std::string();
	}

	// Whether the graph is given to a character of the scene (or to one added for it), which a prefab being edited has no room for.
	bool StartLocomotionDialog::IsPlayed(const EditorPanelContext& context) const
	{
		return m_Play.value_or(m_Character.Plays.empty()) && (m_Character.Id.IsValid() || !context.Context.IsEditingPrefab());
	}

	float StartLocomotionDialog::GetSpeed(Use use) const
	{
		const size_t slot = static_cast<size_t>(use);
		return FindClip(m_Uses[slot]).IsValid() ? m_Speeds[slot].value_or(m_Steps[slot].Own) : 0.0f;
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
		// Escape leaves a field or a list first, then closes the dialog. The key closes a list before anything is drawn: what was open
		// when the last frame ended counts too.
		const auto isEditing = []() { return ImGui::IsAnyItemActive() || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId); };
		const bool editing = m_WasEditing || isEditing();
		Text(fmt::format("Choose the clips {} moves with, and how fast your game moves it with each: its feet fit the ground at these speeds.", m_ModelName), colors.TextSecondary, width);
		ImGui::Spacing();
		DrawUses(context, width);
		ImGui::Spacing();
		DrawOthers(width);
		DrawCharacter(context, width);
		ImGui::Spacing();
		Text(m_Controller.IsValid() ? fmt::format("Fills the graph {} and marks the steps of the clips in clip setups beside it. One Undo takes it all back.", m_GraphName)
			: fmt::format("Makes the graph {} beside the model and marks the steps of the clips in clip setups. One Undo takes it all back.", m_GraphName), colors.TextSecondary, width,
			"StartLocomotion.Makes");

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
		const bool cancel = UI::DialogButton("StartLocomotion.Cancel", "Cancel")
			|| (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
		ImGui::SameLine();
		// Enter creates, but for the one that opened the form and the one that presses what the keyboard is on.
		const bool enter = !editing && !ImGui::IsWindowAppearing() && ImGui::GetCurrentContext()->NavActivateId == 0
			&& (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
		const bool create = UI::DialogButton("StartLocomotion.Create", "Create", true, problem.empty());
		if (ImGui::IsWindowAppearing())
			ImGui::SetItemDefaultFocus(); // Opened with the keyboard, the form has it on Create
		if (cancel)
			ImGui::CloseCurrentPopup();
		else if ((create || enter) && problem.empty())
			Create(context);
		m_WasEditing = isEditing();
	}

	void StartLocomotionDialog::DrawUses(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const EditorAssetManager& assets = *context.Context.GetAssetManager();
		m_Misfits = {};
		m_Steps = {};
		if (!ImGui::BeginTable("##Uses", 4, ImGuiTableFlags_SizingFixedFit, ImVec2(width, 0.0f)))
			return;
		ImGui::TableSetupColumn("Use", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * c_LabelInFontSizes);
		ImGui::TableSetupColumn("Clip", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * c_ComboInFontSizes);
		ImGui::TableSetupColumn("Speed", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * c_SpeedInFontSizes);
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
			if (UI::NameCombo(key.c_str(), m_Uses[slot], m_Names, picked, true, "The model has no such clip", true))
			{
				m_Uses[slot] = picked;
				m_Speeds[slot].reset();
				m_Error.clear();
				// A clip is for one thing: the later choice wins.
				std::erase(m_Others, picked);
				for (const Use other : LocomotionStart::c_Uses)
				{
					if (other != use && !picked.empty() && m_Uses[static_cast<size_t>(other)] == picked)
					{
						m_Uses[static_cast<size_t>(other)].clear();
						m_Speeds[static_cast<size_t>(other)].reset();
					}
				}
			}
			ImGui::TableNextColumn();
			const AssetHandle clip = FindClip(m_Uses[slot]);
			if (!clip.IsValid())
				continue;
			const std::optional<ClipMotion> motion = ClipMotion::Find(assets, clip);
			Steps& steps = m_Steps[slot];
			steps.Known = motion.has_value();
			steps.Measured = motion && motion->Facts;
			steps.Own = !steps.Known || use == Use::Idle ? 0.0f : steps.Measured ? motion->Facts->GetGroundSpeed() * m_Character.Scale : LocomotionStart::GetUsualSpeed(use);
			if (steps.Own > 0.0f)
				DrawSpeed(use);
			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			const std::string probe = key + ".Motion";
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
				UI::ItemTooltip(fmt::format("{}. It plays as it was made at any speed, so its feet may slide", motion->Reason));
				continue;
			}
			const glm::vec2 velocity = motion->Facts->GroundVelocity;
			const char* direction = ClipMotion::DescribeDirection(velocity);
			m_Misfits[slot] = LocomotionStart::FindMisfit(use, motion->Name, velocity, HasStepsAheadBesides(assets, use));
			// A step that goes another way than its row says plays there: that is told, not refused.
			const bool elsewhere = m_Misfits[slot].empty() && !LocomotionStart::StepsAsMeant(use, velocity);
			const bool warns = !m_Misfits[slot].empty() || elsewhere;
			const float rate = steps.Own > 0.0f ? GetSpeed(use) / steps.Own : 1.0f;
			std::string text = direction;
			if (std::abs(rate - 1.0f) >= 0.05f)
				text += fmt::format(", {:.1f}x its pace", rate);
			if (warns)
				ImGui::TextColored(colors.Warning, "%s  %s", Icons::TriangleAlert, text.c_str());
			else
				ImGui::TextColored(colors.TextSecondary, "%s", text.c_str());
			UI::ItemProbe::Record(probe, true, 0, warns ? "! " + text : text);
			UI::ItemTooltip(!m_Misfits[slot].empty() ? m_Misfits[slot]
				: elsewhere ? fmt::format("Its feet step {}, so it plays while the character moves that way. Choose another clip for this row", direction)
				: fmt::format("Which way its feet step. By itself it goes {:.2f} m/s; at another speed it plays that much faster or slower to keep its feet on the ground", steps.Own));
		}
		ImGui::EndTable();
	}

	void StartLocomotionDialog::DrawSpeed(Use use)
	{
		const size_t slot = static_cast<size_t>(use);
		const std::string key = GetKey(use) + ".Speed";
		float speed = GetSpeed(use);
		const float before = speed;
		ImGui::PushID(key.c_str());
		ImGui::SetNextItemWidth(-FLT_MIN);
		bool changed = ImGui::DragFloat("##Speed", &speed, 0.02f, LocomotionStart::c_SlowestSpeed, LocomotionStart::c_FastestSpeed, "%.2f m/s", ImGuiSliderFlags_AlwaysClamp);
		if (const std::optional<PropertyValue> start = UI::FieldDrag::TrackLastItem(before))
		{
			speed = std::get<float>(*start);
			changed = true;
		}
		ImGui::PopID();
		if (changed)
		{
			m_Speeds[slot] = speed;
			m_Error.clear();
		}
		UI::ItemProbe::Record(key, true, 0, fmt::format("{:.2f} m/s", speed));
		UI::ItemTooltip("How fast the character goes with this clip. It starts at what the feet cover by themselves: set the speed your script moves it at, and the clip plays as "
			"fast as the feet need");
	}

	bool StartLocomotionDialog::HasStepsAheadBesides(const EditorAssetManager& assets, Use use) const
	{
		for (const Use other : { Use::Walk, Use::Run })
		{
			for (const std::string* name : { &m_Uses[static_cast<size_t>(other)], &m_Guess[static_cast<size_t>(other)] })
			{
				const AssetHandle clip = *name != m_Uses[static_cast<size_t>(use)] ? FindClip(*name) : UUID::Null();
				const std::optional<ClipMotion> motion = clip.IsValid() ? ClipMotion::Find(assets, clip) : std::nullopt;
				if (motion && motion->Facts && LocomotionStart::StepsAhead(motion->Facts->GroundVelocity))
					return true;
			}
		}
		return false;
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
		Text(fmt::format("A ticked one (a wave, a hit) plays once, over the whole body, when your script sets the trigger of its name: SetTrigger(\"{}\").",
			!m_Others.empty() ? m_Others.front() : !rows.empty() ? *rows.front() : std::string("Wave")), colors.TextSecondary, width, "StartLocomotion.Others.Hint");
		UI::SearchField("StartLocomotion.Others.Search", m_Search, "Search clips", width);
		const float rowHeight = ImGui::GetFrameHeightWithSpacing();
		// Fewer rows where the window is low for its font: the list scrolls, and the dialog, which was centered without the list and
		// grows downwards, keeps clear of the window's lower edge. A lower window (1080 pixels at 150%, a laptop's) moves it up
		// (BeginModal): with the fewest rows all of it shows from about 900 pixels at 150% and 600 at 100%.
		const float room = ImGui::GetMainViewport()->WorkSize.y / ImGui::GetFontSize() - c_HeightWithoutOthersInFontSizes;
		const size_t fitting = static_cast<size_t>(std::max(room * ImGui::GetFontSize() / rowHeight, 0.0f));
		const size_t shown = std::clamp<size_t>(count, 1, std::clamp<size_t>(fitting, c_FewestOtherRows, c_MostOtherRows));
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
		bool play = IsPlayed(context);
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
			Text(fmt::format("The character {} keeps its graph {}; {} is only made, for its size.", m_Character.Name, m_Character.Plays, m_GraphName), UI::GetThemeColors().TextSecondary, width,
				"StartLocomotion.Keeps");
		MeasureSize(context);
		if (!m_Size.empty())
			Text(fmt::format("The speeds are for its size now, {} tall. If it should be larger or smaller, scale it first.", m_Size), UI::GetThemeColors().TextSecondary, width, "StartLocomotion.Size");
	}

	std::string StartLocomotionDialog::FindProblem(EditorPanelContext& context) const
	{
		if (context.Context.IsPlaying())
			return "Stop the game first";
		if (m_Clips.empty())
			return fmt::format("{} came without animation clips", m_ModelName);
		if (m_Uses[static_cast<size_t>(Use::Walk)].empty() && m_Uses[static_cast<size_t>(Use::Run)].empty())
			return "Choose the clip it walks with";
		for (const std::string& name : m_Uses)
		{
			if (!name.empty() && !FindClip(name).IsValid())
				return fmt::format("The model has no clip '{}': choose one from the list", name);
		}
		for (const std::string& misfit : m_Misfits)
		{
			if (!misfit.empty())
				return misfit;
		}
		return LocomotionStart::FindSpeedProblem(GetSpeed(Use::Walk), GetSpeed(Use::Run));
	}

	void StartLocomotionDialog::Create(EditorPanelContext& context)
	{
		EditorContext& editor = context.Context;
		m_Error.clear();
		const bool play = IsPlayed(context);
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
		// Made for the character in the scene also when that keeps the graph it has.
		if (!play && m_Character.Id.IsValid() && m_Character.Scale > 0.0f)
			parameters["scale"] = m_Character.Scale;
		parameters["speeds"] = nlohmann::json::object();
		for (const Use use : LocomotionStart::c_Uses)
		{
			const size_t slot = static_cast<size_t>(use);
			const AssetHandle clip = FindClip(m_Uses[slot]);
			parameters[LocomotionStart::UseToString(use)] = clip.IsValid() ? UUIDToJson(clip) : nlohmann::json();
			if (clip.IsValid() && m_Speeds[slot])
				parameters["speeds"][LocomotionStart::UseToString(use)] = *m_Speeds[slot];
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
		// It goes at the speed of its walk.
		float walk = 0.0f;
		float run = 0.0f;
		for (const nlohmann::json& clip : result.Value["clips"])
		{
			const std::string use = clip.value("use", std::string());
			if (use == LocomotionStart::UseToString(Use::Walk))
				walk = clip.value("forward", 0.0f);
			else if (use == LocomotionStart::UseToString(Use::Run))
				run = clip.value("forward", 0.0f);
		}
		const std::vector<std::pair<std::string, float>> values = { { result.Value["parameters"].value("forward", std::string()), walk > 0.0f ? walk : run } };
		if (controller)
			context.Shell->PreviewAnimationGraph(*controller, character, values);
		for (const nlohmann::json& note : result.Value["notes"])
			m_Notes.push_back(note.get<std::string>());

		EditorNotification notification;
		notification.Title = fmt::format("{} {}", m_ModelName, !character.IsValid() ? "has a walking graph" : walk > 0.0f ? "walks" : "runs");
		notification.Message = walk > 0.0f && run > 0.0f ? fmt::format("Its feet fit the ground at {:.2f} m/s walking and {:.2f} running: move it at these speeds. ", walk, run)
			: fmt::format("Its feet fit the ground at {:.2f} m/s: move it at this speed. ", std::max(walk, run));
		notification.Message += character.IsValid() ? "To see it step, drag Forward and Side in Graph Parameters."
			: "To see it, choose the graph as the Controller of a character's Animator.";
		// Without the clips' names: a notification has room for three sentences.
		if (const std::string script = result.Value.value("script", std::string()); !script.empty())
		{
			notification.Message += script.find(PlayerStrafe::c_AimAction) != std::string::npos ? " In the game it steps aside and back while Aim is held."
				: " In the game it steps aside and back only when its script moves it without turning it.";
		}
		if (controller)
			notification.Graph = *controller;
		editor.GetNotifications().KeepAlive(editor.GetNotifications().Post(std::move(notification)), c_ReadingTime);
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
