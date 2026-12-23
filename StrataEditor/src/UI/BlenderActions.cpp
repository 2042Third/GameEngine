#include "UI/BlenderActions.h"

#include "Editor/Blender/BlenderBridge.h"
#include "Editor/ClipPlayback.h"
#include "Editor/EditorContext.h"
#include "UI/EditorShell.h"
#include "UI/FileDialogs.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/Theme.h"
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

#include <vector>

namespace Strata::BlenderActions
{

	namespace
	{

		// A menu item, recorded for UI tests, whose tooltip says why it cannot be chosen.
		bool Item(std::string_view probe, const char* name, const std::string& label, const std::string& unavailable = {})
		{
			const bool enabled = unavailable.empty();
			const bool chosen = ImGui::MenuItem(label.c_str(), nullptr, false, enabled);
			UI::ItemProbe::Record(fmt::format("{}.{}", probe, name), enabled, 0, unavailable);
			if (!enabled && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
				UI::Tooltip(unavailable);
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
		if (file)
			shell.RunCommand("blender.link", { { "asset", UUIDToJson(model) }, { "blend", FileSystem::ToUTF8(*file) } });
	}

	void ShowInExplorer(const std::string& path)
	{
		if (!Platform::OpenWithDefaultApplication(FileSystem::ToUTF8(FileSystem::FromUTF8(path).parent_path())))
			ST_ERROR("The folder of '{}' cannot be shown", path);
	}

	void DrawModelItems(EditorContext& context, EditorShell& shell, AssetHandle model, std::string_view probe)
	{
		const std::string unavailable = BlenderBridge::DescribeUnavailable(context, model);
		const BlenderBridge& bridge = context.GetBlenderBridge();
		const std::filesystem::path blend = bridge.GetBlendFile(model);
		if (Item(probe, "EditInBlender", "Edit in Blender", unavailable))
			Edit(shell, model);
		if (Item(probe, "NewAnimation", "New Animation...", unavailable))
			shell.ShowNewAnimationDialog(model, UUID::Null());
		if (!blend.empty() && Item(probe, "BringIn", "Bring In Changes", unavailable))
			shell.RunCommand("blender.sync", { { "asset", UUIDToJson(model) } });
		if (Item(probe, "UseOwnFile", "Use My .blend...", unavailable))
			LinkOwnFile(context, shell, model);
		if (!blend.empty() && Item(probe, "ShowBlend", "Show Blender File in Explorer"))
			ShowInExplorer(FileSystem::ToUTF8(blend));
	}

	void DrawClipItems(EditorContext& context, EditorShell& shell, AssetHandle clip, std::string_view probe, std::optional<float> seconds)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(clip) : std::nullopt;
		if (!metadata)
			return;
		const nlohmann::json parameters = { { "clip", UUIDToJson(clip) } };
		const bool playing = context.GetClipPlayback().IsPlaying() && context.GetClipPlayback().GetClip() == clip;
		if (playing ? Item(probe, "Stop", "Stop") : Item(probe, "Play", "Play", context.IsPlaying() ? "Stop the game first" : ""))
			shell.RunCommand("clip.play", playing ? nlohmann::json { { "stop", true } } : parameters);
		const AssetHandle model = FindModel(*assets, clip);
		if (!model.IsValid())
			return;
		const ModelClipOrigin origin = GetOrigin(*assets, *metadata);
		const std::string unavailable = BlenderBridge::DescribeUnavailable(context, model);
		if (origin != ModelClipOrigin::Mirror)
		{
			if (Item(probe, "EditInBlender", "Edit in Blender", unavailable))
				Edit(shell, clip, seconds);
		}
		else
		{
			// What the person most likely means is the clip it follows; its own version only when they say so.
			const std::optional<nlohmann::json> record = assets->GetImportRecord(model);
			const std::string key = record ? GltfImporter::FindMirrorSource(*record, metadata->SubAssetKey) : std::string();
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
		if (Item(probe, "NewAnimation", "New Animation from Its Pose...", unavailable))
			shell.ShowNewAnimationDialog(model, clip);
	}

	void DrawClipFileItems(EditorContext& context, EditorShell& shell, AssetHandle clip, std::string_view probe)
	{
		const EditorAssetManager* assets = context.GetAssetManager();
		const std::optional<AssetMetadata> metadata = assets ? assets->GetMetadata(clip) : std::nullopt;
		if (!metadata || !FindModel(*assets, clip).IsValid())
			return;
		const nlohmann::json parameters = { { "clip", UUIDToJson(clip) } };
		const ModelClipOrigin origin = GetOrigin(*assets, *metadata);
		if (Item(probe, "Rename", "Rename..."))
			shell.ShowClipNameDialog(clip, false);
		if (Item(probe, "Mirror", "Add Mirrored Clip...", origin == ModelClipOrigin::Mirror ? "It is a mirrored clip itself" : ""))
			shell.ShowClipNameDialog(clip, true);
		if (origin == ModelClipOrigin::Blender && Item(probe, "GoBack", "Go Back to the Version Before"))
			shell.RunCommand("blender.restore", parameters);
		if (Item(probe, "Remove", origin == ModelClipOrigin::Blender ? "Remove the Version from Blender" : "Remove",
			origin == ModelClipOrigin::Model ? "It is in the model's own file" : ""))
		{
			shell.RunCommand("clip.remove", parameters);
		}
	}

	void DrawButtons(EditorContext& context, EditorShell& shell, const AssetMetadata& asset, const std::string& unavailable, bool mirrored)
	{
		const AssetHandle model = asset.IsSubAsset() ? asset.Parent : asset.Handle;
		UI::ButtonStyle style;
		style.Enabled = unavailable.empty();
		if (asset.IsSubAsset())
		{
			const ClipPlayback& playback = context.GetClipPlayback();
			const bool playing = playback.IsPlaying() && playback.GetClip() == asset.Handle;
			UI::ButtonStyle play;
			play.Enabled = !context.IsPlaying();
			play.Active = playing;
			if (UI::ToolbarButton("AssetInspector.PlayClip", playing ? Icons::Square : Icons::Play, playing ? "Stop" : "Play",
				context.IsPlaying() ? "Stop the game first" : "Play the clip on the character in the scene", play))
			{
				shell.RunCommand("clip.play", playing ? nlohmann::json { { "stop", true } } : nlohmann::json { { "clip", UUIDToJson(asset.Handle) } });
			}
			ImGui::SameLine();
		}
		if (!mirrored)
		{
			if (UI::ToolbarButton("AssetInspector.EditInBlender", Icons::Bone, "Edit in Blender", unavailable.empty()
				? "Open it in Blender in Pose Mode. Every save there comes back here" : unavailable.c_str(), style))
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
				shell.ShowNewAnimationDialog(model, UUID::Null());
			}
			ImGui::SameLine();
		}
		if (UI::ToolbarButton("AssetInspector.MoreAnimation", Icons::Ellipsis, nullptr, mirrored ? "Edit in Blender and more" : "More"))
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

	void DrawNotes(EditorContext& context, EditorShell& shell, AssetHandle model, std::string_view probe)
	{
		const std::vector<BlenderNote>& notes = context.GetBlenderBridge().GetNotes(context, model);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		// A copy of what is chosen: running it changes the notes.
		std::optional<BlenderNote::Button> chosen;
		for (const BlenderNote& note : notes)
		{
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
			for (const BlenderNote::Button& button : note.Buttons)
			{
				if (!first)
					ImGui::SameLine();
				first = false;
				if (UI::DialogButton(fmt::format("{}.{}.{}", probe, note.ID, button.ID).c_str(), button.Label.c_str(), button.Primary))
					chosen = button;
				if (!button.Tooltip.empty())
					UI::ItemTooltip(button.Tooltip);
			}
			ImGui::PopID();
			ImGui::Spacing();
		}
		if (chosen)
			shell.RunCommand(chosen->Command, chosen->Parameters);
	}

}
