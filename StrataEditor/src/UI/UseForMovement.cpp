#include "UI/UseForMovement.h"

#include "Editor/AnimationGraphMovement.h"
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
#include <Strata/Animation/AnimationController.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Reflection/PropertyJson.h>

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr float c_WidthInFontSizes = 32.0f;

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
		const nlohmann::json value = RunEditorCommand(context.Context, context.Commands, "animgraph.useClip",
			{ { "controller", UUIDToJson(controller) }, { "clips", std::move(list) }, { "as", "Moving" } });
		if (!value.is_object())
			return false;
		const nlohmann::json& clips = value["clips"];
		m_Used = controller;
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

		const char* subject = clips.size() == 1 ? "It is" : "They are";
		const std::string state = value.value("state", std::string());
		const bool reached = value.value("reached", true);
		const bool compiles = value.value("compiles", true);
		m_Plays = reached && compiles;
		if (!compiles)
			m_Notes.push_back(fmt::format("The graph does not compile yet: {}", value.value("problem", std::string())));
		if (!reached)
			m_Notes.push_back(fmt::format("{} in the state '{}', which plays once a transition leads there: draw one to it in the graph", subject, state));
		else if (!state.empty())
			m_Details.push_back(fmt::format("{} part of the state '{}' now", subject, state));
		for (std::string& note : ReadTexts(value, "notes"))
			m_Notes.push_back(std::move(note));
		for (std::string& detail : ReadTexts(value, "details"))
			m_Details.push_back(std::move(detail));
		return true;
	}

	void UseForMovementDialog::Draw(EditorPanelContext& context)
	{
		if (m_OpenRequested)
		{
			m_OpenRequested = false;
			if (!context.Context.GetAssetManager() || !context.Shell)
				return;
			Start(context);
			// A single graph needs no question. A failure is in a toast, and there is nothing to show.
			if (m_Choices.size() == 1 && !Use(context, m_Choices.front()))
				return;
			UI::OpenModal(c_Popup);
		}
		bool open = true;
		m_Open = UI::BeginModal(c_Popup, "Use for Movement", &open);
		if (!m_Open)
			return;
		// Not the Escape that closes the dialog of the lines, which is over this one.
		const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false) && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
		if (!open || escape || !context.Context.GetAssetManager() || !context.Shell)
			ImGui::CloseCurrentPopup();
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

	void UseForMovementDialog::DrawResult(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const bool used = m_Used.IsValid();
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
		ImGui::TextUnformatted(m_Result.c_str());
		UI::ItemProbe::Record("UseForMovement.Result", true, 0, m_Result);

		for (size_t index = 0; index < m_Notes.size(); index++)
		{
			ImGui::Spacing();
			const std::string text = fmt::format("{}  {}", Icons::TriangleAlert, m_Notes[index]);
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
			ImGui::TextUnformatted(text.c_str());
			ImGui::PopStyleColor();
			UI::ItemProbe::Record(fmt::format("UseForMovement.Note.{}", index), true, 0, m_Notes[index]);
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
		const bool ready = used && m_Plays && (!m_Aside || m_StrafeHelp.IsReady());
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
