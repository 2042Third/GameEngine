#include "UI/UseForMovement.h"

#include "Editor/AnimationGraphEdit.h"
#include "Editor/Blender/BlenderBridge.h"
#include "Editor/ClipMotion.h"
#include "Editor/EditorContext.h"
#include "Editor/LocomotionStart.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Strata
{

	namespace
	{

		using AnimationGraphMovement::Purpose;

		constexpr float c_WidthInFontSizes = 32.0f;
		constexpr double c_CopiedSeconds = 1.5;

		struct PurposeChoice
		{
			Purpose As;
			const char* Label;
			const char* Hint;
		};
		constexpr std::array<PurposeChoice, 4> c_Purposes = { {
			{ Purpose::Moving, "Moving", "Plays while the character moves the way its feet step." },
			{ Purpose::Staying, "A state it stays in", "Plays while a switch is on: a dance over and over. Sitting down plays once, and the character stays down." },
			{ Purpose::Once, "Something it does once", "Plays when a trigger is set, and the character goes on as before: a kick, a hit." },
			{ Purpose::Gesture, "A gesture on the upper body", "Plays when a trigger is set, whatever the legs do: a wave while it walks." }
		} };

		// "Kick plays once when the trigger Kick is set, then the character goes back to Move."
		std::string DescribeStart(Purpose purpose, const nlohmann::json& clip)
		{
			const std::string name = clip.value("name", std::string());
			const std::string parameter = clip.value("parameter", std::string());
			const std::string returns = clip.value("returns", std::string());
			if (returns.empty())
				return fmt::format("{} is what the character starts with now.", name);
			if (purpose == Purpose::Gesture)
				return fmt::format("{} plays on the upper body when the trigger {} is set, over whatever else the character does.", name, parameter);
			if (purpose == Purpose::Staying)
			{
				if (!clip.value("loops", true))
					return fmt::format("{} plays once and the character stays in its last pose while the switch {} is on, then it goes back to {}.", name, parameter, returns);
				return fmt::format("{} plays over and over while the switch {} is on, then the character goes back to {}.", name, parameter, returns);
			}
			return fmt::format("{} plays once when the trigger {} is set, then the character goes back to {}.", name, parameter, returns);
		}

		// What a clip that does not step is most likely for, by the words of its name.
		Purpose GuessPurpose(const std::string& clip)
		{
			std::string name = StringUtils::ToLower(Utils::PascalCaseToDisplayName(clip));
			std::replace_if(name.begin(), name.end(), [](unsigned char character) { return character < 'a' || character > 'z'; }, ' ');
			const auto hasWord = [&name](std::string_view start) { return StringUtils::StartsWith(name, start) || name.find(fmt::format(" {}", start)) != std::string::npos; };
			constexpr std::array<std::string_view, 6> c_Gestures = { "wave", "waving", "nod", "point", "salute", "clap" };
			constexpr std::array<std::string_view, 9> c_States = { "danc", "sit", "crouch", "idle", "lying", "lie", "sleep", "kneel", "guard" };
			if (std::any_of(c_Gestures.begin(), c_Gestures.end(), hasWord))
				return Purpose::Gesture;
			return std::any_of(c_States.begin(), c_States.end(), hasWord) ? Purpose::Staying : Purpose::Once;
		}

		// "A, B and C".
		std::string Join(const std::vector<std::string>& parts)
		{
			std::string text;
			for (size_t index = 0; index < parts.size(); index++)
				text += (index == 0 ? "" : index + 1 < parts.size() ? ", " : " and ") + parts[index];
			return text;
		}

		std::vector<std::string> ReadTexts(const nlohmann::json& value, const char* name)
		{
			std::vector<std::string> texts;
			if (const auto list = value.find(name); list != value.end() && list->is_array())
			{
				for (const nlohmann::json& text : *list)
					texts.push_back(text.get<std::string>());
			}
			return texts;
		}

		// "StrafeLeft plays while the character moves left and StrafeRight while it moves right, in place of StepLeft and StepRight."
		std::string DescribePlaces(const nlohmann::json& clips)
		{
			std::vector<std::string> places;
			std::vector<std::string> replaced;
			for (const nlohmann::json& clip : clips)
			{
				places.push_back(fmt::format("{} {}while {} moves {}", clip.value("name", std::string()), places.empty() ? "plays " : "", places.empty() ? "the character" : "it",
					clip.value("direction", std::string("forward"))));
				if (const std::string other = clip.value("replaces", std::string()); !other.empty())
					replaced.push_back(other);
			}
			return Join(places) + (replaced.empty() ? "" : ", in place of " + Join(replaced)) + ".";
		}

		// The mirrored one of a clip, or the clip it is the mirror image of; null for every other clip.
		AssetHandle FindOtherSide(const EditorAssetManager& assets, AssetHandle clip)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(clip);
			const std::optional<nlohmann::json> record = metadata && metadata->IsSubAsset() ? assets.GetImportRecord(metadata->Parent) : std::nullopt;
			if (!record || !metadata->SubAssetKey.starts_with(ModelClipFile::c_SubAssetPrefix))
				return UUID::Null();
			// A draft goes another way than the walk it is made from: no other side of it.
			const auto isMirror = [&record](const std::string& key) { return GltfImporter::FindClipOrigin(*record, key) == ModelClipOrigin::Mirror; };
			if (const std::string source = GltfImporter::FindClipSource(*record, metadata->SubAssetKey); !source.empty() && isMirror(metadata->SubAssetKey))
			{
				const AssetHandle handle = DeriveSubAssetHandle(metadata->Parent, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, source));
				return assets.IsHandleValid(handle) ? handle : UUID::Null();
			}
			const std::string_view key = std::string_view(metadata->SubAssetKey).substr(ModelClipFile::c_SubAssetPrefix.size());
			for (const AssetHandle other : assets.GetImportInfo(metadata->Parent).SubAssets)
			{
				const std::optional<AssetMetadata> mirrored = assets.GetMetadata(other);
				if (mirrored && mirrored->Type == AssetType::AnimationClip && isMirror(mirrored->SubAssetKey)
					&& GltfImporter::FindClipSource(*record, mirrored->SubAssetKey) == key)
					return other;
			}
			return UUID::Null();
		}

		// Whether a graph moves with a clip, itself or through a clip setup.
		bool MovesWith(const AnimationGraphData& data, AssetHandle clip)
		{
			const std::vector<AnimationGraphMovement::Step> steps = AnimationGraphMovement::FindSteps(data);
			return std::any_of(steps.begin(), steps.end(), [clip](const AnimationGraphMovement::Step& step)
			{
				if (step.Clip == clip)
					return true;
				const Ref<AnimationClipSetup> setup = AssetManager::GetAssetType(step.Clip) == AssetType::AnimationClipSetup
					? AssetManager::LoadAssetSync<AnimationClipSetup>(step.Clip) : nullptr;
				return setup && setup->GetData().Clip == clip;
			});
		}

		void PlaceButtons(float width, std::initializer_list<const char*> labels)
		{
			float buttons = 0.0f;
			for (const char* label : labels)
				buttons += UI::DialogButtonWidth(label) + (buttons > 0.0f ? ImGui::GetStyle().ItemSpacing.x : 0.0f);
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(width - buttons, 0.0f));
		}

	}

	namespace UseForMovement
	{

		std::string GetTooltip(std::string_view disabled)
		{
			return !disabled.empty() ? fmt::format("It cannot move a character. {}", disabled)
				: std::string("Play it while the character moves the way its feet step: puts it into the animation graph of the character in the scene (animgraph.useClip)");
		}

		Stepping FindStepping(EditorContext& context, AssetHandle model, std::span<const AssetHandle> clips)
		{
			Stepping stepping;
			const EditorAssetManager* assets = context.GetAssetManager();
			for (const AssetHandle clip : assets ? clips : std::span<const AssetHandle>())
			{
				const std::optional<AssetMetadata> metadata = assets->GetMetadata(clip);
				const std::optional<ClipMotion> motion = metadata ? ClipMotion::Find(*assets, clip) : std::nullopt;
				if (!motion)
					continue;
				if (motion->Facts)
				{
					stepping.Clips.push_back(clip);
					continue;
				}
				const std::string_view key = metadata->SubAssetKey;
				if (stepping.Reason.empty() && key.starts_with(ModelClipFile::c_SubAssetPrefix)
					&& BlenderBridge::NewClip::IsStep(context.GetBlenderBridge().GetUse(model, key.substr(ModelClipFile::c_SubAssetPrefix.size()))))
				{
					stepping.Reason = fmt::format("{}: {}", metadata->Name, motion->Reason);
				}
			}
			if (!stepping.Clips.empty())
				stepping.Reason.clear();
			return stepping;
		}

		void DrawButton(EditorPanelContext& context, std::string_view key, std::span<const AssetHandle> clips, std::string_view disabled)
		{
			UI::ButtonStyle style;
			style.Enabled = !clips.empty() && context.Context.GetAssetManager() && context.Shell && disabled.empty();
			if (UI::ToolbarButton(std::string(key).c_str(), Icons::Footprints, "Use for Movement", GetTooltip(disabled).c_str(), style))
				context.Shell->ShowUseForMovement(std::vector<AssetHandle>(clips.begin(), clips.end()));
		}

	}

	void UseForMovementDialog::Open(std::vector<AssetHandle> clips)
	{
		*this = UseForMovementDialog();
		m_Clips = std::move(clips);
		m_OpenRequested = !m_Clips.empty();
	}

	void UseForMovementDialog::OpenUse(AssetHandle clip)
	{
		*this = UseForMovementDialog();
		m_Clips = { clip };
		m_Asking = true;
		m_OpenRequested = clip.IsValid();
	}

	void UseForMovementDialog::StartAsking(EditorPanelContext& context)
	{
		const EditorAssetManager& assets = *context.Context.GetAssetManager();
		const AssetHandle clip = m_Clips.front();
		const std::optional<AssetMetadata> metadata = assets.GetMetadata(clip);
		const std::optional<ClipMotion> motion = ClipMotion::Measure(assets, clip);
		if (!metadata || !motion)
		{
			m_Result = "The clip could not be loaded.";
			return;
		}
		m_ClipName = metadata->Name;
		m_CannotMove = motion->Facts ? std::string() : motion->Reason;
		// What New Animation was told, else what its feet say.
		const std::string_view key = metadata->SubAssetKey;
		const std::string use = metadata->IsSubAsset() && key.starts_with(ModelClipFile::c_SubAssetPrefix)
			? context.Context.GetBlenderBridge().GetUse(metadata->Parent, key.substr(ModelClipFile::c_SubAssetPrefix.size())) : std::string();
		m_Purpose = m_CannotMove.empty() ? Purpose::Moving : use == "loop" ? Purpose::Staying : GuessPurpose(m_ClipName);
		Start(context);
		if (!m_Choices.empty())
			Choose(context, 0);
	}

	void UseForMovementDialog::Choose(EditorPanelContext& context, size_t choice)
	{
		m_Choice = choice;
		m_Problem.clear();
		const AssetHandle controller = m_Choices[choice];
		m_Target = DescribeTarget(context.Context, controller);
		if (!m_ParameterTyped)
		{
			const Ref<AnimationController> graph = AssetManager::LoadAssetSync<AnimationController>(controller);
			const Ref<const AnimationGraphData> data = graph ? graph->GetGraphData() : nullptr;
			const std::string name = AnimationGraphEdit::MakeName(m_ClipName);
			m_Parameter = name;
			for (int number = 2; data && data->FindParameter(m_Parameter) >= 0; number++)
				m_Parameter = fmt::format("{}{}", name, number);
		}
		m_Joints.clear();
		const Ref<Scene>& scene = context.Context.GetEditScene();
		const Entity character = scene ? AnimationGraphMovement::FindCharacter(*scene, controller) : Entity();
		const Ref<Skeleton> skeleton = character ? AssetManager::LoadAssetSync<Skeleton>(character.GetComponent<AnimatorComponent>().Skeleton) : nullptr;
		if (skeleton && AnimationGraphMovement::FindUpperBody(*skeleton) == c_NoJoint)
			m_Joints.assign(skeleton->GetJointNames().begin(), skeleton->GetJointNames().end());
		if (std::find(m_Joints.begin(), m_Joints.end(), m_Joint) == m_Joints.end())
			m_Joint.clear();
	}

	std::string UseForMovementDialog::DescribeTarget(EditorContext& context, AssetHandle controller) const
	{
		const EditorAssetManager& assets = *context.GetAssetManager();
		const std::optional<AssetMetadata> graph = assets.GetMetadata(controller);
		const Ref<Scene>& scene = context.GetEditScene();
		const Entity character = scene ? AnimationGraphMovement::FindCharacter(*scene, controller) : Entity();
		if (!graph || !character)
			return {};
		std::string target = fmt::format("On {}, in the graph {}.", character.GetName(), graph->Name);
		const AssetHandle clip = m_Clips.front();
		if (ClipMotion::FindSkeleton(assets, clip) != character.GetComponent<AnimatorComponent>().Skeleton)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(clip);
			const std::optional<AssetMetadata> model = metadata && metadata->IsSubAsset() ? assets.GetMetadata(metadata->Parent) : std::nullopt;
			target += fmt::format(" The clip is another model's{}: it moves the bones that have the same names.", model ? fmt::format(", {}", model->Name) : std::string());
		}
		return target;
	}

	void UseForMovementDialog::DrawTarget(float width) const
	{
		if (m_Target.empty())
			return;
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
		ImGui::TextUnformatted(m_Target.c_str());
		ImGui::PopStyleColor();
		ImGui::PopFont();
		ImGui::PopTextWrapPos();
		UI::ItemProbe::Record("UseClip.Target", true, 0, m_Target);
	}

	bool UseForMovementDialog::UseAsked(EditorPanelContext& context)
	{
		const AssetHandle controller = m_Choices[std::min(m_Choice, m_Choices.size() - 1)];
		if (m_Purpose == Purpose::Moving)
			return Use(context, controller);
		nlohmann::json parameters = { { "controller", UUIDToJson(controller) }, { "clips", nlohmann::json::array({ UUIDToJson(m_Clips.front()) }) },
			{ "as", AnimationGraphMovement::PurposeToString(m_Purpose) }, { "parameter", m_Parameter } };
		if (m_Purpose == Purpose::Gesture && !m_Joints.empty())
			parameters["joint"] = m_Joint;
		const nlohmann::json value = RunUseClip(context, parameters);
		if (!value.is_object() || value["clips"].empty())
			return false;
		m_Used = controller;
		const nlohmann::json& clip = value["clips"][0];
		m_Result = DescribeStart(m_Purpose, clip);
		m_Node = clip.value("node", std::string());
		m_Script = value.value("script", std::string());
		m_Mover = {};
		m_Notes.clear();
		m_Details = { fmt::format("It has the state '{}'", clip.value("state", std::string())) };
		ReadAnswer(value);
		return true;
	}

	nlohmann::json UseForMovementDialog::RunUseClip(EditorPanelContext& context, const nlohmann::json& parameters)
	{
		constexpr const char* c_Command = "animgraph.useClip";
		if (!m_Asking)
			return RunEditorCommand(context.Context, context.Commands, c_Command, parameters);
		const std::optional<std::string> waiting = context.Commands.DescribeAssetScanWait(context.Context, c_Command);
		const EditorCommandResult result = waiting ? EditorCommandResult::Fail(fmt::format("Not yet: {}", *waiting))
			: context.Commands.Execute(context.Context, c_Command, parameters, CommandOrigin { CommandSource::UI });
		m_Problem = result.Success ? std::string() : result.Error;
		if (!result.Success)
			ST_WARN("{}: {}", c_Command, m_Problem);
		return result.Success ? result.Value : nlohmann::json();
	}

	void UseForMovementDialog::ReadAnswer(const nlohmann::json& value)
	{
		const bool compiles = value.value("compiles", true);
		m_Plays = value.value("reached", true) && compiles;
		if (!compiles)
			m_Notes.push_back(fmt::format("The graph does not compile yet: {}", value.value("problem", std::string())));
		for (std::string& note : ReadTexts(value, "notes"))
			m_Notes.push_back(std::move(note));
		for (std::string& detail : ReadTexts(value, "details"))
			m_Details.push_back(std::move(detail));
	}

	void UseForMovementDialog::Start(EditorPanelContext& context)
	{
		m_Choices = AnimationGraphMovement::FindControllers(context.Context, m_Clips.front());
		if (m_Choices.empty())
		{
			const EditorAssetManager& assets = *context.Context.GetAssetManager();
			m_Model = LocomotionStart::FindModelWithClips(assets, ClipMotion::FindSkeleton(assets, m_Clips.front()));
			m_Result = m_Model.IsValid() ? "No character in the scene has an animation graph and a skeleton with this clip's joints. Make It Walk makes the first one from this model's clips: "
				"the character stands, walks, runs and steps with them."
				: "No character in the scene has an animation graph and a skeleton with this clip's joints. Place this model's character, or choose a graph (.stanimator) as the Controller "
				"of its Animator.";
		}
	}

	void UseForMovementDialog::AddOtherSides(EditorPanelContext& context, AssetHandle controller)
	{
		m_OtherSide = UUID::Null();
		const EditorAssetManager& assets = *context.Context.GetAssetManager();
		const Ref<AnimationController> graph = AssetManager::LoadAssetSync<AnimationController>(controller);
		if (!graph || !graph->GetGraphData())
			return;
		const AnimationGraphData& data = *graph->GetGraphData();
		for (size_t index = 0, count = m_Clips.size(); index < count; index++)
		{
			const AssetHandle other = FindOtherSide(assets, m_Clips[index]);
			if (!other.IsValid() || std::find(m_Clips.begin(), m_Clips.end(), other) != m_Clips.end())
				continue;
			const std::optional<ClipMotion> motion = ClipMotion::Measure(assets, other);
			const glm::vec2 way = motion && motion->Facts ? AnimationGraphMovement::GetBlendPoint(motion->Facts->GroundVelocity, 1.0f) : glm::vec2(0.0f);
			if (way.x == 0.0f)
				continue;
			if (!AnimationGraphMovement::StepsToward(data, way))
			{
				m_Clips.push_back(other);
			}
			else if (!MovesWith(data, other))
			{
				m_OtherSide = other;
				m_OtherSideName = motion->Name;
			}
		}
	}

	bool UseForMovementDialog::Use(EditorPanelContext& context, AssetHandle controller)
	{
		AddOtherSides(context, controller);
		nlohmann::json list = nlohmann::json::array();
		for (const AssetHandle clip : m_Clips)
			list.push_back(UUIDToJson(clip));
		const nlohmann::json value = RunUseClip(context, { { "controller", UUIDToJson(controller) }, { "clips", std::move(list) }, { "as", "Moving" } });
		if (!value.is_object())
			return false;
		const nlohmann::json& clips = value["clips"];
		m_Used = controller;
		m_Target = DescribeTarget(context.Context, controller);
		m_Result = DescribePlaces(clips);
		m_Notes.clear();
		m_Details.clear();
		m_Aside = false;
		for (const nlohmann::json& clip : clips)
		{
			m_Aside |= clip.value("direction", std::string("forward")) != "forward";
			m_Details.push_back(fmt::format("{} plays at {:.2f} times its own speed", clip.value("name", std::string()), clip.value("playingSpeed", 1.0f)));
		}
		m_Node = clips.empty() ? std::string() : clips[0].value("node", std::string());
		m_Mover = {};
		if (const Ref<Scene>& scene = context.Context.GetEditScene(); scene && value.value("slides", false))
			m_Mover = AnimationGraphMovement::FindScriptReach(*scene, AnimationGraphMovement::FindCharacter(*scene, controller));

		const char* subject = clips.size() == 1 ? "It is" : "They are";
		const std::string state = value.value("state", std::string());
		const bool reached = value.value("reached", true);
		if (!reached)
			m_Notes.push_back(fmt::format("{} in the state '{}', which plays once a transition leads there: draw one to it in the graph", subject, state));
		else if (!state.empty())
			m_Details.push_back(fmt::format("{} part of the state '{}' now", subject, state));
		ReadAnswer(value);
		return true;
	}

	void UseForMovementDialog::Draw(EditorPanelContext& context)
	{
		if (m_OpenRequested)
		{
			m_OpenRequested = false;
			if (!context.Context.GetAssetManager() || !context.Shell)
				return;
			if (m_Asking)
				StartAsking(context);
			else
				Start(context);
			// A single graph needs no question. A failure is in a toast, and there is nothing to show.
			if (!m_Asking && m_Choices.size() == 1 && !Use(context, m_Choices.front()))
				return;
			UI::OpenModal(c_Popup);
		}
		bool open = true;
		m_Open = UI::BeginModal(c_Popup, m_Purpose == Purpose::Moving && !m_Asking ? "Use for Movement" : "Use the Clip", &open);
		if (!m_Open)
			return;
		// Not the Escape that closes the dialog of the lines, which is over this one.
		const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false) && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
		if (!open || escape || !context.Context.GetAssetManager() || !context.Shell)
			ImGui::CloseCurrentPopup();
		else if (m_Asking && m_Result.empty())
			DrawQuestion(context, ImGui::GetFontSize() * c_WidthInFontSizes);
		else if (m_Result.empty())
			DrawChoice(context);
		else
			DrawResult(context, ImGui::GetFontSize() * c_WidthInFontSizes);
		UI::EndModal();
	}

	void UseForMovementDialog::DrawChoice(EditorPanelContext& context)
	{
		ImGui::TextUnformatted("In which graph?");
		for (const AssetHandle controller : m_Choices)
		{
			const std::optional<AssetMetadata> metadata = context.Context.GetAssetManager()->GetMetadata(controller);
			const std::string name = metadata ? metadata->Name : controller.ToString();
			ImGui::PushID(static_cast<int>(static_cast<uint64_t>(controller)));
			const bool chosen = ImGui::Selectable(name.c_str(), false, ImGuiSelectableFlags_NoAutoClosePopups);
			UI::ItemProbe::Record(fmt::format("UseForMovement.Controller.{}", name));
			ImGui::PopID();
			if (!chosen)
				continue;
			if (!Use(context, controller))
				ImGui::CloseCurrentPopup();
			return;
		}
	}

	void UseForMovementDialog::DrawQuestion(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		ImGui::TextUnformatted(fmt::format("What is {} for?", m_ClipName).c_str());
		DrawTarget(width);
		ImGui::Spacing();
		for (const PurposeChoice& choice : c_Purposes)
		{
			const bool possible = choice.As != Purpose::Moving || m_CannotMove.empty();
			ImGui::BeginDisabled(!possible);
			if (ImGui::RadioButton(choice.Label, m_Purpose == choice.As))
			{
				m_Purpose = choice.As;
				m_Problem.clear();
			}
			UI::ItemProbe::Record(fmt::format("UseClip.As.{}", AnimationGraphMovement::PurposeToString(choice.As)), possible, 0, m_Purpose == choice.As ? "Chosen" : "");
			ImGui::Indent(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::TextUnformatted(possible ? choice.Hint : UseForMovement::GetTooltip(m_CannotMove).c_str());
			ImGui::PopStyleColor();
			ImGui::PopFont();
			ImGui::Unindent(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
			ImGui::EndDisabled();
			ImGui::Spacing();
		}
		ImGui::PopTextWrapPos();
		// The fields stay in place, so that the dialog does not jump with the choice.
		const bool named = m_Purpose != Purpose::Moving;
		ImGui::BeginDisabled(!named);
		if (UI::TextField("UseClip.Parameter", m_Purpose == Purpose::Staying ? "The switch that starts it (a Bool of the graph)" : "The trigger that starts it", m_Parameter, "Kick", width))
		{
			m_ParameterTyped = true;
			m_Problem.clear();
		}
		const bool submitted = ImGui::IsItemDeactivated() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
		ImGui::EndDisabled();
		const bool asksJoint = m_Purpose == Purpose::Gesture && !m_Joints.empty();
		if (asksJoint)
		{
			ImGui::Spacing();
			ImGui::TextUnformatted("The bone its upper body begins with (the names do not say it)");
			ImGui::SetNextItemWidth(width);
			const bool open = ImGui::BeginCombo("##UseClip.Joint", m_Joint.empty() ? "Choose a bone" : m_Joint.c_str());
			for (const std::string& joint : open ? m_Joints : std::vector<std::string>())
			{
				if (ImGui::Selectable(joint.c_str(), joint == m_Joint))
				{
					m_Joint = joint;
					m_Problem.clear();
				}
				UI::ItemProbe::Record(fmt::format("UseClip.Joint.{}", joint));
			}
			if (open)
				ImGui::EndCombo();
			UI::ItemProbe::Record("UseClip.Joint", true, 0, m_Joint);
		}
		if (m_Choices.size() > 1)
		{
			const auto getName = [&](size_t choice)
			{
				const std::optional<AssetMetadata> metadata = context.Context.GetAssetManager()->GetMetadata(m_Choices[choice]);
				return metadata ? metadata->Name : m_Choices[choice].ToString();
			};
			ImGui::Spacing();
			ImGui::TextUnformatted("In the graph");
			ImGui::SetNextItemWidth(width);
			const std::string chosen = getName(m_Choice);
			const bool open = ImGui::BeginCombo("##UseClip.Controller", chosen.c_str());
			for (size_t choice = 0; open && choice < m_Choices.size(); choice++)
			{
				ImGui::PushID(static_cast<int>(choice));
				if (ImGui::Selectable(getName(choice).c_str(), choice == m_Choice))
					Choose(context, choice);
				UI::ItemProbe::Record(fmt::format("UseClip.Controller.{}", getName(choice)));
				ImGui::PopID();
			}
			if (open)
				ImGui::EndCombo();
			UI::ItemProbe::Record("UseClip.Controller", true, 0, chosen);
		}
		ImGui::Spacing();
		if (!m_Problem.empty())
		{
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
			ImGui::TextUnformatted(m_Problem.c_str());
			ImGui::PopStyleColor();
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record("UseClip.Problem", true, 0, m_Problem);
			if (UI::LinkButton("UseClip.ShowGraph", "Show the Graph", Icons::ArrowRight))
			{
				context.Shell->ShowAnimationGraph(m_Choices[m_Choice], {});
				ImGui::CloseCurrentPopup();
			}
			ImGui::Spacing();
		}
		PlaceButtons(width, { "Cancel", "Use It" });
		if (UI::DialogButton("UseClip.Cancel", "Cancel"))
			ImGui::CloseCurrentPopup();
		ImGui::SameLine();
		const bool ready = !named || (!m_Parameter.empty() && (!asksJoint || !m_Joint.empty()));
		if (UI::DialogButton("UseClip.Confirm", "Use It", true, ready) || (submitted && ready))
			m_Asking = !UseAsked(context); // After a failure something else may be chosen
	}

	void UseForMovementDialog::DrawResult(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const bool used = m_Used.IsValid();
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		ImGui::TextUnformatted(m_Result.c_str());
		UI::ItemProbe::Record("UseForMovement.Result", true, 0, m_Result);
		if (used)
			DrawTarget(width);

		for (size_t index = 0; index < m_Notes.size(); index++)
		{
			ImGui::Spacing();
			const std::string text = fmt::format("{}  {}", Icons::TriangleAlert, m_Notes[index]);
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
			ImGui::TextUnformatted(text.c_str());
			ImGui::PopStyleColor();
			UI::ItemProbe::Record(fmt::format("UseForMovement.Note.{}", index), true, 0, m_Notes[index]);
		}
		if (m_Mover.ID.IsValid())
		{
			if (UI::LinkButton("UseForMovement.SelectMover", fmt::format("Select {}", m_Mover.Entity).c_str(), Icons::MousePointerClick, "Closes this and shows its script's fields in the Inspector"))
			{
				context.Context.Select(m_Mover.ID);
				ImGui::CloseCurrentPopup();
			}
		}
		if (!m_Script.empty())
		{
			ImGui::Spacing();
			ImGui::TextUnformatted("Lines for the character's script that start it:");
			UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
			ImGui::TextUnformatted(m_Script.c_str());
			ImGui::PopFont();
			UI::ItemProbe::Record("UseForMovement.Script", true, 0, m_Script);
			const bool copied = ImGui::GetTime() < m_CopiedUntil;
			if (UI::DialogButton("UseForMovement.Copy", copied ? "Copied" : "Copy", true))
			{
				ImGui::SetClipboardText(m_Script.c_str());
				m_CopiedUntil = ImGui::GetTime() + c_CopiedSeconds;
			}
		}
		if (m_OtherSide.IsValid())
		{
			ImGui::Spacing();
			const std::string text = fmt::format("The other side still has another clip than its mirror image {}.", m_OtherSideName);
			ImGui::TextUnformatted(text.c_str());
			if (UI::DialogButton("UseForMovement.OtherSide", fmt::format("Use {} Too", m_OtherSideName).c_str()))
			{
				m_Clips = { m_OtherSide };
				if (!Use(context, m_Used))
					ImGui::CloseCurrentPopup();
			}
		}
		if (used && m_Aside)
		{
			ImGui::Spacing();
			m_StrafeHelp.Draw(context, "UseForMovement.Strafe", m_Used, true);
		}
		if (used)
		{
			ImGui::Spacing();
			std::string details;
			for (const std::string& detail : m_Details)
				details += (details.empty() ? "" : "\n") + detail;
			const bool open = ImGui::TreeNodeEx("Details", ImGuiTreeNodeFlags_FramePadding);
			UI::ItemProbe::Record("UseForMovement.Details", true, 0, details);
			if (open)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
				for (const std::string& detail : m_Details)
					ImGui::TextUnformatted(detail.c_str());
				ImGui::PopStyleColor();
				ImGui::TreePop();
			}
			const char* undo = m_StrafeHelp.HasUpdated() ? "Undo takes the script back first, then the clips." : "Undo takes it back.";
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::TextUnformatted(undo);
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("UseForMovement.Undo", true, 0, undo);
		}
		ImGui::PopTextWrapPos();
		ImGui::Spacing();

		const bool playing = context.Context.IsPlaying();
		// What the script lacks comes first; a character that only got a step ahead needs nothing.
		const bool ready = used && m_Plays && m_Script.empty() && (!m_Aside || m_StrafeHelp.IsReady());
		if (!used && m_Model.IsValid())
			PlaceButtons(width, { "Close", "Make It Walk..." });
		else if (!used)
			PlaceButtons(width, { "Close" });
		else if (playing)
			PlaceButtons(width, { "Show the Graph", "Close" });
		else
			PlaceButtons(width, { "Show the Graph", "Close", "Play the Game" });
		if (used)
		{
			if (UI::DialogButton("UseForMovement.ShowGraph", "Show the Graph"))
			{
				context.Shell->ShowAnimationGraph(m_Used, m_Node);
				ImGui::CloseCurrentPopup();
			}
			UI::ItemTooltip("Opens it in the Animation Graph panel, where the clip is");
			ImGui::SameLine();
		}
		if (UI::DialogButton("UseForMovement.Close", "Close", (!used && !m_Model.IsValid()) || (playing && ready)))
			ImGui::CloseCurrentPopup();
		if (!used && m_Model.IsValid())
		{
			ImGui::SameLine();
			if (UI::DialogButton("UseForMovement.MakeItWalk", "Make It Walk...", true, !playing))
			{
				ImGui::CloseCurrentPopup();
				context.Shell->ShowStartLocomotion(m_Model, UUID::Null());
			}
			UI::ItemTooltip(playing ? "Stop the game first" : "Opens the form that makes a character's first animation graph");
		}
		if (used && !playing)
		{
			ImGui::SameLine();
			if (UI::DialogButton("UseForMovement.Play", "Play the Game", ready))
			{
				context.Shell->PlayGame();
				ImGui::CloseCurrentPopup();
			}
			UI::ItemTooltip("Closes this and starts the game, as Play in the toolbar does");
		}
	}

}
