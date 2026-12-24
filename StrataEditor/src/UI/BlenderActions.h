#pragma once

#include <Strata/Asset/AssetTypes.h>
#include <Strata/Core/UUID.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace Strata
{

	class EditorAssetManager;
	class EditorContext;
	class EditorShell;
	class Entity;
	class UseForMovementButton;
	struct EditorPanelContext;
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
		// Play, Edit in Blender and New Animation from Its Pose..., both at `seconds` where the menu has a time.
		void DrawClipItems(EditorContext& context, EditorShell& shell, AssetHandle clip, std::string_view probe, std::optional<float> seconds = std::nullopt);
		// Rename..., Add Mirrored Clip..., Go Back and Remove, by what each does to this clip: for the places that list a model's clips.
		void DrawClipFileItems(EditorContext& context, EditorShell& shell, AssetHandle clip, std::string_view probe);
		// The buttons of the Asset tab for a model or a clip of one: Edit in Blender, New Animation..., and the other items behind "...".
		// `unavailable`: BlenderBridge::DescribeUnavailable, `mirrored`: whether the clip follows another one; the tab keeps both.
		void DrawButtons(EditorContext& context, EditorShell& shell, const AssetMetadata& asset, const std::string& unavailable, bool mirrored);
		// A model's notes (BlenderBridge::GetNotes), a line each with its buttons, recorded as "<probe>.<id>[.<button>]". `unused`: with
		// the one about clips nothing uses yet, which a place that is about one clip says for itself; `movement` adds Use for Movement to
		// it ("<probe>.unused.use") while some of them step, and says what it did. Returns the id of the button that was chosen, empty
		// for none.
		std::string DrawNotes(EditorPanelContext& context, AssetHandle model, std::string_view probe, bool unused = true, UseForMovementButton* movement = nullptr);
		// Whether the clip plays on the character in the scene now (clip.play).
		bool IsPlaying(const EditorContext& context, AssetHandle clip);
		// Plays the clip, or stops it when it plays.
		void TogglePlay(EditorContext& context, EditorShell& shell, AssetHandle clip);

		void Edit(EditorShell& shell, AssetHandle asset, std::optional<float> seconds = std::nullopt);
		// Asks for a .blend with the system's file dialog and links it.
		void LinkOwnFile(EditorContext& context, EditorShell& shell, AssetHandle model);
		// Shows a file in the system's file manager. Never opens it: the project names it.
		void ShowInFolder(const std::filesystem::path& file);

	}

}
