#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/UUID.h>

#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	class EditorAssetManager;
	class EditorContext;
	class EditorShell;
	class Entity;
	struct AssetMetadata;

	// What the editor offers for a character's clips and Blender, the same in every menu: the Content Browser, the Asset tab, the
	// Hierarchy and the Scene view, the clip timeline and the animation graph. Everything goes through the blender.* and clip.*
	// commands; items are recorded for UI tests as "<probe>.<Item>".
	namespace BlenderActions
	{

		// The glTF model an asset is, or is a clip of; null for others and for models with neither bones nor clips.
		AssetHandle FindModel(const EditorAssetManager& assets, AssetHandle asset);
		// The model of a character in the scene: of the entity, else of what is below it. For a menu that is open.
		AssetHandle FindModel(const EditorContext& context, Entity entity);

		// Edit in Blender, New Animation..., Bring In, Use My .blend..., and where the file is.
		void DrawModelItems(EditorContext& context, EditorShell& shell, AssetHandle model, std::string_view probe);
		// Play, Edit in Blender (at `seconds`, where the menu has a time) and New Animation from Its Pose...
		void DrawClipItems(EditorContext& context, EditorShell& shell, AssetHandle clip, std::string_view probe, std::optional<float> seconds = std::nullopt);
		// Rename..., Add Mirrored Clip..., Go Back and Remove: for the places that list a model's clips.
		void DrawClipFileItems(EditorContext& context, EditorShell& shell, AssetHandle clip, std::string_view probe);
		// The buttons of the Asset tab for a model or a clip of one: Edit in Blender, New Animation..., and the other items behind "...".
		// `unavailable`: BlenderBridge::DescribeUnavailable, `mirrored`: whether the clip follows another one; the tab keeps both.
		void DrawButtons(EditorContext& context, EditorShell& shell, const AssetMetadata& asset, const std::string& unavailable, bool mirrored);
		// A model's notes (BlenderBridge::GetNotes), a line each with its buttons, recorded as "<probe>.<id>[.<button>]".
		void DrawNotes(EditorContext& context, EditorShell& shell, AssetHandle model, std::string_view probe);

		void Edit(EditorShell& shell, AssetHandle asset, std::optional<float> seconds = std::nullopt);
		// Asks for a .blend with the system's file dialog and links it.
		void LinkOwnFile(EditorContext& context, EditorShell& shell, AssetHandle model);
		// Shows a file in its folder.
		void ShowInExplorer(const std::string& path);

	}

}
