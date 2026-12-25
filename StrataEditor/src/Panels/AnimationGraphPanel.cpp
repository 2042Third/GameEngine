#include "Panels/AnimationGraphPanel.h"

#include "Editor/EditorContext.h"
#include "Editor/MovementHint.h"
#include "UI/BlenderActions.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Animation/AnimationSystem.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	namespace
	{

		// The document every panel of the graph editor shows this frame, or why there is none (drawn by the panel).
		struct ResolvedDocument
		{
			Ref<AnimationController> Controller;
			std::string Name;
			AnimationGraphDocument Document;
		};

		std::optional<ResolvedDocument> ResolveDocument(EditorPanelContext& context, AnimationGraphEditorState& state)
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			EditorAssetManager* assets = context.Context.GetAssetManager();
			if (!assets)
			{
				UI::CenteredText("AnimationGraph.Empty", "Open a project to edit animation graphs", colors.TextSecondary);
				return std::nullopt;
			}

			// Follow the inspector to the graph controller it shows (whichever panel draws first).
			const AssetHandle inspected = context.Context.GetInspectedAsset();
			if (inspected != state.GetFollowedInspection())
			{
				state.SetFollowedInspection(inspected);
				const std::optional<AssetMetadata> metadata = inspected.IsValid() ? assets->GetMetadata(inspected) : std::nullopt;
				if (metadata && metadata->Type == AssetType::AnimationController)
					state.SetController(inspected);
			}

			const AssetHandle handle = state.GetController();
			const std::optional<AssetMetadata> metadata = handle.IsValid() ? assets->GetMetadata(handle) : std::nullopt;
			if (!metadata || metadata->Type != AssetType::AnimationController)
			{
				UI::CenteredText("AnimationGraph.Empty", "Select an animation graph controller (.stanimator) to edit its graph", colors.TextSecondary);
				return std::nullopt;
			}
			Ref<AnimationController> controller = assets->GetAsset<AnimationController>(handle);
			if (!controller)
			{
				const std::string error = assets->GetAssetError(handle);
				ImGui::TextColored(error.empty() ? colors.TextSecondary : colors.Error, "%s",
					error.empty() ? "Loading the controller..." : fmt::format("The controller does not load: {}", error).c_str());
				return std::nullopt;
			}
			if (!controller->IsGraph())
			{
				UI::CenteredText("AnimationGraph.Version1", "This controller is a state machine of version 1: the Asset Inspector edits it", colors.TextSecondary);
				return std::nullopt;
			}
			state.TrackDocument(controller->GetGraphData());

			ResolvedDocument resolved;
			resolved.Name = metadata->Name;
			resolved.Document.Data = controller->GetGraphData().get();
			resolved.Document.Registry = &AnimationNodeRegistry::GetProcessRegistry();
			resolved.Document.Version = state.GetDocumentVersion();
			EditorContext& editor = context.Context;
			const EditorCommandRegistry& commands = context.Commands;
			resolved.Document.Edit = [&editor, &commands, handle](std::string_view action, const nlohmann::json& parameters) -> std::optional<nlohmann::json>
			{
				nlohmann::json withController = parameters;
				withController["controller"] = UUIDToJson(handle);
				nlohmann::json result = RunEditorCommand(editor, commands, fmt::format("animgraph.{}", action), withController);
				if (result.is_null())
					return std::nullopt;
				return result;
			};
			resolved.Controller = std::move(controller);
			return resolved;
		}

		Scene* GetScene(EditorPanelContext& context)
		{
			return context.Context.GetActiveScene().get();
		}

		// The skeleton the graph's joints and masks are shown on: the one chosen in the Bone Masks panel, else the selected
		// animator's (none: neither).
		AssetHandle FindGraphSkeletonHandle(EditorPanelContext& context, const AnimationGraphEditorState& state)
		{
			AssetHandle skeleton = state.GetMaskSkeleton();
			if (!skeleton.IsValid())
			{
				const Entity selected = context.Context.GetPrimarySelection();
				if (selected && selected.HasComponent<AnimatorComponent>())
					skeleton = selected.GetComponent<AnimatorComponent>().Skeleton;
			}
			return skeleton;
		}

		// That skeleton loaded (null: none, or not loaded yet).
		Ref<Skeleton> FindGraphSkeleton(EditorPanelContext& context, const AnimationGraphEditorState& state, Scene& scene)
		{
			const AssetHandle skeleton = FindGraphSkeletonHandle(context, state);
			AssetManagerBase* manager = scene.GetAssetManager();
			return skeleton.IsValid() && manager ? manager->GetAsset<Skeleton>(skeleton) : nullptr;
		}

		// A graph without nodes (comments aside): what "Start from the model's clips" fills.
		bool IsRootGraphEmpty(const AnimationGraphDocument& document)
		{
			return document.Data && !document.Data->Graphs.empty() && document.Data->Graphs.front().Nodes.empty();
		}

		bool PlaysController(const Entity& entity, AssetHandle controller)
		{
			return entity && entity.HasComponent<AnimatorComponent>() && entity.GetComponent<AnimatorComponent>().Controller == controller;
		}

		// Before each panel of the graph editor that shows the update draws (a command run by a panel drawn before it, such as
		// play.stop, may have released the snapshot shown): the animator the debugger shows (a newly selected one that plays
		// the controller shown, else the one before while it still does or a recording of it playing the controller is kept:
		// one the game spawned stays after it is gone) and the update the views show of it: a recorded one under review, the
		// running game's latest, or after the game stopped (or the animator went) the newest recorded one.
		void ResolveDebugging(EditorPanelContext& context, AnimationGraphEditorState& state)
		{
			EditorContext& editor = context.Context;
			Scene& scene = *editor.GetActiveScene();
			AnimationDebugger& debugger = editor.GetAnimationDebugger();
			const AssetHandle controller = state.GetController();
			const Entity selected = editor.GetPrimarySelection();
			const UUID selectedID = selected ? selected.GetUUID() : UUID::Null();
			if ((selectedID != state.GetFollowedSelection() || state.GetDebugTarget() == UUID::Null()) && PlaysController(selected, controller)
				&& selectedID != state.GetDebugTarget())
			{
				state.SetDebugTarget(selectedID);
				state.SetReviewIndex(-1);
			}
			state.SetFollowedSelection(selectedID);

			Entity target = state.GetDebugTarget() != UUID::Null() ? scene.GetEntityByUUID(state.GetDebugTarget()) : Entity();
			const AnimationDebugger::Recording* recorded = state.GetDebugTarget() != UUID::Null() ? debugger.FindRecordingEntry(state.GetDebugTarget()) : nullptr;
			if (recorded && recorded->Controller != controller)
				recorded = nullptr;
			if (!PlaysController(target, controller))
			{
				target = Entity();
				if (!recorded)
				{
					state.SetDebugTarget(UUID::Null());
					state.SetReviewIndex(-1);
				}
			}
			const AnimationGraphSnapshot* shown = nullptr;
			if (target && editor.IsPlaying())
				debugger.SetTarget(target.GetUUID());
			const Ref<AnimationGraphRecording> recording = recorded ? recorded->Updates : nullptr;
			const int32_t count = recording ? static_cast<int32_t>(recording->GetCount()) : 0;
			if (count > 0 && state.GetReviewIndex() >= 0)
				shown = &recording->Get(static_cast<uint32_t>(std::min(state.GetReviewIndex(), count - 1)));
			else if (target && editor.IsPlaying())
			{
				const AnimationSystem* system = scene.GetSystem<AnimationSystem>();
				shown = system ? system->FindGraphSnapshot(target) : nullptr;
			}
			else if (count > 0)
				shown = &recording->Get(static_cast<uint32_t>(count - 1));
			state.GetDebugView().Show(shown);
		}

	}

	AnimationGraphPanel::AnimationGraphPanel(Ref<AnimationGraphEditorState> state)
		: m_State(std::move(state))
	{
	}

	void AnimationGraphPanel::OnImGuiRender(EditorPanelContext& context)
	{
		const std::optional<ResolvedDocument> resolved = ResolveDocument(context, *m_State);
		if (!resolved)
			return;
		ResolveDebugging(context, *m_State);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		UI::PushFont(UI::EditorFont::SemiBold);
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(resolved->Name.c_str());
		ImGui::PopFont();
		// The panels around the graph, as Esoterica's graph editor docks its windows around the graph view.
		if (context.Shell)
		{
			struct SidePanel
			{
				const char* Id;
				const char* Icon;
				const char* Label;
				const char* Tooltip;
			};
			constexpr SidePanel c_SidePanels[] = {
				{ AnimationGraphPanels::c_Parameters, Icons::SlidersHorizontal, "Parameters", "The graph's parameters and their preview values" },
				{ AnimationGraphPanels::c_Properties, Icons::SquarePen, "Properties", "The properties of the selected node, state or transition" },
				{ AnimationGraphPanels::c_Validation, Icons::CircleAlert, "Validation", "What keeps the graph from compiling, linked to the nodes" },
				{ AnimationGraphPanels::c_BoneMasks, Icons::Bone, "Bone masks", "The graph's bone masks on a skeleton" },
				{ AnimationGraphPanels::c_Debugger, Icons::Bug, "Debugger", "The selected animator's updates in the running game: recorder, live parameters, tasks, events" } };
			for (const SidePanel& panel : c_SidePanels)
			{
				ImGui::SameLine();
				if (UI::ToolbarButton(fmt::format("AnimationGraph.Show.{}", panel.Id).c_str(), panel.Icon, panel.Label, panel.Tooltip))
					context.Shell->ShowPanel(panel.Id);
			}
		}
		const std::string& problem = resolved->Controller->GetGraphProblem();
		// A graph whose Result takes no pose yet (a new one) is not broken: it says what to do next.
		if (!problem.empty() && IsAwaitingRootPose(*resolved->Document.Data))
			UI::Banner("AnimationGraph.Problem", Icons::Info, "Connect a pose to Result", colors.Info);
		else if (!problem.empty())
			UI::Banner("AnimationGraph.Problem", Icons::TriangleAlert, fmt::format("The graph does not compile: {}", problem), colors.Warning);
		if (m_StrafeHelp.IsFollowing(m_State->GetController()))
		{
			// Updated here: the hint, which stays until the character is seen to strafe, would say the opposite. What the person then
			// does is still to say.
			m_StrafeHelp.Draw(context, "AnimationGraph.Strafe", m_State->GetController());
		}
		else if (context.Context.GetMovementHint().IsShown(m_State->GetController(), resolved->Controller->GetGraphData()))
		{
			UI::Banner("AnimationGraph.AlwaysTurns", Icons::Footprints, "The character always turns to where it walks, so its steps to the side and back can never show. "
				"They show once its script moves it without turning it, for example while it aims", colors.Info);
			m_StrafeHelp.Draw(context, "AnimationGraph.Strafe", m_State->GetController());
		}
		if (IsRootGraphEmpty(resolved->Document))
			DrawStartFromClips(context, resolved->Document);
		// A Clip node's menu offers its clip, or that of the clip setup it names.
		if (context.Shell)
		{
			m_View.GetCanvas().SetAssetMenu([&context](AssetHandle asset)
			{
				EditorAssetManager* assets = context.Context.GetAssetManager();
				if (!assets)
					return;
				if (assets->GetAssetType(asset) == AssetType::AnimationClipSetup)
				{
					const Ref<AnimationClipSetup> setup = assets->GetAsset<AnimationClipSetup>(asset);
					asset = setup ? setup->GetData().Clip : UUID::Null();
				}
				if (assets->GetAssetType(asset) != AssetType::AnimationClip)
					return;
				BlenderActions::DrawClipItems(context.Context, *context.Shell, asset, "AnimationGraph.Menu");
				ImGui::Separator();
			});
		}
		m_View.Draw(*m_State, resolved->Document);
		m_View.GetCanvas().SetAssetMenu({});
	}

	const AnimationGraphPanel::StartClips& AnimationGraphPanel::GetStartClips(EditorPanelContext& context)
	{
		EditorAssetManager* assets = context.Context.GetAssetManager();
		const AssetHandle skeleton = FindGraphSkeletonHandle(context, *m_State);
		const uint64_t changeVersion = assets ? assets->GetChangeVersion() : 0;
		if (m_StartClips.Skeleton == skeleton && m_StartClips.ChangeVersion == changeVersion)
			return m_StartClips;
		m_StartClips = { skeleton, changeVersion, {}, {} };
		const std::optional<AssetMetadata> skeletonMetadata = assets && skeleton.IsValid() ? assets->GetMetadata(skeleton) : std::nullopt;
		if (!skeletonMetadata || !skeletonMetadata->IsSubAsset())
			return m_StartClips;
		const std::optional<AssetMetadata> model = assets->GetMetadata(skeletonMetadata->Parent);
		if (!model)
			return m_StartClips;
		m_StartClips.Model = model->Name.empty() ? model->Path : model->Name;
		for (const AssetHandle subAsset : assets->GetImportInfo(model->Handle).SubAssets)
		{
			const std::optional<AssetMetadata> metadata = assets->GetMetadata(subAsset);
			if (metadata && metadata->Type == AssetType::AnimationClip)
				m_StartClips.Clips.push_back({ subAsset, metadata->Name.empty() ? metadata->SubAssetKey : metadata->Name });
		}
		return m_StartClips;
	}

	nlohmann::json AnimationGraphPanel::MakeClipStateMachine(std::span<const ModelClip> clips, const glm::vec2& result)
	{
		// The canvas units between states, and from the machine to the Result (a node's width and a gap).
		constexpr float c_StateSpacing = 240.0f;
		constexpr float c_MachineOffset = 320.0f;
		nlohmann::json states = nlohmann::json::array();
		std::vector<std::string> names;
		for (size_t index = 0; index < clips.size(); index++)
		{
			// State names are unique in their machine (what IAnimatorControl::Play names): a repeated clip name gets a number.
			std::string name = clips[index].Name.empty() ? std::string("Clip") : clips[index].Name;
			name = name.substr(0, AnimationGraphData::c_MaxNameLength);
			const std::string base = name;
			for (int suffix = 2; std::find(names.begin(), names.end(), name) != names.end(); suffix++)
				name = fmt::format("{}{}", base, suffix);
			names.push_back(name);
			// Ids are the paste's own (it gives them fresh ones); any id of the document's form will do.
			const std::string state = fmt::format("State{}", index);
			const std::string node = fmt::format("Clip{}", index);
			states.push_back({ { "Id", state }, { "Name", name },
				{ "Position", { static_cast<float>(index % 4) * c_StateSpacing, static_cast<float>(index / 4) * c_StateSpacing * 0.5f } },
				{ "Graph", { { "Nodes", { { { "Id", node }, { "Name", name }, { "Type", "Clip" }, { "Position", { 0.0f, 0.0f } },
					{ "Properties", { { "Clip", UUIDToJson(clips[index].Clip) } } } } } },
					{ "Links", { { { "From", node }, { "Pin", "Pose" }, { "To", AnimationGraphData::c_ResultNode } } } } } } });
		}
		const nlohmann::json machine = { { "Id", "Machine" }, { "Name", "Clips" }, { "Type", "StateMachine" },
			{ "Position", { result.x - c_MachineOffset, result.y } },
			{ "StateMachine", { { "EntryState", "State0" }, { "States", std::move(states) }, { "Transitions", nlohmann::json::array() } } } };
		return { { "Nodes", { machine } },
			{ "Links", { { { "From", "Machine" }, { "Pin", "Pose" }, { "To", AnimationGraphData::c_ResultNode } } } } };
	}

	void AnimationGraphPanel::DrawStartFromClips(EditorPanelContext& context, const AnimationGraphDocument& document)
	{
		const StartClips& start = GetStartClips(context);
		std::string tooltip;
		if (start.Model.empty())
			tooltip = "Select an entity with an Animator (or choose a skeleton in the Bone Masks panel): its model's clips make the states";
		else if (start.Clips.empty())
			tooltip = fmt::format("{} has no animation clips", start.Model);
		else
			tooltip = fmt::format("A state machine with a state playing each of {}'s {} clips, linked to Result", start.Model, start.Clips.size());
		UI::ButtonStyle style;
		style.Enabled = !start.Clips.empty() && !context.Context.IsPlaying() && static_cast<bool>(document.Edit);
		if (!UI::ActionButton("AnimationGraph.StartFromClips", Icons::Film, "Start from the model's clips", tooltip.c_str(), style))
			return;
		// One paste of the whole machine with its link to Result: one undo step.
		const glm::vec2 result = document.Data->Graphs.front().ResultPosition;
		if (!document.Edit("paste", { { "data", MakeClipStateMachine(start.Clips, result) } }))
			ST_WARN("Start from the model's clips: the graph refused the state machine");
	}

	void AnimationGraphParametersPanel::OnImGuiRender(EditorPanelContext& context)
	{
		const std::optional<ResolvedDocument> resolved = ResolveDocument(context, *m_State);
		Scene* scene = GetScene(context);
		if (!resolved || !scene)
		{
			m_Preview.Stop(context.Context);
			return;
		}
		m_Preview.DrawControls(context.Context);
		m_View.Draw(*m_State, resolved->Document, *scene);
		// After the view, which brought the preview values up to the document's parameters.
		m_Preview.Update(context.Context, *m_State, m_State->GetController());
	}

	void AnimationGraphParametersPanel::OnClosed(EditorPanelContext& context)
	{
		m_Preview.Stop(context.Context);
	}

	void AnimationGraphPropertiesPanel::OnImGuiRender(EditorPanelContext& context)
	{
		const std::optional<ResolvedDocument> resolved = ResolveDocument(context, *m_State);
		Scene* scene = GetScene(context);
		if (resolved && scene)
			m_View.Draw(*m_State, resolved->Document, *scene, FindGraphSkeleton(context, *m_State, *scene));
	}

	void AnimationGraphValidationPanel::OnImGuiRender(EditorPanelContext& context)
	{
		if (const std::optional<ResolvedDocument> resolved = ResolveDocument(context, *m_State))
			m_View.Draw(*m_State, resolved->Document);
	}

	void AnimationGraphDebuggerPanel::OnImGuiRender(EditorPanelContext& context)
	{
		if (!ResolveDocument(context, *m_State))
			return;
		ResolveDebugging(context, *m_State);
		m_View.Draw(context, *m_State);
	}

	void AnimationBoneMasksPanel::OnImGuiRender(EditorPanelContext& context)
	{
		const std::optional<ResolvedDocument> resolved = ResolveDocument(context, *m_State);
		Scene* scene = GetScene(context);
		if (!resolved || !scene)
		{
			m_State->GetBoneMaskOverlay().Enabled = false;
			return;
		}
		// What the Scene view colors: the selected animator moves while the game plays or a preview poses it.
		const Entity selected = context.Context.GetPrimarySelection();
		AnimationBoneMaskPose pose = AnimationBoneMaskPose::None;
		if (selected && selected.HasComponent<AnimatorComponent>())
		{
			const AnimationPreview* preview = context.Context.FindAnimationPreview();
			const bool previewed = preview && preview->GetStatus(selected) != AnimationPreview::Status::None;
			pose = context.Context.IsPlaying() || previewed ? AnimationBoneMaskPose::Moving : AnimationBoneMaskPose::Still;
		}
		m_View.Draw(*m_State, resolved->Document, *scene, FindGraphSkeleton(context, *m_State, *scene), pose);
	}

	void AnimationBoneMasksPanel::OnHidden(EditorPanelContext&)
	{
		m_State->GetBoneMaskOverlay().Enabled = false;
	}

}
