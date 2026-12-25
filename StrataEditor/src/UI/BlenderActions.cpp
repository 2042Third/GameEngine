#include "UI/BlenderActions.h"

#include "Editor/Blender/BlenderBridge.h"
#include "Editor/ClipMotion.h"
#include "Editor/ClipPlayback.h"
#include "Editor/EditorContext.h"
#include "Editor/LocomotionStart.h"
#include "Editor/ModelClipEdit.h"
#include "UI/EditorShell.h"
#include "UI/FileDialogs.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
#include "UI/UseForMovement.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/Platform.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>

#include <imgui.h>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <utility>
#include <vector>

namespace Strata::BlenderActions
{

	namespace
	{

		// A menu item, recorded for UI tests, whose tooltip says why it cannot be chosen, else what it does.
		bool Item(std::string_view probe, const char* name, const std::string& label, const std::string& unavailable = {}, std::string_view tooltip = {})
		{
			const bool enabled = unavailable.empty();
			const bool chosen = ImGui::MenuItem(label.c_str(), nullptr, false, enabled);
			UI::ItemProbe::Record(fmt::format("{}.{}", probe, name), enabled, 0, unavailable);
			if (!enabled && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
				UI::Tooltip(unavailable);
			else if (enabled && !tooltip.empty())
				UI::ItemTooltip(tooltip);
			return chosen;
		}

		ModelClipOrigin GetOrigin(const EditorAssetManager& assets, const AssetMetadata& clip)
		{
			const std::optional<nlohmann::json> record = assets.GetImportRecord(clip.Parent);
			return record ? GltfImporter::FindClipOrigin(*record, clip.SubAssetKey) : ModelClipOrigin::Model;
		}

	}

	AssetHandle FindModel(const EditorAssetManager& assets, AssetHandle asset)
	{
		const std::optional<AssetMetadata> metadata = asset.IsValid() ? assets.GetMetadata(asset) : std::nullopt;
		if (!metadata || (metadata->IsSubAsset() && metadata->Type != AssetType::AnimationClip))
			return UUID::Null();
		const AssetHandle model = metadata->IsSubAsset() ? metadata->Parent : asset;
		if (assets.GetAssetType(model) != AssetType::Model || !assets.GetCompanion(model, ModelClipFile::c_Extension))
			return UUID::Null();
		if (metadata->IsSubAsset())
			return model;
		const std::optional<nlohmann::json> record = assets.GetImportRecord(model);
		if (!record)
			return UUID::Null();
		if (GltfImporter::HasBones(*record))
			return model;
		for (AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
		{
			if (assets.GetAssetType(subAsset) == AssetType::AnimationClip)
				return model;
		}
		return UUID::Null();
	}

	AssetHandle FindModel(const EditorContext& context, Entity entity)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		if (!assets)
			return UUID::Null();
		constexpr size_t c_MostEntities = 256; // A character's; a whole level below a folder is none
		std::vector<Entity> open { entity };
		for (size_t index = 0; index < open.size() && index < c_MostEntities; index++)
		{
			const Entity current = open[index];
			if (current.HasComponent<MeshRendererComponent>())
			{
				const std::optional<AssetMetadata> mesh = assets->GetMetadata(current.GetComponent<MeshRendererComponent>().Mesh);
				const std::optional<nlohmann::json> record = mesh && mesh->IsSubAsset() ? assets->GetImportRecord(mesh->Parent) : std::nullopt;
				if (record && GltfImporter::HasBones(*record))
					return FindModel(*assets, mesh->Parent);
			}
			for (Entity child : current.GetChildren())
				open.push_back(child);
		}
		return UUID::Null();
	}

	void Edit(EditorShell& shell, AssetHandle asset, std::optional<float> seconds)
	{
		nlohmann::json parameters = { { "asset", UUIDToJson(asset) } };
		if (seconds)
			parameters["time"] = *seconds;
		shell.RunCommand("blender.edit", parameters);
	}

	void LinkOwnFile(EditorContext& context, EditorShell& shell, AssetHandle model)
	{
		const std::optional<std::filesystem::path> file = FileDialogs::OpenFile({ { "Blender File", "blend" } }, context.GetAssetManager()->GetAbsolutePath(model).parent_path());
		if (!file)
			return;
		// What the file has that the model does not is said, and brought in, there.
		shell.ShowAsset(model);
		shell.RunCommand("blender.link", { { "asset", UUIDToJson(model) }, { "blend", FileSystem::ToUTF8(*file) } });
	}

	void ShowInFolder(const std::filesystem::path& file)
	{
		if (!Platform::ShowInFileManager(file))
			ST_ERROR("The folder of '{}' cannot be shown", FileSystem::ToUTF8(file));
	}

	bool IsPlaying(const EditorContext& context, AssetHandle clip)
	{
		return clip.IsValid() && context.GetClipPlayback().GetClip() == clip && !context.GetClipPlayback().GetUnsaved();
	}

	void TogglePlay(EditorContext& context, EditorShell& shell, AssetHandle clip)
	{
		if (IsPlaying(context, clip))
			shell.RunCommand("clip.play", { { "stop", true } });
		else
			shell.PlayClip(clip);
	}

	void DrawModelItems(EditorContext& context, EditorShell& shell, AssetHandle model, std::string_view probe)
	{
		const std::string unavailable = BlenderBridge::DescribeUnavailable(context, model);
		const BlenderBridge& bridge = context.GetBlenderBridge();
		const std::filesystem::path blend = bridge.GetBlendFile(model);
		if (Item(probe, "EditInBlender", "Edit in Blender", unavailable, "Opens the character in Blender, on the clip its file shows. A clip's own menu opens that clip"))
			Edit(shell, model);
		if (Item(probe, "NewAnimation", "New Animation...", unavailable))
			shell.ShowNewAnimationDialog(model, UUID::Null(), 0.0f);
		if (const AssetHandle skeleton = LocomotionStart::FindSkeleton(*context.GetAssetManager(), model); LocomotionStart::FindModelWithClips(*context.GetAssetManager(), skeleton).IsValid()
			&& Item(probe, "MakeItWalk", "Make It Walk...", context.IsPlaying() ? "Stop the game first" : "", "Makes an animation graph from its clips: it stands, walks and runs as it moves"))
		{
			shell.ShowStartLocomotion(model, UUID::Null());
		}
		if (!blend.empty() && Item(probe, "BringIn", "Bring In Changes", unavailable, "Takes what changed in the Blender file. What needs an answer is asked in the Asset tab"))
		{
			shell.RunCommand("blender.sync", { { "asset", UUIDToJson(model) } });
			if (context.GetInspectedAsset() != model)
				shell.ShowAsset(model);
		}
		if (Item(probe, "UseOwnFile", "Use My .blend...", unavailable))
			LinkOwnFile(context, shell, model);
		if (!blend.empty() && Item(probe, "ShowBlend", "Show Blender File in Folder"))
			ShowInFolder(blend);
	}

	void DrawClipItems(EditorContext& context, EditorShell& shell, AssetHandle clip, std::string_view probe, std::optional<float> seconds)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(clip) : std::nullopt;
		if (!metadata)
			return;
		if (IsPlaying(context, clip) ? Item(probe, "Stop", "Stop") : Item(probe, "Play", "Play", context.IsPlaying() ? "Stop the game first" : ""))
			TogglePlay(context, shell, clip);
		const AssetHandle model = FindModel(*assets, clip);
		if (!model.IsValid())
			return;
		const ModelClipOrigin origin = GetOrigin(*assets, *metadata);
		const std::string unavailable = BlenderBridge::DescribeUnavailable(context, model);
		if (origin == ModelClipOrigin::Draft)
		{
			const std::string own = !unavailable.empty() ? unavailable
				: context.GetBlenderBridge().IsOwnFile(model) ? "Your own Blender file has no action for it: make one there" : "";
			if (Item(probe, "Detach", "Edit in Blender", own, "From your first save on it is your own clip, no draft any more"))
				shell.RunCommand("blender.edit", { { "asset", UUIDToJson(clip) }, { "detach", true } });
			if (Item(probe, "ChangeDraft", "Change the Draft...", context.IsPlaying() ? "Stop the game first" : ""))
				shell.ShowClipDraftDialog(clip);
		}
		else if (origin != ModelClipOrigin::Mirror)
		{
			if (Item(probe, "EditInBlender", "Edit in Blender", unavailable))
				Edit(shell, clip, seconds);
		}
		else
		{
			// What the person most likely means is the clip it follows; its own version only when they say so.
			const std::optional<nlohmann::json> record = assets->GetImportRecord(model);
			const std::string key = record ? GltfImporter::FindClipSource(*record, metadata->SubAssetKey) : std::string();
			const AssetHandle source = DeriveSubAssetHandle(model, fmt::format("{}{}", ModelClipFile::c_SubAssetPrefix, key));
			const std::optional<AssetMetadata> sourceMetadata = assets->GetMetadata(source);
			if (sourceMetadata && Item(probe, "EditInBlender", fmt::format("Edit {} in Blender", sourceMetadata->Name), unavailable))
				Edit(shell, source, seconds);
			const std::string own = !unavailable.empty() ? unavailable
				: context.GetBlenderBridge().IsOwnFile(model) ? "Your own Blender file has no action for it: make one there" : "";
			if (Item(probe, "Detach", "Edit on Its Own in Blender", own))
				shell.RunCommand("blender.edit", { { "asset", UUIDToJson(clip) }, { "detach", true } });
			if (own.empty())
				UI::ItemTooltip(fmt::format("{} will no longer follow {}", metadata->Name, sourceMetadata ? sourceMetadata->Name : key));
		}
		if (metadata->Type == AssetType::AnimationClip)
		{
			// Always there, so that the menu does not grow under the mouse once the clip is loaded.
			const std::optional<ClipMotion> motion = ClipMotion::Find(*assets, clip);
			if (Item(probe, "UseForMovement", "Use for Movement", !motion ? "The clip still loads" : motion->Facts ? "" : UseForMovement::GetTooltip(motion->Reason), UseForMovement::GetTooltip({})))
				shell.ShowUseForMovement({ clip });
			if (Item(probe, "Use", "Use...", {}, UseForMovement::c_UseTooltip))
				shell.ShowUseClip(clip);
		}
		if (Item(probe, "NewAnimation", seconds ? "New Animation from This Pose..." : "New Animation from Its First Pose...", unavailable))
			shell.ShowNewAnimationDialog(model, clip, seconds.value_or(0.0f));
	}

	void DrawClipFileItems(EditorContext& context, EditorShell& shell, AssetHandle clip, std::string_view probe)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(clip) : std::nullopt;
		if (!metadata || !FindModel(*assets, clip).IsValid())
			return;
		const nlohmann::json parameters = { { "clip", UUIDToJson(clip) } };
		const std::optional<nlohmann::json> record = assets->GetImportRecord(metadata->Parent);
		if (!record)
			return;
		const ModelClipOrigin origin = GltfImporter::FindClipOrigin(*record, metadata->SubAssetKey);
		const std::string key = metadata->SubAssetKey.substr(ModelClipFile::c_SubAssetPrefix.size());
		if (Item(probe, "Rename", "Rename..."))
			shell.ShowClipNameDialog(clip, false);
		if (Item(probe, "Mirror", "Add Mirrored Clip...", origin == ModelClipOrigin::Mirror ? "It is a mirrored clip itself" : ""))
			shell.ShowClipNameDialog(clip, true);
		const bool isOwn = ModelClipFile::IsOwn(key, GltfImporter::FindOwnClips(*record));
		if (origin == ModelClipOrigin::Blender)
		{
			// Before the first version from Blender comes the model's own.
			const std::vector<std::string>* restorable = context.GetModelClipEdits().FindRestorable(context, metadata->Parent);
			const bool none = !isOwn && restorable && std::find(restorable->begin(), restorable->end(), key) == restorable->end();
			if (Item(probe, "GoBack", "Go Back to the Version Before", none ? fmt::format("No earlier version of {} is kept on this machine", metadata->Name) : ""))
				shell.RunCommand("blender.restore", parameters);
		}
		if (isOwn && origin != ModelClipOrigin::Model)
		{
			if (Item(probe, "Remove", "Go Back to the Model's Own Clip", {}, "Lets go of the version from Blender"))
				shell.RunCommand("clip.remove", parameters);
			return;
		}
		std::string kept = origin == ModelClipOrigin::Model ? "It is in the model's own file" : "";
		for (AssetHandle other : origin != ModelClipOrigin::Model ? assets->GetImportInfo(metadata->Parent).SubAssets : std::vector<AssetHandle>())
		{
			const std::optional<AssetMetadata> follower = assets->GetMetadata(other);
			if (follower && follower->Type == AssetType::AnimationClip && GltfImporter::FindClipSource(*record, follower->SubAssetKey) == key)
				kept = fmt::format("{} is {} from it: remove that one first", follower->Name,
					GltfImporter::FindClipOrigin(*record, follower->SubAssetKey) == ModelClipOrigin::Mirror ? "mirrored" : "drafted");
		}
		if (Item(probe, "Remove", "Remove", kept))
			shell.RunCommand("clip.remove", parameters);
	}

	void DrawButtons(EditorContext& context, EditorShell& shell, const AssetMetadata& asset, const std::string& unavailable, bool follows)
	{
		const AssetHandle model = asset.IsSubAsset() ? asset.Parent : asset.Handle;
		UI::ButtonStyle style;
		style.Enabled = unavailable.empty();
		if (asset.IsSubAsset())
		{
			const bool playing = IsPlaying(context, asset.Handle);
			UI::ButtonStyle play;
			play.Enabled = !context.IsPlaying();
			play.Active = playing;
			if (UI::ToolbarButton("AssetInspector.PlayClip", playing ? Icons::Square : Icons::Play, playing ? "Stop" : "Play",
				context.IsPlaying() ? "Stop the game first" : playing ? "The character stands as before again" : "Play the clip on the character in the scene", play))
			{
				TogglePlay(context, shell, asset.Handle);
			}
			ImGui::SameLine();
		}
		if (!follows)
		{
			if (UI::ToolbarButton("AssetInspector.EditInBlender", Icons::Bone, "Edit in Blender", unavailable.empty()
				? (asset.IsSubAsset() ? "Open the clip in Blender, in Pose Mode. Every save there comes back here"
					: "Open the character in Blender in Pose Mode, on the clip its file shows. Every save there comes back here") : unavailable.c_str(), style))
			{
				Edit(shell, asset.Handle);
			}
			ImGui::SameLine();
		}
		if (!asset.IsSubAsset())
		{
			if (UI::ToolbarButton("AssetInspector.NewAnimation", Icons::Plus, "New Animation...", unavailable.empty()
				? "Add a clip of your own, posed in Blender" : unavailable.c_str(), style))
			{
				shell.ShowNewAnimationDialog(model, UUID::Null(), 0.0f);
			}
			ImGui::SameLine();
		}
		if (UI::ToolbarButton("AssetInspector.MoreAnimation", Icons::Ellipsis, nullptr, follows ? "Edit in Blender and more" : "More"))
			ImGui::OpenPopup("AssetInspector.AnimationMenu");
		if (ImGui::BeginPopup("AssetInspector.AnimationMenu"))
		{
			if (asset.IsSubAsset())
			{
				DrawClipItems(context, shell, asset.Handle, "AssetInspector.Menu");
				ImGui::Separator();
				DrawClipFileItems(context, shell, asset.Handle, "AssetInspector.Menu");
			}
			else
				DrawModelItems(context, shell, model, "AssetInspector.Menu");
			ImGui::EndPopup();
		}
	}

	std::string DrawNotes(EditorContext& context, EditorShell& shell, AssetHandle model, std::string_view probe, bool unused)
	{
		const std::vector<BlenderNote>& notes = context.GetBlenderBridge().GetNotes(context, model);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		// A copy of what is chosen: running it changes the notes.
		std::optional<BlenderNote::Button> chosen;
		AssetHandle toggled = UUID::Null(); // A clip to play or stop
		std::vector<AssetHandle> used;      // Clips to move with
		AssetHandle asked = UUID::Null();   // One to ask about what it is for
		for (const BlenderNote& note : notes)
		{
			if (!unused && note.ID == "unused")
				continue;
			ImGui::PushID(note.ID.c_str());
			const bool warning = note.Level == NotificationLevel::Warning || note.Level == NotificationLevel::Error;
			const char* icon = note.ID == "working" ? Icons::RefreshCw : warning ? Icons::TriangleAlert : note.Level == NotificationLevel::Success ? Icons::Film : Icons::Info;
			ImGui::TextColored(warning ? colors.Warning : note.Level == NotificationLevel::Success ? colors.Success : colors.TextSecondary, "%s", icon);
			ImGui::SameLine();
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(note.Text.c_str());
			ImGui::PopTextWrapPos();
			UI::ItemProbe::Record(fmt::format("{}.{}", probe, note.ID), true, 0, note.Text);
			bool first = true;
			// Beside the button before it, or below when the panel is too narrow.
			const auto placeButton = [&first](const char* label)
			{
				const ImGuiStyle& style = ImGui::GetStyle();
				if (!first && ImGui::GetItemRectMax().x + style.ItemSpacing.x + UI::DialogButtonWidth(label) <= ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x)
					ImGui::SameLine();
				first = false;
			};
			UseForMovement::Stepping stepping;
			std::vector<AssetHandle> others; // Those that are no steps
			if (note.ID == "unused")
			{
				const std::vector<AssetHandle> unusedClips = context.GetBlenderBridge().GetUnusedClips(context, model);
				stepping = UseForMovement::FindStepping(context, model, unusedClips);
				std::copy_if(unusedClips.begin(), unusedClips.end(), std::back_inserter(others),
					[&stepping](AssetHandle clip) { return std::find(stepping.Clips.begin(), stepping.Clips.end(), clip) == stepping.Clips.end(); });
			}
			const bool canMove = !stepping.Clips.empty();
			if (canMove || !stepping.Reason.empty())
			{
				const std::string id = fmt::format("{}.{}.use", probe, note.ID);
				placeButton("Use for Movement");
				if (UI::DialogButton(id.c_str(), "Use for Movement", canMove, canMove))
					used = stepping.Clips;
				UI::ItemTooltip(UseForMovement::GetTooltip(stepping.Reason));
			}
			for (size_t index = 0; index < others.size(); index++)
			{
				const std::optional<AssetMetadata> metadata = context.GetAssetManager()->GetMetadata(others[index]);
				if (!metadata)
					continue;
				const std::string label = fmt::format("Use {}...", metadata->Name);
				placeButton(label.c_str());
				const std::string id = index == 0 ? fmt::format("{}.{}.useOther", probe, note.ID) : fmt::format("{}.{}.useOther{}", probe, note.ID, index + 1);
				if (UI::DialogButton(id.c_str(), label.c_str(), !canMove && index == 0))
					asked = others[index];
				UI::ItemTooltip(UseForMovement::c_UseTooltip);
			}
			for (const BlenderNote::Button& button : note.Buttons)
			{
				const std::string id = fmt::format("{}.{}.{}", probe, note.ID, button.ID);
				// The button that plays a clip also ends it.
				if (button.Command == "clip.play")
				{
					const AssetHandle clip = UUIDFromJson(button.Parameters.value("clip", nlohmann::json())).value_or(UUID::Null());
					const std::string label = IsPlaying(context, clip) ? fmt::format("Stop{}", button.Label.substr(std::min(button.Label.find(' '), button.Label.size()))) : button.Label;
					placeButton(label.c_str());
					if (UI::DialogButton(id.c_str(), label.c_str(), button.Primary && !canMove && others.empty(), !context.IsPlaying()))
						toggled = clip;
					UI::ItemTooltip(context.IsPlaying() ? "Stop the game first" : button.Tooltip);
					continue;
				}
				placeButton(button.Label.c_str());
				if (UI::DialogButton(id.c_str(), button.Label.c_str(), button.Primary))
					chosen = button;
				if (!button.Tooltip.empty())
					UI::ItemTooltip(button.Tooltip);
			}
			ImGui::PopID();
			ImGui::Spacing();
		}
		if (toggled.IsValid())
			TogglePlay(context, shell, toggled);
		if (!used.empty())
			shell.ShowUseForMovement(std::move(used));
		if (asked.IsValid())
			shell.ShowUseClip(asked);
		if (!chosen)
			return {};
		shell.RunCommand(chosen->Command, chosen->Parameters);
		return chosen->ID;
	}

}
