#include "UI/MaterialEditor.h"

#include "Editor/AssetEdit.h"
#include "Editor/EditorContext.h"
#include "UI/EditorActions.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/Icons.h"
#include "UI/ItemProbe.h"
#include "UI/PropertyWidgets.h"
#include "UI/Theme.h"
#include "UI/Widgets.h"

#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/BuiltinAssets.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/Log.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Renderer/Material.h>
#include <Strata/Renderer/MaterialData.h>

#include <imgui.h>

#include <algorithm>

namespace Strata
{

	namespace
	{

		const PropertyInfo* FindMaterialProperty(std::string_view name)
		{
			for (const PropertyInfo& property : Material::GetPropertyInfos())
			{
				if (property.Name == name)
					return &property;
			}
			return nullptr;
		}

	}

	const MaterialEditor::MismatchCache& MaterialEditor::GetWarnings(EditorContext& context, AssetHandle material, const MaterialProperties& properties)
	{
		const std::array<AssetHandle, MaterialGPU::c_TextureMapCount> maps = MaterialGPU::GetTextureMaps(properties);
		EditorAssetManager* assets = context.GetAssetManager();
		const uint64_t version = assets ? assets->GetChangeVersion() : 0;
		const uint64_t contentVersion = assets ? assets->GetContentVersion() : 0;
		const bool loaded = !m_Mismatches.Shared.Pending.empty() && m_Mismatches.ContentVersion != contentVersion;
		if (m_Mismatches.Material != material || m_Mismatches.Maps != maps || m_Mismatches.AssetsVersion != version || loaded)
		{
			m_Mismatches.Material = material;
			m_Mismatches.Maps = maps;
			m_Mismatches.AssetsVersion = version;
			m_Mismatches.ContentVersion = contentVersion;
			m_Mismatches.Mismatches = AssetEdit::FindTextureUsageMismatches(context, properties);
			m_Mismatches.Shared = assets ? AssetEdit::FindGrayscaleSharedMaps(*assets, properties) : GrayscaleSharedMapCheck {};
		}
		return m_Mismatches;
	}

	void MaterialEditor::Draw(EditorPanelContext& panelContext, AssetHandle material, std::string_view probeKey)
	{
		EditorContext& context = panelContext.Context;
		const UI::ThemeColors& colors = UI::GetThemeColors();
		// A drag of another material that never finished is saved before this one is edited.
		if (m_Pending && m_Pending->Material != material)
			CommitPending(context);
		if (IsBuiltinAssetHandle(material))
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::TextWrapped("The built-in default material cannot be edited: give the mesh a material of the project (New Material).");
			ImGui::PopStyleColor();
			return;
		}
		if (!context.GetAssetManager())
		{
			ImGui::TextColored(colors.TextSecondary, "Open a project to edit its materials");
			return;
		}
		const Ref<Material> loaded = AssetManager::GetAsset<Material>(material);
		if (!loaded)
		{
			if (AssetManager::GetAssetState(material) == AssetState::Failed)
				ImGui::TextColored(colors.Error, "The material could not be loaded (see the Console)");
			else
				ImGui::TextColored(colors.TextSecondary, "Loading...");
			return;
		}

		// A material a model's import made is rewritten by every import: shown, not edited.
		const std::optional<AssetMetadata> metadata = AssetManager::HasActive() ? AssetManager::GetActive()->GetMetadata(material) : std::nullopt;
		const bool imported = metadata && metadata->IsSubAsset();
		if (imported)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, colors.TextSecondary);
			ImGui::TextWrapped("Imported with a model, which makes it again on every import: give the mesh a material of the project (New "
				"Material) to change it.");
			ImGui::PopStyleColor();
		}

		if (!UI::BeginPropertyTable("Material"))
			return;
		const MismatchCache& warnings = GetWarnings(context, material, loaded->GetProperties());
		for (const PropertyInfo& property : Material::GetPropertyInfos())
		{
			if (property.IsHidden() || property.IsTransient())
				continue;
			PropertyValue value = property.GetValue(&loaded->GetProperties());
			const std::string probe = fmt::format("{}.{}", probeKey, property.Name);
			const std::string inactiveReason = property.GetInactiveReason(&loaded->GetProperties());
			UI::PropertyLabel(property.DisplayName, property.Tooltip, probe, UI::PropertyLabelOptions { .InactiveReason = inactiveReason });
			PropertyWidgetOptions options;
			options.ProbeKey = probe;
			ImGui::BeginDisabled(property.IsReadOnly() || imported);
			const PropertyEditResult result = DrawPropertyWidget(property, value, *context.GetActiveScene(), options);
			ImGui::EndDisabled();

			std::string error;
			if (result.Changed && !result.Finished)
			{
				// While dragging: only the loaded material changes, so the viewport follows the value.
				if (AssetEdit::SetMaterialProperty(context, material, property, value, true, &error))
					m_Pending = PendingPreview { material, property.Name };
				else
					ST_WARN("{}: {}", property.Name, error);
			}
			if (result.Finished)
			{
				// The value as the widget left it (a drag's last frame may change nothing): saved, one undo step per edit.
				if (!AssetEdit::SetMaterialProperty(context, material, property, value, false, &error))
					ST_WARN("{}: {}", property.Name, error);
				context.GetUndoStack().BreakMerge();
				m_Pending.reset();
			}

			// A texture its slot reads as something else than it was imported as: what will go wrong, and the fix.
			for (const TextureUsageMismatch& mismatch : warnings.Mismatches)
			{
				if (mismatch.Property != property.Name || imported)
					continue;
				UI::PropertyLabel({});
				ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
				ImGui::TextWrapped("%s %s", Icons::TriangleAlert, AssetEdit::DescribeTextureUsageMismatch(context, mismatch).c_str());
				ImGui::PopStyleColor();
				UI::ItemProbe::Record(fmt::format("{}.Warning", probe), true, 0, AssetEdit::DescribeTextureUsageMismatch(context, mismatch));
				const std::string fixLabel = mismatch.Expected == TextureUsage::NormalMap ? std::string("Import as Normal Map")
					: fmt::format("Import as {}", TextureUsageToString(mismatch.Expected));
				const std::string fixId = fmt::format("{}.Fix", probe);
				if (UI::ActionButton(fixId.c_str(), Icons::RefreshCw, fixLabel, "Import the texture again with the usage this slot reads it as "
					"(asset.setImportSettings: a background import)"))
				{
					RunEditorCommandDeferred(panelContext.Runner, context, panelContext.Commands, "asset.setImportSettings",
						{ { "asset", UUIDToJson(mismatch.Texture) }, { "settings", { { "Usage", TextureUsageToString(mismatch.Expected) } } } });
				}
			}

			// A grayscale texture in several maps, under the first map it should leave: the fix keeps it only where it belongs.
			for (const GrayscaleSharedMap& shared : warnings.Shared.Maps)
			{
				const auto first = std::find_if(shared.Properties.begin(), shared.Properties.end(), [&shared](const std::string& map) { return map != shared.Keep; });
				if (imported || first == shared.Properties.end() || *first != property.Name)
					continue;
				const std::string message = AssetEdit::DescribeGrayscaleSharedMap(context, shared);
				UI::PropertyLabel({});
				ImGui::PushStyleColor(ImGuiCol_Text, colors.Warning);
				ImGui::TextWrapped("%s %s", Icons::TriangleAlert, message.c_str());
				ImGui::PopStyleColor();
				UI::ItemProbe::Record(fmt::format("{}.Warning", probe), true, 0, message);
				const PropertyInfo* kept = FindMaterialProperty(shared.Keep);
				const std::string fixLabel = fmt::format("Keep Only in {}", kept ? kept->DisplayName : shared.Keep);
				const std::string fixId = fmt::format("{}.Fix", probe);
				if (UI::ActionButton(fixId.c_str(), Icons::Eraser, fixLabel, "Clear the other maps that name this grayscale texture (material.set)"))
				{
					nlohmann::json cleared = nlohmann::json::object();
					for (const std::string& map : shared.Properties)
					{
						if (map != shared.Keep)
							cleared[map] = nullptr;
					}
					RunEditorCommandDeferred(panelContext.Runner, context, panelContext.Commands, "material.set",
						{ { "material", UUIDToJson(material) }, { "properties", std::move(cleared) } });
				}
			}
		}
		UI::EndPropertyTable();
	}

	void MaterialEditor::CommitPending(EditorContext& context)
	{
		if (!m_Pending)
			return;
		const PendingPreview pending = *m_Pending;
		m_Pending.reset();
		const PropertyInfo* property = FindMaterialProperty(pending.Property);
		const Ref<Material> loaded = property && context.GetAssetManager() ? AssetManager::GetAsset<Material>(pending.Material) : nullptr;
		if (!loaded)
			return;
		std::string error;
		if (!AssetEdit::SetMaterialProperty(context, pending.Material, *property, property->GetValue(&loaded->GetProperties()), false, &error))
			ST_WARN("{}: {}", property->Name, error);
		context.GetUndoStack().BreakMerge();
	}

}
