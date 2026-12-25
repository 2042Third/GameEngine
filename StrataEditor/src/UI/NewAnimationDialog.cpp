#include "UI/NewAnimationDialog.h"

#include "Editor/Blender/BlenderBridge.h"
#include "Editor/Blender/BlenderProgram.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorContext.h"
#include "UI/BlenderActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/UseForMovement.h"
#include "UI/Widgets.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <utility>

namespace Strata
{

	namespace
	{

		constexpr float c_WidthInFontSizes = 30.0f;
		constexpr float c_LeastSeconds = 0.005f; // Before that it is the clip's first pose

		// What a clip is for, and what that fills in.
		struct Use
		{
			const char* ID; // blender.newClip's `use`
			const char* Label;
			const char* Name;
			const char* Side; // The mirrored one's; null: a mirrored one is not offered by itself
			const char* Hint;
		};
		constexpr std::array<Use, 6> c_Uses = { {
			{ "stepLeft", "Moving: step left", "StrafeLeft", "right", "Steps to the left on the spot. The mirrored clip steps to the right." },
			{ "stepRight", "Moving: step right", "StrafeRight", "left", "Steps to the right on the spot. The mirrored clip steps to the left." },
			{ "backward", "Moving: backward", "WalkBackward", nullptr, "Walks backward on the spot." },
			{ "forward", "Moving: forward", "WalkForward", nullptr, "Walks forward on the spot." },
			{ "loop", "A pose that goes on: standing, sitting", "Stand", nullptr, "Plays over and over." },
			{ "once", "Once: a jump, a hit, a wave", "Action", nullptr, "Plays once and returns to the pose it starts in." }
		} };

		constexpr size_t c_Once = c_Uses.size() - 1;

		void Caption(const std::string& text, const ImVec4& color, float width, const char* probe = nullptr)
		{
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
			ImGui::TextUnformatted(text.c_str(), text.c_str() + text.size());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			ImGui::PopFont();
			if (probe)
				UI::ItemProbe::Record(probe, true, 0, text);
		}

		void PlaceButtons(float width, std::initializer_list<const char*> labels)
		{
			float buttons = 0.0f;
			for (const char* label : labels)
				buttons += UI::DialogButtonWidth(label) + (buttons > 0.0f ? ImGui::GetStyle().ItemSpacing.x : 0.0f);
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(width - buttons, 0.0f));
		}

		bool IsEnterPressed()
		{
			return ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
		}

		bool ContainsName(const std::vector<std::string>& names, const std::string& name)
		{
			return std::any_of(names.begin(), names.end(), [&name](const std::string& other) { return StringUtils::EqualsIgnoreCase(other, name); });
		}

		// StrafeLeft's is StrafeRight.
		std::string GetMirrorName(const std::string& name)
		{
			for (const auto& [from, to] : { std::pair("Left", "Right"), std::pair("Right", "Left"), std::pair("left", "right"), std::pair("right", "left") })
			{
				if (const size_t at = name.find(from); at != std::string::npos)
					return std::string(name).replace(at, std::string_view(from).size(), to);
			}
			return name + "Mirrored";
		}

		std::string MakeUnique(const std::vector<std::string>& names, const std::string& name)
		{
			std::string unique = name;
			for (int number = 2; ContainsName(names, unique); number++)
				unique = fmt::format("{}{}", name, number);
			return unique;
		}

	}

	void NewAnimationDialog::Open(AssetHandle model, AssetHandle from, float seconds)
	{
		*this = NewAnimationDialog();
		m_Model = model;
		m_From = from;
		m_Seconds = from.IsValid() ? seconds : 0.0f;
		// What starts in the pose of a clip most likely plays out of it and back.
		if (from.IsValid())
			m_Use = c_Once;
		m_OpenRequested = true;
	}

	void NewAnimationDialog::Refresh(EditorPanelContext& context)
	{
		const EditorAssetManager& assets = *context.Context.GetAssetManager();
		if (const uint64_t version = assets.GetChangeVersion(); version == m_AssetsVersion)
			return;
		else
			m_AssetsVersion = version;
		const AssetHandle chosen = m_Pose < m_Poses.size() ? m_Poses[m_Pose].Clip : m_From;
		const float seconds = m_Pose < m_Poses.size() ? m_Poses[m_Pose].Seconds : m_Seconds;
		const bool first = m_Poses.empty();
		m_OwnFile = context.Context.GetBlenderBridge().IsOwnFile(m_Model);
		const std::optional<AssetMetadata> model = assets.GetMetadata(m_Model);
		m_ModelName = model ? model->Name : std::string();
		m_Poses.clear();
		m_Names.clear();
		for (AssetHandle subAsset : assets.GetImportInfo(m_Model).SubAssets)
		{
			const std::optional<AssetMetadata> clip = assets.GetMetadata(subAsset);
			if (!clip || clip->Type != AssetType::AnimationClip)
				continue;
			if (subAsset == m_From && m_Seconds >= c_LeastSeconds)
				m_Poses.push_back({ subAsset, m_Seconds, fmt::format("{}, at {:.2f} s", clip->Name, m_Seconds) });
			m_Poses.push_back({ subAsset, 0.0f, clip->Name });
			m_Names.push_back(clip->Name);
		}
		// Only an action of the file can start a clip in a file of the person's own (blender.newClip).
		if (!m_OwnFile || m_Poses.empty())
			m_Poses.push_back({ UUID::Null(), 0.0f, "The skeleton's rest pose" });
		m_Pose = 0;
		for (size_t index = 0; index < m_Poses.size(); index++)
		{
			const Pose& pose = m_Poses[index];
			if (chosen.IsValid() || !first ? pose.Clip == chosen && (pose.Seconds > 0.0f) == (seconds >= c_LeastSeconds) : StringUtils::EqualsIgnoreCase(pose.Name, "Idle"))
				m_Pose = index;
		}
		if (first)
		{
			// "Armature|mixamo.com|Idle_01" is one too.
			if (!chosen.IsValid() && !StringUtils::EqualsIgnoreCase(m_Poses[m_Pose].Name, "Idle"))
			{
				const auto idle = std::find_if(m_Poses.begin(), m_Poses.end(), [](const Pose& pose) { return StringUtils::ToLower(pose.Name).find("idle") != std::string::npos; });
				if (idle != m_Poses.end())
					m_Pose = static_cast<size_t>(idle - m_Poses.begin());
			}
			FillIn();
		}
	}

	void NewAnimationDialog::FillIn()
	{
		if (!m_Use)
			return;
		const Use& use = c_Uses[*m_Use];
		if (m_Name == m_FilledName)
			m_Name = m_FilledName = MakeUnique(m_Names, use.Name);
		if (m_MirrorName == m_FilledMirrorName)
			m_Mirror = use.Side != nullptr;
	}

	void NewAnimationDialog::FollowName()
	{
		if (m_MirrorName == m_FilledMirrorName)
			m_MirrorName = m_FilledMirrorName = m_Name.empty() ? std::string() : MakeUnique(m_Names, GetMirrorName(m_Name));
	}

	void NewAnimationDialog::Draw(EditorPanelContext& context)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(c_Popup);
			m_OpenRequested = false;
		}
		bool open = true;
		m_Open = UI::BeginModal(c_Popup, "New Animation", &open);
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
		if (m_Phase == Phase::Form)
			DrawForm(context, width);
		else
			DrawProgress(context, width);
		UI::EndModal();
	}

	void NewAnimationDialog::DrawForm(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		// Escape leaves the field first, then closes the dialog.
		const bool editing = ImGui::IsAnyItemActive();
		Caption(fmt::format("For {}", m_ModelName), colors.TextSecondary, width);
		ImGui::Spacing();

		ImGui::TextUnformatted("What is it for?");
		ImGui::SetNextItemWidth(width);
		const char* use = m_Use ? c_Uses[*m_Use].Label : "Choose...";
		if (ImGui::BeginCombo("##NewAnimation.Use", use))
		{
			for (size_t index = 0; index < c_Uses.size(); index++)
			{
				if (ImGui::Selectable(c_Uses[index].Label, index == m_Use))
				{
					m_Use = index;
					FillIn();
				}
				UI::ItemProbe::Record(fmt::format("NewAnimation.Use.{}", c_Uses[index].ID));
			}
			ImGui::EndCombo();
		}
		UI::ItemProbe::Record("NewAnimation.Use", true, 0, use);
		Caption(m_Use ? c_Uses[*m_Use].Hint : "It fills in the rest, and tells Strata where the clip belongs. You can leave it out.", colors.TextSecondary, width);
		ImGui::Spacing();

		UI::TextField("NewAnimation.Name", "Name", m_Name, "StrafeLeft", width);
		bool submitted = ImGui::IsItemDeactivated() && IsEnterPressed();
		ImGui::Spacing();
		ImGui::TextUnformatted(m_Poses[m_Pose].Seconds > 0.0f ? "Starts and ends in the pose of" : m_Poses[m_Pose].Clip.IsValid() ? "Starts and ends in the first pose of" : "Starts and ends in");
		ImGui::SetNextItemWidth(width);
		if (ImGui::BeginCombo("##NewAnimation.Pose", m_Poses[m_Pose].Name.c_str()))
		{
			for (size_t index = 0; index < m_Poses.size(); index++)
			{
				ImGui::PushID(static_cast<int>(index));
				if (ImGui::Selectable(m_Poses[index].Name.c_str(), index == m_Pose))
					m_Pose = index;
				ImGui::PopID();
				UI::ItemProbe::Record(fmt::format("NewAnimation.Pose.{}", m_Poses[index].Name));
			}
			ImGui::EndCombo();
		}
		UI::ItemProbe::Record("NewAnimation.Pose", true, 0, m_Poses[m_Pose].Name);
		Caption(fmt::format("It lasts {}. In Blender the last key ends it: move the last keys in the Dope Sheet to make it longer or shorter.",
			m_Use && BlenderBridge::NewClip::IsStep(c_Uses[*m_Use].ID) ? "two thirds of a second, quick enough to keep up with a walk to the side" : "one second"),
			colors.TextSecondary, width, "NewAnimation.Length");
		ImGui::Spacing();
		const char* side = m_Use ? c_Uses[*m_Use].Side : nullptr;
		ImGui::Checkbox(side ? fmt::format("Also the {} side, mirrored", side).c_str() : "Also a mirrored one", &m_Mirror);
		UI::ItemProbe::Record("NewAnimation.Mirror", true, 0, m_Mirror ? "Checked" : "Unchecked");
		UI::ItemTooltip("A clip of its own that follows every change, left and right swapped");
		FollowName();
		if (m_Mirror)
		{
			UI::TextField("NewAnimation.MirrorName", "Its name", m_MirrorName, "StrafeRight", width);
			submitted |= ImGui::IsItemDeactivated() && IsEnterPressed();
		}

		// What stands in the way, before Blender starts for nothing.
		const BlenderPrograms& programs = context.Context.GetBlenderPrograms();
		const bool noBlender = programs.HasSearched() && !programs.IsSearching() && !programs.GetProgram();
		std::string problem;
		if (m_Name.empty())
			problem = "The clip needs a name";
		else if (ContainsName(m_Names, m_Name))
			problem = fmt::format("The model already has a clip named {}", m_Name);
		else if (m_Mirror && (m_MirrorName.empty() || ContainsName(m_Names, m_MirrorName) || StringUtils::EqualsIgnoreCase(m_Name, m_MirrorName)))
			problem = "The mirrored clip needs a name of its own";
		ImGui::Spacing();
		if (noBlender)
		{
			Caption("There is no Blender on this machine that Strata found. It is free, from blender.org.", colors.Warning, width, "NewAnimation.NoBlender");
			if (UI::LinkButton("NewAnimation.ChooseBlender", "Choose a Blender in Preferences", Icons::ArrowRight))
				context.Shell->ShowPreferencesDialog(Blender::c_SettingsSection);
		}
		else if (!problem.empty())
			// Before anything was typed it is what comes next, no mistake.
			Caption(problem, m_Name.empty() ? colors.TextSecondary : colors.Warning, width, "NewAnimation.Problem");
		if (m_Answer && !m_Answer->Error.empty())
			Caption(m_Answer->Error, colors.Error, width, "NewAnimation.Error");

		ImGui::Spacing();
		PlaceButtons(width, { "Cancel", "Pose in Blender" });
		if (UI::DialogButton("NewAnimation.Cancel", "Cancel")
			|| (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		const bool ready = problem.empty() && !noBlender;
		if (UI::DialogButton("NewAnimation.PoseInBlender", "Pose in Blender", true, ready) || (submitted && ready))
		{
			nlohmann::json parameters = { { "asset", UUIDToJson(m_Model) }, { "name", m_Name } };
			if (m_Use)
				parameters["use"] = c_Uses[*m_Use].ID;
			if (m_Poses[m_Pose].Clip.IsValid())
				parameters["from"] = UUIDToJson(m_Poses[m_Pose].Clip);
			if (m_Poses[m_Pose].Seconds > 0.0f)
				parameters["time"] = m_Poses[m_Pose].Seconds;
			if (m_Mirror)
				parameters["mirror"] = m_MirrorName;
			const Ref<Answer> answer = CreateRef<Answer>();
			m_Answer = answer;
			m_Phase = Phase::Opening;
			context.Runner.Run(context.Context, context.Commands, "blender.newClip", parameters, [answer](const EditorCommandResult& result)
			{
				answer->Done = true;
				answer->Error = result.Error;
				if (const auto clip = result.Value.find("clip"); result.Success && result.Value.is_object() && clip != result.Value.end() && clip->is_string())
					answer->Clip = clip->get<std::string>();
			}, CommandOrigin { CommandSource::UI });
		}
	}

	void NewAnimationDialog::DrawProgress(EditorPanelContext& context, float width)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		EditorAssetManager& assets = *context.Context.GetAssetManager();
		if (m_Phase == Phase::Opening && m_Answer->Done)
			m_Phase = m_Answer->Error.empty() ? Phase::Posing : Phase::Form;
		const AssetHandle clip = m_Answer->Clip.empty() ? UUID::Null()
			: DeriveSubAssetHandle(m_Model, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, m_Answer->Clip));
		if (m_Phase == Phase::Posing && clip.IsValid() && assets.IsHandleValid(clip))
			m_Phase = Phase::Arrived;

		const std::vector<BlenderNote>& notes = context.Context.GetBlenderBridge().GetNotes(context.Context, m_Model);
		std::string arrived; // The clip's name
		const auto find = [&notes](const std::string& id) { return std::find_if(notes.begin(), notes.end(), [&id](const BlenderNote& note) { return note.ID == id; }); };
		if (m_Phase == Phase::Arrived)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(clip);
			arrived = metadata ? metadata->Name : m_Name;
			UI::Heading(fmt::format("{}  {} is in the project", Icons::Film, arrived));
			UI::ItemProbe::Record("NewAnimation.Arrived", true, 0, arrived);
			Caption("Every further save in Blender changes it, also in a running game.", colors.TextSecondary, width);
		}
		else if (m_Phase == Phase::Posing && (find("unsaved." + m_Answer->Clip) != notes.end() || find("working") != notes.end()))
		{
			// Blender was closed, starts again or gave Strata a save to look at: the note below says it.
			UI::Heading(fmt::format("{} is not here yet", m_Name));
			UI::ItemProbe::Record("NewAnimation.Waiting", true, 0, m_Name);
		}
		else if (m_Phase == Phase::Posing)
		{
			UI::Heading(fmt::format("Pose {} in Blender", m_Name));
			Caption("It is open there, in Pose Mode. Move the bones, press I to key a pose, and Ctrl+S to bring the clip here.", colors.TextSecondary, width,
				"NewAnimation.Posing");
		}
		else
		{
			const auto working = find("working");
			UI::Heading(working != notes.end() ? working->Text : std::string("Opening Blender..."));
			Caption("The first time it makes the character's Blender file, which takes a moment.", colors.TextSecondary, width, "NewAnimation.Opening");
		}
		ImGui::Spacing();
		if (m_Phase != Phase::Opening)
		{
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
			// That nothing uses the clip yet is said once the dialog is closed; here it has its own Play.
			if (BlenderActions::DrawNotes(context.Context, *context.Shell, m_Model, "NewAnimation.Note", false) == "leave" && m_Phase == Phase::Posing)
				ImGui::CloseCurrentPopup();
			ImGui::PopTextWrapPos();
		}
		const std::string play = m_Phase == Phase::Arrived ? fmt::format("Play {}", arrived) : std::string();
		if (play.empty())
			PlaceButtons(width, { "Close" });
		else
		{
			// The clip and its mirrored one, until something uses them.
			std::vector<AssetHandle> made;
			for (const AssetHandle unused : context.Context.GetBlenderBridge().GetUnusedClips(context.Context, m_Model))
			{
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(unused);
				if (unused == clip || (m_Mirror && metadata && metadata->Name == m_MirrorName))
					made.push_back(unused);
			}
			const UseForMovement::Stepping stepping = UseForMovement::FindStepping(context.Context, m_Model, made);
			const bool canMove = !stepping.Clips.empty();
			if (canMove || !stepping.Reason.empty())
			{
				PlaceButtons(width, { "Use for Movement", play.c_str(), "Close" });
				if (UI::DialogButton("NewAnimation.UseForMovement", "Use for Movement", canMove, canMove))
				{
					context.Shell->ShowUseForMovement(stepping.Clips);
					ImGui::CloseCurrentPopup();
				}
				UI::ItemTooltip(UseForMovement::GetTooltip(stepping.Reason));
				ImGui::SameLine();
			}
			else
				PlaceButtons(width, { play.c_str(), "Close" });
			if (UI::DialogButton("NewAnimation.Play", play.c_str(), !canMove, !context.Context.IsPlaying()))
			{
				context.Shell->PlayClip(clip);
				ImGui::CloseCurrentPopup();
			}
			UI::ItemTooltip(context.Context.IsPlaying() ? "Stop the game first" : "Play it on the character in the Scene view, and close this");
			ImGui::SameLine();
		}
		if (UI::DialogButton("NewAnimation.Close", "Close", false)
			|| (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)))
		{
			ImGui::CloseCurrentPopup();
		}
	}

	void ClipNameDialog::Open(AssetHandle clip, bool mirror)
	{
		*this = ClipNameDialog();
		m_Clip = clip;
		m_Mirror = mirror;
		m_OpenRequested = true;
	}

	void ClipNameDialog::Draw(EditorPanelContext& context)
	{
		if (m_OpenRequested)
		{
			UI::OpenModal(c_Popup);
			m_OpenRequested = false;
		}
		bool open = true;
		m_Open = UI::BeginModal(c_Popup, m_Mirror ? "Add Mirrored Clip" : "Rename Clip", &open);
		if (!m_Open)
			return;
		const EditorAssetManager* assets = context.Context.GetAssetManager();
		const std::optional<AssetMetadata> clip = assets ? assets->GetMetadata(m_Clip) : std::nullopt;
		if (m_Answer && m_Answer->Done)
		{
			m_Error = m_Answer->Error;
			open &= !m_Error.empty();
			m_Answer.reset();
		}
		if (!open || !clip)
		{
			ImGui::CloseCurrentPopup();
			UI::EndModal();
			return;
		}
		const float width = ImGui::GetFontSize() * c_WidthInFontSizes;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const bool editing = ImGui::IsAnyItemActive();
		if (ImGui::IsWindowAppearing())
		{
			m_Name = m_Mirror ? GetMirrorName(clip->Name) : clip->Name;
			ImGui::SetKeyboardFocusHere();
		}
		UI::TextField("ClipName.Name", m_Mirror ? fmt::format("Name of the mirrored {}", clip->Name) : fmt::format("New name of {}", clip->Name), m_Name, "StrafeRight", width);
		const bool submitted = ImGui::IsItemDeactivated() && IsEnterPressed();
		ImGui::Spacing();
		Caption(m_Mirror ? "Left and right swapped. It follows every change of the clip it mirrors." : "What uses the clip keeps it: graphs and scenes refer to the clip, not its name.",
			colors.TextSecondary, width);
		if (!m_Error.empty())
			Caption(m_Error, colors.Error, width, "ClipName.Error");
		ImGui::Spacing();
		const char* confirm = m_Mirror ? "Add" : "Rename";
		PlaceButtons(width, { "Cancel", confirm });
		if (UI::DialogButton("ClipName.Cancel", "Cancel")
			|| (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !editing && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		const bool ready = !m_Name.empty() && !m_Answer && (m_Mirror || m_Name != clip->Name);
		if (UI::DialogButton("ClipName.Confirm", confirm, true, ready) || (submitted && ready))
		{
			const Ref<Answer> answer = CreateRef<Answer>();
			m_Answer = answer;
			context.Runner.Run(context.Context, context.Commands, m_Mirror ? "clip.mirror" : "clip.rename", { { "clip", UUIDToJson(m_Clip) }, { "name", m_Name } },
				[answer](const EditorCommandResult& result)
				{
					answer->Done = true;
					answer->Error = result.Error;
				}, CommandOrigin { CommandSource::UI });
		}
		UI::EndModal();
	}

}
