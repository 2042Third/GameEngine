#include "Panels/AssetInspectorPanel.h"

#include "Editor/Blender/BlenderBridge.h"
#include "Editor/ClipMotion.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorCommandRunner.h"
#include "Editor/EditorCommands.h"
#include "Editor/EditorContext.h"
#include "Editor/LocomotionStart.h"
#include "Editor/ModelClipEdit.h"
#include "Editor/ModelSize.h"
#include "Editor/ThumbnailCache.h"
#include "Panels/AnimationGraphPanel.h"
#include "Panels/ClipTimelinePanel.h"
#include "UI/BlenderActions.h"
#include "UI/EditorActions.h"
#include "UI/EditorFonts.h"
#include "UI/EditorShell.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/ClipAnalysis.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetImporter.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Asset/GltfImporter.h>
#include <Strata/Asset/ModelClipFiles.h>
#include <Strata/Audio/AudioClip.h>
#include <Strata/Audio/AudioClipAsset.h>
#include <Strata/Audio/AudioEngine.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/JsonUtils.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Mesh.h>
#include <Strata/Renderer/Texture.h>
#include <Strata/Renderer/TextureStreamer.h>
#include <Strata/World/WorldAsset.h>

#include <imgui.h>
#include <imgui_internal.h> // ImGuiItemFlags_MixedValue: a part kept only as the place of others
#include <nlohmann/json.hpp>
#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		// The texture preview is at most this many text heights tall.
		constexpr float c_PreviewMaxHeightInFontSizes = 22.0f;
		// The thumbnail of a material, mesh, model or prefab is at most this many text heights on a side.
		constexpr float c_ThumbnailMaxSizeInFontSizes = 16.0f;
		// The waveform: this many text heights tall, with this many columns.
		constexpr float c_WaveformHeightInFontSizes = 4.0f;
		constexpr uint32_t c_WaveformColumns = 256;
		// A model's list of clips shows this many rows before it scrolls.
		constexpr size_t c_MaxClipRows = 8;

		// "1:05.3" for 65.3 seconds.
		std::string FormatDuration(float seconds)
		{
			const float clamped = std::max(seconds, 0.0f);
			const int minutes = static_cast<int>(clamped / 60.0f);
			return fmt::format("{}:{:04.1f}", minutes, clamped - static_cast<float>(minutes) * 60.0f);
		}

		std::string FormatBytes(uint64_t bytes)
		{
			if (bytes >= 1024ull * 1024ull)
				return fmt::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
			if (bytes >= 1024ull)
				return fmt::format("{:.1f} KB", static_cast<double>(bytes) / 1024.0);
			return fmt::format("{} bytes", bytes);
		}

		// "BC7 sRGB" for TextureFormat::BC7SRGB: the format's name with its color space apart.
		std::string GetTextureFormatDisplayName(TextureFormat format)
		{
			std::string name = TextureFormatToString(format);
			constexpr std::string_view c_SRGBSuffix = "SRGB";
			if (GetTextureFormatInfo(format).IsSRGB && name.size() > c_SRGBSuffix.size() && name.ends_with(c_SRGBSuffix))
				name = name.substr(0, name.size() - c_SRGBSuffix.size()) + " sRGB";
			return name;
		}

		// The preview's caption: size, the stored format (what Compression and Quality chose), mips and what the texture
		// takes on the GPU once uploaded.
		std::string DescribeTexture(const Texture& texture)
		{
			std::string caption = fmt::format("{} x {} \xC2\xB7 {} \xC2\xB7 {} mips", texture.GetWidth(), texture.GetHeight(),
				GetTextureFormatDisplayName(texture.GetSpecification().Format), texture.GetMipCount());
			if (texture.GetSpecification().Grayscale)
				caption += " \xC2\xB7 grayscale";
			if (const uint64_t gpuBytes = texture.GetMemoryUsage().GpuTextures; gpuBytes > 0)
				caption += fmt::format(" \xC2\xB7 {} on the GPU", FormatBytes(gpuBytes));
			return caption;
		}

		// An icon, a title and a hint, all centered (the hint's lines each).
		void DrawEmptyState(const char* icon, const char* title, const char* text)
		{
			const UI::ThemeColors& colors = UI::GetThemeColors();
			ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize()));
			UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Display);
			const float iconWidth = ImGui::CalcTextSize(icon).x;
			ImGui::SetCursorPosX(std::max((ImGui::GetContentRegionAvail().x - iconWidth) * 0.5f, 0.0f) + ImGui::GetCursorPosX());
			ImGui::TextColored(colors.TextDisabled, "%s", icon);
			ImGui::PopFont();
			UI::PushFont(UI::EditorFont::SemiBold, UI::TextSize::Body);
			const float titleWidth = ImGui::CalcTextSize(title).x;
			ImGui::SetCursorPosX(std::max((ImGui::GetContentRegionAvail().x - titleWidth) * 0.5f, 0.0f) + ImGui::GetCursorPosX());
			ImGui::TextUnformatted(title);
			ImGui::PopFont();
			UI::CenteredText("AssetInspector.Empty", text, colors.TextSecondary);
		}

	}

	void AssetInspectorPanel::OnImGuiRender(EditorPanelContext& panelContext)
	{
		EditorContext& context = panelContext.Context;
		const AssetHandle handle = context.GetInspectedAsset();
		// A number typed into a field belongs to the asset it was typed for.
		const UI::TypingTargetScope typing(static_cast<uint64_t>(handle));
		// What the preview voice plays stops with the asset it belongs to.
		if (handle != m_Shown)
		{
			m_AudioPreview.Stop();
			m_Shown = handle;
		}
		if (!handle.IsValid())
		{
			m_MaterialEditor.CommitPending(context);
			m_EffectEditor.CommitPending(context);
			DrawEmptyState(Icons::FileBox, "No asset inspected", "Click an asset in the Content Browser to see it here: a material's properties, how a "
				"texture, model or sound is imported, a texture's image.");
			return;
		}
		const std::optional<AssetMetadata> metadata = AssetManager::HasActive() ? AssetManager::GetActive()->GetMetadata(handle) : std::nullopt;
		if (!metadata)
		{
			DrawEmptyState(Icons::FileBox, "The asset is gone", "It was deleted or its project closed.");
			return;
		}

		EditorAssetManager* assets = context.GetAssetManager();
		const AssetImporter* importer = assets ? assets->GetImporter(handle) : nullptr;
		DrawHeader(*metadata);
		DrawActions(panelContext, *metadata, importer);
		if (assets && importer)
			DrawImportOutcome(*assets, *metadata);
		if (assets && (metadata->Type == AssetType::Model || metadata->Type == AssetType::AnimationClip))
			DrawBlender(panelContext, *assets, *metadata);
		// Above the long import settings: a model a hundred times too large is the first thing to fix.
		if (metadata->Type == AssetType::Model && assets && !metadata->IsSubAsset())
		{
			if (IsAnimationsOnly(context, *assets, *metadata))
			{
				const ClipsView& clips = GetClips(context, *assets, *metadata);
				DrawAnimationsOnly(clips);
				DrawClips(panelContext, clips);
			}
			else
			{
				DrawModelSize(panelContext, *assets, *metadata);
				// Above them too: what a character can do is what a person comes for.
				if (const ClipsView& clips = GetClips(context, *assets, *metadata); !clips.Rows.empty())
					DrawClips(panelContext, clips);
			}
		}

		if (metadata->Type == AssetType::Material)
		{
			// The lit sphere first: what the values below make of it shows as they change.
			DrawThumbnail(context, handle);
			if (UI::SectionHeader("AssetInspector.MaterialSection", (std::string(Icons::Palette) + "  Material").c_str()))
				m_MaterialEditor.Draw(panelContext, handle, "AssetInspector.Material");
		}
		if (metadata->Type == AssetType::ParticleSystem)
			m_EffectEditor.Draw(panelContext, handle, "AssetInspector.Effect");
		else
			m_EffectEditor.CommitPending(context);
		if (metadata->Type == AssetType::AnimationController)
			m_AnimationViews.DrawController(context, handle);
		else
			m_AnimationViews.Reset();
		if (metadata->Type == AssetType::Skeleton && UI::SectionHeader("AssetInspector.SkeletonSection", (std::string(Icons::Bone) + "  Joints").c_str()))
			m_AnimationViews.DrawSkeleton(handle);
		if (metadata->Type == AssetType::AnimationClip && assets && metadata->IsSubAsset())
		{
			// Above the long list of its keys: why a clip changed in the model still plays as it did.
			if (const std::string& origin = GetClips(context, *assets, *metadata).Origin; !origin.empty())
			{
				ImGui::Spacing();
				ImGui::TextWrapped("%s", origin.c_str());
				UI::ItemProbe::Record("AssetInspector.Clip.Origin", true, 0, origin);
				ImGui::Spacing();
			}
		}
		if (metadata->Type == AssetType::AnimationClip && UI::SectionHeader("AssetInspector.ClipSection", (std::string(Icons::Film) + "  Clip").c_str()))
			m_AnimationViews.DrawClip(context, handle);
		if (assets && importer)
		{
			if (metadata->IsSubAsset())
			{
				ImGui::Spacing();
				ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
				ImGui::TextWrapped("Imported with the file it comes from: inspect that asset to change how it is imported.");
				ImGui::PopStyleColor();
				if (UI::LinkButton("AssetInspector.InspectParent", "Inspect the source file", Icons::ArrowRight))
					context.SetInspectedAsset(metadata->Parent);
			}
			else if (!importer->GetSettingsProperties().empty())
			{
				DrawImportSettings(panelContext, *assets, *metadata, *importer);
			}
		}
		if (metadata->Type == AssetType::Texture)
			DrawTexturePreview(handle);
		else if (ThumbnailCache::HasThumbnail(metadata->Type) && metadata->Type != AssetType::Material && !(assets && IsAnimationsOnly(context, *assets, *metadata)))
			DrawThumbnail(context, handle);
		if (metadata->Type == AssetType::Model && assets)
		{
			const ClipsView& clips = GetClips(context, *assets, *metadata);
			DrawModelSummary(*assets, *metadata, clips);
		}
		if (metadata->Type == AssetType::AudioClip)
			DrawAudioPreview(handle);
		if (metadata->Type == AssetType::World && assets)
			DrawWorldSummary(*assets, *metadata);
		if (assets)
			DrawDetails(*assets, *metadata);
	}

	void AssetInspectorPanel::OnHidden(EditorPanelContext& context)
	{
		m_MaterialEditor.CommitPending(context.Context);
		m_EffectEditor.CommitPending(context.Context);
		m_AudioPreview.Stop();
	}

	void AssetInspectorPanel::DrawHeader(const AssetMetadata& metadata)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();

		// The type's icon on a tinted square, as tall as the title and the line under it.
		const float badge = std::round(ImGui::GetFrameHeight() * 1.75f);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		ImGui::Dummy(ImVec2(badge, badge));
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, ImVec2(min.x + badge, min.y + badge), ImGui::GetColorU32(UI::WithAlpha(colors.Accent, 0.14f)), style.FrameRounding * 2.0f);
		drawList->AddRect(min, ImVec2(min.x + badge, min.y + badge), ImGui::GetColorU32(UI::WithAlpha(colors.Accent, 0.4f)), style.FrameRounding * 2.0f);
		const char* icon = UI::GetAssetTypeIcon(metadata.Type);
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Title);
		const ImVec2 iconSize = ImGui::CalcTextSize(icon);
		drawList->AddText(ImVec2(min.x + (badge - iconSize.x) * 0.5f, min.y + (badge - iconSize.y) * 0.5f), ImGui::GetColorU32(colors.Accent), icon);
		ImGui::PopFont();

		ImGui::SameLine();
		ImGui::BeginGroup();
		UI::Heading(metadata.Name.empty() ? metadata.Path : metadata.Name, UI::TextSize::Title);
		UI::PushFont(UI::EditorFont::Regular, UI::TextSize::Caption);
		const std::string where = metadata.IsBuiltin() ? std::string("Built-in") : metadata.Path;
		const std::string subtitle = fmt::format("{} \xC2\xB7 {}", UI::GetAssetTypeDisplayName(metadata.Type), where);
		ImGui::TextColored(colors.TextSecondary, "%s", subtitle.c_str());
		ImGui::PopFont();
		ImGui::EndGroup();
		UI::ItemProbe::Record("AssetInspector.Header", true, 0, subtitle);

		const std::string id = UUIDToJson(metadata.Handle).get<std::string>();
		UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(colors.TextSecondary, "Handle %s", id.c_str());
		ImGui::PopFont();
		ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
		if (UI::IconButton("AssetInspector.CopyHandle", Icons::Copy, "Copy the handle (as commands and scripts take it)"))
			ImGui::SetClipboardText(id.c_str());
	}

	void AssetInspectorPanel::DrawActions(EditorPanelContext& panelContext, const AssetMetadata& metadata, const AssetImporter* importer)
	{
		EditorContext& context = panelContext.Context;
		const EditorCommandRegistry& commands = panelContext.Commands;
		const nlohmann::json asset = UUIDToJson(metadata.Handle);
		bool any = false;
		auto next = [&any]()
		{
			if (any)
				ImGui::SameLine();
			any = true;
		};
		if (metadata.Type == AssetType::Scene)
		{
			next();
			UI::ButtonStyle style;
			style.Enabled = metadata.Handle != context.GetSceneHandle() && !context.IsPlaying();
			const char* tooltip = style.Enabled ? "Open this scene for editing" : "The scene is open (or the editor is playing)";
			if (UI::ToolbarButton("AssetInspector.OpenScene", Icons::FolderOpen, "Open", tooltip, style))
			{
				// With a shell, the person has answered the question about unsaved changes by the time the scene opens; without one,
				// unsaved changes make the command fail.
				auto open = [&runner = panelContext.Runner, &context, &commands, asset](bool force)
				{
					RunEditorCommandDeferred(runner, context, commands, "scene.open", { { "scene", asset }, { "force", force } });
				};
				if (panelContext.Shell)
					panelContext.Shell->RequestDiscardChanges([open]() { open(true); });
				else
					open(false);
			}
		}
		if (metadata.Type == AssetType::AnimationController && context.GetAssetManager())
		{
			// A graph controller (version 2) opens in the Animation Graph panel, which shows what the Asset tab inspects.
			const Ref<AnimationController> controller = context.GetAssetManager()->GetAsset<AnimationController>(metadata.Handle);
			if (controller && controller->IsGraph())
			{
				next();
				UI::ButtonStyle style;
				style.Enabled = panelContext.Shell != nullptr;
				style.Primary = true;
				if (UI::ToolbarButton("AssetInspector.EditGraph", Icons::Workflow, "Edit Graph", "Open the graph in the Animation Graph panel (nodes, state "
					"machines, parameters, bone masks)", style) && panelContext.Shell)
					panelContext.Shell->ShowPanel(AnimationGraphPanels::c_Graph);
			}
		}
		if (metadata.Type == AssetType::World && context.GetAssetManager())
		{
			// Open edits the world: its persistent scene, with the cells around the camera.
			const Ref<WorldAsset> world = context.GetAssetManager()->GetAsset<WorldAsset>(metadata.Handle);
			const AssetHandle persistent = world ? world->GetData().PersistentScene : UUID::Null();
			next();
			UI::ButtonStyle openStyle;
			openStyle.Enabled = persistent.IsValid() && persistent != context.GetSceneHandle() && !context.IsPlaying();
			const char* openTooltip = !world ? "The world is loading" : !persistent.IsValid() ? "The world names no persistent scene"
				: openStyle.Enabled ? "Open the world for editing: its persistent scene, with the cells around the camera" : "The world is open (or the editor is playing)";
			if (UI::ToolbarButton("AssetInspector.OpenWorld", Icons::FolderOpen, "Open", openTooltip, openStyle))
			{
				auto open = [&runner = panelContext.Runner, &context, &commands, scene = UUIDToJson(persistent)](bool force)
				{
					RunEditorCommandDeferred(runner, context, commands, "scene.open", { { "scene", scene }, { "force", force } });
				};
				if (panelContext.Shell)
					panelContext.Shell->RequestDiscardChanges([open]() { open(true); });
				else
					open(false);
			}
			// Cook measures the changed cells off the frame (world.cook); with the world open it also sizes its physics.
			next();
			UI::ButtonStyle cookStyle;
			cookStyle.Enabled = !m_Cook->Running && !context.IsPlaying();
			if (UI::ToolbarButton("AssetInspector.CookWorld", Icons::Gauge, "Cook", "Measure the cells that changed (entities, bodies, bounds) into the "
				"world's index, and with the world open size its physics for the busiest place a source can stand (world.cook)", cookStyle))
			{
				m_Cook->Running = true;
				m_Cook->World = metadata.Handle;
				m_Cook->Outcome.clear();
				panelContext.Runner.Run(context, commands, "world.cook", { { "world", asset } }, [state = m_Cook](const EditorCommandResult& result)
				{
					state->Running = false;
					state->Failed = !result.Success;
					if (result.Success)
					{
						state->Outcome = fmt::format("Cooked {} cells ({} read again): at most {} bodies in reach, a capacity of {} recommended",
							result.Value.value("cells", 0), result.Value.value("cellsRead", 0), result.Value.value("maxBodiesInRadius", 0),
							result.Value.value("recommendedMaxBodies", 0));
					}
					else
					{
						state->Outcome = result.Error;
						ST_ERROR("Cook: {}", result.Error);
					}
				}, CommandOrigin { CommandSource::UI });
			}
		}
		if (metadata.Type == AssetType::Prefab && panelContext.Shell)
		{
			next();
			UI::ButtonStyle style;
			style.Enabled = metadata.Handle != context.GetEditedPrefab() && !context.IsPlaying() && !context.IsSceneLoading();
			const char* tooltip = style.Enabled ? "Edit the prefab alone (prefab edit mode): the scene waits behind it, Back returns to it"
				: "The prefab is being edited, or a scene or prefab is being opened, or the editor is playing";
			if (UI::ToolbarButton("AssetInspector.EditPrefab", Icons::Package, "Edit Prefab", tooltip, style))
				panelContext.Shell->EditPrefab(metadata.Handle);
		}
		const bool placeable = metadata.Type == AssetType::Prefab
			|| (metadata.Type == AssetType::Model && !(context.GetAssetManager() && IsAnimationsOnly(context, *context.GetAssetManager(), metadata)));
		if (placeable)
		{
			next();
			UI::ButtonStyle style;
			style.Enabled = !context.IsEditingPrefab();
			if (UI::ToolbarButton("AssetInspector.AddToScene", Icons::Plus, "Add to Scene", style.Enabled ? "Instantiate it at the top level of the scene, "
				"where the view looks" : "Prefabs do not nest yet: the prefab edited cannot hold an instance. Go back to the scene (Back in the Hierarchy) "
				"to add it there", style))
				EditorActions::InstantiatePrefab(context, commands, metadata.Handle);
		}
		if (metadata.Type == AssetType::AnimationClipSetup)
		{
			// The Clip Timeline shows the clip setup inspected last: this one.
			next();
			UI::ButtonStyle style;
			style.Enabled = panelContext.Shell != nullptr;
			if (UI::ToolbarButton("AssetInspector.EditEvents", Icons::Clapperboard, "Edit Events", "Place the clip's events and sync track on a timeline "
				"(the Clip Timeline)", style))
			{
				panelContext.Shell->ShowPanel(ClipTimelinePanel::c_PanelId);
			}
		}
		if (metadata.Type == AssetType::AnimationClip && context.GetAssetManager())
		{
			next();
			const std::optional<ClipMotion> motion = ClipMotion::Find(*context.GetAssetManager(), metadata.Handle);
			UseForMovement::DrawButton(panelContext, "AssetInspector.UseForMovement", std::span(&metadata.Handle, 1),
				motion && !motion->Facts ? motion->Reason : std::string());
			next();
			UI::ButtonStyle useStyle;
			useStyle.Enabled = panelContext.Shell != nullptr;
			if (UI::ToolbarButton("AssetInspector.Use", Icons::Workflow, "Use...", UseForMovement::c_UseTooltip, useStyle))
				panelContext.Shell->ShowUseClip(metadata.Handle);
			next();
			if (UI::ToolbarButton("AssetInspector.SetUpEvents", Icons::Clapperboard, "Set Up Events", "Make a clip setup (.stclip) of this clip beside its "
				"file: its events, sync track and how animation graphs play it, edited in the Clip Timeline (clip.create)"))
			{
				const size_t slash = metadata.Path.rfind('/');
				const std::string folder = slash == std::string::npos ? std::string() : metadata.Path.substr(0, slash);
				const std::string path = CommandUtils::MakeUniqueAssetPath(*context.GetAssetManager(), folder, metadata.Name, ".stclip", "Clip");
				const nlohmann::json created = RunEditorCommand(context, commands, "clip.create", { { "path", path }, { "source", asset } });
				const std::optional<UUID> setup = created.is_object() ? UUIDFromJson(created.value("asset", nlohmann::json())) : std::nullopt;
				if (setup)
				{
					context.SetInspectedAsset(*setup);
					if (panelContext.Shell)
						panelContext.Shell->ShowPanel(ClipTimelinePanel::c_PanelId);
				}
			}
		}
		// A native document (a material, a scene) is the asset itself: importing it again would read what is already loaded.
		if (importer && !metadata.IsSubAsset() && !importer->StoresSourceDirectly())
		{
			next();
			UI::ButtonStyle style;
			style.Enabled = !m_Apply->Running;
			if (UI::ToolbarButton("AssetInspector.Reimport", Icons::RotateCcw, "Reimport", "Import the file again (in the background)", style))
			{
				m_Apply->Running = true;
				panelContext.Runner.Run(context, commands, "asset.reimport", { { "asset", asset } }, [state = m_Apply](const EditorCommandResult& result)
				{
					state->Running = false;
					state->Error = result.Success ? std::string() : result.Error;
					if (!result.Success)
						ST_ERROR("Reimport: {}", result.Error);
				}, CommandOrigin { CommandSource::UI });
				m_Apply->Settings = context.GetAssetManager()->GetImportSettings(metadata.Handle);
			}
		}
		if (any)
			ImGui::Spacing();
	}

	void AssetInspectorPanel::DrawImportSettings(EditorPanelContext& panelContext, EditorAssetManager& assets, const AssetMetadata& metadata, const AssetImporter& importer)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const ImGuiStyle& style = ImGui::GetStyle();
		EditorContext& context = panelContext.Context;

		// The draft follows the asset's settings where it has no edits of its own (an undo, an agent's change); an applied draft
		// becomes the settings.
		const nlohmann::json current = assets.GetImportSettings(metadata.Handle);
		const bool otherAsset = m_Draft.Asset != metadata.Handle;
		if (otherAsset || (m_Draft.Edited == m_Draft.Saved && m_Draft.Saved != current))
		{
			m_Draft = ImportDraft { metadata.Handle, current, current };
		}
		else if (m_Draft.Saved != current)
		{
			nlohmann::json edited = current;
			for (const auto& [key, value] : m_Draft.Edited.items())
			{
				const auto saved = m_Draft.Saved.find(key);
				if (saved == m_Draft.Saved.end() || *saved != value)
					edited[key] = value;
			}
			m_Draft.Edited = std::move(edited);
			m_Draft.Saved = current;
		}
		// Why an import failed is told for as long as the asset has the settings it failed with: an undo repairs it.
		if (otherAsset || (!m_Apply->Running && m_Apply->Settings != current))
			m_Apply->Error.clear();

		if (!UI::SectionHeader("AssetInspector.ImportSettings", (std::string(Icons::Settings2) + "  Import Settings").c_str()))
			return;
		const bool importing = m_Apply->Running || assets.IsImportPending(metadata.Handle);
		const bool animationsOnly = IsAnimationsOnly(panelContext.Context, assets, metadata);
		if (UI::BeginPropertyTable("Settings"))
		{
			ImGui::BeginDisabled(importing);
			for (const PropertyInfo& property : importer.GetSettingsProperties())
			{
				if (property.IsHidden())
					continue;
				// Of a file of clips alone, the settings of meshes, materials and textures change nothing.
				if (animationsOnly && property.Name != "Scale" && property.Name != "IncludeNodes" && property.Name != "ExcludeNodes")
					continue;
				PropertyValue value = property.GetValue(&m_Draft.Edited);
				const std::string probe = "AssetInspector.Import." + property.Name;
				// A setting the other settings make moot (Quality of an uncompressed texture) is shown disabled, with why.
				const std::string inactive = importer.GetInactiveReason(property.Name, m_Draft.Edited);
				const std::string tooltip = inactive.empty() ? property.Tooltip : fmt::format("{}\n\nNo effect now: {}.", property.Tooltip, inactive);
				UI::PropertyLabel(property.DisplayName, tooltip, probe);
				PropertyWidgetOptions options;
				options.ProbeKey = probe;
				if (property.Name == "LeftFoot" || property.Name == "RightFoot")
					options.TextHint = GetFootHint(assets, metadata.Handle, property.Name == "LeftFoot");
				ImGui::BeginDisabled(!inactive.empty());
				if (DrawPropertyWidget(property, value, *context.GetActiveScene(), options).Changed)
				{
					std::string error;
					if (!property.SetValue(&m_Draft.Edited, value, &error))
						ST_WARN("{}: {}", property.Name, error);
				}
				ImGui::EndDisabled();
				UI::ItemProbe::Record(probe + ".Active", inactive.empty(), 0, inactive);
				// A model's size beside its Scale: what checking units looks at.
				if (property.Name == "Scale" && metadata.Type == AssetType::Model && !animationsOnly)
					DrawImportedSize(context, assets, metadata);
			}
			ImGui::EndDisabled();
			UI::EndPropertyTable();
		}
		if (metadata.Type == AssetType::Model && dynamic_cast<const GltfImporter*>(&importer) && !animationsOnly)
		{
			ImGui::BeginDisabled(importing);
			DrawModelParts(panelContext, assets, metadata);
			ImGui::EndDisabled();
		}

		// Revert and Apply at the right; what the import does at the left.
		const bool edited = m_Draft.Edited != m_Draft.Saved;
		ImGui::Spacing();
		if (importing)
		{
			ImGui::AlignTextToFramePadding();
			ImGui::TextColored(colors.Info, "%s  Importing...", Icons::LoaderCircle);
		}
		else if (!m_Apply->Error.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Error);
			ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x * 0.5f);
			ImGui::TextUnformatted(m_Apply->Error.c_str());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("AssetInspector.ApplyError", true, 0, m_Apply->Error);
		}
		else if (edited)
		{
			ImGui::AlignTextToFramePadding();
			ImGui::TextColored(colors.Warning, "Not applied");
		}
		const float revertWidth = UI::DialogButtonWidth("Revert");
		const float applyWidth = UI::DialogButtonWidth("Apply");
		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - revertWidth - applyWidth - style.ItemSpacing.x));
		if (UI::DialogButton("AssetInspector.Revert", "Revert", false, edited && !importing))
		{
			m_Draft.Edited = m_Draft.Saved;
			m_Apply->Error.clear();
		}
		ImGui::SameLine();
		if (UI::DialogButton("AssetInspector.Apply", "Apply", true, edited && !importing))
		{
			// Only the settings the draft changed (asset.setImportSettings merges them into the others): a setting the
			// importer does not describe, e.g. from a .meta of another engine version, stays as it is instead of making the
			// command refuse every Apply.
			nlohmann::json changes = nlohmann::json::object();
			for (const auto& [key, value] : m_Draft.Edited.items())
			{
				const auto saved = m_Draft.Saved.find(key);
				if (saved == m_Draft.Saved.end() || *saved != value)
					changes[key] = value;
			}
			m_Apply->Running = true;
			m_Apply->Error.clear();
			panelContext.Runner.Run(context, panelContext.Commands, "asset.setImportSettings",
				{ { "asset", UUIDToJson(metadata.Handle) }, { "settings", std::move(changes) } }, [state = m_Apply](const EditorCommandResult& result)
			{
				state->Running = false;
				state->Error = result.Success ? std::string() : result.Error;
				if (!result.Success)
					ST_ERROR("Import settings: {}", result.Error);
			}, CommandOrigin { CommandSource::UI });
			// The command has written the settings by now; their import goes on.
			m_Apply->Settings = assets.GetImportSettings(metadata.Handle);
		}
		ImGui::Spacing();
	}

	void AssetInspectorPanel::DrawTexturePreview(AssetHandle handle)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		if (!UI::SectionHeader("AssetInspector.Preview", (std::string(Icons::Image) + "  Preview").c_str()))
			return;
		// Requested every frame it is shown, like everything that draws assets (it may be evicted otherwise).
		const Ref<Texture> texture = AssetManager::GetAsset<Texture>(handle);
		if (!texture || texture->GetWidth() == 0 || texture->GetHeight() == 0)
		{
			ImGui::TextColored(colors.TextSecondary, "%s", AssetManager::GetAssetState(handle) == AssetState::Failed ? "The texture could not be loaded" : "Loading...");
			return;
		}
		const float width = std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
		const float aspect = static_cast<float>(texture->GetHeight()) / static_cast<float>(texture->GetWidth());
		const float height = std::min(width * aspect, ImGui::GetFontSize() * c_PreviewMaxHeightInFontSizes);
		const float shownWidth = height / aspect;
		// The mip level the preview's pixels need streams in like a view's would (TextureStreamer).
		if (TextureStreamer* streamer = TextureStreamer::Find(*AssetManager::GetActive()))
		{
			const float pixels = height * ImGui::GetIO().DisplayFramebufferScale.y;
			streamer->RequestLevel(handle, TextureStreamingPolicy::ComputeWantedLevel(texture->GetHeight(), texture->GetMipCount(), 1.0f, pixels));
		}
		const ImVec2 min(ImGui::GetCursorScreenPos().x + (width - shownWidth) * 0.5f, ImGui::GetCursorScreenPos().y);
		ImGui::Dummy(ImVec2(width, height));
		const ImVec2 max(min.x + shownWidth, min.y + height);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, ImGui::GetColorU32(colors.Chrome));
		// As its content looks (sRGB, grayscale and two-channel normal maps each shown as materials read them), sampled the
		// way the texture is set to be (pixel art stays crisp).
		if (nvrhi::ITexture* gpuTexture = texture->GetGPUTexture())
		{
			// What is clear shows a mid-gray checkerboard, on which dark and light shapes both read (an opaque texture covers it).
			UI::Checkerboard(drawList, min, max, std::round(ImGui::GetFontSize() * 0.75f), colors.TextSecondary, colors.TextDisabled);
			UI::TextureImage(drawList, static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(gpuTexture)), texture->GetSpecification(), min, max);
		}
		drawList->AddRect(min, max, ImGui::GetColorU32(colors.Border));
		UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
		const std::string caption = DescribeTexture(*texture);
		ImGui::TextColored(colors.TextSecondary, "%s", caption.c_str());
		UI::ItemProbe::Record("AssetInspector.Preview.Caption", true, 0, caption);
		ImGui::PopFont();
	}

	void AssetInspectorPanel::DrawThumbnail(EditorContext& context, AssetHandle handle)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		if (!UI::SectionHeader("AssetInspector.Preview", (std::string(Icons::Image) + "  Preview").c_str()))
			return;
		ThumbnailCache* thumbnails = context.GetThumbnails();
		const float width = std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
		const float side = std::round(std::min(width, ImGui::GetFontSize() * c_ThumbnailMaxSizeInFontSizes));
		// Rendered at the pixels it covers (the thumbnail shows until then).
		nvrhi::ITexture* thumbnail = thumbnails ? thumbnails->RequestPreview(handle, static_cast<uint32_t>(side)) : nullptr;
		const ImVec2 min(std::round(ImGui::GetCursorScreenPos().x + (width - side) * 0.5f), ImGui::GetCursorScreenPos().y);
		ImGui::Dummy(ImVec2(width, side));
		const ImVec2 max(min.x + side, min.y + side);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, ImGui::GetColorU32(colors.Chrome));
		if (thumbnail)
		{
			// Display colors, drawn as they are (ImGuiTextureDisplay::Direct).
			drawList->AddImage(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(thumbnail)), min, max);
		}
		else
		{
			const char* text = !thumbnails ? "No preview without a GPU"
				: thumbnails->IsWithoutPicture(handle) ? "Nothing to picture: no mesh and no text in the world"
				: thumbnails->GetState(handle) == ThumbnailState::Unavailable ? "No preview: it could not be rendered" : "Rendering the preview...";
			const ImVec2 size = ImGui::CalcTextSize(text);
			drawList->AddText(ImVec2(std::round((min.x + max.x - size.x) * 0.5f), std::round((min.y + max.y - size.y) * 0.5f)), ImGui::GetColorU32(colors.TextSecondary), text);
		}
		drawList->AddRect(min, max, ImGui::GetColorU32(colors.Border));
		UI::ItemProbe::RecordRect("AssetInspector.Thumbnail", min, max, thumbnail != nullptr, 0, thumbnail ? std::to_string(thumbnail->getDesc().width) : std::string());
	}

	void AssetInspectorPanel::DrawModelSummary(EditorAssetManager& assets, const AssetMetadata& metadata, const ClipsView& clips)
	{
		if (!UI::SectionHeader("AssetInspector.Model", (std::string(Icons::Boxes) + "  Model").c_str()))
			return;
		// The import's sub-assets by type; the meshes' triangles and levels of detail once they are loaded (requested while
		// the summary shows, like everything that draws assets).
		const AssetImportInfo import = assets.GetImportInfo(metadata.Handle);
		uint32_t meshes = 0;
		uint32_t materials = 0;
		uint32_t textures = 0;
		uint32_t skeletons = 0;
		uint32_t animations = 0;
		uint32_t others = 0;
		uint64_t triangles = 0;
		size_t levels = 0;
		uint32_t loading = 0;
		for (AssetHandle subAsset : import.SubAssets)
		{
			switch (assets.GetAssetType(subAsset))
			{
				case AssetType::Mesh:
				{
					meshes++;
					const Ref<Mesh> mesh = std::static_pointer_cast<Mesh>(assets.GetAsset(subAsset, AssetPriority::Low));
					if (!mesh)
					{
						loading += assets.GetAssetState(subAsset) == AssetState::Failed ? 0 : 1;
						break;
					}
					triangles += mesh->GetTriangleCount();
					for (const Submesh& submesh : mesh->GetSubmeshes())
						levels = std::max(levels, submesh.LODs.size());
					break;
				}
				case AssetType::Material:
					materials++;
					break;
				case AssetType::Texture:
					textures++;
					break;
				case AssetType::Skeleton:
					skeletons++;
					break;
				case AssetType::AnimationClip:
					animations++;
					break;
				default:
					others++;
					break;
			}
		}
		if (!UI::BeginPropertyTable("Model"))
			return;
		auto row = [](const char* label, const char* tooltip, const std::string& value, const char* probe)
		{
			UI::PropertyLabel(label, tooltip);
			ImGui::TextUnformatted(value.c_str());
			UI::ItemProbe::Record(probe, true, 0, value);
		};
		if (meshes + materials + textures > 0 || animations == 0)
		{
			row("Meshes", "Meshes the import made (one per mesh of the file)", std::to_string(meshes), "AssetInspector.Model.Meshes");
			const std::string triangleText = loading > 0 ? fmt::format("{} ({} meshes loading)", triangles, loading) : std::to_string(triangles);
			row("Triangles", "Of every mesh at full detail", triangleText, "AssetInspector.Model.Triangles");
			row("Levels of Detail", "The most levels a mesh has, full detail included", std::to_string(std::max<size_t>(levels, meshes > 0 ? 1 : 0)),
				"AssetInspector.Model.Levels");
			row("Materials", "Materials the import made", std::to_string(materials), "AssetInspector.Model.Materials");
			row("Textures", "Images the file embeds or names", std::to_string(textures), "AssetInspector.Model.Textures");
		}
		// Only models with skins or animations have these, so static models keep their short summary.
		if (skeletons > 0)
			row("Skeletons", "Joint hierarchies of the file's skins (an Animator's Skeleton)", std::to_string(skeletons), "AssetInspector.Model.Skeletons");
		if (animations > 0)
			row("Animations", "Clips of the file's animations and those kept beside it (states of an animation controller play them)", clips.Count,
				"AssetInspector.Model.Animations");
		if (others > 0)
			row("Other", "Further sub-assets", std::to_string(others), "AssetInspector.Model.Other");
		UI::EndPropertyTable();
	}

	const AssetInspectorPanel::ClipsView& AssetInspectorPanel::GetClips(const EditorContext& context, EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		ClipsView& view = m_Clips;
		if (view.Handle == metadata.Handle && view.ChangeVersion == assets.GetChangeVersion())
			return view;
		view = {};
		view.Handle = metadata.Handle;
		view.ChangeVersion = assets.GetChangeVersion();
		const AssetHandle model = metadata.IsSubAsset() ? metadata.Parent : metadata.Handle;
		if (assets.GetAssetType(model) != AssetType::Model)
			return view;
		view.HasSkeleton = LocomotionStart::FindSkeleton(assets, model).IsValid();
		view.Animated = BlenderActions::FindModel(assets, metadata.Handle);
		if (view.Animated.IsValid())
			view.Unavailable = BlenderBridge::DescribeUnavailable(context, view.Animated);

		const nlohmann::json record = assets.GetImportRecord(model).value_or(nlohmann::json());
		std::vector<AssetMetadata> clips;
		for (const AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
		{
			if (std::optional<AssetMetadata> clip = assets.GetMetadata(subAsset); clip && clip->Type == AssetType::AnimationClip)
				clips.push_back(std::move(*clip));
		}
		auto findSource = [&record, &clips](const AssetMetadata& clip)
		{
			std::string source = GltfImporter::FindClipSource(record, clip.SubAssetKey);
			const std::string key = std::string(ModelClipFile::c_SubAssetPrefix) + source;
			const auto it = std::find_if(clips.begin(), clips.end(), [&key](const AssetMetadata& other) { return other.SubAssetKey == key; });
			return it != clips.end() ? it->Name : source;
		};

		if (metadata.IsSubAsset())
		{
			const std::string file = FileSystem::ToUTF8(FileSystem::FromUTF8(metadata.Path).filename()) + std::string(ModelClipFile::c_Extension);
			const ModelClipOrigin origin = GltfImporter::FindClipOrigin(record, metadata.SubAssetKey);
			if (origin == ModelClipOrigin::Blender)
			{
				const std::vector<ModelOwnClip> own = GltfImporter::FindOwnClips(record);
				const bool replaces = std::any_of(own.begin(), own.end(), [&metadata](const ModelOwnClip& clip)
				{
					return std::string(ModelClipFile::c_SubAssetPrefix) + clip.Key == metadata.SubAssetKey;
				});
				view.Origin = fmt::format("From Blender, kept in {}{}", file, replaces ? ". It plays in place of the model's own clip" : "");
			}
			else if (origin == ModelClipOrigin::Mirror)
			{
				view.Origin = fmt::format("Mirrored from {}, kept in {}", findSource(metadata), file);
				view.Follows = true;
			}
			else if (origin == ModelClipOrigin::Draft)
			{
				view.Origin = fmt::format("Drafted from {}, kept in {}", findSource(metadata), file);
				view.Follows = true;
			}
			return view;
		}

		size_t blender = 0;
		size_t mirrored = 0;
		size_t drafted = 0;
		for (const AssetMetadata& clip : clips)
		{
			ClipsView::Row& row = view.Rows.emplace_back(ClipsView::Row { clip.Handle, clip.Name, {} });
			switch (GltfImporter::FindClipOrigin(record, clip.SubAssetKey))
			{
				case ModelClipOrigin::Blender:
					blender++;
					row.Origin = "from Blender";
					break;
				case ModelClipOrigin::Mirror:
					mirrored++;
					row.Origin = fmt::format("mirrors {}", findSource(clip));
					break;
				case ModelClipOrigin::Draft:
					drafted++;
					row.Origin = fmt::format("drafted from {}", findSource(clip));
					break;
				case ModelClipOrigin::Model:
					break;
			}
		}
		// The list shows a few rows at a time: what is not the model's own comes first.
		std::stable_partition(view.Rows.begin(), view.Rows.end(), [](const ClipsView::Row& row) { return !row.Origin.empty(); });
		view.Count = std::to_string(clips.size());
		std::string made;
		for (const auto& [count, how] : { std::pair(blender, "from Blender"), std::pair(drafted, "drafted"), std::pair(mirrored, "mirrored") })
		{
			if (count > 0)
				made += fmt::format("{}{} {}", made.empty() ? "" : ", ", count, how);
		}
		if (!made.empty())
			view.Count += fmt::format(" ({})", made);
		if (const size_t alone = ModelClipEdit::CountClipsAlone(assets, model); alone > 0)
			view.AnimationsOnly = fmt::format("Animations only: {} clip{}", alone, alone == 1 ? "" : "s");
		return view;
	}

	bool AssetInspectorPanel::IsAnimationsOnly(const EditorContext& context, EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		return metadata.Type == AssetType::Model && !metadata.IsSubAsset() && !GetClips(context, assets, metadata).AnimationsOnly.empty();
	}

	void AssetInspectorPanel::DrawAnimationsOnly(const ClipsView& clips)
	{
		ImGui::Spacing();
		ImGui::Text("%s  %s", Icons::Film, clips.AnimationsOnly.c_str());
		UI::ItemProbe::Record("AssetInspector.Model.AnimationsOnly", true, 0, clips.AnimationsOnly);
		ImGui::PushStyleColor(ImGuiCol_Text, UI::GetThemeColors().TextSecondary);
		ImGui::TextWrapped("The file has no mesh to show or place. Its clips play on any character whose joints have the same names: choose them in an "
			"animation controller or an Animator.");
		ImGui::PopStyleColor();
		ImGui::Spacing();
	}

	void AssetInspectorPanel::DrawBlender(EditorPanelContext& panelContext, EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		EditorContext& context = panelContext.Context;
		const ClipsView& view = GetClips(context, assets, metadata);
		const AssetHandle model = view.Animated;
		if (!model.IsValid() || !panelContext.Shell)
			return;
		BlenderActions::DrawButtons(context, *panelContext.Shell, metadata, view.Unavailable, view.Follows);
		if (!metadata.IsSubAsset())
		{
			const std::filesystem::path blend = context.GetBlenderBridge().GetBlendFile(model);
			if (!blend.empty())
			{
				const std::string path = FileSystem::ToUTF8(blend);
				const std::string text = fmt::format("{}{}", FileSystem::ToUTF8(blend.filename()), context.GetBlenderBridge().IsWindowOpen(model) ? " (open in Blender)" : "");
				if (UI::LinkButton("AssetInspector.BlenderFile", text, Icons::FileBox, path.c_str()))
					BlenderActions::ShowInFolder(blend);
			}
		}
		else
		{
			const std::vector<AssetHandle>& unused = context.GetBlenderBridge().GetUnusedClips(context, model);
			if (std::find(unused.begin(), unused.end(), metadata.Handle) != unused.end())
			{
				ImGui::TextColored(UI::GetThemeColors().Success, "%s  New, not used yet", Icons::Film);
				UI::ItemProbe::Record("AssetInspector.Clip.Unused", true, 0, metadata.Name);
			}
		}
		ImGui::Spacing();
		// A clip's own tab says above that nothing uses it yet, and plays it.
		BlenderActions::DrawNotes(context, *panelContext.Shell, model, "AssetInspector.Note", !metadata.IsSubAsset());
	}

	void AssetInspectorPanel::DrawClips(EditorPanelContext& panelContext, const ClipsView& clips)
	{
		EditorContext& context = panelContext.Context;
		if (!UI::SectionHeader("AssetInspector.Clips", (std::string(Icons::Film) + "  Clips").c_str(), ImGuiTreeNodeFlags_DefaultOpen, clips.Count))
			return;
		// A character that came with clips: its first graph.
		if (clips.HasSkeleton && clips.AnimationsOnly.empty() && !clips.Rows.empty() && panelContext.Shell)
		{
			UI::ButtonStyle style;
			style.Enabled = !context.IsPlaying();
			if (UI::ToolbarButton("AssetInspector.MakeItWalk", Icons::Footprints, "Make It Walk...", context.IsPlaying() ? "Stop the game first"
				: "Makes an animation graph from these clips: the character stands, walks and runs as it moves (animgraph.startLocomotion)", style))
			{
				panelContext.Shell->ShowStartLocomotion(clips.Handle, UUID::Null());
			}
		}
		const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
		const float height = rowHeight * static_cast<float>(std::min(clips.Rows.size(), c_MaxClipRows));
		AssetHandle inspected = UUID::Null();
		static const std::vector<AssetHandle> s_None;
		const std::vector<AssetHandle>& unused = clips.Animated.IsValid() ? context.GetBlenderBridge().GetUnusedClips(context, clips.Animated) : s_None;
		if (ImGui::BeginChild("AssetInspector.Clips.List", ImVec2(0.0f, height)))
		{
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(clips.Rows.size()), rowHeight);
			while (clipper.Step())
			{
				for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; index++)
				{
					const ClipsView::Row& row = clips.Rows[static_cast<size_t>(index)];
					ImGui::PushID(index);
					const float left = ImGui::GetCursorPosX();
					if (ImGui::Selectable("##Clip"))
						inspected = row.Clip;
					const bool isNew = std::find(unused.begin(), unused.end(), row.Clip) != unused.end();
					UI::ItemProbe::Record("AssetInspector.Clips." + row.Name, true, 0, isNew ? row.Origin + ", new, not used yet" : row.Origin);
					if (panelContext.Shell && ImGui::BeginPopupContextItem("ClipMenu"))
					{
						BlenderActions::DrawClipItems(context, *panelContext.Shell, row.Clip, "AssetInspector.ClipMenu");
						ImGui::Separator();
						BlenderActions::DrawClipFileItems(context, *panelContext.Shell, row.Clip, "AssetInspector.ClipMenu");
						ImGui::EndPopup();
					}
					ImGui::SameLine(left + ImGui::GetStyle().FramePadding.x);
					ImGui::TextUnformatted(row.Name.c_str());
					if (!row.Origin.empty())
					{
						ImGui::SameLine();
						ImGui::TextColored(UI::GetThemeColors().TextSecondary, "%s", row.Origin.c_str());
					}
					if (isNew)
					{
						ImGui::SameLine();
						ImGui::TextColored(UI::GetThemeColors().Success, "New, not used yet");
					}
					ImGui::PopID();
				}
			}
		}
		ImGui::EndChild();
		if (inspected.IsValid())
			context.SetInspectedAsset(inspected);
	}

	const AssetInspectorPanel::ModelSizeView& AssetInspectorPanel::GetModelSize(EditorContext& context, EditorAssetManager& assets, AssetHandle handle)
	{
		// Measured again when the model, its import or what is loaded changed, and while it measures; otherwise the frame
		// reuses the texts (no measure, no import settings copied, nothing formatted).
		ModelSizeView& view = m_ModelSize;
		const uint64_t changeVersion = assets.GetChangeVersion();
		const uint64_t contentVersion = assets.GetContentVersion();
		if (view.Handle == handle && view.ChangeVersion == changeVersion && view.ContentVersion == contentVersion && !view.Pending)
			return view;
		const AssetBounds::Result measured = context.GetAssetBounds().Measure(assets, handle);
		view = {};
		view.Handle = handle;
		view.ChangeVersion = changeVersion;
		view.ContentVersion = contentVersion;
		view.Pending = measured.Pending;
		if (measured.Pending)
		{
			view.SizeText = "Measuring...";
			return view;
		}
		if (!measured.Bounds.IsValid())
		{
			view.SizeText = "Nothing drawn";
			return view;
		}
		const glm::vec3 size = measured.Bounds.Max - measured.Bounds.Min;
		view.Measured = true;
		view.Size = size;
		view.SizeText = ModelSize::FormatSize(size);
		view.Warning = ModelSize::Check(size, JsonUtils::GetFloat(assets.GetImportSettings(handle), "Scale", 1.0f));
		if (view.Warning && view.Warning->SuggestedScale)
		{
			view.ButtonLabel = fmt::format("Set Scale to {}", ModelSize::FormatScale(*view.Warning->SuggestedScale));
			view.ButtonTooltip = fmt::format("Imports the model again with a Scale of {} (its import settings): {} then",
				ModelSize::FormatScale(*view.Warning->SuggestedScale), ModelSize::FormatSize(size * view.Warning->ScaleFactor));
		}
		return view;
	}

	const std::string& AssetInspectorPanel::GetFootHint(const EditorAssetManager& assets, AssetHandle model, bool left)
	{
		const AssetHandle handle = DeriveSubAssetHandle(model, "Skeleton");
		const Ref<Skeleton> skeleton = assets.GetAssetType(handle) == AssetType::Skeleton ? AssetManager::GetAsset<Skeleton>(handle) : nullptr;
		if (!skeleton || m_FeetOf.lock() != skeleton)
		{
			m_FeetOf = skeleton;
			m_FootHints = {};
			const std::optional<ClipAnalysis> analysis = skeleton ? std::make_optional<ClipAnalysis>(*skeleton) : std::nullopt;
			// Those the settings named say nothing about what the names do.
			if (analysis && skeleton->GetFeet()[0] == c_NoJoint)
			{
				const auto describe = [&](JointIndex joint) { return analysis->HasFeet() ? fmt::format("{}, by its name", skeleton->GetJointName(joint)) : std::string("Not found by the names"); };
				m_FootHints = { describe(analysis->GetLeftFoot()), describe(analysis->GetRightFoot()) };
			}
		}
		return m_FootHints[left ? 0 : 1];
	}

	void AssetInspectorPanel::DrawImportedSize(EditorContext& context, EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		const ModelSizeView& view = GetModelSize(context, assets, metadata.Handle);
		const float saved = JsonUtils::GetFloat(m_Draft.Saved, "Scale", 1.0f);
		const float edited = JsonUtils::GetFloat(m_Draft.Edited, "Scale", 1.0f);
		// Parts cleared or checked in the draft change the size only once Apply imports the model without them.
		auto sameSetting = [this](const char* key)
		{
			const nlohmann::json* before = JsonUtils::Find(m_Draft.Saved, key);
			const nlohmann::json* after = JsonUtils::Find(m_Draft.Edited, key);
			return before == after || (before && after && *before == *after) || (!before && after && after->is_string() && after->get_ref<const std::string&>().empty());
		};
		const bool partsEdited = !sameSetting("IncludeNodes") || !sameSetting("ExcludeNodes");
		ImportedSizeText& text = m_ImportedSize;
		if (text.Handle != metadata.Handle || text.SizeText != view.SizeText || text.Saved != saved || text.Edited != edited || text.PartsEdited != partsEdited)
		{
			text = { metadata.Handle, view.SizeText, saved, edited, partsEdited, view.SizeText };
			if (view.Measured)
			{
				// The scale is baked into the content, so the size follows it in proportion.
				const bool scaled = edited != saved && saved > 0.0f && std::isfinite(edited) && edited > 0.0f;
				text.Text = ModelSize::FormatSizeLabeled(scaled ? view.Size * (edited / saved) : view.Size) + (scaled ? " after Apply" : "");
				if (partsEdited)
					text.Text += " (parts: after Apply)";
			}
		}
		UI::PropertyLabel("Size", "Width (X), height (Y) and depth (Z) of what an instance draws, in metres, at this Scale. The parts cleared under "
			"Parts change it once Apply imports the model without them", "AssetInspector.Import.Size");
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(text.Text.c_str());
		UI::ItemProbe::Record("AssetInspector.Import.Size", true, 0, text.Text);
	}

	void AssetInspectorPanel::DrawModelParts(EditorPanelContext& panelContext, EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		EditorContext& context = panelContext.Context;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ModelParts& parts = *m_Parts;

		// The file's nodes, read again when the model or its file changes.
		const uint64_t stamp = assets.GetContentStamp(metadata.Handle);
		if (parts.Asset != metadata.Handle || parts.Stamp != stamp)
		{
			const uint64_t request = parts.Request + 1;
			parts = ModelParts {};
			parts.Asset = metadata.Handle;
			parts.Stamp = stamp;
			parts.Request = request;
			parts.Reading = true;
			panelContext.Runner.Run(context, panelContext.Commands, "asset.modelNodes", { { "asset", UUIDToJson(metadata.Handle) } },
				[state = m_Parts, request](const EditorCommandResult& result)
			{
				if (state->Request != request)
					return;
				state->Reading = false;
				if (!result.Success)
				{
					state->Error = result.Error;
					return;
				}
				const nlohmann::json* nodes = JsonUtils::Find(result.Value, "nodes");
				if (!nodes || !nodes->is_array())
					return;
				for (const nlohmann::json& entry : *nodes)
				{
					GltfNodeInfo& node = state->Nodes.emplace_back();
					node.Name = JsonUtils::GetString(entry, "name", "");
					const nlohmann::json* parent = JsonUtils::Find(entry, "parent");
					node.Parent = parent && parent->is_number_unsigned() ? parent->get<uint32_t>() : GltfNodeInfo::c_NoParent;
					node.Depth = static_cast<uint32_t>(JsonUtils::GetUInt(entry, "depth", 0));
					node.Mesh = JsonUtils::GetBool(entry, "mesh", false);
					node.Camera = JsonUtils::GetBool(entry, "camera", false);
					node.Light = JsonUtils::GetBool(entry, "light", false);
				}
				// Nodes with something to draw, or with such nodes under them, are listed (children come after their parents).
				const size_t count = state->Nodes.size();
				state->Listed.assign(count, 0);
				state->HasChildren.assign(count, 0);
				state->Collapsed.assign(count, 0);
				for (size_t index = count; index > 0; index--)
				{
					const GltfNodeInfo& node = state->Nodes[index - 1];
					if (node.Mesh || node.Camera || node.Light)
						state->Listed[index - 1] = 1;
					if (state->Listed[index - 1] && node.Parent < index - 1)
					{
						state->Listed[node.Parent] = 1;
						state->HasChildren[node.Parent] = 1;
					}
				}
				// What each row's check box can do, found once: a name Exclude Nodes reads otherwise (commas, wildcards, spaces at
				// its ends: they would leave out other nodes, or none), or that other nodes share (Exclude Nodes compares names in
				// either case, so it would leave them all out), has none.
				std::unordered_map<std::string, uint32_t> names;
				for (const GltfNodeInfo& node : state->Nodes)
					names[StringUtils::ToLower(node.Name)]++;
				constexpr std::string_view c_Spaces = " \t\r\n";
				state->Unlistable.assign(count, 0);
				state->ProbeKeys.resize(count);
				for (size_t index = 0; index < count; index++)
				{
					const std::string& name = state->Nodes[index].Name;
					const bool pattern = name.empty() || name.find_first_of(",*?") != std::string::npos || c_Spaces.find(name.front()) != std::string_view::npos
						|| c_Spaces.find(name.back()) != std::string_view::npos;
					state->Unlistable[index] = pattern ? ModelParts::c_PatternName : names[StringUtils::ToLower(name)] > 1 ? ModelParts::c_SharedName : 0;
					state->ProbeKeys[index] = "AssetInspector.Parts." + name;
				}
			});
		}

		// What the draft's node lists make of the nodes, found again only when they change.
		const nlohmann::json* includeSetting = JsonUtils::Find(m_Draft.Edited, "IncludeNodes");
		const nlohmann::json* excludeSetting = JsonUtils::Find(m_Draft.Edited, "ExcludeNodes");
		const std::string_view include = includeSetting && includeSetting->is_string() ? std::string_view(includeSetting->get_ref<const std::string&>()) : std::string_view();
		const std::string_view exclude = excludeSetting && excludeSetting->is_string() ? std::string_view(excludeSetting->get_ref<const std::string&>()) : std::string_view();
		if (!parts.Reading && (!parts.Selected || parts.IncludeFor != include || parts.ExcludeFor != exclude))
		{
			parts.Selected = true;
			parts.IncludeFor = include;
			parts.ExcludeFor = exclude;
			parts.Excluded = GltfImporter::ParseNodePatterns(exclude);
			const std::vector<std::string> unmatched = GltfImporter::SelectNodes(parts.Nodes, m_Draft.Edited);
			// Parts are what draws: the folders above them are rows, not parts.
			uint32_t imported = 0;
			uint32_t drawn = 0;
			for (const GltfNodeInfo& node : parts.Nodes)
			{
				if (!node.Mesh && !node.Camera && !node.Light)
					continue;
				drawn++;
				imported += node.Selection == GltfNodeSelection::Imported ? 1 : 0;
			}
			parts.Summary = fmt::format("{} of {}", imported, drawn);
			// Mistakes the lists hold, before Apply finds them: a pattern that matches nothing (a typo), and lists that leave
			// nothing to draw.
			parts.Problems.clear();
			for (const std::string& pattern : unmatched)
				parts.Problems += fmt::format("{}\"{}\" matches no part", parts.Problems.empty() ? "" : "; ", pattern);
			if (drawn > 0 && imported == 0)
				parts.Problems += std::string(parts.Problems.empty() ? "" : "; ") + "the lists leave every part out: the model would be empty";
		}
		if (parts.RowsStale && !parts.Reading)
		{
			parts.Rows.clear();
			uint32_t hiddenBelow = std::numeric_limits<uint32_t>::max(); // Rows deeper than a collapsed node are hidden
			for (size_t index = 0; index < parts.Nodes.size(); index++)
			{
				const GltfNodeInfo& node = parts.Nodes[index];
				if (node.Depth > hiddenBelow)
					continue;
				hiddenBelow = std::numeric_limits<uint32_t>::max();
				if (!parts.Listed[index])
					continue;
				parts.Rows.push_back(static_cast<uint32_t>(index));
				if (parts.Collapsed[index])
					hiddenBelow = node.Depth;
			}
			parts.RowsStale = false;
		}

		ImGui::Spacing();
		if (!UI::SectionHeader("AssetInspector.Parts", (std::string(Icons::Boxes) + "  Parts").c_str(), ImGuiTreeNodeFlags_DefaultOpen, parts.Summary))
			return;
		if (parts.Reading || !parts.Error.empty() || parts.Rows.empty())
		{
			const char* message = parts.Reading ? "Reading the model's nodes..." : !parts.Error.empty() ? parts.Error.c_str() : "The model draws nothing";
			ImGui::PushStyleColor(ImGuiCol_Text, parts.Error.empty() ? colors.TextSecondary : colors.Error);
			ImGui::TextWrapped("%s", message);
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("AssetInspector.Parts.Message", true, 0, message);
			return;
		}
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextWrapped("Clear a part to leave it out of the import (Exclude Nodes), then Apply.");
		ImGui::PopStyleColor();
		if (!parts.Problems.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
			ImGui::TextWrapped("%s %s", Icons::TriangleAlert, parts.Problems.c_str());
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("AssetInspector.Parts.Problems", true, 0, parts.Problems);
		}

		// A scrolling list of at most 14 rows; only the rows in view are drawn.
		const float rowHeight = ImGui::GetFrameHeightWithSpacing();
		const float height = rowHeight * std::min(static_cast<float>(parts.Rows.size()), 14.0f) + ImGui::GetStyle().WindowPadding.y * 2.0f;
		if (ImGui::BeginChild("Parts", ImVec2(-FLT_MIN, height), ImGuiChildFlags_Borders))
		{
			const float indent = ImGui::GetFontSize();
			const float startX = ImGui::GetCursorPosX();
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(parts.Rows.size()), rowHeight);
			std::optional<std::pair<uint32_t, bool>> toggle; // A node and whether its name goes into Exclude Nodes
			while (clipper.Step())
			{
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++)
				{
					const uint32_t index = parts.Rows[static_cast<size_t>(row)];
					const GltfNodeInfo& node = parts.Nodes[index];
					ImGui::PushID(static_cast<int>(index));
					ImGui::SetCursorPosX(startX + indent * static_cast<float>(node.Depth));
					if (parts.HasChildren[index])
					{
						const bool collapsed = parts.Collapsed[index] != 0;
						if (UI::IconButton("Expand", collapsed ? Icons::ChevronRight : Icons::ChevronDown, collapsed ? "Show the parts under it" : "Hide the parts under it"))
						{
							parts.Collapsed[index] = collapsed ? 0 : 1;
							parts.RowsStale = true;
						}
					}
					else
					{
						ImGui::Dummy(ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
					}
					ImGui::SameLine();
					// Clearing an imported node adds its name to Exclude Nodes; checking one listed there removes it. Nodes a
					// wildcard, Include Nodes or a parent leave out change through those lists.
					const bool imported = node.Selection == GltfNodeSelection::Imported;
					const bool listed = std::find(parts.Excluded.begin(), parts.Excluded.end(), node.Name) != parts.Excluded.end();
					const uint8_t unlistable = parts.Unlistable[index];
					const bool canToggle = unlistable == 0 && (imported || listed);
					bool checked = imported;
					ImGui::BeginDisabled(!canToggle);
					if (node.Selection == GltfNodeSelection::Placed)
						ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true);
					if (ImGui::Checkbox("##Import", &checked))
						toggle = std::make_pair(index, !checked);
					if (node.Selection == GltfNodeSelection::Placed)
						ImGui::PopItemFlag();
					ImGui::EndDisabled();
					if (!canToggle && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
					{
						const char* reason = unlistable == ModelParts::c_PatternName
							? "Its name holds a comma, * or ? or starts or ends with a space, which Exclude Nodes reads otherwise: write a pattern there"
							: unlistable == ModelParts::c_SharedName
							? "Other parts have this name (in either case), and Exclude Nodes would leave them all out: write a pattern there that "
							  "names only this one's, or leave out the part above it"
							: node.Selection == GltfNodeSelection::Placed ? "Kept only as the place of the parts under it (Include Nodes)"
							: "Left out by Include Nodes, a pattern of Exclude Nodes or a part above it";
						UI::Tooltip(reason);
					}
					const char* selectionText = imported ? "Imported" : node.Selection == GltfNodeSelection::Placed ? "Placed" : "Left out";
					UI::ItemProbe::Record(parts.ProbeKeys[index], canToggle, 0, selectionText);
					ImGui::SameLine();
					const char* icon = node.Mesh ? Icons::Box : node.Camera ? Icons::Camera : node.Light ? Icons::Lightbulb : Icons::Folder;
					ImGui::AlignTextToFramePadding();
					ImGui::TextColored(imported ? colors.Text : colors.TextSecondary, "%s  %s", icon, node.Name.c_str());
					ImGui::PopID();
				}
			}
			if (toggle)
			{
				const std::string& name = parts.Nodes[toggle->first].Name;
				std::vector<std::string> names = parts.Excluded;
				if (toggle->second)
					names.push_back(name);
				else
					names.erase(std::remove(names.begin(), names.end(), name), names.end());
				std::string list;
				for (const std::string& excluded : names)
					list += (list.empty() ? "" : ", ") + excluded;
				m_Draft.Edited["ExcludeNodes"] = list;
			}
		}
		ImGui::EndChild();
	}

	void AssetInspectorPanel::DrawModelSize(EditorPanelContext& panelContext, EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		EditorContext& context = panelContext.Context;
		const ModelSizeView& view = GetModelSize(context, assets, metadata.Handle);
		const UI::ThemeColors& colors = UI::GetThemeColors();
		// A size that looks wrong shows near the top, with the Scale that fixes it: the first thing to fix. Otherwise the size is
		// under Scale in the import settings (DrawImportedSize).
		if (!view.Warning)
			return;
		ImGui::Spacing();
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		ImGui::TextUnformatted("Size");
		ImGui::PopStyleColor();
		ImGui::SameLine();
		ImGui::TextUnformatted(view.SizeText.c_str());
		UI::ItemProbe::Record("AssetInspector.Model.Size", true, 0, view.SizeText);
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
			UI::Tooltip("Width, height and depth of what an instance draws (in metres: 1 is a metre)");
		ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
		ImGui::TextWrapped("%s  %s", Icons::TriangleAlert, view.Warning->Summary.c_str());
		ImGui::PopStyleColor();
		UI::ItemProbe::Record("AssetInspector.Model.SizeWarning", true, 0, view.Warning->Summary);
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
			UI::Tooltip(view.Warning->Message);
		if (!view.Warning->SuggestedScale)
			return;
		UI::ButtonStyle style;
		style.Enabled = !m_Apply->Running;
		if (UI::ActionButton("AssetInspector.Model.ApplyScale", Icons::Scaling, view.ButtonLabel.c_str(), view.ButtonTooltip.c_str(), style))
		{
			m_Apply->Running = true;
			m_Apply->Error.clear();
			const nlohmann::json parameters = { { "asset", UUIDToJson(metadata.Handle) }, { "settings", { { "Scale", *view.Warning->SuggestedScale } } } };
			panelContext.Runner.Run(context, panelContext.Commands, "asset.setImportSettings", parameters, [state = m_Apply](const EditorCommandResult& result)
			{
				state->Running = false;
				state->Error = result.Success ? std::string() : result.Error;
				if (!result.Success)
					ST_ERROR("Import Scale: {}", result.Error);
			}, CommandOrigin { CommandSource::UI });
			m_Apply->Settings = assets.GetImportSettings(metadata.Handle);
		}
		// Why it failed, under the button that failed (the log has it too).
		if (!m_Apply->Running && !m_Apply->Error.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.Error);
			ImGui::TextWrapped("%s", m_Apply->Error.c_str());
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("AssetInspector.Model.ApplyScaleError", true, 0, m_Apply->Error);
		}
	}

	void AssetInspectorPanel::DrawAudioPreview(AssetHandle handle)
	{
		const UI::ThemeColors& colors = UI::GetThemeColors();
		if (!UI::SectionHeader("AssetInspector.Audio", (std::string(Icons::AudioLines) + "  Preview").c_str()))
			return;
		// Requested every frame it is shown (it may be evicted otherwise).
		const Ref<AudioClipAsset> asset = AssetManager::GetAsset<AudioClipAsset>(handle);
		const Ref<AudioClip> clip = asset ? asset->GetClip() : nullptr;
		if (!clip)
		{
			ImGui::TextColored(colors.TextSecondary, "%s", AssetManager::GetAssetState(handle) == AssetState::Failed ? "The clip could not be loaded" : "Loading...");
			return;
		}

		const bool playing = m_AudioPreview.IsPlaying(handle);
		if (playing)
		{
			if (UI::ToolbarButton("AssetInspector.Audio.Stop", Icons::Square, "Stop", "Stop the preview"))
				m_AudioPreview.Stop();
		}
		else
		{
			UI::ButtonStyle style;
			style.Enabled = AudioEngine::IsInitialized();
			if (UI::ToolbarButton("AssetInspector.Audio.Play", Icons::Play, "Play", style.Enabled ? "Listen to the clip (not part of the scene)" : "No audio output", style))
				m_AudioPreview.Play(handle, clip);
		}
		ImGui::SameLine();
		UI::PushFont(UI::EditorFont::Mono, UI::TextSize::Caption);
		ImGui::AlignTextToFramePadding();
		const std::string channels = clip->GetChannels() == 1 ? std::string("mono") : clip->GetChannels() == 2 ? std::string("stereo")
			: fmt::format("{} channels", clip->GetChannels());
		const std::string time = playing ? fmt::format("{} / {}", FormatDuration(m_AudioPreview.GetPosition()), FormatDuration(clip->GetLength()))
			: fmt::format("{} \xC2\xB7 {} Hz \xC2\xB7 {}", FormatDuration(clip->GetLength()), clip->GetSampleRate(), channels);
		ImGui::TextColored(colors.TextSecondary, "%s", time.c_str());
		UI::ItemProbe::Record("AssetInspector.Audio.Time", true, 0, time);
		ImGui::PopFont();

		// The waveform, with the voice's position over it while it plays.
		const float width = std::max(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
		const float height = std::round(ImGui::GetFontSize() * c_WaveformHeightInFontSizes);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		ImGui::Dummy(ImVec2(width, height));
		const ImVec2 max(min.x + width, min.y + height);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, ImGui::GetColorU32(colors.Chrome));
		const float middle = std::round((min.y + max.y) * 0.5f);
		if (const AudioWaveform* waveform = m_AudioPreview.RequestWaveform(handle, clip, c_WaveformColumns))
		{
			const float columnWidth = width / static_cast<float>(waveform->Min.size());
			const float halfHeight = height * 0.5f - 1.0f;
			const ImU32 color = ImGui::GetColorU32(colors.Accent);
			for (size_t column = 0; column < waveform->Min.size(); column++)
			{
				const float x = min.x + (static_cast<float>(column) + 0.5f) * columnWidth;
				drawList->AddLine(ImVec2(x, middle - waveform->Max[column] * halfHeight), ImVec2(x, middle - waveform->Min[column] * halfHeight + 1.0f), color,
					std::max(1.0f, columnWidth * 0.75f));
			}
			UI::ItemProbe::RecordRect("AssetInspector.Audio.Waveform", min, max, true, 0, std::to_string(waveform->Min.size()));
		}
		else
		{
			drawList->AddLine(ImVec2(min.x, middle), ImVec2(max.x, middle), ImGui::GetColorU32(colors.Border));
		}
		if (playing && clip->GetLength() > 0.0f)
		{
			const float x = std::round(min.x + width * std::clamp(m_AudioPreview.GetPosition() / clip->GetLength(), 0.0f, 1.0f));
			drawList->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), ImGui::GetColorU32(colors.Text));
		}
		drawList->AddRect(min, max, ImGui::GetColorU32(colors.Border));
	}

	void AssetInspectorPanel::DrawWorldSummary(EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		if (!UI::SectionHeader("AssetInspector.WorldSection", (std::string(Icons::Earth) + "  World").c_str()))
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		const Ref<WorldAsset> world = assets.GetAsset<WorldAsset>(metadata.Handle);
		if (!world)
		{
			ImGui::TextColored(colors.TextSecondary, "%s", assets.GetAssetState(metadata.Handle) == AssetState::Failed ? "The world cannot be loaded" : "Loading...");
			return;
		}
		const WorldData& data = world->GetData();
		ImGui::Text("%zu cells on %zu layers", data.Cells.size(), data.Layers.size());
		UI::ItemProbe::Record("AssetInspector.WorldCells");
		if (ImGui::BeginTable("AssetInspector.WorldLayers", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp))
		{
			ImGui::TableSetupColumn("Layer");
			ImGui::TableSetupColumn("Cell");
			ImGui::TableSetupColumn("Streams within");
			ImGui::TableSetupColumn("Cells");
			ImGui::TableSetupColumn("At start");
			ImGui::TableHeadersRow();
			for (const WorldLayer& layer : data.Layers)
			{
				size_t cells = 0;
				for (const WorldCell& cell : data.Cells)
					cells += cell.Layer == layer.ID ? 1 : 0;
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextColored(layer.EnabledByDefault ? colors.Text : colors.TextSecondary, "%s", layer.Name.c_str());
				if (!layer.EnabledByDefault && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
					UI::Tooltip("Off until a game enables it (World::SetLayerEnabled)");
				ImGui::TableNextColumn();
				ImGui::Text("%g m", static_cast<double>(layer.CellSize));
				ImGui::TableNextColumn();
				ImGui::Text("%g m", static_cast<double>(layer.StreamingDistance));
				ImGui::TableNextColumn();
				ImGui::Text("%zu", cells);
				ImGui::TableNextColumn();
				ImGui::TextColored(layer.LoadBeforeStart ? colors.Text : colors.TextSecondary, "%s", layer.LoadBeforeStart ? "Loaded" : "Streams");
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
				{
					UI::Tooltip(layer.LoadBeforeStart ? "A game starts once these cells around its sources are in, with their collision"
						: "These cells stream in after the game starts");
				}
			}
			ImGui::EndTable();
		}
		UI::ItemProbe::Record("AssetInspector.WorldLayers");
		ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
		if (data.Index)
		{
			ImGui::TextWrapped("Cooked: %zu cells measured, at most %llu bodies within any source's reach, a physics capacity of %u recommended",
				data.Index->Cells.size(), static_cast<unsigned long long>(data.Index->MaxBodiesInRadius), data.Index->GetRecommendedMaxBodies());
		}
		else
		{
			ImGui::TextWrapped("Not cooked yet: Cook measures the cells (exports cook every world)");
		}
		ImGui::PopStyleColor();
		UI::ItemProbe::Record("AssetInspector.WorldIndex");
		if (m_Cook->World == metadata.Handle && (m_Cook->Running || !m_Cook->Outcome.empty()))
		{
			ImGui::PushStyleColor(ImGuiCol_Text, m_Cook->Failed ? colors.Error : colors.TextSecondary);
			ImGui::TextWrapped("%s", m_Cook->Running ? "Cooking..." : m_Cook->Outcome.c_str());
			ImGui::PopStyleColor();
			UI::ItemProbe::Record("AssetInspector.WorldCook", true, 0, m_Cook->Running ? std::string_view("Cooking...") : std::string_view(m_Cook->Outcome));
		}
	}

	void AssetInspectorPanel::DrawDetails(EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		if (!UI::SectionHeader("AssetInspector.Details", (std::string(Icons::Info) + "  Details").c_str(), ImGuiTreeNodeFlags_None))
			return;
		const AssetImportInfo import = assets.GetImportInfo(metadata.IsSubAsset() ? metadata.Parent : metadata.Handle);
		if (UI::BeginPropertyTable("Details"))
		{
			UI::PropertyLabel("State");
			ImGui::TextUnformatted(AssetStateToString(assets.GetAssetState(metadata.Handle)));
			UI::PropertyLabel("Stored Size", "What a load reads: the imported data, or the file for assets stored as they are");
			ImGui::TextUnformatted(metadata.StoredSize > 0 ? FormatBytes(metadata.StoredSize).c_str() : "Unknown");
			if (!import.SubAssets.empty())
			{
				UI::PropertyLabel("Sub-assets", "Meshes, materials, textures, skeletons and clips the import made");
				ImGui::Text("%zu", import.SubAssets.size());
			}
			UI::EndPropertyTable();
		}
	}

	void AssetInspectorPanel::DrawImportOutcome(EditorAssetManager& assets, const AssetMetadata& metadata)
	{
		const AssetImportInfo import = assets.GetImportInfo(metadata.IsSubAsset() ? metadata.Parent : metadata.Handle);
		if (import.Error.empty() && import.Warnings.empty())
			return;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		ImGui::Spacing();
		ImGui::PushTextWrapPos(0.0f);
		if (!import.Error.empty())
		{
			const std::string text = fmt::format("{}  Import failed: {}", Icons::CircleX, import.Error);
			ImGui::TextColored(colors.Error, "%s", text.c_str());
			UI::ItemProbe::Record("AssetInspector.ImportError", true, 0, import.Error);
		}
		for (const std::string& warning : import.Warnings)
			ImGui::TextColored(colors.Warning, "%s  %s", Icons::TriangleAlert, warning.c_str());
		ImGui::PopTextWrapPos();
		ImGui::Spacing();
	}

}
