#pragma once

#include "Editor/AssetEdit.h"

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Renderer/MaterialData.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Strata
{

	class EditorContext;
	struct EditorPanelContext;
	struct MaterialProperties;

	// The properties of a material of the project, for editing (the asset inspector, and the inspector's inline section
	// for the material of a mesh renderer). A value being dragged previews in the loaded material
	// (AssetEdit::SetMaterialProperty with preview), so the viewport follows it, and is saved once the drag ends: one undo
	// step and one write of the file per drag; clicks (checkboxes, combos, texture pickers) save at once. Built-in materials
	// (only in memory) and those a model's import makes are not edited. A texture map whose import usage does not fit its
	// slot (AssetEdit::FindTextureUsageMismatches: a Color texture as the normal map...) gets a warning row under it with a
	// button that imports the texture as the slot reads it (asset.setImportSettings through the runner: a background
	// reimport). A grayscale texture in several of the roughness, metallic and occlusion maps (AssetEdit::FindGrayscaleSharedMaps)
	// gets one under the first map it should leave, with a button that clears the others (material.set). Main thread only.
	class MaterialEditor
	{
	public:
		// Draws the material's properties (or why they cannot be edited). `probeKey` prefixes the ItemProbe keys of the
		// fields ("<probeKey>.<Property>"; a warning's button "<probeKey>.<Property>.Fix").
		void Draw(EditorPanelContext& panelContext, AssetHandle material, std::string_view probeKey);
		// Saves a preview whose drag never finished (the panel was hidden or another material shown during it).
		void CommitPending(EditorContext& context);
	private:
		struct PendingPreview
		{
			AssetHandle Material;
			std::string Property;
		};
		struct MismatchCache
		{
			AssetHandle Material = UUID::Null();
			std::array<AssetHandle, MaterialGPU::c_TextureMapCount> Maps = {};
			uint64_t AssetsVersion = UINT64_MAX;
			uint64_t ContentVersion = UINT64_MAX;
			std::vector<TextureUsageMismatch> Mismatches;
			GrayscaleSharedMapCheck Shared;
			std::vector<std::pair<std::string, std::string>> SharedTexts; // Per entry of Shared.Maps: its message and its button's label
			std::string Summary; // "2 warnings below, under Metallic Map and Normal Map"; empty without warnings
		};
		// The warnings of the material shown, found again only when the material, its maps or the project's assets changed, or
		// (while a texture the grayscale check needs loads) what is loaded.
		const MismatchCache& GetWarnings(EditorContext& context, AssetHandle material, const MaterialProperties& properties);
	private:
		std::optional<PendingPreview> m_Pending;
		MismatchCache m_Mismatches;
	};

}
